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

// The Gen12 blitter packets of docs/Hardware/Intel/Gen12XeLP.md 13.1 on the layouts of the Commands companion: XY_BLOCK_COPY_BLT
// (12 dwords) and XY_FAST_COLOR_BLT (11 dwords), with the 12.0 limits (linear and Y-tiled surfaces only, single-sampled, 96 bits per
// pixel only between linear surfaces), and the BLIT_CCTL value (destination MOCS in bits 14:8, source in 6:0, 5.2) that the blitter uses
// when a packet has no MOCS field of its own.
//
// The pitch fields are 18 bits. Their unit is not in the document: the unit writes bytes - 1 for a linear surface and dwords - 1 for a
// Y-tiled one, the Gen9 blitter's rule (linear in bytes, tiled in dwords; docs/Hardware/Intel/Gen9Skylake.Blitter.md) with the "minus one"
// of the reference user-mode driver (status file, open gaps). X2 and Y2 are exclusive.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_xelp {

enum class XeLpBlitTiling : uint8_t { Linear = 0, Y = 1 };

struct XeLpBlitSurface {
  uint64_t address = 0;    // below 2^48; 4 KiB aligned when Y-tiled
  uint32_t pitch = 0;      // bytes; a multiple of the 128-byte tile width when Y-tiled, of 4 otherwise
  XeLpBlitTiling tiling = XeLpBlitTiling::Linear;
  uint32_t mocs = 0;       // the MOCS field ((index << 1) | protected)
  uint32_t x_offset = 0;   // 14-bit tile offsets of the surface's origin
  uint32_t y_offset = 0;
};

struct XeLpBlitRect {
  uint32_t x1 = 0, y1 = 0, x2 = 0, y2 = 0;   // [x1, x2) x [y1, y2), 16-bit coordinates
};

// The colour-depth code of a bits-per-pixel value (8 to 128): 0 to 5. False for any other value.
[[nodiscard]] bool blit_color_depth(uint32_t bits_per_pixel, uint32_t* code);
// The pitch field of a surface. False when the pitch breaks the rules above or does not fit in 18 bits.
[[nodiscard]] bool blit_pitch_field(const XeLpBlitSurface& surface, uint32_t* field);

// XY_BLOCK_COPY_BLT from `source` at (src_x, src_y) to `rect` of `destination`. BadArgument for a bad depth, pitch, address, offset,
// an empty or reversed rectangle, a source rectangle beyond 16 bits, a MOCS of 0 (the packet requires one), or 96 bits per pixel with a
// tiled side.
[[nodiscard]] intel_mem::MemStatus emit_block_copy(intel_mem::IntelMemCommandWriter& w, uint32_t bits_per_pixel,
                                                   const XeLpBlitSurface& destination, const XeLpBlitRect& rect,
                                                   const XeLpBlitSurface& source, uint32_t src_x, uint32_t src_y);
// XY_FAST_COLOR_BLT filling `rect` with `color` (the packed colour of the destination format, up to 128 bits, low dword first).
// BadArgument as for the copy (a MOCS of 0 is allowed: the field has no such rule).
[[nodiscard]] intel_mem::MemStatus emit_fast_color(intel_mem::IntelMemCommandWriter& w, uint32_t bits_per_pixel,
                                                   const XeLpBlitSurface& destination, const XeLpBlitRect& rect, const uint32_t (&color)[4]);

// BLIT_CCTL: destination MOCS index in bits 14:8, source in 6:0, each as (index << 1). Indices 0 to 63.
constexpr uint32_t blit_cctl_value(uint32_t destination_index, uint32_t source_index) {
  return (((destination_index & 0x3fu) << 1) << 8) | ((source_index & 0x3fu) << 1);
}

}  // namespace hardware::intel_xelp
