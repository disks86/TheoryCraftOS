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

// Surface layout of docs/Hardware/Intel/Gen9Skylake.md 11.2: tile shapes (linear, X, Y, W, Yf, Ys), the alignment of each mip level
// (with its RENDER_SURFACE_STATE encoding), the 2D arrangement used by 2D, cube and 3D surfaces, the Gen9 1D layout, QPitch, the row
// pitch rules, the limits, multisample storage (arrays for colour, interleaved for depth, stencil and HiZ; Ys keeps samples in the tile),
// standard tiling with its mip tail, and the byte offset of an element (the X, Y, Yf and Ys tile swizzles).
//
// Units: an element is a pixel, or a compression block for compressed formats; x positions and widths are in elements, y positions
// and heights in element rows. The tile tables are generated from 11.2 (IntelSklTileTables.hpp).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_skl {

enum class Tiling : uint8_t { Linear, X, Y, W, Yf, Ys };
enum class SurfaceDim : uint8_t { D1, D2, D3, Cube };
enum class SurfaceUsage : uint8_t { Color, Depth, Stencil, HiZ, Mcs, Ccs };

inline constexpr uint32_t kMaxSurfaceDimension = 16384;
inline constexpr uint32_t kMaxSurfaceLayers = 2048;
inline constexpr uint32_t kMaxMipLevels = 15;
inline constexpr uint32_t kMaxPitchBytes = 1u << 18;    // the 18-bit pitch field holds pitch - 1
inline constexpr uint32_t kNoMipTail = 15;              // Mip Tail Start LOD when no level is in a tail (status file, Open gaps)
inline constexpr uint32_t kLinearOverfetchBytes = 64;   // the sampler reads up to one cache line past the last texel
inline constexpr uint32_t kPageBytes4K = 4096;
inline constexpr uint32_t kPageBytes64K = 65536;

// What an element is: its size in bits and the pixels it covers.
struct ElementLayout {
  uint32_t bits = 32;
  uint32_t block_width = 1, block_height = 1;
};
// The element of a format of the companion.
ElementLayout element_of(const format::FormatInfo& info);

struct SurfaceDesc {
  SurfaceDim dim = SurfaceDim::D2;
  Tiling tiling = Tiling::Y;
  SurfaceUsage usage = SurfaceUsage::Color;
  ElementLayout element;
  uint32_t width = 1, height = 1, depth = 1;   // pixels (depth: 3D slices)
  uint32_t layers = 1;                          // array layers (cube: cubes, six faces each)
  uint32_t levels = 1;
  uint32_t samples = 1;                         // 1, 2, 4, 8 or 16
  bool aux_possible = false;                    // an uncompressed colour surface that may get an MCS or CCS (16-element alignment)
  bool depth_16bit = false;                     // depth usage: a 16-bit depth format (8-element alignment)
  bool scanout = false;                         // linear surfaces the display reads: 64-byte pitch
  bool yuv_render_target = false;               // linear YUV render targets: pitch a multiple of twice the element size
};

struct LevelPlacement {
  uint32_t x = 0, y = 0;            // element offset inside array slice 0
  uint32_t width = 0, height = 0;   // the level's extent in elements (unaligned)
  uint32_t depth = 1;               // 3D: slices of this level
  bool in_tail = false;             // part of the mip tail (Yf/Ys)
};

struct SurfaceLayout {
  Tiling tiling = Tiling::Linear;
  uint32_t halign = 0, valign = 0;           // elements
  uint8_t halign_code = 0, valign_code = 0;  // RENDER_SURFACE_STATE encodings (1 = 4, 2 = 8, 3 = 16); 0 where the field is ignored
  uint32_t tile_width_bytes = 0;             // 0 for linear
  uint32_t tile_height = 0;                  // rows; 1 for linear
  uint32_t tile_bytes = 0;
  uint32_t samples = 1;
  bool interleaved = false;                  // MSFMT_DEPTH_STENCIL (width and height scaled by the sample grid)
  bool samples_in_tile = false;              // Ys multisampled: the sample index is part of the tile offset
  uint32_t array_slices = 1;                 // slices QPitch apart: layers, x6 for cube, x samples for arrayed multisampling, 3D depth
  uint32_t slice_width = 0, slice_height = 0;
  uint32_t qpitch = 0;                       // rows between array slices
  uint32_t row_pitch = 0;                    // bytes
  uint32_t total_rows = 0;
  uint64_t size_bytes = 0;                   // what the surface occupies
  uint64_t allocation_bytes = 0;             // what to allocate: page or 64 KiB multiple, the overfetch pad for linear surfaces
  uint32_t base_alignment = 0;               // bytes
  uint32_t mip_tail_start = kNoMipTail;      // first level in the mip tail, kNoMipTail if none
  uint32_t mip_tail_first_slot = 0;
  uint32_t levels = 0;
  LevelPlacement level[kMaxMipLevels];
};

// The tile of a tiling for an element size (Yf/Ys: 1, 2, 4, 8 or 16 bytes) and sample count. False for a combination Yf/Ys cannot hold.
struct TileShape {
  uint32_t width_bytes = 0;   // 0: linear
  uint32_t height = 1;        // rows
  uint32_t width_elements = 0;
};
[[nodiscard]] bool tile_shape(Tiling tiling, uint32_t element_bytes, uint32_t samples, TileShape* out);

// The alignment of each level (11.2 table) in elements and its encoding.
[[nodiscard]] bool level_alignment(const SurfaceDesc& desc, uint32_t* halign, uint32_t* valign);
uint8_t alignment_code(uint32_t alignment);

// The whole layout. BadArgument for a description that breaks a rule of 11.2 (limits, sample counts, a usage with a tiling it may
// not have, a pitch over 256 KiB); Unsupported for what the document does not describe (Yf/Ys for 1D and 3D, Yf/Ys at an element size
// other than 1 to 16 bytes).
[[nodiscard]] intel_mem::MemStatus compute_surface_layout(const SurfaceDesc& desc, SurfaceLayout* out);

// The byte offset of element (x, y) of `level`, array slice `slice` (a layer; for arrayed multisampling the layer, with `sample`
// selecting the slice layer * samples + sample), from the surface base. BadArgument for coordinates outside the level or a slice
// past the end, or sub-byte elements; Unsupported for W tiling and interleaved multisampling (their in-tile layouts are not in the
// document).
[[nodiscard]] intel_mem::MemStatus element_offset(const SurfaceDesc& desc, const SurfaceLayout& layout, uint32_t level, uint32_t slice,
                                                  uint32_t sample, uint32_t x, uint32_t y, uint64_t* out);

// The offset of byte column `x_bytes`, row `y` (and sample) inside one tile.
uint32_t tile_x_offset(uint32_t x_bytes, uint32_t y);   // X: 512 bytes by 8 rows, row-major
uint32_t tile_y_offset(uint32_t x_bytes, uint32_t y);   // Y: 128 bytes by 32 rows, 16-byte columns
// Yf (4 KiB) and Ys (64 KiB): the bit interleave of 11.2. `samples` only for Ys.
uint32_t tile_ys_offset(uint32_t element_bytes, uint32_t samples, uint32_t x_bytes, uint32_t y, uint32_t sample);
uint32_t tile_yf_offset(uint32_t element_bytes, uint32_t x_bytes, uint32_t y);

}  // namespace hardware::intel_skl
