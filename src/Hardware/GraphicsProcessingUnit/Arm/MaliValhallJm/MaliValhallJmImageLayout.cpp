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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmImageLayout.hpp"

namespace hardware::mali_valhall_jm::layout {

namespace {

// Rounds up to a power-of-two alignment; false on overflow.
[[nodiscard]] bool align_up(uint64_t value, uint64_t align, uint64_t* out) {
  uint64_t sum = 0;
  if (__builtin_add_overflow(value, align - 1, &sum)) [[unlikely]] {
    return false;
  }
  *out = sum & ~(align - 1);
  return true;
}

[[nodiscard]] bool multiply(uint64_t a, uint64_t b, uint64_t* out) { return !__builtin_mul_overflow(a, b, out); }

constexpr uint64_t divide_up(uint64_t value, uint64_t divisor) { return (value + divisor - 1) / divisor; }

constexpr uint32_t level_extent(uint32_t extent, uint32_t level) {
  const uint32_t shifted = extent >> level;
  return shifted ? shifted : 1;
}

constexpr uint32_t mip_count(uint32_t width, uint32_t height, uint32_t depth) {
  uint32_t largest = width > height ? width : height;
  largest = largest > depth ? largest : depth;
  return 32 - static_cast<uint32_t>(__builtin_clz(largest));
}

struct Superblock {
  uint32_t width, height;
};
constexpr Superblock kSuperblocks[] = {{16, 16}, {32, 8}, {64, 4}};

// The tile of the U-interleaved layout in elements: 16x16 texels, or 4x4 blocks of a block-compressed format.
uint32_t tile_elements(const formats::FormatInfo& format) { return format.kind == formats::Kind::Compressed ? 4 : 16; }

// One level of a layout. False on overflow.
[[nodiscard]] bool lay_out_level(const ImageDesc& image, const formats::FormatInfo& format, LevelLayout& level) {
  const uint64_t blocks_x = divide_up(level.width, format.block_width);
  const uint64_t blocks_y = divide_up(level.height, format.block_height);
  const uint64_t blocks_z = divide_up(level.depth, format.block_depth);
  uint64_t surfaces = 0;
  if (!multiply(blocks_z, image.samples, &surfaces)) [[unlikely]] {
    return false;
  }
  uint64_t bytes = 0;
  switch (image.modifier) {
    case Modifier::Linear:
      if (!multiply(blocks_x, format.block_bytes, &bytes) || !align_up(bytes, kLinearAlign, &level.row_stride) ||
          !multiply(level.row_stride, blocks_y, &level.surface_stride)) [[unlikely]] {
        return false;
      }
      break;
    case Modifier::UInterleaved: {
      const uint64_t tile = tile_elements(format);
      const uint64_t tile_bytes = tile * tile * format.block_bytes;
      if (!multiply(tile_bytes, divide_up(blocks_x, tile), &bytes) || !align_up(bytes, kLinearAlign, &level.row_stride) ||
          !multiply(level.row_stride, divide_up(blocks_y, tile), &bytes) || !align_up(bytes, kLinearAlign, &level.surface_stride)) [[unlikely]] {
        return false;
      }
      break;
    }
    case Modifier::Afbc: {
      const Superblock superblock = kSuperblocks[image.afbc.superblock];
      const uint64_t header_tile = image.afbc.tiled_headers ? (format.bits <= 32 ? 8 : 4) : 1;
      const uint64_t align = image.afbc.tiled_headers ? 4096 : 128;
      uint64_t sb_x = divide_up(level.width, superblock.width), sb_y = divide_up(level.height, superblock.height);
      sb_x = divide_up(sb_x, header_tile) * header_tile;   // whole header tiles in both directions
      sb_y = divide_up(sb_y, header_tile) * header_tile;
      level.afbc_superblocks_x = static_cast<uint32_t>(sb_x);
      level.afbc_superblocks_y = static_cast<uint32_t>(sb_y);
      // Header row stride: one row of header tiles (16 bytes per superblock x superblocks per row x rows per header tile).
      level.row_stride = sb_x * kAfbcHeaderBytes * header_tile;
      uint64_t superblocks = 0;
      if (!multiply(sb_x, sb_y, &superblocks) || !multiply(superblocks, kAfbcHeaderBytes, &level.afbc_header_bytes) ||
          !align_up(level.afbc_header_bytes, align, &level.afbc_body_offset)) [[unlikely]] {
        return false;
      }
      // The body keeps room for every superblock uncompressed (a multiple of 128 bytes with tiled headers).
      uint64_t payload = uint64_t{superblock.width} * superblock.height * format.block_bytes;
      if (image.afbc.tiled_headers && !align_up(payload, 128, &payload)) [[unlikely]] {
        return false;
      }
      level.afbc_superblock_bytes = payload;
      if (!multiply(superblocks, payload, &bytes) || __builtin_add_overflow(bytes, level.afbc_body_offset, &bytes) ||
          !align_up(bytes, align, &level.surface_stride)) [[unlikely]] {
        return false;
      }
      break;
    }
  }
  return multiply(level.surface_stride, surfaces, &level.size);
}

}  // namespace

LayoutError compute(const ImageDesc& image, ImageLayout& out) {
  out = ImageLayout{};
  if (static_cast<uint32_t>(image.format) >= formats::kPixelFormatCount) [[unlikely]] {
    return LayoutError::BadFormat;
  }
  const formats::FormatInfo& format = formats::info(image.format);
  if (format.kind == formats::Kind::Yuv || format.kind == formats::Kind::RenderOnly || format.block_bytes == 0) [[unlikely]] {
    return LayoutError::BadFormat;
  }
  if (image.modifier == Modifier::Afbc && format.kind == formats::Kind::Compressed) [[unlikely]] {
    return LayoutError::BadFormat;
  }
  if (image.modifier == Modifier::Afbc && image.afbc.superblock > 2) [[unlikely]] {
    return LayoutError::Unsupported;
  }
  if ((image.width == 0) | (image.height == 0) | (image.depth == 0) | (image.layers == 0) | (image.levels == 0) | (image.samples == 0))
      [[unlikely]] {
    return LayoutError::BadExtent;
  }
  if (image.levels > kMaxLevels || image.levels > mip_count(image.width, image.height, image.depth)) [[unlikely]] {
    return LayoutError::BadExtent;
  }
  if (image.depth > 1 && (image.samples > 1 || image.layers > 1)) [[unlikely]] {
    return LayoutError::BadExtent;   // a 3D image has neither samples nor layers
  }
  const uint64_t level_align = image.modifier == Modifier::Afbc ? (image.afbc.tiled_headers ? 4096 : 128) : kLinearAlign;
  uint64_t offset = 0;
  for (uint32_t i = 0; i < image.levels; ++i) {
    LevelLayout& level = out.levels[i];
    level.width = level_extent(image.width, i);
    level.height = level_extent(image.height, i);
    level.depth = level_extent(image.depth, i);
    if (!align_up(offset, level_align, &level.offset) || !lay_out_level(image, format, level) ||
        __builtin_add_overflow(level.offset, level.size, &offset)) [[unlikely]] {
      return LayoutError::Overflow;
    }
    if (i == 0 && image.crc) {
      // 8 bytes per 16x16 tile, counted in whole 32x32 regions (2x2 tiles) in both directions; rows aligned to 64 bytes.
      const uint64_t tiles_x = divide_up(level.width, kCrcRegion) * (kCrcRegion / kCrcTile);
      const uint64_t tiles_y = divide_up(level.height, kCrcRegion) * (kCrcRegion / kCrcTile);
      if (!align_up(offset, kLinearAlign, &level.crc_offset) || !align_up(tiles_x * kCrcBytesPerTile, kLinearAlign, &level.crc_stride) ||
          !multiply(level.crc_stride, tiles_y, &level.crc_size) || __builtin_add_overflow(level.crc_offset, level.crc_size, &offset)) [[unlikely]] {
        return LayoutError::Overflow;
      }
    }
  }
  out.level_count = image.levels;
  if (!align_up(offset, level_align, &out.array_stride)) [[unlikely]] {
    return LayoutError::Overflow;
  }
  uint64_t total = 0;
  if (!multiply(out.array_stride, image.layers, &total) || !align_up(total, kImageAlign, &out.size)) [[unlikely]] {
    return LayoutError::Overflow;
  }
  return LayoutError::None;
}

Optional<uint64_t> texel_offset(const ImageDesc& image, const ImageLayout& layout, uint32_t level, uint32_t layer, uint32_t sample, uint32_t x,
                                uint32_t y, uint32_t z) {
  if (image.modifier == Modifier::Afbc || level >= layout.level_count || layer >= image.layers || sample >= image.samples) [[unlikely]] {
    return {};
  }
  const LevelLayout& lv = layout.levels[level];
  if (x >= lv.width || y >= lv.height || z >= lv.depth) [[unlikely]] {
    return {};
  }
  const formats::FormatInfo& format = formats::info(image.format);
  const uint64_t bx = x / format.block_width, by = y / format.block_height, bz = z / format.block_depth;
  // Every product below is bounded by the level size, which compute() checked for overflow.
  const uint64_t surface = bz * image.samples + sample;
  uint64_t within = 0;
  if (image.modifier == Modifier::Linear) {
    within = by * lv.row_stride + bx * format.block_bytes;
  } else {
    const uint32_t tile = tile_elements(format);
    const uint64_t tile_bytes = uint64_t{tile} * tile * format.block_bytes;
    const uint32_t index = u_interleaved_index(static_cast<uint32_t>(bx % tile), static_cast<uint32_t>(by % tile));
    within = (by / tile) * lv.row_stride + (bx / tile) * tile_bytes + uint64_t{index} * format.block_bytes;
  }
  return uint64_t{layer} * layout.array_stride + lv.offset + surface * lv.surface_stride + within;
}

}  // namespace hardware::mali_valhall_jm::layout
