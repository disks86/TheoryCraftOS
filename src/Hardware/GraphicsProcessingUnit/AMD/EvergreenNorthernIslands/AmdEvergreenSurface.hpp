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

// Tiling and surface layout of docs/Hardware/AMD/EvergreenNorthernIslands.md 9.5: the tile_config dword exported to user space, the
// register codes of the 2D parameters, the choice of 2D parameters (Mesa's defaults), the constraints every 2D surface must meet, and
// the miptree layout of linear-general, linear-aligned, 1D-tiled and 2D-tiled surfaces with the stencil plane of a depth/stencil
// surface. Pure integer arithmetic; every size is computed in 64 bits from dimensions bounded first (16384, 16 levels), so nothing
// can wrap.
#pragma once
#include <stdint.h>

namespace hardware::amd_evergreen::surface {

inline constexpr uint32_t kMaxDimension = 16384;
inline constexpr uint32_t kMaxLevels = 16;
inline constexpr uint32_t kMicroTile = 8;   // 8 x 8 elements

enum class ArrayMode : uint8_t { LinearGeneral = 0, LinearAligned = 1, Tiled1D = 2, Tiled2D = 4 };

// 9.5: the decoded tile_config dword.
struct TilingConfig {
  uint32_t pipes = 1;
  uint32_t banks = 4;
  uint32_t group_bytes = 256;
  uint32_t row_bytes = 1024;
};
// False for a code outside the 9.5 table (pipes 0-3, banks 0-2, group 0-1, row 0-2).
[[nodiscard]] bool decode_tile_config(uint32_t tile_config, TilingConfig* out);
// The inverse (false for a value outside the table).
[[nodiscard]] bool encode_tile_config(const TilingConfig& config, uint32_t* out);

// 9.5 register codes. Each returns false for a value the table does not have.
[[nodiscard]] bool num_banks_code(uint32_t banks, uint32_t* code);        // 2, 4, 8, 16 -> 0..3
[[nodiscard]] bool tile_split_code(uint32_t bytes, uint32_t* code);       // 64 .. 4096 -> 0..6
[[nodiscard]] bool dimension_code(uint32_t value, uint32_t* code);        // 1, 2, 4, 8 -> 0..3 (bank width/height, macro aspect)
[[nodiscard]] bool num_banks_from_code(uint32_t code, uint32_t* banks);
[[nodiscard]] bool tile_split_from_code(uint32_t code, uint32_t* bytes);
[[nodiscard]] bool dimension_from_code(uint32_t code, uint32_t* value);

// The 2D parameters of a surface (bank count is the chip's).
struct Tiling2D {
  uint32_t bank_width = 1;
  uint32_t bank_height = 1;
  uint32_t macro_aspect = 1;
  uint32_t tile_split = 1024;          // bytes
  uint32_t stencil_tile_split = 1024;  // bytes, the stencil plane of a depth/stencil surface
};

enum class SurfaceError : uint8_t {
  Ok,
  BadArgument,      // a zero or too-large dimension, too many levels, a bpe or sample count the hardware has not
  No2DTiling,       // MSAA without 2D tiling support (DRM minor below 16)
  BadTiling,        // the 2D parameters break a 9.5 constraint
};
const char* surface_error_name(SurfaceError error);

struct SurfaceRequest {
  uint32_t width = 1, height = 1;      // pixels
  uint32_t depth = 1;                  // 3D depth (mip-reduced); 1 otherwise
  uint32_t array_size = 1;             // array layers or cube faces (not mip-reduced)
  uint32_t levels = 1;
  uint32_t block_width = 1, block_height = 1;   // format block (4 x 4 for compressed formats)
  uint32_t bpe = 4;                    // bytes per block: 1, 2, 4, 8 or 16
  uint32_t samples = 1;                // 1, 2, 4, 8 (16 on the Cayman path, depth only)
  ArrayMode mode = ArrayMode::Tiled2D; // the mode asked for
  bool scanout = false;
  bool depth_surface = false;          // a depth (or depth/stencil) buffer
  bool has_stencil = false;            // depth_surface with a stencil plane
  bool fmask = false;                  // an FMASK surface (never falls back to 1D)
  bool cayman = false;                 // the chip is on the Cayman path (16x depth MSAA)
  bool tiling_2d_supported = true;     // DRM minor >= 16
  bool choose_2d = true;               // pick the 2D parameters (Mesa's defaults); false: use `tiling` as given
  Tiling2D tiling;
};

struct SurfaceLevel {
  uint64_t offset = 0;        // bytes from the base
  uint64_t slice_bytes = 0;   // one layer
  uint64_t bytes = 0;         // the level (slice_bytes x layers)
  uint32_t width = 0, height = 0, depth = 0;   // pixels (level 0 the size; others rounded to a power of two)
  uint32_t nblk_x = 0, nblk_y = 0;   // pitch and height in blocks, aligned
  uint32_t layers = 0;               // depth or array size
  ArrayMode mode = ArrayMode::LinearGeneral;
};

struct SurfaceLayout {
  ArrayMode mode = ArrayMode::LinearGeneral;   // the mode of level 0
  Tiling2D tiling;                             // the parameters chosen (or the sanity values of a non-2D surface)
  uint32_t levels = 0;
  SurfaceLevel level[kMaxLevels];
  uint64_t base_alignment = 0;
  uint64_t bytes = 0;                          // the depth miptree (or the colour surface)
  // The stencil plane of a depth/stencil surface: bpe 1 after the depth miptree, aligned to the base alignment.
  bool has_stencil = false;
  uint64_t stencil_offset = 0;
  SurfaceLevel stencil_level[kMaxLevels];
  uint64_t total_bytes = 0;
};

// 9.5: the parameter sanity check (tile split 64..4096, aspect 1..8 and <= banks, bank width/height 1..8, all powers of two, and
// min(tile_split, 64 x bpe x samples) x bank_height x bank_width >= group bytes).
[[nodiscard]] bool tiling_2d_valid(const TilingConfig& config, const Tiling2D& tiling, uint32_t bpe, uint32_t samples,
                                   uint32_t tile_split);
// Mesa's choice of the 2D parameters for a surface (9.5).
[[nodiscard]] SurfaceError choose_tiling_2d(const TilingConfig& config, const SurfaceRequest& request, Tiling2D* out);
// The whole layout.
[[nodiscard]] SurfaceError layout_surface(const TilingConfig& config, const SurfaceRequest& request, SurfaceLayout* out);

}  // namespace hardware::amd_evergreen::surface
