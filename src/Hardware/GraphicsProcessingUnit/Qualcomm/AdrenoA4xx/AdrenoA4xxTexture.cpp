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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxTexture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxState.hpp"

namespace hardware::adreno_a4xx {

using formats::ApiFormat;
using formats::FormatGroup;

namespace {

constexpr uint64_t kFourGiB = uint64_t{1} << 32;

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
constexpr uint32_t minify(uint32_t size, uint32_t level) {
  const uint32_t v = level < 32 ? size >> level : 0;
  return v ? v : 1;
}
constexpr uint32_t log2_pow2(uint32_t value) { return value ? 31u - static_cast<uint32_t>(__builtin_clz(value)) : 0; }

bool starts_with(StringView name, StringView prefix) { return name.starts_with(prefix); }

// Reads "WxH" after "ASTC_" (both 4-12).
FormatBlock astc_block(StringView name) {
  FormatBlock block;
  block.bytes = 16;
  uint32_t values[2] = {0, 0};
  uint32_t which = 0;
  for (uint64_t i = 5; i < name.size() && which < 2; ++i) {
    const char c = name[i];
    if (static_cast<uint32_t>(c - '0') < 10) {
      values[which] = values[which] * 10 + static_cast<uint32_t>(c - '0');
    } else if (c == 'x') {
      ++which;
    } else {
      break;
    }
  }
  block.width = static_cast<uint8_t>(values[0]);
  block.height = static_cast<uint8_t>(values[1]);
  return block;
}

bool is_cube(TextureType type) { return type == TextureType::Cube || type == TextureType::CubeArray; }
bool is_array(TextureType type) { return type == TextureType::Tex1DArray || type == TextureType::Tex2DArray || is_cube(type); }
bool is_1d(TextureType type) { return type == TextureType::Tex1D || type == TextureType::Tex1DArray; }

uint32_t hardware_type(TextureType type) {
  switch (type) {
    case TextureType::Tex1D:
    case TextureType::Tex1DArray: return enums::a4xx_tex_type::kA4xxTex1d;
    case TextureType::Tex2D:
    case TextureType::Tex2DArray:
    case TextureType::Rectangle: return enums::a4xx_tex_type::kA4xxTex2d;
    case TextureType::Cube:
    case TextureType::CubeArray: return enums::a4xx_tex_type::kA4xxTexCube;
    case TextureType::Tex3D: return enums::a4xx_tex_type::kA4xxTex3d;
  }
  return enums::a4xx_tex_type::kA4xxTex2d;
}

// Which view types a surface type accepts.
bool view_fits(TextureType surface, TextureType view) {
  switch (surface) {
    case TextureType::Tex1D:
    case TextureType::Tex1DArray: return is_1d(view);
    case TextureType::Tex2D:
    case TextureType::Tex2DArray:
    case TextureType::Rectangle: return view == TextureType::Tex2D || view == TextureType::Tex2DArray || view == TextureType::Rectangle;
    case TextureType::Cube:
    case TextureType::CubeArray:
      return view == TextureType::Tex2D || view == TextureType::Tex2DArray || view == TextureType::Cube || view == TextureType::CubeArray;
    case TextureType::Tex3D: return view == TextureType::Tex3D;
  }
  return false;
}

struct CheckedView {
  const SurfaceLayout* layout = nullptr;
  TextureFormat format;
  formats::ApiFormat api = ApiFormat::R8G8B8A8_UNORM;
  uint32_t base = 0;   // the view's address: level and first layer applied
};

// The checks every view-based descriptor shares.
bool check_view(const TextureView& view, CheckedView& out) {
  const SurfaceLayout* layout = view.layout;
  if (!layout) [[unlikely]] return false;
  const SurfaceRequest& r = layout->request;
  const ApiFormat api = view.format ? *view.format : r.format;
  const Optional<TextureFormat> format = texture_format(api);
  if (!format) [[unlikely]] return false;
  const FormatBlock block = format_block(api);
  if (block.bytes != layout->block.bytes || block.width != layout->block.width || block.height != layout->block.height) [[unlikely]] return false;
  if ((view.address & (kBaseAlignment - 1)) != 0) [[unlikely]] return false;
  if (view.first_level > view.last_level || view.last_level >= r.levels) [[unlikely]] return false;
  if (!view_fits(r.type, view.type)) [[unlikely]] return false;
  for (const uint8_t s : view.swizzle) {
    if (s > enums::a4xx_tex_swiz::kA4xxTexOne) [[unlikely]] return false;
  }
  uint32_t first_layer = 0;
  if (view.type != TextureType::Tex3D) {
    if (view.layer_count == 0 || view.first_layer >= r.layers || view.layer_count > r.layers - view.first_layer) [[unlikely]] return false;
    const bool cube = is_cube(view.type);
    if (cube && view.layer_count % 6 != 0) [[unlikely]] return false;
    if (!is_array(view.type) && view.layer_count != 1) [[unlikely]] return false;
    if (view.type == TextureType::Cube && view.layer_count != 6) [[unlikely]] return false;
    first_layer = view.first_layer;
  }
  const Optional<uint32_t> offset = surface_offset(*layout, view.first_level, first_layer);
  if (!offset) [[unlikely]] return false;
  if (uint64_t{view.address} + *offset + layout->levels[view.first_level].size > kFourGiB) [[unlikely]] return false;
  out.layout = layout;
  out.format = *format;
  out.api = api;
  out.base = view.address + *offset;
  return true;
}

uint32_t swizzle_dword(const uint8_t (&swizzle)[4]) {
  return reg::kTexConst0_SwizX.place(swizzle[0]) | reg::kTexConst0_SwizY.place(swizzle[1]) | reg::kTexConst0_SwizZ.place(swizzle[2]) |
         reg::kTexConst0_SwizW.place(swizzle[3]);
}

void build_descriptor(const TextureView& view, const CheckedView& checked, const TextureFormat& format, const uint8_t (&swizzle)[4],
                      uint32_t (&out)[8]) {
  const SurfaceLayout& layout = *checked.layout;
  const LevelLayout& base = layout.levels[view.first_level];
  const bool srgb = format.srgb && view.srgb_decode;
  out[0] = (srgb ? reg::kTexConst0_Srgb.place(1) : 0) | swizzle_dword(swizzle) | reg::kTexConst0_Miplvls.place(view.last_level - view.first_level) |
           reg::kTexConst0_Fmt.place(format.format) | reg::kTexConst0_Type.place(hardware_type(view.type));
  out[1] = reg::kTexConst1_Width.place(base.width) | reg::kTexConst1_Height.place(base.height);
  out[2] = reg::kTexConst2_Pitchalign.place(log2_pow2(cpp_power_of_two(layout.block.bytes))) | reg::kTexConst2_Pitch.place(base.pitch) |
           reg::kTexConst2_Swap.place(format.swap);
  out[3] = 0;
  out[4] = checked.base & reg::kTexConst4_Base.mask();
  if (view.type == TextureType::Tex3D) {
    out[3] = reg::kTexConst3_Depth.place(base.depth) | reg::kTexConst3_Layersz.place(base.slice_size >> reg::kTexConst3_LayerszShift);
    // The resource's last level, in a 4-bit field (it holds 0xf000 or less once the keep rule applies).
    out[4] |= reg::kTexConst4_Layersz.place(layout.levels[layout.request.levels - 1].slice_size >> reg::kTexConst4_LayerszShift);
  } else if (is_array(view.type)) {
    const uint32_t depth = is_cube(view.type) ? view.layer_count / 6 : view.layer_count;
    out[3] = reg::kTexConst3_Depth.place(depth) | reg::kTexConst3_Layersz.place(layout.layer_stride >> reg::kTexConst3_LayerszShift);
  }
  out[5] = out[6] = out[7] = 0;
}

// The section 16 gather replacement: integer texture codes to the UNORM (8/16-bit channels) or FLOAT (32-bit) code of the same layout.
uint8_t gather_code(uint8_t code) {
  namespace t = enums::a4xx_tex_fmt;
  switch (code) {
    case t::kTfmt48Uint: case t::kTfmt48Sint: return t::kTfmt48Unorm;
    case t::kTfmt488Uint: case t::kTfmt488Sint: return t::kTfmt488Unorm;
    case t::kTfmt48888Uint: case t::kTfmt48888Sint: return t::kTfmt48888Unorm;
    case t::kTfmt41010102Uint: return t::kTfmt41010102Unorm;
    case t::kTfmt416Uint: case t::kTfmt416Sint: return t::kTfmt416Unorm;
    case t::kTfmt41616Uint: case t::kTfmt41616Sint: return t::kTfmt41616Unorm;
    case t::kTfmt416161616Uint: case t::kTfmt416161616Sint: return t::kTfmt416161616Unorm;
    case t::kTfmt432Uint: case t::kTfmt432Sint: return t::kTfmt432Float;
    case t::kTfmt43232Uint: case t::kTfmt43232Sint: return t::kTfmt43232Float;
    case t::kTfmt4323232Uint: case t::kTfmt4323232Sint: return t::kTfmt4323232Float;
    case t::kTfmt432323232Uint: case t::kTfmt432323232Sint: return t::kTfmt432323232Float;
    default: return code;
  }
}

constexpr uint8_t kIdentitySwizzle[4] = {0, 1, 2, 3};

bool is_nan32(uint32_t value) { return (value & 0x7f800000u) == 0x7f800000u && (value & 0x007fffffu) != 0; }

// min(value, 0.125) for a binary32 (negative values stay, the fixed conversion saturates them to 0).
uint32_t clamp_eighth(uint32_t value) {
  constexpr uint32_t kEighth = 0x3e000000u;   // 0.125
  const bool negative = (value >> 31) != 0;
  return !negative && value > kEighth ? kEighth : value;
}

}  // namespace

uint32_t cpp_power_of_two(uint32_t cpp) {
  if (cpp <= 1) return 1;
  return uint32_t{1} << (32 - __builtin_clz(cpp - 1));
}

FormatBlock format_block(ApiFormat format) {
  const formats::FormatEntry& e = format_entry(format);
  const StringView name(e.name);
  FormatBlock block;
  switch (e.group) {
    case FormatGroup::Bits8: block.bytes = 1; break;
    case FormatGroup::Bits16: block.bytes = 2; break;
    case FormatGroup::Bits24: block.bytes = 3; break;
    case FormatGroup::Bits32: block.bytes = 4; break;
    case FormatGroup::Bits48: block.bytes = 6; break;
    case FormatGroup::Bits64: block.bytes = 8; break;
    case FormatGroup::Bits96: block.bytes = 12; break;
    case FormatGroup::Bits128: block.bytes = 16; break;
    case FormatGroup::Compressed: {
      if (starts_with(name, "ASTC_")) return astc_block(name);
      block.width = block.height = 4;
      const bool eight = starts_with(name, "ETC1_") || name == "ETC2_RGB8" || name == "ETC2_SRGB8" || name == "ETC2_RGB8A1" ||
                         name == "ETC2_SRGB8A1" || starts_with(name, "ETC2_R11_") || starts_with(name, "DXT1_") ||
                         starts_with(name, "RGTC1_") || starts_with(name, "LATC1_");
      block.bytes = eight ? 8 : 16;
      return block;
    }
  }
  // The table groups Z16 with the 32-bit formats; X32_S8X24 samples the separate 8-bit stencil plane.
  if (format == ApiFormat::Z16_UNORM) block.bytes = 2;
  if (format == ApiFormat::X32_S8X24_UINT) block.bytes = 1;
  return block;
}

bool layout_surface(const SurfaceRequest& request, SurfaceLayout& out) {
  out = SurfaceLayout{};
  const formats::FormatEntry& entry = format_entry(request.format);
  if (entry.texture == formats::kNone && entry.color == formats::kNone) [[unlikely]] return false;
  const FormatBlock block = format_block(request.format);
  if (block.bytes == 0 || block.width == 0 || block.height == 0) [[unlikely]] return false;
  const TextureType type = request.type;
  if (request.width == 0 || request.height == 0 || request.depth == 0 || request.layers == 0 || request.levels == 0) [[unlikely]] return false;
  if (request.width > kMaxDimension || request.height > kMaxDimension || request.depth > kMaxLayers || request.layers > kMaxLayers) [[unlikely]]
    return false;
  if (is_1d(type) && request.height != 1) [[unlikely]] return false;
  if (type != TextureType::Tex3D && request.depth != 1) [[unlikely]] return false;
  if (!is_array(type) && request.layers != 1) [[unlikely]] return false;
  if (type == TextureType::Cube && request.layers != 6) [[unlikely]] return false;
  if (is_cube(type) && (request.layers % 6 != 0 || request.width != request.height)) [[unlikely]] return false;
  if (type == TextureType::Rectangle && request.levels != 1) [[unlikely]] return false;
  uint32_t largest = request.width > request.height ? request.width : request.height;
  if (type == TextureType::Tex3D && request.depth > largest) largest = request.depth;
  const uint32_t chain = log2_pow2(largest) + 1;
  if (request.levels > chain || request.levels > kMaxLevels) [[unlikely]] return false;

  out.request = request;
  out.block = block;
  out.pitch_alignment = cpp_power_of_two(block.bytes) << 5;
  const bool level_first = type == TextureType::Tex3D;
  uint64_t offset = 0;
  for (uint32_t l = 0; l < request.levels; ++l) {
    LevelLayout& level = out.levels[l];
    level.width = minify(request.width, l);
    level.height = minify(request.height, l);
    level.depth = level_first ? minify(request.depth, l) : 1;
    const uint64_t blocks_x = (uint64_t{level.width} + block.width - 1) / block.width;
    const uint64_t blocks_y = (uint64_t{level.height} + block.height - 1) / block.height;
    const uint64_t pitch = align_up(blocks_x * block.bytes, out.pitch_alignment);
    if (pitch >= (uint64_t{1} << reg::kTexConst2_Pitch.bits)) [[unlikely]] return false;
    level.pitch = static_cast<uint32_t>(pitch);
    level.rows = static_cast<uint32_t>(blocks_y);
    uint64_t slice = pitch * blocks_y;
    if (level_first) {
      // 3D: 4 KiB aligned slices; from level 2 a level keeps the previous slice size once that is 0xf000 or less (9).
      const bool keep = l >= 2 && out.levels[l - 1].slice_size <= kSliceKeepThreshold;
      slice = keep ? out.levels[l - 1].slice_size : align_up(slice, kLayerAlignment);
    }
    if (slice >= kFourGiB) [[unlikely]] return false;
    level.slice_size = static_cast<uint32_t>(slice);
    const uint64_t size = slice * level.depth;
    if (offset + size > kFourGiB) [[unlikely]] return false;
    level.offset = static_cast<uint32_t>(offset);
    level.size = static_cast<uint32_t>(size);
    offset += size;
  }
  const uint64_t stride = align_up(offset, kLayerAlignment);
  const uint64_t total = stride * request.layers;
  if (stride >= kFourGiB || total > kFourGiB - kLayerAlignment) [[unlikely]] return false;
  out.layer_stride = static_cast<uint32_t>(stride);
  out.total_size = static_cast<uint32_t>(total);
  return true;
}

Optional<uint32_t> surface_offset(const SurfaceLayout& layout, uint32_t level, uint32_t layer) {
  const SurfaceRequest& r = layout.request;
  if (level >= r.levels) [[unlikely]] return Optional<uint32_t>();
  const LevelLayout& l = layout.levels[level];
  if (layout.level_first()) {
    if (layer >= l.depth) [[unlikely]] return Optional<uint32_t>();
    return l.offset + layer * l.slice_size;
  }
  if (layer >= r.layers) [[unlikely]] return Optional<uint32_t>();
  return layer * layout.layer_stride + l.offset;
}

bool texture_descriptor(const TextureView& view, uint32_t (&out)[8]) {
  CheckedView checked;
  if (!check_view(view, checked)) [[unlikely]] return false;
  build_descriptor(view, checked, checked.format, view.swizzle, out);
  return true;
}

bool gather_descriptor(const TextureView& view, uint32_t (&out)[8]) {
  CheckedView checked;
  if (!check_view(view, checked)) [[unlikely]] return false;
  TextureFormat format = checked.format;
  format.format = gather_code(format.format);
  build_descriptor(view, checked, format, kIdentitySwizzle, out);
  return true;
}

bool is_astc_srgb(ApiFormat format) {
  const StringView name(format_entry(format).name);
  return starts_with(name, "ASTC_") && format_entry(format).srgb;
}

bool astc_srgb_alpha_descriptor(const TextureView& view, uint32_t (&out)[8]) {
  CheckedView checked;
  if (!check_view(view, checked)) [[unlikely]] return false;
  if (!is_astc_srgb(checked.api)) [[unlikely]] return false;
  TextureFormat format = checked.format;
  format.srgb = false;
  build_descriptor(view, checked, format, view.swizzle, out);
  return true;
}

bool buffer_texture_descriptor(const BufferView& view, uint32_t (&out)[8]) {
  const Optional<TextureFormat> format = texture_format(view.format);
  if (!format) [[unlikely]] return false;
  const FormatBlock block = format_block(view.format);
  if (block.width != 1 || block.height != 1 || block.bytes == 0) [[unlikely]] return false;
  for (const uint8_t s : view.swizzle) {
    if (s > enums::a4xx_tex_swiz::kA4xxTexOne) [[unlikely]] return false;
  }
  if (view.range == 0 || view.range % block.bytes != 0) [[unlikely]] return false;
  const uint32_t elements = view.range / block.bytes;
  if (elements > kMaxTexelBufferElements) [[unlikely]] return false;
  const uint64_t base = uint64_t{view.address} + view.offset;
  if (base + view.range > kFourGiB || (base & (kBaseAlignment - 1)) != 0) [[unlikely]] return false;
  out[0] = (format->srgb ? reg::kTexConst0_Srgb.place(1) : 0) | swizzle_dword(view.swizzle) | reg::kTexConst0_Fmt.place(format->format) |
           reg::kTexConst0_Type.place(enums::a4xx_tex_type::kA4xxTexBuffer);
  out[1] = reg::kTexConst1_Width.place(elements & 0x7fff) | reg::kTexConst1_Height.place(elements >> 15);
  out[2] = reg::kTexConst2_Buffer.place(1) | reg::kTexConst2_Swap.place(format->swap);
  out[3] = 0;
  out[4] = static_cast<uint32_t>(base) & reg::kTexConst4_Base.mask();
  out[5] = out[6] = out[7] = 0;
  return true;
}

uint32_t anisotropy_code(uint32_t max_anisotropy) {
  uint32_t half = max_anisotropy / 2;
  half = half > 8 ? 8 : half;
  return half ? 32u - static_cast<uint32_t>(__builtin_clz(half)) : 0;
}

bool sampler_descriptor(const SamplerDesc& desc, uint32_t (&out)[2]) {
  if (desc.max_anisotropy == 0 || desc.max_anisotropy > 16 || desc.compare_func > 7) [[unlikely]] return false;
  if (is_nan32(desc.lod_bias) || is_nan32(desc.min_lod) || is_nan32(desc.max_lod)) [[unlikely]] return false;
  const bool aniso = desc.max_anisotropy > 1;
  const auto filter = [aniso](Filter f) -> uint32_t {
    if (f == Filter::Nearest) return enums::a4xx_tex_filter::kA4xxTexNearest;
    return aniso ? enums::a4xx_tex_filter::kA4xxTexAniso : enums::a4xx_tex_filter::kA4xxTexLinear;
  };
  const bool mipmapped = desc.mip != MipFilter::None;
  out[0] = reg::kTexSamp0_MipfilterLinearNear.place(desc.mip == MipFilter::Linear) | reg::kTexSamp0_XyMag.place(filter(desc.mag)) |
           reg::kTexSamp0_XyMin.place(filter(desc.min)) | reg::kTexSamp0_WrapS.place(static_cast<uint32_t>(desc.wrap_s)) |
           reg::kTexSamp0_WrapT.place(static_cast<uint32_t>(desc.wrap_t)) | reg::kTexSamp0_WrapR.place(static_cast<uint32_t>(desc.wrap_r)) |
           reg::kTexSamp0_Aniso.place(anisotropy_code(desc.max_anisotropy)) |
           reg::kTexSamp0_LodBias.place(float_to_fixed(desc.lod_bias, reg::kTexSamp0_LodBias.bits, 8, true));
  const uint32_t min_lod = mipmapped ? desc.min_lod : clamp_eighth(desc.min_lod);
  const uint32_t max_lod = mipmapped ? desc.max_lod : clamp_eighth(desc.max_lod);
  out[1] = (desc.compare ? reg::kTexSamp1_CompareFunc.place(desc.compare_func) : 0) |
           (desc.seamless_cube ? 0 : reg::kTexSamp1_Cubemapseamlessfiltoff.place(1)) | reg::kTexSamp1_UnnormCoords.place(desc.unnormalized) |
           reg::kTexSamp1_MaxLod.place(float_to_fixed(max_lod, reg::kTexSamp1_MaxLod.bits, 8, false)) |
           reg::kTexSamp1_MinLod.place(float_to_fixed(min_lod, reg::kTexSamp1_MinLod.bits, 8, false));
  return true;
}

void border_color_entry(ApiFormat format, const uint32_t (&color)[4], uint8_t (&out)[kBorderColorBytes]) {
  for (uint8_t& b : out) b = 0;
  const formats::FormatEntry& e = format_entry(format);
  const StringView name(e.name);
  // The memory channels in name order (gallium names list channels from the first byte or the lowest bits), up to the first '_'.
  int8_t slot_of[4] = {-1, -1, -1, -1};   // API component -> slot
  const bool stencil_only = format == ApiFormat::X24S8_UINT || format == ApiFormat::X32_S8X24_UINT || format == ApiFormat::S8_UINT;
  if (stencil_only) {
    slot_of[0] = 0;
  } else {
    int8_t slot = 0;
    for (uint64_t i = 0; i < name.size() && name[i] != '_' && slot < 4; ++i) {
      const char c = name[i];
      if (static_cast<uint32_t>(c - '0') < 10) continue;
      switch (c) {
        case 'R': case 'Z': slot_of[0] = slot; break;
        case 'G': slot_of[1] = slot; break;
        case 'B': slot_of[2] = slot; break;
        case 'A': slot_of[3] = slot; break;
        case 'L': slot_of[0] = slot_of[1] = slot_of[2] = slot; break;
        case 'I': slot_of[0] = slot_of[1] = slot_of[2] = slot_of[3] = slot; break;
        case 'E': continue;   // the shared exponent of R9G9B9E5 is not a channel
        default: break;       // X: padding
      }
      ++slot;
    }
    // Compressed formats ("ETC2_RGB8", "DXT1_RGBA", ...) carry no channel prefix: RGBA order.
    if (e.group == FormatGroup::Compressed) {
      for (int8_t j = 0; j < 4; ++j) slot_of[j] = j;
    }
  }
  const auto put16 = [&out](uint32_t at, uint32_t v) {
    out[at] = static_cast<uint8_t>(v);
    out[at + 1] = static_cast<uint8_t>(v >> 8);
  };
  const auto put32 = [&out](uint32_t at, uint32_t v) {
    for (uint32_t b = 0; b < 4; ++b) out[at + b] = static_cast<uint8_t>(v >> (8 * b));
  };
  const bool integer = e.pure_integer;
  // In API component order, so that a later component mapped to the same slot wins (luminance takes blue, intensity alpha).
  for (uint32_t j = 0; j < 4; ++j) {
    if (slot_of[j] < 0) continue;
    const uint32_t s = static_cast<uint32_t>(slot_of[j]);
    if (integer) {
      put16(16 + 2 * s, color[j] & 0xffff);
      put32(48 + 4 * s, color[j]);
    } else {
      put16(0 + 2 * s, float_to_half(color[j]));
      put32(32 + 4 * s, color[j]);
    }
  }
}

bool storage_buffer_descriptor(uint32_t address, uint32_t bytes, uint32_t (&part0)[4], uint32_t (&part1)[2]) {
  if ((address & (kBaseAlignment - 1)) != 0 || bytes % 4 != 0 || uint64_t{address} + bytes > kFourGiB) [[unlikely]] return false;
  const uint32_t dwords = bytes / 4;
  part0[0] = address & reg::kSsbo00_Base.mask();
  part0[1] = part0[2] = part0[3] = 0;
  part1[0] = reg::kSsbo10_Width.place(dwords & 0xffff);
  part1[1] = reg::kSsbo11_Height.place(dwords >> 16);
  return true;
}

bool storage_image_descriptor(const TextureView& view, uint32_t (&part0)[4], uint32_t (&part1)[2]) {
  CheckedView checked;
  if (!check_view(view, checked)) [[unlikely]] return false;
  if (view.first_level != view.last_level) [[unlikely]] return false;   // an image is one level
  const SurfaceLayout& layout = *checked.layout;
  const LevelLayout& level = layout.levels[view.first_level];
  const uint32_t cpp = layout.block.bytes;
  uint32_t pitch = level.pitch, array_pitch = 0, width = level.width, height = level.height, depth = 1;
  if (view.type == TextureType::Tex3D) {
    array_pitch = level.slice_size;
    depth = level.depth;
  } else if (view.type == TextureType::Tex1DArray) {
    // A 1D array is a 2D image: one row per layer, the layer pitch as the row pitch.
    pitch = layout.layer_stride;
    height = view.layer_count;
    array_pitch = layout.layer_stride;
  } else {
    array_pitch = layout.layer_stride;
    depth = is_array(view.type) ? view.layer_count : 1;
  }
  if (pitch >= (uint32_t{1} << reg::kSsbo01_Pitch.bits) || width > 0xffff || height > 0xffff) [[unlikely]] return false;
  part0[0] = checked.base & reg::kSsbo00_Base.mask();
  part0[1] = reg::kSsbo01_Pitch.place(pitch);
  part0[2] = reg::kSsbo02_ArrayPitch.place(array_pitch >> reg::kSsbo02_ArrayPitchShift);
  part0[3] = reg::kSsbo03_Cpp.place(cpp);
  part1[0] = reg::kSsbo10_Cpp.place(cpp) | reg::kSsbo10_Fmt.place(checked.format.format) | reg::kSsbo10_Width.place(width);
  part1[1] = reg::kSsbo11_Height.place(height) | reg::kSsbo11_Depth.place(depth);
  return true;
}

bool storage_buffer_image_descriptor(const BufferView& view, uint32_t (&part0)[4], uint32_t (&part1)[2]) {
  const Optional<TextureFormat> format = texture_format(view.format);
  if (!format) [[unlikely]] return false;
  const FormatBlock block = format_block(view.format);
  if (block.width != 1 || block.height != 1 || block.bytes == 0) [[unlikely]] return false;
  if (view.range == 0 || view.range % block.bytes != 0) [[unlikely]] return false;
  const uint32_t elements = view.range / block.bytes;
  if (elements > kMaxTexelBufferElements) [[unlikely]] return false;
  const uint64_t base = uint64_t{view.address} + view.offset;
  if (base + view.range > kFourGiB || (base & (kBaseAlignment - 1)) != 0) [[unlikely]] return false;
  part0[0] = static_cast<uint32_t>(base) & reg::kSsbo00_Base.mask();
  part0[1] = part0[2] = 0;
  part0[3] = reg::kSsbo03_Cpp.place(block.bytes);
  part1[0] = reg::kSsbo10_Cpp.place(block.bytes) | reg::kSsbo10_Fmt.place(format->format) | reg::kSsbo10_Width.place(elements & 0xffff);
  part1[1] = reg::kSsbo11_Height.place(elements >> 16);
  return true;
}

}  // namespace hardware::adreno_a4xx
