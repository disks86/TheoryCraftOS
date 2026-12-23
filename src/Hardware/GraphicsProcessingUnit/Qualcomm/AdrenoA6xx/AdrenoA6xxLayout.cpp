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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxUbwc.hpp"

namespace hardware::adreno_a6xx {

namespace {

using namespace formats;

constexpr bool is_pow2(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }
constexpr uint32_t log2_floor(uint32_t v) { return 31u - static_cast<uint32_t>(__builtin_clz(v)); }
// v >= 1.
constexpr uint32_t next_pow2(uint32_t v) { return v <= 1 ? 1 : 1u << (32u - static_cast<uint32_t>(__builtin_clz(v - 1))); }
constexpr uint32_t div_up(uint32_t v, uint32_t d) { return v / d + (v % d != 0); }
constexpr uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }   // a: power of two, v far below 2^63
constexpr uint32_t minify(uint32_t v, uint32_t level) { return (v >> level) != 0 ? v >> level : 1; }

// The UBWC compression block of 9.4 (pixels); false: no UBWC for this cpp.
bool ubwc_block(uint32_t bytes_per_sample, uint32_t samples, bool two_channel_8, bool yuv_plane, uint32_t* w, uint32_t* h) {
  if (samples > 1 && bytes_per_sample <= 2) {
    switch (samples) {
      case 2: *w = 8, *h = 4; return true;
      case 4: *w = 4, *h = 4; return true;
      case 8: *w = 4, *h = 2; return true;
      default: return false;
    }
  }
  const uint32_t cpp = bytes_per_sample * samples;
  if (yuv_plane && cpp == 1) {
    *w = 32, *h = 8;
    return true;
  }
  if (two_channel_8) {
    *w = 16, *h = 8;
    return true;
  }
  switch (cpp) {
    case 1: case 2: case 4: *w = 16, *h = 4; return true;
    case 8: *w = 8, *h = 4; return true;
    case 16: *w = 4, *h = 4; return true;
    case 32: *w = 4, *h = 2; return true;
    default: return false;
  }
}

// The 256-byte block of a TILE6_3 surface (9.4 table); false for a cpp the table does not list.
bool tile_block(uint32_t cpp, bool two_channel_8, uint32_t* w, uint32_t* h) {
  if (two_channel_8) {
    *w = 16, *h = 8;
    return cpp == 2;
  }
  switch (cpp) {
    case 1: *w = 32, *h = 8; return true;
    case 2: *w = 32, *h = 4; return true;
    case 4: *w = 16, *h = 4; return true;
    case 8: *w = 8, *h = 4; return true;
    case 16: *w = 4, *h = 4; return true;
    case 32: *w = 4, *h = 2; return true;
    case 64: *w = 2, *h = 2; return true;
    default: return false;
  }
}

bool request_valid(const LayoutRequest& r, const FormatRow& row) {
  if (r.width == 0 || r.height == 0 || r.depth == 0 || r.layers == 0 || r.levels == 0) return false;
  if (r.width > kMaxDimension || r.height > kMaxDimension || r.depth > kMaxDimension || r.layers > kMaxDimension) return false;
  if (r.samples != 1 && r.samples != 2 && r.samples != 4 && r.samples != 8) return false;
  if (r.plane >= row.planes) return false;
  if (r.is_3d ? (r.layers != 1 || r.samples != 1) : r.depth != 1) return false;
  uint32_t largest = r.width > r.height ? r.width : r.height;
  if (r.is_3d && r.depth > largest) largest = r.depth;
  return r.levels <= log2_floor(largest) + 1 && r.levels <= kMaxMipLevels;
}

}  // namespace

LayoutDevice layout_device(const tables::DeviceProperties& device, uint32_t ubwc_version) {
  LayoutDevice d;
  d.ubwc_available = ubwc_version != kUbwcNone;
  d.ubwc_linear_mipmap_fallback = device.has_ubwc_linear_mipmap_fallback;
  d.ubwc_8bpp = device.has_8bpp_ubwc;
  return d;
}

