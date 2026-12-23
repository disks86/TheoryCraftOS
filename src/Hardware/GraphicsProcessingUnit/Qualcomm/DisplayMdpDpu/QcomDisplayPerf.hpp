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

// The DPU core clock and bandwidth computation (docs/Hardware/Qualcomm/DisplayMdpDpu.md 15.1, 7.2 step 8): per display the core clock
// it needs and the bandwidth its pipes fetch (with prefill), then over all displays the mode check against the catalog's
// `max_bw_high`, the core clock (the highest, capped at the maximum the platform gives) and the interconnect vote.
//
// Pure integer arithmetic (no floating point in the AArch64 kernel); every product is checked for overflow.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayFormats.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::qcom_display {

enum class PerfError : uint8_t {
  None,
  BadArgument,         // an empty size, no refresh rate, a format missing
  Overflow,            // a product does not fit 64 bits
  BandwidthExceeded,   // the real-time displays need more than the catalog's max_bw_high
};

// The timing of one display, in lines and pixels.
struct PerfMode {
  uint32_t hdisplay;
  uint32_t vtotal;
  uint32_t vfp, vpw, vbp;   // vertical front porch, sync width, back porch
  uint32_t refresh_hz;
};

// One fetch: a pipe, or one rectangle of a multirect pipe, with its part of the plane.
struct PerfFetch {
  const PixelFormat* format;
  uint32_t src_w, src_h;
  uint32_t dst_w, dst_h;
};

struct CrtcPerf {
  uint64_t core_clk_hz;      // core_clk of 15.1, inefficiency included
  uint64_t bw_bytes_per_s;   // crtc_bw of 15.1, inefficiency included
  bool real_time;            // a display (writeback is not)
};

// 15.1 for one display. A display with no fetches still needs the mode's pixel rate.
[[nodiscard]] PerfError compute_crtc_perf(const Catalog& catalog, const PerfMode& mode, ArrayView<const PerfFetch> fetches, bool real_time,
                                          CrtcPerf* out);

// The prefill divisor L of 15.1 (0 when the mode has no vertical blanking at all).
uint32_t prefill_lines_divisor(const PerfMode& mode, uint32_t min_prefill_lines);

struct PerfVote {
  uint64_t core_clk_hz;          // the highest display need, not above max_core_clk_hz
  uint64_t avg_kbps_per_path;    // average vote on each memory path
  uint64_t peak_kbps;            // instantaneous vote: catalog min_dram_ib
  bool clock_capped;             // a display wanted more than max_core_clk_hz
};

// Over all displays: BandwidthExceeded when the real-time displays' summed `bw / 1000` (kB/s) is above max_bw_high (the mode must be
// rejected); otherwise the vote. `max_core_clk_hz` is the platform's maximum core clock (the `core` clock's OPP table); `paths` the
// number of memory interconnect paths (`mdp0-mem`, `mdp1-mem`).
[[nodiscard]] PerfError compute_vote(const Catalog& catalog, ArrayView<const CrtcPerf> crtcs, uint64_t max_core_clk_hz, uint32_t paths, PerfVote* out);

}  // namespace hardware::qcom_display
