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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringTexture.hpp"

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringStruct.hpp"
#include "Utility/StringView.hpp"

namespace hardware::nv_turing {

namespace {

constexpr uint32_t kSourceZero = 0, kSourceOneInt = 6, kSourceOneFloat = 7;

bool srgb_format(const NvTuringFormatInfo& info) { return StringView(info.name).contains(StringView("_SRGB")); }

// The constant "one" the format's table row uses: IN_ONE_FLOAT when its first type is SNORM, UNORM or FLOAT (the Swizzle legend).
uint32_t format_one(const NvTuringFormatInfo& info) {
  const uint8_t t = info.types_v1[0];
  return (t == 1 || t == 2 || t == 7) ? kSourceOneFloat : kSourceOneInt;
}

// X/Y/Z/W_SOURCE for output channel `c`: the view's component through the format's swizzle.
uint32_t compose_source(const NvTuringFormatInfo& info, NvTuringSwizzle s) {
  switch (s) {
    case NvTuringSwizzle::R: return info.swizzle[0];
    case NvTuringSwizzle::G: return info.swizzle[1];
    case NvTuringSwizzle::B: return info.swizzle[2];
    case NvTuringSwizzle::A: return info.swizzle[3];
    case NvTuringSwizzle::Zero: return kSourceZero;
    case NvTuringSwizzle::One: return format_one(info);
  }
  return kSourceZero;
}

uint32_t channel_type(const NvTuringFormatInfo& info, uint32_t channel) {
  return channel < info.type_count ? info.types_v1[channel] : info.types_v1[0];
}

bool format_usable(const NvTuringFormatInfo& info, bool allow_tegra) {
  return info.min_hw != NvTuringFormatMinHw::TegraOnly || allow_tegra;
}

void zero(ArrayView<uint32_t> out) {
  for (uint32_t& word : out) word = 0;
}

// MULTI_SAMPLE_COUNT for a sample count (the values are the same in both header versions).
Optional<uint32_t> sample_mode(uint32_t samples, NvTuringSampleLayout layout) {
  namespace m = desc::texhead_bl::multi_sample_count;
  const bool d3d = layout == NvTuringSampleLayout::Direct3D;
  switch (samples) {
    case 1: return m::kMode1x1;
    case 2: return d3d ? m::kMode2x1D3d : m::kMode2x1;
    case 4: return m::kMode2x2;
    case 8: return d3d ? m::kMode4x2D3d : m::kMode4x2;
    case 16: return m::kMode4x4;
    default: return {};
  }
}

struct Extent {
  uint32_t width_m1, height_m1, depth_m1, max_mip, view_min, view_max, ms_mode;
};

// The checks both header versions share, and the extent fields.
bool image_extent(const NvTuringImageView& v, Extent* e) {
  if (v.width == 0 || v.height == 0 || v.depth_or_layers == 0 || v.levels == 0 || v.levels > 16) [[unlikely]] return false;
  if (v.level_count == 0 || v.base_level >= v.levels || v.level_count > v.levels - v.base_level) [[unlikely]] return false;
  uint32_t depth = v.depth_or_layers;
  switch (v.type) {
    case NvTuringTextureType::OneD:
    case NvTuringTextureType::OneDArray:
      if (v.height != 1) [[unlikely]] return false;
      if (v.type == NvTuringTextureType::OneD && depth != 1) [[unlikely]] return false;
      break;
    case NvTuringTextureType::TwoD:
    case NvTuringTextureType::TwoDNoMipmap:
      if (depth != 1) [[unlikely]] return false;
      break;
    case NvTuringTextureType::TwoDArray:
    case NvTuringTextureType::ThreeD:
      break;
    case NvTuringTextureType::Cubemap:
      if (depth != 6 || v.width != v.height) [[unlikely]] return false;
      depth = 1;
      break;
    case NvTuringTextureType::CubemapArray:
      if (depth % 6 != 0 || v.width != v.height) [[unlikely]] return false;
      depth /= 6;
      break;
    case NvTuringTextureType::OneDBuffer:
      return false;   // buffers take nv_turing_buffer_header
  }
  if (v.samples != 1 && v.type != NvTuringTextureType::TwoD && v.type != NvTuringTextureType::TwoDArray &&
      v.type != NvTuringTextureType::TwoDNoMipmap) [[unlikely]] {
    return false;
  }
  if (v.samples != 1 && v.levels != 1) [[unlikely]] return false;
  const Optional<uint32_t> mode = sample_mode(v.samples, v.sample_layout);
  if (!mode.has_value()) [[unlikely]] return false;
  e->width_m1 = v.width - 1;
  e->height_m1 = v.height - 1;
  e->depth_m1 = depth - 1;
  e->max_mip = v.levels - 1;
  e->view_min = v.base_level;
  e->view_max = v.base_level + v.level_count - 1;
  e->ms_mode = mode.value();
  return true;
}

bool pitch_ok(const NvTuringImageView& v) {
  return v.type == NvTuringTextureType::TwoDNoMipmap && v.levels == 1 && v.samples == 1 && (v.address & 0x1f) == 0 &&
         (v.pitch_bytes & 0x1f) == 0 && v.pitch_bytes != 0 && v.pitch_bytes < (1ull << 22);
}

bool image_v1(const NvTuringImageView& v, const NvTuringFormatInfo& info, const Extent& e, NvTuringStructWriter& w) {
  // TEXHEAD_BL and TEXHEAD_PITCH put the shared fields at the same bits; the generated tables are used per layout all the same, so a
  // difference in a later document would show up here and in the test.
  if (v.pitch_linear) {
    namespace t = desc::texhead_pitch;
    if (!pitch_ok(v)) [[unlikely]] return false;
    w.set(t::kComponents, info.components_v1);
    w.set(t::kRDataType, channel_type(info, 0));
    w.set(t::kGDataType, channel_type(info, 1));
    w.set(t::kBDataType, channel_type(info, 2));
    w.set(t::kADataType, channel_type(info, 3));
    w.set(t::kXSource, compose_source(info, v.swizzle[0]));
    w.set(t::kYSource, compose_source(info, v.swizzle[1]));
    w.set(t::kZSource, compose_source(info, v.swizzle[2]));
    w.set(t::kWSource, compose_source(info, v.swizzle[3]));
    w.set(t::kAddressBits31to5, (v.address >> 5) & 0x7ffffffu);
    w.set(t::kAddressBits48to32, v.address >> 32);
    w.set(t::kHeaderVersion, t::header_version::kSelectPitch);
    w.set(t::kPitchBits20to5, (v.pitch_bytes >> 5) & 0xffffu);
    w.set(t::kPitchBit21, (v.pitch_bytes >> 21) & 1u);
    w.set(t::kLodAnisoQuality, t::lod_aniso_quality::kLodQualityHigh);
    w.set(t::kLodIsoQuality, t::lod_iso_quality::kLodQualityHigh);
    w.set(t::kMaxMipLevel, 0);
    w.set(t::kWidthMinusOne, e.width_m1);
    w.set(t::kHeightMinusOne, e.height_m1 & 0xffffu);
    w.set(t::kHeightMinusOneBit16, e.height_m1 >> 16);
    w.set(t::kSRGBConversion, srgb_format(info) ? 1 : 0);
    w.set(t::kTextureType, t::texture_type::kTwoDNoMipmap);
    w.set(t::kSectorPromotion, t::sector_promotion::kNoPromotion);
    w.set(t::kBorderSize, t::border_size::kBorderSamplerColor);
    w.set(t::kNormalizedCoords, v.normalized_coordinates ? 1 : 0);
    w.set(t::kMultiSampleCount, e.ms_mode);
    w.set(t::kMinLodClamp, v.min_lod_clamp);
    return true;
  }
  namespace t = desc::texhead_bl;
  if ((v.address & 0x1ff) != 0 || !v.tiling.block_linear) [[unlikely]] return false;
  w.set(t::kComponents, info.components_v1);
  w.set(t::kRDataType, channel_type(info, 0));
  w.set(t::kGDataType, channel_type(info, 1));
  w.set(t::kBDataType, channel_type(info, 2));
  w.set(t::kADataType, channel_type(info, 3));
  w.set(t::kXSource, compose_source(info, v.swizzle[0]));
  w.set(t::kYSource, compose_source(info, v.swizzle[1]));
  w.set(t::kZSource, compose_source(info, v.swizzle[2]));
  w.set(t::kWSource, compose_source(info, v.swizzle[3]));
  w.set(t::kAddressBits31to9, (v.address >> 9) & 0x7fffffu);
  w.set(t::kAddressBits48to32, v.address >> 32);
  w.set(t::kHeaderVersion, t::header_version::kSelectBlocklinear);
  w.set(t::kGobsPerBlockWidth, t::gobs_per_block_width::kOneGob);
  w.set(t::kGobsPerBlockHeight, v.tiling.y_log2);
  w.set(t::kGobsPerBlockDepth, v.tiling.z_log2);
  w.set(t::kTileWidthInGobs, v.tiling.x_log2);
  w.set(t::kLodAnisoQuality, t::lod_aniso_quality::kLodQualityHigh);
  w.set(t::kLodIsoQuality, t::lod_iso_quality::kLodQualityHigh);
  w.set(t::kMaxMipLevel, e.max_mip);
  w.set(t::kWidthMinusOne, e.width_m1);
  w.set(t::kHeightMinusOne, e.height_m1 & 0xffffu);
  w.set(t::kHeightMinusOneBit16, e.height_m1 >> 16);
  w.set(t::kDepthMinusOne, e.depth_m1 & 0x3fffu);
  w.set(t::kDepthMinusOneBit14, e.depth_m1 >> 14);
  w.set(t::kSRGBConversion, srgb_format(info) ? 1 : 0);
  w.set(t::kTextureType, static_cast<uint32_t>(v.type));
  w.set(t::kSectorPromotion, t::sector_promotion::kNoPromotion);
  w.set(t::kBorderSize, t::border_size::kBorderSamplerColor);
  w.set(t::kNormalizedCoords, v.normalized_coordinates ? 1 : 0);
  w.set(t::kResViewMinMipLevel, e.view_min);
  w.set(t::kResViewMaxMipLevel, e.view_max);
  w.set(t::kMultiSampleCount, e.ms_mode);
  w.set(t::kMinLodClamp, v.min_lod_clamp);
  return true;
}

bool image_v2(const NvTuringImageView& v, const NvTuringFormatInfo& info, const Extent& e, NvTuringStructWriter& w) {
  if (v.pitch_linear) {
    namespace t = desc::texhead_v2_pitch;
    if (!pitch_ok(v)) [[unlikely]] return false;
    w.set(t::kAddressBits31to5, (v.address >> 5) & 0x7ffffffu);
    w.set(t::kAddressBits56to32, v.address >> 32);
    w.set(t::kPitchBits21to5, v.pitch_bytes >> 5);
    w.set(t::kLodAnisoQuality, t::lod_aniso_quality::kLodQualityHigh);
    w.set(t::kLodIsoQuality, t::lod_iso_quality::kLodQualityHigh);
    w.set(t::kMaxMipLevel, 0);
    w.set(t::kXSource, compose_source(info, v.swizzle[0]));
    w.set(t::kYSource, compose_source(info, v.swizzle[1]));
    w.set(t::kZSource, compose_source(info, v.swizzle[2]));
    w.set(t::kWSource, compose_source(info, v.swizzle[3]));
    w.set(t::kDataType, info.type_v2);
    w.set(t::kComponents, info.components_v2);
    w.set(t::kHeaderVersion, t::header_version::kSelectPitchV2);
    w.set(t::kWidthMinusOne, e.width_m1);
    w.set(t::kNormalizedCoords, v.normalized_coordinates ? 1 : 0);
    w.set(t::kSRGBConversion, srgb_format(info) ? 1 : 0);
    w.set(t::kTextureType, t::texture_type::kTwoDNoMipmap);
    w.set(t::kSectorPromotion, t::sector_promotion::kNoPromotion);
    w.set(t::kBorderSource, t::border_source::kBorderColor);
    w.set(t::kHeightMinusOne, e.height_m1);
    w.set(t::kMultiSampleCount, e.ms_mode);
    w.set(t::kMinLodClamp, v.min_lod_clamp);
    return true;
  }
  namespace t = desc::texhead_v2_bl;
  if ((v.address & 0x1ff) != 0 || !v.tiling.block_linear) [[unlikely]] return false;
  w.set(t::kAddressBits31to9, (v.address >> 9) & 0x7fffffu);
  w.set(t::kAddressBits56to32, v.address >> 32);
  w.set(t::kGobsPerBlockWidth, t::gobs_per_block_width::kOneGob);
  w.set(t::kGobsPerBlockHeight, v.tiling.y_log2);
  w.set(t::kGobsPerBlockDepth, v.tiling.z_log2);
  w.set(t::kTileWidthInGobs, v.tiling.x_log2);
  w.set(t::kLodAnisoQuality, t::lod_aniso_quality::kLodQualityHigh);
  w.set(t::kLodIsoQuality, t::lod_iso_quality::kLodQualityHigh);
  w.set(t::kMaxMipLevel, e.max_mip);
  w.set(t::kXSource, compose_source(info, v.swizzle[0]));
  w.set(t::kYSource, compose_source(info, v.swizzle[1]));
  w.set(t::kZSource, compose_source(info, v.swizzle[2]));
  w.set(t::kWSource, compose_source(info, v.swizzle[3]));
  w.set(t::kDataType, info.type_v2);
  w.set(t::kComponents, info.components_v2);
  w.set(t::kHeaderVersion, t::header_version::kSelectBlocklinearV2);
  w.set(t::kWidthMinusOne, e.width_m1);
  w.set(t::kNormalizedCoords, v.normalized_coordinates ? 1 : 0);
  w.set(t::kSRGBConversion, srgb_format(info) ? 1 : 0);
  w.set(t::kTextureType, static_cast<uint32_t>(v.type));
  w.set(t::kSectorPromotion, t::sector_promotion::kNoPromotion);
  w.set(t::kBorderSource, t::border_source::kBorderColor);
  w.set(t::kHeightMinusOne, e.height_m1);
  w.set(t::kDepthMinusOne, e.depth_m1);
  w.set(t::kResViewMinMipLevel, e.view_min);
  w.set(t::kResViewMaxMipLevel, e.view_max);
  w.set(t::kMultiSampleCount, e.ms_mode);
  w.set(t::kMinLodClamp, v.min_lod_clamp);
  return true;
}

Optional<uint32_t> anisotropy_code(uint32_t requested) {
  namespace a = desc::texsamp::max_anisotropy;
  if (requested == 0 || requested > 16) return {};
  if (requested >= 16) return a::kAniso16To1;
  if (requested >= 12) return a::kAniso12To1;
  if (requested >= 10) return a::kAniso10To1;
  if (requested >= 8) return a::kAniso8To1;
  if (requested >= 6) return a::kAniso6To1;
  if (requested >= 4) return a::kAniso4To1;
  if (requested >= 2) return a::kAniso2To1;
  return a::kAniso1To1;
}

}  // namespace

const NvTuringFormatInfo& nv_turing_format_info(NvTuringFormat format) {
  const uint32_t index = static_cast<uint32_t>(format);
  return kNvTuringFormats[index < kNvTuringFormatCount ? index : 0];
}

Optional<NvTuringFormat> nv_turing_find_format(const char* name) {
  if (name == nullptr) [[unlikely]] return {};
  const StringView wanted(name);
  for (uint32_t i = 0; i < kNvTuringFormatCount; ++i) {
    if (StringView(kNvTuringFormats[i].name) == wanted) return static_cast<NvTuringFormat>(i);
  }
  return {};
}

bool nv_turing_image_header(uint16_t threed_class, const NvTuringImageView& view, ArrayView<uint32_t> out) {
  if (out.size() < kNvTuringDescriptorWords) [[unlikely]] return false;
  ArrayView<uint32_t> words = out.first(kNvTuringDescriptorWords);
  zero(words);
  if (static_cast<uint32_t>(view.format) >= kNvTuringFormatCount) [[unlikely]] return false;
  const NvTuringFormatInfo& info = nv_turing_format_info(view.format);
  if ((info.caps & (kNvTuringFormatTexture | kNvTuringFormatStorage)) == 0 || !format_usable(info, view.allow_tegra_formats)) [[unlikely]] {
    return false;
  }
  Extent extent{};
  if (!image_extent(view, &extent)) [[unlikely]] return false;
  NvTuringStructWriter writer(words);
  const bool built = nv_turing_texture_header_v2(threed_class) ? image_v2(view, info, extent, writer) : image_v1(view, info, extent, writer);
  if (!built || !writer.ok()) [[unlikely]] {
    zero(words);
    return false;
  }
  return true;
}

bool nv_turing_buffer_header(uint16_t threed_class, const NvTuringBufferView& view, ArrayView<uint32_t> out) {
  if (out.size() < kNvTuringDescriptorWords) [[unlikely]] return false;
  ArrayView<uint32_t> words = out.first(kNvTuringDescriptorWords);
  zero(words);
  if (static_cast<uint32_t>(view.format) >= kNvTuringFormatCount || view.elements == 0) [[unlikely]] return false;
  const NvTuringFormatInfo& info = nv_turing_format_info(view.format);
  if ((info.caps & kNvTuringFormatBuffer) == 0) [[unlikely]] return false;
  NvTuringStructWriter w(words);
  const uint32_t width_m1 = view.elements - 1;
  if (nv_turing_texture_header_v2(threed_class)) {
    namespace t = desc::texhead_v2_1drt;
    if (info.components_1d_raw == 0) [[unlikely]] return false;
    w.set(t::kAddressBits31to0, view.address & 0xffffffffu);
    w.set(t::kAddressBits63to32, view.address >> 32);
    w.set(t::kWidthMinusOne, width_m1);
    w.set(t::kXSource, compose_source(info, view.swizzle[0]));
    w.set(t::kYSource, compose_source(info, view.swizzle[1]));
    w.set(t::kZSource, compose_source(info, view.swizzle[2]));
    w.set(t::kWSource, compose_source(info, view.swizzle[3]));
    w.set(t::kDataType, info.type_v2);
    w.set(t::kComponents, info.components_1d_raw);
    w.set(t::kSectorPromotion, t::sector_promotion::kNoPromotion);
    w.set(t::kHeaderVersion, t::header_version::kSelectOneDRawTyped);
  } else {
    namespace t = desc::texhead_1d;
    w.set(t::kComponents, info.components_v1);
    w.set(t::kRDataType, channel_type(info, 0));
    w.set(t::kGDataType, channel_type(info, 1));
    w.set(t::kBDataType, channel_type(info, 2));
    w.set(t::kADataType, channel_type(info, 3));
    w.set(t::kXSource, compose_source(info, view.swizzle[0]));
    w.set(t::kYSource, compose_source(info, view.swizzle[1]));
    w.set(t::kZSource, compose_source(info, view.swizzle[2]));
    w.set(t::kWSource, compose_source(info, view.swizzle[3]));
    w.set(t::kAddressBits31to0, view.address & 0xffffffffu);
    w.set(t::kAddressBits48to32, view.address >> 32);
    w.set(t::kHeaderVersion, t::header_version::kSelectOneDBuffer);
    w.set(t::kWidthMinusOneBits31to16, width_m1 >> 16);
    w.set(t::kWidthMinusOneBits15to0, width_m1 & 0xffffu);
    w.set(t::kSRGBConversion, srgb_format(info) ? 1 : 0);
    w.set(t::kTextureType, t::texture_type::kOneDBuffer);
    w.set(t::kSectorPromotion, t::sector_promotion::kNoPromotion);
  }
  if (!w.ok()) [[unlikely]] {
    zero(words);
    return false;
  }
  return true;
}

void nv_turing_null_descriptor(ArrayView<uint32_t> out) {
  zero(out.size() < kNvTuringDescriptorWords ? out : out.first(kNvTuringDescriptorWords));
}

bool nv_turing_sampler(const NvTuringSamplerDesc& d, ArrayView<uint32_t> out) {
  namespace s = desc::texsamp;
  if (out.size() < kNvTuringDescriptorWords) [[unlikely]] return false;
  ArrayView<uint32_t> words = out.first(kNvTuringDescriptorWords);
  zero(words);
  const Optional<uint32_t> aniso = anisotropy_code(d.max_anisotropy);
  if (!aniso.has_value()) [[unlikely]] return false;
  NvTuringStructWriter w(words);
  w.set(s::kAddressU, static_cast<uint32_t>(d.address_u));
  w.set(s::kAddressV, static_cast<uint32_t>(d.address_v));
  w.set(s::kAddressP, static_cast<uint32_t>(d.address_p));
  w.set(s::kDepthCompare, d.compare ? 1 : 0);
  w.set(s::kDepthCompareFunc, static_cast<uint32_t>(d.compare_func));
  w.set(s::kSRGBConversion, d.srgb_conversion ? 1 : 0);
  w.set(s::kMaxAnisotropy, aniso.value());
  w.set(s::kMagFilter, d.mag == NvTuringFilter::Linear ? s::mag_filter::kMagLinear : s::mag_filter::kMagPoint);
  uint32_t min = d.min == NvTuringFilter::Linear ? s::min_filter::kMinLinear : s::min_filter::kMinPoint;
  if (d.max_anisotropy > 1) min = s::min_filter::kMinAniso;
  w.set(s::kMinFilter, min);
  const uint32_t mip = d.mip == NvTuringMipFilter::None ? s::mip_filter::kMipNone
                       : d.mip == NvTuringMipFilter::Nearest ? s::mip_filter::kMipPoint : s::mip_filter::kMipLinear;
  w.set(s::kMipFilter, mip);
  w.set(s::kCubemapInterfaceFiltering,
        d.seamless_cube ? s::cubemap_interface_filtering::kAutoSpanSeam : s::cubemap_interface_filtering::kUseWrap);
  w.set(s::kReductionFilter, static_cast<uint32_t>(d.reduction));
  w.set(s::kMipLodBias, d.lod_bias);
  w.set(s::kFloatCoordNormalization, d.unnormalized ? s::float_coord_normalization::kForceUnnormalizedCoords
                                                    : s::float_coord_normalization::kUseHeaderSetting);
  w.set(s::kMinLodClamp, d.min_lod);
  w.set(s::kMaxLodClamp, d.max_lod);
  w.set(s::kSRGBBorderColorR, d.srgb_border[0]);
  w.set(s::kSRGBBorderColorG, d.srgb_border[1]);
  w.set(s::kSRGBBorderColorB, d.srgb_border[2]);
  w.set(s::kBorderColorR, d.border[0]);
  w.set(s::kBorderColorG, d.border[1]);
  w.set(s::kBorderColorB, d.border[2]);
  w.set(s::kBorderColorA, d.border[3]);
  if (!w.ok()) [[unlikely]] {
    zero(words);
    return false;
  }
  return true;
}

Optional<uint32_t> nv_turing_texture_handle(uint32_t header_index, uint32_t sampler_index) {
  if (header_index > 0xfffffu || sampler_index > 0xfffu) [[unlikely]] return {};
  return (sampler_index << 20) | header_index;
}

}  // namespace hardware::nv_turing
