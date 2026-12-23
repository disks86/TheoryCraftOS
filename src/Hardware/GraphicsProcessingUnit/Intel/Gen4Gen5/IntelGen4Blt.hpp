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

// The 2D (BLT) commands of docs/Hardware/Intel/Gen4Gen5.md 11.17, which share the render ring: XY_COLOR_BLT (fills, the alpha fix-up)
// and XY_SRC_COPY_BLT (copies), encoded through the generated tables of the Commands companion, with every rule of 11.17:
//
//  - pitch in bytes for linear surfaces, in dwords for tiled ones; linear pitches a multiple of 4, tiled pitches a multiple of the tile
//    width (512 for X); each surface's address a multiple of its pixel size (tiled surfaces start on a tile);
//  - Y-tiled surfaces are refused (no Y-tile select on these chips);
//  - colour depth 0 (8 bit), 1 (565, any 16-bit pixel), 3 (32 bit, with both write-alpha and write-RGB set); 6-byte pixels are copied
//    as three 16-bit units, 8-, 12- and 16-byte pixels as 2, 3 and 4 32-bit units (x coordinates multiplied); other sizes refused;
//  - coordinates are signed 16 bits: the work is cut into chunks of at most 16384 x 16384 units, each addressed from the tile-aligned
//    (or row-aligned, for linear) base address of the chunk plus its intra-tile x and y, so every coordinate stays below 32768;
//  - the alpha fix-up after an X8-to-A8 copy: XY_COLOR_BLT, raster operation 0xF0, colour 0xFFFFFFFF, write-alpha only (byte mask 2).
//
// Unsupported means "not with these commands": the caller falls back to a 3D or CPU copy. Nothing is written on any failure.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Pack.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Surface.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"

namespace hardware::intel_gen4 {

using intel_mem::IntelMemCommandWriter;

struct BltSurface {
  uint32_t address = 0;          // GGTT address
  uint32_t pitch = 0;            // bytes
  Tiling tiling = Tiling::Linear;
  uint32_t bytes_per_pixel = 4;  // 1, 2, 4, 6, 8, 12, 16
};

inline constexpr uint8_t kRopCopy = 0xCC, kRopFill = 0xF0;
inline constexpr uint32_t kBltChunk = 16384;
inline constexpr uint32_t kBltCoordinateLimit = 32768;

// Dwords the operation takes (one command per chunk); 0 if the operation is refused.
uint32_t blt_fill_dwords(GenIndex gen, const BltSurface& dst, uint32_t x, uint32_t y, uint32_t width, uint32_t height);
uint32_t blt_copy_dwords(GenIndex gen, const BltSurface& dst, const BltSurface& src, uint32_t width, uint32_t height);

// Fills the rectangle with `color` (a 1-, 2- or 4-byte pixel value; larger pixels only with a colour that repeats per unit, so they are
// refused). A zero-sized rectangle emits nothing.
[[nodiscard]] MemStatus blt_fill(GenIndex gen, const BltSurface& dst, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                                 uint32_t color, IntelMemCommandWriter& w);
// Copies `width` x `height` pixels from (sx, sy) of `src` to (dx, dy) of `dst` (same pixel size).
[[nodiscard]] MemStatus blt_copy(GenIndex gen, const BltSurface& dst, uint32_t dx, uint32_t dy, const BltSurface& src, uint32_t sx,
                                 uint32_t sy, uint32_t width, uint32_t height, IntelMemCommandWriter& w);
// Alpha forced to 1 on a 32-bit surface (11.17, last rule).
[[nodiscard]] MemStatus blt_alpha_fixup(GenIndex gen, const BltSurface& dst, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                                        IntelMemCommandWriter& w);

}  // namespace hardware::intel_gen4