LayoutError layout_surface(const LayoutDevice& device, const LayoutRequest& request, SurfaceLayout* out) {
  if (static_cast<uint16_t>(request.format) >= static_cast<uint16_t>(ApiFormat::Count)) [[unlikely]] return LayoutError::BadRequest;
  const FormatRow& row = format_row(request.format);
  if (!request_valid(request, row)) [[unlikely]] return LayoutError::BadRequest;
  const bool planar = row.planes > 1;
  const bool compressed = (row.flags & kFlagCompressed) != 0;
  const bool depth_stencil = (row.flags & (kFlagDepth | kFlagStencil)) != 0;
  if ((compressed || (row.flags & kFlagYuv) != 0) && request.samples != 1) [[unlikely]] return LayoutError::Unsupported;
  if (depth_stencil && !request.tiled) [[unlikely]] return LayoutError::Unsupported;   // the hardware has no linear depth/stencil
  if (request.imposed_pitch != 0 && request.tiled) [[unlikely]] return LayoutError::Unsupported;

  SurfaceLayout l;
  l.format = request.format;
  l.plane = request.plane;
  // Planes after the first of a 4:2:0 format are half the size in both directions.
  l.width0 = request.plane == 0 ? request.width : div_up(request.width, 2);
  l.height0 = request.plane == 0 ? request.height : div_up(request.height, 2);
  l.depth0 = request.depth;
  l.layers = request.layers;
  l.levels = request.levels;
  l.samples = request.samples;
  l.is_3d = request.is_3d;
  l.block_w = planar ? 1 : row.block_w;
  l.block_h = planar ? 1 : row.block_h;
  const uint32_t bytes = planar ? row.plane_bytes[request.plane] : row.block_bytes;
  l.cpp = bytes * request.samples;
  l.cpp_shift = static_cast<uint8_t>(log2_floor(next_pow2(l.cpp)));
  l.two_channel_8 = (row.flags & kFlagTwoChannel8) != 0 || (planar && bytes == 2 && row.plane_bytes[0] == 1);
  l.depth_stencil = depth_stencil;

  uint32_t tile_w = 0, tile_h = 0;
  bool tiled = request.tiled && is_pow2(l.cpp) && tile_block(l.cpp, l.two_channel_8, &tile_w, &tile_h);
  if (depth_stencil && !tiled) [[unlikely]] return LayoutError::Unsupported;
  // Level 0 narrower than 16 texels: no UBWC and, unless depth/stencil, linear throughout.
  const bool narrow = l.width0 < kFallbackWidth;
  if (narrow && !depth_stencil) tiled = false;

  bool ubwc = request.ubwc && tiled && !narrow && device.ubwc_available && is_pow2(l.cpp) && !compressed;
  ubwc = ubwc && !(request.is_3d && request.levels > 1);
  if ((row.flags & kFlagYuv) != 0) {
    ubwc = ubwc && planar && row.planes == 2 && row.plane_bytes[0] == 1 && row.plane_bytes[1] == 2;   // NV12-class only
  } else {
    ubwc = ubwc && (l.cpp != 1 || device.ubwc_8bpp);
  }
  uint32_t ubwc_w = 0, ubwc_h = 0;
  ubwc = ubwc && ubwc_block(bytes, request.samples, l.two_channel_8, planar, &ubwc_w, &ubwc_h);

  l.tiled = tiled;
  l.ubwc = ubwc;
  l.tile_all = tiled && (depth_stencil || (ubwc && !device.ubwc_linear_mipmap_fallback));
  l.ubwc_block_w = ubwc ? ubwc_w : 0;
  l.ubwc_block_h = ubwc ? ubwc_h : 0;

  uint32_t height_align = 1;
  if (tiled) {
    l.base_align = kTiledBaseAlign;
    const bool small = l.cpp == 1 || l.two_channel_8;
    l.pitchalign = small ? 1 : l.cpp == 2 ? 2 : l.cpp_shift;
    height_align = small ? 32 : 16;
  } else {
    l.base_align = kLinearBaseAlign;
    if (request.imposed_pitch != 0) {
      l.pitchalign = l.cpp > 4 ? static_cast<uint8_t>(l.cpp_shift - 2) : 0;
    } else {
      l.pitchalign = l.cpp_shift;
    }
  }
  const uint64_t pitch_unit = uint64_t{1} << (l.pitchalign + 6);
  const uint64_t row_bytes = uint64_t{div_up(l.width0, l.block_w)} * l.cpp;
  uint64_t pitch0 = align_up(row_bytes, pitch_unit);
  if (request.imposed_pitch != 0) {
    if (request.imposed_pitch < row_bytes || request.imposed_pitch % pitch_unit != 0) [[unlikely]] return LayoutError::BadPitch;
    pitch0 = request.imposed_pitch;
  }
  if (pitch0 > kMaxPitchBytes) [[unlikely]] return LayoutError::TooLarge;
  l.pitch0 = static_cast<uint32_t>(pitch0);

  // UBWC metadata dimensions of level 0 (in compression blocks).
  uint32_t meta_w0 = 0, meta_h0 = 0, meta_align_h = 16;
  if (ubwc) {
    uint32_t w = l.width0, h = l.height0;
    if (l.levels > 1) {
      w = next_pow2(w);
      h = next_pow2(h);
      meta_align_h = 64;
    }
    meta_w0 = static_cast<uint32_t>(align_up(div_up(w, ubwc_w), 64));
    meta_h0 = static_cast<uint32_t>(align_up(div_up(h, ubwc_h), meta_align_h));
  }

  uint64_t size = 0;          // pixel data of one layer (3D: of the whole image)
  uint64_t meta_size = 0;     // metadata of one layer
  uint64_t frozen_3d = 0;
  uint32_t previous_pitch = 0;
  for (uint32_t level = 0; level < l.levels; ++level) {
    LevelLayout& lv = l.level[level];
    lv.width = minify(l.width0, level);
    lv.height = minify(l.height0, level);
    lv.depth = l.is_3d ? minify(l.depth0, level) : 1;
    lv.tile_mode = tiled && (l.tile_all || lv.width >= kFallbackWidth) ? kTile6_3 : kTile6Linear;
    const uint32_t pitch = static_cast<uint32_t>(align_up(minify(l.pitch0, level), pitch_unit));
    lv.pitch = pitch;
    uint32_t rows = div_up(lv.height, l.block_h);
    if (lv.tile_mode != kTile6Linear) rows = static_cast<uint32_t>(align_up(rows, height_align));
    if (level + 1 == l.levels) rows = static_cast<uint32_t>(align_up(rows, 4));
    lv.rows = rows;
    const uint64_t needed = uint64_t{rows} * pitch;
    if (l.is_3d) {
      if (level == 0) {
        lv.slice_size = align_up(needed, 4096);
      } else if (frozen_3d != 0) {
        lv.slice_size = frozen_3d;
      } else {
        uint64_t candidate = l.level[0].slice_size >> (2 * level);
        bool freeze = pitch * 2 != previous_pitch || candidate < needed;
        if (freeze) candidate = needed;
        if (candidate % 4096 != 0) {
          candidate = align_up(candidate, 4096);
          freeze = true;
        }
        if (freeze) frozen_3d = candidate;
        lv.slice_size = candidate;
      }
    } else {
      lv.slice_size = needed;
    }
    previous_pitch = pitch;
    lv.offset = size;
    size += lv.slice_size * lv.depth;
    if (size > kMaxSurfaceBytes) [[unlikely]] return LayoutError::TooLarge;
    if (ubwc && lv.tile_mode != kTile6Linear) {
      size = align_up(size, 4096);
      lv.ubwc_pitch = static_cast<uint32_t>(align_up(minify(meta_w0, level), 64));
      lv.ubwc_rows = static_cast<uint32_t>(align_up(minify(meta_h0, level), meta_align_h));
      lv.ubwc_slice_size = align_up(uint64_t{lv.ubwc_pitch} * lv.ubwc_rows, 4096);
      lv.ubwc_offset = meta_size;
      meta_size += lv.ubwc_slice_size;
    }
  }
  l.min_layer_size = frozen_3d;
  if (l.is_3d) {
    l.layer_size = l.level[0].slice_size;
  } else {
    l.layer_size = align_up(size, 4096);
    if (l.layer_size > kMaxSurfaceBytes / l.layers) [[unlikely]] return LayoutError::TooLarge;
    size = l.layer_size * l.layers;
  }
  l.ubwc_layer_size = meta_size;
  // The metadata of every layer (and depth slice) comes first; the pixel data is shifted behind it.
  const uint64_t meta_total = meta_size * l.layers * l.depth0;
  for (uint32_t level = 0; level < l.levels; ++level) l.level[level].offset += meta_total;
  l.size = size + meta_total;
  if (l.size > kMaxSurfaceBytes) [[unlikely]] return LayoutError::TooLarge;
  *out = l;
  return LayoutError::None;
}

