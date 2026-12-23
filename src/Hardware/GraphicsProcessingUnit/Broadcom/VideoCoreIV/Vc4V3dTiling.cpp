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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dTiling.hpp"

namespace hardware::vc4_v3d {

namespace {

// Indexed by log2(cpp) for cpp 1, 2, 4, 8 (section 9 table).
constexpr Utile kUtiles[4] = {{8, 8}, {8, 4}, {4, 4}, {2, 4}};

// Where subtile i = sy * 2 + sx of a T tile lies in memory, in 1 KiB units: on even and on odd tile rows (section 9, T format step 2).
constexpr uint8_t kSubtileEven[4] = {0, 3, 1, 2};
constexpr uint8_t kSubtileOdd[4] = {2, 1, 3, 0};

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) / alignment * alignment; }

constexpr bool extent_ok(uint32_t extent) { return extent - 1u < kMaxExtent; }   // 1..kMaxExtent

uint32_t next_power_of_two(uint32_t value) {
  if (value <= 1) return 1;
  return 1u << (32 - __builtin_clz(value - 1));
}

}  // namespace

Optional<Utile> utile_of(uint32_t cpp) {
  // (one value per power of two: a cpp that is not one of the four has more than one bit, or a bit beyond 8)
  if (cpp == 0 || (cpp & (cpp - 1)) != 0 || cpp > 8) [[unlikely]] return {};
  return kUtiles[__builtin_ctz(cpp)];
}

Optional<uint64_t> lt_offset(uint32_t cpp, uint64_t stride, uint32_t x, uint32_t y) {
  const Optional<Utile> utile = utile_of(cpp);
  if (!utile || x >= kMaxExtent || y >= kMaxExtent) [[unlikely]] return {};
  const uint32_t uw = utile->width, uh = utile->height;
  const uint64_t utile_row = uint64_t{uw} * cpp;
  if (stride == 0 || stride % utile_row != 0 || stride > uint64_t{kMaxExtent} * 8 || x >= stride / cpp) [[unlikely]] return {};
  return (y / uh) * (stride * uh) + uint64_t{x / uw} * kUtileBytes + uint64_t{y % uh} * uw * cpp + uint64_t{x % uw} * cpp;
}

Optional<uint64_t> t_offset(uint32_t cpp, uint32_t width, uint32_t x, uint32_t y) {
  const Optional<Utile> utile = utile_of(cpp);
  if (!utile || !extent_ok(width) || x >= width || y >= kMaxExtent) [[unlikely]] return {};
  const uint32_t uw = utile->width, uh = utile->height;
  const uint32_t ux = x / uw, uy = y / uh;
  const uint32_t tiles_per_row = (width + kTileUtiles * uw - 1) / (kTileUtiles * uw);
  const uint32_t tx = ux / kTileUtiles, ty = uy / kTileUtiles;
  const bool odd = (ty & 1) != 0;
  const uint32_t position = odd ? tiles_per_row - 1 - tx : tx;
  const uint32_t sx = (ux % kTileUtiles) / 4, sy = (uy % kTileUtiles) / 4;
  const uint32_t i = sy * 2 + sx;
  const uint32_t subtile = odd ? kSubtileOdd[i] : kSubtileEven[i];
  const uint32_t utile_in_subtile = (uy % 4) * 4 + (ux % 4);
  return uint64_t{kTileBytes} * (uint64_t{ty} * tiles_per_row + position) + uint64_t{kSubtileBytes} * subtile + uint64_t{kUtileBytes} * utile_in_subtile +
         uint64_t{y % uh} * uw * cpp + uint64_t{x % uw} * cpp;
}

Optional<uint64_t> element_offset(Layout layout, uint32_t cpp, uint32_t width, uint32_t height, uint32_t x, uint32_t y) {
  if (x >= width || y >= height) [[unlikely]] return {};
  const Optional<LevelSize> size = layout_size(layout, cpp, width, height);
  if (!size) [[unlikely]] return {};
  switch (layout) {
    case Layout::Raster: return uint64_t{y} * size->stride + uint64_t{x} * cpp;
    case Layout::Lt: return lt_offset(cpp, size->stride, x, y);
    case Layout::T: return t_offset(cpp, width, x, y);
  }
  return {};
}

Optional<Layout> tiled_level_layout(uint32_t cpp, uint32_t width, uint32_t height) {
  const Optional<Utile> utile = utile_of(cpp);
  if (!utile || !extent_ok(width) || !extent_ok(height)) [[unlikely]] return {};
  const bool lt = width <= kLtLimitUtiles * utile->width || height <= kLtLimitUtiles * utile->height;
  return lt ? Layout::Lt : Layout::T;
}

