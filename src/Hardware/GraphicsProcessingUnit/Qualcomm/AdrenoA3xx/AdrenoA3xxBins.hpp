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

// GMEM bins and visibility-stream pipes of A3xx tiled rendering (docs/Hardware/Qualcomm/AdrenoA3xx.md 11.10):
//
//   - bins 32-pixel aligned, at most 992 x 992; the counts grown until the bin fits GMEM, then (nx - 1, ny + 1) and (nx + 1, ny - 1) tried for
//     fewer bins; colour buffers 0-3, depth (or packed depth/stencil), then separate stencil, each at a 16 KB aligned GMEM offset;
//   - 8 VSC pipes, each a rectangle of bins (W, H 4-bit fields), assigned left to right then top to bottom with Mesa's tiles-per-pipe growth;
//     a bin's pipe and its index N within the pipe; whether hardware binning may be used (more than 2 bins, the render area at (0, 0), every pipe
//     with W * H <= 32);
//   - the per-batch VSC registers (VSC_BIN_SIZE, VSC_SIZE_ADDRESS, VSC_PIPE[p]) and the per-bin PC_VSTREAM_CONTROL / CP_SET_BIN_DATA / CP_SET_BIN.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a3xx {

inline constexpr uint32_t kBinAlignment = 32, kMaxBinSize = 992;
inline constexpr uint32_t kMaxColourTargets = 4;
inline constexpr uint32_t kVscPipes = 8, kVscPipeMaxSide = 15, kVscPipeMaxBins = 32;
inline constexpr uint32_t kVscSizeBufferBytes = 4096;
inline constexpr uint32_t kGmemPlacementAlignment = 16 * 1024;

struct BinRequest {
  uint32_t x = 0, y = 0;               // the render area's origin (rounded down to 32 here)
  uint32_t width = 0, height = 0;      // the render area, pixels (from the rounded origin to the far edge)
  uint32_t gmem_bytes = 0;
  uint32_t colour_cpp[kMaxColourTargets] = {};   // bytes per pixel of each bound colour buffer (0: unbound)
  uint32_t depth_cpp = 0;              // depth or packed depth/stencil (0: none)
  uint32_t stencil_cpp = 0;            // separate stencil (0: none)
};

struct BinLayout {
  uint32_t x = 0, y = 0, width = 0, height = 0;   // the render area after rounding the origin
  uint32_t bin_width = 0, bin_height = 0;
  uint32_t columns = 0, rows = 0;
  // GMEM offsets (bytes) of each buffer; 0xffffffff where there is none.
  uint32_t colour_base[kMaxColourTargets] = {0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff};
  uint32_t depth_base = 0xffffffff, stencil_base = 0xffffffff;
  uint32_t gmem_used = 0;
  uint32_t bins() const { return columns * rows; }
};
enum class BinError : uint8_t { None, BadArgument, DoesNotFit };
// The layout of 11.10 steps 1-4. DoesNotFit: even a 32 x 32 bin of these buffers is larger than GMEM; BadArgument: an empty area or a cpp above 16.
[[nodiscard]] BinError compute_bins(const BinRequest& request, BinLayout* out);
// The GMEM bytes the buffers of `request` take for bins of `bin_width` x `bin_height` (with the 16 KB placement), and their offsets in `layout`.
uint64_t gmem_bytes_for(const BinRequest& request, uint32_t bin_width, uint32_t bin_height, BinLayout* layout = nullptr);

struct VscPipe {
  uint32_t x = 0, y = 0, w = 0, h = 0;   // in bins
};
struct PipePlan {
  VscPipe pipes[kVscPipes];
  uint32_t pipe_count = 0;
  uint32_t tiles_x = 1, tiles_y = 1;     // bins per pipe in each direction
  uint32_t pipes_per_row = 0;
  // Pipe of the bin at column `column`, row `row`, and the bin's index N in it.
  uint32_t pipe_of(uint32_t column, uint32_t row) const { return (row / tiles_y) * pipes_per_row + column / tiles_x; }
  uint32_t index_in_pipe(uint32_t column, uint32_t row) const {
    const VscPipe& p = pipes[pipe_of(column, row)];
    return (row - p.y) * p.w + (column - p.x);
  }
};
// The pipes for a layout. False when the bins cannot be covered by 8 pipes of at most 15 x 15 bins.
[[nodiscard]] bool assign_pipes(const BinLayout& layout, PipePlan* out);
// 11.10: hardware binning is used when there are more than 2 bins, the area starts at (0, 0) and every pipe holds at most 32 bins.
bool hardware_binning_possible(const BinLayout& layout, const PipePlan& pipes);

// Once per batch: VSC_BIN_SIZE, VSC_SIZE_ADDRESS (a 4 KB buffer), then each pipe's CONFIG, DATA_ADDRESS (`pipe_data[p]`) and DATA_LENGTH
// (`pipe_data_bytes` - 32). Unused pipes are written 0.
void emit_vsc_setup(adreno_cs::StreamWriter& out, const BinLayout& layout, const PipePlan& pipes, uint32_t size_address,
                    ArrayView<const uint32_t> pipe_data, uint32_t pipe_data_bytes);

// The rectangle of bin (column, row), the last row and column clipped to the render area (inclusive corners).
struct BinRect {
  uint32_t x1 = 0, y1 = 0, x2 = 0, y2 = 0;
  uint32_t width() const { return x2 - x1 + 1; }
  uint32_t height() const { return y2 - y1 + 1; }
};
BinRect bin_rect(const BinLayout& layout, uint32_t column, uint32_t row);

// Per bin, 11.10 steps 4-5. With hardware binning: CP_EVENT_WRITE HLSQ_FLUSH, CP_WAIT_FOR_IDLE, PC_VSTREAM_CONTROL = SIZE (pipe W * H) | N,
// CP_SET_BIN_DATA [pipe data, size buffer + 4 * pipe]; without: PC_VSTREAM_CONTROL = 0. Then CP_SET_BIN [0, x1 | y1 << 16, x2 | y2 << 16].
void emit_bin_select(adreno_cs::StreamWriter& out, const BinLayout& layout, const PipePlan* pipes, uint32_t column, uint32_t row, uint32_t size_address,
                     ArrayView<const uint32_t> pipe_data);

}  // namespace hardware::adreno_a3xx
