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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpMvid.hpp"

namespace hardware::qcom_display {

void dp_best_rational(uint64_t numerator, uint64_t denominator, uint64_t max_p, uint64_t max_q, uint64_t* p_out, uint64_t* q_out) {
  uint64_t n = numerator, d = denominator;
  uint64_t p0 = 0, p1 = 1, q0 = 1, q1 = 0;
  while (d != 0) {
    const uint64_t dp = d;
    const uint64_t a = n / d;
    d = n % d;
    n = dp;
    const uint64_t p2 = p0 + a * p1, q2 = q0 + a * q1;
    if (p2 > max_p || q2 > max_q) {
      uint64_t t = ~uint64_t{0};
      if (q1 != 0) t = (max_q - q0) / q1;
      if (p1 != 0) {
        const uint64_t tp = (max_p - p0) / p1;
        t = tp < t ? tp : t;
      }
      // The semi-convergent p0 + t * p1 when it is closer than p1 / q1 (or there is no p1 / q1 yet).
      if (q1 == 0 || 2 * t > a || (2 * t == a && q0 * dp > q1 * d)) {
        p1 = p0 + t * p1;
        q1 = q0 + t * q1;
      }
      break;
    }
    p0 = p1, p1 = p2, q0 = q1, q1 = q2;
  }
  *p_out = p1;
  *q_out = q1;
}

bool compute_dp_mvid(uint32_t link_rate_khz, uint32_t stream_khz, bool yuv420, DpMvid* out) {
  uint32_t pixel_div = 0, nvid_scale = 1;
  switch (link_rate_khz) {
    case 162'000:
    case 270'000: pixel_div = 2; break;
    case 540'000: pixel_div = 4, nvid_scale = 2; break;
    case 810'000: pixel_div = 6, nvid_scale = 3; break;
    default: return false;
  }
  if (out == nullptr || stream_khz == 0) [[unlikely]] return false;
  const uint64_t dispcc_input = uint64_t{link_rate_khz} * 10 / pixel_div;
  uint64_t den = 0, num = 0;
  dp_best_rational(dispcc_input, stream_khz, 0xffff, 0xffff, &den, &num);
  const uint32_t n = ~static_cast<uint32_t>(den - num) & 0xffff;
  uint32_t mvid = (static_cast<uint32_t>(num) & 0xffff) * 5;
  uint32_t nvid = (~n & 0xffff) + (static_cast<uint32_t>(num) & 0xffff);
  if (nvid == 0) [[unlikely]] return false;
  if (nvid < 0x8000) {
    const uint32_t k = 0x8000 / nvid;
    mvid *= k;
    nvid *= k;
  }
  if (yuv420) mvid /= 2;
  nvid *= nvid_scale;
  out->mvid = mvid;
  out->nvid = nvid;
  return true;
}

}  // namespace hardware::qcom_display
