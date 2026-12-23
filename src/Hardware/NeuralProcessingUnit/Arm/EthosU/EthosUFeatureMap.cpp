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

#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUFeatureMap.hpp"

namespace hardware::ethos_u {

namespace {

constexpr uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }

// The rows and columns of tile n: [y0, y1) x [x0, x1) of the whole map (empty when the tile is not used).
struct TileRect {
  uint32_t y0, y1, x0, x1;
};
TileRect tile_rect(const FeatureMap& map, uint32_t tile) {
  const uint32_t w0 = map.width0 < map.width ? map.width0 : map.width;
  const uint32_t h0 = map.height0 < map.height ? map.height0 : map.height;
  const uint32_t h1 = map.height1 < map.height ? map.height1 : map.height;
  switch (tile) {
    case 0: return TileRect{0, h0, 0, w0};
    case 1: return TileRect{0, h1, w0, map.width};
    case 2: return TileRect{h0, map.height, 0, w0};
    default: return TileRect{h1, map.height, w0, map.width};
  }
}

// Offset of the element at local (y, x, c) of a tile from that tile's base (9.3).
uint64_t local_offset(const FeatureMap& map, uint64_t y, uint64_t x, uint64_t c) {
  const uint64_t es = element_bytes(map.type);
  if (map.format == MapFormat::Nhwc) return y * map.stride_y + x * map.stride_x + c * map.stride_c;
  return y * map.stride_y + (c / 16) * map.stride_c + x * map.stride_x + (c % 16) * es;
}

}  // namespace

FeatureMap packed_map(MapFormat format, uint8_t region, uint64_t base, uint32_t height, uint32_t width, uint32_t depth, ElementType type,
                      int32_t zero_point) {
  FeatureMap map;
  map.region = region;
  map.base[0] = base;
  map.height = map.height0 = map.height1 = height;
  map.width = map.width0 = width;
  map.depth = depth;
  map.format = format;
  map.type = type;
  map.zero_point = zero_point;
  const uint64_t es = element_bytes(type);
  if (format == MapFormat::Nhwc) {
    map.stride_c = es;
    map.stride_x = uint64_t{depth} * es;
    map.stride_y = uint64_t{width} * map.stride_x;
  } else {
    map.stride_x = 16 * es;
    map.stride_c = uint64_t{width} * 16 * es;
    map.stride_y = uint64_t{width} * align_up(depth, 16) * es;
  }
  return map;
}

uint64_t packed_bytes(MapFormat format, uint32_t height, uint32_t width, uint32_t depth, ElementType type) {
  const uint64_t d = format == MapFormat::Nhwc ? depth : align_up(depth, 16);
  return uint64_t{height} * width * d * element_bytes(type);
}

bool tile_used(const FeatureMap& map, uint32_t tile) {
  if (tile > 3 || map.height == 0 || map.width == 0 || map.depth == 0) return false;
  const TileRect r = tile_rect(map, tile);
  return r.y0 < r.y1 && r.x0 < r.x1;
}

bool element_address(const FeatureMap& map, uint32_t y, uint32_t x, uint32_t c, uint32_t* tile, uint64_t* offset) {
  if (y >= map.height || x >= map.width || c >= map.depth) [[unlikely]] return false;
  // 9.3: the column first (x beyond WIDTH0 selects tile 1), then the row against the selected top tile's height.
  uint32_t t = 0;
  uint32_t lx = x, ly = y;
  if (x >= map.width0) {
    lx = x - map.width0;
    t = 1;
  }
  const uint32_t top = t == 0 ? map.height0 : map.height1;
  if (ly >= top) {
    ly -= top;
    t += 2;
  }
  *tile = t;
  *offset = map.base[t] + local_offset(map, ly, lx, c);
  return true;
}

uint64_t map_end(const FeatureMap& map) {
  uint64_t end = 0;
  for (uint32_t t = 0; t < 4; ++t) {
    if (!tile_used(map, t)) continue;
    const TileRect r = tile_rect(map, t);
    const uint64_t ly = r.y1 - r.y0 - 1, lx = r.x1 - r.x0 - 1;
    // The offset grows with every coordinate except across a brick boundary of NHCWB16, where c % 16 drops: the largest offset is at the last
    // channel or at the last channel of the brick before it.
    uint64_t last = local_offset(map, ly, lx, map.depth - 1);
    if (map.format == MapFormat::Nhcwb16 && map.depth > 16 && (map.depth - 1) % 16 != 15) {
      const uint64_t previous = local_offset(map, ly, lx, (map.depth - 1) / 16 * 16 - 1);
      last = previous > last ? previous : last;
    }
    const uint64_t one_past = map.base[t] + last + element_bytes(map.type);
    end = one_past > end ? one_past : end;
  }
  return end;
}

const char* map_error_name(MapError error) {
  switch (error) {
    case MapError::None: return "none";
    case MapError::BadShape: return "bad shape";
    case MapError::BadType: return "bad type";
    case MapError::Misaligned: return "misaligned";
    case MapError::NhwcTiles: return "NHWC map with tiles";
    case MapError::TooWide: return "address too wide";
  }
  return "?";
}

MapError check_map(Product product, const FeatureMap& map) {
  const bool shape_ok = map.height - 1 < kMaxMapDimension && map.width - 1 < kMaxMapDimension && map.depth - 1 < kMaxMapDimension &&
                        map.height0 - 1 < map.height && map.height1 - 1 < map.height && map.width0 - 1 < map.width;
  if (!shape_ok) [[unlikely]] return MapError::BadShape;
  const uint64_t limit = uint64_t{1} << (product == Product::U55 ? 32 : 40);
  if (map.stride_x >= limit || map.stride_y >= limit || map.stride_c >= limit) [[unlikely]] return MapError::TooWide;
  for (uint32_t t = 0; t < 4; ++t) {
    if (tile_used(map, t) && map.base[t] >= limit) [[unlikely]] return MapError::TooWide;
  }
  if (map_end(map) > limit) [[unlikely]] return MapError::TooWide;   // the last element's address must fit the address width too
  const uint64_t es = element_bytes(map.type);
  if (map.format == MapFormat::Nhwc) {
    // 9.3: on U55/U65 an NHWC map uses tile 0 alone.
    if (product != Product::U85 && (tile_used(map, 1) || tile_used(map, 2) || tile_used(map, 3))) [[unlikely]] return MapError::NhwcTiles;
    bool aligned = map.stride_x % es == 0 && map.stride_y % es == 0 && map.stride_c % es == 0;
    for (uint32_t t = 0; t < 4; ++t) aligned &= !tile_used(map, t) || map.base[t] % es == 0;
    if (!aligned) [[unlikely]] return MapError::Misaligned;
  } else {
    // 9.2: 16 bytes on U55/U65, 16 elements on U85, for the base of every used tile, STRIDE_Y and STRIDE_C.
    const uint64_t unit = product == Product::U85 ? 16 * es : 16;
    bool aligned = map.stride_y % unit == 0 && map.stride_c % unit == 0;
    for (uint32_t t = 0; t < 4; ++t) aligned &= !tile_used(map, t) || map.base[t] % unit == 0;
    if (!aligned) [[unlikely]] return MapError::Misaligned;
  }
  return MapError::None;
}

}  // namespace hardware::ethos_u
