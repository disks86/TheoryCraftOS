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

// Host test of the watermark clocks of docs/Hardware/AMD/SouthernSeaIslands.md 12.1 (AmdSiBandwidthClocks):
//   - the 10 kHz to kHz conversion at the 32-bit boundary;
//   - a state's levels: A from the last, B from the first, every refusal leaving the output untouched;
//   - the current clocks without DPM;
//   - the APU form (adjusted state's engine clocks, boot UMA clock), level counts 0 and past the limit;
//   - the GFX7 discrete form (enabled levels only, a count past the array, no enabled level in either table);
//   - 20000 random level sets against a reference written from 12.1 here;
//   - the result through compute_watermark: watermark B at the lowest clocks never hides less latency than A needs.
#include <stdio.h>
#include <random>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiBandwidthClocks.hpp"

using namespace hardware;
using namespace hardware::amd_si;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kLargest10khz = 429496729u;   // 4 294 967 290 kHz still fits; one more does not

WatermarkClocks sentinel() {
  WatermarkClocks c;
  c.high.sclk_khz = 11;
  c.high.mclk_khz = 12;
  c.low.sclk_khz = 13;
  c.low.mclk_khz = 14;
  return c;
}
bool is_sentinel(const WatermarkClocks& c) {
  return c.high.sclk_khz == 11 && c.high.mclk_khz == 12 && c.low.sclk_khz == 13 && c.low.mclk_khz == 14;
}

void test_conversion() {
  uint32_t khz = 5;
  CHECK(dpm_clock_to_khz(0, &khz));
  CHECK_EQ(khz, 0u);
  CHECK(dpm_clock_to_khz(80000, &khz));
  CHECK_EQ(khz, 800000u);
  CHECK(dpm_clock_to_khz(kLargest10khz, &khz));
  CHECK_EQ(khz, 4294967290u);
  khz = 5;
  CHECK(!dpm_clock_to_khz(kLargest10khz + 1, &khz));
  CHECK_EQ(khz, 5u);
  CHECK(!dpm_clock_to_khz(0xFFFFFFFFu, &khz));
  CHECK_EQ(khz, 5u);
  for (BandwidthClockStatus s : {BandwidthClockStatus::Ok, BandwidthClockStatus::NoLevels, BandwidthClockStatus::ZeroClock,
                                 BandwidthClockStatus::TooLarge}) {
    CHECK(bandwidth_clock_status_name(s) != nullptr);
  }
}

void test_levels() {
  const DpmLevelClocks three[3] = {{30000, 15000}, {60000, 90000}, {100000, 125000}};
  WatermarkClocks c = sentinel();
  CHECK(watermark_clocks_from_levels(ArrayView<const DpmLevelClocks>(three, 3), &c) == BandwidthClockStatus::Ok);
  CHECK_EQ(c.high.sclk_khz, 1000000u);
  CHECK_EQ(c.high.mclk_khz, 1250000u);
  CHECK_EQ(c.low.sclk_khz, 300000u);
  CHECK_EQ(c.low.mclk_khz, 150000u);
  // One level: both watermarks from it.
  c = sentinel();
  CHECK(watermark_clocks_from_levels(ArrayView<const DpmLevelClocks>(three + 1, 1), &c) == BandwidthClockStatus::Ok);
  CHECK_EQ(c.high.sclk_khz, 600000u);
  CHECK_EQ(c.low.sclk_khz, 600000u);
  CHECK_EQ(c.high.mclk_khz, 900000u);
  CHECK_EQ(c.low.mclk_khz, 900000u);
  // Refusals write nothing.
  c = sentinel();
  CHECK(watermark_clocks_from_levels(ArrayView<const DpmLevelClocks>(), &c) == BandwidthClockStatus::NoLevels);
  CHECK(is_sentinel(c));
  for (int which = 0; which < 4; ++which) {
    DpmLevelClocks two[2] = {{30000, 15000}, {100000, 125000}};
    uint32_t* field = which == 0 ? &two[0].sclk_10khz : which == 1 ? &two[0].mclk_10khz : which == 2 ? &two[1].sclk_10khz : &two[1].mclk_10khz;
    *field = 0;
    c = sentinel();
    CHECK(watermark_clocks_from_levels(ArrayView<const DpmLevelClocks>(two, 2), &c) == BandwidthClockStatus::ZeroClock);
    CHECK(is_sentinel(c));
    *field = kLargest10khz + 1;
    CHECK(watermark_clocks_from_levels(ArrayView<const DpmLevelClocks>(two, 2), &c) == BandwidthClockStatus::TooLarge);
    CHECK(is_sentinel(c));
    *field = kLargest10khz;
    CHECK(watermark_clocks_from_levels(ArrayView<const DpmLevelClocks>(two, 2), &c) == BandwidthClockStatus::Ok);
  }
  // A middle level does not take part (only the first and the last), even with a zero clock.
  const DpmLevelClocks middle_zero[3] = {{30000, 15000}, {0, 0}, {100000, 125000}};
  CHECK(watermark_clocks_from_levels(ArrayView<const DpmLevelClocks>(middle_zero, 3), &c) == BandwidthClockStatus::Ok);
}

