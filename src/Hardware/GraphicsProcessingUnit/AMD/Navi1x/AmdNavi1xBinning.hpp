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

// Primitive binning of Navi 1x (docs/Hardware/AMD/Navi1x.md 11.13, PA_SC_BINNER_CNTL_0): radeonsi's per-draw rules on GFX10 - binning
// off (mode 2, 128 x 128 or 128 x 64), off for the kill-with-early-Z case on chips with more than 4 render backends, and on (mode 0) with
// the colour, FMASK and depth bin sizes from the tag budgets, the smaller area winning. PA_SC_BINNER_CNTL_1 is the preamble's (11.6).
//
// Pure functions of the draw state: no locking, no allocation.
#pragma once
#include <stdint.h>
#include "Utility/Optional.hpp"

namespace hardware::amd_navi1x {

inline constexpr uint32_t kMaxColourTargets = 8;

struct BinningState {
  bool binning = true;                // the driver bins this draw (false: rule 1 always)
  uint32_t render_backends = 0;       // the chip's render backends (at least 1)
  uint32_t tcc_blocks = 0;            // the chip's GL2 channels
  // Bound colour targets: bytes per pixel of target i (0: none bound), and whether it has FMASK.
  uint8_t colour_bytes_per_pixel[kMaxColourTargets] = {};
  bool colour_fmask[kMaxColourTargets] = {};
  uint32_t fragments = 1;             // colour fragments: 1, 2, 4 or 8
  uint32_t samples = 1;               // framebuffer samples: 1, 2, 4, 8 or 16 (at least the fragments)
  bool sample_shading = false;        // the pixel shader runs per sample (2 or more iterations)
  bool depth_bound = false;
  uint32_t depth_samples = 1;         // the depth target's samples
  bool depth_test = false;
  bool stencil_test = false;
  bool depth_write = false;
  bool ps_can_kill = false;           // kill, coverage or mask export, alpha-to-coverage
  bool early_depth = false;           // no Z export, or depth before the shader, or conservative Z export
  bool bottom_edge_rule = false;      // the rasteriser's bottom-edge rule (11.14)
};

struct BinSize {
  uint32_t width = 0, height = 0;
  uint64_t area() const { return uint64_t{width} * height; }
};
inline constexpr uint32_t kMinBinWidth = 128, kMinBinHeight = 64, kMaxBinSize = 512;
inline constexpr uint32_t kBinningFpovsPerBatch = 63;

// Rule 3: the colour (and FMASK) bin size and the depth bin size, at least 128 x 64 (512 x 512 for depth without a depth buffer).
// Absent for a state rule 3 cannot size (no render backends, bad sample counts).
[[nodiscard]] Optional<BinSize> colour_bin_size(const BinningState& state);
[[nodiscard]] Optional<BinSize> depth_bin_size(const BinningState& state);
// Rule 2: binning is turned off for this draw.
bool binning_forced_off(const BinningState& state);
// PA_SC_BINNER_CNTL_0 for the draw (rules 1-4). Absent as for the bin sizes.
[[nodiscard]] Optional<uint32_t> binner_cntl_0(const BinningState& state);
// The size fields of a bin size (BIN_SIZE_X/Y for 16 pixels, BIN_SIZE_X/Y_EXTEND = log2(size) - 5 for 32 to 512), absent otherwise.
[[nodiscard]] Optional<uint32_t> bin_size_fields(BinSize size);

}  // namespace hardware::amd_navi1x
