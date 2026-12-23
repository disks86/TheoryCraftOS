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

// Memory layout of textures, render targets and depth buffers on R300-R500 and RS4xx-RS7xx (docs/Hardware/AMD/R300.md 11.18, with
// the format tables of 11.12 and 11.13): the tile alignment table, the choice of micro and macro tiling per level, the mip tree (level
// sizes, strides, rows, offsets), block-compressed formats, the RS600/RS690/RS740 row rules, multisampled targets and the explicit
// pitch. The tables come from the document through generate_tables.py (AmdR300LayoutTables.inc).
//
// Pure functions of the chip and the request; nothing is allocated and no register is touched.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Family.hpp"

namespace hardware::amd_r300 {

// Micro tile mode as the pitch registers and TX_OFFSET encode it (11.13, 11.12): 0 linear, 1 tiled, 2 square tiled.
enum class MicroTile : uint8_t { Linear = 0, Tiled = 1, Square = 2 };

struct TileAlignment {
  uint32_t width = 0;    // pixels
  uint32_t height = 0;   // rows
};
// 11.18 table: the alignment for a pixel size (1, 2, 4, 8 or 16 bytes) and a tiling; false where the table has no entry.
[[nodiscard]] bool tile_alignment(uint32_t bytes_per_pixel, bool macro, MicroTile micro, TileAlignment* out);

// A texture format code of 11.12. `second_table`: TX_FORMAT2 bit 14 (format MSB, R500 group only).
struct FormatInfo {
  uint32_t bits = 0;         // bits per texel, or per block for block formats
  uint32_t block_width = 1;  // texels per block horizontally (4 for DXT/ATI1N/ATI2N, 8 for the one-bit X1 formats)
  uint32_t block_height = 1;
  bool compressed = false;   // DXT1/3/5, ATI1N, ATI2N
  const char* name = "";
};
[[nodiscard]] bool texture_format_info(uint32_t code, bool second_table, FormatInfo* out);
// Bytes of one block (or one texel) of a format: the unit a level's stride is counted in.
inline uint32_t format_block_bytes(const FormatInfo& info) { return info.bits < 8 ? 1u : info.bits / 8; }
// Whether the chip has the format (11.12): ATI2N from the R400 class on, the second table on the R500 group only.
bool texture_format_supported(const AmdR300Chip& chip, uint32_t code, bool second_table);

// 11.13: bytes per pixel of an RB3D_COLORPITCH format code as the kernel checker counts them, 0 for a code without a size; format 5
// (ARGB2101010) exists only on the R500 group.
uint32_t color_bytes_per_pixel(uint32_t format);
bool color_format_supported(const AmdR300Chip& chip, uint32_t format);

// 11.18 "rules for choosing": the micro tile mode a level gets (scanout buffers and levels one row high stay linear, except depth
// buffers), and whether a level of that micro mode is large enough for macro tiling on this chip.
MicroTile preferred_micro_tile(uint32_t bytes_per_pixel, uint32_t level_height, bool depth_buffer, bool scanout);
bool macro_tile_fits(const AmdR300Chip& chip, uint32_t level_width, uint32_t level_height, uint32_t bytes_per_pixel, MicroTile micro);

enum class TextureKind : uint8_t { Texture2D, Rectangle, Texture3D, Cube };
// Auto: the rules of 11.18. Linear: no tiling at all (CPU-mapped buffers). Fixed: at most the given tiling; the per-level rules may
// still turn it off for small levels.
enum class TilingRequest : uint8_t { Auto, Linear, Fixed };

struct LayoutRequest {
  TextureKind kind = TextureKind::Texture2D;
  uint32_t width = 1, height = 1, depth = 1;
  uint32_t levels = 1;              // mip levels, 1 to the full chain
  uint32_t samples = 1;             // 1, or 2, 3, 4, 6 for a multisampled target (GB_AA_CONFIG, 11.15)
  uint32_t format = 0;              // texture format code (11.12)
  bool second_table = false;        // format MSB
  bool depth_buffer = false;        // a ZB target (X16 / 13E3 are 2 bytes, 24/8 is 4)
  bool render_target = false;       // a colour or depth target: the 11.13 size limits apply
  bool scanout = false;             // shown by the CRTC: micro-linear, RS6xx row rules
  bool combined_clear = false;      // depth buffer cleared together with colour through the depth unit (R500)
  TilingRequest tiling = TilingRequest::Auto;
  bool fixed_macro = false;         // TilingRequest::Fixed
  MicroTile fixed_micro = MicroTile::Linear;
};

struct LevelLayout {
  uint64_t offset = 0;              // from the start of the buffer
  uint64_t bytes = 0;               // stride x rows x samples x (6 | depth)
  uint32_t width = 0, height = 0, depth = 0;   // the level's size in texels (after power-of-two rounding)
  uint32_t stride_bytes = 0;        // one row of texels (of blocks for block formats)
  uint32_t rows = 0;                // rows of texels (of blocks)
  bool macro = false;
  MicroTile micro = MicroTile::Linear;
};

inline constexpr uint32_t kMaxLayoutLevels = 13;   // 4096 x 4096 down to 1 x 1

struct BufferLayout {
  LevelLayout level[kMaxLayoutLevels];
  uint32_t level_count = 0;
  uint64_t total_bytes = 0;
  bool explicit_pitch = false;      // TX_FORMAT0 bit 31 with TX_FORMAT2's pitch
  uint32_t pitch_texels = 0;        // level 0 row in texels (the TX_FORMAT2 / RB3D_COLORPITCH pitch)
  uint32_t samples = 1;
  FormatInfo format;
};

enum class LayoutStatus : uint8_t {
  Ok,
  BadSize,        // a dimension is 0, a cube map is not square, depth on a non-3D texture
  TooLarge,       // beyond the chip's texture or render-target limit, or the buffer does not fit in 32 bits
  BadLevels,      // 0 levels, more than the chain has, or mip levels on a rectangle or multisampled buffer
  BadFormat,      // unknown code, or a format the chip does not have
  BadSamples,     // a sample count GB_AA_CONFIG cannot select, or multisampling of a texture, a block format or 16-byte pixels
  BadTiling,      // Fixed tiling that the 11.18 table does not have for the pixel size, or tiling of a block format
};
const char* layout_status_name(LayoutStatus status);

// 11.18 mip tree for `request` on `chip`.
[[nodiscard]] LayoutStatus compute_layout(const AmdR300Chip& chip, const LayoutRequest& request, BufferLayout* out);

// Largest texture dimension (11.12: 11-bit size fields, extended by one bit on the R500 group) and render-target dimension (11.13).
uint32_t max_texture_dimension(const AmdR300Chip& chip);
uint32_t max_render_dimension(const AmdR300Chip& chip);

// Helpers shared with the texture and checker code.
constexpr bool is_power_of_two(uint32_t value) { return value != 0 && (value & (value - 1)) == 0; }
// 0 for a value above 2^31 (no 32-bit power of two holds it).
constexpr uint32_t round_up_power_of_two(uint32_t value) {
  return value <= 1 ? 1u : value > (1u << 31) ? 0u : 1u << (32 - __builtin_clz(value - 1));
}
constexpr uint32_t log2_floor(uint32_t value) { return value == 0 ? 0u : 31u - static_cast<uint32_t>(__builtin_clz(value)); }
constexpr uint32_t log2_ceil(uint32_t value) { return value <= 1 ? 0u : 32u - static_cast<uint32_t>(__builtin_clz(value - 1)); }

}  // namespace hardware::amd_r300
