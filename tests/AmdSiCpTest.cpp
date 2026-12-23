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

// Host test of the RLC start (docs/Hardware/AMD/SouthernSeaIslands.md section 7.7) and the CP microcode load (7.8) against FakeAmdSiGpu:
// the exact register sequences of GFX6 (DDR3 with load balancing, GDDR5 without), GFX7 Bonaire (RLC_DRIVER_DMA_STATUS) and Kaveri (APU RLC
// size, second MEC from mec2 or from the MEC image), the serdes waits per SE / SH and their time-out, the gating hook between reset and the
// RLC registers, the version words of new-format files on GFX7, and missing or empty images (nothing written).
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRlc.hpp"

using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;
using hardware::driver::MemoryFirmwareSource;
using Write = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;

void put32(Bytes& b, uint64_t at, uint32_t v) {
  if (b.size() < at + 4) b.resize(at + 4);
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

// The 8.2 container: size 0, header size 4, version 8 (major, minor), ip version 12, ucode_version 16, payload size 20, payload offset 24, the
// type fields from 32, payload words `base` + i.
Bytes container(const std::vector<uint32_t>& fields, uint32_t payload_words, uint32_t ucode_version, uint32_t base) {
  Bytes b(0x100, 0);
  put32(b, 4, 32 + 4 * static_cast<uint32_t>(fields.size()));
  put32(b, 8, 1);
  put32(b, 12, 6);
  put32(b, 16, ucode_version);
  put32(b, 20, payload_words * 4);
  put32(b, 24, 0x100);
  for (uint32_t i = 0; i < fields.size(); ++i) put32(b, 32 + 4 * i, fields[i]);
  for (uint32_t i = 0; i < payload_words; ++i) put32(b, 0x100 + 4 * i, base + i);
  put32(b, 0, static_cast<uint32_t>(b.size()));
  return b;
}

// A legacy file: big-endian words `base` + i.
Bytes legacy(uint32_t words, uint32_t base) {
  Bytes b(uint64_t{words} * 4);
  for (uint32_t i = 0; i < words; ++i) {
    const uint32_t v = base + i;
    b[4 * i] = static_cast<uint8_t>(v >> 24);
    b[4 * i + 1] = static_cast<uint8_t>(v >> 16);
    b[4 * i + 2] = static_cast<uint8_t>(v >> 8);
    b[4 * i + 3] = static_cast<uint8_t>(v);
  }
  return b;
}

struct Files {
  std::vector<std::string> names;
  std::vector<Bytes> data;
  std::vector<MemoryFirmwareSource::Image> images;
  void add(const std::string& name, Bytes bytes) {
    names.push_back(name);
    data.push_back(std::move(bytes));
  }
  MemoryFirmwareSource source() {
    images.clear();
    for (uint64_t i = 0; i < names.size(); ++i) {
      images.push_back({StringView(names[i].c_str(), names[i].size()), ConstByteView(data[i].data(), data[i].size())});
    }
    return MemoryFirmwareSource(ArrayView<const MemoryFirmwareSource::Image>(images.data(), images.size()));
  }
};

struct Gating final : IAmdSiRlcGating {
  FakeAmdSiGpu* gpu = nullptr;
  uint64_t writes_at_call = 0;
  int calls = 0;
  void init_gating() override {
    ++calls;
    writes_at_call = gpu->bar.write_count();
  }
};

// --- RLC ---

std::vector<Write> rlc_stop_gfx6() { return {{0xC300, 0}, {0xC1A8, 0x80000000}}; }

void test_rlc_gfx6(uint32_t misc0, bool ddr3) {
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  AmdSiFirmwareImage image(allocator);
  const Bytes file = legacy(2048, 0x30000000);
  CHECK(image.parse(Chip::Tahiti, FirmwareKind::Rlc, FirmwareSet::RadeonLegacy, ConstByteView(file.data(), file.size())) == FirmwareError::None);
  gpu.bar.poke(0xC1A8, 0x80180000);   // ring 0 interrupt enable and both context interrupts on
  Gating gating;
  gating.gpu = &gpu;
  AmdSiRlc rlc(access, Chip::Tahiti);
  const uint64_t delays = time.delay_count();
  const RlcStartResult r = rlc.start(image, misc0, &gating);
  CHECK(r.status == RlcStartStatus::Started);
  CHECK(r.stop.serdes_idle);
  CHECK_EQ(r.load_balancing, ddr3);
  CHECK_EQ(r.words, 2048);
  std::vector<Write> w = rlc_stop_gfx6();
  w.insert(w.end(), {{0x8020, 4}, {0x8020, 0}});
  const uint64_t gating_at = w.size();
  w.insert(w.end(), {{0xC304, 0}, {0xC308, 0}, {0xC30C, 0}, {0xC314, 0xFFFFFFFF}, {0xC318, 0}, {0xC41C, 0xFFFFFFFF}, {0xC344, 0}, {0xC348, 0}});
  for (uint32_t i = 0; i < 2048; ++i) {
    w.push_back({0xC32C, i});
    w.push_back({0xC330, 0x30000000u + i});
  }
  w.push_back({0xC32C, 0});
  if (ddr3) {
    w.push_back({0xC30C, 1});
  } else {
    w.insert(w.end(), {{0xC30C, 0}, {0x802C, 0xE0000000}, {0x9354, 0xFF}, {0x802C, 0xE0000000}});
  }
  w.insert(w.end(), {{0xC300, 1}, {0xC1A8, 0x80180000}});
  CHECK(gpu.bar.wrote_exactly(w));
  CHECK_EQ(gating.calls, 1);
  CHECK_EQ(gating.writes_at_call, gating_at);
  // Two 50 us settles of the reset and one after the enable, besides the serdes polls (which found idle at once).
  CHECK_EQ(time.delay_count() - delays, 3);
  CHECK(rlc.running());
}

std::vector<Write> rlc_gfx7_prefix(uint32_t ses, uint32_t shs) {
  std::vector<Write> w = {{0xC300, 0}, {0xC1A8, 0}};
  w.push_back({0x30800, AmdSiRegisterAccess::grbm_index_value(0, 0)});
  for (uint32_t se = 0; se < ses; ++se) {
    for (uint32_t sh = 0; sh < shs; ++sh) w.push_back({0x30800, AmdSiRegisterAccess::grbm_index_value(se, sh)});
  }
  w.push_back({0x30800, 0xE0000000});
  w.insert(w.end(), {{0xC424, 0x100}, {0x8020, 4}, {0x8020, 0}});
  w.insert(w.end(), {{0xC36C, 0}, {0xC348, 0x8000}, {0x30800, 0xE0000000}, {0xC43C, 0xFFFFFFFF}, {0xC444, 0x00600408}, {0xC364, 0x80000004},
                     {0x30800, 0xE0000000}, {0xC30C, 0}, {0xC39C, 0}});
  return w;
}

void test_rlc_gfx7(Chip chip, bool new_format) {
  FakeAmdSiGpu gpu(Gen::Gfx7);
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
  AmdSiFirmwareImage image(allocator);
  const uint32_t words = chip_info(chip).apu ? 2560 : 2048;
  const Bytes file = new_format ? container({1, 0, 0, 0, 0}, 16, 0x77, 0x40000000) : legacy(words, 0x40000000);
  CHECK(image.parse(chip, FirmwareKind::Rlc, new_format ? FirmwareSet::Amdgpu : FirmwareSet::RadeonLegacy, ConstByteView(file.data(), file.size())) ==
        FirmwareError::None);
  gpu.bar.poke(0xC424, 0x103);   // CGCG and CGLS on: cleared after the stop
  AmdSiRlc rlc(access, chip);
  const RlcStartResult r = rlc.start(image, 0xB0000000, nullptr);   // DDR3 does not matter on GFX7
  CHECK(r.status == RlcStartStatus::Started);
  CHECK(!r.load_balancing);
  const Geometry& g = chip_info(chip).geometry;
  std::vector<Write> w = rlc_gfx7_prefix(g.shader_engines, g.shs_per_se);
  w.push_back({0xC388, 0});
  const uint32_t n = new_format ? 16 : words;
  for (uint32_t i = 0; i < n; ++i) w.push_back({0xC38C, 0x40000000u + i});
  w.push_back({0xC388, new_format ? 0x77u : 0u});
  w.push_back({0xC364, 0x80000004});
  if (chip == Chip::Bonaire) w.push_back({0xC378, 0});
  w.insert(w.end(), {{0xC300, 1}, {0xC1A8, 0x180000}});
  CHECK(gpu.bar.wrote_exactly(w));
}

void test_rlc_failures() {
  FakeAmdSiGpu gpu(Gen::Gfx7);
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
  AmdSiRlc rlc(access, Chip::Kaveri);
  // No image: nothing written.
  AmdSiFirmwareImage empty(allocator);
  CHECK(rlc.start(empty, 0, nullptr).status == RlcStartStatus::NoFirmware);
  CHECK_EQ(gpu.bar.write_count(), 0);
  // An image of another kind is no RLC image either.
  AmdSiFirmwareImage pfp(allocator);
  const Bytes file = container({1, 0, 0}, 8, 1, 0);
  CHECK(pfp.parse(Chip::Kaveri, FirmwareKind::Pfp, FirmwareSet::Amdgpu, ConstByteView(file.data(), file.size())) == FirmwareError::None);
  CHECK(rlc.start(pfp, 0, nullptr).status == RlcStartStatus::NoFirmware);
  CHECK_EQ(gpu.bar.write_count(), 0);
  // An RLC container with an empty payload.
  AmdSiFirmwareImage hollow(allocator);
  const Bytes none = container({1, 0, 0, 0, 0}, 0, 1, 0);
  if (hollow.parse(Chip::Kaveri, FirmwareKind::Rlc, FirmwareSet::Amdgpu, ConstByteView(none.data(), none.size())) == FirmwareError::None) {
    CHECK(rlc.start(hollow, 0, nullptr).status == RlcStartStatus::BadSize);
    CHECK_EQ(gpu.bar.write_count(), 0);
  }
  // Serdes masters that stay busy: the wait times out, the drivers carry on, the result says so.
  gpu.bar.poke(0xC484, 1);
  const RlcStopResult s = rlc.stop();
  CHECK(!s.serdes_idle);
  gpu.bar.poke(0xC484, 0);
  gpu.bar.poke(0xC488, 1u << 17);   // TC0 master busy
  CHECK(!rlc.stop().serdes_idle);
  gpu.bar.poke(0xC488, 1u << 20);   // a bit the wait does not look at
  CHECK(rlc.stop().serdes_idle);
  // GFX6: one busy serdes register.
  FakeAmdSiGpu gpu6(Gen::Gfx6);
  AmdSiRegisterAccess access6(gpu6.bar, Generation::Gfx6, time);
  AmdSiRlc rlc6(access6, Chip::Oland);
  gpu6.bar.poke(0xC468, 0x10);
  CHECK(!rlc6.stop().serdes_idle);
  CHECK(rlc_load_balancing(Generation::Gfx6, 0xB0000000));
  CHECK(!rlc_load_balancing(Generation::Gfx6, 0x50000000));
  CHECK(!rlc_load_balancing(Generation::Gfx7, 0xB0000000));
}

// --- CP microcode ---

void test_cp_gfx6_legacy() {
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  Files f;
  f.add("radeon/TAHITI_pfp.bin", legacy(2144, 0x01000000));
  f.add("radeon/TAHITI_me.bin", legacy(2144, 0x02000000));
  f.add("radeon/TAHITI_ce.bin", legacy(2144, 0x03000000));
  f.add("radeon/TAHITI_rlc.bin", legacy(2048, 0x04000000));
  MemoryFirmwareSource source = f.source();
  AmdSiFirmware firmware(allocator);
  FirmwareSelection s;
  s.chip = Chip::Tahiti;
  CHECK(firmware.load(source, s, true).error == FirmwareError::None);
  AmdSiCp cp(access, Chip::Tahiti);
  const CpLoadResult r = cp.load(firmware);
  CHECK(r.status == CpLoadStatus::Loaded);
  CHECK_EQ(r.pfp_words, 2144);
  CHECK_EQ(r.mec_words, 0);
  std::vector<Write> w = {{0x86D8, 0x15000000}, {0x8540, 0}};
  const auto image = [&](uint32_t addr, uint32_t data, uint32_t base) {
    w.push_back({addr, 0});
    for (uint32_t i = 0; i < 2144; ++i) w.push_back({data, base + i});
    w.push_back({addr, 0});
  };
  image(0xC150, 0xC154, 0x01000000);
  image(0xC168, 0xC16C, 0x03000000);
  image(0xC15C, 0xC160, 0x02000000);
  w.insert(w.end(), {{0xC150, 0}, {0xC168, 0}, {0xC15C, 0}, {0xC158, 0}});
  CHECK(gpu.bar.wrote_exactly(w));
}

void test_cp_gfx7(Chip chip, bool with_mec2) {
  FakeAmdSiGpu gpu(Gen::Gfx7);
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
  const std::string prefix = std::string("amdgpu/") + chip_info(chip).firmware + "_";
  Files f;
  f.add(prefix + "pfp.bin", container({1, 0, 0}, 4, 0x11, 0x01000000));
  f.add(prefix + "me.bin", container({1, 0, 0}, 4, 0x12, 0x02000000));
  f.add(prefix + "ce.bin", container({1, 0, 0}, 4, 0x13, 0x03000000));
  f.add(prefix + "mec.bin", container({1, 0, 0}, 6, 0x14, 0x05000000));
  if (with_mec2) f.add(prefix + "mec2.bin", container({1, 0, 0}, 5, 0x15, 0x06000000));
  f.add(prefix + "rlc.bin", container({1, 0, 0, 0, 0}, 4, 0x16, 0x04000000));
  f.add(prefix + "sdma.bin", container({9, 1, 2, 3}, 8, 0x17, 0x07000000));
  MemoryFirmwareSource source = f.source();
  AmdSiFirmware firmware(allocator);
  FirmwareSelection s;
  s.chip = chip;
  CHECK(firmware.load(source, s, true).error == FirmwareError::None);
  AmdSiCp cp(access, chip);
  const CpLoadResult r = cp.load(firmware);
  CHECK(r.status == CpLoadStatus::Loaded);
  const bool kaveri = chip == Chip::Kaveri;
  std::vector<Write> w = {{0x86D8, 0x15000000}, {0x8234, 0x50000000}};
  const auto image = [&](uint32_t addr, uint32_t data, uint32_t base, uint32_t words, uint32_t version) {
    w.push_back({addr, 0});
    for (uint32_t i = 0; i < words; ++i) w.push_back({data, base + i});
    w.push_back({addr, version});
  };
  image(0xC150, 0xC154, 0x01000000, 4, 0x11);
  image(0xC168, 0xC16C, 0x03000000, 4, 0x13);
  image(0xC15C, 0xC160, 0x02000000, 4, 0x12);
  image(0xC170, 0xC174, 0x05000000, 6, 0x14);
  if (kaveri) {
    if (with_mec2) {
      image(0xC178, 0xC17C, 0x06000000, 5, 0x15);
    } else {
      image(0xC178, 0xC17C, 0x05000000, 6, 0x14);   // the MEC image again (7.8 step 5)
    }
  }
  CHECK(gpu.bar.wrote_exactly(w));
  CHECK_EQ(r.mec2_words, kaveri ? (with_mec2 ? 5 : 6) : 0);
}

void test_cp_failures() {
  FakeAmdSiGpu gpu(Gen::Gfx7);
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
  AmdSiFirmware firmware(allocator);   // nothing loaded
  AmdSiCp cp(access, Chip::Bonaire);
  const CpLoadResult r = cp.load(firmware);
  CHECK(r.status == CpLoadStatus::MissingImage);
  CHECK(r.missing == FirmwareKind::Pfp);
  CHECK_EQ(gpu.bar.write_count(), 0);
  // Halt and un-halt on their own.
  cp.halt_graphics(true);
  cp.halt_compute(true);
  cp.halt_compute(false);
  cp.halt_graphics(false);
  CHECK(gpu.bar.wrote_exactly({{0x86D8, 0x15000000}, {0x8234, 0x50000000}, {0x8234, 0}, {0x86D8, 0}}));
  // GFX6 has no MEC: halt_compute writes nothing; halting the graphics engines clears SCRATCH_UMSK.
  FakeAmdSiGpu gpu6(Gen::Gfx6);
  AmdSiRegisterAccess access6(gpu6.bar, Generation::Gfx6, time);
  AmdSiCp cp6(access6, Chip::Pitcairn);
  cp6.halt_compute(true);
  cp6.halt_graphics(true);
  CHECK(gpu6.bar.wrote_exactly({{0x86D8, 0x15000000}, {0x8540, 0}}));
  CHECK(strcmp(cp_load_status_name(CpLoadStatus::Loaded), "loaded") == 0);
  CHECK(strcmp(rlc_start_status_name(RlcStartStatus::Started), "started") == 0);
}

}  // namespace

int main() {
  test_rlc_gfx6(0x50000000, false);   // GDDR5
  test_rlc_gfx6(0xB0000000, true);    // DDR3
  test_rlc_gfx7(Chip::Bonaire, false);
  test_rlc_gfx7(Chip::Hawaii, true);
  test_rlc_gfx7(Chip::Kaveri, false);
  test_rlc_gfx7(Chip::Mullins, true);
  test_rlc_failures();
  test_cp_gfx6_legacy();
  test_cp_gfx7(Chip::Bonaire, false);
  test_cp_gfx7(Chip::Kaveri, true);
  test_cp_gfx7(Chip::Kaveri, false);
  test_cp_failures();
  if (g_failed != 0) {
    printf("AmdSiCpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiCpTest: all passed\n");
  return 0;
}
