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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Surface.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Methods.generated.hpp"

namespace hardware::nv_nv30 {

namespace {

namespace m = nv30_3d;

struct ColorRow {
  uint8_t code, bytes;
};
// RT_FORMAT colour codes (section 11, Render targets), in Nv30ColorFormat order.
constexpr ColorRow kColorRows[] = {
    {m::RT_FORMAT_COLOR_R5G6B5, 2},  {m::RT_FORMAT_COLOR_X8R8G8B8, 4},           {m::RT_FORMAT_COLOR_A8R8G8B8, 4},
    {m::RT_FORMAT_COLOR_B8, 1},      {m::RT_FORMAT_COLOR_A16B16G16R16_FLOAT, 8}, {m::RT_FORMAT_COLOR_A32B32G32R32_FLOAT, 16},
    {m::RT_FORMAT_COLOR_R32_FLOAT, 4}, {m::RT_FORMAT_COLOR_X8B8G8R8, 4},         {m::RT_FORMAT_COLOR_A8B8G8R8, 4},
};

// Texel formats in Nv30TexelFormat order: bytes, block, float32, alpha_one, Rankine, Rankine RECT, Curie (TEX_FORMAT row of
// Methods3D.md; Curie R32F 0x1c from the vertex-texture paragraph of section 11).
constexpr Nv30TexelInfo kTexels[] = {
    {1, false, false, false, 0x00, 0x13, 0x01},   // L8
    {2, false, false, false, 0x02, 0x10, 0x02},   // A1R5G5B5
    {2, false, false, false, 0x04, 0x1d, 0x03},   // A4R4G4B4
    {2, false, false, false, 0x05, 0x11, 0x04},   // R5G6B5
    {4, false, false, false, 0x06, 0x12, 0x05},   // A8R8G8B8
    {4, false, false, true, 0x07, 0x12, 0x05},    // X8R8G8B8 (swizzled Rankine has its own code; the others read A8R8G8B8, alpha one)
    {8, true, false, false, 0x0c, -1, 0x06},      // DXT1
    {16, true, false, false, 0x0e, -1, 0x07},     // DXT3
    {16, true, false, false, 0x0f, -1, 0x08},     // DXT5
    {2, false, false, false, 0x1a, 0x20, 0x0b},   // A8L8
    {4, false, false, false, 0x2a, 0x2b, 0x10},   // Z24
    {2, false, false, false, 0x2c, 0x2d, 0x12},   // Z16
    {2, false, false, false, 0x32, 0x35, 0x14},   // A16
    {4, false, false, false, -1, -1, 0x15},       // A16L16 (Curie)
    {4, false, false, false, 0x33, 0x36, -1},     // HILO16 (Rankine)
    {8, false, false, false, 0x4a, 0x4a, 0x1a},   // RGBA16F
    {16, false, true, false, 0x4b, 0x4b, 0x1b},   // RGBA32F
    {4, false, true, false, 0x4c, 0x4c, 0x1c},    // R32F
};
static_assert(sizeof(kTexels) / sizeof(kTexels[0]) == static_cast<uint32_t>(Nv30TexelFormat::R32F) + 1);

// TEX_SWIZZLE stage-1 component codes: 3 = X, 2 = Y, 1 = Z, 0 = W.
constexpr uint32_t component_code(Nv30SwizzleSource source) { return 3u - static_cast<uint32_t>(source); }

uint32_t level_size(uint32_t size, uint32_t level) {
  const uint32_t s = size >> level;
  return s == 0 ? 1 : s;
}

uint32_t aniso_field(bool curie, uint32_t anisotropy, bool* ok) {
  constexpr uint32_t kRankine[] = {1, 2, 4, 8};
  constexpr uint32_t kCurie[] = {1, 2, 4, 6, 8, 10, 12, 16};
  const ArrayView<const uint32_t> table = curie ? ArrayView<const uint32_t>(kCurie) : ArrayView<const uint32_t>(kRankine);
  for (uint32_t i = 0; i < table.size(); ++i) {
    if (table[i] == anisotropy) {
      *ok = true;
      return i << 4;
    }
  }
  *ok = false;
  return 0;
}

// The shape checks both nv30_texture_words and nv30_texture_levels make.
Nv30Status check_shape(const Nv30TextureDesc& d) {
  const Nv30TexelInfo& info = nv30_texel_info(d.format);
  const uint32_t largest = d.width > d.height ? (d.width > d.depth ? d.width : d.depth) : (d.height > d.depth ? d.height : d.depth);
  if (d.width == 0 || d.height == 0 || d.depth == 0 || largest > kNv30MaxSurfaceSize) [[unlikely]] return Nv30Status::BadArgument;
  if (d.dimensions < 1 || d.dimensions > 3) [[unlikely]] return Nv30Status::BadArgument;
  if ((d.dimensions == 1 && (d.height != 1 || d.depth != 1)) || (d.dimensions == 2 && d.depth != 1)) [[unlikely]] return Nv30Status::BadArgument;
  if (d.cube && (d.dimensions != 2 || d.width != d.height)) [[unlikely]] return Nv30Status::BadArgument;
  if (d.levels == 0 || d.levels > nv30_log2_ceil(largest) + 1 || d.levels > kNv30MaxLevels) [[unlikely]] return Nv30Status::BadArgument;
  if ((d.layout == Nv30TextureLayout::Compressed) != info.block) [[unlikely]] return Nv30Status::BadArgument;
  if (d.layout == Nv30TextureLayout::Swizzled && (!nv30_power_of_two(d.width) || !nv30_power_of_two(d.height) || !nv30_power_of_two(d.depth))) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  if (d.layout == Nv30TextureLayout::Linear) {
    const uint64_t row = uint64_t{d.width} * info.bytes;
    if (d.pitch == 0 || d.pitch % kNv30PitchAlignment != 0 || d.pitch < row || d.pitch > 0xffff || d.cube) [[unlikely]] return Nv30Status::BadArgument;
  }
  if (d.layout == Nv30TextureLayout::Compressed && d.dimensions == 3) [[unlikely]] return Nv30Status::BadArgument;
  return Nv30Status::Ok;
}

}  // namespace

uint32_t nv30_color_format_code(Nv30ColorFormat format) { return kColorRows[static_cast<uint32_t>(format)].code; }
uint32_t nv30_color_format_bytes(Nv30ColorFormat format) { return kColorRows[static_cast<uint32_t>(format)].bytes; }

Nv30Status nv30_pack_clear_color(Nv30ColorFormat format, uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint32_t r32_bits, uint32_t* out) {
  if (out == nullptr) [[unlikely]] return Nv30Status::BadArgument;
  const uint32_t R = r, G = g, B = b, A = a;
  switch (format) {
    case Nv30ColorFormat::R5G6B5: *out = (R >> 3) << 11 | (G >> 2) << 5 | (B >> 3); return Nv30Status::Ok;
    case Nv30ColorFormat::X8R8G8B8: *out = R << 16 | G << 8 | B; return Nv30Status::Ok;
    case Nv30ColorFormat::A8R8G8B8: *out = A << 24 | R << 16 | G << 8 | B; return Nv30Status::Ok;
    case Nv30ColorFormat::B8: *out = B; return Nv30Status::Ok;
    case Nv30ColorFormat::X8B8G8R8: *out = B << 16 | G << 8 | R; return Nv30Status::Ok;
    case Nv30ColorFormat::A8B8G8R8: *out = A << 24 | B << 16 | G << 8 | R; return Nv30Status::Ok;
    case Nv30ColorFormat::R32Float: *out = r32_bits; return Nv30Status::Ok;
    case Nv30ColorFormat::A16B16G16R16Float:
    case Nv30ColorFormat::A32B32G32R32Float: break;
  }
  return Nv30Status::Unsupported;
}

Nv30Status nv30_pack_clear_depth(bool z24s8, uint32_t depth, uint8_t stencil, uint32_t* out) {
  if (out == nullptr || depth > (z24s8 ? 0xffffffu : 0xffffu)) [[unlikely]] return Nv30Status::BadArgument;
  *out = z24s8 ? (depth << 8 | stencil) : depth;
  return Nv30Status::Ok;
}

uint32_t nv30_sifm_format_bytes(Nv30SifmFormat format) {
  switch (format) {
    case Nv30SifmFormat::X1R5G5B5:
    case Nv30SifmFormat::R5G6B5: return 2;
    case Nv30SifmFormat::A8R8G8B8:
    case Nv30SifmFormat::X8R8G8B8: return 4;
    case Nv30SifmFormat::Y8: return 1;
  }
  return 0;
}

uint32_t nv30_sifm_surface_format(Nv30SifmFormat format) {
  namespace s = nv30_2d;
  switch (format) {
    case Nv30SifmFormat::X1R5G5B5: return s::SURFACE_SWZ_FORMAT_COLOR_X1R5G5B5_X1R5G5B5;
    case Nv30SifmFormat::R5G6B5: return s::SURFACE_SWZ_FORMAT_COLOR_R5G6B5;
    case Nv30SifmFormat::A8R8G8B8: return s::SURFACE_SWZ_FORMAT_COLOR_A8R8G8B8;
    case Nv30SifmFormat::X8R8G8B8: return s::SURFACE_SWZ_FORMAT_COLOR_X8R8G8B8_X8R8G8B8;
    case Nv30SifmFormat::Y8: return s::SURFACE_SWZ_FORMAT_COLOR_Y8;
  }
  return 0;
}

const Nv30TexelInfo& nv30_texel_info(Nv30TexelFormat format) { return kTexels[static_cast<uint32_t>(format)]; }

Nv30Status nv30_texture_words(bool curie, const Nv30TextureDesc& d, Nv30TextureWords* out) {
  if (out == nullptr) [[unlikely]] return Nv30Status::BadArgument;
  const Nv30Status shape = check_shape(d);
  if (shape != Nv30Status::Ok) [[unlikely]] return shape;
  const Nv30TexelInfo& info = nv30_texel_info(d.format);
  const bool linear = d.layout == Nv30TextureLayout::Linear;

  // Format code of the family and layout.
  int32_t code = -1;
  bool force_alpha_one = false;
  if (curie) {
    code = info.curie;
    force_alpha_one = info.alpha_one;
  } else if (linear) {
    if (!d.unnormalized) [[unlikely]] return Nv30Status::BadArgument;   // the RECT codes take texel coordinates
    if (d.dimensions != 2) [[unlikely]] return Nv30Status::Unsupported;  // RECT textures are 2D
    code = info.rankine_rect;
    force_alpha_one = info.alpha_one;
  } else {
    code = info.rankine;
  }
  if (code < 0) [[unlikely]] return Nv30Status::Unsupported;

  // Filters: float32 formats only NEAREST.
  if (info.float32 && (d.min_filter != Nv30Filter::Nearest || d.mag_filter != Nv30Filter::Nearest || d.mip_filter == Nv30MipFilter::Linear)) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  if (d.lod_bias < -4096 || d.lod_bias > 4095 || d.min_lod > d.max_lod || d.max_lod > 15 * 256 + 255) [[unlikely]] return Nv30Status::BadArgument;
  if (d.mip_filter != Nv30MipFilter::None && d.levels == 1) [[unlikely]] return Nv30Status::BadArgument;
  bool aniso_ok = false;
  const uint32_t aniso = aniso_field(curie, d.anisotropy, &aniso_ok);
  if (!aniso_ok) [[unlikely]] return Nv30Status::Unsupported;
  const Nv30Wrap wraps[3] = {d.wrap_s, d.wrap_t, d.wrap_r};
  for (Nv30Wrap w : wraps) {
    const uint32_t v = static_cast<uint32_t>(w);
    if (v < 1 || v > 8) [[unlikely]] return Nv30Status::BadArgument;
    if (!curie && v > 5) [[unlikely]] return Nv30Status::Unsupported;
  }
  for (Nv30SwizzleSource s : d.swizzle) {
    if (static_cast<uint32_t>(s) > static_cast<uint32_t>(Nv30SwizzleSource::One)) [[unlikely]] return Nv30Status::BadArgument;
  }
  if ((d.signed_mask & ~0xfu) != 0) [[unlikely]] return Nv30Status::BadArgument;

  Nv30TextureWords w;
  w.offset = d.offset;
  const uint32_t dims = d.dimensions == 1 ? m::TEX_FORMAT_DIMS_1D : d.dimensions == 2 ? m::TEX_FORMAT_DIMS_2D : m::TEX_FORMAT_DIMS_3D;
  w.format = (d.gart ? m::TEX_FORMAT_DMA1 : m::TEX_FORMAT_DMA0) | (d.cube ? m::TEX_FORMAT_CUBIC : 0u) | m::TEX_FORMAT_NO_BORDER | dims |
             static_cast<uint32_t>(code) << 8;
  if (curie) {
    // Bit 15: set by Mesa on every Curie texture, named by no source (section 11).
    w.format |= 0x00008000u | d.levels << 16 | (linear ? m::TEX_FORMAT_LINEAR_NV40 : 0u) | (d.unnormalized ? m::TEX_FORMAT_RECT_NV40 : 0u);
    w.size1 = d.depth << 20 | (linear ? d.pitch : 0u);
  } else {
    // Bit 16: Mesa's unnamed Rankine bit; log2 sizes in bits 23:20, 27:24, 31:28 (rounded up for a RECT texture, which reads NPOT_SIZE).
    w.format |= 0x00010000u | (d.levels > 1 ? m::TEX_FORMAT_MIPMAP : 0u) | nv30_log2_ceil(d.width) << 20 | nv30_log2_ceil(d.height) << 24 |
                nv30_log2_ceil(d.depth) << 28;
  }
  w.wrap = static_cast<uint32_t>(d.wrap_s) | static_cast<uint32_t>(d.wrap_t) << 8 | static_cast<uint32_t>(d.wrap_r) << 16 |
           (d.compare ? static_cast<uint32_t>(d.compare_func) << 28 : 0u);
  w.enable = curie ? (m::TEX_ENABLE_ENABLE_NV40 | d.min_lod << 19 | d.max_lod << 7 | aniso)
                   : (m::TEX_ENABLE_ENABLE | d.min_lod << 18 | d.max_lod << 6 | aniso);
  uint32_t stage0 = 0, stage1 = 0;
  for (uint32_t c = 0; c < 4; ++c) {
    Nv30SwizzleSource s = d.swizzle[c];
    if (force_alpha_one && s == Nv30SwizzleSource::W) s = Nv30SwizzleSource::One;
    const uint32_t shift = 6 - 2 * c;   // X at 7:6 ... W at 1:0
    const uint32_t select = s == Nv30SwizzleSource::Zero ? 0u : s == Nv30SwizzleSource::One ? 1u : 2u;
    const uint32_t picked = s <= Nv30SwizzleSource::W ? component_code(s) : component_code(static_cast<Nv30SwizzleSource>(c));
    stage1 |= picked << shift;
    stage0 |= select << (shift + 8);
  }
  w.swizzle = stage0 | stage1 | (!curie && linear ? d.pitch << 16 : 0u);
  uint32_t min_mode = 0;
  const bool min_linear = d.min_filter == Nv30Filter::Linear;
  switch (d.mip_filter) {
    case Nv30MipFilter::None: min_mode = min_linear ? 2 : 1; break;
    case Nv30MipFilter::Nearest: min_mode = min_linear ? 4 : 3; break;
    case Nv30MipFilter::Linear: min_mode = min_linear ? 6 : 5; break;
  }
  w.filter = (static_cast<uint32_t>(d.lod_bias) & 0x1fffu) | min_mode << 16 | (d.mag_filter == Nv30Filter::Linear ? 2u : 1u) << 24 |
             uint32_t{d.signed_mask} << 28;
  w.npot_size = d.width << 16 | d.height;
  w.border = d.border_argb;
  *out = w;
  return Nv30Status::Ok;
}

Nv30Status nv30_texture_levels(const Nv30TextureDesc& d, Nv30TextureLevels* out) {
  if (out == nullptr) [[unlikely]] return Nv30Status::BadArgument;
  const Nv30Status shape = check_shape(d);
  if (shape != Nv30Status::Ok) [[unlikely]] return shape;
  const Nv30TexelInfo& info = nv30_texel_info(d.format);
  Nv30TextureLevels l;
  uint64_t at = 0;
  for (uint32_t level = 0; level < d.levels; ++level) {
    const uint32_t w = level_size(d.width, level), h = level_size(d.height, level), z = level_size(d.depth, level);
    uint32_t pitch = 0, rows = 0;
    switch (d.layout) {
      case Nv30TextureLayout::Swizzled: pitch = w * info.bytes; rows = h; break;
      case Nv30TextureLayout::Linear: pitch = d.pitch; rows = h; break;
      case Nv30TextureLayout::Compressed: pitch = ((w + 3) / 4) * info.bytes; rows = (h + 3) / 4; break;
    }
    l.offset[level] = at;
    l.pitch[level] = pitch;
    l.rows[level] = rows;
    at += uint64_t{pitch} * rows * z;   // at most 4096 * 16 * 4096 * 4096: fits
  }
  if (d.cube && d.layout == Nv30TextureLayout::Swizzled) at = (at + kNv30CubeFaceAlignment - 1) & ~uint64_t{kNv30CubeFaceAlignment - 1};
  l.face_bytes = at;
  l.total_bytes = at * (d.cube ? 6 : 1);
  *out = l;
  return Nv30Status::Ok;
}

uint64_t nv30_swizzle_index(uint32_t x, uint32_t y, uint32_t z, uint32_t width, uint32_t height, uint32_t depth) {
  if (x >= width || y >= height || z >= depth) [[unlikely]] return 0;
  const uint32_t bits[3] = {nv30_log2_ceil(width), nv30_log2_ceil(height), nv30_log2_ceil(depth)};
  const uint32_t coord[3] = {x, y, z};
  uint64_t index = 0;
  uint32_t out_bit = 0;
  const uint32_t most = bits[0] > bits[1] ? (bits[0] > bits[2] ? bits[0] : bits[2]) : (bits[1] > bits[2] ? bits[1] : bits[2]);
  for (uint32_t b = 0; b < most; ++b) {
    for (uint32_t axis = 0; axis < 3; ++axis) {
      if (b < bits[axis]) {
        index |= uint64_t{(coord[axis] >> b) & 1u} << out_bit;
        ++out_bit;
      }
    }
  }
  return index;
}

Nv30Status nv30_swizzle_copy(ByteView destination, ConstByteView source, uint32_t source_pitch, uint32_t width, uint32_t height, uint32_t depth,
                             uint32_t bytes) {
  if (!nv30_power_of_two(width) || !nv30_power_of_two(height) || !nv30_power_of_two(depth) || width > kNv30MaxSurfaceSize ||
      height > kNv30MaxSurfaceSize || depth > kNv30MaxSurfaceSize || !nv30_power_of_two(bytes) || bytes > 16) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  const uint64_t row = uint64_t{width} * bytes;
  const uint64_t texels = uint64_t{width} * height * depth;
  if (source_pitch < row || destination.size() < texels * bytes) [[unlikely]] return Nv30Status::BadArgument;
  const uint64_t slice = uint64_t{source_pitch} * height;
  // The last row of the last slice needs only `row` bytes.
  if (source.size() < slice * (depth - 1) + uint64_t{source_pitch} * (height - 1) + row) [[unlikely]] return Nv30Status::BadArgument;
  for (uint32_t z = 0; z < depth; ++z) {
    for (uint32_t y = 0; y < height; ++y) {
      const ConstByteView line = source.subview(slice * z + uint64_t{source_pitch} * y, row);
      for (uint32_t x = 0; x < width; ++x) {
        const uint64_t at = nv30_swizzle_index(x, y, z, width, height, depth) * bytes;
        if (!destination.subview(at, bytes).copy_from(line.subview(uint64_t{x} * bytes, bytes))) [[unlikely]] return Nv30Status::BadArgument;
      }
    }
  }
  return Nv30Status::Ok;
}

}  // namespace hardware::nv_nv30
