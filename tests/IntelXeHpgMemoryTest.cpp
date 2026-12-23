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

// Host test of docs/Hardware/Intel/XeHPG.md 9.1 and 9.2 (IntelXeHpgMemory.cpp): the DG2 local-memory layout (tile size, flat-CCS base,
// GGTT store, stolen memory, WOPCM, small BAR), the Meteor Lake stolen memory (GMS codes, WOPCM, the GSC PSMI clip) and every failure path:
// local memory not initialized, a dead device, regions that do not nest, reserved size codes, a wrong platform.
#include <stdio.h>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgMemory.hpp"

using namespace hardware::intel_xehpg;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x56A0, 8, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

void test_decoders() {
  uint64_t b = 0;
  const uint64_t want[] = {1, 2, 4, 8, 0, 16, 32, 0};
  for (uint32_t code = 0; code < 8; ++code) {
    const XeHpgStatus st = decode_wopcm(uint64_t{code} << 7, &b);
    if (want[code] == 0) CHECK(st == XeHpgStatus::Invalid && b == 0);
    else CHECK(st == XeHpgStatus::Ok && b == want[code] * kMiB);
  }
  CHECK(decode_gms(0u << 8, &b) == XeHpgStatus::Ok && b == 0);
  CHECK(decode_gms(4u << 8, &b) == XeHpgStatus::Ok && b == 128 * kMiB);
  CHECK(decode_gms(5u << 8, &b) == XeHpgStatus::Invalid);
  CHECK(decode_gms(0xefu << 8, &b) == XeHpgStatus::Invalid);
  CHECK(decode_gms(0xf0u << 8, &b) == XeHpgStatus::Ok && b == 4 * kMiB);
  CHECK(decode_gms(0xfeu << 8, &b) == XeHpgStatus::Ok && b == 60 * kMiB);
  CHECK(decode_gms(0xffu << 8, &b) == XeHpgStatus::Invalid);
}

void test_dg2_layout() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  const XeHpgIdentity id = dg2();
  xehpgtest::GtRig rig(bar0, time, id, false, {0xFFFFFFFF, 0xF, 0, 0, 4});
  LocalMemoryLayout m;
  CHECK(probe_local_memory(id, bar0.regs, rig.mcr, 16 * kGiB, &m) == XeHpgStatus::Ok);
  CHECK(m.physical_bytes == 16 * kGiB && m.tile_offset == 0);
  CHECK(m.ccs_base == (15 * 1024 + 512) * kMiB && m.usable_bytes == m.ccs_base);
  CHECK(m.gsm_base == (16 * 1024 - 100) * kMiB);
  CHECK(m.stolen_base == (16 * 1024 - 60) * kMiB);
  CHECK(m.wopcm_bytes == 4 * kMiB && m.stolen_bytes == 56 * kMiB);
  CHECK(m.flat_ccs_bytes() == m.gsm_base - m.ccs_base);
  CHECK(!m.small_bar && m.cpu_visible_bytes == m.usable_bytes && m.stolen_cpu_visible);
  // A 256 MiB BAR: only the first 256 MiB can be mapped, stolen memory is out of reach.
  CHECK(probe_local_memory(id, bar0.regs, rig.mcr, 256 * kMiB, &m) == XeHpgStatus::Ok);
  CHECK(m.small_bar && m.cpu_visible_bytes == 256 * kMiB && !m.stolen_cpu_visible);
  // A second-tile offset of 16 GiB is taken off every base.
  bar0.set_local_memory(8, 16, 7 * 1024 + 512, 8 * 1024 - 100, 8 * 1024 - 60, 3);
  CHECK(probe_local_memory(id, bar0.regs, rig.mcr, 8 * kGiB, &m) == XeHpgStatus::Ok);
  CHECK(m.tile_offset == 16 * kGiB && m.stolen_base == (8 * 1024 - 60) * kMiB && m.wopcm_bytes == 8 * kMiB);
  CHECK(m.stolen_bytes == 52 * kMiB);
  // Regions out of order: GSM below the flat-CCS base.
  bar0.set_local_memory(16, 0, 16 * 1024 - 50, 16 * 1024 - 100, 16 * 1024 - 60, 2);
  CHECK(probe_local_memory(id, bar0.regs, rig.mcr, 16 * kGiB, &m) == XeHpgStatus::Invalid);
  // Stolen memory past the end of the tile.
  bar0.set_local_memory(16, 0, 15 * 1024, 16 * 1024 - 100, 16 * 1024 + 10, 2);
  CHECK(probe_local_memory(id, bar0.regs, rig.mcr, 16 * kGiB, &m) == XeHpgStatus::Invalid);
  // A WOPCM larger than what is above stolen memory.
  bar0.set_local_memory(16, 0, 15 * 1024, 16 * 1024 - 100, 16 * 1024 - 2, 2);
  CHECK(probe_local_memory(id, bar0.regs, rig.mcr, 16 * kGiB, &m) == XeHpgStatus::Invalid);
  // A reserved WOPCM code.
  bar0.set_local_memory(16, 0, 15 * 1024, 16 * 1024 - 100, 16 * 1024 - 60, 4);
  CHECK(probe_local_memory(id, bar0.regs, rig.mcr, 16 * kGiB, &m) == XeHpgStatus::Invalid);
  // No CCS base, no tile size.
  bar0.set_local_memory(16, 0, 0, 16 * 1024 - 100, 16 * 1024 - 60, 2);
  CHECK(probe_local_memory(id, bar0.regs, rig.mcr, 16 * kGiB, &m) == XeHpgStatus::Invalid);
  bar0.set_local_memory(0, 0, 15 * 1024, 16 * 1024 - 100, 16 * 1024 - 60, 2);
  CHECK(probe_local_memory(id, bar0.regs, rig.mcr, 16 * kGiB, &m) == XeHpgStatus::Invalid);
  // Not initialized.
  bar0.configure_dg2_g10();
  bar0.regs.poke(0x101010, 0);
  CHECK(probe_local_memory(id, bar0.regs, rig.mcr, 16 * kGiB, &m) == XeHpgStatus::LocalMemoryNotReady);
  CHECK(m.physical_bytes == 0);
  // Dead.
  bar0.regs.set_dead(true);
  CHECK(probe_local_memory(id, bar0.regs, rig.mcr, 16 * kGiB, &m) == XeHpgStatus::Dead);
  bar0.regs.set_dead(false);
  // Integrated parts have no local memory; DG2 has no integrated stolen memory.
  XeHpgIdentity none;
  CHECK(probe_local_memory(none, bar0.regs, rig.mcr, 16 * kGiB, &m) == XeHpgStatus::Unsupported);
  IntegratedStolenLayout s;
  CHECK(probe_integrated_stolen(id, bar0.regs, nullptr, 0, 256 * kMiB, &s) == XeHpgStatus::Unsupported);
}

