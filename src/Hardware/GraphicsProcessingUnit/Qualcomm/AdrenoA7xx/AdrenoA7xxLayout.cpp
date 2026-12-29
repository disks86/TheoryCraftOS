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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxFormat.hpp"

namespace hardware::adreno_a7xx {

namespace {

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) / alignment * alignment; }
constexpr uint32_t ceil_div(uint32_t a, uint32_t b) { return (a + b - 1) / b; }
constexpr bool is_power_of_two(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }
// log2 of the next power of two (cpp_shift of 9.4).
constexpr uint32_t log2_ceil(uint32_t v) { return v <= 1 ? 0 : 32 - static_cast<uint32_t>(__builtin_clz(v - 1)); }
constexpr uint32_t minify(uint32_t v, uint32_t level) {
  const uint32_t m = level >= 32 ? 0 : v >> level;
  return m ? m : 1;
}

}  // namespace

const char* layout_status_name(LayoutStatus status) {
  switch (status) {
    case LayoutStatus::Ok: return "ok";
    case LayoutStatus::BadArgument: return "bad argument";
    case LayoutStatus::TooLarge: return "too large";
    case LayoutStatus::NoFit: return "no bin size fits GMEM";
    case LayoutStatus::NoUbwc: return "the surface cannot be compressed";
  }
  return "?";
}

bool tile_block(uint32_t cpp, bool r8g8, uint32_t* width, uint32_t* height) {
  // The 256-byte blocks of 9.4.
  uint32_t w = 0, h = 0;
  switch (cpp) {
    case 1: w = 32, h = 8; break;
    case 2: w = r8g8 ? 16 : 32, h = r8g8 ? 8 : 4; break;
    case 4: w = 16, h = 4; break;
    case 8: w = 8, h = 4; break;
    case 16: w = 4, h = 4; break;
    case 32: w = 4, h = 2; break;
    case 64: w = 2, h = 2; break;
    default: return false;
  }
  *width = w;
  *height = h;
  return true;
}

LayoutStatus surface_layout(const SurfaceInput& input, SurfaceLayout* out) {
  const bool samples_ok = input.samples == 1 || input.samples == 2 || input.samples == 4 || input.samples == 8;
  if (input.width == 0 || input.height == 0 || input.bytes_per_pixel == 0 || input.bytes_per_pixel > 64 || !samples_ok || input.levels == 0 ||
      input.levels > kMaxSurfaceLevels) [[unlikely]]
    return LayoutStatus::BadArgument;
  // Levels below 1 x 1 do not exist.
  const uint32_t largest = input.width > input.height ? input.width : input.height;
  if (input.levels > 32 - static_cast<uint32_t>(__builtin_clz(largest))) [[unlikely]] return LayoutStatus::BadArgument;
  if (input.r8g8 && input.bytes_per_pixel != 2) [[unlikely]] return LayoutStatus::BadArgument;
  if (input.width > 0x4000 || input.height > 0x4000) [[unlikely]] return LayoutStatus::TooLarge;

  SurfaceLayout l;
  l.cpp = input.bytes_per_pixel * input.samples;
  l.cpp_shift = log2_ceil(l.cpp);
  l.samples = input.samples;
  l.levels = input.levels;
  l.r8g8 = input.r8g8;
  // Tiling exists for the block sizes of 9.4 only (power-of-two cpp up to 64); depth/stencil is always tiled, every level.
  const bool can_tile = is_power_of_two(l.cpp) && l.cpp <= 64;
  if (input.depth_stencil && !can_tile) [[unlikely]] return LayoutStatus::BadArgument;
  l.tile_all = input.depth_stencil;
  // An image whose level 0 is narrower than 16 texels is linear throughout, unless it is depth/stencil.
  const bool tiled = input.depth_stencil || (input.tiled && can_tile && input.width >= kLinearFallbackWidth);
  const bool one_byte_class = l.cpp == 1 || input.r8g8;
  if (tiled) {
    l.pitchalign = one_byte_class ? 1 : l.cpp == 2 ? 2 : l.cpp_shift;
    l.base_align = kTiledBaseAlign;
  } else {
    l.pitchalign = l.cpp_shift;
    l.base_align = kLinearBaseAlign;
  }
  const uint64_t pitch_align = uint64_t{1} << (l.pitchalign + 6);
  const uint64_t pitch0 = align_up(uint64_t{input.width} * l.cpp, pitch_align);
  if (pitch0 > 0xffffffffull) [[unlikely]] return LayoutStatus::TooLarge;
  const uint32_t tiled_height_align = one_byte_class ? 32 : 16;

  uint64_t offset = 0;
  for (uint32_t i = 0; i < l.levels; ++i) {
    SurfaceLevel& level = l.level[i];
    level.width = minify(input.width, i);
    level.height = minify(input.height, i);
    level.pitch = static_cast<uint32_t>(align_up(minify(static_cast<uint32_t>(pitch0), i), pitch_align));
    const bool level_tiled = tiled && (l.tile_all || level.width >= kLinearFallbackWidth);
    level.tile_mode = level_tiled ? kTile6_3 : kTile6Linear;
    uint32_t rows = level_tiled ? static_cast<uint32_t>(align_up(level.height, tiled_height_align)) : level.height;
    // The last level's height is aligned to 4 (the 16 x 4 GMEM load/store may over-fetch).
    if (i + 1 == l.levels) rows = static_cast<uint32_t>(align_up(rows, 4));
    level.rows = rows;
    level.size = uint64_t{level.pitch} * rows;
    level.offset = offset;
    offset += level.size;
  }
  l.size = offset;
  *out = l;
  return LayoutStatus::Ok;
}

