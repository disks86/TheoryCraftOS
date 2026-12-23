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

// The DSI D-PHY / C-PHY timing generators (DisplayMdpDpu.Algorithms.md section 1). The expected values were computed by a separate
// transcription of the companion's formulas (Python, exact integer arithmetic with C truncation) at rates that reach every branch:
// version 1's p1 = 15 above 1.2 GHz and p3 = 40 at or below 180 MHz, the clk_zero range above 255, the halved clk_pre with
// clk_pre_inc_by_2, version 2's prepare delays below 100 / 120 MHz, negative hs_rqst below 160 MHz, and the argument failures.
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhyTiming.hpp"

using namespace hardware::qcom_display;
namespace m = hardware::qcom_display::dsi_timing_math;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr uint64_t kEsc = 19'200'000;

struct Expected {
  int32_t clk_prepare, clk_zero, clk_trail, hs_prepare, hs_zero, hs_trail, hs_rqst, hs_exit, clk_post, clk_pre;
  bool inc;
};

static bool same(const DsiPhyTiming& t, const Expected& e) {
  const bool ok = t.clk_prepare == e.clk_prepare && t.clk_zero == e.clk_zero && t.clk_trail == e.clk_trail && t.hs_prepare == e.hs_prepare &&
                  t.hs_zero == e.hs_zero && t.hs_trail == e.hs_trail && t.hs_rqst == e.hs_rqst && t.hs_exit == e.hs_exit &&
                  t.clk_post == e.clk_post && t.clk_pre == e.clk_pre && t.clk_pre_inc_by_2 == e.inc;
  if (!ok) {
    printf("  got %d %d %d %d %d %d %d %d %d %d %d\n", t.clk_prepare, t.clk_zero, t.clk_trail, t.hs_prepare, t.hs_zero, t.hs_trail, t.hs_rqst,
           t.hs_exit, t.clk_post, t.clk_pre, t.clk_pre_inc_by_2);
  }
  return ok;
}

static DsiPhyTiming run(DsiPhyTimingVersion v, uint64_t bit) {
  DsiPhyTiming t{};
  CHECK(compute_dsi_phy_timing(v, bit, kEsc, &t) == DsiPhyTimingError::None);
  return t;
}

static void test_helpers() {
  // sdiv_up rounds the magnitude up for both signs; ceil_div is (a + b - 1) / b.
  CHECK(m::sdiv_up(7, 2) == 4 && m::sdiv_up(-7, 2) == -4 && m::sdiv_up(6, 2) == 3 && m::sdiv_up(-6, 2) == -3 && m::sdiv_up(0, 5) == 0);
  CHECK(m::ceil_div(7, 2) == 4 && m::ceil_div(6, 2) == 3 && m::ceil_div(1, 1000) == 1);
  // interp: even rounding down to the next even value, never below min_result.
  CHECK(m::interp(255, 10, 10, 0, false) == 35);   // sdiv_up(2450, 100) = 25
  CHECK(m::interp(255, 11, 10, 0, true) == 36);    // 25 + 11 = 36
  CHECK(m::interp(255, 10, 10, 0, true) == 34);    // 35 odd -> 34
  CHECK(m::interp(20, 10, 10, 24, true) == 24);    // min_result
  CHECK(m::interp(5, 10, 10, 0, false) == 9);      // a negative range: sdiv_up(-50, 100) = -1
}

