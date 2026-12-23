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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardSurface.hpp"

namespace hardware::mali_utgard {

namespace {

constexpr uint64_t kFourGiB = uint64_t{1} << 32;
constexpr uint32_t kMaxSide = 4096;
constexpr uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

bool bpp_valid(uint32_t bpp) { return bpp == 1 || bpp == 2 || bpp == 3 || bpp == 4 || bpp == 8 || bpp == 16; }

// Columns and rows in the units the layout counts (pixels, or 4x4 blocks), aligned as 9.6 says: to 16 pixels, and for a tiled compressed surface
// to 16 blocks so that its tiles (16 x 16 blocks) are whole.
struct Units {
  uint64_t columns, rows;
};
Units units_of(uint32_t width, uint32_t height, Layout layout, bool compressed, bool align16) {
  if (!compressed) {
    return align16 ? Units{align_up(width, kSurfaceTile), align_up(height, kSurfaceTile)} : Units{width, height};
  }
  if (layout == Layout::Tiled) return Units{align_up((width + 3) / 4, kSurfaceTile), align_up((height + 3) / 4, kSurfaceTile)};
  return align16 ? Units{align_up(width, kSurfaceTile) / 4, align_up(height, kSurfaceTile) / 4} : Units{(width + 3) / 4, (height + 3) / 4};
}

// The row stride of `units` columns: a multiple of 8 bytes (9.5: the WB pitch is stride / 8).
uint64_t stride_of(uint64_t columns, uint32_t bpp) { return align_up(columns * bpp, 8); }

}  // namespace

uint64_t surface_stride(const SurfaceShape& s) { return stride_of(units_of(s.width, s.height, s.layout, s.compressed, true).columns, s.bytes_per_pixel); }

bool plan_miptree(const SurfaceShape& s, uint32_t levels, uint32_t layers, uint32_t depth, uint32_t samples, bool align16, Miptree* out) {
  if (s.width == 0 || s.height == 0 || s.width > kMaxSide || s.height > kMaxSide || !bpp_valid(s.bytes_per_pixel)) [[unlikely]] return false;
  if (levels == 0 || levels > kMaxMipLevels || layers == 0 || depth == 0 || depth > kMaxSide || layers > 2048) [[unlikely]] return false;
  if (samples != 1 && samples != 4) [[unlikely]] return false;
  if (s.compressed && s.bytes_per_pixel != 8) [[unlikely]] return false;   // ETC1: 8 bytes per 4x4 block
  const uint32_t largest = s.width > s.height ? s.width : s.height;
  if (levels > 32 - static_cast<uint32_t>(__builtin_clz(largest))) [[unlikely]] return false;   // no level below 1 x 1
  const bool aligned = align16 || s.layout == Layout::Tiled;
  Miptree tree;
  tree.levels = levels, tree.layers = layers, tree.samples = samples;
  uint64_t offset = 0;
  for (uint32_t l = 0; l < levels; ++l) {
    MiptreeLevel& level = tree.level[l];
    level.width = s.width >> l ? s.width >> l : 1;
    level.height = s.height >> l ? s.height >> l : 1;
    level.depth = depth >> l ? depth >> l : 1;
    const Units u = units_of(level.width, level.height, s.layout, s.compressed, aligned);
    level.stride = stride_of(u.columns, s.bytes_per_pixel);
    level.layer_stride = level.stride * u.rows;
    const uint64_t slices = uint64_t{layers} * (depth > 1 ? level.depth : 1);
    level.size = align_up(level.layer_stride * slices, kLevelAlignment);
    level.offset = offset;
    if (level.size > kFourGiB - offset) [[unlikely]] return false;
    offset += level.size;
  }
  tree.mrt_pitch = offset;
  if (offset > kFourGiB / samples) [[unlikely]] return false;
  tree.total_bytes = offset * samples;
  *out = tree;
  return true;
}

bool tile_rows(const SurfaceShape& s, ConstByteView linear, uint64_t linear_stride, ByteView tiled) {
  if (s.layout != Layout::Tiled || s.width == 0 || s.height == 0 || s.width > kMaxSide || s.height > kMaxSide || !bpp_valid(s.bytes_per_pixel) ||
      linear_stride > kFourGiB) [[unlikely]]
    return false;
  const Units u = units_of(s.width, s.height, s.layout, s.compressed, true);
  const uint32_t columns = s.compressed ? (s.width + 3) / 4 : s.width, rows = s.compressed ? (s.height + 3) / 4 : s.height;
  const uint32_t bpp = s.bytes_per_pixel;
  const uint64_t stride = surface_stride(s), row_bytes = uint64_t{columns} * bpp;
  if (linear_stride < row_bytes || linear.size() < (rows - 1) * linear_stride + row_bytes || tiled.size() < stride * u.rows) [[unlikely]] return false;
  for (uint32_t y = 0; y < rows; ++y) {
    const ConstByteView row = linear.subview(uint64_t{y} * linear_stride, row_bytes);
    for (uint32_t x = 0; x < columns; ++x) (void)tiled.subview(tiled_offset(x, y, stride, bpp), bpp).copy_from(row.subview(uint64_t{x} * bpp, bpp));
  }
  return true;
}

bool untile_rows(const SurfaceShape& s, ConstByteView tiled, ByteView linear, uint64_t linear_stride) {
  if (s.layout != Layout::Tiled || s.width == 0 || s.height == 0 || s.width > kMaxSide || s.height > kMaxSide || !bpp_valid(s.bytes_per_pixel) ||
      linear_stride > kFourGiB) [[unlikely]]
    return false;
  const Units u = units_of(s.width, s.height, s.layout, s.compressed, true);
  const uint32_t columns = s.compressed ? (s.width + 3) / 4 : s.width, rows = s.compressed ? (s.height + 3) / 4 : s.height;
  const uint32_t bpp = s.bytes_per_pixel;
  const uint64_t stride = surface_stride(s), row_bytes = uint64_t{columns} * bpp;
  if (linear_stride < row_bytes || linear.size() < (rows - 1) * linear_stride + row_bytes || tiled.size() < stride * u.rows) [[unlikely]] return false;
  for (uint32_t y = 0; y < rows; ++y) {
    ByteView row = linear.subview(uint64_t{y} * linear_stride, row_bytes);
    for (uint32_t x = 0; x < columns; ++x) (void)row.subview(uint64_t{x} * bpp, bpp).copy_from(tiled.subview(tiled_offset(x, y, stride, bpp), bpp));
  }
  return true;
}

bool import_acceptable(const SurfaceShape& s, uint64_t stride, uint64_t offset) {
  if ((offset & (kLevelAlignment - 1)) != 0 || s.width == 0 || s.height == 0 || !bpp_valid(s.bytes_per_pixel)) [[unlikely]] return false;
  const uint64_t minimum = surface_stride(s);
  if (s.layout == Layout::Tiled) return stride == minimum;
  return stride >= minimum && (stride & 7) == 0;
}

}  // namespace hardware::mali_utgard
