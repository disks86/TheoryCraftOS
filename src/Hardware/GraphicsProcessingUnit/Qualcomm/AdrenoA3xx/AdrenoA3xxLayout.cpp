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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxLayout.hpp"

namespace hardware::adreno_a3xx {

namespace {

constexpr uint64_t kLimit = uint64_t{1} << 32;

// Rounds up to a multiple of `alignment` (not necessarily a power of two: 32 * cpp). Inputs here stay far below 2^63.
constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) / alignment * alignment; }
constexpr uint32_t div_up(uint32_t value, uint32_t by) { return (value + by - 1) / by; }
constexpr uint32_t next_power_of_two(uint32_t value) {
  return value <= 1 ? 1u : uint32_t{1} << (32 - __builtin_clz(value - 1));
}
constexpr uint32_t levels_for(uint32_t largest) { return 32u - static_cast<uint32_t>(__builtin_clz(largest)); }   // floor(log2) + 1, largest > 0

}  // namespace

const char* layout_error_name(LayoutError error) {
  switch (error) {
    case LayoutError::None: return "ok";
    case LayoutError::BadSize: return "bad size";
    case LayoutError::TooManyLevels: return "too many levels";
    case LayoutError::TooManyLayers: return "too many layers";
    case LayoutError::BadBlock: return "bad block";
    case LayoutError::Overflow: return "too large";
  }
  return "?";
}

LayoutError compute_layout(const SurfaceDesc& desc, SurfaceLayout* out) {
  const bool is_3d = desc.type == SurfaceType::Tex3D;
  const bool cube = desc.type == SurfaceType::Cube;
  if (desc.cpp == 0 || desc.cpp > 16 || desc.block_width == 0 || desc.block_height == 0 || desc.block_width > 16 || desc.block_height > 16)
    [[unlikely]] return LayoutError::BadBlock;
  if (desc.tiled && (desc.block_width != 1 || desc.block_height != 1)) [[unlikely]] return LayoutError::BadBlock;
  if (desc.width == 0 || desc.height == 0 || desc.depth == 0 || desc.layers == 0 || desc.levels == 0) [[unlikely]] return LayoutError::BadSize;
  if (desc.width > kMaxDimension || desc.height > kMaxDimension) [[unlikely]] return LayoutError::BadSize;
  if (desc.type == SurfaceType::Tex1D && desc.height != 1) [[unlikely]] return LayoutError::BadSize;
  if (!is_3d && desc.depth != 1) [[unlikely]] return LayoutError::BadSize;
  if (is_3d && (desc.depth > kMaxDepth3D || desc.layers != 1)) [[unlikely]] return LayoutError::BadSize;
  if (cube && (desc.width != desc.height || desc.layers % 6 != 0)) [[unlikely]] return LayoutError::BadSize;
  if (desc.layers > kMaxLayers) [[unlikely]] return LayoutError::TooManyLayers;

  uint32_t largest = desc.width > desc.height ? desc.width : desc.height;
  if (is_3d && desc.depth > largest) largest = desc.depth;
  const uint32_t limit = is_3d ? kMaxLevels3D : kMaxLevels;
  if (desc.levels > limit || desc.levels > levels_for(largest)) [[unlikely]] return LayoutError::TooManyLevels;

  SurfaceLayout layout;
  layout.level_count = desc.levels;
  layout.array = desc.layers > 1 || cube;
  const uint32_t align_bytes = 32 * desc.cpp;
  if ((desc.cpp & (desc.cpp - 1)) == 0) layout.pitch_align = static_cast<uint32_t>(__builtin_ctz(align_bytes)) - 4;

  const uint64_t pitch0 = align_up(uint64_t{div_up(desc.width, desc.block_width)} * desc.cpp, align_bytes);
  uint64_t offset = 0;
  uint32_t previous_size0 = 0;
  for (uint32_t level = 0; level < desc.levels; ++level) {
    LevelLayout& l = layout.levels[level];
    l.width = level_size(desc.width, level);
    l.height = level_size(desc.height, level);
    l.depth = is_3d ? level_size(desc.depth, level) : 1;
    l.layer_count = is_3d ? l.depth : desc.layers;
    const uint64_t shifted = pitch0 >> level;
    const uint64_t pitch = align_up(shifted ? shifted : 1, align_bytes);
    uint32_t rows = div_up(l.height, desc.block_height);
    if (desc.tiled) {
      rows = (rows + 3) & ~3u;
      if (!cube) rows = next_power_of_two(rows);
    }
    l.height_blocks = rows;
    l.pitch = static_cast<uint32_t>(pitch);   // at most 8192 * 16 bytes
    uint64_t size0 = pitch * rows;
    if (layout.array || is_3d) size0 = align_up(size0, kLayerAlignment);
    if (layout.array && level > 0) size0 = layout.levels[0].size0;              // arrays: the level-0 layer size on every level
    if (is_3d && level > 1 && previous_size0 <= k3DLayerKeepLimit) size0 = previous_size0;   // 3D: keep the previous one unless it is large
    if (size0 >= kLimit) [[unlikely]] return LayoutError::Overflow;
    l.size0 = static_cast<uint32_t>(size0);
    l.offset = offset;
    const uint64_t level_bytes = size0 * l.layer_count;
    if (level_bytes >= kLimit || offset + level_bytes > kLimit) [[unlikely]] return LayoutError::Overflow;
    offset += level_bytes;
    previous_size0 = l.size0;
  }
  layout.total_bytes = offset;
  *out = layout;
  return LayoutError::None;
}

}  // namespace hardware::adreno_a3xx
