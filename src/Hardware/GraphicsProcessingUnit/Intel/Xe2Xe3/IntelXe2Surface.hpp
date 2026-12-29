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
// Surface layout on Xe2 and later (docs/Hardware/Intel/Xe2Xe3.md 11.1), as Mesa's isl lays surfaces out, so that images can be shared
// with other drivers: the tiling rules, image alignment, the Tile4 and Tile64 swizzles (IntelXe2SurfaceTables.hpp, generated from the
// document), Tile64 mip tails and the start-level choice, miplevel and slice placement, the array pitch (QPitch), the surface-state
// alignment, QPitch and mip-tail fields, the multisample layouts, and the HiZ and MCS surfaces of a depth or multisampled colour surface.
//
// Units: "elements" are format blocks (one pixel for ordinary formats, 4 x 4 pixels for block-compressed ones); interleaved
// multisample surfaces are laid out at their sample-grid size. Pure functions over values: no state, no locking.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2SurfaceTables.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_xe2 {

enum class Tiling : uint8_t { Linear, X, Tile4, Tile64, HiZ };
enum class SurfaceDim : uint8_t { D1, D2, D3 };

namespace surface_usage {
inline constexpr uint32_t kRenderTarget = 1u << 0;
inline constexpr uint32_t kTexture = 1u << 1;
inline constexpr uint32_t kStorage = 1u << 2;
inline constexpr uint32_t kDepth = 1u << 3;
inline constexpr uint32_t kStencil = 1u << 4;
inline constexpr uint32_t kDisplay = 1u << 5;          // scanout
inline constexpr uint32_t kMcs = 1u << 6;
inline constexpr uint32_t kCpb = 1u << 7;              // coarse-pixel control buffer
inline constexpr uint32_t kVideoDecode = 1u << 8;
inline constexpr uint32_t kHiZ = 1u << 9;
}  // namespace surface_usage

struct SurfaceDesc {
  SurfaceDim dim = SurfaceDim::D2;
  uint32_t width = 1, height = 1, depth = 1;   // pixels; depth for 3D
  uint32_t levels = 1;
  uint32_t array_layers = 1;
  uint32_t samples = 1;                        // 1, 2, 4, 8, 16
  uint32_t bpb = 32;                           // bits per block: 8 to 128, a multiple of 8
  uint8_t block_width = 1, block_height = 1;   // 4 x 4 for block-compressed formats
  uint32_t usage = 0;                          // surface_usage bits
  bool yuv = false;
  bool planar_yuv = false;
  bool volume_2d_compatible = false;           // a 3D surface also viewed as 2D
  bool compressible = false;                   // may be stored compressed (the format supports lossless compression)
  bool software_detile = false;                // software will detile it (no mip tail)
  uint32_t min_miptail_start = 0;              // the caller's lowest acceptable mip-tail start
};

bool surface_desc_valid(const SurfaceDesc& desc);
// The tiling table of 11.1.
bool tiling_allowed(const SurfaceDesc& desc, Tiling tiling);

// --- tiles

struct TileExtent {
  uint32_t width_bytes = 0;        // the logical extent across, in bytes of the surface (the u extent)
  uint32_t rows = 0;               // the logical extent down (the v extent)
  uint32_t depth = 1;              // the r extent (3D Tile64)
  uint32_t samples = 1;            // the s extent (multisampled Tile64)
  uint32_t bytes = 0;              // the tile's size
  uint32_t phys_width_bytes = 0;   // what one tile adds to the row pitch: the u extent, or 128 for HiZ (16 x 16 blocks of 16 bytes
                                   // stored as 128 bytes x 32 rows)
};
// The swizzle of a Tile4 or Tile64 surface (nullptr for linear, X, HiZ, a bpb without a row, or an unknown sample count). 3D Tile64
// has its own rows; interleaved multisample surfaces use the single-sample row (pass samples 1).
const surface_tables::Swizzle* tile_swizzle(Tiling tiling, uint32_t bpb, uint32_t samples, bool dim3d);
// From the swizzle (Tile4, Tile64) or the HiZ tile (16 x 16 blocks of 128 bits in 128 bytes x 32 rows). Empty for linear and for X, whose tile 11.1 does not give.
Optional<TileExtent> tile_extent(Tiling tiling, uint32_t bpb, uint32_t samples, bool dim3d);
// The byte offset inside a tile of byte `u`, row `v`, depth slice `r` and sample `s` (each below its extent).
uint32_t tile_offset(const surface_tables::Swizzle& swizzle, uint32_t u, uint32_t v, uint32_t r, uint32_t s);

// --- alignment

struct ImageAlignment {
  uint32_t width = 0, height = 0, depth = 1;   // elements
};
Optional<ImageAlignment> image_alignment(const SurfaceDesc& desc, Tiling tiling);

// --- multisampling

