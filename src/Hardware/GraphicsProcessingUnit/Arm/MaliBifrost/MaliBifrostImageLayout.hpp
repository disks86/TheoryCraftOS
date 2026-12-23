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

// Image layouts of an Arm Mali Bifrost GPU (docs/Hardware/Arm/MaliBifrost.md section 9 "Image layouts"): where every mip level, layer, sample and
// depth slice of an image lies in memory as linear rows, u-interleaved 16 x 16 tiles or sparse AFBC superblocks, the row-stride alignment the hardware
// takes for an imported buffer, the u-interleaved pixel order, and the transaction-elimination (CRC) buffer after level 0.
//
//   ImageRequest request{7, find_format(Format::B8G8R8A8Unorm), 1920, 1080};
//   request.layout = ImageLayout::Afbc;
//   ImageLayoutResult layout;
//   if (compute_image_layout(request, &layout) != LayoutError::None) ...
//   surface pointer of level l, layer n, sample s: base + layout.levels[l].offset + n * layout.array_stride + s * layout.levels[l].surface_stride
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostFormats.hpp"

namespace hardware::mali_bifrost {

enum class ImageLayout : uint8_t { Linear, UInterleaved, Afbc };

// The AFBC variant of an image (its surface-pointer flags, section 11 "AFBC and ASTC pointer tags"). Every AFBC image of this unit is sparse: each
// superblock has a fixed payload slot, so the GPU can render into it.
struct AfbcMode {
  bool wide = false;            // 32 x 8 superblocks instead of 16 x 16
  bool tiled_headers = false;   // v7: headers in tiles of 8 x 8 superblocks (4 x 4 above 32 bits per pixel)
  bool split = false;           // split-block mode (not with wide blocks of a chroma plane, which this unit has none of)
  bool ytr = false;             // the colour transform (RGB and RGBA formats only)
};

inline constexpr uint32_t kMaxImageLevels = 16;
inline constexpr uint32_t kMaxImageExtent = 65536;   // the 16-bit "value - 1" fields
inline constexpr uint32_t kUInterleavedTile = 16;    // 16 x 16 pixels (or blocks)
inline constexpr uint32_t kAfbcHeaderBytes = 16;
inline constexpr uint32_t kCrcBytesPerTile = 8;
inline constexpr uint32_t kCrcHeaderBytes = 64;

struct ImageRequest {
  uint32_t arch = 7;                    // 6 or 7
  const FormatInfo* format = nullptr;
  uint32_t width = 1, height = 1;
  uint32_t depth = 1;                   // slices of a 3D image (1 for the others)
  uint32_t layers = 1;                  // array layers (cube faces count as layers)
  uint32_t levels = 1;
  uint32_t samples = 1;
  ImageLayout layout = ImageLayout::Linear;
  AfbcMode afbc;
  bool crc = false;                     // a transaction-elimination buffer after level 0 (render targets)
  uint32_t row_stride = 0;              // an imported buffer's pitch for level 0 (linear or u-interleaved, one level, one layer); 0: chosen here
};

struct LevelLayout {
  uint64_t offset = 0;            // bytes from the start of layer 0
  uint32_t width = 0, height = 0, depth = 0;   // pixels (and slices) of the level
  uint32_t row_stride = 0;        // linear: one row of blocks; u-interleaved: one row of tiles; AFBC: one row of headers
  uint64_t surface_stride = 0;    // one slice or sample (AFBC: header area plus body of one slice)
  uint64_t size = 0;              // the level of one layer: surface_stride x slices x samples
  // AFBC only: the header area (superblocks x 16 bytes), the body's offset from the surface start and each superblock's payload slot.
  uint64_t afbc_header_bytes = 0;
  uint64_t afbc_body_offset = 0;
  uint32_t afbc_slot_bytes = 0;
  uint32_t afbc_superblocks_x = 0, afbc_superblocks_y = 0;
};

struct CrcLayout {
  bool present = false;
  uint64_t header_offset = 0;     // the 64-byte header area (64-byte aligned, after level 0)
  uint64_t offset = 0;            // the checksums: header_offset + 64
  uint32_t row_stride = 0;        // tiles across x 8, rounded up to 64
  uint32_t tiles_x = 0, tiles_y = 0;
  uint64_t size = 0;              // row_stride x tiles down
};

struct ImageLayoutResult {
  uint32_t level_count = 0;
  LevelLayout levels[kMaxImageLevels];
  CrcLayout crc;
  uint64_t array_stride = 0;      // one layer (64-byte aligned; AFBC: aligned like its bodies)
  uint64_t size = 0;              // every layer, rounded up to 4096
};

enum class LayoutError : uint8_t {
  None,
  BadFormat,        // no format, or a layout the format cannot have (AFBC of a format without it, tiled headers on v6, a compressed format with CRC)
  BadExtent,        // a zero or too large width, height, depth, layer, level or sample count; levels beyond the smallest level
  BadRowStride,     // an imported pitch below a row or not aligned to row_stride_alignment, or one given for several levels or layers
  Unsupported,      // AFBC with several samples, a 3D AFBC image with tiled headers, CRC on an image of several layers
  TooLarge,         // the layout does not fit 64 bits or a stride its 32-bit field
};
const char* layout_error_name(LayoutError error);

[[nodiscard]] LayoutError compute_image_layout(const ImageRequest& request, ImageLayoutResult* out);

// The smallest row-stride (and plane offset) alignment the hardware accepts for a linear or u-interleaved image of this format (section 9).
uint32_t row_stride_alignment(uint32_t arch, const FormatInfo& format);

// U-interleaved pixel order: the index of pixel (x, y) (each 0 to 15) inside its tile, bits y3 x3^y3 y2 x2^y2 y1 x1^y1 y0 x0^y0 from bit 7 down.
constexpr uint32_t uinterleaved_index(uint32_t x, uint32_t y) {
  uint32_t index = 0;
  for (uint32_t bit = 0; bit < 4; ++bit) {
    const uint32_t xb = (x >> bit) & 1, yb = (y >> bit) & 1;
    index |= (xb ^ yb) << (2 * bit) | yb << (2 * bit + 1);
  }
  return index;
}
// The byte offset of pixel (or block) (x, y) of a u-interleaved surface: tile_row * row_stride + tile_col * 256 * bpp + index * bpp.
constexpr uint64_t uinterleaved_offset(uint32_t x, uint32_t y, uint32_t row_stride, uint32_t bytes_per_block) {
  return uint64_t{y / kUInterleavedTile} * row_stride + uint64_t{x / kUInterleavedTile} * 256u * bytes_per_block +
         uint64_t{uinterleaved_index(x % kUInterleavedTile, y % kUInterleavedTile)} * bytes_per_block;
}

// The AFBC superblock size of a mode: 16 x 16, or 32 x 8 when wide.
constexpr uint32_t afbc_superblock_width(const AfbcMode& mode) { return mode.wide ? 32 : 16; }
constexpr uint32_t afbc_superblock_height(const AfbcMode& mode) { return mode.wide ? 8 : 16; }

// The CRC buffer of a level of width x height pixels (tiles rounded up to whole 32 x 32 regions).
CrcLayout crc_layout(uint32_t width, uint32_t height);

}  // namespace hardware::mali_bifrost
