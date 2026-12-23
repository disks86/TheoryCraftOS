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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Surface.hpp"

namespace hardware::intel_gen4 {

namespace {

constexpr uint32_t kMax2d = 8192, kMax3d = 2048, kMaxLayers = 512;
constexpr uint32_t kHorizontalAlign = 4, kVerticalAlign = 2;
constexpr uint32_t kQPitchExtraRows = 11 * kVerticalAlign;
constexpr uint64_t k4G = uint64_t{1} << 32;

constexpr uint32_t align_up(uint32_t value, uint32_t alignment) { return (value + alignment - 1) / alignment * alignment; }
constexpr uint32_t minify(uint32_t size, uint32_t level) { return (size >> level) != 0 ? (size >> level) : 1u; }
constexpr bool block_ok(uint32_t b) { return b == 1 || b == 2 || b == 4 || b == 8; }
uint32_t chain_length(uint32_t a, uint32_t b, uint32_t c) {
  uint32_t m = a > b ? a : b;
  m = m > c ? m : c;
  return 32u - static_cast<uint32_t>(__builtin_clz(m));   // levels down to 1 x 1 (m >= 1)
}

}  // namespace

TileShape tile_shape(Tiling tiling) {
  switch (tiling) {
    case Tiling::X: return {512, 8};
    case Tiling::Y: return {128, 32};
    case Tiling::Linear: break;
  }
  return {0, 1};
}

bool fence_pitch_ok(uint32_t pitch) { return pitch != 0 && pitch % kFencePitchUnit == 0 && pitch <= kFencePitchMax; }

Tiling preferred_tiling(SurfaceUse use) { return use == SurfaceUse::Depth ? Tiling::Y : Tiling::X; }

MemStatus check_tiling(SurfaceUse use, Tiling tiling, uint32_t pitch, uint32_t bytes_per_pixel) {
  if (pitch == 0) [[unlikely]] return MemStatus::BadArgument;
  const TileShape tile = tile_shape(tiling);
  if (tile.width_bytes != 0 && pitch % tile.width_bytes != 0) [[unlikely]] return MemStatus::BadArgument;
  switch (use) {
    case SurfaceUse::Depth:
      if (tiling != Tiling::Y) [[unlikely]] return MemStatus::Unsupported;   // linear depth does not work on the 965
      break;
    case SurfaceUse::ScanOut:
      if (tiling == Tiling::Y) [[unlikely]] return MemStatus::Unsupported;
      break;
    case SurfaceUse::RenderTarget:
      if (tiling == Tiling::Y && bytes_per_pixel >= 16) [[unlikely]] return MemStatus::Unsupported;
      break;
    case SurfaceUse::Texture: break;
  }
  return MemStatus::Ok;
}

MemStatus layout_surface(Group group, const SurfaceDesc& d, SurfaceLayout* out) {
  *out = SurfaceLayout{};
  if (d.width == 0 || d.height == 0 || d.depth == 0 || d.levels == 0 || d.bytes_per_block == 0 || d.bytes_per_block > 16)
      [[unlikely]]
    return MemStatus::BadArgument;
  if (!block_ok(d.block_width) || !block_ok(d.block_height)) [[unlikely]] return MemStatus::BadArgument;
  const bool volume = d.kind == SurfaceKind::Surface3D;
  const bool cube = d.kind == SurfaceKind::Cube;
  const uint32_t height = d.kind == SurfaceKind::Surface1D ? 1u : d.height;
  if (d.kind == SurfaceKind::Surface1D && d.height != 1) [[unlikely]] return MemStatus::BadArgument;
  if (cube && (d.width != d.height || d.depth != 1)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t limit = volume ? kMax3d : kMax2d;
  if (d.width > limit || height > limit || (volume && d.depth > kMax3d)) [[unlikely]] return MemStatus::BadArgument;
  if (!volume && !cube && d.depth > kMaxLayers) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t chain = chain_length(d.width, height, volume ? d.depth : 1u);
  if (d.levels > chain || d.levels > SurfaceLayout::kMaxLevels) [[unlikely]] return MemStatus::BadArgument;

  SurfaceLayout& s = *out;
  s.levels = d.levels;
  s.block_width = d.block_width;
  s.block_height = d.block_height;
  s.bytes_per_block = d.bytes_per_block;
  const uint32_t halign = d.block_width > 1 ? d.block_width : kHorizontalAlign;
  const uint32_t valign = d.block_height > 1 ? d.block_height : kVerticalAlign;
  // Cube maps: the 2D array layout with 6 slices on Ironlake, the 3D layout with 6 slices at every level on 965 and G4X.
  s.three_d = volume || (cube && group != Group::Ironlake);
  for (uint32_t l = 0; l < d.levels; ++l) {
    LevelPlace& p = s.level[l];
    p.width = align_up(minify(d.width, l), halign);
    p.height = align_up(minify(height, l), valign);
    p.slices = volume ? minify(d.depth, l) : (cube ? 6u : d.depth);
  }
  if (s.three_d) {
    uint64_t y = 0, width = 0;
    for (uint32_t l = 0; l < d.levels; ++l) {
      LevelPlace& p = s.level[l];
      const uint32_t across = l < 31 ? (uint32_t{1} << l) : 0xFFFFFFFFu;
      const uint32_t columns = p.slices < across ? p.slices : across;
      const uint32_t rows = (p.slices + across - 1) / across;
      p.x = 0;
      p.y = static_cast<uint32_t>(y);
      const uint64_t w = uint64_t{p.width} * columns;
      width = w > width ? w : width;
      y += uint64_t{p.height} * rows;
    }
    if (y >= k4G || width >= k4G) [[unlikely]] return MemStatus::BadArgument;
    s.slices = s.level[0].slices;
    s.total_width = static_cast<uint32_t>(width);
    s.total_height = static_cast<uint32_t>(y);
    return MemStatus::Ok;
  }
  // 2D layout.
  const uint32_t h0 = s.level[0].height;
  const uint32_t h1 = align_up(minify(height, 1), valign);   // QPitch uses level 1's height whether or not the level exists
  uint32_t width = s.level[0].width;
  uint32_t right_column = 0;
  for (uint32_t l = 1; l < d.levels; ++l) {
    LevelPlace& p = s.level[l];
    if (l == 1) {
      p.x = 0;
      p.y = h0;
    } else if (l == 2) {
      p.x = s.level[1].width;
      p.y = h0;
    } else {
      p.x = s.level[1].width;
      p.y = s.level[l - 1].y + s.level[l - 1].height;
    }
    if (l >= 2) right_column += p.height;
  }
  if (d.levels > 2 && s.level[1].width + s.level[2].width > width) width = s.level[1].width + s.level[2].width;
  uint32_t slice_height = h0;
  if (d.levels > 1) slice_height = h0 + s.level[1].height;
  if (h0 + right_column > slice_height) slice_height = h0 + right_column;
  s.slice_width = width;
  s.slice_height = slice_height;
  s.slices = s.level[0].slices;
  s.qpitch = align_up(h0 + h1 + kQPitchExtraRows, d.block_height);
  const uint64_t total = uint64_t{s.qpitch} * (s.slices - 1) + slice_height;
  if (total >= k4G) [[unlikely]] return MemStatus::BadArgument;
  s.total_width = width;
  s.total_height = static_cast<uint32_t>(total);
  return MemStatus::Ok;
}

MemStatus slice_position(const SurfaceLayout& s, uint32_t level, uint32_t slice, uint32_t* x, uint32_t* y) {
  *x = *y = 0;
  if (level >= s.levels) [[unlikely]] return MemStatus::BadArgument;
  const LevelPlace& p = s.level[level];
  if (slice >= p.slices) [[unlikely]] return MemStatus::BadArgument;
  if (s.three_d) {
    const uint32_t across = level < 31 ? (uint32_t{1} << level) : 0xFFFFFFFFu;
    *x = p.width * (slice % across);
    *y = p.y + p.height * (slice / across);
    return MemStatus::Ok;
  }
  *x = p.x;
  *y = p.y + s.qpitch * slice;   // fits: total_height was checked against 32 bits
  return MemStatus::Ok;
}

MemStatus surface_size(const SurfaceLayout& s, Tiling tiling, uint32_t* pitch, uint64_t* bytes) {
  *pitch = 0;
  *bytes = 0;
  if (s.levels == 0) [[unlikely]] return MemStatus::BadArgument;
  const TileShape tile = tile_shape(tiling);
  const uint64_t row_bytes = uint64_t{(s.total_width + s.block_width - 1) / s.block_width} * s.bytes_per_block;
  const uint64_t pitch_alignment = tile.width_bytes != 0 ? tile.width_bytes : 4u;
  const uint64_t p = (row_bytes + pitch_alignment - 1) / pitch_alignment * pitch_alignment;
  const uint64_t rows = (s.total_height + s.block_height - 1) / s.block_height;
  const uint64_t rows_aligned = (rows + tile.rows - 1) / tile.rows * tile.rows;
  if (p >= k4G || rows_aligned >= k4G) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t total = p * rows_aligned;
  if (total > k4G) [[unlikely]] return MemStatus::BadArgument;
  *pitch = static_cast<uint32_t>(p);
  *bytes = total;
  return MemStatus::Ok;
}

MemStatus texel_offset(const SurfaceLayout& s, Tiling tiling, uint32_t pitch, uint32_t x, uint32_t y, uint64_t* offset) {
  *offset = 0;
  if (x % s.block_width != 0 || y % s.block_height != 0 || pitch == 0) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t xb = uint64_t{x / s.block_width} * s.bytes_per_block;
  const uint64_t row = y / s.block_height;
  if (xb >= pitch) [[unlikely]] return MemStatus::BadArgument;
  const TileShape tile = tile_shape(tiling);
  if (tile.width_bytes == 0) {
    *offset = row * pitch + xb;
    return MemStatus::Ok;
  }
  if (pitch % tile.width_bytes != 0) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t tiles_per_row = pitch / tile.width_bytes;
  const uint64_t tile_index = (row / tile.rows) * tiles_per_row + xb / tile.width_bytes;
  const uint64_t in_x = xb % tile.width_bytes, in_y = row % tile.rows;
  uint64_t inside;
  if (tiling == Tiling::X) inside = in_y * tile.width_bytes + in_x;
  else inside = (in_x / 16) * (16 * tile.rows) + in_y * 16 + (in_x % 16);   // Y: 16-byte columns, top to bottom, left to right
  *offset = tile_index * 4096 + inside;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen4