LayoutError layout_planar(const LayoutDevice& device, const LayoutRequest& request, PlanarLayout* out) {
  if (static_cast<uint16_t>(request.format) >= static_cast<uint16_t>(ApiFormat::Count)) [[unlikely]] return LayoutError::BadRequest;
  const FormatRow& row = format_row(request.format);
  PlanarLayout p;
  p.planes = row.planes;
  uint64_t offset = 0;
  for (uint8_t plane = 0; plane < row.planes; ++plane) {
    LayoutRequest r = request;
    r.plane = plane;
    const LayoutError error = layout_surface(device, r, &p.plane[plane]);
    if (error != LayoutError::None) [[unlikely]] return error;
    offset = align_up(offset, p.plane[plane].base_align);
    p.plane_offset[plane] = offset;
    offset += p.plane[plane].size;
  }
  p.size = offset;
  *out = p;
  return LayoutError::None;
}

bool slice_offset(const SurfaceLayout& layout, uint32_t level, uint32_t layer, uint32_t slice, uint64_t* offset) {
  if (level >= layout.levels || layer >= layout.layers) [[unlikely]] return false;
  const LevelLayout& lv = layout.level[level];
  if (slice >= lv.depth) [[unlikely]] return false;
  *offset = lv.offset + uint64_t{layer} * layout.layer_size + uint64_t{slice} * lv.slice_size;
  return true;
}

