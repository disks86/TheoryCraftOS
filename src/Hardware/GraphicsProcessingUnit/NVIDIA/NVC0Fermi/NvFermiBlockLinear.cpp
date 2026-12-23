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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiBlockLinear.hpp"

namespace hardware::nv_fermi {
namespace {

constexpr uint32_t kLineBytes = 16;   // the colour arrangement moves 16-byte lines; the plain GOB keeps them in place too

// Offsets of the 16-byte line of rows 0-7 in the first 16-byte column of a colour GOB half (9.4: y 2, 3, 0, 1 at 0x00-0x30 and y 6, 7,
// 4, 5 at 0xc0-0xf0); the second column holds rows 0-7 in order at 0x40-0xb0.
constexpr uint16_t kColorColumn0[8] = {0x020, 0x030, 0x000, 0x010, 0x0e0, 0x0f0, 0x0c0, 0x0d0};

uint32_t align_up(uint32_t value, uint32_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
uint64_t align_up64(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
uint32_t max1(uint32_t v) { return v > 1 ? v : 1; }

uint32_t gob_offset(NvFermiGobLayout layout, uint32_t x, uint32_t y) {
  return layout == NvFermiGobLayout::Color ? nvf_gob_color_offset(x, y) : y * kNvfGobWidth + x;
}

// The level byte offset of (x, y, z) with the GOB itself in `layout`.
uint64_t texel_offset(const NvFermiBlLevel& level, NvFermiGobLayout layout, uint32_t x, uint32_t y, uint32_t z) {
  const uint32_t block_rows = kNvfGobHeight << level.tile.log2_height;
  const uint32_t block_slices = 1u << level.tile.log2_depth;
  const uint64_t block_bytes = uint64_t{kNvfGobBytes} << (level.tile.log2_height + level.tile.log2_depth);
  const uint64_t blocks_x = level.pitch / kNvfGobWidth;
  const uint64_t blocks_y = align_up(level.height, block_rows) / block_rows;
  const uint64_t block = (uint64_t{z / block_slices} * blocks_y + y / block_rows) * blocks_x + x / kNvfGobWidth;
  // Inside a block the GOBs are stacked vertically first, then in depth.
  const uint64_t gob = uint64_t{z % block_slices} * (1u << level.tile.log2_height) + (y % block_rows) / kNvfGobHeight;
  return block * block_bytes + gob * kNvfGobBytes + gob_offset(layout, x % kNvfGobWidth, y % kNvfGobHeight);
}

struct CopyPlan {
  const NvFermiBlLevel* level = nullptr;
  uint64_t base = 0;        // layer start + level offset
  uint32_t row_bytes = 0;
};

NvFermiStatus plan_copy(const NvFermiBlSurface& s, uint8_t level, uint16_t layer, uint32_t z, uint64_t tiled_size, uint64_t linear_size,
                        uint32_t linear_pitch, CopyPlan* plan) {
  if (level >= s.levels || layer >= s.layers) [[unlikely]] return NvFermiStatus::BadArgument;
  const NvFermiBlLevel& l = s.level[level];
  if (z >= l.depth) [[unlikely]] return NvFermiStatus::BadArgument;
  const uint32_t row_bytes = l.width * s.bytes_per_element;
  if (linear_pitch < row_bytes) [[unlikely]] return NvFermiStatus::BadArgument;
  if (tiled_size < s.size) [[unlikely]] return NvFermiStatus::BadArgument;
  const uint64_t needed = uint64_t{linear_pitch} * (l.height - 1) + row_bytes;
  if (linear_size < needed) [[unlikely]] return NvFermiStatus::BadArgument;
  plan->level = &l;
  plan->base = uint64_t{layer} * s.layer_stride + l.offset;
  plan->row_bytes = row_bytes;
  return NvFermiStatus::Ok;
}

}  // namespace

bool nvf_tile_mode_decode(uint32_t word, NvFermiTileMode* out) {
  const uint32_t width = word & 0xfu;
  const uint32_t height = (word >> 4) & 0xfu;
  const uint32_t depth = (word >> 8) & 0xfu;
  if (width != 0 || height > kNvfMaxTileLog2 || depth > kNvfMaxTileLog2 || (word >> 12) != 0) [[unlikely]] return false;
  out->log2_height = static_cast<uint8_t>(height);
  out->log2_depth = static_cast<uint8_t>(depth);
  return true;
}

NvFermiTileMode nvf_choose_tile_mode(uint32_t rows, uint32_t depth, bool is_3d) {
  NvFermiTileMode mode;
  uint8_t height = 0;
  if (rows > 64) {
    height = 4;
  } else if (rows > 32) {
    height = 3;
  } else if (rows > 16) {
    height = 2;
  } else if (rows > 8) {
    height = 1;
  }
  if (is_3d) {
    height = height > 2 ? 2 : height;
    uint8_t d = 0;
    if (depth > 16 && height < 2) {
      d = 5;
    } else if (depth > 8) {
      d = 4;
    } else if (depth > 4) {
      d = 3;
    } else if (depth > 2) {
      d = 2;
    } else if (depth > 1) {
      d = 1;
    }
    mode.log2_depth = d;
  }
  mode.log2_height = height;
  return mode;
}

NvFermiStatus nvf_bl_layout(uint32_t width, uint32_t height, uint32_t depth, uint32_t bytes_per_element, uint8_t levels, uint16_t layers,
                            bool is_3d, NvFermiBlSurface* out) {
  if (width == 0 || height == 0 || depth == 0 || layers == 0 || levels == 0) [[unlikely]] return NvFermiStatus::BadArgument;
  if (width > kNvfMaxSurfaceExtent || height > kNvfMaxSurfaceExtent) [[unlikely]] return NvFermiStatus::BadArgument;
  if (depth > kNvfMaxSurfaceDepth || layers > kNvfMaxSurfaceLayers) [[unlikely]] return NvFermiStatus::BadArgument;
  if (bytes_per_element == 0 || bytes_per_element > 16) [[unlikely]] return NvFermiStatus::BadArgument;
  if (!is_3d && depth != 1) [[unlikely]] return NvFermiStatus::BadArgument;
  if (is_3d && layers != 1) [[unlikely]] return NvFermiStatus::BadArgument;
  uint32_t largest = width > height ? width : height;
  largest = depth > largest ? depth : largest;
  const uint32_t max_levels = 32u - static_cast<uint32_t>(__builtin_clz(largest));   // floor(log2) + 1; largest >= 1
  if (levels > max_levels || levels > kNvfMaxLevels) [[unlikely]] return NvFermiStatus::BadArgument;

  NvFermiBlSurface s;
  s.bytes_per_element = bytes_per_element;
  s.levels = levels;
  s.layers = layers;
  s.is_3d = is_3d;
  uint64_t offset = 0;
  for (uint8_t i = 0; i < levels; ++i) {
    NvFermiBlLevel& l = s.level[i];
    l.width = max1(width >> i);
    l.height = max1(height >> i);
    l.depth = is_3d ? max1(depth >> i) : 1;
    l.tile = nvf_choose_tile_mode(l.height, l.depth, is_3d);
    l.pitch = align_up(l.width * bytes_per_element, kNvfGobWidth);
    l.size = uint64_t{l.pitch} * align_up(l.height, kNvfGobHeight << l.tile.log2_height) * align_up(l.depth, 1u << l.tile.log2_depth);
    l.offset = offset;
    offset += l.size;
  }
  const uint64_t block0 = uint64_t{kNvfGobBytes} << (s.level[0].tile.log2_height + s.level[0].tile.log2_depth);
  s.layer_stride = align_up64(offset, block0);
  s.size = s.layer_stride * layers;
  *out = s;
  return NvFermiStatus::Ok;
}

uint64_t nvf_bl_offset(const NvFermiBlLevel& level, uint32_t x_bytes, uint32_t y, uint32_t z) {
  return texel_offset(level, NvFermiGobLayout::Plain, x_bytes, y, z);
}

uint32_t nvf_gob_color_offset(uint32_t x, uint32_t y) {
  x &= kNvfGobWidth - 1;
  y &= kNvfGobHeight - 1;
  const uint32_t half = (x >> 5) * 0x100u;
  const uint32_t column1 = (x >> 4) & 1u;
  // Column 1 lines are in row order from 0x40; column 0 lines follow the 2,3,0,1 / 6,7,4,5 order of the table.
  const uint32_t line = column1 != 0 ? 0x40u + y * kLineBytes : kColorColumn0[y];
  return half + line + (x & (kLineBytes - 1));
}

NvFermiStatus nvf_bl_store(const NvFermiBlSurface& s, uint8_t level, uint16_t layer, uint32_t z, NvFermiGobLayout layout,
                           ConstByteView linear, uint32_t linear_pitch, ByteView tiled) {
  CopyPlan plan;
  const NvFermiStatus status = plan_copy(s, level, layer, z, tiled.size(), linear.size(), linear_pitch, &plan);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  for (uint32_t y = 0; y < plan.level->height; ++y) {
    const ConstByteView row = linear.subview(uint64_t{y} * linear_pitch, plan.row_bytes);
    for (uint32_t x = 0; x < plan.row_bytes;) {
      const uint32_t run = (kLineBytes - (x & (kLineBytes - 1))) < plan.row_bytes - x ? kLineBytes - (x & (kLineBytes - 1)) : plan.row_bytes - x;
      const uint64_t at = plan.base + texel_offset(*plan.level, layout, x, y, z);
      (void)tiled.subview(at, run).copy_from(row.subview(x, run));
      x += run;
    }
  }
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_bl_load(const NvFermiBlSurface& s, uint8_t level, uint16_t layer, uint32_t z, NvFermiGobLayout layout, ConstByteView tiled,
                          ByteView linear, uint32_t linear_pitch) {
  CopyPlan plan;
  const NvFermiStatus status = plan_copy(s, level, layer, z, tiled.size(), linear.size(), linear_pitch, &plan);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  for (uint32_t y = 0; y < plan.level->height; ++y) {
    const ByteView row = linear.subview(uint64_t{y} * linear_pitch, plan.row_bytes);
    for (uint32_t x = 0; x < plan.row_bytes;) {
      const uint32_t run = (kLineBytes - (x & (kLineBytes - 1))) < plan.row_bytes - x ? kLineBytes - (x & (kLineBytes - 1)) : plan.row_bytes - x;
      const uint64_t at = plan.base + texel_offset(*plan.level, layout, x, y, z);
      (void)row.subview(x, run).copy_from(tiled.subview(at, run));
      x += run;
    }
  }
  return NvFermiStatus::Ok;
}

}  // namespace hardware::nv_fermi
