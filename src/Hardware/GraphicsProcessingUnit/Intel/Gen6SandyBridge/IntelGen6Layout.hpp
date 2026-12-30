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

// Tiling and surface layout of Sandy Bridge (docs/Hardware/Intel/Gen6SandyBridge.md sections 9.5, 9.7 and 9.8):
//
//  - the byte offset inside an X, Y or W tile and the address of a pixel in a tiled buffer (9.7), with the CPU-side bit-6 swizzle of 9.6
//    when the buffer is detiled through a plain CPU mapping;
//  - the memory layout of a texture, render target, depth buffer, separate stencil buffer or HiZ buffer (9.8): the image alignment, the
//    "gen4 2D" layout of 1D, 2D and cube surfaces with its array pitch (QPitch), the "gen4 3D" layout, the "gen6 stencil/HiZ" layout that
//    stacks every layer of a level, interleaved 4x multisampling, row pitch, total size, and where each mip level and layer starts;
//  - the fence region (9.5) of an X- or Y-tiled surface, for intel_mem::IntelMemFences.
//
// Coordinates are in samples (after the 2 x 2 interleave of a multisampled surface) unless a name says "elements" (compressed blocks,
// HiZ elements) or "bytes". Every function checks its arguments and returns false, an empty value or a LayoutError instead of computing
// with a value the document does not allow; arithmetic is done in 64 bits and the inputs are bounded, so nothing can wrap.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6FormatTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemFence.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_gen6 {

// The surface format with this value, from the Formats companion. Null for a value Sandy Bridge does not support.
const format::FormatInfo* format_info(uint16_t value);

// ---------------------------------------------------------------- tiling (9.7)

enum class TileMode : uint8_t { Linear, X, Y, W, HiZ };

inline constexpr uint32_t kTileBytes = 4096;

// The memory shape of one 4 KiB tile: the bytes it counts in the pitch and the rows of that pitch it spans. A W tile is 64 x 64 pixels of
// one byte but counts as 128 bytes of pitch (a Y-shaped tile of 32 rows, 9.7). HiZ is taken as 9.8 counts it: a tile covers 16 x 16
// elements of 16 bytes, so 256 bytes of pitch and 16 element rows (the 128 x 32 bytes of the 9.7 table is the same 4 KiB seen as a Y
// tile; the status file lists the difference). Linear: {1, 1}.
struct TileShape {
  uint32_t pitch_bytes;
  uint32_t rows;
};
constexpr TileShape tile_shape(TileMode mode) {
  return mode == TileMode::X        ? TileShape{512, 8}
         : mode == TileMode::Linear ? TileShape{1, 1}
         : mode == TileMode::HiZ    ? TileShape{256, 16}
                                    : TileShape{128, 32};
}

// Byte offset inside a tile (bit lists of 9.7, most significant first).
// X: v[2:0] u[8:0], for u < 512 bytes and v < 8 rows.
constexpr uint32_t x_tile_offset(uint32_t u, uint32_t v) { return ((v & 7u) << 9) | (u & 0x1FFu); }
// Y: u[6:4] v[4:0] u[3:0], for u < 128 bytes and v < 32 rows.
constexpr uint32_t y_tile_offset(uint32_t u, uint32_t v) { return (((u >> 4) & 7u) << 9) | ((v & 31u) << 4) | (u & 15u); }
// W: u[5:3] v[5:2] u[2] v[1] u[1] v[0] u[0], for pixel coordinates u, v < 64.
constexpr uint32_t w_tile_offset(uint32_t u, uint32_t v) {
  return (((u >> 3) & 7u) << 9) | (((v >> 2) & 15u) << 5) | (((u >> 2) & 1u) << 4) | (((v >> 1) & 1u) << 3) | (((u >> 1) & 1u) << 2) |
         ((v & 1u) << 1) | (u & 1u);
}

// A pitch the mode can use: non-zero, a multiple of the tile's pitch bytes (W: 128 per 64 pixels), and at most 128 KiB (the largest
// row pitch a surface state or fence on this generation can hold; 9.5). HiZ is laid out by the hardware only: false.
bool pitch_valid(TileMode mode, uint32_t pitch);

