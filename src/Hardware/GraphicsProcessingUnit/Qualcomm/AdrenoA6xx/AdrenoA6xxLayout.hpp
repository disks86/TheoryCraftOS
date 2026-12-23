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

// Surface layouts of the Adreno A6xx (docs/Hardware/Qualcomm/AdrenoA6xx.md section 9.4): where every mip level, layer and depth slice of an
// image lies in memory, linear or tiled (TILE6_3) with the linear fallback for narrow levels, the UBWC metadata planes in front of the pixels,
// planar YUV, and the TILE6_3 address swizzle with the bank swizzle (the CPU's view of a tiled level, used to upload and read back images).
//
// Rules of 9.4 as the unit applies them, with the points the document leaves open decided from the Mesa layout code (listed in the status file):
//
//   cpp            bytes per block x samples; cpp_shift = log2 of cpp rounded up to a power of two
//   pitch          pitch0 = align(blocks_x(width0) * cpp, 2^A), A = pitchalign + 6; level L: align(max(pitch0 >> L, 1), 2^A)
//   linear         base alignment 64; pitchalign = cpp_shift (chosen) or, for an imposed pitch, cpp_shift - 2 when cpp > 4, else 0
//   TILE6_3        base alignment 4096; pitchalign 1 for cpp 1 and two-channel 8-bit formats, 2 for cpp 2, else cpp_shift; tiled levels'
//                  heights in blocks aligned to 16 (32 for cpp 1 and two-channel 8-bit); tiling needs a power-of-two cpp up to 64
//   last level     its height in blocks aligned to 4 (all layouts: the 16 x 4 GMEM load/store granularity over-fetches)
//   fallback       a level narrower than 16 texels is linear unless the image is "tile all" (depth/stencil, or UBWC on a part without the
//                  linear-mipmap fallback); an image whose level 0 is narrower than 16 texels gets no UBWC and, unless depth/stencil, is linear
//   layers         2D/array/cube images keep the levels of one layer together; the layer size (ARRAY_PITCH) is that sum aligned to 4096
//   3D             level 0's slice size aligned to 4096, then minified in both dimensions (size >> 2 per level) while the pitch halves, the
//                  aligned height fits and the size stays 4 KiB aligned; after that the size stays fixed (MIN_LAYERSZ)
//   UBWC           metadata of all levels and layers first; one byte per compression block; meta pitch align(ceil(w / bw), 64), meta height
//                  align(ceil(h / bh), 16), or with mip levels from the power-of-two size with height alignment 64; each level 4 KiB aligned,
//                  and every UBWC level's pixel data ends 4 KiB aligned. No UBWC for 3D images with mip levels, a cpp that is not a power of
//                  two or above 32, compressed or packed-YUV formats, 1-byte formats without has_8bpp_ubwc, or planar formats other than the
//                  two-plane 8-bit ones (Y 32 x 8, UV 16 x 8)
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a6xx {

inline constexpr uint32_t kMaxMipLevels = 15;          // WIDTH / HEIGHT are 15-bit fields: at most 16384 -> 15 levels
inline constexpr uint32_t kMaxDimension = 16384;
inline constexpr uint32_t kMaxPitchBytes = (1u << 22) - 1;   // descriptor PITCH [28:7]
inline constexpr uint64_t kMaxSurfaceBytes = uint64_t{1} << 40;
inline constexpr uint32_t kTiledBaseAlign = 4096, kLinearBaseAlign = 64;
inline constexpr uint32_t kFallbackWidth = 16;          // narrower levels fall back to linear

// What the layout depends on from the part: the Mesa device table's properties and whether the SoC has UBWC (its UBWC row, AdrenoA6xxUbwc).
struct LayoutDevice {
  bool ubwc_available = false;
  bool ubwc_linear_mipmap_fallback = false;   // has_ubwc_linear_mipmap_fallback (GEN4)
  bool ubwc_8bpp = false;                     // has_8bpp_ubwc
};
LayoutDevice layout_device(const tables::DeviceProperties& device, uint32_t ubwc_version);

struct LayoutRequest {
  ApiFormat format = ApiFormat::R8G8B8A8_UNORM;
  uint8_t plane = 0;          // plane of a planar YUV format (0: Y); width/height are the image's, the plane's are derived
  uint32_t width = 1, height = 1;
  uint32_t depth = 1;         // 3D images only
  uint32_t layers = 1;        // array layers (cube: 6 per cube)
  uint32_t levels = 1;
  uint32_t samples = 1;       // 1, 2, 4 or 8
  bool is_3d = false;
  bool tiled = false;         // TILE6_3 wanted; granted as SurfaceLayout::tiled
  bool ubwc = false;          // UBWC wanted; granted as SurfaceLayout::ubwc
  uint32_t imposed_pitch = 0; // bytes; non-zero only for a linear layout whose pitch is given from outside (an imported buffer)
};

struct LevelLayout {
  uint64_t offset = 0;        // layer 0 / depth slice 0 of the level, from the start of the surface
  uint32_t pitch = 0;
  uint32_t width = 0, height = 0;   // pixels
  uint32_t rows = 0;          // allocated height in blocks
  uint32_t depth = 1;         // depth slices (3D)
  uint64_t slice_size = 0;    // one layer (3D: one depth slice) of the level
  uint8_t tile_mode = kTile6Linear;
  // UBWC metadata of the level (zero when it has none: a linear level, or no UBWC).
  uint64_t ubwc_offset = 0;
  uint32_t ubwc_pitch = 0;
  uint32_t ubwc_rows = 0;
  uint64_t ubwc_slice_size = 0;
};

struct SurfaceLayout {
  ApiFormat format = ApiFormat::R8G8B8A8_UNORM;
  uint8_t plane = 0;
  uint32_t width0 = 0, height0 = 0, depth0 = 1, layers = 1, levels = 1, samples = 1;
  bool is_3d = false;
  uint32_t block_w = 1, block_h = 1;   // format block (compressed formats, packed 4:2:2)
  uint32_t cpp = 0;
  uint8_t cpp_shift = 0;
  uint8_t pitchalign = 0;              // descriptor PITCHALIGN; pitches are multiples of 2^(pitchalign + 6)
  bool two_channel_8 = false;          // R8G8-class: the tiled exceptions of 9.4
  bool depth_stencil = false;
  uint32_t base_align = kLinearBaseAlign;
  bool tiled = false;                  // TILE6_3 levels (at least level 0)
  bool tile_all = false;
  bool ubwc = false;
  uint32_t ubwc_block_w = 0, ubwc_block_h = 0;
  uint32_t pitch0 = 0;
  uint64_t layer_size = 0;             // ARRAY_PITCH bytes (3D: level 0's slice size)
  uint64_t min_layer_size = 0;         // 3D: the size where the slice size stopped shrinking (MIN_LAYERSZ), 0 if it never did
  uint64_t ubwc_layer_size = 0;        // metadata of one layer (FLAG_BUFFER_ARRAY_PITCH)
  uint64_t size = 0;
  LevelLayout level[kMaxMipLevels];
};

enum class LayoutError : uint8_t {
  None,
  BadRequest,     // a zero size, too many levels, bad sample count, 3D with layers or samples, a plane the format lacks
  Unsupported,    // a linear depth/stencil surface, an imposed pitch on a tiled surface, multisampled compressed formats
  BadPitch,       // an imposed pitch below the row size or not a multiple of 2^(pitchalign + 6)
  TooLarge,       // beyond the descriptor fields (pitch, dimension) or kMaxSurfaceBytes
};

// Section 9.4. `out` is written in full on success and left unchanged otherwise.
[[nodiscard]] LayoutError layout_surface(const LayoutDevice& device, const LayoutRequest& request, SurfaceLayout* out);

// Planar YUV (9.4 "Multi-plane"): the planes one after the other (Y metadata, Y pixels, UV metadata, UV pixels, ...), each at its base
// alignment. `request.plane` is ignored.
struct PlanarLayout {
  uint8_t planes = 0;
  SurfaceLayout plane[3];
  uint64_t plane_offset[3] = {};
  uint64_t size = 0;
};
[[nodiscard]] LayoutError layout_planar(const LayoutDevice& device, const LayoutRequest& request, PlanarLayout* out);

// Byte offset of layer `layer`, depth slice `slice` of `level` (pixel data; metadata with ubwc_slice_offset). False outside the surface.
[[nodiscard]] bool slice_offset(const SurfaceLayout& layout, uint32_t level, uint32_t layer, uint32_t slice, uint64_t* offset);
[[nodiscard]] bool ubwc_slice_offset(const SurfaceLayout& layout, uint32_t level, uint32_t layer, uint64_t* offset);

// ---- TILE6_3 addressing (9.4 "Address swizzle inside a TILE6_3 surface") ----

// The UBWC row's values that the swizzle needs (AdrenoA6xxUbwc's UbwcProgram: MSM_PARAM_HIGHEST_BANK_BIT, UBWC_SWIZZLE, MACROTILE_MODE).
struct TilingConfig {
  uint8_t highest_bank_bit = 0;   // 13 to 20
  uint8_t swizzle_levels = 0;     // kSwizzleLevel1/2/3 bits
  uint8_t macrotile_mode = 0;     // 1: 8-channel
};

struct TileAddressing {
  uint32_t cpp = 0;
  uint32_t block_w = 0, block_h = 0;    // the 256-byte block in pixels
  uint8_t x_bits = 0, y_bits = 0;       // log2 of block_w, block_h
  uint32_t pitch = 0;
  uint32_t macrotile_stride = 0;        // pitch / (4 * block_w * cpp)
  uint32_t bank_mask = 0;               // already shifted left by 2 (applied to the block row)
  uint32_t bank_shift = 0;              // HBB - 3
  bool eight_channel = false;
};
// For a tiled level (`pitch` bytes, a multiple of 4 * block_w * cpp). False: a cpp the table has no block for, a bad pitch, a bank bit outside
// 13..20.
[[nodiscard]] bool tile_addressing(uint32_t cpp, bool two_channel_8, uint32_t pitch, const TilingConfig& config, TileAddressing* out);
// The same for level `level` of a layout; false when that level is not TILE6_3.
[[nodiscard]] bool level_tile_addressing(const SurfaceLayout& layout, uint32_t level, const TilingConfig& config, TileAddressing* out);

// Byte offset of block (x, y) (pixels for uncompressed formats) from the start of the tiled level slice.
uint64_t tiled_offset(const TileAddressing& addressing, uint32_t x, uint32_t y);

// Copies a `width` x `height` (blocks) rectangle at the slice origin between a linear buffer (`linear_pitch` bytes per row) and a tiled level
// slice. False, with nothing copied, when either view is too short for the rectangle.
[[nodiscard]] bool copy_to_tiled(const TileAddressing& addressing, ByteView tiled, ConstByteView linear, uint32_t linear_pitch, uint32_t width,
                                 uint32_t height);
[[nodiscard]] bool copy_from_tiled(const TileAddressing& addressing, ByteView linear, uint32_t linear_pitch, ConstByteView tiled, uint32_t width,
                                   uint32_t height);

}  // namespace hardware::adreno_a6xx