void test_current() {
  WatermarkClocks c = sentinel();
  CHECK(watermark_clocks_current(80000, 120000, &c) == BandwidthClockStatus::Ok);
  CHECK_EQ(c.high.sclk_khz, 800000u);
  CHECK_EQ(c.low.sclk_khz, 800000u);
  CHECK_EQ(c.high.mclk_khz, 1200000u);
  CHECK_EQ(c.low.mclk_khz, 1200000u);
  c = sentinel();
  CHECK(watermark_clocks_current(0, 120000, &c) == BandwidthClockStatus::ZeroClock);
  CHECK(watermark_clocks_current(80000, 0, &c) == BandwidthClockStatus::ZeroClock);
  CHECK(watermark_clocks_current(kLargest10khz + 1, 1, &c) == BandwidthClockStatus::TooLarge);
  CHECK(watermark_clocks_current(1, kLargest10khz + 1, &c) == BandwidthClockStatus::TooLarge);
  CHECK(is_sentinel(c));
}

void test_kv() {
  KvPlatform platform;
  platform.boot_uma_clock_10khz = 53300;
  KvAdjustedState state;
  state.level_count = 3;
  state.levels[0].sclk_10khz = 20000;
  state.levels[1].sclk_10khz = 30000;
  state.levels[2].sclk_10khz = 40000;
  state.levels[3].sclk_10khz = 99999;   // past level_count: not used
  WatermarkClocks c = sentinel();
  CHECK(watermark_clocks_kv(state, platform, &c) == BandwidthClockStatus::Ok);
  CHECK_EQ(c.high.sclk_khz, 400000u);
  CHECK_EQ(c.low.sclk_khz, 200000u);
  CHECK_EQ(c.high.mclk_khz, 533000u);
  CHECK_EQ(c.low.mclk_khz, 533000u);
  // Every level count the structure holds.
  for (uint32_t n = 1; n <= kKvMaxStateLevels; ++n) {
    KvAdjustedState s;
    s.level_count = n;
    for (uint32_t i = 0; i < kKvMaxStateLevels; ++i) s.levels[i].sclk_10khz = 10000 * (i + 1);
    CHECK(watermark_clocks_kv(s, platform, &c) == BandwidthClockStatus::Ok);
    CHECK_EQ(c.high.sclk_khz, 100000u * n);
    CHECK_EQ(c.low.sclk_khz, 100000u);
  }
  c = sentinel();
  state.level_count = 0;
  CHECK(watermark_clocks_kv(state, platform, &c) == BandwidthClockStatus::NoLevels);
  state.level_count = kKvMaxStateLevels + 1;
  CHECK(watermark_clocks_kv(state, platform, &c) == BandwidthClockStatus::NoLevels);
  state.level_count = 0xFFFFFFFFu;
  CHECK(watermark_clocks_kv(state, platform, &c) == BandwidthClockStatus::NoLevels);
  state.level_count = 3;
  platform.boot_uma_clock_10khz = 0;
  CHECK(watermark_clocks_kv(state, platform, &c) == BandwidthClockStatus::ZeroClock);
  platform.boot_uma_clock_10khz = kLargest10khz + 1;
  CHECK(watermark_clocks_kv(state, platform, &c) == BandwidthClockStatus::TooLarge);
  CHECK(is_sentinel(c));
}

