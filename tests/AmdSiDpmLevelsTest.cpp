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

// Host test of the GFX6 per-level DPM arithmetic (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md 1.4 steps 2-5, 1.5, 1.6, 1.7):
//   - the engine-PLL words worked out by hand, with and without spread spectrum, the bits outside the fields kept, every refusal;
//   - mcFlags over every condition, the ratio index at every boundary of the three ranges against the formulas, strobeMode, the DLL
//     state of both memory types;
//   - r600_calculate_at by hand, against a floating-point model of the same formula over a sweep, the fallback, and the aT / bSP /
//     displayWatermark / arbRefreshState / flags of states of one to five levels worked out by hand;
//   - the refresh rate by hand, every NOOFROWS and refresh code, both refusals;
//   - SPLL entries, and the whole 256-entry table of a 27 MHz reference (every entry built and fitting).
#include <math.h>
#include <stdio.h>
#include <random>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDpmLevels.hpp"

using namespace hardware;
using namespace hardware::amd_si;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

void test_sclk() {
  SpllWords initial;
  initial.func_cntl = 0xFFFFFFFFu;
  initial.func_cntl_2 = 0xFFFFFFFFu;
  initial.func_cntl_3 = 0x0FFFFFFFu;
  initial.func_cntl_4 = 0x12345678u;
  initial.spread = 0xFFFF0000u;
  initial.spread_2 = 0xFC000000u;
  SclkParams p;
  // 300 MHz from a 27 MHz reference, ref_div 1 (r = 2), post divider 4: fbdiv = 30000 * 2 * 4 * 16384 / 2700 = 1456355.
  CHECK(sclk_params(30000, 2700, 1, 4, initial, nullptr, &p) == DpmLevelStatus::Ok);
  CHECK_EQ(p.fbdiv, 1456355);
  CHECK_EQ(p.words.func_cntl, (0xFFFFFFFFu & ~((0x3Fu << 4) | (0x7Fu << 20))) | (1u << 4) | (4u << 20));
  CHECK_EQ(p.words.func_cntl_2, (0xFFFFFFFFu & ~0x1FFu) | 2u);
  CHECK_EQ(p.words.func_cntl_3, (0x0FFFFFFFu & ~0x03FFFFFFu) | 1456355u | (1u << 28));
  CHECK_EQ(p.words.func_cntl_4, 0x12345678u);
  CHECK_EQ(p.words.spread, 0xFFFF0000u);
  CHECK_EQ(p.words.spread_2, 0xFC000000u);
  CHECK_EQ(p.clk_s, 0);
  // Spread: rate 30, 0.5 %: clk_s = 2700 * 5 / (2 * 30) = 225; clk_v = 4 * 50 * 1456355 / (225 * 10000) = 129.
  EngineSpread ss{30, 50};
  CHECK(sclk_params(30000, 2700, 1, 4, initial, &ss, &p) == DpmLevelStatus::Ok);
  CHECK_EQ(p.clk_s, 225);
  CHECK_EQ(p.clk_v, 129);
  CHECK_EQ(p.words.spread, (0xFFFF0000u & ~0xFFF1u) | (225u << 4) | 1u);
  CHECK_EQ(p.words.spread_2, 0xFC000000u | 129u);
  // Refusals.
  // Engine clock 0 (the SPLL table's first entry): fbdiv 0, the dividers placed.
  CHECK(sclk_params(0, 2700, 1, 4, initial, nullptr, &p) == DpmLevelStatus::Ok);
  CHECK_EQ(p.fbdiv, 0);
  CHECK_EQ(p.words.func_cntl_3, (0x0FFFFFFFu & ~0x03FFFFFFu) | (1u << 28));
  CHECK(sclk_params(30000, 0, 1, 4, initial, nullptr, &p) == DpmLevelStatus::BadClock);
  CHECK(sclk_params(30000, 2700, 1, 0, initial, nullptr, &p) == DpmLevelStatus::BadClock);
  CHECK(sclk_params(30000, 2700, 1, 4, initial, nullptr, nullptr) == DpmLevelStatus::BadClock);
  CHECK(sclk_params(30000, 2700, 64, 4, initial, nullptr, &p) == DpmLevelStatus::DoesNotFit);
  CHECK(sclk_params(30000, 2700, 1, 128, initial, nullptr, &p) == DpmLevelStatus::DoesNotFit);
  CHECK(sclk_params(4000000, 100, 63, 127, initial, nullptr, &p) == DpmLevelStatus::DoesNotFit);   // fbdiv past 26 bits
  EngineSpread zero{0, 50};
  CHECK(sclk_params(30000, 2700, 1, 4, initial, &zero, &p) == DpmLevelStatus::BadSpread);
  EngineSpread huge{100000, 50};
  CHECK(sclk_params(30000, 2700, 1, 4, initial, &huge, &p) == DpmLevelStatus::BadSpread);   // clk_s = 0
  EngineSpread wide{1, 50};
  CHECK(sclk_params(30000, 2700, 0, 4, initial, &wide, &p) == DpmLevelStatus::DoesNotFit);   // clk_s = 13500 > 12 bits
  for (uint32_t s = 0; s <= static_cast<uint32_t>(DpmLevelStatus::BadSpread); ++s) {
    CHECK(dpm_level_status_name(static_cast<DpmLevelStatus>(s))[0] != 0);
  }
}

