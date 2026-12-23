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

// The DSI D-PHY and C-PHY lane timing generators (docs/Hardware/Qualcomm/DisplayMdpDpu.Algorithms.md section 1): version 1 for the
// 28 nm, 28 nm-8960 and 20 nm PHYs, version 2 for 14 nm, version 3 for 10 nm, version 4 for the 7 nm family, and the 7 nm family
// C-PHY generator. Pure integer arithmetic (signed 64-bit, so no intermediate can wrap at any bit rate the PHYs accept).
//
// The results are the raw counts of the algorithms; each PHY checks that they fit its register fields before it writes them.
#pragma once
#include <stdint.h>

namespace hardware::qcom_display {

enum class DsiPhyTimingVersion : uint8_t { V1, V2, V3, V4, Cphy };

struct DsiPhyTiming {
  int32_t clk_prepare = 0, clk_zero = 0, clk_trail = 0;
  int32_t hs_prepare = 0, hs_zero = 0, hs_trail = 0;
  int32_t hs_rqst = 0, hs_rqst_ckln = 0, hs_exit = 0;
  int32_t clk_post = 0, clk_pre = 0;
  bool clk_pre_inc_by_2 = false;           // the host doubles clk_pre (CLKOUT T_CLK_PRE_EXTEND)
  uint8_t ta_go = 3, ta_sure = 0, ta_get = 4;
  bool hs_halfbyte_en = false, hs_halfbyte_en_ckln = false;   // version 2: never enabled
  uint8_t hs_prep_dly = 0, hs_prep_dly_ckln = 0;              // version 2 prepare delays
  bool byte_intf_clk_div_2 = false;        // versions 3 and 4: the host runs byte_intf at half the byte clock
};

enum class DsiPhyTimingError : uint8_t {
  None,
  BadArgument,   // no bit clock (or below 1 kHz), no escape clock, or a rate so high that one UI rounds to nothing
  OutOfRange,    // version 4: a clk_pre minimum above its maximum of 255 (bit rates of tens of GHz), no range to interpolate in
};

// `bit_hz`: the lane bit clock (D-PHY byte * 8, C-PHY symbol rate byte * 7). `escape_hz`: the escape clock (every
// generator requires one; only version 1 uses it).
[[nodiscard]] DsiPhyTimingError compute_dsi_phy_timing(DsiPhyTimingVersion version, uint64_t bit_hz, uint64_t escape_hz, DsiPhyTiming* out);

// The helpers of the Algorithms companion's notation, exposed for the tests.
namespace dsi_timing_math {
// sdiv_up: a signed divide (b > 0) that rounds the magnitude up.
constexpr int64_t sdiv_up(int64_t a, int64_t b) { return a >= 0 ? (a + b - 1) / b : (a - b + 1) / b; }
// ceil_div: `(a + b - 1) / b` with truncating division, exact for the non-negative dividends the companion uses it on.
constexpr int64_t ceil_div(int64_t a, int64_t b) { return (a + b - 1) / b; }
constexpr int64_t interp(int64_t tmax, int64_t tmin, int64_t pct, int64_t min_result, bool even) {
  int64_t v = sdiv_up((tmax - tmin) * pct, 100) + tmin;
  if (even && (v & 1)) v -= 1;
  return v > min_result ? v : min_result;
}
}  // namespace dsi_timing_math

}  // namespace hardware::qcom_display
