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

// Surface layouts (docs/Hardware/Arm/MaliMidgard.md 9.7 and 11.11): linear, u-interleaved 16x16 tiles, the CRC buffer of transaction
// elimination, and AFBC (v5). The planner lays out every level, layer and sample of an image the way the GPU reads and writes it and gives
// the strides the texture, render-target and surface-list descriptors carry; the address helpers locate one element, for CPU uploads and
// read-back. Pure functions.
//
// Layout of an image: each array layer (cube face) is a whole set of mip levels, array_stride apart; within a layer the levels follow each
// other, each 64-byte aligned; a level holds `depth` slices (3D) or `samples` surfaces, surface_stride apart; the whole image is a multiple of
// 4 KiB. The CRC buffer, when asked for, follows level 0 (single-layer, single-sample render targets).
#pragma once
#include <stdint.h>
#include "Utility/Optional.hpp"

namespace hardware::mali_midgard::surface {

enum class Layout : uint8_t { kLinear, kUInterleaved, kAfbc };

inline constexpr uint32_t kMaxLevels = 16;
inline constexpr uint32_t kTilePixels = 16;           // u-interleaved tile and AFBC superblock edge
inline constexpr uint32_t kRowAlignment = 64;
inline constexpr uint32_t kImageAlignment = 4096;
inline constexpr uint32_t kCrcHeaderBytes = 64;
inline constexpr uint32_t kCrcBytesPerTile = 8;
inline constexpr uint32_t kAfbcHeaderBytesPerBlock = 16;
inline constexpr uint32_t kAfbcAlignment = 64;

// The element a surface stores: a pixel (block 1 x 1) or a compression block.
struct Element {
  uint32_t block_width = 1, block_height = 1;   // pixels per block
  uint32_t bytes = 4;                           // bytes per pixel or per block
  // The format's alignment (9.7): the component size when every component has the same power-of-two size of 8 bits or more, otherwise the
  // pixel size rounded up to a power of two; the block size for compressed formats. 0: derived as bytes rounded up to a power of two.
  uint32_t alignment = 0;
  bool compressed() const { return block_width > 1 || block_height > 1; }
};

struct ImageDesc {
  Layout layout = Layout::kLinear;
  Element element;
  uint32_t width = 1, height = 1, depth = 1;    // depth > 1: a 3D image
  uint32_t layers = 1;                          // array layers x cube faces
  uint32_t levels = 1;
  uint32_t samples = 1;
  bool crc = false;                             // add the CRC buffer after level 0
};

struct Level {
  uint32_t width = 0, height = 0, depth = 0;    // in pixels
  uint64_t offset = 0;                          // from the start of layer 0
  uint32_t row_stride = 0;                      // bytes: one row of elements (linear), of tiles (u-interleaved), the header row (AFBC)
  uint64_t surface_stride = 0;                  // one slice or sample; AFBC: header + body
  uint64_t bytes = 0;                           // the level within one layer
  // AFBC only.
  uint32_t afbc_header_bytes = 0;
  uint64_t afbc_body_offset = 0;                // from the level's offset
  uint64_t afbc_body_bytes = 0;
};

struct Plan {
  Level levels[kMaxLevels];
  uint32_t level_count = 0;
  uint64_t array_stride = 0;                    // multiple of 64
  uint64_t total_bytes = 0;                     // multiple of 4 KiB
  bool has_crc = false;
  uint64_t crc_offset = 0;
  uint32_t crc_row_stride = 0;
  uint64_t crc_bytes = 0;
};

// Plans the layout. Empty for a zero size, more levels than the size allows, an alignment that cannot be met, AFBC on a compressed format,
// a 3D or multi-sample image with layers it cannot have, CRC on a layered or multi-sample image or with a non-16x16 layout rule, or sizes that
// do not fit 32-bit strides.
[[nodiscard]] Optional<Plan> plan(const ImageDesc& image);

// The u-interleaved index of (x, y) within a 16x16 tile (x, y: the low four bits): bit 2k = x_k XOR y_k, bit 2k + 1 = y_k.
constexpr uint32_t u_interleaved_index(uint32_t x, uint32_t y) {
  uint32_t index = 0;
  for (uint32_t k = 0; k < 4; ++k) {
    const uint32_t xb = (x >> k) & 1, yb = (y >> k) & 1;
    index |= ((xb ^ yb) << (2 * k)) | (yb << (2 * k + 1));
  }
  return index;
}
static_assert(u_interleaved_index(1, 0) == 1 && u_interleaved_index(0, 1) == 3 && u_interleaved_index(1, 1) == 2 && u_interleaved_index(15, 15) == 0xAA);

// The byte offset of the element at element coordinates (ex, ey) of slice/sample `slice` of `level` in `layer`, from the image start.
// Compressed formats: coordinates in blocks; the u-interleaved tile then holds 4 x 4 blocks (index bits [3:0]). Not for AFBC. Empty when out
// of range.
[[nodiscard]] Optional<uint64_t> element_offset(const ImageDesc& image, const Plan& plan, uint32_t level, uint32_t layer, uint32_t slice,
                                                uint32_t ex, uint32_t ey);

// Whether an imported (externally laid out) linear or u-interleaved surface can be used (9.7): row stride and base offset multiples of the
// format's alignment, and the stride covering the width.
[[nodiscard]] bool imported_layout_ok(const Element& element, Layout layout, uint32_t width, uint32_t row_stride, uint64_t base_offset);

// AFBC compressibility on v5 (11.11). The formats are named by their compression mode; BGR orders, sRGB and the depth formats that map onto
// them (Z16 as R8G8, Z24S8/Z24X8/Z32F as R8G8B8A8) are passed as the mode they map to.
enum class AfbcMode : uint8_t { kNone, kR8, kR8G8, kR5G6B5, kR4G4B4A4, kR5G5B5A1, kR8G8B8, kR8G8B8A8, kR10G10B10A2 };
// The mode of an API format name (the Formats companion's names: "B8G8R8A8_SRGB", "Z24_UNORM_S8_UINT", ...), kNone when not compressible.
AfbcMode afbc_mode(const char* api, uint32_t length);
// YTR (the colour transform) is valid only for RGB and RGBA formats.
constexpr bool afbc_ytr_allowed(AfbcMode mode) {
  return mode == AfbcMode::kR5G6B5 || mode == AfbcMode::kR4G4B4A4 || mode == AfbcMode::kR5G5B5A1 || mode == AfbcMode::kR8G8B8 ||
         mode == AfbcMode::kR8G8B8A8 || mode == AfbcMode::kR10G10B10A2;
}

}  // namespace hardware::mali_midgard::surface