void test_memory() {
  CHECK(dpm_memory_type(0x50000000u) == DpmMemoryType::Gddr5);
  CHECK(dpm_memory_type(0xB0000000u) == DpmMemoryType::Ddr3);
  // Ratio index against the formulas at every clock 0..150000 (step 50).
  for (uint32_t m = 0; m <= 150000; m += 50) {
    const uint32_t gs = m < 12500 ? 0 : m > 47500 ? 15 : (m - 10000) / 2500;
    const uint32_t gn = m < 65000 ? 0 : m > 135000 ? 15 : (m - 60000) / 5000;
    const uint32_t dd = m < 10000 ? 0 : m >= 80000 ? 15 : (m - 10000) / 5000 + 1;
    CHECK_EQ(mclk_ratio_index(DpmMemoryType::Gddr5, true, m), gs);
    CHECK_EQ(mclk_ratio_index(DpmMemoryType::Gddr5, false, m), gn);
    CHECK_EQ(mclk_ratio_index(DpmMemoryType::Ddr3, true, m), dd);
    CHECK_EQ(mclk_ratio_index(DpmMemoryType::Ddr3, false, m), dd);
    CHECK(mclk_ratio_index(DpmMemoryType::Gddr5, true, m) <= 15);
  }
  CHECK_EQ(dpm_strobe_mode(DpmMemoryType::Gddr5, 40000), 12 | 0x10);
  CHECK_EQ(dpm_strobe_mode(DpmMemoryType::Gddr5, 40001), 0);
  CHECK_EQ(dpm_strobe_mode(DpmMemoryType::Gddr5, 125000), 13);
  CHECK_EQ(dpm_strobe_mode(DpmMemoryType::Ddr3, 30000), 5 | 0x10);
  CHECK_EQ(dpm_strobe_mode(DpmMemoryType::Ddr3, 90000), 15);
  // mcFlags.
  McFlagInputs in;
  in.memory = DpmMemoryType::Gddr5;
  in.mclk_10khz = 30000;
  in.stutter_threshold = 40000;
  in.dpg_pipe_stutter_control = 1;
  in.active_crtcs = 2;
  CHECK_EQ(dpm_mc_flags(in), 0x08);
  McFlagInputs x = in;
  x.uvd_active = true;
  CHECK_EQ(dpm_mc_flags(x), 0);
  x = in;
  x.active_crtcs = 3;
  CHECK_EQ(dpm_mc_flags(x), 0);
  x = in;
  x.dpg_pipe_stutter_control = 0xFFFFFFFEu;
  CHECK_EQ(dpm_mc_flags(x), 0);
  x = in;
  x.stutter_threshold = 0;
  CHECK_EQ(dpm_mc_flags(x), 0);
  x = in;
  x.mclk_10khz = 40001;
  x.stutter_threshold = 50000;
  CHECK_EQ(dpm_mc_flags(x), 0x08 | 0x01 | 0x02);
  x.memory = DpmMemoryType::Ddr3;
  CHECK_EQ(dpm_mc_flags(x), 0x08);
  // DLL.
  CHECK(dpm_dll_on(DpmMemoryType::Ddr3, 90000, 0x2, 0, 0));
  CHECK(!dpm_dll_on(DpmMemoryType::Ddr3, 90000, 0x0, 0x2, 0));
  CHECK(!dpm_dll_on(DpmMemoryType::Gddr5, 50000, 0x2, 0x2, 0));            // not strobe
  // GDDR5 strobe at 30000: index 8. MISC7 bits 19:16 = 8: MISC5; = 9: MISC6.
  CHECK(dpm_dll_on(DpmMemoryType::Gddr5, 30000, 0x2, 0x0, 8u << 16));
  CHECK(!dpm_dll_on(DpmMemoryType::Gddr5, 30000, 0x0, 0x2, 8u << 16));
  CHECK(dpm_dll_on(DpmMemoryType::Gddr5, 30000, 0x0, 0x2, 9u << 16));
  CHECK(!dpm_dll_on(DpmMemoryType::Gddr5, 30000, 0x2, 0x0, 9u << 16));
}

