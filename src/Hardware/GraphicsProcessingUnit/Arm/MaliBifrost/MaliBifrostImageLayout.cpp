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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostImageLayout.hpp"

namespace hardware::mali_bifrost {

namespace {

constexpr uint64_t kSurfaceAlignment = 64;     // row strides Mesa chooses, slice offsets, array strides
constexpr uint64_t kAfbcAlignment = 128;       // header area and body (v6 and v7)
constexpr uint64_t kAfbcTiledAlignment = 4096; // ... with tiled headers
constexpr uint64_t kSizeAlignment = 4096;      // the whole image
constexpr uint64_t kLimit = uint64_t{1} << 48; // nothing larger fits the GPU's address space

// Rounds v up to a power-of-two alignment; false when that passes kLimit.
bool align_up(uint64_t v, uint64_t alignment, uint64_t* out) {
  if (v > kLimit) [[unlikely]] return false;
  *out = (v + alignment - 1) & ~(alignment - 1);
  return true;
}
// a * b, false past kLimit.
bool multiply(uint64_t a, uint64_t b, uint64_t* out) {
  uint64_t r = 0;
  if (__builtin_mul_overflow(a, b, &r) || r > kLimit) [[unlikely]] return false;
  *out = r;
  return true;
}
bool add(uint64_t a, uint64_t b, uint64_t* out) {
  const uint64_t r = a + b;
  if (r < a || r > kLimit) [[unlikely]] return false;
  *out = r;
  return true;
}
constexpr uint32_t div_up(uint32_t v, uint32_t d) { return v / d + (v % d != 0); }
constexpr uint32_t npot(uint32_t v) { return v <= 1 ? 1 : 1u << (32 - __builtin_clz(v - 1)); }
constexpr bool is_pot(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }
constexpr uint32_t level_extent(uint32_t v, uint32_t level) { return v >> level ? v >> level : 1; }

}  // namespace

const char* layout_error_name(LayoutError error) {
  switch (error) {
    case LayoutError::None: return "none";
    case LayoutError::BadFormat: return "bad format";
    case LayoutError::BadExtent: return "bad extent";
    case LayoutError::BadRowStride: return "bad row stride";
    case LayoutError::Unsupported: return "unsupported";
    case LayoutError::TooLarge: return "too large";
  }
  return "?";
}

uint32_t row_stride_alignment(uint32_t arch, const FormatInfo& format) {
  // v7: 64 bytes (16 and 1 are for YUV formats, which the graphics interface has none of).
  if (arch != 6) return 64;
  if (format.kind == FormatKind::Compressed) return npot(format.block_bytes);
  // Channels all of one size, a multiple of 8 bits and a power of two: one channel. Anything else: the pixel rounded up to a power of two.
  const uint32_t bits = format.max_channel_bits;
  const bool uniform = uint32_t{format.block_bytes} * 8 == uint32_t{format.components} * bits;
  if (uniform && bits % 8 == 0 && is_pot(bits / 8)) return bits / 8;
  return npot(format.block_bytes);
}

CrcLayout crc_layout(uint32_t width, uint32_t height) {
  CrcLayout crc;
  crc.present = true;
  crc.tiles_x = 2 * div_up(width, 32);
  crc.tiles_y = 2 * div_up(height, 32);
  crc.row_stride = (crc.tiles_x * kCrcBytesPerTile + 63) & ~63u;
  crc.size = uint64_t{crc.row_stride} * crc.tiles_y;
  return crc;
}

LayoutError compute_image_layout(const ImageRequest& r, ImageLayoutResult* out) {
  const FormatInfo* format = r.format;
  if (!format || (r.arch != 6 && r.arch != 7)) [[unlikely]] return LayoutError::BadFormat;
  if (r.width == 0 || r.height == 0 || r.depth == 0 || r.layers == 0 || r.levels == 0 || r.width > kMaxImageExtent || r.height > kMaxImageExtent ||
      r.depth > kMaxImageExtent || r.layers > kMaxImageExtent || r.levels > kMaxImageLevels) [[unlikely]]
    return LayoutError::BadExtent;
  if (r.samples == 0 || r.samples > 16 || !is_pot(r.samples) || (r.samples > 1 && r.depth > 1)) [[unlikely]] return LayoutError::BadExtent;
  const uint32_t largest = r.width > r.height ? (r.width > r.depth ? r.width : r.depth) : (r.height > r.depth ? r.height : r.depth);
  if (r.levels > 32 - static_cast<uint32_t>(__builtin_clz(largest))) [[unlikely]] return LayoutError::BadExtent;

  const bool afbc = r.layout == ImageLayout::Afbc;
  if (afbc) {
    if (!format->afbc || (r.afbc.tiled_headers && r.arch == 6)) [[unlikely]] return LayoutError::BadFormat;
    if (r.afbc.ytr && format->components < 3) [[unlikely]] return LayoutError::BadFormat;
    // Several samples, and tiled-header 3D images: the document gives no layout for them.
    if (r.samples > 1 || (r.afbc.tiled_headers && r.depth > 1)) [[unlikely]] return LayoutError::Unsupported;
  }
  if (r.crc && format->kind == FormatKind::Compressed) [[unlikely]] return LayoutError::BadFormat;
  if (r.crc && r.layers > 1) [[unlikely]] return LayoutError::Unsupported;
  if (r.row_stride != 0 && (afbc || r.levels > 1 || r.layers > 1 || r.depth > 1)) [[unlikely]] return LayoutError::BadRowStride;

  ImageLayoutResult result;
  result.level_count = r.levels;
  const uint32_t bpp = format->block_bytes;
  const uint64_t level_alignment = afbc ? (r.afbc.tiled_headers ? kAfbcTiledAlignment : kAfbcAlignment) : kSurfaceAlignment;
  uint64_t offset = 0;
  for (uint32_t l = 0; l < r.levels; ++l) {
    LevelLayout& level = result.levels[l];
    level.width = level_extent(r.width, l);
    level.height = level_extent(r.height, l);
    level.depth = level_extent(r.depth, l);
    if (!align_up(offset, level_alignment, &offset)) [[unlikely]] return LayoutError::TooLarge;
    level.offset = offset;
    const uint32_t blocks_x = div_up(level.width, format->block_width), blocks_y = div_up(level.height, format->block_height);
    uint64_t row = 0, surface = 0;
    if (r.layout == ImageLayout::Linear) {
      const uint64_t packed = uint64_t{blocks_x} * bpp;
      if (r.row_stride != 0) {
        if (r.row_stride < packed || r.row_stride % row_stride_alignment(r.arch, *format) != 0) [[unlikely]] return LayoutError::BadRowStride;
        row = r.row_stride;
      } else if (!align_up(packed, kSurfaceAlignment, &row)) [[unlikely]] {
        return LayoutError::TooLarge;
      }
      if (!multiply(row, blocks_y, &surface) || !align_up(surface, kSurfaceAlignment, &surface)) [[unlikely]] return LayoutError::TooLarge;
    } else if (r.layout == ImageLayout::UInterleaved) {
      const uint32_t tiles_x = div_up(blocks_x, kUInterleavedTile), tiles_y = div_up(blocks_y, kUInterleavedTile);
      const uint64_t packed = uint64_t{tiles_x} * 256u * bpp;
      if (r.row_stride != 0) {
        if (r.row_stride < packed || r.row_stride % row_stride_alignment(r.arch, *format) != 0) [[unlikely]] return LayoutError::BadRowStride;
        row = r.row_stride;
      } else if (!align_up(packed, kSurfaceAlignment, &row)) [[unlikely]] {
        return LayoutError::TooLarge;
      }
      if (!multiply(row, tiles_y, &surface)) [[unlikely]] return LayoutError::TooLarge;
    } else {
      const uint32_t sb_w = afbc_superblock_width(r.afbc), sb_h = afbc_superblock_height(r.afbc);
      uint32_t sb_x = div_up(level.width, sb_w), sb_y = div_up(level.height, sb_h);
      uint32_t tile_rows = 1;
      if (r.afbc.tiled_headers) {
        // Headers grouped in tiles of 8 x 8 superblocks (4 x 4 above 32 bits per pixel); the row stride counts a whole row of tiles.
        const uint32_t tile = bpp > 4 ? 4 : 8;
        sb_x = div_up(sb_x, tile) * tile;
        sb_y = div_up(sb_y, tile) * tile;
        tile_rows = tile;
      }
      level.afbc_superblocks_x = sb_x;
      level.afbc_superblocks_y = sb_y;
      row = uint64_t{sb_x} * kAfbcHeaderBytes * tile_rows;
      const uint64_t superblocks = uint64_t{sb_x} * sb_y;
      level.afbc_header_bytes = superblocks * kAfbcHeaderBytes;
      if (!align_up(level.afbc_header_bytes, level_alignment, &level.afbc_body_offset)) [[unlikely]] return LayoutError::TooLarge;
      const uint64_t slot = (uint64_t{sb_w} * sb_h * bpp + 127) & ~uint64_t{127};
      level.afbc_slot_bytes = static_cast<uint32_t>(slot);
      uint64_t body = 0;
      if (!multiply(superblocks, slot, &body) || !add(level.afbc_body_offset, body, &surface)) [[unlikely]] return LayoutError::TooLarge;
    }
    if (row > 0xFFFFFFFFu) [[unlikely]] return LayoutError::TooLarge;   // the 32-bit stride fields
    level.row_stride = static_cast<uint32_t>(row);
    level.surface_stride = surface;
    uint64_t size = 0;
    if (!multiply(surface, uint64_t{level.depth} * r.samples, &size)) [[unlikely]] return LayoutError::TooLarge;
    level.size = size;
    if (!add(offset, size, &offset)) [[unlikely]] return LayoutError::TooLarge;
    if (l == 0 && r.crc) {
      CrcLayout crc = crc_layout(level.width, level.height);
      if (!align_up(offset, kSurfaceAlignment, &crc.header_offset)) [[unlikely]] return LayoutError::TooLarge;
      crc.offset = crc.header_offset + kCrcHeaderBytes;
      if (!add(crc.offset, crc.size, &offset)) [[unlikely]] return LayoutError::TooLarge;
      result.crc = crc;
    }
  }
  uint64_t array_stride = 0, total = 0;
  if (!align_up(offset, level_alignment, &array_stride) || !multiply(array_stride, r.layers, &total) || !align_up(total, kSizeAlignment, &total))
    [[unlikely]]
    return LayoutError::TooLarge;
  result.array_stride = array_stride;
  result.size = total;
  *out = result;
  return LayoutError::None;
}

}  // namespace hardware::mali_bifrost
