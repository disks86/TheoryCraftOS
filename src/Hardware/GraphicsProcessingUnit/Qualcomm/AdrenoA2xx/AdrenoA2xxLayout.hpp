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

// Memory and GMEM layout of A2xx surfaces (docs/Hardware/Qualcomm/AdrenoA2xx.md 9 "GMEM" and "Surface layout in memory", 11 "GMEM tiling"
// steps 1-2):
//
//   surface_layout()   pitch and rows of every mip level, level sizes and offsets (Mesa's rules, which match Xenos with PACKED_MIPS clear), the
//                      texture-constant PITCH and the resolve pitch
//   tiled_offset_2d/3d the Xenos tiled address (Xenia; not tested on A2xx, so the driver keeps surfaces linear and uses these only to read or write
//                      a surface something else tiled)
//   gmem_tile_layout() where the colour and depth halves of one tile go in GMEM (colour at 0, depth at the next 16 KiB, or 32 KiB for the A20x
//                      fast clear)
//   plan_bins()        the tile size search and the tile grid of a frame, visited in serpentine order by tile()
//
// Everything is integer arithmetic on checked ranges: a size that does not fit the 32-bit GPU address space or the hardware fields is refused, never
// wrapped.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a2xx {

inline constexpr uint32_t kSurfaceAlignBlocks = 32;     // pitch and rows align to 32 blocks
inline constexpr uint32_t kLevelAlignBytes = 4096;      // every level (and slice) starts on a 4 KiB boundary
inline constexpr uint32_t kMaxMipLevels = 14;           // log2(8192) + 1
inline constexpr uint32_t kMaxTextureWidth2d = 8192;    // SQ_TEX_2 WIDTH [12:0] holds width - 1
inline constexpr uint32_t kMaxTextureWidth3d = 2048;    // 3D: WIDTH [10:0], HEIGHT [21:11]
inline constexpr uint32_t kMaxTextureDepth3d = 1024;    // 3D: DEPTH [31:22]
inline constexpr uint32_t kMaxTextureWidth1d = 1u << 24;

constexpr uint32_t align_up(uint32_t value, uint32_t alignment) { return (value + alignment - 1) / alignment * alignment; }
// The smallest power of two >= value (value 0 and 1 give 1); values above 2^31 give 0 (the caller refuses them first).
constexpr uint32_t next_power_of_two(uint32_t value) {
  return value <= 1 ? 1u : value > (1u << 31) ? 0u : 1u << (32 - __builtin_clz(value - 1));
}
constexpr uint32_t log2_exact(uint32_t power_of_two) { return static_cast<uint32_t>(__builtin_ctz(power_of_two)); }

enum class SurfaceKind : uint8_t { Texture1d, Texture2d, Texture3d, Cube };

struct SurfaceDesc {
  SurfaceKind kind = SurfaceKind::Texture2d;
  uint32_t width = 1, height = 1, depth = 1;  // in texels (depth only for 3D)
  uint32_t array_size = 1;                    // array layers (6 for a cube: its faces)
  uint32_t levels = 1;                        // mip levels, 1..kMaxMipLevels
  uint32_t block_bytes = 4;                   // bytes per block: 1, 2, 4, 8, 16 (or 12 for 32_32_32_FLOAT)
  uint32_t block_width = 1, block_height = 1; // 4 x 4 for compressed formats
};

struct LevelLayout {
  uint32_t width_blocks = 0, height_blocks = 0, depth = 0;   // this level's size (blocks; depth in slices)
  uint32_t pitch_bytes = 0;    // row pitch
  uint32_t rows = 0;           // rows of blocks stored (aligned, power of two above level 0)
  uint32_t slice_bytes = 0;    // align(pitch x rows, 4096): one slice or layer of this level
  uint32_t offset = 0;         // from the surface start
};

struct SurfaceLayout {
  LevelLayout level[kMaxMipLevels];
  uint32_t levels = 0;
  uint32_t layers = 1;         // array size (6 for a cube)
  uint32_t total_bytes = 0;
  // Texture constant dword 0 PITCH: row pitch of level 0 in pixels / 32.
  uint32_t texture_pitch_field() const;
  // RB_COPY_DEST_PITCH for a resolve into `level`: that level's pitch in pixels / 32.
  uint32_t resolve_pitch_field(uint32_t level_index) const;
  // Byte offset of (level, layer or 3D slice) from the surface start.
  [[nodiscard]] Optional<uint32_t> offset_of(uint32_t level_index, uint32_t layer, uint32_t slice = 0) const;
  uint32_t block_bytes = 0;
  uint32_t block_width = 1;
};

