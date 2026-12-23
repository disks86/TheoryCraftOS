/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// Data island packets (12.16.6), pipe CRC (12.16.8) and the VGA plane (12.16.9): the buffer table, the HDMI infoframe layout and
// checksum (with truncation), the write order (enable off, dwords 1.. then 0 padded, enable on), the VSC header select and
// Wa_14013475917, GCP, read-back, the transmission lines of 14.01/20+/35; CRC source codes and the two dropped results; the VGA
// sequence with and without I/O, decode off and a dead device.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCrc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDip.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_of(Platform platform, uint8_t version, uint8_t release = 0) {
  DisplayInfo info;
  info.platform = platform;
  info.version = version;
  info.release = release;
  info.pipe_mask = 0xF;
  info.transcoder_mask = 0x1F;
  for (uint8_t& p : info.planes_per_pipe) p = 4;
  return info;
}

void test_infoframe() {
  // AVI: type 0x82, version 2, 13 payload bytes.
  const uint8_t payload[13] = {0x10, 0x28, 0x00, 0x10, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  uint8_t out[32] = {};
  uint32_t length = 0;
  CHECK(pack_hdmi_infoframe(0x82, 2, ConstByteView(payload), ByteView(out), &length) && length == 18);
  CHECK(out[0] == 0x82 && out[1] == 2 && out[2] == 13 && out[3] == 0);
  uint32_t sum = 0;
  for (uint32_t i = 0; i < length; ++i) sum += out[i];
  CHECK((sum & 0xFF) == 0 && out[4] == uint8_t(0x100 - ((0x82 + 2 + 13 + 0x10 + 0x28 + 0x10) & 0xFF)));
  // Truncation: every output length below 18 fails and leaves length alone.
  for (uint32_t n = 0; n < 18; ++n) {
    uint32_t l = 77;
    CHECK(!pack_hdmi_infoframe(0x82, 2, ConstByteView(payload), ByteView(out, n), &l) && l == 77);
  }
  // A checksum of 0x00 when the bytes already sum to 0 mod 256 (0x100 - 0 wraps to 0).
  const uint8_t z[1] = {uint8_t(0x100 - 0x83 - 1 - 1)};
  CHECK(pack_hdmi_infoframe(0x83, 1, ConstByteView(z), ByteView(out), &length) && out[4] == 0);
  CHECK(dip_slot(DipType::Pps).size == 132 && dip_slot(DipType::Pps).min_version == 11 && dip_slot(DipType::Count).size == 0);
}

void test_write() {
  RegisterModel r("mmio", 0x200000);
  IntelDisplaySklDip dip(r, info_of(Platform::TigerLake, 12));
  r.poke(0x61200, 1u << 0);   // transcoder B, SPD already on
  uint8_t avi[18];
  for (uint32_t i = 0; i < 18; ++i) avi[i] = uint8_t(i + 1);
  CHECK(dip.write(1, DipType::Avi, ConstByteView(avi)) == DipStatus::Ok);
  // Off, dwords 1-7 (4: bytes 17,18 then zero; 5-7 zero), dword 0, on.
  CHECK(r.wrote_exactly({{0x61200, 1u << 0},
                         {0x61224, 0x08070605}, {0x61228, 0x0C0B0A09}, {0x6122C, 0x100F0E0D}, {0x61230, 0x00001211},
                         {0x61234, 0}, {0x61238, 0}, {0x6123C, 0},
                         {0x61220, 0x04030201},
                         {0x61200, (1u << 0) | (1u << 12)}}));
  CHECK(dip.enabled(1) == ((1u << uint32_t(DipType::Avi)) | (1u << uint32_t(DipType::Spd))));
  uint8_t back[18] = {};
  CHECK(dip.read(1, DipType::Avi, ByteView(back)) == DipStatus::Ok);
  bool same = true;
  for (uint32_t i = 0; i < 18; ++i) same &= back[i] == avi[i];
  CHECK(same);
  // Too long, wrong version, no transcoder.
  uint8_t big[33] = {};
  CHECK(dip.write(1, DipType::Avi, ConstByteView(big)) == DipStatus::TooLong);
  CHECK(dip.write(7, DipType::Avi, ConstByteView(avi)) == DipStatus::NoSuchTranscoder);
  CHECK(dip.write(0, DipType::AdaptiveSync, ConstByteView(avi)) == DipStatus::NotOnThisVersion);
  CHECK(IntelDisplaySklDip(r, info_of(Platform::Skylake, 9)).write(0, DipType::Pps, ConstByteView(avi)) == DipStatus::NotOnThisVersion);
  // VSC: header select 2.
  r.clear_log();
  uint8_t vsc[36] = {};
  CHECK(dip.write(0, DipType::Vsc, ConstByteView(vsc)) == DipStatus::Ok);
  CHECK(r.peek(0x60200) == ((1u << 20) | kDipVscSelectHwDataSwHeader));
  CHECK(r.writes_to(0x60344).empty() && r.writes_to(0x60320).size() == 1);
  CHECK(dip.disable(0, DipType::Vsc) == DipStatus::Ok && r.peek(0x60200) == 0);
  // GCP: one register.
  r.clear_log();
  const uint8_t gcp[1] = {uint8_t(IntelDisplaySklDip::gcp_value(30, true, false, false))};
  CHECK(gcp[0] == kGcpColorIndication && IntelDisplaySklDip::gcp_value(24, true, true, true) == (kGcpDefaultPhase | kGcpAvMute));
  CHECK(IntelDisplaySklDip::gcp_value(36, false, false, false) == 0);
  CHECK(dip.write(0, DipType::Gcp, ConstByteView(gcp)) == DipStatus::Ok);
  CHECK(r.wrote_exactly({{0x60200, 0}, {0x60210, kGcpColorIndication}, {0x60200, 1u << 16}}));
  // disable_all clears every enable and keeps the other bits.
  r.poke(0x60200, 0xFFFFFFFEu & ~(3u << 25));
  CHECK(dip.disable_all(0) == DipStatus::Ok && dip.enabled(0) == 0);
  CHECK((r.peek(0x60200) & (1u << 31)) != 0);
  // Dead device.
  r.set_dead(true);
  CHECK(dip.write(0, DipType::Avi, ConstByteView(avi)) == DipStatus::DeviceNotAnswering);
  CHECK(dip.disable(0, DipType::Avi) == DipStatus::DeviceNotAnswering && dip.disable_all(0) == DipStatus::DeviceNotAnswering);
  CHECK(dip.read(0, DipType::Avi, ByteView(back)) == DipStatus::DeviceNotAnswering && dip.enabled(0) == 0);
  for (uint8_t s = 0; s <= uint8_t(DipStatus::DeviceNotAnswering); ++s) CHECK(dip_status_name(DipStatus(s))[0] != '?');
}

void test_psr_and_lines() {
  // Wa_14013475917: on 13 and 14 a VSC for PSR1 is written but not enabled; on 20 it is enabled.
  RegisterModel r("mmio", 0x200000);
  uint8_t vsc[36] = {1, 2, 3};
  IntelDisplaySklDip adl(r, info_of(Platform::AlderLakeP, 13));
  CHECK(adl.write(0, DipType::Vsc, ConstByteView(vsc), true) == DipStatus::Ok && r.peek(0x60200) == 0 && r.peek(0x60320) == 0x030201);
  IntelDisplaySklDip lnl(r, info_of(Platform::LunarLake, 20));
  CHECK(lnl.write(0, DipType::Vsc, ConstByteView(vsc), true) == DipStatus::Ok && (r.peek(0x60200) & (1u << 20)) != 0);
  // Transmission lines.
  CHECK(adl.set_transmission_lines(0, true, 100, 20) == DipStatus::NotOnThisVersion);
  r.clear_log();
  CHECK(lnl.set_transmission_lines(1, true, 1083, 30) == DipStatus::Ok && r.wrote_exactly({{0x61204, 1083}}));
  r.clear_log();
  CHECK(lnl.set_transmission_lines(1, false, 0, 30) == DipStatus::Ok && r.write_count() == 0);
  IntelDisplaySklDip bmg(r, info_of(Platform::Battlemage, 14, 1));
  CHECK(bmg.set_transmission_lines(0, true, 50, 10) == DipStatus::Ok && r.peek(0x60204) == 50);
  IntelDisplaySklDip nvl(r, info_of(Platform::NovaLake, 35));
  r.clear_log();
  CHECK(nvl.set_transmission_lines(0, false, 0, 30) == DipStatus::Ok);
  CHECK(r.wrote_exactly({{0x6020C, (1u << 31) | 29u}, {0x60214, (2u << 8) | (1u << 4)}}));
  r.clear_log();
  CHECK(nvl.set_transmission_lines(0, true, 1100, 30) == DipStatus::Ok);
  CHECK(r.wrote_exactly({{0x60204, 1100}, {0x6020C, (1u << 31) | 1100u}, {0x60214, (2u << 8) | (1u << 4)}}));
  CHECK(nvl.set_transmission_lines(7, true, 1, 1) == DipStatus::NoSuchTranscoder);
}

void test_crc() {
  CHECK(crc_source_code(CrcSource::Plane1) == 0 && crc_source_code(CrcSource::Plane2) == 2 && crc_source_code(CrcSource::Plane3) == 6 &&
        crc_source_code(CrcSource::Plane4) == 7 && crc_source_code(CrcSource::Plane5) == 5 && crc_source_code(CrcSource::Plane6) == 3 &&
        crc_source_code(CrcSource::Plane7) == 1 && crc_source_code(CrcSource::PipeOutput) == 4);
  RegisterModel r("mmio", 0x200000);
  IntelDisplaySklCrc crc(r, info_of(Platform::TigerLake, 12));
  uint32_t value = 0;
  CHECK(!crc.done(1, &value));   // nothing runs
  CHECK(crc.start(1, CrcSource::PipeOutput) == CrcStatus::Ok && r.peek(0x61050) == ((1u << 31) | (4u << 28)) && crc.running(1));
  r.poke(0x61064, 0xABCD1234);
  CHECK(!crc.done(1, &value) && !crc.done(1, &value));
  CHECK(crc.done(1, &value) && value == 0xABCD1234);
  CHECK(crc.done(1, &value));
  crc.set_expected(1, 0x55);
  CHECK(r.peek(0x61054) == 0x55);
  crc.stop(1);
  CHECK(r.peek(0x61050) == 0 && !crc.running(1) && !crc.done(1, &value));
  CHECK(crc.start(1, CrcSource::Plane5) == CrcStatus::NoSuchPlane && crc.start(1, CrcSource::Plane4) == CrcStatus::Ok);
  DisplayInfo three = info_of(Platform::TigerLake, 12);
  three.pipe_mask = 0x7;
  CHECK(IntelDisplaySklCrc(r, three).start(3, CrcSource::Plane1) == CrcStatus::NoSuchPipe);
  // Two threads: one restarts while the other drains; every result counted as valid comes after two skipped ones of its start.
  IntelDisplaySklCrc c2(r, info_of(Platform::TigerLake, 12));
  CHECK(c2.start(0, CrcSource::Plane1) == CrcStatus::Ok);
  int valid = 0;
  std::thread drain([&] {
    uint32_t v;
    for (int i = 0; i < 20000; ++i) valid += c2.done(0, &v);
  });
  for (int i = 0; i < 100; ++i) (void)c2.start(0, CrcSource::Plane1);
  drain.join();
  CHECK(valid > 0 && valid <= 20000 - 2);
  r.set_dead(true);
  CHECK(crc.start(0, CrcSource::Plane1) == CrcStatus::DeviceNotAnswering);
  for (uint8_t s = 0; s <= uint8_t(CrcStatus::DeviceNotAnswering); ++s) CHECK(crc_status_name(CrcStatus(s))[0] != '?');
}

void test_vga() {
  const DisplayInfo tgl = info_of(Platform::TigerLake, 12);
  RegisterModel mmio("mmio", 0x200000), bridge("bridge", 0x100), gpu("gpu", 0x100), io("io", 0x10000);
  bridge.define(0x50).width(2);
  gpu.define(0x04).width(2);
  for (uint32_t port : {0x3C2u, 0x3C4u, 0x3C5u, 0x3CCu}) io.define(port).width(1);
  io.poke(0x3C5, 0x01);
  io.poke(0x3CC, 0x67);
  gpu.poke(0x04, 0x0006);   // I/O decode off: turned on for the sequence, restored after
  drivertest::FakeDriverTime time;
  VgaAccess access{&bridge, &gpu, &io, false};
  CHECK(disable_vga_plane(mmio, time, tgl, access) == VgaStatus::Ok);
  CHECK(io.wrote_exactly({{0x3C4, 0x01}, {0x3C5, 0x21}, {0x3C2, 0x64}}));
  CHECK(gpu.wrote_exactly({{0x04, 0x0007}, {0x04, 0x0006}}));
  CHECK(mmio.wrote_exactly({{0x41000, 1u << 31}}) && time.total_delay_us() == 300);
  CHECK(io.violations().empty() && gpu.violations().empty() && bridge.violations().empty());
  // Decode already on: the command register is left alone.
  gpu.clear_log();
  gpu.poke(0x04, 0x0007);
  CHECK(disable_vga_plane(mmio, time, tgl, access) == VgaStatus::Ok && gpu.write_count() == 0);
  // VGA_DISABLE in the host bridge.
  bridge.poke(0x50, 0x2);
  io.clear_log();
  CHECK(disable_vga_plane(mmio, time, tgl, access) == VgaStatus::DecodeOff && io.write_count() == 0);
  bridge.poke(0x50, 0);
  // Discrete without the legacy range; no I/O at all.
  DisplayInfo dg2 = info_of(Platform::Dg2, 13);
  dg2.discrete = true;
  CHECK(disable_vga_plane(mmio, time, dg2, access) == VgaStatus::NoLegacyIo && io.write_count() == 0);
  access.legacy_io_owned = true;
  gpu.clear_log();
  CHECK(disable_vga_plane(mmio, time, dg2, access) == VgaStatus::Ok && io.write_count() == 3 && gpu.write_count() == 0);
  CHECK(disable_vga_plane(mmio, time, tgl, VgaAccess{}) == VgaStatus::NoLegacyIo);
  mmio.set_dead(true);
  CHECK(disable_vga_plane(mmio, time, tgl, VgaAccess{}) == VgaStatus::DeviceNotAnswering);
  for (uint8_t s = 0; s <= uint8_t(VgaStatus::DeviceNotAnswering); ++s) CHECK(vga_status_name(VgaStatus(s))[0] != '?');
}

}  // namespace

int main() {
  test_infoframe();
  test_write();
  test_psr_and_lines();
  test_crc();
  test_vga();
  if (g_failed) {
    printf("IntelDisplaySklDipTest: %d failures\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklDipTest: all passed\n");
  return 0;
}
