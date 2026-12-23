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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dLayout.hpp"

namespace hardware::vc6_v3d {

namespace {
constexpr uint64_t kAddressSpaceBytes = uint64_t{1} << 32;

// The utile table of section 9.5, indexed by log2(cpp).
struct UtileRow {
  uint8_t width, height;
};
constexpr UtileRow kUtiles[] = {{8, 8}, {8, 4}, {4, 4}, {4, 2}, {2, 2}};

uint32_t level_size(uint32_t full, uint32_t pot, uint32_t level) { return level < 2 ? minify(full, level) : minify(pot, level); }

// Section 9.5 step 2: pot = 2 * block * next_power_of_two(ceil(minify(dim, 1) / block)).
uint32_t padded_pot(uint32_t dimension, uint32_t block) { return 2 * block * next_power_of_two(ceil_div(minify(dimension, 1), block)); }

// Offset of block (x, y) inside its UIF block: the utile (top-left +0, top-right +64, bottom-left +128, bottom-right +192), then row-major inside.
uint64_t in_uif_block(const UtileSize& utile, uint32_t cpp, uint32_t x, uint32_t y) {
  const uint32_t ux = (x / utile.width) & 1, uy = (y / utile.height) & 1;
  return uint64_t{uy * 2 + ux} * kUtileBytes + uint64_t{(y % utile.height) * utile.width + x % utile.width} * cpp;
}
}  // namespace

const char* tiling_name(Tiling tiling) {
  static constexpr const char* kNames[] = {"raster", "linear tile", "UB-linear 1 column", "UB-linear 2 columns", "UIF", "UIF XOR"};
  const uint32_t index = static_cast<uint32_t>(tiling);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

const char* layout_error_name(LayoutError error) {
  static constexpr const char* kNames[] = {"ok", "bad size", "bad format", "too many levels", "image too large"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

bool utile_size(uint32_t cpp, UtileSize* out) {
  if (cpp == 0 || cpp > 16 || (cpp & (cpp - 1)) != 0) [[unlikely]] return false;
  const UtileRow row = kUtiles[__builtin_ctz(cpp)];
  out->width = row.width;
  out->height = row.height;
  return true;
}

uint32_t uif_height_pad(uint32_t height_ub) {
  const uint32_t r = height_ub % kPageCacheBlockRows;
  if (r == 0) return 0;                                                          // aligned for UIF XOR
  if (r < kPadLowRows) return height_ub < kPageCacheBlockRows ? 0 : kPadLowRows - r;   // fits the page cache: no pad
  if (r > kPadHighRows) return kPageCacheBlockRows - r;                          // round up and rely on XOR
  return 0;
}

LayoutError layout_image(const ImageDescription& image, ImageLayout* out) {
  *out = ImageLayout{};
  if (image.width == 0 || image.height == 0 || image.depth == 0 || image.layers == 0) [[unlikely]] return LayoutError::BadSize;
  if (image.width > kMaxImageDimension || image.height > kMaxImageDimension || image.depth > kMaxImageDimension) [[unlikely]] return LayoutError::BadSize;
  if (image.layers > 2048) [[unlikely]] return LayoutError::BadSize;
  UtileSize utile;
  if (!utile_size(image.cpp, &utile)) [[unlikely]] return LayoutError::BadFormat;
  if (image.block_width == 0 || image.block_height == 0 || image.block_width > 16 || image.block_height > 16) [[unlikely]] return LayoutError::BadFormat;
  if (image.msaa && (!image.tiled || image.levels != 1 || image.three_dimensional)) [[unlikely]] return LayoutError::BadFormat;
  if (image.three_dimensional && image.layers != 1) [[unlikely]] return LayoutError::BadFormat;
  if (!image.three_dimensional && image.depth != 1) [[unlikely]] return LayoutError::BadFormat;
  if (image.one_dimensional && (image.height != 1 || image.tiled)) [[unlikely]] return LayoutError::BadFormat;
  uint32_t largest = image.width > image.height ? image.width : image.height;
  largest = largest > image.depth ? largest : image.depth;
  const uint32_t possible = 32 - __builtin_clz(largest);   // floor(log2) + 1
  if (image.levels == 0 || image.levels > kMaxLevels || image.levels > possible) [[unlikely]] return LayoutError::TooManyLevels;

  // Step 2: 4x MSAA images are twice as wide and high.
  const uint32_t width = image.msaa ? image.width * 2 : image.width;
  const uint32_t height = image.msaa ? image.height * 2 : image.height;
  const uint32_t depth = image.depth;
  const uint32_t pot_width = padded_pot(width, image.block_width), pot_height = padded_pot(height, image.block_height), pot_depth = padded_pot(depth, 1);
  const uint32_t ub_w = utile.width * 2, ub_h = utile.height * 2;   // UIF block in format blocks

  out->level_count = image.levels;
  out->cpp = image.cpp;
  out->three_dimensional = image.three_dimensional;
  // Step 1: from the smallest level at the lowest address to level 0 at the highest.
  uint64_t offset = 0;
  for (uint32_t n = image.levels; n-- > 0;) {
    LevelLayout& level = out->levels[n];
    uint32_t w = ceil_div(level_size(width, pot_width, n), image.block_width);
    uint32_t h = ceil_div(level_size(height, pot_height, n), image.block_height);
    level.depth = image.three_dimensional ? level_size(depth, pot_depth, n) : 1;
    if (!image.tiled) {
      level.tiling = Tiling::Raster;
      level.stride = w * image.cpp;
      if (image.one_dimensional) level.stride = static_cast<uint32_t>(align_up(level.stride, 64));   // step 8
    } else {
      // Step 3. Level 0 of a shared image and every MSAA image is always UIF.
      const bool uif_only = image.msaa || (n == 0 && image.shared);
      if (!uif_only && (w <= utile.width || h <= utile.height)) {
        level.tiling = Tiling::LinearTile;
        w = static_cast<uint32_t>(align_up(w, utile.width));
        h = static_cast<uint32_t>(align_up(h, utile.height));
      } else if (!uif_only && w <= ub_w) {
        level.tiling = Tiling::UbLinear1;
        w = static_cast<uint32_t>(align_up(w, ub_w));
        h = static_cast<uint32_t>(align_up(h, ub_h));
      } else if (!uif_only && w <= 2 * ub_w) {
        level.tiling = Tiling::UbLinear2;
        w = static_cast<uint32_t>(align_up(w, 2 * ub_w));
        h = static_cast<uint32_t>(align_up(h, ub_h));
      } else {
        w = static_cast<uint32_t>(align_up(w, kUifBlockRowBlocks * ub_w));
        h = static_cast<uint32_t>(align_up(h, ub_h));
        level.ub_pad = uif_height_pad(h / ub_h);   // step 4
        h += level.ub_pad * ub_h;
        level.padded_height_ub = h / ub_h;
        level.tiling = level.padded_height_ub % kPageCacheBlockRows == 0 ? Tiling::UifXor : Tiling::UifNoXor;
      }
      level.stride = w * image.cpp;
    }
    level.width = w;
    level.height = h;
    level.slice_bytes = uint64_t{h} * level.stride;
    uint64_t total = level.slice_bytes * level.depth;
    // Step 5: level 1 more than 4 UIF blocks wide and more than 26 block rows high is rounded to a page before level 0 follows.
    if (n == 1 && w > kUifBlockRowBlocks * ub_w && h > kPadHighRows * ub_h) total = align_up(total, kUifPageBytes);
    level.offset = offset;
    if (total > kAddressSpaceBytes - offset) [[unlikely]] return LayoutError::TooLarge;
    offset += total;
  }
  // Step 6: the chain moved up so that level 0 starts on a 4 KiB boundary.
  const uint64_t shift = align_up(out->levels[0].offset, kUifPageBytes) - out->levels[0].offset;
  if (shift > kAddressSpaceBytes - offset) [[unlikely]] return LayoutError::TooLarge;
  for (uint32_t n = 0; n < image.levels; ++n) out->levels[n].offset += shift;
  offset += shift;
  // Step 7.
  if (image.three_dimensional) {
    out->layer_stride = out->levels[0].slice_bytes;
    out->bytes = offset;
  } else {
    out->layer_stride = align_up(offset, 64);
    const uint64_t rest = out->layer_stride * (image.layers - 1);
    if (rest > kAddressSpaceBytes - offset) [[unlikely]] return LayoutError::TooLarge;
    out->bytes = offset + rest;
  }
  return LayoutError::None;
}

bool block_offset(const LevelLayout& level, uint32_t cpp, uint32_t x, uint32_t y, uint64_t* out) {
  UtileSize utile;
  if (!utile_size(cpp, &utile) || x >= level.width || y >= level.height) [[unlikely]] return false;
  const uint32_t ub_w = utile.width * 2, ub_h = utile.height * 2;
  switch (level.tiling) {
    case Tiling::Raster:
      *out = uint64_t{y} * level.stride + uint64_t{x} * cpp;
      return true;
    case Tiling::LinearTile: {
      const uint64_t index = uint64_t{y / utile.height} * (level.width / utile.width) + x / utile.width;
      *out = index * kUtileBytes + uint64_t{(y % utile.height) * utile.width + x % utile.width} * cpp;
      return true;
    }
    case Tiling::UbLinear1:
    case Tiling::UbLinear2: {
      const uint32_t columns = level.tiling == Tiling::UbLinear1 ? 1 : 2;
      *out = uint64_t{kUifBlockBytes} * (uint64_t{y / ub_h} * columns + x / ub_w) + in_uif_block(utile, cpp, x, y);
      return true;
    }
    case Tiling::UifNoXor:
    case Tiling::UifXor: {
      const uint32_t mb_x = x / ub_w, mb_h = level.height / ub_h;
      uint32_t mb_y = y / ub_h;
      if (level.tiling == Tiling::UifXor && ((mb_x / 4) & 1) != 0) mb_y ^= kUifXorBlockRows;
      const uint64_t block = uint64_t{mb_x / 4} * (4ull * mb_h) + (mb_x % 4) + 4ull * mb_y;
      *out = block * kUifBlockBytes + in_uif_block(utile, cpp, x, y);
      return true;
    }
  }
  return false;
}

bool surface_offset(const ImageLayout& image, uint32_t level, uint32_t layer, uint64_t* out) {
  if (level >= image.level_count) [[unlikely]] return false;
  const LevelLayout& l = image.levels[level];
  if (image.three_dimensional) {
    if (layer >= l.depth) [[unlikely]] return false;
    *out = l.offset + uint64_t{layer} * l.slice_bytes;
    return true;
  }
  if (image.layer_stride == 0 || uint64_t{layer} * image.layer_stride >= image.bytes) [[unlikely]] return false;
  *out = l.offset + uint64_t{layer} * image.layer_stride;
  return true;
}

uint64_t tile_state_bytes(uint32_t layers, uint32_t tiles_x, uint32_t tiles_y) {
  const uint64_t bytes = uint64_t{layers} * tiles_x * tiles_y * kTileStateBytesPerTile;
  return bytes > kAddressSpaceBytes ? 0 : bytes;
}

uint64_t tile_alloc_bytes(uint32_t layers, uint32_t tiles_x, uint32_t tiles_y, uint32_t draws, uint64_t page_bytes) {
  if (page_bytes < 4096 || (page_bytes & (page_bytes - 1)) != 0) [[unlikely]] return 0;
  const uint64_t s = uint64_t{layers} * tiles_x * tiles_y * kTileListInitialBlockBytes;
  if (s > kAddressSpaceBytes) [[unlikely]] return 0;
  const uint64_t pool_wanted = s * draws / 2;   // (s < 2^33 and draws < 2^32: no overflow in 64 bits)
  const uint64_t pool = pool_wanted < kTileAllocPoolLimit ? pool_wanted : kTileAllocPoolLimit;
  const uint64_t bytes = align_up(align_up(s, 4096) + kTileAllocPtbChunks + pool, page_bytes);
  return bytes > kAddressSpaceBytes ? 0 : bytes;
}

}  // namespace hardware::vc6_v3d