enum class LayoutError : uint8_t { None, BadSize, BadFormat, BadLevels, TooLarge };
const char* layout_error_name(LayoutError error);

// Mesa's linear layout: pitch0 = align(width_blocks x cpp, 32 x cpp); level n > 0: next_power_of_two(align(max(pitch0 >> n, 1), 32 x cpp)); rows of
// level n = align(max(height_blocks >> n, 1), 32), a power of two above level 0; slice = align(pitch x rows, 4096); level n starts after the earlier
// levels' slice x depth(level) x layers.
[[nodiscard]] LayoutError surface_layout(const SurfaceDesc& desc, SurfaceLayout& out);

// --- The Xenos tiled address (9; Xenia texture_address.h, untested on A2xx) ---
// x, y, z in blocks; pitch and height in blocks, aligned to 32 (the caller aligns them; others are refused through tiled_surface_bytes()); `block_bytes`
// a power of two (1-16).
uint64_t tiled_offset_2d(uint32_t x, uint32_t y, uint32_t pitch_blocks, uint32_t block_bytes);
uint64_t tiled_offset_3d(uint32_t x, uint32_t y, uint32_t z, uint32_t pitch_blocks, uint32_t height_blocks, uint32_t block_bytes);
// Whole 32 x 32 (2D) or 32 x 32 x 4 (3D) macro tiles; empty for a block size that is not a power of two or a size over 4 GiB.
[[nodiscard]] Optional<uint64_t> tiled_surface_bytes(uint32_t width_blocks, uint32_t height_blocks, uint32_t depth, uint32_t block_bytes, bool three_d);

// --- GMEM (9, 11) ---
inline constexpr uint32_t kGmemAlignBytes = 16 * 1024, kGmemAlignFastClearBytes = 32 * 1024;
inline constexpr uint32_t kBinAlign = 32, kMaxBinWidth = 512;
// The alignment of a GMEM surface: 32 KiB on A20x when the frame contains a clear (the fast clear's "lines" need it), else 16 KiB.
constexpr uint32_t gmem_alignment(bool a20x_fast_clear) { return a20x_fast_clear ? kGmemAlignFastClearBytes : kGmemAlignBytes; }

struct GmemTile {
  uint32_t color_base = 0;     // GMEM byte offset (0)
  uint32_t depth_base = 0;     // 0 when there is no depth buffer
  uint32_t bytes = 0;          // the end of the last surface
};
// Colour at 0 taking color_bytes x bin_w x bin_h, depth (depth_bytes 0: none) at the next aligned offset.
GmemTile gmem_tile_layout(uint32_t color_bytes, uint32_t depth_bytes, uint32_t bin_w, uint32_t bin_h, bool a20x_fast_clear);

struct BinPlan {
  uint32_t origin_x = 0, origin_y = 0;   // the area origin rounded down to 32 pixels
  uint32_t width = 0, height = 0;        // the area from that origin
  uint32_t bin_w = 0, bin_h = 0;         // full-size tile
  uint32_t nx = 0, ny = 0;
  GmemTile gmem;
  uint32_t tiles() const { return nx * ny; }
};
struct Tile {
  uint32_t x = 0, y = 0;                 // screen position of the tile's top-left corner
  uint32_t w = 0, h = 0;                 // clipped to the area
  uint32_t column = 0, row = 0;
};
enum class BinError : uint8_t { None, EmptyArea, DoesNotFit };
// Mesa's search (11, step 1): nx grows until bin_w <= 512; while the tile does not fit the GMEM, grow nx if ny > nx, else ny; then try
// (nx - 1, ny + 1) and (nx + 1, ny - 1) when they make fewer tiles and fit; finally nx, ny = ceil(size / bin size). The area origin is rounded down to
// 32 pixels and the area widened by what that adds.
[[nodiscard]] BinError plan_bins(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color_bytes, uint32_t depth_bytes,
                                 bool a20x_fast_clear, uint32_t gmem_bytes, BinPlan& out);
// Tile `index` (0 .. tiles() - 1) in visiting order: row by row, rows 0, 2, 4, ... right to left (Mesa's serpentine order); edge tiles clipped.
[[nodiscard]] Optional<Tile> tile(const BinPlan& plan, uint32_t index);

}  // namespace hardware::adreno_a2xx