void test_at() {
  uint32_t th = 0, tl = 0;
  // t 1000, h 500, 600 / 300 MHz: k 200, t1 100000, a = 150000000 / 11000 = 13636 -> 1364, ah 136, al 1228: th 864, tl 2228.
  CHECK(calculate_at(1000, 500, 60000, 30000, &th, &tl));
  CHECK_EQ(th, 864);
  CHECK_EQ(tl, 2228);
  // Equal clocks: k 100, t1 0, a 5000 -> 500, ah = (500 * t + 5000) / 10000.
  CHECK(calculate_at(2000, 500, 50000, 50000, &th, &tl));
  CHECK_EQ(th, 2000 - 100);
  CHECK_EQ(tl, 2000 + 400);
  CHECK(!calculate_at(1000, 500, 30000, 60000, &th, &tl));
  CHECK(!calculate_at(1000, 500, 0, 0, &th, &tl));
  CHECK(!calculate_at(1000, 500, 60000, 0, &th, &tl));
  CHECK(!calculate_at(1000, 500, 60000, 30000, nullptr, &tl));
  // Against the formula in doubles with the same truncations, and th <= t <= tl.
  std::mt19937 random(3);
  for (uint32_t n = 0; n < 100000; ++n) {
    const uint32_t pair = random() % 4;
    const uint32_t t = 1000 * (pair + 1);
    const uint32_t fl = 1 + random() % 120000;
    const uint32_t fh = fl + random() % 200000;
    CHECK(calculate_at(t, 500, fh, fl, &th, &tl));
    const double k = floor(100.0 * fh / fl);
    const double t1 = t * (k - 100);
    double a = floor(1000.0 * (100.0 * 500 + t1) / (10000.0 + floor(t1 / 100)));
    a = floor((a + 5) / 10);
    const double ah = floor((a * t + 5000) / 10000);
    if (th != static_cast<uint32_t>(t - ah) || tl != static_cast<uint32_t>(t + a - ah) || th > t || tl < t) {
      printf("FAILED at(%u, %u, %u)\n", t, fh, fl);
      ++g_failed;
      break;
    }
  }
  // Pair thresholds with the fallback.
  AtResult r = pair_thresholds(2, 60000, 30000);   // fl > fh
  CHECK(!r.calculated);
  CHECK_EQ(r.th, 3000 - 250);
  CHECK_EQ(r.tl, 3000 + 250);
  r = pair_thresholds(0, 30000, 60000);
  CHECK(r.calculated);
  CHECK_EQ(r.th, 864);
}

void test_state_control() {
  const uint32_t bsp = 27000, pbsp = 42187, dsp = 27000, psp = 42187u | (4u << 16);
  // One level.
  {
    const uint32_t clocks[] = {30000};
    LevelControl out[5];
    StateControlInputs in{ArrayView<const uint32_t>(clocks), bsp, pbsp, dsp, psp, false};
    CHECK(dpm_state_control(in, ArrayView<LevelControl>(out)));
    CHECK_EQ(out[0].at, 0xFFFF);
    CHECK_EQ(out[0].bsp, psp);
    CHECK_EQ(out[0].arb_refresh_state, 3);
    CHECK_EQ(out[0].flags, 0x40);
    CHECK_EQ(out[0].display_watermark, 0);
  }
  // Three levels 300 / 600 / 900 MHz.
  {
    const uint32_t clocks[] = {30000, 60000, 90000};
    LevelControl out[3];
    StateControlInputs in{ArrayView<const uint32_t>(clocks), bsp, pbsp, dsp, psp, false};
    CHECK(dpm_state_control(in, ArrayView<LevelControl>(out)));
    const AtResult p0 = pair_thresholds(0, 30000, 60000);
    const AtResult p1 = pair_thresholds(1, 60000, 90000);
    CHECK_EQ(out[0].at, (p0.tl * bsp / 20000) & 0xFFFF);
    CHECK_EQ(out[1].at, ((p0.th * bsp / 20000) << 16) | ((p1.tl * bsp / 20000) & 0xFFFF));
    CHECK_EQ(out[2].at, ((p1.th * pbsp / 20000) << 16) | 0xFFFF);
    CHECK_EQ(out[0].bsp, dsp);
    CHECK_EQ(out[1].bsp, dsp);
    CHECK_EQ(out[2].bsp, psp);
    for (uint32_t i = 0; i < 3; ++i) CHECK_EQ(out[i].arb_refresh_state, 3 + i);
    CHECK_EQ(out[0].display_watermark, 0);
    CHECK_EQ(out[1].display_watermark, 0);
    CHECK_EQ(out[2].display_watermark, 1);
    CHECK_EQ(out[0].flags, 0x40);
    CHECK_EQ(out[1].flags, 0);
    // With power containment: high only where the clock reaches the top one.
    const uint32_t flat[] = {30000, 90000, 90000};
    StateControlInputs pc{ArrayView<const uint32_t>(flat), bsp, pbsp, dsp, psp, true};
    CHECK(dpm_state_control(pc, ArrayView<LevelControl>(out)));
    CHECK_EQ(out[0].display_watermark, 0);
    CHECK_EQ(out[1].display_watermark, 1);
    CHECK_EQ(out[2].display_watermark, 1);
  }
  // Refusals: no levels, six levels, a short output.
  const uint32_t six[] = {1, 2, 3, 4, 5, 6};
  LevelControl out[6];
  StateControlInputs too_many{ArrayView<const uint32_t>(six), bsp, pbsp, dsp, psp, false};
  CHECK(!dpm_state_control(too_many, ArrayView<LevelControl>(out)));
  StateControlInputs none{ArrayView<const uint32_t>(), bsp, pbsp, dsp, psp, false};
  CHECK(!dpm_state_control(none, ArrayView<LevelControl>(out)));
  StateControlInputs five{ArrayView<const uint32_t>(six, 5), bsp, pbsp, dsp, psp, false};
  CHECK(!dpm_state_control(five, ArrayView<LevelControl>(out, 4)));
  CHECK(dpm_state_control(five, ArrayView<LevelControl>(out, 5)));
  CHECK_EQ(dpm_watermark_threshold(90000), 175);
}

