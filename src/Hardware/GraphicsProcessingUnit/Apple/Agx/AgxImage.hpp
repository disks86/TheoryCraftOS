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

// Image memory layouts (Agx.md 9.3), lossless-compression metadata (9.4) and sparse page tables (9.5), and the pixel formats of
// Agx.Formats.md (generated into AgxFormatTable.hpp).
//
// agx_plan_image computes where every level of every layer lives for the three layouts the texture unit, PBE and ZLS understand:
//   - strided linear: 1D, 2D and 2D arrays, one level, one sample, no block-compressed formats; stride a nonzero multiple of 16
//     (default align(width x bpp, 128)), layer stride align(stride x height, 128);
//   - GPU-tiled: page-sized tiles in raster order, Morton order inside a tile, the level algorithm of 9.3 (padding rows and columns for the
//     large levels, power-of-two levels from the first small level "p" on, the mip tail), page-aligned layers by the rule of 9.3 step 7;
//   - twiddled: each level one power-of-two rectangle in Morton order, layers always page aligned.
// For a compressed (GPU-tiled) image it adds the metadata area after the body (9.4). Element = a pixel, or a compression block of a
// block-compressed format; B = bytes per element times samples (all samples of a pixel are one element).
// All arithmetic is 64-bit and checked: every size and offset of a plan fits, or the plan is refused (Invalid).
#pragma once
#include <stdint.h>
#include "AgxFormatTable.hpp"
#include "AgxStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::agx {

inline constexpr uint32_t kAgxImageMaxLevels = 16;
inline constexpr uint64_t kAgxPageBytes = 16384;
inline constexpr uint64_t kAgxImageAlignment = 128;   // the cache line of 9.3
inline constexpr uint32_t kAgxImageMaxDimension = 16384;

// Formats.
const AgxChannelGeometry* agx_channel_geometry(uint8_t channels);
const AgxFormatInfo* agx_format(const char* name);   // by Mesa pipe_format name ("R8G8B8A8_UNORM"), or null
// Bytes per element of a render format channel (I8 1, I16 2, I32 4, F16 2, U8NORM 1, S8NORM 1, U16NORM 2, S16NORM 2, SRGBA8 1) or of a
// packed render format (RGB10A2, RG11B10F, RGB9E5: 4 for the whole pixel).
[[nodiscard]] bool agx_render_format_bytes(uint8_t render_format, uint32_t* bytes, bool* packed);

enum class AgxLayout : uint8_t { Linear = 0, Twiddled = 1, GpuTiled = 2 };
enum class AgxImageKind : uint8_t { D1, D2, D3, Cube };

struct AgxImageDesc {
  AgxImageKind kind = AgxImageKind::D2;
  AgxLayout layout = AgxLayout::GpuTiled;
  uint8_t channels = 0x28;            // the channel code (Agx.Structures.md "Channels")
  uint32_t width = 1, height = 1;
  uint32_t depth = 1;                 // 3D images only
  uint32_t layers = 1;                // array layers (cube maps: 6 x cubes)
  uint32_t levels = 1;                // mip levels used (1..16)
  uint32_t samples = 1;               // 1, 2 or 4
  uint32_t linear_stride = 0;         // linear only: 0 for the default
  bool compressed = false;            // lossless compression (9.4); GPU-tiled only
  bool depth_stencil = false;         // a depth or stencil image (not "colour")
  bool renderable = false;            // used as a render target
  bool storage_written = false;       // written as a storage image
  bool mipmapped_depth = false;       // 3D: depth counts towards the level chain
};

struct AgxLevelPlan {
  uint64_t offset = 0;                // from the start of the layer
  uint64_t bytes = 0;
  uint32_t width = 0, height = 0;     // the level's size in elements
  uint32_t tile_width = 0, tile_height = 0;   // elements (1 x 1 for linear)
  uint32_t tiles_per_row = 0;
  uint32_t stride_elements = 0;       // row stride in elements
};

