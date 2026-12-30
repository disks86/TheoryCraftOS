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

// Host test of the DPM clock limits and switching rules (docs/Hardware/AMD/SouthernSeaIslands.md section 16, SouthernSeaIslands.Dpm.md
// 1.1 and 1.3 items 1-2):
//   - the board caps of every row of section 16 worked out by hand, both rule sets, and every (chip, device, revision) of the ID table
//     against the rows written out again as a list of conditions here;
//   - the caps applied to levels (only the levels above a cap change, 0 = no cap);
//   - the switching rules over every display combination;
//   - the memory density over every MC_ARB_RAMCFG field value and both widths, read through the MC_SEQ_IO_DEBUG pair of FakeAmdSiGpu;
//   - the stutter threshold with each condition of the 0x6819 quirk broken in turn.
#include <stdio.h>
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDpmLimits.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

void test_caps_by_hand() {
  // Hainan.
  DpmBoardCaps c = dpm_board_caps(Chip::Hainan, 0x6660, 0x00, DpmRules::Radeon);
  CHECK_EQ(c.max_sclk_10khz, 75000);
  CHECK_EQ(c.max_mclk_10khz, 0);
  c = dpm_board_caps(Chip::Hainan, 0x6663, 0x81, DpmRules::Radeon);
  CHECK_EQ(c.max_sclk_10khz, 75000);
  c = dpm_board_caps(Chip::Hainan, 0x6663, 0xC3, DpmRules::Amdgpu);
  CHECK_EQ(c.max_sclk_10khz, 60000);
  CHECK_EQ(c.max_mclk_10khz, 80000);
  c = dpm_board_caps(Chip::Hainan, 0x6665, 0x00, DpmRules::Radeon);
  CHECK_EQ(c.max_sclk_10khz, 60000);
  CHECK_EQ(c.max_mclk_10khz, 80000);
  c = dpm_board_caps(Chip::Hainan, 0x666F, 0x00, DpmRules::Radeon);
  CHECK_EQ(c.max_sclk_10khz, 80000);
  CHECK_EQ(c.max_mclk_10khz, 95000);
  c = dpm_board_caps(Chip::Hainan, 0x666F, 0x01, DpmRules::Radeon);
  CHECK_EQ(c.max_sclk_10khz, 75000);
  CHECK_EQ(c.max_mclk_10khz, 0);
  c = dpm_board_caps(Chip::Hainan, 0x6663, 0x00, DpmRules::Radeon);
  CHECK_EQ(c.max_sclk_10khz, 0);
  // Oland.
  for (uint8_t rev : {0xC7, 0x80, 0x81, 0x83, 0x87}) {
    c = dpm_board_caps(Chip::Oland, 0x6610, rev, DpmRules::Amdgpu);
    CHECK_EQ(c.max_sclk_10khz, 75000);
    CHECK(!c.tdp_override);
  }
  CHECK_EQ(dpm_board_caps(Chip::Oland, 0x6604, 0, DpmRules::Radeon).max_sclk_10khz, 75000);
  CHECK_EQ(dpm_board_caps(Chip::Oland, 0x6605, 0, DpmRules::Radeon).max_sclk_10khz, 75000);
  CHECK_EQ(dpm_board_caps(Chip::Oland, 0x6610, 0, DpmRules::Radeon).max_sclk_10khz, 0);
  // 0x6611 revision 0x87: radeon's 750 MHz, amdgpu's 780 MHz and TDP limits.
  c = dpm_board_caps(Chip::Oland, 0x6611, 0x87, DpmRules::Radeon);
  CHECK_EQ(c.max_sclk_10khz, 75000);
  CHECK(!c.tdp_override);
  c = dpm_board_caps(Chip::Oland, 0x6611, 0x87, DpmRules::Amdgpu);
  CHECK_EQ(c.max_sclk_10khz, 78000);
  CHECK_EQ(c.max_mclk_10khz, 0);
  CHECK(c.tdp_override);
  CHECK_EQ(c.tdp_limit_w, 32);
  CHECK_EQ(c.near_tdp_limit_w, 28);
  CHECK_EQ(dpm_board_caps(Chip::Oland, 0x6611, 0x81, DpmRules::Amdgpu).max_sclk_10khz, 75000);
  // Other chips: never.
  CHECK_EQ(dpm_board_caps(Chip::Tahiti, 0x6660, 0xC3, DpmRules::Amdgpu).max_sclk_10khz, 0);
  CHECK_EQ(dpm_board_caps(Chip::Bonaire, 0x6604, 0x87, DpmRules::Amdgpu).max_sclk_10khz, 0);
}

