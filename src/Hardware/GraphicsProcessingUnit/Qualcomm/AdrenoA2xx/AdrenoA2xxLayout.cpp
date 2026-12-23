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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxLayout.hpp"

namespace hardware::adreno_a2xx {

namespace {

constexpr uint64_t kMaxSurfaceBytes = 0xFFFFFFFFull;

constexpr uint64_t align64(uint64_t value, uint64_t alignment) { return (value + alignment - 1) / alignment * alignment; }
constexpr uint32_t max1(uint32_t value) { return value > 1 ? value : 1u; }
constexpr uint32_t ceil_div(uint32_t value, uint32_t divisor) { return value / divisor + (value % divisor != 0); }

bool block_bytes_ok(uint32_t bytes) { return bytes == 1 || bytes == 2 || bytes == 4 || bytes == 8 || bytes == 12 || bytes == 16; }
bool block_dim_ok(uint32_t dim) { return dim == 1 || dim == 4; }

uint32_t largest(uint32_t a, uint32_t b) { return a > b ? a : b; }

LayoutError check(const SurfaceDesc& d) {
  if (!block_bytes_ok(d.block_bytes) || !block_dim_ok(d.block_width) || !block_dim_ok(d.block_height)) [[unlikely]] return LayoutError::BadFormat;
  if (d.width == 0 || d.height == 0 || d.depth == 0 || d.array_size == 0) [[unlikely]] return LayoutError::BadSize;
  switch (d.kind) {
    case SurfaceKind::Texture1d:
      if (d.width > kMaxTextureWidth1d || d.height != 1 || d.depth != 1 || d.array_size != 1) [[unlikely]] return LayoutError::BadSize;
      break;
    case SurfaceKind::Texture2d:
      // SQ_TEX_2 DEPTH [31:26] holds layers - 1 for an array.
      if (d.width > kMaxTextureWidth2d || d.height > kMaxTextureWidth2d || d.depth != 1 || d.array_size > 64) [[unlikely]] return LayoutError::BadSize;
      break;
    case SurfaceKind::Cube:
      if (d.width > kMaxTextureWidth2d || d.width != d.height || d.depth != 1 || d.array_size != 6) [[unlikely]] return LayoutError::BadSize;
      break;
    case SurfaceKind::Texture3d:
      if (d.width > kMaxTextureWidth3d || d.height > kMaxTextureWidth3d || d.depth > kMaxTextureDepth3d || d.array_size != 1) [[unlikely]]
        return LayoutError::BadSize;
      break;
  }
  const uint32_t biggest = largest(largest(d.width, d.height), d.kind == SurfaceKind::Texture3d ? d.depth : 1u);
  const uint32_t possible = 32 - static_cast<uint32_t>(__builtin_clz(biggest));   // floor(log2) + 1
  if (d.levels == 0 || d.levels > kMaxMipLevels || d.levels > possible) [[unlikely]] return LayoutError::BadLevels;
  return LayoutError::None;
}

}  // namespace

const char* layout_error_name(LayoutError error) {
  switch (error) {
    case LayoutError::None: return "ok";
    case LayoutError::BadSize: return "size outside the texture fields";
    case LayoutError::BadFormat: return "block size not an A2xx format";
    case LayoutError::BadLevels: return "mip level count";
    case LayoutError::TooLarge: return "larger than the GPU address space";
  }
  return "?";
}

LayoutError surface_layout(const SurfaceDesc& desc, SurfaceLayout& out) {
  out = SurfaceLayout();
  const LayoutError error = check(desc);
  if (error != LayoutError::None) [[unlikely]] return error;
  const uint32_t cpp = desc.block_bytes;
  const uint32_t width_blocks = ceil_div(desc.width, desc.block_width);
  const uint32_t height_blocks = ceil_div(desc.height, desc.block_height);
  const uint64_t pitch_align = uint64_t{kSurfaceAlignBlocks} * cpp;
  const uint64_t pitch0 = align64(uint64_t{width_blocks} * cpp, pitch_align);   // at most 2^24 x 16 + 512: fits
  if (pitch0 > (1ull << 30)) [[unlikely]] return LayoutError::TooLarge;
  out.layers = desc.array_size;
  out.block_bytes = cpp;
  out.block_width = desc.block_width;
  uint64_t offset = 0;
  for (uint32_t n = 0; n < desc.levels; ++n) {
    LevelLayout& level = out.level[n];
    level.width_blocks = max1(width_blocks >> n);
    level.height_blocks = max1(height_blocks >> n);
    level.depth = desc.kind == SurfaceKind::Texture3d ? max1(desc.depth >> n) : 1u;
    uint64_t pitch = pitch0;
    uint32_t rows = align_up(level.height_blocks, kSurfaceAlignBlocks);
    if (n > 0) {
      pitch = next_power_of_two(static_cast<uint32_t>(align64(max1(static_cast<uint32_t>(pitch0 >> n)), pitch_align)));
      rows = next_power_of_two(rows);
    }
    const uint64_t slice = align64(pitch * rows, kLevelAlignBytes);
    const uint64_t level_bytes = slice * level.depth * out.layers;
    if (pitch == 0 || slice > kMaxSurfaceBytes || level_bytes > kMaxSurfaceBytes - offset) [[unlikely]] {
      out = SurfaceLayout();
      return LayoutError::TooLarge;
    }
    level.pitch_bytes = static_cast<uint32_t>(pitch);
    level.rows = rows;
    level.slice_bytes = static_cast<uint32_t>(slice);
    level.offset = static_cast<uint32_t>(offset);
    offset += level_bytes;
  }
  out.levels = desc.levels;
  out.total_bytes = static_cast<uint32_t>(offset);
  return LayoutError::None;
}

uint32_t SurfaceLayout::texture_pitch_field() const { return resolve_pitch_field(0); }

uint32_t SurfaceLayout::resolve_pitch_field(uint32_t level_index) const {
  if (level_index >= levels || block_bytes == 0) [[unlikely]] return 0;
  const uint32_t pixels = level[level_index].pitch_bytes / block_bytes * block_width;
  return pixels / 32;
}

Optional<uint32_t> SurfaceLayout::offset_of(uint32_t level_index, uint32_t layer, uint32_t slice) const {
  if (level_index >= levels) [[unlikely]] return {};
  const LevelLayout& l = level[level_index];
  if (layer >= layers || slice >= l.depth) [[unlikely]] return {};
  // Layers hold depth 1 and 3D surfaces one layer, so (layer + slice) numbers the slice within the level.
  return l.offset + (layer + slice) * l.slice_bytes;
}

// --- Tiled addresses ---

namespace {
// Assembles the byte offset from the macro-tile part t and the bank and pipe bits (9).
constexpr uint64_t assemble(uint64_t t, uint32_t y, uint32_t pipe, uint32_t bank) {
  return (t & 0xF) | ((t >> 4) & 1) << 5 | ((t >> 5) & 7) << 8 | (t >> 8) << 12 | uint64_t{y & 1} << 4 | uint64_t{pipe} << 6 | uint64_t{bank} << 11;
}
uint32_t log2_block(uint32_t block_bytes) { return block_bytes ? static_cast<uint32_t>(__builtin_ctz(block_bytes)) : 0; }
}  // namespace

uint64_t tiled_offset_2d(uint32_t x, uint32_t y, uint32_t pitch_blocks, uint32_t block_bytes) {
  const uint32_t b = log2_block(block_bytes);
  const uint64_t outer = ((uint64_t{y >> 5} * (pitch_blocks >> 5)) + (x >> 5)) << 6;
  const uint64_t inner = uint64_t{((y >> 1) & 7) << 3 | (x & 7)};
  const uint64_t t = (outer | inner) << b;
  const uint32_t bank = (y >> 4) & 1;
  const uint32_t pipe = ((x >> 3) & 3) ^ (((y >> 3) & 1) << 1);
  return assemble(t, y, pipe, bank);
}

uint64_t tiled_offset_3d(uint32_t x, uint32_t y, uint32_t z, uint32_t pitch_blocks, uint32_t height_blocks, uint32_t block_bytes) {
  const uint32_t b = log2_block(block_bytes);
  const uint64_t outer = ((uint64_t{z >> 2} * (height_blocks >> 4) + (y >> 4)) * (pitch_blocks >> 5) + (x >> 5)) << 7;
  const uint64_t inner = uint64_t{(z & 3) << 5 | ((y >> 1) & 3) << 3 | (x & 7)};
  const uint64_t t = (outer | inner) << b;
  const uint32_t bank = ((y >> 3) ^ (z >> 2)) & 1;
  const uint32_t pipe = ((x >> 3) & 3) ^ (bank << 1);
  return assemble(t, y, pipe, bank);
}

Optional<uint64_t> tiled_surface_bytes(uint32_t width_blocks, uint32_t height_blocks, uint32_t depth, uint32_t block_bytes, bool three_d) {
  if (block_bytes == 0 || block_bytes > 16 || (block_bytes & (block_bytes - 1)) != 0 || width_blocks == 0 || height_blocks == 0 || depth == 0)
      [[unlikely]]
    return {};
  const uint64_t w = align64(width_blocks, 32), h = align64(height_blocks, 32);
  const uint64_t d = three_d ? align64(depth, 4) : depth;
  const uint64_t bytes = w * h * d * block_bytes;
  if (bytes > kMaxSurfaceBytes) [[unlikely]] return {};
  return bytes;
}

// --- GMEM ---

GmemTile gmem_tile_layout(uint32_t color_bytes, uint32_t depth_bytes, uint32_t bin_w, uint32_t bin_h, bool a20x_fast_clear) {
  GmemTile tile;
  const uint64_t pixels = uint64_t{bin_w} * bin_h;
  const uint64_t color = pixels * color_bytes;
  uint64_t end = color;
  if (depth_bytes != 0) {
    const uint64_t base = align64(color, gmem_alignment(a20x_fast_clear));
    end = base + pixels * depth_bytes;
    tile.depth_base = base > kMaxSurfaceBytes ? 0xFFFFFFFFu : static_cast<uint32_t>(base);
  }
  tile.bytes = end > kMaxSurfaceBytes ? 0xFFFFFFFFu : static_cast<uint32_t>(end);
  return tile;
}

namespace {
struct BinSearch {
  uint32_t width, height, color_bytes, depth_bytes, gmem_bytes;
  bool fast_clear;
  uint32_t bin_w(uint32_t nx) const { return align_up(ceil_div(width, nx), kBinAlign); }
  uint32_t bin_h(uint32_t ny) const { return align_up(ceil_div(height, ny), kBinAlign); }
  bool fits(uint32_t nx, uint32_t ny) const {
    return gmem_tile_layout(color_bytes, depth_bytes, bin_w(nx), bin_h(ny), fast_clear).bytes <= gmem_bytes;
  }
};
}  // namespace

BinError plan_bins(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color_bytes, uint32_t depth_bytes, bool a20x_fast_clear,
                   uint32_t gmem_bytes, BinPlan& out) {
  out = BinPlan();
  if (width == 0 || height == 0) [[unlikely]] return BinError::EmptyArea;
  out.origin_x = x & ~(kBinAlign - 1);
  out.origin_y = y & ~(kBinAlign - 1);
  // The area may not reach past the 15-bit window coordinates (PA_SC_WINDOW_SCISSOR X [14:0]).
  if (width > 0x8000 - (x - out.origin_x) || height > 0x8000 - (y - out.origin_y)) [[unlikely]] return BinError::EmptyArea;
  out.width = width + (x - out.origin_x);
  out.height = height + (y - out.origin_y);
  const BinSearch s{out.width, out.height, color_bytes, depth_bytes, gmem_bytes, a20x_fast_clear};
  uint32_t nx = 1, ny = 1;
  while (s.bin_w(nx) > kMaxBinWidth) ++nx;
  while (!s.fits(nx, ny)) {
    if (s.bin_w(nx) == kBinAlign && s.bin_h(ny) == kBinAlign) [[unlikely]] return BinError::DoesNotFit;   // not even one 32 x 32 tile fits
    if (ny > nx) ++nx;
    else ++ny;
  }
  const uint64_t tiles = uint64_t{nx} * ny;
  if (nx > 1 && uint64_t{nx - 1} * (ny + 1) < tiles && s.bin_w(nx - 1) <= kMaxBinWidth && s.fits(nx - 1, ny + 1)) {
    --nx;
    ++ny;
  } else if (ny > 1 && uint64_t{nx + 1} * (ny - 1) < tiles && s.fits(nx + 1, ny - 1)) {
    ++nx;
    --ny;
  }
  out.bin_w = s.bin_w(nx);
  out.bin_h = s.bin_h(ny);
  out.nx = ceil_div(out.width, out.bin_w);
  out.ny = ceil_div(out.height, out.bin_h);
  out.gmem = gmem_tile_layout(color_bytes, depth_bytes, out.bin_w, out.bin_h, a20x_fast_clear);
  return BinError::None;
}

Optional<Tile> tile(const BinPlan& plan, uint32_t index) {
  if (plan.nx == 0 || index >= plan.tiles()) [[unlikely]] return {};
  Tile t;
  t.row = index / plan.nx;
  const uint32_t step = index % plan.nx;
  t.column = (t.row & 1) == 0 ? plan.nx - 1 - step : step;
  const uint32_t dx = t.column * plan.bin_w, dy = t.row * plan.bin_h;
  t.x = plan.origin_x + dx;
  t.y = plan.origin_y + dy;
  t.w = plan.width - dx < plan.bin_w ? plan.width - dx : plan.bin_w;
  t.h = plan.height - dy < plan.bin_h ? plan.height - dy : plan.bin_h;
  return t;
}

}  // namespace hardware::adreno_a2xx