void test_mtl_stolen() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_mtl();
  XeHpgIdentity id;
  CHECK(identify(0x7D55, 0, &bar0.regs, &id) == XeHpgStatus::Ok);
  xehpgtest::GtRig media(bar0, time, id, true, {}, {0x05, 0x01});
  const uint64_t bar2 = 0x4000000000ull;
  IntegratedStolenLayout s;
  CHECK(probe_integrated_stolen(id, bar0.regs, &media.uncore, bar2, 256 * kMiB, &s) == XeHpgStatus::Ok);
  CHECK(s.gms_bytes == 16 * kMiB && s.wopcm_bytes == 1 * kMiB && s.bytes == 15 * kMiB);
  CHECK(!s.clipped_by_psmi && s.cpu_visible);
  CHECK(s.device_address(0x1000) == 8 * kMiB + 0x1000);
  // The PSMI buffer inside stolen memory clips it (Wa_14019821291); low 6 bits ignored.
  const uint64_t psmi = bar2 + 8 * kMiB + 10 * kMiB;
  bar0.regs.poke(xehpgtest::kMedia + 0x880c, (psmi & 0xFFFFFFFF) | 0x3F);
  bar0.regs.poke(xehpgtest::kMedia + 0x8810, psmi >> 32);
  CHECK(probe_integrated_stolen(id, bar0.regs, &media.uncore, bar2, 256 * kMiB, &s) == XeHpgStatus::Ok);
  CHECK(s.clipped_by_psmi && s.bytes == 10 * kMiB && s.psmi_base == psmi);
  // Outside the range: not clipped.
  bar0.regs.poke(xehpgtest::kMedia + 0x880c, 0x1000);
  bar0.regs.poke(xehpgtest::kMedia + 0x8810, 0);
  CHECK(probe_integrated_stolen(id, bar0.regs, &media.uncore, bar2, 256 * kMiB, &s) == XeHpgStatus::Ok && !s.clipped_by_psmi);
  // A BAR too small to hold it.
  CHECK(probe_integrated_stolen(id, bar0.regs, &media.uncore, bar2, 16 * kMiB, &s) == XeHpgStatus::Ok && !s.cpu_visible);
  // Without the media GT the clip is skipped.
  CHECK(probe_integrated_stolen(id, bar0.regs, nullptr, bar2, 256 * kMiB, &s) == XeHpgStatus::Ok && s.bytes == 15 * kMiB);
  // GGMS other than 3.
  bar0.regs.poke(0x108040, (0xf3u << 8) | (2u << 6));
  CHECK(probe_integrated_stolen(id, bar0.regs, nullptr, bar2, 256 * kMiB, &s) == XeHpgStatus::Invalid);
  // A reserved GMS code.
  bar0.regs.poke(0x108040, (0x10u << 8) | (3u << 6));
  CHECK(probe_integrated_stolen(id, bar0.regs, nullptr, bar2, 256 * kMiB, &s) == XeHpgStatus::Invalid);
  // A WOPCM larger than stolen memory (4 MiB of stolen, 8 MiB WOPCM).
  bar0.regs.poke(0x108040, (0xf0u << 8) | (3u << 6));
  bar0.regs.poke(0x1082c0, 3u << 7);
  CHECK(probe_integrated_stolen(id, bar0.regs, nullptr, bar2, 256 * kMiB, &s) == XeHpgStatus::Invalid);
  // A dead device.
  bar0.regs.set_dead(true);
  CHECK(probe_integrated_stolen(id, bar0.regs, nullptr, bar2, 256 * kMiB, &s) == XeHpgStatus::Dead);
  CHECK(s.bytes == 0);
}

}  // namespace

int main() {
  test_decoders();
  test_dg2_layout();
  test_mtl_stolen();
  if (g_failed) {
    printf("IntelXeHpgMemoryTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgMemoryTest: all passed\n");
  return 0;
}