// The rows of section 16 again, as a list of conditions in the order the table lists them.
DpmBoardCaps expected_caps(Chip chip, uint16_t d, uint8_t r, DpmRules rules) {
  DpmBoardCaps c;
  struct Row {
    bool match;
    uint32_t sclk, mclk;
  };
  const Row hainan[] = {
      {chip == Chip::Hainan && (r == 0x81 || r == 0xC3 || d == 0x6660 || d == 0x6664 || d == 0x6665 || d == 0x6667 || d == 0x666F), 75000, 0},
      {chip == Chip::Hainan && (r == 0xC3 || d == 0x6665), 60000, 80000},
      {chip == Chip::Hainan && d == 0x666F && r == 0, 80000, 95000},
  };
  for (const Row& row : hainan) {
    if (!row.match) continue;
    c.max_sclk_10khz = row.sclk;
    if (row.mclk) c.max_mclk_10khz = row.mclk;
  }
  const bool oland_list = chip == Chip::Oland && (r == 0xC7 || r == 0x80 || r == 0x81 || r == 0x83 || r == 0x87 || d == 0x6604 || d == 0x6605);
  const bool oland_6611 = chip == Chip::Oland && rules == DpmRules::Amdgpu && d == 0x6611 && r == 0x87;
  if (oland_6611) {
    c.max_sclk_10khz = 78000;
    c.tdp_override = true;
    c.tdp_limit_w = 32;
    c.near_tdp_limit_w = 28;
  } else if (oland_list) {
    c.max_sclk_10khz = 75000;
  }
  return c;
}

void test_caps_sweep() {
  uint32_t capped = 0;
  for (uint32_t c = 0; c < kChipCount; ++c) {
    for (uint32_t d = 0x6600; d < 0x6700; ++d) {
      for (uint32_t r = 0; r < 256; ++r) {
        for (DpmRules rules : {DpmRules::Radeon, DpmRules::Amdgpu}) {
          const Chip chip = static_cast<Chip>(c);
          const DpmBoardCaps got = dpm_board_caps(chip, static_cast<uint16_t>(d), static_cast<uint8_t>(r), rules);
          const DpmBoardCaps want = expected_caps(chip, static_cast<uint16_t>(d), static_cast<uint8_t>(r), rules);
          if (got.max_sclk_10khz != want.max_sclk_10khz || got.max_mclk_10khz != want.max_mclk_10khz || got.tdp_override != want.tdp_override ||
              got.tdp_limit_w != want.tdp_limit_w || got.near_tdp_limit_w != want.near_tdp_limit_w) {
            printf("FAILED caps chip %u device 0x%x revision 0x%x\n", c, d, r);
            ++g_failed;
          }
          capped += got.max_sclk_10khz != 0;
        }
      }
    }
  }
  CHECK(capped > 0);
}

void test_apply() {
  DpmLevelClocks levels[5] = {{30000, 15000}, {60000, 80000}, {75000, 90000}, {90000, 125000}, {100000, 125000}};
  DpmBoardCaps caps;
  caps.max_sclk_10khz = 75000;
  caps.max_mclk_10khz = 95000;
  CHECK_EQ(apply_board_caps(ArrayView<DpmLevelClocks>(levels), caps), 2);
  const DpmLevelClocks want[5] = {{30000, 15000}, {60000, 80000}, {75000, 90000}, {75000, 95000}, {75000, 95000}};
  for (uint32_t i = 0; i < 5; ++i) {
    CHECK_EQ(levels[i].sclk_10khz, want[i].sclk_10khz);
    CHECK_EQ(levels[i].mclk_10khz, want[i].mclk_10khz);
  }
  // Only an engine cap: memory clocks stay.
  DpmLevelClocks more[2] = {{80000, 150000}, {70000, 160000}};
  DpmBoardCaps sclk_only;
  sclk_only.max_sclk_10khz = 75000;
  CHECK_EQ(apply_board_caps(ArrayView<DpmLevelClocks>(more), sclk_only), 1);
  CHECK_EQ(more[0].sclk_10khz, 75000);
  CHECK_EQ(more[0].mclk_10khz, 150000);
  CHECK_EQ(more[1].mclk_10khz, 160000);
  // No caps: nothing changes; an empty view is fine.
  CHECK_EQ(apply_board_caps(ArrayView<DpmLevelClocks>(more), DpmBoardCaps{}), 0);
  CHECK_EQ(more[1].sclk_10khz, 70000);
  CHECK_EQ(apply_board_caps(ArrayView<DpmLevelClocks>(), caps), 0);
}

