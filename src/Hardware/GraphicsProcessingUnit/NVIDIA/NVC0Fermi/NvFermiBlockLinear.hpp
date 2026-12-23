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

// The Fermi block-linear surface layout (docs/Hardware/Nvidia/NVC0Fermi.md section 9.4): the tile-mode word, Mesa's choice of block
// height and depth, mip level and array layer sizes, the byte offset of a texel, and CPU copies between linear memory and a tiled level
// in either GOB arrangement: the plain row-by-row GOB that a correctly kinded BAR1 mapping presents, or the colour low-level arrangement
// that memory read with another kind (kind 0, PRAMIN) shows.
//
// Pure arithmetic over caller-owned views; safe from any thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_fermi {

inline constexpr uint32_t kNvfGobWidth = 64;     // bytes
inline constexpr uint32_t kNvfGobHeight = 8;     // rows
inline constexpr uint32_t kNvfGobBytes = 512;
inline constexpr uint8_t kNvfMaxTileLog2 = 5;    // block height/depth fields: 0-5

// Sizes this unit accepts (the arithmetic stays far inside 64 bits): Fermi's texture limits of 16384 x 16384, 2048 deep, 2048 layers.
inline constexpr uint32_t kNvfMaxSurfaceExtent = 16384;
inline constexpr uint32_t kNvfMaxSurfaceDepth = 2048;
inline constexpr uint32_t kNvfMaxSurfaceLayers = 2048;
inline constexpr uint8_t kNvfMaxLevels = 15;

struct NvFermiTileMode {
  uint8_t log2_height = 0;   // GOBs per block vertically (bits 7:4)
  uint8_t log2_depth = 0;    // GOBs per block in depth (bits 11:8)
};
// The tile-mode word (bits 3:0 width, always 0 on Fermi).
constexpr uint32_t nvf_tile_mode_word(NvFermiTileMode mode) { return uint32_t{mode.log2_height} << 4 | uint32_t{mode.log2_depth} << 8; }
// Decodes a tile-mode word. False for a non-zero width, a height or depth above 5, or bits above 11.
[[nodiscard]] bool nvf_tile_mode_decode(uint32_t word, NvFermiTileMode* out);
// Mesa's choice from the height in rows (of blocks, for compressed formats) and the depth (9.4).
NvFermiTileMode nvf_choose_tile_mode(uint32_t rows, uint32_t depth, bool is_3d);

struct NvFermiBlLevel {
  uint64_t offset = 0;        // from the start of the layer
  uint64_t size = 0;
  uint32_t width = 0;         // elements
  uint32_t height = 0;        // rows
  uint32_t depth = 0;         // slices (1 for 2D)
  uint32_t pitch = 0;         // bytes, a multiple of 64
  NvFermiTileMode tile;
};

struct NvFermiBlSurface {
  uint32_t bytes_per_element = 0;
  uint8_t levels = 0;
  uint16_t layers = 0;
  bool is_3d = false;
  NvFermiBlLevel level[kNvfMaxLevels];
  uint64_t layer_stride = 0;  // the mip chain rounded up to one block of level 0
  uint64_t size = 0;          // layer_stride * layers
};

// The layout of a surface of `width` x `height` elements (rows of blocks for compressed formats), `depth` slices (3D) and `layers` array
// layers, with `levels` mip levels. Each level picks its own tile mode from its own size, as Mesa does for every level. BadArgument for a
// zero or oversized extent, an element of 0 or more than 16 bytes, more levels than the largest extent allows, layers on a 3D surface.
[[nodiscard]] NvFermiStatus nvf_bl_layout(uint32_t width, uint32_t height, uint32_t depth, uint32_t bytes_per_element, uint8_t levels,
                                          uint16_t layers, bool is_3d, NvFermiBlSurface* out);

// The byte offset, inside a level, of byte `x_bytes` of row `y` of slice `z` in the high-level layout (plain GOBs).
uint64_t nvf_bl_offset(const NvFermiBlLevel& level, uint32_t x_bytes, uint32_t y, uint32_t z);
// The offset inside a colour GOB of byte x (0-63) of row y (0-7) in the low-level arrangement of 9.4.
uint32_t nvf_gob_color_offset(uint32_t x, uint32_t y);

enum class NvFermiGobLayout : uint8_t { Plain, Color };

// Copies slice `z` of `level` of `layer` between `linear` (rows of width * bytes_per_element bytes, `linear_pitch` apart) and `tiled`
// (the whole surface). BadArgument for a level, layer or slice outside the surface, a pitch shorter than a row, or a view too small.
[[nodiscard]] NvFermiStatus nvf_bl_store(const NvFermiBlSurface& surface, uint8_t level, uint16_t layer, uint32_t z, NvFermiGobLayout layout,
                                         ConstByteView linear, uint32_t linear_pitch, ByteView tiled);
[[nodiscard]] NvFermiStatus nvf_bl_load(const NvFermiBlSurface& surface, uint8_t level, uint16_t layer, uint32_t z, NvFermiGobLayout layout,
                                        ConstByteView tiled, ByteView linear, uint32_t linear_pitch);

}  // namespace hardware::nv_fermi
