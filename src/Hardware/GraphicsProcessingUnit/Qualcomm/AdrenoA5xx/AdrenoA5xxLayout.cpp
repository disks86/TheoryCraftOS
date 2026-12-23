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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxLayout.hpp"

namespace hardware::adreno_a5xx {

namespace {

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
constexpr uint32_t max1(uint32_t value) { return value == 0 ? 1 : value; }
constexpr bool power_of_two(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }
uint32_t log2_of(uint32_t v) { return 31u - static_cast<uint32_t>(__builtin_clz(v)); }   // v != 0

}  // namespace

const char* layout_error_name(LayoutError error) {
  switch (error) {
    case LayoutError::None: return "ok";
    case LayoutError::BadExtent: return "bad extent";
    case LayoutError::BadLevels: return "bad level count";
    case LayoutError::BadFormat: return "bad bytes per pixel or sample count";
    case LayoutError::BadKind: return "bad surface kind";
  }
  return "unknown";
}

LayoutError compute_layout(const SurfaceDesc& d, SurfaceLayout* out) {
  const bool is_3d = d.kind == SurfaceKind::Texture3D;
  const bool layered = d.kind == SurfaceKind::Array || d.kind == SurfaceKind::Cube;
  if (d.width == 0 || d.height == 0 || d.width > kMaxSurfaceExtent || d.height > kMaxSurfaceExtent) [[unlikely]] return LayoutError::BadExtent;
  const uint32_t depth = is_3d ? d.depth : 1;
  const uint32_t layers = layered ? d.layers : 1;
  if (depth == 0 || depth > kMaxSurfaceExtent || layers == 0 || layers > kMaxSurfaceLayers) [[unlikely]] return LayoutError::BadExtent;
  if (d.kind == SurfaceKind::Cube && layers % 6 != 0) [[unlikely]] return LayoutError::BadKind;
  if (d.samples != 1 && d.samples != 2 && d.samples != 4) [[unlikely]] return LayoutError::BadFormat;
  if (is_3d && d.samples != 1) [[unlikely]] return LayoutError::BadKind;
  if (d.cpp == 0 || d.cpp > 16) [[unlikely]] return LayoutError::BadFormat;
  const uint32_t cpp = d.cpp * d.samples;
  if (!power_of_two(cpp) || cpp > 64) [[unlikely]] return LayoutError::BadFormat;
  uint32_t largest = d.width > d.height ? d.width : d.height;
  largest = largest > depth ? largest : depth;
  const uint32_t max_levels = log2_of(largest) + 1;
  if (d.levels == 0 || d.levels > kMaxSurfaceLevels || d.levels > max_levels) [[unlikely]] return LayoutError::BadLevels;

  SurfaceLayout layout;
  layout.levels = d.levels;
  layout.cpp = cpp;
  layout.layers = layers;
  const uint32_t log_cpp = log2_of(cpp);
  layout.pitchalign = static_cast<uint8_t>(log_cpp + ((d.tiled && cpp < 4) ? 7 : 6));
  const uint64_t pitch_alignment = uint64_t{1} << layout.pitchalign;
  const uint32_t height_alignment = cpp == 1 ? 32 : 16;

  uint64_t offset = 0;
  uint64_t pitch0 = 0;
  uint64_t previous_slice = 0;
  for (uint32_t n = 0; n < d.levels; ++n) {
    LevelLayout& level = layout.level[n];
    level.width = max1(d.width >> n);
    const uint32_t rows = max1(d.height >> n);
    level.depth = max1(depth >> n);
    level.tiled = d.tiled && level.width >= kLinearLevelWidth;
    const uint64_t pitch = n == 0 ? align_up(uint64_t{level.width} * cpp, pitch_alignment)
                                  : align_up(pitch0 >> n == 0 ? 1 : pitch0 >> n, pitch_alignment);
    if (n == 0) pitch0 = pitch;
    level.pitch = static_cast<uint32_t>(pitch);   // at most align(16384 * 64, 2^12): fits
    uint32_t height = rows;
    if (level.tiled) height = static_cast<uint32_t>(align_up(rows, height_alignment));
    else if (!d.tiled && n + 1 == d.levels) height = static_cast<uint32_t>(align_up(rows, 32));
    level.height = height;
    if (is_3d) {
      uint64_t slice = align_up(uint64_t{height} * pitch, kLayerAlignment);
      if (n >= 2 && previous_slice <= k3dSliceRecomputeBytes) slice = previous_slice;
      previous_slice = slice;
      level.slice_bytes = slice;
      level.bytes = slice * level.depth;
    } else {
      level.slice_bytes = uint64_t{height} * pitch;
      level.bytes = level.slice_bytes;
    }
    level.offset = offset;
    offset += level.bytes;
  }
  layout.layer_bytes = layered ? align_up(offset, kLayerAlignment) : offset;
  layout.total_bytes = layout.layer_bytes * layers;   // at most ~2^35 per layer * 2^11 layers: fits 64 bits
  *out = layout;
  return LayoutError::None;
}

bool compute_lrz(uint32_t width, uint32_t height, uint32_t samples, LrzLayout* out) {
  if (width == 0 || height == 0 || width > kMaxSurfaceExtent || height > kMaxSurfaceExtent) [[unlikely]] return false;
  if (samples != 1 && samples != 2 && samples != 4) [[unlikely]] return false;
  LrzLayout lrz;
  lrz.pitch = static_cast<uint32_t>(align_up((width + 7) / 8, 64));
  lrz.height = (height + 7) / 8;
  if (samples == 4) lrz.pitch *= 2;
  if (samples >= 2) lrz.height *= 2;
  lrz.bytes = uint64_t{lrz.pitch} * lrz.height * 2 + kLrzFastClearBytes;
  *out = lrz;
  return true;
}

}  // namespace hardware::adreno_a5xx