bool ubwc_slice_offset(const SurfaceLayout& layout, uint32_t level, uint32_t layer, uint64_t* offset) {
  if (level >= layout.levels || layer >= layout.layers || layout.level[level].ubwc_slice_size == 0) [[unlikely]] return false;
  *offset = layout.level[level].ubwc_offset + uint64_t{layer} * layout.ubwc_layer_size;
  return true;
}

// ---- TILE6_3 addressing ----

bool tile_addressing(uint32_t cpp, bool two_channel_8, uint32_t pitch, const TilingConfig& config, TileAddressing* out) {
  TileAddressing a;
  if (!tile_block(cpp, two_channel_8, &a.block_w, &a.block_h)) [[unlikely]] return false;
  if (config.highest_bank_bit < kMinHighestBankBit || config.highest_bank_bit > kMaxHighestBankBit) [[unlikely]] return false;
  const uint32_t macrotile_bytes = 4 * a.block_w * cpp;
  if (pitch == 0 || pitch % macrotile_bytes != 0) [[unlikely]] return false;
  a.cpp = cpp;
  a.x_bits = static_cast<uint8_t>(log2_floor(a.block_w));
  a.y_bits = static_cast<uint8_t>(log2_floor(a.block_h));
  a.pitch = pitch;
  a.macrotile_stride = pitch / macrotile_bytes;
  a.eight_channel = config.macrotile_mode == 1;
  const uint32_t hbb = config.highest_bank_bit;
  const uint32_t o = (cpp == 1 || two_channel_8) ? 1 : 0;
  const auto multiple = [&](uint32_t bits) { return (a.macrotile_stride & ((1u << bits) - 1)) == 0; };
  uint32_t mask = 0;
  mask |= ((config.swizzle_levels & kSwizzleLevel2) != 0 && multiple(hbb - 12 + o)) ? 1u : 0u;
  mask |= ((config.swizzle_levels & kSwizzleLevel3) != 0 && multiple(hbb - 11 + o)) ? 2u : 0u;
  mask |= ((config.swizzle_levels & kSwizzleLevel1) != 0 && multiple(hbb - 10 + o)) ? 4u : 0u;
  a.bank_mask = mask << 2;
  a.bank_shift = hbb - 3;
  *out = a;
  return true;
}

bool level_tile_addressing(const SurfaceLayout& layout, uint32_t level, const TilingConfig& config, TileAddressing* out) {
  if (level >= layout.levels || layout.level[level].tile_mode != kTile6_3) [[unlikely]] return false;
  return tile_addressing(layout.cpp, layout.two_channel_8, layout.level[level].pitch, config, out);
}

