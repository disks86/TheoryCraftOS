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

// The DisplayPort transfer-unit parameters of the Qualcomm DP controller (docs/Hardware/Qualcomm/DisplayMdpDpu.Algorithms.md section
// 4): the TU size, the valid symbols per TU, the start delay and the optional boundary moderation (alternating TUs of `valid` and
// `valid - 1` symbols) found by the brute-force search of 4.2, in 32.32 fixed point as the document says, and their packing into
// DP_TU, DP_VALID_BOUNDARY and DP_VALID_BOUNDARY_2 of the link block. Pure integer arithmetic (128-bit intermediates).
#pragma once
#include <stdint.h>

namespace hardware::qcom_display {

enum class DpPixelEncoding : uint8_t { Rgb444, Yuv422, Yuv420 };

struct DpTuInput {
  uint32_t link_rate_khz = 0;   // per lane link symbol clock: 162000, 270000, 540000, 810000 (any non-zero rate is computed)
  uint32_t pixel_khz = 0;       // the mode's pixel clock
  uint32_t hactive = 0, htotal = 0;
  uint32_t lanes = 0;           // 1, 2 or 4
  uint32_t bpp = 0;             // bits per pixel of the 4:4:4 format (18, 24, 30, 36); 4:2:2 is derived (24 -> 16, 30 -> 20)
  DpPixelEncoding encoding = DpPixelEncoding::Rgb444;
  bool fec = false;             // forward error correction: the link carries 0.976 of its symbols
  bool async = false;           // asynchronous clock mode (the delay of 4.2's last paragraph); the unit runs synchronous
  // DSC over DP (Algorithms 4.3, DisplayMdpDpu.md 12.7.7): the pixel clock, width and porch are recomputed from the compressed bytes
  // per line, the 1.001 ratio scale is not applied, and the hblank margin is 8 when 0.49 <= ratio <= 0.56. `bpp` stays the source
  // bpp (the compression enters through `dsc_ratio_x100`).
  bool dsc = false;
  uint32_t dsc_ratio_x100 = 0;  // source bpp / compressed bpp in hundredths (200 for 2:1, 300 for 3:1); 100 or more
  uint32_t dsc_slices = 0;      // slices per packet
};

struct DpTuParams {
  uint32_t tu_size = 0;                  // 32 .. 64
  uint32_t valid_boundary_link = 0;      // valid symbols per TU
  uint32_t delay_start_link = 0;
  bool boundary_moderation = false;
  uint32_t valid_lower_boundary_link = 0, upper_boundary_count = 0, lower_boundary_count = 0;
  bool min_hblank_violated = false;      // what the first pass found (the search tries to fix it)

  uint32_t dp_tu() const { return tu_size - 1; }
  uint32_t valid_boundary() const { return valid_boundary_link | delay_start_link << 16; }
  uint32_t valid_boundary_2() const {
    return uint32_t{boundary_moderation} | valid_lower_boundary_link << 1 | upper_boundary_count << 16 | lower_boundary_count << 20;
  }
};

// False when the input cannot be computed: with `dsc`, a ratio below 100, no slices, or fewer compressed bytes than slices; no clock, lanes other than 1, 2, 4, bpp 0 or not a multiple of 3 (4:2:2), hactive 0,
// htotal not above hactive, or a mode the link cannot carry (the data rate above the link's symbol rate).
[[nodiscard]] bool compute_dp_tu(const DpTuInput& in, DpTuParams* out);

}  // namespace hardware::qcom_display