bool pixel_offset(const SurfaceLayout& layout, const TileSwizzle& swizzle, uint32_t level, uint32_t x, uint32_t y, uint64_t* offset) {
  if (level >= layout.levels) [[unlikely]] return false;
  const SurfaceLevel& l = layout.level[level];
  if (x >= l.width || y >= l.height) [[unlikely]] return false;
  if (l.tile_mode == kTile6Linear) {
    *offset = uint64_t{y} * l.pitch + uint64_t{x} * layout.cpp;
    return true;
  }
  uint32_t bw = 0, bh = 0;
  if (!tile_block(layout.cpp, layout.r8g8, &bw, &bh)) [[unlikely]] return false;
  const uint32_t bx = x / bw, by = y / bh, px = x % bw, py = y % bh;
  // The pixel inside its block: bit 0 x0, 1 y0, 2 x1, 3 y1, 4-6 x2..x4, 7 y2, the bits a smaller block lacks left out.
  const uint32_t xbits = static_cast<uint32_t>(__builtin_ctz(bw)), ybits = static_cast<uint32_t>(__builtin_ctz(bh));
  static constexpr uint8_t kOrder[8] = {0, 1, 0, 1, 0, 0, 0, 1};   // 0: the next x bit, 1: the next y bit
  uint32_t pixel = 0, out_bit = 0, xi = 0, yi = 0;
  for (uint8_t is_y : kOrder) {
    if (is_y) {
      if (yi < ybits) pixel |= ((py >> yi) & 1) << out_bit++;
      ++yi;
    } else {
      if (xi < xbits) pixel |= ((px >> xi) & 1) << out_bit++;
      ++xi;
    }
  }
  const uint64_t macrotile_row_bytes = uint64_t{4} * bw * layout.cpp;
  if (l.pitch % macrotile_row_bytes != 0) [[unlikely]] return false;
  const uint64_t stride = l.pitch / macrotile_row_bytes;   // macrotiles across
  const bool small = layout.cpp < 16;
  const uint32_t channel = small ? (swizzle.eight_channel ? (bx & 6) : (bx & 2)) : 0;
  const uint64_t xterm = (uint64_t{((bx & 1) * 7u) ^ channel} ^ (uint64_t{bx >> 1} << 3)) << 8;
  uint64_t yterm = uint64_t{((by & 1) * 6u) ^ (((by >> 1) & 1) * 3u) ^ (swizzle.eight_channel && small ? (by & 4) : 0)} << 8;
  if (swizzle.highest_bank_bit >= 12) {
    const uint32_t o = (layout.cpp == 1 || layout.r8g8) ? 1 : 0;
    const uint32_t hbb = swizzle.highest_bank_bit;
    auto multiple = [&](uint32_t shift) { return shift >= 64 || (stride & ((uint64_t{1} << shift) - 1)) == 0; };
    uint32_t bank_mask = 0;
    bank_mask |= ((swizzle.levels & 2) != 0 && multiple(hbb - 12 + o)) ? 1u : 0u;
    bank_mask |= ((swizzle.levels & 4) != 0 && multiple(hbb - 11 + o)) ? 2u : 0u;
    bank_mask |= ((swizzle.levels & 1) != 0 && multiple(hbb - 10 + o)) ? 4u : 0u;
    yterm |= uint64_t{by & (bank_mask << 2)} << (hbb - 3);
  }
  const uint64_t block = (xterm ^ yterm) >> 8;
  *offset = block * 256 + uint64_t{by >> 2} * stride * 4096 + uint64_t{pixel} * layout.cpp;
  return true;
}

