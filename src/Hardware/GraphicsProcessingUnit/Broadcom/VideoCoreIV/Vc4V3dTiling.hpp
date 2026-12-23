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

// The memory layouts of V3D 2.x textures and render targets (docs/Hardware/Broadcom/VideoCoreIV.md section 9, "Surface layouts"): the 64-byte utile,
// the LT (linear tile) and T formats, the layout each mip level takes, strides and level sizes, the mip chain (smallest level first, level 0 on a
// 4 KiB boundary), cube maps, ETC1 in 4x4 blocks, and the full-resolution MSAA tile buffer images.
//
// Every function works on "elements": pixels, or 4x4 blocks of 8 bytes for ETC1 (element_extent() converts). Sizes are uint64_t and every input is
// bounded by kMaxExtent, so nothing here can overflow; a function that is given something outside its rules returns an empty Optional.
#pragma once
#include <stdint.h>
#include "Utility/Optional.hpp"

namespace hardware::vc4_v3d {

// The codes of the Memory Format / Format fields of the packets and of the shader-side layouts.
enum class Layout : uint8_t { Raster = 0, T = 1, Lt = 2 };

inline constexpr uint32_t kUtileBytes = 64;
inline constexpr uint32_t kSubtileBytes = 1024;      // 4 x 4 utiles
inline constexpr uint32_t kTileBytes = 4096;         // 2 x 2 subtiles = 8 x 8 utiles
inline constexpr uint32_t kTileUtiles = 8;           // a T tile is 8 utiles wide and 8 high
inline constexpr uint32_t kLtLimitUtiles = 4;        // a level of at most 4 utiles in either direction is LT
inline constexpr uint32_t kLevelAlignment = 4096;    // level 0 and the cube-map stride (P0 holds address bits 31:12 only)
inline constexpr uint32_t kMaxExtent = 16384;        // larger than anything the hardware takes (4096 render, 2048 texture)
inline constexpr uint32_t kMaxLevels = 13;           // 12 mip levels below a 4096 base: more than the 2048 textures need
inline constexpr uint32_t kMsaaTilePixels = 32;      // a 4x MSAA tile is 32 x 32 pixels
inline constexpr uint32_t kMsaaTileBytes = 16384;    // ... of four 4-byte samples each

struct Utile {
  uint32_t width = 0, height = 0;   // in elements
};
// Section 9 table: cpp 1 -> 8x8, 2 -> 8x4, 4 -> 4x4, 8 -> 2x4. Empty for any other element size.
[[nodiscard]] Optional<Utile> utile_of(uint32_t cpp);

// Byte offset of element (x, y) in an LT image with `stride` bytes per row of elements (a multiple of utile_width * cpp).
[[nodiscard]] Optional<uint64_t> lt_offset(uint32_t cpp, uint64_t stride, uint32_t x, uint32_t y);
// Byte offset of element (x, y) in a T image `width` elements wide (padded to whole tiles: width_aligned() of T).
[[nodiscard]] Optional<uint64_t> t_offset(uint32_t cpp, uint32_t width, uint32_t x, uint32_t y);
// Either of the above, or raster (y * stride + x * cpp), for an image of `width` x `height` elements laid out by layout_size().
[[nodiscard]] Optional<uint64_t> element_offset(Layout layout, uint32_t cpp, uint32_t width, uint32_t height, uint32_t x, uint32_t y);

// The layout a level of `width` x `height` elements takes in a tiled resource: LT when either side is at most 4 utiles, T otherwise.
[[nodiscard]] Optional<Layout> tiled_level_layout(uint32_t cpp, uint32_t width, uint32_t height);

// Stride, padded extent and size of one level in a layout (section 9, "Strides and alignment"). Raster aligns the width to the utile width; a 4x
// MSAA raster resource is aligned to 32 x 32 pixels and has a stride of width * cpp * 4. T aligns both sides to 8 utiles, LT to one utile.
struct LevelSize {
  uint64_t stride = 0;          // bytes per row of elements
  uint32_t aligned_width = 0;   // elements
  uint32_t aligned_height = 0;
  uint64_t bytes = 0;           // stride * aligned_height
};
[[nodiscard]] Optional<LevelSize> layout_size(Layout layout, uint32_t cpp, uint32_t width, uint32_t height, bool msaa = false);

// Which rule gives the extent of mip level n >= 1 (section 9): Mesa lays the chain out from the base rounded up to a power of two
// (max(pot(w0) >> n, 1)), the kernel's bounds check shifts the real size (max(w0 >> n, 1)). Level 0 is the real size in both.
enum class LevelRule : uint8_t { Mesa, Kernel };
uint32_t level_extent(uint32_t base, uint32_t level, LevelRule rule);
// Elements of an extent in pixels: the extent itself, or ceil(pixels / 4) blocks for ETC1.
constexpr uint32_t element_extent(uint32_t pixels, bool etc1) { return etc1 ? (pixels + 3) / 4 : pixels; }

// A whole texture: its mip chain (and six faces for a cube map), placed as Mesa places it.
struct MipChain {
  uint32_t levels = 0;
  Layout layouts[kMaxLevels] = {};
  LevelSize sizes[kMaxLevels] = {};
  uint64_t offsets[kMaxLevels] = {};   // from the start of the resource; offsets[0] is 4 KiB aligned
  uint64_t cube_stride = 0;            // bytes between faces: align(offsets[0] + sizes[0].bytes, 4096)
  uint64_t bytes = 0;                  // the whole resource (six faces of a cube map)
};
struct TextureShape {
  uint32_t width = 0, height = 0;   // pixels, of level 0
  uint32_t levels = 1;              // level 0 included
  uint32_t cpp = 4;                 // bytes per pixel; ignored for ETC1 (8 bytes per 4x4 block)
  bool etc1 = false;
  bool cube = false;
  bool raster = false;              // a linear resource: every level raster (RGBA32R)
};
// Empty when the shape breaks a rule (no levels, too many, extents outside 1..kMaxExtent, an unknown cpp).
[[nodiscard]] Optional<MipChain> mip_chain(const TextureShape& shape, LevelRule rule = LevelRule::Mesa);
// The offset of level `k` relative to level 0 found the hardware's way: level 0's offset minus the sizes of levels 1..k. Matches mip_chain's
// offsets for every level (a test checks it); empty if it would go below the start of the resource.
[[nodiscard]] Optional<uint64_t> level_offset_from_base(const MipChain& chain, uint32_t level);

// Full-resolution (MSAA) tile buffer images (section 9, "MSAA buffers"; 10.4 "Full-resolution buffer addresses"): 32 x 32-pixel tiles of 16 KiB,
// tile (tx, ty) at (ty * ceil(width / 32) + tx) * 16384; sample s of pixel (x, y) inside the tile at
// (y / 2) * 1024 + (x / 2) * 64 + (y & 1) * 8 + (x & 1) * 4 + s * 16.
constexpr uint32_t msaa_tiles_per_row(uint32_t width) { return (width + kMsaaTilePixels - 1) / kMsaaTilePixels; }
[[nodiscard]] Optional<uint64_t> msaa_sample_offset(uint32_t width, uint32_t x, uint32_t y, uint32_t sample);
[[nodiscard]] Optional<uint64_t> msaa_tile_offset(uint32_t width, uint32_t tile_x, uint32_t tile_y);
// The bytes of a whole full-resolution image of width x height pixels (every tile stored): what the unit allocates for its own MSAA buffers.
[[nodiscard]] Optional<uint64_t> msaa_image_bytes(uint32_t width, uint32_t height);
// The size the job check of section 10.6 ("render setup") requires of a full-resolution surface for a tile range up to (max_x_tile, max_y_tile):
// 16384 * (ceil(width / 32) * max_y_tile + max_x_tile), exactly as the document gives it.
[[nodiscard]] Optional<uint64_t> msaa_bounds_bytes(uint32_t width, uint32_t max_x_tile, uint32_t max_y_tile);

}  // namespace hardware::vc4_v3d
