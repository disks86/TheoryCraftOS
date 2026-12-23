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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"

namespace hardware::adreno_a2xx {

namespace {

namespace sf = reg::e::a2xx_sq_surfaceformat;
namespace cx = reg::e::a2xx_colorformatx;
constexpr uint8_t kUnsigned = reg::e::sq_tex_sign::kSqTexSignUnsigned;
constexpr uint8_t kSigned = reg::e::sq_tex_sign::kSqTexSignSigned;
constexpr uint8_t kFrac = reg::e::sq_tex_num_format::kSqTexNumFormatFrac;
constexpr uint8_t kInt = reg::e::sq_tex_num_format::kSqTexNumFormatInt;
constexpr uint8_t kNone = 0xFF;

// [size class: 8, 16, 32 bits][channels - 1]: the format, or kNone. The three-channel entries are the four-channel format; use() limits them.
constexpr uint8_t kIntegerFormats[3][4] = {
    {sf::kFmt8, sf::kFmt8_8, sf::kFmt8_8_8_8, sf::kFmt8_8_8_8},
    {sf::kFmt16, sf::kFmt16_16, sf::kFmt16_16_16_16, sf::kFmt16_16_16_16},
    {sf::kFmt32, sf::kFmt32_32, sf::kFmt32_32_32_32, sf::kFmt32_32_32_32},
};
constexpr uint8_t kFloatFormats[3][4] = {
    {kNone, kNone, kNone, kNone},
    {sf::kFmt16Float, sf::kFmt16_16Float, sf::kFmt16_16_16_16Float, sf::kFmt16_16_16_16Float},
    {sf::kFmt32Float, sf::kFmt32_32Float, sf::kFmt32_32_32Float, sf::kFmt32_32_32_32Float},
};

constexpr RenderTargetFormat kRenderTargets[kColorFormatCount] = {
    {cx::kColorx8, 0, 1, sf::kFmt8, kUnsigned, false},                                  // R8
    {cx::kColorx8_8, 0, 2, sf::kFmt8_8, kUnsigned, false},                              // R8G8
    {cx::kColorx2_3_3, 1, 1, sf::kFmt2_3_3, kUnsigned, true},                           // B2G3R3
    {cx::kColorx5_6_5, 1, 2, sf::kFmt5_6_5, kUnsigned, false},                          // B5G6R5
    {cx::kColorx1_5_5_5, 1, 2, sf::kFmt1_5_5_5, kUnsigned, false},                      // B5G5R5A1
    {cx::kColorx4_4_4_4, 1, 2, sf::kFmt4_4_4_4, kUnsigned, false},                      // B4G4R4A4
    {cx::kColorx8_8_8_8, 1, 4, sf::kFmt8_8_8_8, kUnsigned, false},                      // B8G8R8A8
    {cx::kColorx8_8_8_8, 0, 4, sf::kFmt8_8_8_8, kUnsigned, false},                      // R8G8B8A8
    {cx::kColorxS8_8_8_8, 0, 4, sf::kFmt8_8_8_8, kSigned, true},                        // R8G8B8A8 signed normalized
    {cx::kColorx16Float, 0, 2, sf::kFmt16Float, kUnsigned, false},                      // R16 float
    {cx::kColorx16_16Float, 0, 4, sf::kFmt16_16Float, kUnsigned, false},                // R16G16 float
    {cx::kColorx16_16_16_16Float, 0, 8, sf::kFmt16_16_16_16Float, kUnsigned, false},    // R16G16B16A16 float
    {cx::kColorx32Float, 0, 4, sf::kFmt32Float, kUnsigned, false},                      // R32 float
    {cx::kColorx32_32Float, 0, 8, sf::kFmt32_32Float, kUnsigned, false},                // R32G32 float
    {cx::kColorx32_32_32_32Float, 0, 16, sf::kFmt32_32_32_32Float, kUnsigned, false},   // R32G32B32A32 float
};

constexpr PackedFetchFormat packed(uint8_t format, uint8_t channels, uint8_t block_w, uint8_t block_h, uint8_t block_bytes) {
  PackedFetchFormat p;
  p.fetch.format = format;
  p.fetch.sign = kUnsigned;
  p.fetch.num_format = kFrac;
  p.fetch.bytes = block_bytes;
  p.fetch.channels = channels;
  p.block_width = block_w;
  p.block_height = block_h;
  p.block_bytes = block_bytes;
  return p;
}
constexpr PackedFetchFormat kPacked[] = {
    packed(sf::kFmt4_4_4_4, 4, 1, 1, 2),       packed(sf::kFmt1_5_5_5, 4, 1, 1, 2),        packed(sf::kFmt5_6_5, 3, 1, 1, 2),
    packed(sf::kFmt2_10_10_10, 4, 1, 1, 4),    packed(sf::kFmt24_8, 2, 1, 1, 4),           packed(sf::kFmt2_3_3, 3, 1, 1, 1),
    packed(sf::kFmtEtc1Rgb, 3, 4, 4, 8),       packed(sf::kFmtDxt1, 4, 4, 4, 8),           packed(sf::kFmtDxt2_3, 4, 4, 4, 16),
    packed(sf::kFmtDxt4_5, 4, 4, 4, 16),       packed(sf::kFmtAtiTc555_565Rgb, 3, 4, 4, 8), packed(sf::kFmtAtiTc555_565Rgba, 4, 4, 4, 16),
    packed(sf::kFmtAtiTc555_565RgbaInterp, 4, 4, 4, 16), packed(sf::kFmtY1CrY0Cb, 3, 2, 1, 4), packed(sf::kFmtCrY1CbY0, 3, 2, 1, 4),
};
static_assert(sizeof(kPacked) / sizeof(kPacked[0]) == static_cast<uint32_t>(PackedFormat::Yuyv) + 1);

}  // namespace

Optional<FetchFormat> fetch_format(ChannelType type, uint32_t bits, uint32_t channels, FormatUse use) {
  const uint32_t size_class = bits == 8 ? 0u : bits == 16 ? 1u : bits == 32 ? 2u : 3u;
  if (size_class > 2 || channels < 1 || channels > 4) [[unlikely]] return {};
  if (type == ChannelType::Fixed16_16 && bits != 32) [[unlikely]] return {};
  const bool is_float = type == ChannelType::Float;
  const uint8_t format = (is_float ? kFloatFormats : kIntegerFormats)[size_class][channels - 1];
  if (format == kNone) [[unlikely]] return {};
  // Three channels: only FMT_32_32_32_FLOAT has a three-channel layout; the others are four-channel formats that vertex fetch alone may use.
  const bool real_three = is_float && bits == 32;
  if (channels == 3 && !real_three && use != FormatUse::Vertex) [[unlikely]] return {};
  FetchFormat f;
  f.format = format;
  const bool signed_data = type == ChannelType::Snorm || type == ChannelType::Sint || type == ChannelType::Fixed16_16;
  f.sign = signed_data ? kSigned : kUnsigned;
  const bool integer = type == ChannelType::Uint || type == ChannelType::Sint || type == ChannelType::Fixed16_16;
  f.num_format = integer ? kInt : kFrac;
  f.exp_adjust = static_cast<int8_t>(type == ChannelType::Fixed16_16 ? -16 : 0);
  const uint32_t fetched_channels = channels == 3 && !real_three ? 4u : channels;
  f.bytes = static_cast<uint8_t>(bits / 8 * fetched_channels);
  f.channels = static_cast<uint8_t>(channels);
  return f;
}

PackedFetchFormat packed_fetch_format(PackedFormat format) { return kPacked[static_cast<uint32_t>(format)]; }

RenderTargetFormat render_target_format(ColorFormat format) { return kRenderTargets[static_cast<uint32_t>(format)]; }

void color_format_swizzle(ColorFormat format, uint8_t (&swizzle)[4]) {
  namespace sw = reg::e::sq_tex_swiz;
  uint8_t r = sw::kSqTexX, g = sw::kSqTexY, b = sw::kSqTexZ, a = sw::kSqTexW;
  switch (format) {
    case ColorFormat::R8:
    case ColorFormat::R16Float:
    case ColorFormat::R32Float:
      g = sw::kSqTexZero;
      b = sw::kSqTexZero;
      a = sw::kSqTexOne;
      break;
    case ColorFormat::R8G8:
    case ColorFormat::R16G16Float:
    case ColorFormat::R32G32Float:
      b = sw::kSqTexZero;
      a = sw::kSqTexOne;
      break;
    case ColorFormat::B5G6R5:
    case ColorFormat::B2G3R3:
      r = sw::kSqTexZ;
      b = sw::kSqTexX;
      a = sw::kSqTexOne;
      break;
    case ColorFormat::B5G5R5A1:
    case ColorFormat::B4G4R4A4:
    case ColorFormat::B8G8R8A8:
      r = sw::kSqTexZ;
      b = sw::kSqTexX;
      break;
    case ColorFormat::R8G8B8A8:
    case ColorFormat::R8G8B8A8Snorm:
    case ColorFormat::R16G16B16A16Float:
    case ColorFormat::R32G32B32A32Float:
      break;
  }
  swizzle[0] = r;
  swizzle[1] = g;
  swizzle[2] = b;
  swizzle[3] = a;
}

DepthTargetFormat depth_format(DepthFormat format) {
  namespace df = reg::e::adreno_rb_depth_format;
  return format == DepthFormat::D16 ? DepthTargetFormat{df::kDepthx16, 2, sf::kFmt16} : DepthTargetFormat{df::kDepthx24_8, 4, sf::kFmt24_8};
}

bool texture_constant(const TextureConstant& t, ArrayView<uint32_t> out) {
  if (out.size() < kTextureConstantDwords) [[unlikely]] return false;
  namespace f = reg;
  const auto fits = [](driver::RegisterField field, uint32_t value) { return value <= (field.mask() >> field.shift); };
  bool ok = t.width >= 1 && t.height >= 1 && t.depth >= 1;
  ok &= t.base_address % kLevelAlignBytes == 0 && t.mip_address % kLevelAlignBytes == 0;
  ok &= t.mip_max_level == 0 || t.mip_address != 0;
  ok &= t.mip_min_level <= t.mip_max_level;
  ok &= isa::surface_format_known(t.format.format);
  ok &= t.format.exp_adjust >= -32 && t.format.exp_adjust <= 31;
  ok &= t.lod_bias >= -512 && t.lod_bias <= 511;
  ok &= t.mag_filter <= 1 && t.min_filter <= 1 && t.mip_filter <= 2 && t.vol_mag_filter <= 1 && t.vol_min_filter <= 1;
  ok &= t.aniso_filter <= reg::e::sq_tex_aniso_filter::kSqTexAnisoFilterMax16_1;
  for (const uint8_t s : t.swizzle) ok &= s <= reg::e::sq_tex_swiz::kSqTexOne;
  ok &= fits(f::kSqTex0_Pitch, t.pitch_field) && fits(f::kSqTex0_ClampX, t.clamp_x) && fits(f::kSqTex0_ClampY, t.clamp_y) && fits(f::kSqTex0_ClampZ, t.clamp_z);
  ok &= fits(f::kSqTex0_SignX, t.format.sign) && fits(f::kSqTex3_NumFormat, t.format.num_format);
  ok &= fits(f::kSqTex4_MipMinLevel, t.mip_min_level) && fits(f::kSqTex4_MipMaxLevel, t.mip_max_level);
  ok &= fits(f::kSqTex5_BorderColor, t.border_color);

  uint32_t dword2 = 0;
  uint32_t dimension = 0;
  switch (t.kind) {
    case SurfaceKind::Texture1d:
      ok &= t.width <= kMaxTextureWidth1d && t.height == 1 && t.depth == 1;
      dword2 = f::kSqTex2_Tex1dWidth.place(t.width - 1);
      dimension = reg::e::sq_tex_dimension::kSqTexDimension1d;
      break;
    case SurfaceKind::Texture2d:
      ok &= t.width <= kMaxTextureWidth2d && t.height <= kMaxTextureWidth2d && t.depth == 1;
      dword2 = f::kSqTex2_Tex2dWidth.place(t.width - 1) | f::kSqTex2_Tex2dHeight.place(t.height - 1);
      dimension = reg::e::sq_tex_dimension::kSqTexDimension2d;
      break;
    case SurfaceKind::Cube:
      ok &= t.width <= kMaxTextureWidth2d && t.height == t.width && t.depth == 1;
      dword2 = f::kSqTex2_Tex2dWidth.place(t.width - 1) | f::kSqTex2_Tex2dHeight.place(t.height - 1) | f::kSqTex2_Tex2dDepth.place(kCubeDepthField);
      dimension = reg::e::sq_tex_dimension::kSqTexDimensionCube;
      break;
    case SurfaceKind::Texture3d:
      ok &= t.width <= kMaxTextureWidth3d && t.height <= kMaxTextureWidth3d && t.depth <= kMaxTextureDepth3d;
      dword2 = f::kSqTex2_Tex3dWidth.place(t.width - 1) | f::kSqTex2_Tex3dHeight.place(t.height - 1) | f::kSqTex2_Tex3dDepth.place(t.depth - 1);
      dimension = reg::e::sq_tex_dimension::kSqTexDimension3d;
      break;
  }
  if (!ok) [[unlikely]] return false;

  const uint32_t sign = t.format.sign;
  out[0] = f::kSqTex0_Type.place(reg::e::sq_tex_type::kSqTexTypeValidTexture) | f::kSqTex0_SignX.place(sign) | f::kSqTex0_SignY.place(sign) |
           f::kSqTex0_SignZ.place(sign) | f::kSqTex0_SignW.place(sign) | f::kSqTex0_ClampX.place(t.clamp_x) | f::kSqTex0_ClampY.place(t.clamp_y) |
           f::kSqTex0_ClampZ.place(t.clamp_z) | f::kSqTex0_Pitch.place(t.pitch_field) | f::kSqTex0_Tiled.place(t.tiled);
  out[1] = (t.base_address & f::kSqTex1_BaseAddress.mask()) | f::kSqTex1_ClampPolicy.place(reg::e::sq_tex_clamp_policy::kSqTexClampPolicyOgl) |
           f::kSqTex1_Format.place(t.format.format);
  out[2] = dword2;
  const uint32_t bias = t.mip_filter != reg::e::sq_tex_filter::kSqTexFilterBasemap ? static_cast<uint32_t>(t.lod_bias) & 0x3FFu : 0u;
  out[3] = f::kSqTex3_NumFormat.place(t.format.num_format) | f::kSqTex3_SwizX.place(t.swizzle[0]) | f::kSqTex3_SwizY.place(t.swizzle[1]) |
           f::kSqTex3_SwizZ.place(t.swizzle[2]) | f::kSqTex3_SwizW.place(t.swizzle[3]) |
           f::kSqTex3_ExpAdjust.place(static_cast<uint32_t>(t.format.exp_adjust) & 0x3Fu) | f::kSqTex3_XyMagFilter.place(t.mag_filter) |
           f::kSqTex3_XyMinFilter.place(t.min_filter) | f::kSqTex3_MipFilter.place(t.mip_filter) | f::kSqTex3_AnisoFilter.place(t.aniso_filter);
  out[4] = f::kSqTex4_MipMinLevel.place(t.mip_min_level) | f::kSqTex4_MipMaxLevel.place(t.mip_max_level) | f::kSqTex4_LodBias.place(bias) |
           f::kSqTex4_VolMagFilter.place(t.vol_mag_filter) | f::kSqTex4_VolMinFilter.place(t.vol_min_filter);
  out[5] = (t.mip_address & f::kSqTex5_MipAddress.mask()) | f::kSqTex5_Dimension.place(dimension) | f::kSqTex5_BorderColor.place(t.border_color);
  return true;
}

bool vertex_constant(uint32_t address, uint32_t size_bytes, ArrayView<uint32_t> out) {
  if (out.size() < kVertexConstantDwords) [[unlikely]] return false;
  if ((address & 3u) != 0 || (size_bytes & 3u) != 0 || size_bytes == 0 || size_bytes >= kMaxVertexBufferBytes) [[unlikely]] return false;
  out[0] = address | reg::e::sq_tex_type::kSqTexTypeValidBuffer;
  out[1] = size_bytes;   // SIZE [25:2] in dwords, ENDIAN [1:0] none: the byte size itself
  return true;
}

Optional<isa::VertexFetchFormat> vertex_attribute_fetch(ChannelType type, uint32_t bits, uint32_t channels, uint32_t stream, uint32_t stride,
                                                        uint32_t offset) {
  const Optional<FetchFormat> format = fetch_format(type, bits, channels, FormatUse::Vertex);
  if (!format || stream >= kMaxVertexStreams || stride > 0xFF || offset > 0x3FFFFF) [[unlikely]] return {};
  isa::VertexFetchFormat f;
  f.format = format.value().format;
  f.is_signed = format.value().sign == kSigned;
  f.integer = format.value().num_format == kInt;
  f.exp_adjust = format.value().exp_adjust;
  // Channels the format does not have: y and z read 0, w reads 1 (a three-channel attribute ignores the fourth fetched channel).
  f.dst_swizzle = isa::fetch_dst_swizzle(isa::kDstX, channels > 1 ? isa::kDstY : isa::kDstZero, channels > 2 ? isa::kDstZ : isa::kDstZero,
                                         channels > 3 ? isa::kDstW : isa::kDstOne);
  f.stride = static_cast<uint8_t>(stride);
  f.offset = offset;
  f.const_index = static_cast<uint8_t>(kFirstVertexStreamSlot + stream / 3);
  f.const_index_sel = static_cast<uint8_t>(stream % 3);
  return f;
}

}  // namespace hardware::adreno_a2xx