void fill(CiDpmLevels& table, std::initializer_list<uint32_t> clocks, uint32_t enabled_mask) {
  table.count = 0;
  for (uint32_t clock : clocks) {
    table.levels[table.count].value = clock;
    table.levels[table.count].enabled = (enabled_mask >> table.count) & 1;
    ++table.count;
  }
}

void test_ci() {
  static CiTables tables;
  fill(tables.sclk, {30000, 50000, 70000, 90000, 105000}, 0x1F);
  fill(tables.mclk, {15000, 60000, 125000}, 0x07);
  WatermarkClocks c = sentinel();
  CHECK(watermark_clocks_ci(tables, &c) == BandwidthClockStatus::Ok);
  CHECK_EQ(c.high.sclk_khz, 1050000u);
  CHECK_EQ(c.low.sclk_khz, 300000u);
  CHECK_EQ(c.high.mclk_khz, 1250000u);
  CHECK_EQ(c.low.mclk_khz, 150000u);
  // Disabled levels at both ends are skipped (the memory level 0 cleared while UVD runs, a capped top level).
  fill(tables.sclk, {30000, 50000, 70000, 90000, 105000}, 0x0E);
  fill(tables.mclk, {15000, 60000, 125000}, 0x06);
  CHECK(watermark_clocks_ci(tables, &c) == BandwidthClockStatus::Ok);
  CHECK_EQ(c.high.sclk_khz, 900000u);
  CHECK_EQ(c.low.sclk_khz, 500000u);
  CHECK_EQ(c.high.mclk_khz, 1250000u);
  CHECK_EQ(c.low.mclk_khz, 600000u);
  // A count past the array is bounded by it.
  fill(tables.sclk, {10000, 20000, 30000, 40000, 50000, 60000, 70000, 80000}, 0xFF);
  tables.sclk.count = 1000;
  CHECK(watermark_clocks_ci(tables, &c) == BandwidthClockStatus::Ok);
  CHECK_EQ(c.high.sclk_khz, 800000u);
  CHECK_EQ(c.low.sclk_khz, 100000u);
  // No enabled level in either table; an empty table.
  c = sentinel();
  fill(tables.sclk, {30000, 50000}, 0);
  CHECK(watermark_clocks_ci(tables, &c) == BandwidthClockStatus::NoLevels);
  fill(tables.sclk, {30000, 50000}, 3);
  fill(tables.mclk, {15000}, 0);
  CHECK(watermark_clocks_ci(tables, &c) == BandwidthClockStatus::NoLevels);
  tables.mclk.count = 0;
  CHECK(watermark_clocks_ci(tables, &c) == BandwidthClockStatus::NoLevels);
  fill(tables.mclk, {0}, 1);
  CHECK(watermark_clocks_ci(tables, &c) == BandwidthClockStatus::ZeroClock);
  fill(tables.mclk, {kLargest10khz + 1}, 1);
  CHECK(watermark_clocks_ci(tables, &c) == BandwidthClockStatus::TooLarge);
  CHECK(is_sentinel(c));
}