void test_refresh() {
  uint8_t rate = 0;
  // 1 GHz, 16384 rows (NOOFROWS 4), refresh code 1 (16): 100000 * 10 * 16 / 16384 = 976, (976 - 32) / 64 = 14.
  CHECK(dpm_refresh_rate(100000, 4u << 3, 0x1, &rate));
  CHECK_EQ(rate, 14);
  for (uint32_t rows = 0; rows < 8; ++rows) {
    for (uint32_t code = 0; code < 4; ++code) {
      const uint64_t dram_rows = rows >= 4 ? 16384 : 1u << (rows + 10);
      const uint64_t scaled = uint64_t{80000} * 10 * (1u << (code + 3)) / dram_rows;
      const bool ok = dpm_refresh_rate(80000, (rows << 3) | 0xFFFFFFC7u, code | 0xFFFFFFFCu, &rate);
      const bool want_ok = scaled >= 32 && (scaled - 32) / 64 <= 255;
      CHECK(ok == want_ok);
      if (ok && want_ok) CHECK_EQ(rate, (scaled - 32) / 64);
    }
  }
  CHECK(!dpm_refresh_rate(100, 4u << 3, 0, &rate));          // negative
  CHECK(!dpm_refresh_rate(1000000, 0, 3, &rate));            // beyond 8 bits
  CHECK(!dpm_refresh_rate(100000, 0, 0, nullptr));
}

void test_spll() {
  SclkParams p;
  p.fbdiv = 0x03FFFFFF;
  p.post_div = 127;
  p.clk_v = 0x03FFFFFF;
  p.clk_s = 0xFFF;
  SpllTableEntry e;
  CHECK(spll_table_entry(p, &e));
  CHECK_EQ(e.freq, (0x03FFE000u >> 1) | (127u << 25));
  CHECK_EQ(e.ss, 0xFFFFFu | (0xFFFu << 20));
  p.post_div = 128;
  CHECK(!spll_table_entry(p, &e));
  p.post_div = 1;
  p.clk_v = 0x04000000;
  CHECK(!spll_table_entry(p, &e));
  p.clk_v = 0;
  p.clk_s = 0x1000;
  CHECK(!spll_table_entry(p, &e));
  CHECK(!spll_table_entry(p, nullptr));
  // The table of 1.7 for a 27 MHz reference with fixed dividers (ref_div 0, post divider 2) and a spread entry: every entry builds.
  SpllWords initial;
  EngineSpread ss{30, 50};
  for (uint32_t i = 0; i < kSpllTableEntries; ++i) {
    const uint32_t sclk = i * kSpllTableStep;
    CHECK(sclk_params(sclk, 2700, 0, 2, initial, &ss, &p) == DpmLevelStatus::Ok);
    CHECK(spll_table_entry(p, &e));
    CHECK_EQ(e.freq >> 25, 2);
    CHECK_EQ(e.ss >> 20, p.clk_s);
  }
}

}  // namespace

int main() {
  test_sclk();
  test_memory();
  test_at();
  test_state_control();
  test_refresh();
  test_spll();
  if (g_failed) {
    printf("AmdSiDpmLevelsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiDpmLevelsTest: all passed\n");
  return 0;
}
