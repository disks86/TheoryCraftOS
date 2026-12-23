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

// The DisplayPort stream clock M/N values of the Qualcomm DP controller in synchronous clock mode (docs/Hardware/Qualcomm/
// DisplayMdpDpu.Algorithms.md section 5): the pixel divider per link rate, the continued-fraction best rational approximation with
// its semi-convergent step, and the MVID / NVID scaling for DP_SOFTWARE_MVID / DP_SOFTWARE_NVID. Pure integer arithmetic.
#pragma once
#include <stdint.h>

namespace hardware::qcom_display {

// best_rational(N, D, maxP, maxQ): P / Q closest to N / D with P <= maxP and Q <= maxQ (Algorithms 5). D = 0 gives N / 1 clamped.
void dp_best_rational(uint64_t numerator, uint64_t denominator, uint64_t max_p, uint64_t max_q, uint64_t* p, uint64_t* q);

struct DpMvid {
  uint32_t mvid = 0, nvid = 0;
};
// False (nothing to write) for a link rate other than 162000, 270000, 540000 or 810000 kHz, or no stream clock.
[[nodiscard]] bool compute_dp_mvid(uint32_t link_rate_khz, uint32_t stream_khz, bool yuv420, DpMvid* out);

}  // namespace hardware::qcom_display
