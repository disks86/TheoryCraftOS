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

// Surface layout arithmetic of the NV50 family (docs/Hardware/Nvidia/NV50Tesla.md 9.6, and the VRAM row block of 7.2 step 5): tile modes,
// tile and level sizes, array layer strides, the byte offset of a texel in a block-linear surface, linear and video surfaces, MSAA
// factors. Everything that takes sizes from a caller checks its arithmetic and returns false rather than wrap.
#pragma once
#include <stdint.h>

namespace hardware::nv_nv50 {

inline constexpr uint32_t kTileWidthBytes = 64;      // a tile (and a GOB) is 64 bytes wide
inline constexpr uint32_t kGobBytes = 256;           // 64 bytes x 4 rows
inline constexpr uint32_t kTileModeMaxLog = 5;       // height and depth codes 0..5
inline constexpr uint32_t kVideoTileMode = 0x20;     // decoder output: 32-row tiles
inline constexpr uint32_t kVideoHeightAlign = 16;
inline constexpr uint32_t kVideoLayerAlign = 8192;   // one 0x20-mode tile

// Tile mode fields: bits 7:4 height code (4 << n rows), bits 11:8 depth code (1 << n slices).
constexpr uint32_t nv50_tile_height_code(uint32_t mode) { return (mode >> 4) & 0xf; }
constexpr uint32_t nv50_tile_depth_code(uint32_t mode) { return (mode >> 8) & 0xf; }
// False for a code beyond 5.
[[nodiscard]] bool nv50_tile_mode_valid(uint32_t mode);
// Rows, slices and bytes of one tile of `mode` (0 for an invalid mode).
uint32_t nv50_tile_rows(uint32_t mode);
uint32_t nv50_tile_slices(uint32_t mode);
uint32_t nv50_tile_bytes(uint32_t mode);

// Mesa's choice of tile mode for a level `rows` blocks high and `depth` slices deep (depth 1 for 2D), capped at a height code of 2
// (0x20) for 3D textures.
uint32_t nv50_choose_tile_mode(uint32_t rows, uint32_t depth, bool three_d);

struct Nv50Level {
  uint32_t pitch = 0;        // bytes per row, a multiple of 64
  uint32_t rows = 0;         // rows of blocks
  uint32_t depth = 1;        // slices
  uint32_t tile_mode = 0;
};
// pitch x align(rows, tile rows) x align(depth, tile slices). False on a pitch that is not a multiple of 64, an invalid mode or overflow.
[[nodiscard]] bool nv50_level_bytes(const Nv50Level& level, uint64_t* bytes);
// The stride between array layers: the sum of the level sizes, aligned to the size of level 0's tile.
[[nodiscard]] bool nv50_layer_stride(const Nv50Level* levels, uint32_t count, uint64_t* stride);
// The offset of byte (x bytes, y rows, z slices) inside a block-linear level. False outside the level or on a bad level.
[[nodiscard]] bool nv50_block_linear_offset(const Nv50Level& level, uint32_t x, uint32_t y, uint32_t z, uint64_t* offset);

// Pitch rounded up to 64 bytes; false on overflow.
[[nodiscard]] bool nv50_align_pitch(uint32_t bytes, uint32_t* pitch);
// A linear surface: pitch x next power of two of max(rows, 8) bytes (the texture unit prefetches as for a tiled surface).
[[nodiscard]] bool nv50_linear_allocation(uint32_t pitch, uint32_t rows, uint64_t* bytes);
// A video surface (decoder output): tile mode 0x20, pitch aligned to 64, rows to 16; layers spaced by the size aligned to 8 KiB.
struct Nv50VideoSurface {
  uint32_t pitch = 0, rows = 0, tile_mode = kVideoTileMode;
  uint64_t layer_bytes = 0;
};
[[nodiscard]] bool nv50_video_surface(uint32_t width_bytes, uint32_t rows, Nv50VideoSurface* out);

// MSAA storage factors (log2): 1x (0, 0), 2x (1, 0), 4x (1, 1), 8x (2, 1). False for another sample count.
[[nodiscard]] bool nv50_msaa_factors(uint32_t samples, uint32_t* log2_x, uint32_t* log2_y);

// 7.2 step 5: VRAM geometry from CFG0 (0x100200), CFG1 (0x100204), BANKCFG (0x100250) and the partition count.
struct Nv50VramGeometry {
  uint32_t column_bits = 0, row_bits_a = 0, row_bits_b = 0, banks = 0;
  bool two_ranks = false;
  uint64_t row_bytes = 0;      // partitions x banks x 2^column_bits x 8
  uint64_t expected_bytes = 0; // rank A plus rank B when present
  uint64_t row_block = 0;      // row_bytes, x 3 with REORDER_TIMES3
};
[[nodiscard]] bool nv50_vram_geometry(uint32_t cfg0, uint32_t cfg1, uint32_t bankcfg, uint32_t partitions, Nv50VramGeometry* out);

}  // namespace hardware::nv_nv50