static void test_version_1() {
  CHECK(same(run(DsiPhyTimingVersion::V1, 1'000'000'000), {42, 260, 62, 46, 118, 66, 50, 114, 2, 47, false}));
  CHECK(same(run(DsiPhyTimingVersion::V1, 500'000'000), {20, 140, 30, 24, 74, 34, 24, 68, 4, 28, false}));
  // p3 = 40 at or below 180 MHz.
  CHECK(same(run(DsiPhyTimingVersion::V1, 150'000'000), {4, 61, 14, 10, 40, 16, 7, 38, 5, 16, false}));
  CHECK(same(run(DsiPhyTimingVersion::V1, 80'000'000), {2, 44, 8, 6, 34, 10, 2, 30, 7, 13, false}));
  // p1 = 15 above 1.2 GHz, clk_zero above 255 (interpolated to 2 * tmin), clk_pre halved with the host doubling it.
  CHECK(same(run(DsiPhyTimingVersion::V1, 2'500'000'000), {108, 708, 156, 120, 248, 160, 128, 248, 0, 60, true}));
  // clk_zero is padded so that hs_rqst + clk_prepare + clk_zero is a multiple of 8.
  const DsiPhyTiming t = run(DsiPhyTimingVersion::V1, 1'000'000'000);
  CHECK(((t.hs_rqst + t.clk_prepare + t.clk_zero) & 7) == 0);
  CHECK(t.ta_go == 3 && t.ta_sure == 0 && t.ta_get == 4 && !t.byte_intf_clk_div_2);
}

static void test_version_2() {
  DsiPhyTiming t = run(DsiPhyTimingVersion::V2, 1'000'000'000);
  CHECK(same(t, {8, 31, 10, 9, 31, 10, 6, 37, 14, 53, false}));
  CHECK(t.hs_rqst_ckln == 6 && t.hs_prep_dly == 0 && t.hs_prep_dly_ckln == 0 && !t.hs_halfbyte_en && !t.byte_intf_clk_div_2);
  CHECK(same(run(DsiPhyTimingVersion::V2, 500'000'000), {4, 16, 6, 5, 27, 6, 3, 31, 10, 33, false}));
  CHECK(same(run(DsiPhyTimingVersion::V2, 2'500'000'000), {21, 73, 23, 20, 47, 23, 15, 54, 24, 58, true}));
  // Below 160 MHz hs_rqst goes negative (sdiv_up of a negative dividend); the generator reports it as the formula gives it.
  CHECK(same(run(DsiPhyTimingVersion::V2, 150'000'000), {1, 7, 3, 2, 24, 3, -1, 27, 9, 18, false}));
  // Prepare delays: 3 on the clock lane below 100 MHz, 1 on the data lanes below 120 MHz.
  t = run(DsiPhyTimingVersion::V2, 80'000'000);
  CHECK(same(t, {0, 4, 2, 1, 24, 2, -1, 26, 8, 15, false}));
  CHECK(t.hs_prep_dly_ckln == 3 && t.hs_prep_dly == 1);
  t = run(DsiPhyTimingVersion::V2, 110'000'000);
  CHECK(t.hs_prep_dly_ckln == 0 && t.hs_prep_dly == 1);
}

static void test_version_3() {
  DsiPhyTiming t = run(DsiPhyTimingVersion::V3, 1'000'000'000);
  CHECK(same(t, {8, 34, 10, 9, 35, 9, 6, 37, 14, 55, false}));
  CHECK(t.byte_intf_clk_div_2 && t.hs_prep_dly == 0 && t.hs_prep_dly_ckln == 0);
  CHECK(same(run(DsiPhyTimingVersion::V3, 500'000'000), {4, 19, 6, 5, 30, 5, 3, 31, 10, 36, false}));
  CHECK(same(run(DsiPhyTimingVersion::V3, 2'500'000'000), {21, 76, 23, 20, 49, 22, 15, 54, 24, 59, true}));
  CHECK(same(run(DsiPhyTimingVersion::V3, 80'000'000), {0, 8, 2, 1, 27, 1, -1, 26, 8, 18, false}));
}

static void test_version_4() {
  DsiPhyTiming t = run(DsiPhyTimingVersion::V4, 1'000'000'000);
  CHECK(same(t, {8, 34, 10, 9, 35, 9, 6, 37, 24, 31, false}));
  CHECK(t.byte_intf_clk_div_2);
  CHECK(same(run(DsiPhyTimingVersion::V4, 500'000'000), {4, 19, 6, 5, 30, 5, 3, 31, 21, 18, false}));
  CHECK(same(run(DsiPhyTimingVersion::V4, 2'500'000'000), {21, 76, 23, 20, 49, 22, 15, 54, 36, 68, false}));
  CHECK(same(run(DsiPhyTimingVersion::V4, 150'000'000), {1, 10, 3, 2, 27, 2, -1, 27, 18, 10, false}));
  // A clk_pre minimum above 255 has no range for the 1.25 % rule.
  CHECK(compute_dsi_phy_timing(DsiPhyTimingVersion::V4, 200'000'000'000ull, kEsc, &t) == DsiPhyTimingError::OutOfRange);
}

static void test_cphy() {
  DsiPhyTiming t = run(DsiPhyTimingVersion::Cphy, 1'000'000'000);
  CHECK(t.clk_prepare == 10 && t.hs_rqst == 11 && t.hs_exit == 39 && t.clk_post == 26 && t.clk_pre == 43 && !t.clk_pre_inc_by_2);
  t = run(DsiPhyTimingVersion::Cphy, 2'500'000'000);
  CHECK(t.clk_prepare == 24 && t.hs_rqst == 21 && t.hs_exit == 57 && t.clk_post == 26 && t.clk_pre == 64);
  t = run(DsiPhyTimingVersion::Cphy, 150'000'000);
  CHECK(t.clk_prepare == 2 && t.hs_rqst == 5 && t.hs_exit == 28 && t.clk_post == 26 && t.clk_pre == 17);
  t = run(DsiPhyTimingVersion::Cphy, 80'000'000);
  CHECK(t.clk_prepare == 1 && t.hs_rqst == 4 && t.hs_exit == 27 && t.clk_pre == 15);
}

static void test_failures() {
  DsiPhyTiming t{};
  t.clk_zero = 77;
  for (const DsiPhyTimingVersion v : {DsiPhyTimingVersion::V1, DsiPhyTimingVersion::V2, DsiPhyTimingVersion::V3, DsiPhyTimingVersion::V4,
                                      DsiPhyTimingVersion::Cphy}) {
    CHECK(compute_dsi_phy_timing(v, 0, kEsc, &t) == DsiPhyTimingError::BadArgument);
    CHECK(compute_dsi_phy_timing(v, 999, kEsc, &t) == DsiPhyTimingError::BadArgument);           // bit / 1000 = 0
    CHECK(compute_dsi_phy_timing(v, 1'000'000'000, 0, &t) == DsiPhyTimingError::BadArgument);   // no escape clock
    CHECK(compute_dsi_phy_timing(v, 2'000'000'000'000ull, kEsc, &t) == DsiPhyTimingError::BadArgument);   // one UI rounds to 0
    CHECK(compute_dsi_phy_timing(v, 1'000'000'000, kEsc, nullptr) == DsiPhyTimingError::BadArgument);
  }
  CHECK(compute_dsi_phy_timing(static_cast<DsiPhyTimingVersion>(9), 1'000'000'000, kEsc, &t) == DsiPhyTimingError::BadArgument);
  CHECK(t.clk_zero == 77);   // a failure leaves the output alone
}

// Every rate from 80 MHz to 4.5 GHz in 10 MHz steps (version 1 up to 1.5 GHz, 2 up to 2.6 GHz, 3
// up to 2.5 GHz: the fastest rates of their PHYs; above those clk_pre passes the host's 6-bit field): no generator fails, every
// value but hs_rqst is non-negative, clk_zero of the versions 2 to 4 stays within 511, and the shared timings stay within 63
// (versions 1 to 3), 64 (C-PHY) or 255 (version 4).
static void test_sweep() {
  for (uint64_t bit = 80'000'000; bit <= 4'500'000'000ull; bit += 10'000'000) {
    for (const DsiPhyTimingVersion v : {DsiPhyTimingVersion::V1, DsiPhyTimingVersion::V2, DsiPhyTimingVersion::V3, DsiPhyTimingVersion::V4,
                                        DsiPhyTimingVersion::Cphy}) {
      const uint64_t top = v == DsiPhyTimingVersion::V1 ? 1'500'000'000ull : v == DsiPhyTimingVersion::V2 ? 2'600'000'000ull
                           : v == DsiPhyTimingVersion::V3 ? 2'500'000'000ull : 4'500'000'000ull;
      if (bit > top) continue;
      DsiPhyTiming t{};
      const bool ok = compute_dsi_phy_timing(v, bit, kEsc, &t) == DsiPhyTimingError::None;
      CHECK(ok);
      if (!ok) return;
      CHECK(t.clk_prepare >= 0 && t.clk_zero >= 0 && t.clk_trail >= 0 && t.hs_prepare >= 0 && t.hs_zero >= 0 && t.hs_trail >= 0 &&
            t.hs_exit >= 0 && t.clk_post >= 0 && t.clk_pre >= 0);
      const int32_t shared_max = v == DsiPhyTimingVersion::V4 ? 255 : v == DsiPhyTimingVersion::Cphy ? 64 : 63;
      if (v != DsiPhyTimingVersion::Cphy && v != DsiPhyTimingVersion::V1) CHECK(t.clk_zero <= 511);
      CHECK(t.clk_pre <= shared_max && t.clk_post <= shared_max);
    }
  }
}

int main() {
  test_helpers();
  test_version_1();
  test_version_2();
  test_version_3();
  test_version_4();
  test_cphy();
  test_failures();
  test_sweep();
  if (g_failed) {
    printf("QcomDisplayDsiPhyTimingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayDsiPhyTimingTest: all passed\n");
  return 0;
}