// The byte offset of the pixel at `x` (bytes for Linear, X and Y; pixels for W) and row `y` of a buffer with `pitch` bytes per row
// (W: the doubled pitch of 9.7). Empty for an invalid pitch, x beyond the pitch, HiZ (opaque), or an offset above 2^48.
Optional<uint64_t> tiled_offset(TileMode mode, uint32_t pitch, uint32_t x, uint32_t y);
// The same with the CPU-side bit-6 swizzle of 9.6 applied (X uses the 9/10 mode, Y and W the 9 mode, Linear none; `swizzling` says
// whether set-up turned it on). 9.6 names the X and Y modes only; that W-tiled stencil is swizzled like Y is the reference driver's
// CPU stencil mapping (status file, open gap "W tiling and the swizzle"), and is what lets 11.11's Y-tiled view of a stencil buffer
// reach the same bytes as the stencil unit.
Optional<uint64_t> cpu_offset(TileMode mode, uint32_t pitch, uint32_t x, uint32_t y, bool swizzling);

// 11.11: a W-tiled stencil buffer read or rendered as a Y-tiled R8 surface of the same memory and pitch (twice as wide, half as tall).
// Pixel (x, y) of that view is pixel (wx, wy) of the stencil buffer, wx = ((x & ~0xB) >> 1) | ((y & 1) << 2) | (x & 1),
// wy = ((y & ~1) << 1) | ((x & 8) >> 2) | ((x & 2) >> 1); the reverse is w_to_stencil_view. Both are bijections tile for tile: an 8 x 4
// block of the stencil buffer (wx >> 3, wy >> 2) is a 16 x 2 block of the view (x >> 4, y >> 1).
void stencil_view_to_w(uint32_t x, uint32_t y, uint32_t* wx, uint32_t* wy);
void w_to_stencil_view(uint32_t wx, uint32_t wy, uint32_t* x, uint32_t* y);

// 9.7: the pitch of a W-tiled stencil buffer `width` pixels wide: twice the width rounded up to whole 64-pixel tiles. 3DSTATE_STENCIL_BUFFER
// takes this value minus one. Empty for a width of 0 or above the 8192 of section 1.
Optional<uint32_t> stencil_pitch(uint32_t width);

// ---------------------------------------------------------------- surface layout (9.8)

enum class SurfaceDim : uint8_t { D1, D2, D3, Cube };
enum class SurfaceUsage : uint8_t { Color, Depth, Stencil, HiZ };
// The depth buffer's own formats (9.8; the 3-bit field of 3DSTATE_DEPTH_BUFFER: D32_FLOAT 1, D24_UNORM_X8 3, D16_UNORM 5).
enum class DepthFormat : uint8_t { D32Float = 1, D24UnormX8 = 3, D16Unorm = 5 };
enum class LayoutScheme : uint8_t { Gen4_2d, Gen4_3d, Gen6StencilHiz };

enum class LayoutError : uint8_t {
  Ok,
  BadSize,         // a dimension is 0 or above the limits of section 1, or 1D with a height, or a cube that is not square
  BadLevels,       // no level, more than 14, or more than the largest dimension allows
  BadLayers,       // no layer, more than 512, or layers on a 3D surface or a cube
  BadSamples,      // not 1 or 4, or 4 on a surface that cannot be multisampled (9.8)
  BadFormat,       // unknown colour format, a format without a whole number of bytes per block, or not usable for the purpose
  BadTiling,       // a tiling the usage does not allow (depth Y only, stencil W only, HiZ its own, scanout X or linear)
};
const char* layout_error_name(LayoutError error);

struct SurfaceDesc {
  SurfaceDim dim = SurfaceDim::D2;
  SurfaceUsage usage = SurfaceUsage::Color;
  uint16_t format = 0;                        // Color: the Surface Format value (IntelGen6FormatTables.hpp)
  DepthFormat depth_format = DepthFormat::D32Float;   // Depth only
  TileMode tiling = TileMode::Y;
  uint32_t width = 1, height = 1, depth = 1;  // logical level-0 size in pixels (depth: 3D only)
  uint32_t levels = 1;
  uint32_t layers = 1;                        // array layers; a cube has 6 faces of one layer
  uint32_t samples = 1;                       // 1 or 4
  bool scanout = false;                       // read by the display engine: X or linear, 64-byte pitch, never multisampled
};