struct AgxImagePlan {
  AgxLayout layout = AgxLayout::GpuTiled;
  uint32_t element_bytes = 0;         // B
  uint32_t block_width = 1, block_height = 1;
  bool block_compressed = false;
  uint32_t levels = 0;                // levels allocated (the full chain when more than one was asked for)
  uint32_t first_small_level = 0;     // "p": where the mip tail starts (GPU-tiled)
  AgxLevelPlan level[kAgxImageMaxLevels];
  uint64_t linear_stride = 0;         // linear: bytes per row
  uint64_t layer_size = 0;
  uint64_t layer_stride = 0;
  uint32_t layer_count = 0;           // layers allocated (3D: depth slices)
  bool page_aligned_layers = false;
  uint64_t body_bytes = 0;            // layer_stride x layer_count
  // Compression (9.4).
  bool compressed = false;
  uint64_t metadata_offset = 0;       // = body_bytes
  uint64_t metadata_layer_stride = 0;
  uint64_t metadata_level_offset[kAgxImageMaxLevels] = {};
  uint32_t metadata_tiles_x[kAgxImageMaxLevels] = {}, metadata_tiles_y[kAgxImageMaxLevels] = {};
  uint32_t compressed_levels = 0;     // levels stored compressed (the smaller effective dimension, minified, is at least 16)
  uint64_t total_bytes = 0;
};

[[nodiscard]] Status agx_plan_image(const AgxImageDesc& desc, AgxImagePlan* out);

// Byte offset of element (x, y) of `level` in `layer` (x, y in elements of that level; refused outside it).
[[nodiscard]] bool agx_element_offset(const AgxImagePlan& plan, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint64_t* offset);
// Bit i of x to bit 2i (the Morton "spread").
constexpr uint64_t agx_spread(uint32_t value) {
  uint64_t x = value;
  x = (x | (x << 16)) & 0x0000ffff0000ffffull;
  x = (x | (x << 8)) & 0x00ff00ff00ff00ffull;
  x = (x | (x << 4)) & 0x0f0f0f0f0f0f0f0full;
  x = (x | (x << 2)) & 0x3333333333333333ull;
  x = (x | (x << 1)) & 0x5555555555555555ull;
  return x;
}
constexpr uint64_t agx_interleave(uint32_t x, uint32_t y) { return agx_spread(x) | (agx_spread(y) << 1); }

// ---------------------------------------------------------------------------------------------------------------- compression (9.4)

// Whether an image of these properties may be compressed: GPU-tiled, renderable or depth/stencil, not block-compressed, not a written
// storage image, and both effective dimensions (in samples) at least 16.
bool agx_can_compress(const AgxImageDesc& desc);
// The metadata mode bytes for a format's bytes per sample (1, 2, 4, 8 or 16).
[[nodiscard]] bool agx_compression_modes(uint32_t bytes_per_sample, uint8_t* uncompressed, uint8_t* solid);
// Byte offset (from the image base) of the 8-byte metadata entry of 16x16-sample tile (tx, ty) of `level` in `layer`.
[[nodiscard]] bool agx_metadata_entry_offset(const AgxImagePlan& plan, uint32_t level, uint32_t layer, uint32_t tx, uint32_t ty,
                                             uint64_t* offset);
// A fast clear of one metadata tile: writes the solid mode into the entry and `value` (B bytes, the clear colour of one element) into the
// first eight elements of the tile's position in the body (the first eight bytes for B = 1). `image` is the CPU view of the whole image.
[[nodiscard]] Status agx_fast_clear_tile(const AgxImagePlan& plan, const AgxImageDesc& desc, uint32_t level, uint32_t layer, uint32_t tx,
                                         uint32_t ty, ConstByteView value, ByteView image);

// ---------------------------------------------------------------------------------------------------------------- sparse tables (9.5)

inline constexpr uint64_t kAgxSparseFolioBytes = 2048;
inline constexpr uint32_t kAgxSparsePagesPerFolio = 256;
inline constexpr uint64_t kAgxSparseFolioSpan = kAgxPageBytes * kAgxSparsePagesPerFolio;   // 4 MiB
// Folios per layer and table bytes for `layers` layers of `layer_stride` bytes.
[[nodiscard]] bool agx_sparse_table_bytes(uint64_t layer_stride, uint32_t layers, uint64_t* folios_per_layer, uint64_t* bytes);
// The 32-bit word index of the entry of logical page `page` of layer `layer`.
constexpr uint64_t agx_sparse_entry_index(uint64_t folios_per_layer, uint32_t layer, uint64_t page) {
  return (layer * folios_per_layer + page / kAgxSparsePagesPerFolio) * 512 + page % kAgxSparsePagesPerFolio;
}
// A Sparse block entry: the page address (16 KiB aligned, below 2^40) with bits 30 and 31 set, or 0 for an unbound page.
[[nodiscard]] bool agx_sparse_entry(uint64_t page_address, bool enabled, uint32_t* out);

}  // namespace hardware::agx
