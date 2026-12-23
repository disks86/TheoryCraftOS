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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpTu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayFixed.hpp"

namespace hardware::qcom_display {
namespace {

using namespace fixed;

constexpr Fp kAlmostOne = fp_frac(99'998, 100'000);   // "+1 when the fraction is > 0.99998"
constexpr Fp kRatioScale = fp_frac(1'001, 1'000);
constexpr Fp kFecFactor = fp_frac(976, 1'000);
constexpr Fp kFastSkew = fp_frac(6, 10'000);
constexpr Fp kStartError = fp(1'000);
constexpr Fp kDscMarginLow = fp_frac(49, 100), kDscMarginHigh = fp_frac(56, 100);
constexpr int64_t kExtraPixelClockDelay = 4, kHblankMargin = 4, kDscHblankMargin = 8, kMaxDelay = 1'023;
constexpr uint32_t kTuMin = 32, kTuMax = 64, kBoundaryMax = 15;

// int(x) with the 0.99998 rule.
constexpr int64_t count_of(Fp x) { return floor_int(x) + ((x & (kOne - 1)) > kAlmostOne); }

struct Pass {
  Fp lclk, pclk, ratio, original_ratio;
  Fp width, hporch;        // the line width and porch in pixels (fractional after the DSC adjustment)
  int64_t hactive, bpp, lanes;
};

// Algorithms 4.3: the compressed bytes per line, with the end-of-chunk padding per slice, as a width of 3-byte pixels; the pixel
// clock and the porch scale with it.
bool apply_dsc(const DpTuInput& in, Pass* p) {
  if (in.dsc_ratio_x100 < 100 || in.dsc_slices == 0 || in.dsc_slices > 64) [[unlikely]] return false;
  const Fp per_pixel = div(fp(p->bpp), fp_frac(in.dsc_ratio_x100, 100));
  const int64_t bytes = floor_int(div(mul(p->width, per_pixel), fp(8)));
  const int64_t slices = in.dsc_slices;
  const int64_t per_slice = bytes / slices;
  if (per_slice == 0) [[unlikely]] return false;
  const int64_t eoc = per_slice % p->lanes;
  const int64_t dwidth = per_slice * slices + p->lanes * slices + (eoc != 0 ? (p->lanes - eoc) * slices : 0);
  const Fp width = fp_frac(dwidth, 3);
  const Fp pclk = div(mul(p->pclk, width), p->width);
  p->hporch = mul(p->hporch, div(pclk, p->pclk));
  p->pclk = pclk;
  p->width = width;
  return pclk > 0;
}

}  // namespace

bool compute_dp_tu(const DpTuInput& in, DpTuParams* out) {
  if (out == nullptr || in.link_rate_khz == 0 || in.pixel_khz == 0 || in.hactive == 0 || in.htotal <= in.hactive) [[unlikely]] return false;
  if ((in.lanes != 1 && in.lanes != 2 && in.lanes != 4) || in.bpp == 0 || in.bpp > 48 || in.hactive > 16'384) [[unlikely]] return false;
  int64_t bpp = in.bpp;
  if (in.encoding == DpPixelEncoding::Yuv422) {
    if (bpp % 3 != 0) [[unlikely]] return false;
    bpp = bpp * 2 / 3;
  }
  Pass p{};
  p.lclk = fp_frac(in.link_rate_khz, 1'000);
  p.pclk = fp_frac(in.pixel_khz, 1'000);
  p.hactive = in.hactive;
  int64_t hporch = in.htotal - in.hactive;
  p.bpp = bpp;
  p.lanes = in.lanes;
  if (in.encoding == DpPixelEncoding::Yuv420) {
    p.pclk /= 2;
    p.hactive /= 2;
    hporch /= 2;
  }
  p.width = fp(p.hactive);
  p.hporch = fp(hporch);
  if (p.pclk == 0 || p.hactive == 0) [[unlikely]] return false;
  if (in.dsc && !apply_dsc(in, &p)) [[unlikely]] return false;
  if (in.fec) p.lclk = mul(p.lclk, kFecFactor);

  // 4.1 first pass.
  const int64_t first_margin = ceil_int(div(mul(fp(kExtraPixelClockDelay), p.lclk), p.pclk));
  p.ratio = div(div(div(mul(p.pclk, fp(bpp)), fp(8)), fp(p.lanes)), p.lclk);
  p.original_ratio = p.ratio;
  if (p.original_ratio > kOne) [[unlikely]] return false;   // more data than link symbols
  if (p.hactive % p.lanes != 0 && floor_int(p.ratio) == 0 && !in.dsc) p.ratio = mul(p.ratio, kRatioScale);
  int64_t hblank_margin = kHblankMargin;
  if (floor_int(p.ratio) >= 1) {
    p.ratio = kOne;   // and no DSC margin adjustment
  } else if (in.dsc && p.ratio >= kDscMarginLow && p.ratio <= kDscMarginHigh) {
    hblank_margin = kDscHblankMargin;
  }

  Fp best = kStartError;
  uint32_t tu_desired = kTuMin;
  for (uint32_t tu = kTuMin; tu <= kTuMax; ++tu) {
    const Fp rt = mul(p.ratio, fp(tu));
    const Fp err = fp(ceil_int(rt)) - rt;
    if (err < best) {
      best = err;
      tu_desired = tu;
    }
  }
  int64_t valid = ceil_int(mul(p.ratio, fp(tu_desired)));
  const Fp line_bytes = div(mul(p.width, fp(bpp)), fp(8));
  const int64_t n_tus = count_of(div(line_bytes, fp(valid)));
  const bool even_legacy = n_tus % p.lanes == 0;
  const Fp extra = mul(fp(valid) - mul(p.original_ratio, fp(tu_desired)), fp(n_tus + 1));
  const int64_t extra_bytes = extra > 0 ? ceil_int(extra) : 0;   // (a negative excess needs no extra bytes)
  const int64_t extra_pclk = ceil_int(div(fp(extra_bytes * 8), fp(bpp)));
  const int64_t extra_lclk = ceil_int(div(mul(fp(extra_pclk), p.lclk), p.pclk));
  int64_t delay = extra_lclk + (tu_desired - valid) + first_margin;
  const Fp hbp_time = div(p.hporch - fp(hblank_margin), p.pclk);
  const Fp delay_time = div(fp(delay), p.lclk);
  const bool hblank_violated = hbp_time < delay_time || div(p.width, p.pclk) < delay_time;
  Fp diff_abs = fp_abs(fp(valid) - mul(p.ratio, fp(tu_desired)));
  if (floor_int(diff_abs) == 0 && diff_abs <= 0xffff) diff_abs = 0;

  // 4.2 boundary moderation.
  bool moderation = false, even_bf = false;
  uint32_t upper_count = 0, lower_count = 0;
  if (diff_abs != 0 || hblank_violated) {
    const int64_t n_symbols = ceil_int(line_bytes);
    for (int64_t extra_pixclk = kExtraPixelClockDelay; extra_pixclk >= 1; --extra_pixclk) {
      bool lower_error_seen = false;
      Fp err = kStartError;
      const int64_t margin = ceil_int(div(mul(fp(extra_pixclk), p.lclk), p.pclk));
      for (uint32_t tu = kTuMin; tu <= kTuMax; ++tu) {
        const Fp ratio_tu = mul(p.ratio, fp(tu));
        const Fp original_tu = mul(p.original_ratio, fp(tu));
        const int64_t nvb = ceil_int(ratio_tu);
        for (uint32_t upper = 1; upper <= kBoundaryMax; ++upper) {
          for (uint32_t lower = 1; lower <= kBoundaryMax; ++lower) {
            const int64_t pair = upper + lower;
            const Fp avg = div(fp(upper * nvb + lower * (nvb - 1)), fp(pair));
            const int64_t tus = count_of(div(line_bytes, avg));
            const Fp rem_per_lane = div(fp(n_symbols) - mul(fp(tus), avg), fp(p.lanes));
            const Fp last_partial = div(rem_per_lane, fp(tu));
            const int64_t tus_per_lane = tus / p.lanes;
            const int64_t paired = tus_per_lane / pair;
            const int64_t remainder = tus_per_lane - paired * pair;
            const int64_t rem_upper = remainder < upper ? remainder : upper;
            const int64_t rem_lower = remainder - rem_upper;
            const int64_t total_valid = paired * (upper * nvb + lower * (nvb - 1)) + rem_upper * nvb + rem_lower * (nvb - 1);
            const Fp denominator = rem_per_lane != 0 ? fp(tus_per_lane) + last_partial : fp(tus_per_lane);
            if (denominator <= 0) continue;   // no whole TU per lane: the effective rate is undefined
            const Fp effective = div(fp(total_valid) + rem_per_lane, denominator);
            const Fp nn_err = effective - ratio_tu;
            const Fp n_err = avg - ratio_tu;
            const bool even = tus % p.lanes == 0;
            const int64_t tus_incl = ceil_int(div(line_bytes, avg));
            const Fp e1 = mul(avg - original_tu, fp(tus_incl));
            const Fp e2 = mul(fp(int64_t{upper} * p.lanes), fp(nvb) - original_tu);
            const int64_t bytes = (e1 > 0 ? ceil_int(e1) : 0) + (e2 > 0 ? ceil_int(e2) : 0);
            const int64_t pclks = ceil_int(div(fp(bytes * 8), fp(bpp)));
            const int64_t lclks = ceil_int(div(mul(fp(pclks), p.lclk), p.pclk));
            const int64_t candidate_delay = lclks + (tu - nvb + 1) + margin;
            const bool accept = (even || (!even_bf && !even_legacy)) && n_err >= 0 && nn_err >= 0 && nn_err < err &&
                                (nn_err < diff_abs || hblank_violated) && nvb - 1 > 0 && hbp_time >= div(fp(candidate_delay), p.lclk) &&
                                candidate_delay <= kMaxDelay;
            if (accept) {
              err = nn_err;
              upper_count = upper;
              lower_count = lower;
              tu_desired = tu;
              valid = nvb;
              delay = candidate_delay;
              moderation = true;
              even_bf = true;
            } else if (!lower_error_seen && nn_err < diff_abs) {
              lower_error_seen = true;
            }
          }
        }
      }
      if (moderation || !lower_error_seen) break;
    }
  }
  if (in.async) {
    const Fp skew = fp(ceil_int(mul(kFastSkew, p.width)));
    delay += floor_int(div(mul(skew, div(fp(bpp), fp(8))), mul(p.original_ratio, fp(p.lanes))));
  }
  if (delay < 0 || delay > 0xffff) [[unlikely]] return false;

  *out = DpTuParams{};
  out->tu_size = tu_desired;
  out->valid_boundary_link = static_cast<uint32_t>(valid);
  out->delay_start_link = static_cast<uint32_t>(delay);
  out->boundary_moderation = moderation;
  out->min_hblank_violated = hblank_violated;
  if (moderation) {
    out->valid_lower_boundary_link = static_cast<uint32_t>(valid - 1);
    out->upper_boundary_count = upper_count;
    out->lower_boundary_count = lower_count;
  }
  return true;
}

}  // namespace hardware::qcom_display