inline constexpr uint32_t kMaxLevels = 14;

// Where a level starts and how large it is, in samples.
struct LevelPlacement {
  uint32_t x = 0, y = 0;
  uint32_t width = 0, height = 0;   // aligned to the image alignment (i, j); the stencil/HiZ scheme: to its tile area
  uint32_t depth = 1;               // 3D: minify(D0, l) slices; otherwise 1
};

struct SurfaceLayout {
  SurfaceDesc desc;
  LayoutScheme scheme = LayoutScheme::Gen4_2d;
  uint32_t align_i = 4, align_j = 2;          // image alignment in samples
  uint32_t vertical_alignment = 0;            // the surface state's field: 0 = 2 rows, 1 = 4 rows
  uint32_t block_width = 1, block_height = 1, bytes_per_block = 1;   // samples per element and bytes per element
  uint32_t phys_width = 0, phys_height = 0;   // level 0 in samples (2W x 2H for 4x MSAA)
  uint32_t layers = 1;                        // physical array layers (6 for a cube)
  uint32_t slice_width = 0, slice_height = 0; // one array slice (2D scheme), samples
  uint32_t layer_pitch = 0;                   // rows of samples between array layers (QPitch, or H in the stencil/HiZ scheme); 0 if one layer
  uint32_t qpitch_elements = 0;               // QPitch in element rows (compressed formats: divided by the block height)
  uint32_t total_width = 0, total_height = 0; // samples
  uint32_t row_pitch = 0;                     // bytes (W: the doubled pitch)
  uint32_t rows = 0;                          // element rows of memory covered (before the tile-height rounding)
  uint64_t size = 0;                          // bytes, a multiple of 4 KiB
  uint32_t levels = 1;
  LevelPlacement level[kMaxLevels];
};

// Computes the whole layout. `out` is only written on success.
[[nodiscard]] LayoutError compute_layout(const SurfaceDesc& desc, SurfaceLayout* out);

// Where layer (or 3D slice) `layer` of `level` starts, in samples. False if either is out of range.
[[nodiscard]] bool image_position(const SurfaceLayout& layout, uint32_t level, uint32_t layer, uint32_t* x, uint32_t* y);

// Where sample s of pixel (x, y) of a 4x interleaved surface is in its single-sampled view (11.11: X' = ((x & ~1) << 1) | ((s & 1) << 1) |
// (x & 1), Y' = ((y & ~1) << 1) | (s & 2) | (y & 1): the samples of a 2 x 2 block of pixels are interleaved in a 4 x 4 block of the view.
// 9.8 describes each pixel's samples as one 2 x 2 block, which 11.11's formula of the hardware's layout contradicts: status file). False
// for s > 3 or a pixel past the largest surface.
[[nodiscard]] bool interleaved_sample(uint32_t x, uint32_t y, uint32_t s, uint32_t* sx, uint32_t* sy);

// How the hardware is pointed at one image: the byte offset of the tile (linear: the element) that contains its start, and the remainder
// inside that tile in elements and rows (the surface state's X and Y offset). For the stencil/HiZ scheme the remainder is zero by
// construction and the layer is selected by "minimum array element" (9.8): `layer` must then be 0.
struct ImageAddress {
  uint64_t offset = 0;
  uint32_t x_elements = 0, y_rows = 0;
};
[[nodiscard]] bool image_address(const SurfaceLayout& layout, uint32_t level, uint32_t layer, ImageAddress* out);

// The byte offset of element (x, y) (in elements, relative to the image's start) of a level and layer, for CPU access to Linear, X, Y and
// W surfaces, with the bit-6 swizzle when `swizzling`. False out of range and for HiZ (its content is opaque, 9.7).
[[nodiscard]] bool element_offset(const SurfaceLayout& layout, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, bool swizzling,
                                  uint64_t* offset);

// 9.5: the fence region that presents an X- or Y-tiled surface bound at `gtt_address` linearly through the aperture (the whole size,
// which is a whole number of tile rows). False for other tilings, a surface that is not a whole number of tile rows, or an address that
// is not page aligned or would end above 4 GiB.
[[nodiscard]] bool fence_region(const SurfaceLayout& layout, uint64_t gtt_address, intel_mem::FenceRegion* out);

}  // namespace hardware::intel_gen6