Optional<LevelSize> layout_size(Layout layout, uint32_t cpp, uint32_t width, uint32_t height, bool msaa) {
  const Optional<Utile> utile = utile_of(cpp);
  if (!utile || !extent_ok(width) || !extent_ok(height)) [[unlikely]] return {};
  LevelSize size;
  switch (layout) {
    case Layout::Raster:
      if (msaa) {
        size.aligned_width = static_cast<uint32_t>(align_up(width, kMsaaTilePixels));
        size.aligned_height = static_cast<uint32_t>(align_up(height, kMsaaTilePixels));
        size.stride = uint64_t{size.aligned_width} * cpp * 4;
      } else {
        size.aligned_width = static_cast<uint32_t>(align_up(width, utile->width));
        size.aligned_height = height;
        size.stride = uint64_t{size.aligned_width} * cpp;
      }
      break;
    case Layout::T:
      if (msaa) [[unlikely]] return {};
      size.aligned_width = static_cast<uint32_t>(align_up(width, kTileUtiles * utile->width));
      size.aligned_height = static_cast<uint32_t>(align_up(height, kTileUtiles * utile->height));
      size.stride = uint64_t{size.aligned_width} * cpp;
      break;
    case Layout::Lt:
      if (msaa) [[unlikely]] return {};
      size.aligned_width = static_cast<uint32_t>(align_up(width, utile->width));
      size.aligned_height = static_cast<uint32_t>(align_up(height, utile->height));
      size.stride = uint64_t{size.aligned_width} * cpp;
      break;
    default: return {};
  }
  size.bytes = size.stride * size.aligned_height;
  return size;
}

uint32_t level_extent(uint32_t base, uint32_t level, LevelRule rule) {
  if (level == 0) return base;
  if (level >= 32) return 1;
  const uint32_t start = rule == LevelRule::Mesa ? next_power_of_two(base) : base;
  const uint32_t shifted = start >> level;
  return shifted ? shifted : 1;
}

Optional<MipChain> mip_chain(const TextureShape& shape, LevelRule rule) {
  if (shape.levels == 0 || shape.levels > kMaxLevels || !extent_ok(shape.width) || !extent_ok(shape.height)) [[unlikely]] return {};
  const uint32_t cpp = shape.etc1 ? 8 : shape.cpp;
  if (!utile_of(cpp) || (shape.etc1 && shape.raster)) [[unlikely]] return {};
  MipChain chain;
  chain.levels = shape.levels;
  for (uint32_t level = 0; level < shape.levels; ++level) {
    const uint32_t w = element_extent(level_extent(shape.width, level, rule), shape.etc1);
    const uint32_t h = element_extent(level_extent(shape.height, level, rule), shape.etc1);
    Layout layout = Layout::Raster;
    if (!shape.raster) {
      const Optional<Layout> tiled = tiled_level_layout(cpp, w, h);
      if (!tiled) [[unlikely]] return {};
      layout = *tiled;
    }
    const Optional<LevelSize> size = layout_size(layout, cpp, w, h);
    if (!size) [[unlikely]] return {};
    chain.layouts[level] = layout;
    chain.sizes[level] = *size;
  }
  // Smallest level first, level 0 last, then the chain moved up so that level 0 is 4 KiB aligned.
  uint64_t running = 0;
  for (uint32_t level = shape.levels; level-- > 0;) {
    chain.offsets[level] = running;
    running += chain.sizes[level].bytes;
  }
  const uint64_t shift = align_up(chain.offsets[0], kLevelAlignment) - chain.offsets[0];
  for (uint32_t level = 0; level < shape.levels; ++level) chain.offsets[level] += shift;
  const uint64_t level0_end = chain.offsets[0] + chain.sizes[0].bytes;
  chain.cube_stride = align_up(level0_end, kLevelAlignment);
  chain.bytes = shape.cube ? chain.cube_stride * 6 : level0_end;
  return chain;
}

Optional<uint64_t> level_offset_from_base(const MipChain& chain, uint32_t level) {
  if (level >= chain.levels || chain.levels > kMaxLevels) [[unlikely]] return {};
  uint64_t offset = chain.offsets[0];
  for (uint32_t k = 1; k <= level; ++k) {
    if (chain.sizes[k].bytes > offset) [[unlikely]] return {};
    offset -= chain.sizes[k].bytes;
  }
  return offset;
}

Optional<uint64_t> msaa_sample_offset(uint32_t width, uint32_t x, uint32_t y, uint32_t sample) {
  if (!extent_ok(width) || x >= width || y >= kMaxExtent || sample >= 4) [[unlikely]] return {};
  const uint32_t in_x = x % kMsaaTilePixels, in_y = y % kMsaaTilePixels;
  const uint64_t tile = uint64_t{y / kMsaaTilePixels} * msaa_tiles_per_row(width) + x / kMsaaTilePixels;
  return tile * kMsaaTileBytes + uint64_t{in_y / 2} * 1024 + uint64_t{in_x / 2} * 64 + (in_y & 1) * 8 + (in_x & 1) * 4 + sample * 16;
}

Optional<uint64_t> msaa_tile_offset(uint32_t width, uint32_t tile_x, uint32_t tile_y) {
  if (!extent_ok(width) || tile_x >= msaa_tiles_per_row(width) || tile_y >= kMaxExtent / kMsaaTilePixels) [[unlikely]] return {};
  return (uint64_t{tile_y} * msaa_tiles_per_row(width) + tile_x) * kMsaaTileBytes;
}

Optional<uint64_t> msaa_image_bytes(uint32_t width, uint32_t height) {
  if (!extent_ok(width) || !extent_ok(height)) [[unlikely]] return {};
  return uint64_t{msaa_tiles_per_row(width)} * msaa_tiles_per_row(height) * kMsaaTileBytes;
}

Optional<uint64_t> msaa_bounds_bytes(uint32_t width, uint32_t max_x_tile, uint32_t max_y_tile) {
  if (!extent_ok(width) || max_x_tile > 255 || max_y_tile > 255) [[unlikely]] return {};
  return uint64_t{kMsaaTileBytes} * (uint64_t{msaa_tiles_per_row(width)} * max_y_tile + max_x_tile);
}

}  // namespace hardware::vc4_v3d
