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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhyTiming.hpp"

namespace hardware::qcom_display {

namespace {

using dsi_timing_math::ceil_div;
using dsi_timing_math::interp;
using dsi_timing_math::sdiv_up;

constexpr int64_t c = 1000;   // the companion's `coeff`

constexpr int64_t max0(int64_t v) { return v > 0 ? v : 0; }
constexpr int32_t narrow(int64_t v) { return static_cast<int32_t>(v); }

// One unit interval (or escape period) scaled by coeff: 1000000 * coeff / (rate / 1000).
constexpr int64_t period(uint64_t hz) { return static_cast<int64_t>(1'000'000'000ull / (hz / 1000)); }

// 1.1: 28 nm, 28 nm-8960, 20 nm.
void version_1(uint64_t bit_hz, int64_t ui, int64_t lpx, DsiPhyTiming* t) {
  const int64_t p0 = 10, p1 = bit_hz > 1'200'000'000ull ? 15 : 10, p2 = 10, p3 = bit_hz > 180'000'000ull ? 10 : 40;

  t->clk_prepare = narrow(interp(sdiv_up(95 * c, ui) - 2, sdiv_up(38 * c, ui) - 2, p0, 0, true));

  const int64_t rqst = lpx / ui;
  t->hs_rqst = narrow((rqst & 1) ? rqst : max0(rqst - 2));
  t->hs_rqst_ckln = t->hs_rqst;

  int64_t tmin = sdiv_up(300 * c - ((t->clk_prepare >> 1) + 1) * 2 * ui, ui) - 2;
  int64_t clk_zero = tmin > 255 ? interp(2 * tmin, tmin, p2, 0, true) : interp(255, tmin, p2, 0, true);
  clk_zero += 8 - ((t->hs_rqst + t->clk_prepare + clk_zero) & 7);
  t->clk_zero = narrow(clk_zero);

  t->clk_trail = narrow(interp(sdiv_up(105 * c + 12 * ui - 20 * c, ui) - 2, sdiv_up(60 * c, ui) - 2, p3, 0, true));
  t->hs_prepare = narrow(interp(sdiv_up(85 * c + 6 * ui, ui) - 2, sdiv_up(40 * c + 4 * ui, ui) - 2, p1, 0, true));
  tmin = sdiv_up(145 * c + 10 * ui - (((t->hs_prepare >> 1) + 1) * 2 * ui + 2 * ui), ui) - 2;
  t->hs_zero = narrow(interp(255, tmin, p2, 24, true));
  t->hs_trail = narrow(interp(sdiv_up(105 * c + 12 * ui - 20 * c, ui) - 2, ceil_div(60 * c + 4 * ui, ui) - 2, p3, 0, true));
  t->hs_exit = narrow(interp(255, sdiv_up(100 * c, ui) - 2, p2, 0, true));

  tmin = sdiv_up(60 * c + 52 * ui - 24 * ui - ((t->hs_exit >> 1) + 1) * 2 * ui, 8 * ui) - 1;
  t->clk_post = narrow(interp(63, tmin, p2, 0, false));

  tmin = sdiv_up(((t->clk_prepare >> 1) + 1) * 2 * ui + ((t->clk_zero >> 1) + 1) * 2 * ui + 8 * ui + lpx, 8 * ui) - 1;
  if (tmin > 63) {
    t->clk_pre = narrow(interp(126, tmin, p2, 0, false) >> 1);
    t->clk_pre_inc_by_2 = true;
  } else {
    t->clk_pre = narrow(interp(63, tmin, p2, 0, false));
    t->clk_pre_inc_by_2 = false;
  }
}

// The clk_pre rule of versions 2 and 3: above 63 interpolate to 126, halve, and let the host double it.
void shared_clk_pre(int64_t tmin, int64_t p2, DsiPhyTiming* t) {
  if (tmin > 63) {
    t->clk_pre = narrow(interp(126, tmin, p2, 0, false) >> 1);
    t->clk_pre_inc_by_2 = true;
  } else {
    t->clk_pre = narrow(interp(63, tmin, p2, 0, false));
    t->clk_pre_inc_by_2 = false;
  }
}

constexpr int64_t kP0 = 50, kP1 = 50, kP2 = 10, kP3 = 30, kP4 = 10, kP5 = 2;   // versions 2, 3 (and 4: the same values)

// 1.2: 14 nm.
void version_2(uint64_t bit_hz, int64_t ui, DsiPhyTiming* t) {
  const int64_t ui8 = 8 * ui;
  t->hs_halfbyte_en = t->hs_halfbyte_en_ckln = false;
  const int64_t pd_ckln = bit_hz > 100'000'000ull ? 0 : 3, pd = bit_hz > 120'000'000ull ? 0 : 1;
  t->hs_prep_dly_ckln = static_cast<uint8_t>(pd_ckln);
  t->hs_prep_dly = static_cast<uint8_t>(pd);
  const int64_t val_ckln = pd_ckln << 1, val = pd << 1;

  t->clk_prepare = narrow(interp(max0((95 * c - val_ckln * ui) / ui8), max0(sdiv_up(38 * c - val_ckln * ui, ui8)), kP0, 0, false));
  int64_t tmin = sdiv_up(300 * c - ((int64_t{t->clk_prepare} << 3) + val_ckln) * ui - 11 * ui, ui8) - 3;
  t->clk_zero = narrow(interp(tmin > 255 ? 511 : 255, tmin, kP5, 0, false));
  t->clk_trail = narrow(interp((105 * c + 12 * ui - 20 * c + 3 * ui) / ui8, ceil_div(60 * c + 3 * ui, ui8), kP3, 0, false));

  t->hs_prepare = narrow(interp(max0((85 * c + 6 * ui - val * ui) / ui8), max0(sdiv_up(40 * c + 4 * ui - val * ui, ui8)), kP1, 0, false));
  tmin = sdiv_up(145 * c + 10 * ui - ((int64_t{t->hs_prepare} << 3) + val) * ui - 11 * ui, ui8) - 3;
  t->hs_zero = narrow(interp(255, tmin, kP4, 0, false));
  t->hs_trail = narrow(interp((105 * c + 12 * ui - 20 * c + 3 * ui) / ui8, ceil_div(60 * c + 7 * ui, ui8), kP3, 0, false));

  t->hs_rqst = narrow(sdiv_up(50 * c - 8 * ui, ui8));
  t->hs_exit = narrow(interp(255, ceil_div(100 * c, ui8) - 1, kP2, 0, false));
  t->hs_rqst_ckln = narrow(sdiv_up(50 * c - 8 * ui, ui8));

  t->clk_post = narrow(interp(63, ceil_div(60 * c + 9 * ui, ui8) - 1, kP2, 0, false));
  tmin = sdiv_up(8 * ui + ((int64_t{t->clk_prepare} << 3) + val_ckln) * ui + (((int64_t{t->clk_zero} + 3) << 3) + 11 - (pd_ckln << 1)) * ui +
                     ((int64_t{t->hs_rqst_ckln} << 3) + 8) * ui,
                 ui8) -
         1;
  shared_clk_pre(tmin, kP2, t);
}

// The parameters versions 3 and 4 share (1.3, and 1.4 "use the version 3 formulas").
void version_3_lanes(int64_t ui, DsiPhyTiming* t) {
  const int64_t ui8 = 8 * ui;
  t->hs_halfbyte_en = t->hs_halfbyte_en_ckln = false;
  t->hs_prep_dly = t->hs_prep_dly_ckln = 0;
  t->clk_prepare = narrow(interp(max0(95 * c / ui8), max0(sdiv_up(38 * c, ui8)), kP0, 0, false));
  int64_t tmin = sdiv_up(300 * c - (int64_t{t->clk_prepare} << 3) * ui, ui8) - 1;
  t->clk_zero = narrow(interp(tmin > 255 ? 511 : 255, tmin, kP5, 0, false));
  t->clk_trail = narrow(interp((105 * c + 12 * ui - 20 * c + 3 * ui) / ui8, ceil_div(60 * c + 3 * ui, ui8), kP3, 0, false));

  t->hs_prepare = narrow(interp(max0((85 * c + 6 * ui) / ui8), max0(sdiv_up(40 * c + 4 * ui, ui8)), kP1, 0, false));
  tmin = sdiv_up(145 * c + 10 * ui - (int64_t{t->hs_prepare} << 3) * ui, ui8) - 1;
  t->hs_zero = narrow(interp(255, tmin, kP4, 0, false));
  t->hs_trail = narrow(interp((105 * c + 12 * ui - 20 * c) / ui8 - 1, ceil_div(60 * c + 4 * ui, ui8) - 1, kP3, 0, false));

  t->hs_rqst = narrow(sdiv_up(50 * c - 8 * ui, ui8));
  t->hs_exit = narrow(interp(255, ceil_div(100 * c, ui8) - 1, kP2, 0, false));
  t->hs_rqst_ckln = narrow(sdiv_up(50 * c - 8 * ui, ui8));
  t->byte_intf_clk_div_2 = true;
}

// 1.3: 10 nm.
void version_3(int64_t ui, DsiPhyTiming* t) {
  const int64_t ui8 = 8 * ui;
  version_3_lanes(ui, t);
  t->clk_post = narrow(interp(63, ceil_div(60 * c + 9 * ui, ui8) - 1, kP2, 0, false));
  const int64_t tmin = sdiv_up(8 * ui + (int64_t{t->clk_prepare} << 3) * ui + (((int64_t{t->clk_zero} + 3) << 3) + 11) * ui +
                                   ((int64_t{t->hs_rqst_ckln} << 3) + 8) * ui,
                               ui8) -
                       1;
  shared_clk_pre(tmin, kP2, t);
}

// 1.4: 7 nm family.
[[nodiscard]] DsiPhyTimingError version_4(int64_t ui, DsiPhyTiming* t) {
  const int64_t ui8 = 8 * ui;
  version_3_lanes(ui, t);
  int64_t tmin = ceil_div(60 * c + 52 * ui + (int64_t{t->hs_trail} + 1) * ui8, 16 * ui) - 1;
  t->clk_post = narrow(interp(255, tmin, 5, 0, false));
  tmin = ceil_div(52 * c + (int64_t{t->clk_prepare} + t->clk_zero + 1) * ui8 + 54 * c, 16 * ui) - 1;
  if (tmin > 255) [[unlikely]] {
    return DsiPhyTimingError::OutOfRange;   // (1.25 % of a negative range)
  }
  t->clk_pre = narrow(ceil_div((255 - tmin) * 125, 10000) + tmin);
  t->clk_pre_inc_by_2 = false;
  return DsiPhyTimingError::None;
}

// 1.5: 7 nm family C-PHY (`bit_hz` is the symbol rate).
void cphy(int64_t ui, DsiPhyTiming* t) {
  const int64_t ui7 = 7 * ui;
  t->clk_prepare = narrow(interp(max0(95 * c / ui7), max0(sdiv_up(38 * c, ui7)), 50, 0, false));
  t->hs_rqst = narrow(interp(255, ceil_div(50 * c, ui7), 1, 0, false));
  t->hs_rqst_ckln = t->hs_rqst;
  t->hs_exit = narrow(interp(255, ceil_div(100 * c, ui7) - 1, 10, 0, false));
  t->clk_post = narrow(interp(32, 1, 80, 0, false));
  const int64_t pre_min = sdiv_up(262 * c, ui7) - 1;
  const int64_t tmin = pre_min < 64 ? pre_min : 64;   // (never negative: 262c / ui7 rounds up to at least 1)
  t->clk_pre = narrow(interp(64, tmin, 20, 0, false));
  t->clk_pre_inc_by_2 = false;
  t->byte_intf_clk_div_2 = false;   // (1.5 does not ask for it; Linux's C-PHY generator leaves it clear)
}

}  // namespace

DsiPhyTimingError compute_dsi_phy_timing(DsiPhyTimingVersion version, uint64_t bit_hz, uint64_t escape_hz, DsiPhyTiming* out) {
  // Every generator divides by bit_hz / 1000 and takes the escape clock (section 1: "all ... take bitclk and escclk"; Linux rejects
  // a zero one in each, though only version 1 uses it).
  if (out == nullptr || bit_hz < 1000 || escape_hz < 1000) [[unlikely]] {
    return DsiPhyTimingError::BadArgument;
  }
  const int64_t ui = period(bit_hz);
  if (ui <= 0) [[unlikely]] {
    return DsiPhyTimingError::BadArgument;   // above 1 THz one UI rounds to 0
  }
  DsiPhyTiming t{};
  DsiPhyTimingError error = DsiPhyTimingError::None;
  switch (version) {
    case DsiPhyTimingVersion::V1: version_1(bit_hz, ui, period(escape_hz), &t); break;
    case DsiPhyTimingVersion::V2: version_2(bit_hz, ui, &t); break;
    case DsiPhyTimingVersion::V3: version_3(ui, &t); break;
    case DsiPhyTimingVersion::V4: error = version_4(ui, &t); break;
    case DsiPhyTimingVersion::Cphy: cphy(ui, &t); break;
    default: return DsiPhyTimingError::BadArgument;
  }
  if (error != DsiPhyTimingError::None) [[unlikely]] {
    return error;
  }
  *out = t;
  return DsiPhyTimingError::None;
}

}  // namespace hardware::qcom_display
