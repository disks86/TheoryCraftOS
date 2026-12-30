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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xSurface.hpp"

namespace hardware::amd_navi1x {

namespace {

using st::Field;
namespace d = st::desc;
namespace fmt = st::en::Gfx10Format;

constexpr bool fits(Field f, uint64_t value) { return value <= (f.mask() >> f.shift); }

uint32_t put(Field f, uint64_t value, bool& ok) {
  ok &= fits(f, value);
  return f.place(static_cast<uint32_t>(value));
}

constexpr uint64_t kAddressLimit = uint64_t{1} << 48;
constexpr uint32_t kLastBufferFormat = fmt::kGfx10Format32323232Float;   // 77: the buffer formats are 0..77
constexpr uint32_t kMaxImageExtent = 16384;    // width - 1 and height - 1 are 14 bits
constexpr uint32_t kMaxLayer = 8191;           // DEPTH and BASE_ARRAY are 13 bits
constexpr uint32_t kMaxLevels = 16;            // BASE_LEVEL, LAST_LEVEL and MAX_MIP are 4 bits

static_assert(d::kSqBufRsrcWord3 == 3 && d::kSqImgRsrcWord7 == 7 && d::kSqImgSampWord3 == 3, "descriptor word indices");
static_assert(d::kSqImgRsrcWord1_Format.shift == 20 && d::kSqImgRsrcWord1_Format.bits == 9, "11.8: 9-bit GFX10 image format");
static_assert(fmt::kGfx10Format32Float == 22 && fmt::kGfx10Format32FloatClamp == 140, "11.8 upgraded depth format");

bool sel_valid(uint8_t s) { return s <= sel::kOne || (s >= sel::kX && s <= sel::kW); }

uint32_t swizzle_bits(const ComponentSwizzle& s, Field x, Field y, Field z, Field w) {
  return x.place(s.x) | y.place(s.y) | z.place(s.z) | w.place(s.w);
}

bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

bool is_msaa(ImageType type) { return type == ImageType::k2DMsaa || type == ImageType::k2DMsaaArray; }

}  // namespace

bool swizzle_valid(const ComponentSwizzle& swizzle) {
  return sel_valid(swizzle.x) && sel_valid(swizzle.y) && sel_valid(swizzle.z) && sel_valid(swizzle.w);
}

// --- buffer ---------------------------------------------------------------------------------------------------------------------------

bool buffer_descriptor(const BufferDescriptorSetup& setup, BufferDescriptor* out) {
  if (out == nullptr || setup.address >= kAddressLimit || !swizzle_valid(setup.swizzle)) [[unlikely]] return false;
  if (setup.format > kLastBufferFormat) [[unlikely]] return false;
  bool ok = true;
  BufferDescriptor desc;
  desc.words[d::kSqBufRsrcWord0] = static_cast<uint32_t>(setup.address);
  desc.words[d::kSqBufRsrcWord1] = put(d::kSqBufRsrcWord1_BaseAddressHi, setup.address >> 32, ok) |
                                   put(d::kSqBufRsrcWord1_Stride, setup.stride, ok) |
                                   put(d::kSqBufRsrcWord1_CacheSwizzle, setup.cache_swizzle, ok) |
                                   put(d::kSqBufRsrcWord1_SwizzleEnable, setup.swizzle_enable, ok);
  desc.words[d::kSqBufRsrcWord2] = setup.num_records;
  desc.words[d::kSqBufRsrcWord3] =
      swizzle_bits(setup.swizzle, d::kSqBufRsrcWord3_DstSelX, d::kSqBufRsrcWord3_DstSelY, d::kSqBufRsrcWord3_DstSelZ,
                   d::kSqBufRsrcWord3_DstSelW) |
      put(d::kSqBufRsrcWord3_Format, setup.format, ok) | put(d::kSqBufRsrcWord3_IndexStride, setup.index_stride, ok) |
      put(d::kSqBufRsrcWord3_AddTidEnable, setup.add_tid, ok) | put(d::kSqBufRsrcWord3_ResourceLevel, 1, ok) |
      put(d::kSqBufRsrcWord3_OobSelect, static_cast<uint32_t>(setup.oob), ok) |
      put(d::kSqBufRsrcWord3_Type, kBufferTypeBuffer, ok);
  if (!ok) [[unlikely]] return false;
  *out = desc;
  return true;
}

Optional<uint32_t> buffer_records(uint64_t size_bytes, uint32_t stride) {
  const uint64_t records = stride != 0 ? size_bytes / stride : size_bytes;
  if (records > 0xFFFFFFFFull) [[unlikely]] return {};
  return static_cast<uint32_t>(records);
}

// --- image ----------------------------------------------------------------------------------------------------------------------------

bool image_descriptor(const ImageDescriptorSetup& s, ImageDescriptor* out) {
  if (out == nullptr || s.address >= kAddressLimit || s.address % 256 != 0) [[unlikely]] return false;
  const uint64_t base = s.address >> 8;
  if ((base & s.tile_swizzle) != 0 || s.tile_swizzle > 0xFFu) [[unlikely]] return false;
  if (s.width == 0 || s.height == 0 || s.width > kMaxImageExtent || s.height > kMaxImageExtent) [[unlikely]] return false;
  if (s.first_layer > s.last_layer || s.last_layer > kMaxLayer) [[unlikely]] return false;
  if (s.type == ImageType::k3D && (s.depth == 0 || s.depth - 1 > kMaxLayer)) [[unlikely]] return false;
  if (s.type < ImageType::k1D || s.type > ImageType::k2DMsaaArray) [[unlikely]] return false;
  if (!swizzle_valid(s.swizzle) || !swizzle_info(s.sw_mode) || s.bc_swizzle > st::en::SqImgRsrcWord3BcSwizzle::kBcSwizzleYxwz)
      [[unlikely]] {
    return false;
  }
  // Levels: a multisampled image has BASE_LEVEL 0 and LAST_LEVEL = MAX_MIP = log2(samples).
  const bool msaa = is_msaa(s.type);
  if (msaa != (s.samples_log2 != 0) || s.samples_log2 > 4) [[unlikely]] return false;
  uint32_t base_level = s.base_level, last_level = s.last_level, max_mip = s.levels - 1;
  if (msaa) {
    base_level = 0;
    last_level = s.samples_log2;
    max_mip = s.samples_log2;
    if (s.levels != 1) [[unlikely]] return false;
  } else if (s.levels == 0 || s.levels > kMaxLevels || base_level > last_level || last_level >= s.levels) [[unlikely]] {
    return false;
  }
  uint32_t format = s.format;
  if (s.upgraded_depth && format == fmt::kGfx10Format32Float) format = fmt::kGfx10Format32FloatClamp;
  // MIN_LOD: the minimum level in 1/256 units, held to the 12-bit field.
  const uint32_t min_lod = s.min_lod > d::kSqImgRsrcWord1_MinLod.mask() >> d::kSqImgRsrcWord1_MinLod.shift
                               ? d::kSqImgRsrcWord1_MinLod.mask() >> d::kSqImgRsrcWord1_MinLod.shift
                               : s.min_lod;
  const uint32_t width_m1 = s.width - 1;
  // DEPTH: depth - 1 for a 3D image, the last layer otherwise.
  const uint32_t depth_field = s.type == ImageType::k3D ? s.depth - 1 : s.last_layer;

  bool ok = true;
  ImageDescriptor desc;
  desc.words[d::kSqImgRsrcWord0] = static_cast<uint32_t>(base) | s.tile_swizzle;
  desc.words[d::kSqImgRsrcWord1] = put(d::kSqImgRsrcWord1_BaseAddressHi, s.address >> 40, ok) |
                                   put(d::kSqImgRsrcWord1_MinLod, min_lod, ok) | put(d::kSqImgRsrcWord1_Format, format, ok) |
                                   put(d::kSqImgRsrcWord1_WidthLo, width_m1 & 3u, ok);
  desc.words[d::kSqImgRsrcWord2] = put(d::kSqImgRsrcWord2_WidthHi, width_m1 >> 2, ok) |
                                   put(d::kSqImgRsrcWord2_Height, s.height - 1, ok) | put(d::kSqImgRsrcWord2_ResourceLevel, 1, ok);
  desc.words[d::kSqImgRsrcWord3] =
      swizzle_bits(s.swizzle, d::kSqImgRsrcWord3_DstSelX, d::kSqImgRsrcWord3_DstSelY, d::kSqImgRsrcWord3_DstSelZ,
                   d::kSqImgRsrcWord3_DstSelW) |
      put(d::kSqImgRsrcWord3_BaseLevel, base_level, ok) | put(d::kSqImgRsrcWord3_LastLevel, last_level, ok) |
      put(d::kSqImgRsrcWord3_SwMode, s.sw_mode, ok) | put(d::kSqImgRsrcWord3_BcSwizzle, s.bc_swizzle, ok) |
      put(d::kSqImgRsrcWord3_Type, static_cast<uint32_t>(s.type), ok);
  desc.words[d::kSqImgRsrcWord4] = put(d::kSqImgRsrcWord4_Depth, depth_field, ok) | put(d::kSqImgRsrcWord4_BaseArray, s.first_layer, ok);
  desc.words[d::kSqImgRsrcWord5] = put(d::kSqImgRsrcWord5_ArrayPitch, s.array_pitch, ok) |
                                   put(d::kSqImgRsrcWord5_MaxMip, max_mip, ok) | put(d::kSqImgRsrcWord5_PerfMod, kImagePerfMod, ok);
  if (s.metadata != ImageMetadata::kNone) {
    if (s.metadata_address >= kAddressLimit || s.metadata_address % 256 != 0 || !power_of_two(s.metadata_alignment) ||
        s.metadata_alignment < 256) [[unlikely]] {
      return false;
    }
    // The tile swizzle shifted to a byte address and limited to the metadata alignment.
    const uint64_t meta = s.metadata_address | ((uint64_t{s.tile_swizzle} << 8) & (s.metadata_alignment - 1));
    uint32_t word6 = put(d::kSqImgRsrcWord6_CompressionEn, 1, ok) |
                     put(d::kSqImgRsrcWord6_MetaPipeAligned, s.metadata_pipe_aligned, ok) |
                     put(d::kSqImgRsrcWord6_MetaDataAddressLo, (meta >> 8) & 0xFFu, ok);
    if (s.metadata == ImageMetadata::kDcc) {
      word6 |= put(d::kSqImgRsrcWord6_MaxUncompressedBlockSize, kMaxUncompressedBlock256, ok) |
               put(d::kSqImgRsrcWord6_MaxCompressedBlockSize, s.dcc_max_compressed_block, ok) |
               put(d::kSqImgRsrcWord6_AlphaIsOnMsb, s.alpha_is_on_msb, ok);
      ok &= s.dcc_max_compressed_block <= kMaxUncompressedBlock256;
    }
    desc.words[d::kSqImgRsrcWord6] = word6;
    desc.words[d::kSqImgRsrcWord7] = static_cast<uint32_t>(meta >> 16);
  }
  if (!ok) [[unlikely]] return false;
  *out = desc;
  return true;
}

// --- FMASK ----------------------------------------------------------------------------------------------------------------------------

Optional<uint32_t> fmask_format(uint32_t samples_log2, uint32_t fragments_log2) {
  // [samples_log2 - 1][fragments_log2]: the FMASKn_Sx_Fy codes of GFX10_FORMAT; 0 where the pair does not exist.
  static constexpr uint32_t kCodes[4][4] = {
      {fmt::kGfx10FormatFmask8S2F1, fmt::kGfx10FormatFmask8S2F2, 0, 0},
      {fmt::kGfx10FormatFmask8S4F1, fmt::kGfx10FormatFmask8S4F2, fmt::kGfx10FormatFmask8S4F4, 0},
      {fmt::kGfx10FormatFmask8S8F1, fmt::kGfx10FormatFmask16S8F2, fmt::kGfx10FormatFmask32S8F4, fmt::kGfx10FormatFmask32S8F8},
      {fmt::kGfx10FormatFmask16S16F1, fmt::kGfx10FormatFmask32S16F2, fmt::kGfx10FormatFmask64S16F4, fmt::kGfx10FormatFmask64S16F8},
  };
  if (samples_log2 - 1 >= 4 || fragments_log2 >= 4) [[unlikely]] return {};
  const uint32_t code = kCodes[samples_log2 - 1][fragments_log2];
  if (code == 0) [[unlikely]] return {};
  return code;
}

bool fmask_descriptor(const FmaskDescriptorSetup& s, ImageDescriptor* out) {
  const Optional<uint32_t> format = fmask_format(s.samples_log2, s.fragments_log2);
  if (!format) [[unlikely]] return false;
  ImageDescriptorSetup image;
  image.address = s.address;
  image.tile_swizzle = s.tile_swizzle;
  image.format = *format;
  image.type = s.array ? ImageType::k2DArray : ImageType::k2D;
  image.width = s.width;
  image.height = s.height;
  image.first_layer = s.first_layer;
  image.last_layer = s.last_layer;
  image.sw_mode = s.sw_mode;
  // The shader reads the FMASK word of a pixel as one component.
  image.swizzle = {sel::kX, sel::kX, sel::kX, sel::kX};
  return image_descriptor(image, out);
}

// --- sampler --------------------------------------------------------------------------------------------------------------------------

uint32_t sampler_lod(int32_t lod_fixed) {
  constexpr int32_t kMax = 0xFFF;
  return static_cast<uint32_t>(lod_fixed < 0 ? 0 : (lod_fixed > kMax ? kMax : lod_fixed));
}

uint32_t sampler_lod_bias(int32_t bias_fixed) {
  constexpr int32_t kMin = -(1 << 13), kMax = (1 << 13) - 1;
  const int32_t clamped = bias_fixed < kMin ? kMin : (bias_fixed > kMax ? kMax : bias_fixed);
  return static_cast<uint32_t>(clamped) & 0x3FFFu;
}

bool sampler_descriptor(const SamplerSetup& s, SamplerDescriptor* out) {
  if (out == nullptr || s.max_aniso_log2 > 4 || s.reduction > ReductionMode::kMax) [[unlikely]] return false;
  if (s.border_color_index != 0 && s.border_color != BorderColor::kTable) [[unlikely]] return false;
  if (s.mag_filter > TexFilter::kLinear || s.min_filter > TexFilter::kLinear || s.z_filter > MipFilter::kLinear ||
      s.mip_filter > MipFilter::kLinear) [[unlikely]] {
    return false;
  }
  // GFX10: anisotropic filtering takes the anisotropic XY filters explicitly.
  const bool aniso = s.max_aniso_log2 != 0;
  const uint32_t mag = static_cast<uint32_t>(s.mag_filter) + (aniso ? kXyFilterAnisoPoint : 0);
  const uint32_t min = static_cast<uint32_t>(s.min_filter) + (aniso ? kXyFilterAnisoPoint : 0);

  bool ok = true;
  SamplerDescriptor desc;
  desc.words[d::kSqImgSampWord0] =
      put(d::kSqImgSampWord0_ClampX, s.wrap_x, ok) | put(d::kSqImgSampWord0_ClampY, s.wrap_y, ok) |
      put(d::kSqImgSampWord0_ClampZ, s.wrap_z, ok) | put(d::kSqImgSampWord0_MaxAnisoRatio, s.max_aniso_log2, ok) |
      put(d::kSqImgSampWord0_DepthCompareFunc, s.depth_compare, ok) |
      put(d::kSqImgSampWord0_ForceUnnormalized, s.unnormalized, ok) |
      put(d::kSqImgSampWord0_AnisoThreshold, s.aniso_threshold, ok) | put(d::kSqImgSampWord0_McCoordTrunc, s.mc_coord_trunc, ok) |
      put(d::kSqImgSampWord0_ForceDegamma, s.force_degamma, ok) | put(d::kSqImgSampWord0_AnisoBias, s.aniso_bias, ok) |
      put(d::kSqImgSampWord0_TruncCoord, s.trunc_coord, ok) | put(d::kSqImgSampWord0_DisableCubeWrap, s.disable_cube_wrap, ok) |
      put(d::kSqImgSampWord0_FilterMode, static_cast<uint32_t>(s.reduction), ok) |
      put(d::kSqImgSampWord0_SkipDegamma, s.skip_degamma, ok);
  desc.words[d::kSqImgSampWord1] = put(d::kSqImgSampWord1_MinLod, sampler_lod(s.min_lod), ok) |
                                   put(d::kSqImgSampWord1_MaxLod, sampler_lod(s.max_lod), ok) |
                                   put(d::kSqImgSampWord1_PerfMip, s.perf_mip, ok) | put(d::kSqImgSampWord1_PerfZ, s.perf_z, ok);
  desc.words[d::kSqImgSampWord2] =
      put(d::kSqImgSampWord2_LodBias, sampler_lod_bias(s.lod_bias), ok) | put(d::kSqImgSampWord2_LodBiasSec, s.lod_bias_sec, ok) |
      put(d::kSqImgSampWord2_XyMagFilter, mag, ok) | put(d::kSqImgSampWord2_XyMinFilter, min, ok) |
      put(d::kSqImgSampWord2_ZFilter, static_cast<uint32_t>(s.z_filter), ok) |
      put(d::kSqImgSampWord2_MipFilter, static_cast<uint32_t>(s.mip_filter), ok) |
      put(d::kSqImgSampWord2_MipPointPreclamp, s.mip_point_preclamp, ok) |
      put(d::kSqImgSampWord2_AnisoOverride, s.aniso_override, ok) | put(d::kSqImgSampWord2_BlendZeroPrt, s.blend_zero_prt, ok);
  desc.words[d::kSqImgSampWord3] = put(d::kSqImgSampWord3_BorderColorPtr, s.border_color_index, ok) |
                                   put(d::kSqImgSampWord3_BorderColorType, static_cast<uint32_t>(s.border_color), ok);
  if (!ok) [[unlikely]] return false;
  *out = desc;
  return true;
}

}  // namespace hardware::amd_navi1x