uint64_t tiled_offset(const TileAddressing& a, uint32_t x, uint32_t y) {
  const uint32_t bx = x >> a.x_bits, by = y >> a.y_bits;
  const uint32_t px = x & (a.block_w - 1), py = y & (a.block_h - 1);
  // Pixel inside the block: bit order x0, y0, x1, y1, x2, x3, x4, y2, the bits a smaller block lacks left out.
  uint32_t pixel = 0, out_bit = 0;
  constexpr uint8_t kOrder[8] = {0x00, 0x10, 0x01, 0x11, 0x02, 0x03, 0x04, 0x12};   // high nibble: 1 = y; low: bit index
  for (const uint8_t entry : kOrder) {
    const bool is_y = (entry & 0x10) != 0;
    const uint32_t bit = entry & 0x0f;
    if (bit >= (is_y ? a.y_bits : a.x_bits)) continue;
    pixel |= (((is_y ? py : px) >> bit) & 1u) << out_bit;
    ++out_bit;
  }
  const bool narrow = a.cpp < 16;
  const uint32_t channel_x = narrow ? (bx & (a.eight_channel ? 0b110u : 0b010u)) : 0;
  const uint64_t xterm = uint64_t{((bx & 1u) * 0b111u) ^ channel_x ^ ((bx >> 1) << 3)} << 8;
  const uint32_t channel_y = (a.eight_channel && narrow) ? (by & 0b100u) : 0;
  const uint64_t yterm = (uint64_t{((by & 1u) * 0b110u) ^ (((by >> 1) & 1u) * 0b011u) ^ channel_y} << 8) |
                         (uint64_t{by & a.bank_mask} << a.bank_shift);
  const uint64_t macrotile_row = by >> 2;
  return ((xterm ^ yterm) & ~uint64_t{0xff}) + macrotile_row * a.macrotile_stride * 4096ull + uint64_t{pixel} * a.cpp;
}

namespace {

// Whether the tiled rectangle fits `tiled`: the last macrotile row the rectangle touches must lie inside it.
bool tiled_fits(const TileAddressing& a, uint64_t tiled_size, uint32_t height) {
  const uint64_t macro_rows = div_up(height, a.block_h * 4);
  return macro_rows <= tiled_size / (uint64_t{a.macrotile_stride} * 4096ull);
}

bool linear_fits(uint64_t linear_size, uint32_t pitch, uint32_t width, uint32_t height, uint32_t cpp) {
  const uint64_t row = uint64_t{width} * cpp;
  return row <= pitch && (height == 0 || uint64_t{pitch} * (height - 1) + row <= linear_size);
}

}  // namespace

bool copy_to_tiled(const TileAddressing& a, ByteView tiled, ConstByteView linear, uint32_t linear_pitch, uint32_t width, uint32_t height) {
  if (width > a.pitch / a.cpp || !tiled_fits(a, tiled.size(), height) || !linear_fits(linear.size(), linear_pitch, width, height, a.cpp))
      [[unlikely]] {
    return false;
  }
  for (uint32_t y = 0; y < height; ++y) {
    const ConstByteView source_row = linear.subview(uint64_t{y} * linear_pitch, uint64_t{width} * a.cpp);
    for (uint32_t x = 0; x < width; ++x) {
      if (!tiled.subview(tiled_offset(a, x, y), a.cpp).copy_from(source_row.subview(uint64_t{x} * a.cpp, a.cpp))) [[unlikely]] return false;
    }
  }
  return true;
}

bool copy_from_tiled(const TileAddressing& a, ByteView linear, uint32_t linear_pitch, ConstByteView tiled, uint32_t width, uint32_t height) {
  if (width > a.pitch / a.cpp || !tiled_fits(a, tiled.size(), height) || !linear_fits(linear.size(), linear_pitch, width, height, a.cpp))
      [[unlikely]] {
    return false;
  }
  for (uint32_t y = 0; y < height; ++y) {
    const ByteView target_row = linear.subview(uint64_t{y} * linear_pitch, uint64_t{width} * a.cpp);
    for (uint32_t x = 0; x < width; ++x) {
      if (!target_row.subview(uint64_t{x} * a.cpp, a.cpp).copy_from(tiled.subview(tiled_offset(a, x, y), a.cpp))) [[unlikely]] return false;
    }
  }
  return true;
}

}  // namespace hardware::adreno_a6xx