bool ubwc_block(uint32_t bytes_per_pixel, uint32_t samples, bool r8g8, uint32_t* width, uint32_t* height) {
  uint32_t w = 0, h = 0;
  if (samples > 1) {
    // 9.4 names multisampled blocks only for at most 2 bytes per sample.
    if (bytes_per_pixel == 0 || bytes_per_pixel > 2 || r8g8) [[unlikely]] return false;
    switch (samples) {
      case 2: w = 8, h = 4; break;
      case 4: w = 4, h = 4; break;
      case 8: w = 4, h = 2; break;
      default: return false;
    }
  } else if (r8g8) {
    if (bytes_per_pixel != 2) [[unlikely]] return false;
    w = 16, h = 8;
  } else {
    switch (bytes_per_pixel) {
      case 1: case 2: case 4: w = 16, h = 4; break;
      case 8: w = 8, h = 4; break;
      case 16: w = 4, h = 4; break;
      case 32: w = 4, h = 2; break;
      default: return false;
    }
  }
  *width = w;
  *height = h;
  return true;
}

LayoutStatus ubwc_layout(const UbwcInput& input, UbwcLayout* out) {
  const SurfaceInput& s = input.surface;
  if (input.layers == 0 || input.layers > kMaxUbwcLayers) [[unlikely]] return LayoutStatus::BadArgument;
  // The sizes, levels and samples are checked as for any tiled surface; then whether 9.4 allows compression; then the pixel planes are laid
  // out tiled at every level (tile all, as depth/stencil).
  SurfaceInput pixels_in = s;
  pixels_in.tiled = true;
  pixels_in.depth_stencil = false;
  UbwcLayout l;
  const LayoutStatus checked = surface_layout(pixels_in, &l.pixels);
  if (checked != LayoutStatus::Ok) [[unlikely]] return checked;
  if (s.width < kLinearFallbackWidth || (input.volume && s.levels > 1) || !ubwc_block(s.bytes_per_pixel, s.samples, s.r8g8, &l.block_w, &l.block_h))
    return LayoutStatus::NoUbwc;
  pixels_in.depth_stencil = true;
  const LayoutStatus pixels = surface_layout(pixels_in, &l.pixels);
  if (pixels != LayoutStatus::Ok) [[unlikely]] return pixels;
  l.layers = input.layers;
  // With mip levels the size is rounded up to powers of two first and the metadata rows aligned to 64.
  const bool mipped = s.levels > 1;
  const uint32_t w0 = mipped ? 1u << log2_ceil(s.width) : s.width;
  const uint32_t h0 = mipped ? 1u << log2_ceil(s.height) : s.height;
  const uint32_t row_align = mipped ? kUbwcMetaRowAlignMipped : kUbwcMetaRowAlign;
  uint64_t offset = 0;
  for (uint32_t i = 0; i < s.levels; ++i) {
    UbwcLevel& level = l.level[i];
    level.meta_pitch = static_cast<uint32_t>(align_up(ceil_div(minify(w0, i), l.block_w), kUbwcMetaPitchAlign));
    level.meta_rows = static_cast<uint32_t>(align_up(ceil_div(minify(h0, i), l.block_h), row_align));
    level.meta_offset = offset;
    level.meta_size = align_up(uint64_t{level.meta_pitch} * level.meta_rows, kUbwcMetaSliceAlign);
    offset += level.meta_size;
  }
  l.meta_layer_size = offset;
  // Sizes are below 2^14 per side and layers below 2^12, so neither product can wrap 64 bits; checked all the same.
  uint64_t pixel_bytes = 0;
  if (__builtin_mul_overflow(l.meta_layer_size, uint64_t{input.layers}, &l.meta_size) ||
      __builtin_mul_overflow(l.pixels.size, uint64_t{input.layers}, &pixel_bytes) || __builtin_add_overflow(l.meta_size, pixel_bytes, &l.size))
      [[unlikely]]
    return LayoutStatus::TooLarge;
  *out = l;
  return LayoutStatus::Ok;
}

bool gmem_usable_bytes(const ChipConfig& chip, uint32_t* bytes) {
  CcuLayout ccu;
  if (!ccu_layout(chip, true, &ccu)) [[unlikely]] return false;
  // The "avoid CCU" layout of AdrenoA6xx.md 11.4 (A7xx 11.4: "the space below is free for tiles"): the bins stay below every carve-out, so a
  // CCU write while bins are live can never land in a bin.
  *bytes = ccu.free_bytes;
  return true;
}

