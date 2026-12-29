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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"

namespace hardware::adreno_a8xx {

const char* layout_status_name(LayoutStatus status) {
  switch (status) {
    case LayoutStatus::Ok: return "ok";
    case LayoutStatus::BadArgument: return "bad argument";
    case LayoutStatus::TooLarge: return "too large";
    case LayoutStatus::NoFit: return "does not fit GMEM";
  }
  return "?";
}

namespace {

constexpr uint64_t align_up64(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }
constexpr uint32_t minify(uint32_t v, uint32_t level) { return (v >> level) == 0 ? 1u : v >> level; }
constexpr uint32_t ceil_div(uint32_t a, uint32_t b) { return a / b + (a % b != 0 ? 1u : 0u); }

uint32_t level_limit(uint32_t width, uint32_t height) {
  const uint32_t m = width > height ? width : height;
  return 32 - static_cast<uint32_t>(__builtin_clz(m));   // floor(log2(m)) + 1; m >= 1
}

}  // namespace

LayoutStatus surface_layout(const SurfaceInput& in, SurfaceLayout* out) {
  if (!out || in.width == 0 || in.height == 0 || in.levels == 0 || in.levels > kMaxSurfaceLevels) [[unlikely]] return LayoutStatus::BadArgument;
  const uint32_t cpp = in.bytes_per_pixel;
  if (cpp == 0 || cpp > 16 || (cpp & (cpp - 1)) != 0) [[unlikely]] return LayoutStatus::BadArgument;
  if (in.levels > level_limit(in.width, in.height) || (in.depth_stencil && in.levels != 1)) [[unlikely]] return LayoutStatus::BadArgument;
  SurfaceLayout l;
  l.cpp = cpp;
  l.cpp_shift = static_cast<uint32_t>(__builtin_ctz(cpp));
  l.levels = in.levels;
  uint32_t height_align = 1;
  if (in.depth_stencil) {
    // 9.4 tiled: pitchalign = cpp_shift, except 1 for cpp 1 and 2 for cpp 2; 16 rows (32 for one byte per pixel); base 4096. One level, whose
    // height in 256-byte blocks (4 rows for cpp 4, 8 for cpp 1) is a multiple of 4 already.
    l.tile_mode = static_cast<uint8_t>(hw::a6xx_tile_mode::kTile6_3);
    l.pitchalign = cpp == 1 ? 1 : cpp == 2 ? 2 : l.cpp_shift;
    height_align = cpp == 1 ? 32 : 16;
    l.base_align = kTiledBaseAlign;
  } else {
    l.tile_mode = static_cast<uint8_t>(hw::a6xx_tile_mode::kTile6Linear);
    l.pitchalign = l.cpp_shift;
    l.base_align = kLinearBaseAlign;
  }
  const uint64_t pitch_align = uint64_t{1} << l.pitch_align_log2();
  const uint64_t pitch0 = align_up64(uint64_t{in.width} * cpp, pitch_align);
  if (pitch0 > 0xffffffffu) [[unlikely]] return LayoutStatus::TooLarge;
  uint64_t offset = 0;
  for (uint32_t level = 0; level < in.levels; ++level) {
    SurfaceLevel& s = l.level[level];
    s.width = minify(in.width, level);
    s.height = minify(in.height, level);
    s.pitch = static_cast<uint32_t>(align_up64(minify(static_cast<uint32_t>(pitch0), level), pitch_align));
    s.rows = static_cast<uint32_t>(align_up64(s.height, height_align));
    s.size = uint64_t{s.pitch} * s.rows;
    s.offset = offset;
    if (s.size > UINT64_MAX - offset) [[unlikely]] return LayoutStatus::TooLarge;
    offset += s.size;
  }
  l.size = offset;
  *out = l;
  return LayoutStatus::Ok;
}

bool linear_offset(const SurfaceLayout& layout, uint32_t level, uint32_t x, uint32_t y, uint64_t* offset) {
  if (level >= layout.levels || layout.tile_mode != hw::a6xx_tile_mode::kTile6Linear) [[unlikely]] return false;
  const SurfaceLevel& s = layout.level[level];
  if (x >= s.width || y >= s.height) [[unlikely]] return false;
  *offset = s.offset + uint64_t{y} * s.pitch + uint64_t{x} * layout.cpp;
  return true;
}

uint32_t ccu_fraction_value(CcuFraction fraction) {
  switch (fraction) {
    case CcuFraction::Full: return hw::a6xx_ccu_cache_size::kCcuCacheSizeFull;
    case CcuFraction::ThreeQuarter: return hw::a6xx_ccu_cache_size::kCcuCacheSizeThreeQuarter;
    case CcuFraction::Eighth: return hw::a6xx_ccu_cache_size::kCcuCacheSizeEighth;
  }
  return hw::a6xx_ccu_cache_size::kCcuCacheSizeFull;
}

LayoutStatus gmem_cache_layout(const UserDevice& device, uint32_t gmem_bytes, bool gmem, GmemCacheLayout* out) {
  if (!out || device.ccus == 0 || gmem_bytes == 0) [[unlikely]] return LayoutStatus::BadArgument;
  const FamilyProperties& family = family_properties(device.family);
  const VpcCacheSizes vpc = vpc_cache_sizes(device.vpc);
  const CcuCache color = gmem ? family.gmem_color : family.sysmem_color;
  const CcuCache depth = gmem ? family.gmem_depth : family.sysmem_depth;
  GmemCacheLayout l;
  l.bv_pos_size = (gmem ? vpc.gmem_bv_position : vpc.sysmem_bv_position) * 1024;
  l.attr_size = (gmem ? vpc.gmem_attribute : vpc.sysmem_attribute) * 1024;
  l.pos_size = (gmem ? vpc.gmem_position : vpc.sysmem_position) * 1024;
  l.color_bytes = color.kib * 1024 * device.ccus;
  l.depth_bytes = depth.kib * 1024 * device.ccus;
  l.color_fraction = ccu_fraction_value(color.fraction);
  l.depth_fraction = ccu_fraction_value(depth.fraction);
  // From the top down; every step must stay inside GMEM.
  uint64_t offset = gmem_bytes;
  const auto take = [&](uint64_t bytes, uint32_t* place) {
    if (bytes > offset) return false;
    offset -= bytes;
    *place = static_cast<uint32_t>(offset);
    return true;
  };
  const uint64_t n = device.ccus;
  if (!take(n * l.bv_pos_size, &l.bv_pos_offset) || !take(n * l.attr_size, &l.attr_offset) || !take(n * l.pos_size, &l.pos_offset) ||
      !take(l.color_bytes, &l.color_offset) || !take(l.depth_bytes, &l.depth_offset)) [[unlikely]]
    return LayoutStatus::NoFit;
  l.free_bytes = static_cast<uint32_t>(offset);
  *out = l;
  return LayoutStatus::Ok;
}

bool rb_ccu_cache_cntl(const GmemCacheLayout& l, uint32_t* value) {
  using namespace reg::gpu;
  const uint32_t color = l.color_offset >> 12, depth = l.depth_offset >> 12;
  if (((l.color_offset | l.depth_offset) & 0xfff) != 0 || color > kRbCcuCacheCntl_ColorOffset.take(0xffffffffu) || depth > kRbCcuCacheCntl_DepthOffset.take(0xffffffffu) ||
      l.color_fraction > 3 || l.depth_fraction > 3) [[unlikely]]
    return false;
  *value = kRbCcuCacheCntl_ColorOffset.place(color) | kRbCcuCacheCntl_ColorCacheSize.place(l.color_fraction) |
           kRbCcuCacheCntl_DepthOffset.place(depth) | kRbCcuCacheCntl_DepthCacheSize.place(l.depth_fraction);
  return true;
}

namespace {

// Step 2 of 11.3 for (nx, ny): false when a bin is above the tile maxima; `fits` says whether the buffers fit the usable GMEM.
bool try_layout(const UserDevice& d, const GmemInput& in, uint32_t nx, uint32_t ny, GmemLayout* g, bool* fits) {
  const uint64_t bin_w = align_up64(ceil_div(in.width, nx), d.tile_align_w), bin_h = align_up64(ceil_div(in.height, ny), d.tile_align_h);
  if (bin_w > d.max_tile_width || bin_h > kCommon.max_tile_height) return false;
  GmemLayout l;
  l.bin_w = static_cast<uint32_t>(bin_w);
  l.bin_h = static_cast<uint32_t>(bin_h);
  l.nbins_x = ceil_div(in.width, l.bin_w);
  l.nbins_y = ceil_div(in.height, l.bin_h);
  l.page_align = uint32_t{d.ccus} * 4096;
  uint64_t end = 0;
  for (uint32_t i = 0; i < in.buffers; ++i) {
    end = align_up64(end, l.page_align);
    l.base[i] = end <= 0xffffffffu ? static_cast<uint32_t>(end) : 0xffffffffu;
    end += uint64_t{in.buffer_cpp[i]} * bin_w * bin_h;
  }
  *fits = end <= in.usable_bytes;
  l.end = end <= 0xffffffffu ? static_cast<uint32_t>(end) : 0xffffffffu;
  *g = l;
  return true;
}

}  // namespace

LayoutStatus gmem_layout(const UserDevice& d, const GmemInput& in, GmemLayout* out) {
  if (!out || in.width == 0 || in.height == 0 || in.buffers == 0 || in.buffers > kMaxGmemBuffers || d.tile_align_w == 0 || d.tile_align_h == 0 ||
      d.ccus == 0) [[unlikely]]
    return LayoutStatus::BadArgument;
  for (uint32_t i = 0; i < in.buffers; ++i)
    if (in.buffer_cpp[i] == 0 || in.buffer_cpp[i] > 64) [[unlikely]] return LayoutStatus::BadArgument;
  // Step 1.
  uint32_t nx = 1, ny = 1;
  while (align_up64(ceil_div(in.width, nx), d.tile_align_w) > d.max_tile_width) ++nx;
  while (align_up64(ceil_div(in.height, ny), d.tile_align_h) > kCommon.max_tile_height) ++ny;
  // Step 2: more bins until the buffers fit.
  GmemLayout g;
  bool fits = false;
  for (;;) {
    if (!try_layout(d, in, nx, ny, &g, &fits)) [[unlikely]] return LayoutStatus::NoFit;
    if (fits) break;
    // A dimension whose bins are already one alignment unit wide cannot be split further.
    const bool x_more = g.bin_w > d.tile_align_w, y_more = g.bin_h > d.tile_align_h;
    if (!x_more && !y_more) [[unlikely]] return LayoutStatus::NoFit;
    if ((ny > nx && x_more) || !y_more) ++nx;
    else ++ny;
  }
  nx = g.nbins_x;
  ny = g.nbins_y;
  // Step 3: the two neighbours, when they give fewer bins and fit.
  const uint32_t candidates[2][2] = {{nx - 1, ny + 1}, {nx + 1, ny - 1}};
  for (const auto& c : candidates) {
    if (c[0] == 0 || c[1] == 0) continue;
    GmemLayout alt;
    bool alt_fits = false;
    if (try_layout(d, in, c[0], c[1], &alt, &alt_fits) && alt_fits && alt.bins() < g.bins()) g = alt;
  }
  *out = g;
  return LayoutStatus::Ok;
}

}  // namespace hardware::adreno_a8xx