enum class MsaaLayout : uint8_t { None, Array, Interleaved };
MsaaLayout msaa_layout(const SurfaceDesc& desc);
struct SampleGrid {
  uint32_t width, height;
};
// The interleaved sample grid: 2 x 1, 2 x 2, 4 x 2, 4 x 4 for 2, 4, 8, 16 samples (1 x 1 otherwise).
SampleGrid interleaved_grid(uint32_t samples);

// --- mip tails

inline constexpr uint32_t kNoMipTail = 15;   // the surface-state value
// The first level in the tail, or desc.levels for no tail (Mesa's isl_choose_miptail_start_level, 11.1).
uint32_t choose_miptail_start(const SurfaceDesc& desc, Tiling tiling);
// The offset in elements of tail level `index` (0 to 14) inside the tail tile.
Optional<surface_tables::TailOffset> miptail_slot(uint32_t index, uint32_t bpb, bool dim3d);

// --- layout

struct LevelOffset {
  uint32_t x = 0, y = 0, z = 0;   // elements, inside an array slice; z inside the tile for 3D Tile64
};

struct SurfaceLayout {
  Tiling tiling = Tiling::Linear;
  MsaaLayout msaa = MsaaLayout::None;
  TileExtent tile;                     // linear: 1 x 1
  ImageAlignment alignment;
  uint32_t bytes_per_element = 0;
  uint32_t miptail_start = 0;          // levels: none
  uint32_t slice_width = 0;            // elements of one array slice (slice 0's mip chain)
  uint32_t slice_height = 0;
  uint32_t array_pitch_rows = 0;       // element rows between slices (QPitch)
  uint32_t slices = 0;                 // array slices, x samples for a non-Tile64 array layout, depth for a 3D Tile4/linear surface,
                                       // depth / tile depth for a 3D Tile64 surface
  uint32_t row_pitch = 0;              // bytes
  uint64_t total_rows = 0;
  uint64_t size = 0;                   // bytes
  // RENDER_SURFACE_STATE fields.
  uint8_t halign_code = 0;             // DW0 bits 15:14
  uint8_t valign_code = 0;             // DW0 bits 17:16
  uint32_t qpitch_field = 0;           // DW1 bits 14:0 (and DW7 of the depth, stencil and HiZ commands)
  uint8_t miptail_field = kNoMipTail;  // DW5 bits 11:8 (DW6 bits 29:26 of the depth, stencil and HiZ commands)
};

enum class LayoutStatus : uint8_t {
  Ok,
  BadDesc,           // dimensions, levels, samples or format out of range
  TilingNotAllowed,  // the tiling table of 11.1 refuses it
  NoAlignment,       // no alignment or swizzle for this format and tiling
  FieldOverflow,     // QPitch or the pitch does not fit its field, or the size overflows
};
const char* layout_status_name(LayoutStatus status);

[[nodiscard]] LayoutStatus calc_layout(const SurfaceDesc& desc, Tiling tiling, SurfaceLayout* out);
// The position of `level` (and 3D depth slice `z` of it) in its array slice; empty for a level or z out of range.
Optional<LevelOffset> level_offset(const SurfaceDesc& desc, const SurfaceLayout& layout, uint32_t level, uint32_t z = 0);
// The byte offset of element (x, y) of `level`, array layer `layer` (or 3D slice `z`) and sample `sample` (Tile64 arrays).
Optional<uint64_t> element_offset(const SurfaceDesc& desc, const SurfaceLayout& layout, uint32_t level, uint32_t layer, uint32_t z,
                                  uint32_t sample, uint32_t x, uint32_t y);

// --- auxiliary surfaces

// HiZ of a depth surface (11.1): same dimensions, one sample, 128-bit blocks of 8 x 8 pixels, HiZ tiling. Empty for a stencil, a
// non-depth or an invalid surface.
Optional<SurfaceDesc> hiz_desc(const SurfaceDesc& depth);
struct HizCommandFields {
  uint32_t pitch_minus_1;      // 3DSTATE_HIER_DEPTH_BUFFER DW1 bits 16:0
  uint32_t qpitch;             // DW4 bits 14:0
  uint32_t tiled_mode;         // 3: Tile4 (programmed as Tile4 on Xe-HPG and later)
};
// Empty when the pitch does not fit the 17-bit field.
Optional<HizCommandFields> hiz_command_fields(const SurfaceLayout& hiz);

// MCS bits per pixel: 8 (2 and 4 samples), 32 (8), 64 (16); 0 otherwise.
uint32_t mcs_bits_per_pixel(uint32_t samples);
// MCS of a multisampled array-layout colour surface (2D, one level): single-sampled, the main width, the height rounded up to the main
// surface's vertical alignment, the same layers, Tile4, an alignment of 128 bytes x 4 rows.
Optional<SurfaceDesc> mcs_desc(const SurfaceDesc& main, const SurfaceLayout& main_layout);

}  // namespace hardware::intel_xe2