namespace {

struct Trial {
  uint32_t bin_w = 0, bin_h = 0, nx = 0, ny = 0, end = 0;
  uint32_t base[kMaxGmemBuffers] = {};
  bool fits = false;
};

// Step 2 of 11.3 for (nx, ny): false when a bin would pass the chip's maximum.
bool try_layout(const ChipConfig& chip, const GmemInput& in, uint32_t page, uint32_t nx, uint32_t ny, Trial* t) {
  const uint64_t bw = align_up(ceil_div(in.width, nx), chip.tile_align_w), bh = align_up(ceil_div(in.height, ny), chip.tile_align_h);
  if (bw > chip.tile_max_w || bh > chip.tile_max_h) return false;
  t->bin_w = static_cast<uint32_t>(bw);
  t->bin_h = static_cast<uint32_t>(bh);
  t->nx = ceil_div(in.width, t->bin_w);
  t->ny = ceil_div(in.height, t->bin_h);
  uint64_t end = 0;
  for (uint32_t i = 0; i < in.buffers; ++i) {
    const uint64_t base = align_up(end, page);
    t->base[i] = static_cast<uint32_t>(base > 0xffffffffull ? 0xffffffffull : base);
    end = base + uint64_t{in.buffer_cpp[i]} * bw * bh;
  }
  t->end = static_cast<uint32_t>(end > 0xffffffffull ? 0xffffffffull : end);
  t->fits = end <= in.usable_bytes;
  return true;
}

}  // namespace

LayoutStatus gmem_layout(const ChipConfig& chip, const GmemInput& input, GmemLayout* out) {
  if (input.width == 0 || input.height == 0 || input.buffers == 0 || input.buffers > kMaxGmemBuffers || chip.tile_align_w == 0 ||
      chip.tile_align_h == 0 || chip.tile_max_w < chip.tile_align_w || chip.tile_max_h < chip.tile_align_h || chip.ccus == 0) [[unlikely]]
    return LayoutStatus::BadArgument;
  if (input.width > 0x4000 || input.height > 0x4000) [[unlikely]] return LayoutStatus::TooLarge;
  for (uint32_t i = 0; i < input.buffers; ++i)
    if (input.buffer_cpp[i] == 0 || input.buffer_cpp[i] > 64 * 8) [[unlikely]] return LayoutStatus::BadArgument;
  const uint32_t page = uint32_t{chip.ccus} * 4096;

  // Step 1.
  uint32_t nx = 1, ny = 1;
  while (align_up(ceil_div(input.width, nx), chip.tile_align_w) > chip.tile_max_w) ++nx;
  while (align_up(ceil_div(input.height, ny), chip.tile_align_h) > chip.tile_max_h) ++ny;
  // Step 2: more bins until the buffers fit. A dimension whose bins are already one alignment unit cannot shrink: the other one grows.
  Trial t;
  for (;;) {
    if (!try_layout(chip, input, page, nx, ny, &t)) [[unlikely]] return LayoutStatus::NoFit;
    if (t.fits) break;
    const bool x_can = t.bin_w > chip.tile_align_w, y_can = t.bin_h > chip.tile_align_h;
    if (!x_can && !y_can) [[unlikely]] return LayoutStatus::NoFit;
    // 11.3 compares the recomputed counts. The requested count grows, not the recomputed one: after alignment, ceil(n / (t.n + 1)) can
    // round up to the same bin size again (100 rows in 3 bins of 32-row alignment are 2 bins of 64), and the layout would never change.
    // A requested count is at least the recomputed one and at most the dimension, so the loop ends: each turn grows one of them, and a
    // dimension whose bins are one alignment unit is not grown again.
    const bool grow_x = (t.ny > t.nx && x_can) || !y_can;
    if (grow_x) ++nx;
    else ++ny;
  }
  // Step 3: a neighbour with fewer bins that fits.
  Trial best = t;
  if (t.nx > 1) {
    Trial n;
    if (try_layout(chip, input, page, t.nx - 1, t.ny + 1, &n) && n.fits && n.nx * n.ny < best.nx * best.ny) best = n;
  }
  if (t.ny > 1) {
    Trial n;
    if (try_layout(chip, input, page, t.nx + 1, t.ny - 1, &n) && n.fits && n.nx * n.ny < best.nx * best.ny) best = n;
  }
  GmemLayout l;
  l.bin_w = best.bin_w;
  l.bin_h = best.bin_h;
  l.nbins_x = best.nx;
  l.nbins_y = best.ny;
  for (uint32_t i = 0; i < input.buffers; ++i) l.base[i] = best.base[i];
  l.end = best.end;
  l.page_align = page;
  *out = l;
  return LayoutStatus::Ok;
}

}  // namespace hardware::adreno_a7xx