void test_random() {
  std::mt19937 rng(0x12C1u);
  static CiTables tables;
  for (int round = 0; round < 20000; ++round) {
    // A state's levels.
    DpmLevelClocks levels[8];
    const uint32_t n = rng() % 9;
    for (uint32_t i = 0; i < n; ++i) {
      levels[i].sclk_10khz = rng() % 4 == 0 ? rng() : rng() % 200000;
      levels[i].mclk_10khz = rng() % 4 == 0 ? rng() : rng() % 200000;
    }
    WatermarkClocks c = sentinel();
    const BandwidthClockStatus s = watermark_clocks_from_levels(ArrayView<const DpmLevelClocks>(levels, n), &c);
    if (n == 0) {
      CHECK(s == BandwidthClockStatus::NoLevels);
      CHECK(is_sentinel(c));
      continue;
    }
    const uint64_t want[4] = {levels[n - 1].sclk_10khz, levels[n - 1].mclk_10khz, levels[0].sclk_10khz, levels[0].mclk_10khz};
    bool zero = false, big = false;
    for (uint64_t w : want) {
      zero |= w == 0;
      big |= w * 10 > 0xFFFFFFFFull;
    }
    if (zero) {
      CHECK(s == BandwidthClockStatus::ZeroClock);
      CHECK(is_sentinel(c));
    } else if (big) {
      CHECK(s == BandwidthClockStatus::TooLarge);
      CHECK(is_sentinel(c));
    } else {
      CHECK(s == BandwidthClockStatus::Ok);
      CHECK_EQ(c.high.sclk_khz, want[0] * 10);
      CHECK_EQ(c.high.mclk_khz, want[1] * 10);
      CHECK_EQ(c.low.sclk_khz, want[2] * 10);
      CHECK_EQ(c.low.mclk_khz, want[3] * 10);
    }
    // The CI tables: random enabled masks.
    tables.sclk.count = rng() % 10;
    tables.mclk.count = rng() % 10;
    for (uint32_t i = 0; i < kCiGraphicsLevels; ++i) {
      tables.sclk.levels[i] = {static_cast<uint32_t>(1 + rng() % 150000), 0, (rng() & 1) != 0};
      tables.mclk.levels[i] = {static_cast<uint32_t>(1 + rng() % 150000), 0, (rng() & 1) != 0};
    }
    uint32_t ref[2][2] = {};   // [table][low, high]
    bool found[2] = {false, false};
    const CiDpmLevels* t[2] = {&tables.sclk, &tables.mclk};
    for (int k = 0; k < 2; ++k) {
      for (uint32_t i = 0; i < t[k]->count && i < kCiGraphicsLevels; ++i) {
        if (!t[k]->levels[i].enabled) continue;
        if (!found[k]) ref[k][0] = t[k]->levels[i].value;
        ref[k][1] = t[k]->levels[i].value;
        found[k] = true;
      }
    }
    c = sentinel();
    const BandwidthClockStatus cs = watermark_clocks_ci(tables, &c);
    if (!found[0] || !found[1]) {
      CHECK(cs == BandwidthClockStatus::NoLevels);
      CHECK(is_sentinel(c));
    } else {
      CHECK(cs == BandwidthClockStatus::Ok);
      CHECK_EQ(c.low.sclk_khz, ref[0][0] * 10ull);
      CHECK_EQ(c.high.sclk_khz, ref[0][1] * 10ull);
      CHECK_EQ(c.low.mclk_khz, ref[1][0] * 10ull);
      CHECK_EQ(c.high.mclk_khz, ref[1][1] * 10ull);
    }
  }
}

void test_inputs_and_watermarks() {
  const DpmLevelClocks levels[2] = {{30000, 15000}, {100000, 125000}};
  WatermarkClocks c;
  CHECK(watermark_clocks_from_levels(ArrayView<const DpmLevelClocks>(levels, 2), &c) == BandwidthClockStatus::Ok);
  const BandwidthInputs in = bandwidth_inputs(600000, 0x3000, c);
  CHECK_EQ(in.dispclk_khz, 600000u);
  CHECK_EQ(in.mc_shared_chmap, 0x3000u);
  CHECK_EQ(in.high.sclk_khz, 1000000u);
  CHECK_EQ(in.high.mclk_khz, 1250000u);
  CHECK_EQ(in.low.sclk_khz, 300000u);
  CHECK_EQ(in.low.mclk_khz, 150000u);
  // Lower clocks mean less bandwidth: watermark B's latency is at least A's, on both generations.
  DisplayMode mode;
  mode.active = true;
  mode.pixel_clock_khz = 148500;
  mode.htotal = 2200;
  mode.hactive = 1920;
  CHECK(validate_display_mode(mode));
  for (Generation g : {Generation::Gfx6, Generation::Gfx7}) {
    const Watermark a = compute_watermark(g, mode, 1, 8192, in.dispclk_khz, 4, in.high);
    const Watermark b = compute_watermark(g, mode, 1, 8192, in.dispclk_khz, 4, in.low);
    CHECK(b.latency_ns >= a.latency_ns);
  }
}

}  // namespace

int main() {
  test_conversion();
  test_levels();
  test_current();
  test_kv();
  test_ci();
  test_random();
  test_inputs_and_watermarks();
  if (g_failed) {
    printf("AmdSiBandwidthClocksTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiBandwidthClocksTest: all passed\n");
  return 0;
}