void test_switching() {
  const uint32_t clocks[] = {0, 148500, 297000, 297001, 594000};
  CHECK_EQ(high_pixel_clock_count(ArrayView<const uint32_t>(clocks)), 2);
  CHECK_EQ(high_pixel_clock_count(ArrayView<const uint32_t>()), 0);
  for (uint32_t c = 0; c < kChipCount; ++c) {
    const Chip chip = static_cast<Chip>(c);
    for (uint32_t active = 0; active < 4; ++active) {
      for (uint32_t high = 0; high <= active; ++high) {
        for (int shortv = 0; shortv < 2; ++shortv) {
          for (int uvd = 0; uvd < 2; ++uvd) {
            DpmDisplayConfig d;
            d.active_displays = active;
            d.high_pixel_clock_displays = high;
            d.vblank_too_short = shortv != 0;
            const DpmSwitching s = dpm_switching(chip, d, uvd != 0);
            const bool mclk = !(active > 1 || high > 0 || shortv || uvd);
            const bool sclk = !(uvd || (chip == Chip::Oland && high > 1));
            CHECK(s.mclk == mclk);
            CHECK(s.sclk == sclk);
          }
        }
      }
    }
  }
}

void test_density() {
  // Every field value against the formula written out as products.
  for (uint32_t ramcfg = 0; ramcfg < 256; ++ramcfg) {
    for (uint32_t io = 0; io < 4; ++io) {
      const uint32_t rows = 1u << (((ramcfg >> 3) & 7) + 10);
      const uint32_t cols = 1u << (((ramcfg >> 6) & 3) + 8);
      const uint32_t banks = 1u << ((ramcfg & 3) + 2);
      const uint64_t want = uint64_t{rows} * cols * banks / (1u << 20) * ((io & 2) ? 16 : 32);
      CHECK_EQ(memory_density(ramcfg | 0xFFFFFF00u, io | 0xFFFFFFF0u), want);
    }
  }
  // 0x400 (the quirk's density): 4096 rows (bits 5:3 = 2), 1024 columns (bits 7:6 = 2), 8 banks (bits 1:0 = 1), 32 wide... = 32 * 32.
  CHECK_EQ(memory_density((2u << 3) | (2u << 6) | 1u, 0), 0x400);
  // Through the registers: MC_ARB_RAMCFG and MC I/O debug register 0xB behind the pair.
  for (Gen gen : {Gen::Gfx6, Gen::Gfx7}) {
    drivertest::FakeDriverTime time;
    FakeAmdSiGpu gpu(gen);
    AmdSiRegisterAccess access(gpu.bar, gen == Gen::Gfx6 ? Generation::Gfx6 : Generation::Gfx7, time);
    uint32_t selected = 0;
    gpu.bar.define(0x2A44).on_write([&](uint64_t v) { selected = static_cast<uint32_t>(v); });
    gpu.bar.define(0x2A48).on_read([&](uint64_t) { return uint64_t{selected == 0xB ? 0x2u : 0xFFFFFFFFu}; });
    gpu.bar.poke(0x2760, (2u << 3) | (2u << 6) | 1u);
    uint32_t density = 0;
    CHECK(read_memory_density(access, &density));
    CHECK_EQ(density, 0x200);   // width 16
    CHECK(!read_memory_density(access, nullptr));
  }
}

void test_stutter() {
  const uint32_t misc0 = (5u << 28) | (1u << 12) | (3u << 8);
  CHECK_EQ(mclk_stutter_threshold(0x6819, misc0, 0x400, true), 0);
  CHECK_EQ(mclk_stutter_threshold(0x6819, misc0 | 0x00FF00FFu, 0x400, true), 0);   // the other bits do not matter
  CHECK_EQ(mclk_stutter_threshold(0x6818, misc0, 0x400, true), 40000);
  CHECK_EQ(mclk_stutter_threshold(0x6819, (6u << 28) | (1u << 12) | (3u << 8), 0x400, true), 40000);
  CHECK_EQ(mclk_stutter_threshold(0x6819, (5u << 28) | (2u << 12) | (3u << 8), 0x400, true), 40000);
  CHECK_EQ(mclk_stutter_threshold(0x6819, (5u << 28) | (1u << 12) | (2u << 8), 0x400, true), 40000);
  CHECK_EQ(mclk_stutter_threshold(0x6819, misc0, 0x200, true), 40000);
  CHECK_EQ(mclk_stutter_threshold(0x6818, 0, 0, false), 0);   // stutter mode not used
}

}  // namespace

int main() {
  test_caps_by_hand();
  test_caps_sweep();
  test_apply();
  test_switching();
  test_density();
  test_stutter();
  if (g_failed) {
    printf("AmdSiDpmLimitsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiDpmLimitsTest: all passed\n");
  return 0;
}
