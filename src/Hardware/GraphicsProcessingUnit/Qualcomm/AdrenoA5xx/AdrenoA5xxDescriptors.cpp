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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

namespace hardware::adreno_a5xx {

using adreno_cs::StreamWriter;
namespace e = enums;
namespace sb = penum::a4xx_state_block;
namespace st = penum::a4xx_state_type;

const char* descriptor_error_name(DescriptorError error) {
  switch (error) {
    case DescriptorError::None: return "none";
    case DescriptorError::BadArgument: return "bad argument";
    case DescriptorError::BadFormat: return "bad format";
    case DescriptorError::Stream: return "command stream";
  }
  return "?";
}

namespace {

DescriptorError finish(const StreamWriter& out) { return out.ok() ? DescriptorError::None : DescriptorError::Stream; }

constexpr uint32_t kFixed8One = 256;                  // 1.0 in 8.8 fixed point
constexpr uint32_t kNoMipLodLimit = kFixed8One / 8;   // 0.125 (11 "Samplers")
constexpr int32_t kLodBiasMin = -16 * 256, kLodBiasMax = 16 * 256 - 1;   // LOD_BIAS: 13 bits signed, 8 fractional
constexpr uint32_t kLodMax = 0xFFF;                   // MIN_LOD / MAX_LOD: 12 bits unsigned, 8 fractional

uint32_t wrap_field(Wrap wrap) {
  constexpr uint32_t kTable[] = {e::a5xx_tex_clamp::kA5xxTexRepeat, e::a5xx_tex_clamp::kA5xxTexClampToEdge, e::a5xx_tex_clamp::kA5xxTexMirrorRepeat,
                                 e::a5xx_tex_clamp::kA5xxTexClampToBorder, e::a5xx_tex_clamp::kA5xxTexMirrorClamp};
  return kTable[static_cast<uint32_t>(wrap)];
}

uint32_t aniso_field(uint8_t max_anisotropy) {
  return max_anisotropy >= 16 ? e::a5xx_tex_aniso::kA5xxTexAniso16
         : max_anisotropy >= 8 ? e::a5xx_tex_aniso::kA5xxTexAniso8
         : max_anisotropy >= 4 ? e::a5xx_tex_aniso::kA5xxTexAniso4
         : max_anisotropy >= 2 ? e::a5xx_tex_aniso::kA5xxTexAniso2
                               : e::a5xx_tex_aniso::kA5xxTexAniso1;
}

uint32_t texture_type(SurfaceKind kind) {
  return kind == SurfaceKind::Cube ? e::a5xx_tex_type::kA5xxTexCube : kind == SurfaceKind::Texture3D ? e::a5xx_tex_type::kA5xxTex3d : e::a5xx_tex_type::kA5xxTex2d;
}

uint32_t samples_field(uint8_t samples) {
  return samples == 4 ? e::a3xx_msaa_samples::kMsaaFour : samples == 2 ? e::a3xx_msaa_samples::kMsaaTwo : e::a3xx_msaa_samples::kMsaaOne;
}

void put16(ByteView out, uint32_t offset, uint32_t value) {
  out[offset] = static_cast<uint8_t>(value);
  out[offset + 1] = static_cast<uint8_t>(value >> 8);
}

void put32(ByteView out, uint32_t offset, uint32_t value) {
  put16(out, offset, value);
  put16(out, offset + 2, value >> 16);
}

// The magnitude of a finite, non-negative single below 1.0 times `scale`, rounded to nearest. `f32` has its sign cleared.
uint32_t scaled_fraction(uint32_t f32, uint32_t scale) {
  const uint32_t exp = f32 >> 23;
  const uint64_t mantissa = (f32 & 0x7FFFFF) | (exp != 0 ? 0x800000u : 0u);
  const uint32_t shift = exp != 0 ? 150 - exp : 149;   // value = mantissa * 2^-shift; shift >= 24 below 1.0
  if (shift >= 64) return 0;
  const uint64_t product = mantissa * scale;           // < 2^56
  return static_cast<uint32_t>((product + (uint64_t{1} << (shift - 1))) >> shift);
}

constexpr uint32_t kFloatOne = 0x3F800000u;

int64_t clamp64(int64_t value, int64_t lo, int64_t hi) { return value < lo ? lo : value > hi ? hi : value; }

}  // namespace

uint16_t float_to_half(uint32_t bits) {
  const uint32_t sign = (bits >> 16) & 0x8000u;
  const uint32_t exp = (bits >> 23) & 0xFF;
  const uint32_t mantissa = bits & 0x7FFFFF;
  if (exp == 0xFF) return static_cast<uint16_t>(sign | 0x7C00u | (mantissa != 0 ? 0x200u | (mantissa >> 13) : 0u));
  const int32_t e16 = static_cast<int32_t>(exp) - 127 + 15;
  if (e16 >= 31) return static_cast<uint16_t>(sign | 0x7C00u);
  if (e16 <= 0) {
    if (e16 < -10) return static_cast<uint16_t>(sign);
    const uint32_t m = mantissa | 0x800000u;
    const uint32_t shift = static_cast<uint32_t>(14 - e16);
    uint32_t h = m >> shift;
    const uint32_t rem = m & ((1u << shift) - 1), half = 1u << (shift - 1);
    h += (rem > half) | ((rem == half) & (h & 1));
    return static_cast<uint16_t>(sign | h);
  }
  uint32_t h = sign | (static_cast<uint32_t>(e16) << 10) | (mantissa >> 13);
  const uint32_t rem = mantissa & 0x1FFF;
  h += (rem > 0x1000) | ((rem == 0x1000) & (h & 1));   // a carry into the exponent gives the right result, up to infinity
  return static_cast<uint16_t>(h);
}

uint32_t float_to_unorm(uint32_t f32, uint32_t bits) {
  const uint32_t max = bits >= 32 ? 0xFFFFFFFFu : (1u << bits) - 1;
  const uint32_t magnitude = f32 & 0x7FFFFFFFu;
  if (magnitude > 0x7F800000u) return 0;                // NaN
  if ((f32 >> 31) != 0) return 0;                       // negative (and -0)
  if (magnitude >= kFloatOne) return max;
  return scaled_fraction(magnitude, max);
}

int32_t float_to_snorm(uint32_t f32, uint32_t bits) {
  const uint32_t max = bits >= 32 ? 0x7FFFFFFFu : (1u << (bits - 1)) - 1;
  const uint32_t magnitude = f32 & 0x7FFFFFFFu;
  if (magnitude > 0x7F800000u) return 0;
  const uint32_t value = magnitude >= kFloatOne ? max : scaled_fraction(magnitude, max);
  return (f32 >> 31) != 0 ? -static_cast<int32_t>(value) : static_cast<int32_t>(value);
}

// --- CP_LOAD_STATE4 ---

DescriptorError emit_load_state4(StreamWriter& out, uint32_t block, uint32_t type, uint32_t dst_offset, uint32_t units, ArrayView<const uint32_t> payload,
                                 uint64_t address) {
  using namespace packet::cp_load_state4;
  if (block > sb::kSb4CsSsbo || type > st::kSt4Ubo || dst_offset > kLoadStateMaxOffset || units == 0 || units > kLoadStateMaxUnits) [[unlikely]]
    return DescriptorError::BadArgument;
  const bool direct = !payload.empty();
  if (!direct && (address == 0 || (address & 3) != 0)) [[unlikely]] return DescriptorError::BadArgument;
  const uint32_t head[3] = {kDword0_DstOff.place(dst_offset) | kDword0_StateSrc.place(direct ? penum::a4xx_state_src::kSs4Direct : penum::a4xx_state_src::kSs4Indirect) |
                                kDword0_StateBlock.place(block) | kDword0_NumUnit.place(units),
                            kDword1_StateType.place(type) | (direct ? 0u : kDword1_ExtSrcAddr.place(static_cast<uint32_t>(address) >> 2)),
                            direct ? 0u : static_cast<uint32_t>(address >> 32)};
  out.packet_parts(op::kCpLoadState4, ArrayView<const uint32_t>(head, 3), payload);
  return finish(out);
}

uint32_t texture_block(ShaderStage stage) { return stage == ShaderStage::Vertex ? sb::kSb4VsTex : stage == ShaderStage::Fragment ? sb::kSb4FsTex : sb::kSb4CsTex; }
uint32_t ubo_block(ShaderStage stage) { return stage == ShaderStage::Compute ? sb::kSb4CsUbo : sb::kSb4Ubo; }
uint32_t ssbo_block(ShaderStage stage) { return stage == ShaderStage::Compute ? sb::kSb4CsSsbo : sb::kSb4Ssbo; }

// --- Samplers ---

DescriptorError encode_sampler(const SamplerDesc& d, ArrayView<uint32_t> out) {
  namespace s = reg::a5xx_tex_samp;
  if (out.size() < kSamplerDwords) [[unlikely]] return DescriptorError::BadArgument;
  if (d.lod_bias_256 < kLodBiasMin || d.lod_bias_256 > kLodBiasMax || d.min_lod_256 > kLodMax || d.max_lod_256 > kLodMax) [[unlikely]]
    return DescriptorError::BadArgument;
  if (static_cast<uint32_t>(d.wrap_s) > 4 || static_cast<uint32_t>(d.wrap_t) > 4 || static_cast<uint32_t>(d.wrap_r) > 4 || d.compare_func > 7) [[unlikely]]
    return DescriptorError::BadArgument;
  if (d.border_color_index >= (1u << 25)) [[unlikely]] return DescriptorError::BadArgument;
  const bool aniso = d.max_anisotropy > 1;
  const uint32_t mag = aniso ? e::a5xx_tex_filter::kA5xxTexAniso : d.mag == Filter::Linear ? e::a5xx_tex_filter::kA5xxTexLinear : e::a5xx_tex_filter::kA5xxTexNearest;
  const uint32_t min = aniso ? e::a5xx_tex_filter::kA5xxTexAniso : d.min == Filter::Linear ? e::a5xx_tex_filter::kA5xxTexLinear : e::a5xx_tex_filter::kA5xxTexNearest;
  const bool mip_linear = d.mip == MipFilter::Linear;
  uint32_t min_lod = d.min_lod_256, max_lod = d.max_lod_256;
  if (d.mip == MipFilter::None) {
    // Without mip filtering the range is clamped to [min(min_lod, 0.125), min(max_lod, 0.125)] so the hardware still tells minification from
    // magnification.
    min_lod = min_lod < kNoMipLodLimit ? min_lod : kNoMipLodLimit;
    max_lod = max_lod < kNoMipLodLimit ? max_lod : kNoMipLodLimit;
  }
  out[0] = s::kDword0_MipfilterLinearNear.place(mip_linear ? 1 : 0) | s::kDword0_XyMag.place(mag) | s::kDword0_XyMin.place(min) |
           s::kDword0_WrapS.place(wrap_field(d.wrap_s)) | s::kDword0_WrapT.place(wrap_field(d.wrap_t)) | s::kDword0_WrapR.place(wrap_field(d.wrap_r)) |
           s::kDword0_Aniso.place(aniso_field(d.max_anisotropy)) | s::kDword0_LodBias.place(static_cast<uint32_t>(d.lod_bias_256));
  out[1] = s::kDword1_CompareFunc.place(d.compare ? d.compare_func : 0u) | s::kDword1_Cubemapseamlessfiltoff.place(d.seamless_cube ? 0 : 1) |
           s::kDword1_UnnormCoords.place(d.unnormalized ? 1 : 0) | s::kDword1_MipfilterLinearFar.place(mip_linear ? 1 : 0) |
           s::kDword1_MaxLod.place(max_lod) | s::kDword1_MinLod.place(min_lod);
  out[2] = s::kDword2_BcolorOffset.place(d.border_color_index);
  out[3] = 0;
  return DescriptorError::None;
}

// --- Textures ---

DescriptorError encode_texture(const TextureDesc& d, const SurfaceLayout& layout, ArrayView<uint32_t> out) {
  namespace t = reg::a5xx_tex_const;
  if (out.size() < kTextureDwords || d.address == 0 || d.level_count == 0 || d.base_level >= layout.levels ||
      d.level_count > layout.levels - d.base_level || d.level_count > 16) [[unlikely]]
    return DescriptorError::BadArgument;
  if (d.width == 0 || d.height == 0 || d.depth == 0 || d.layers == 0 || static_cast<uint32_t>(d.kind) > 3) [[unlikely]] return DescriptorError::BadArgument;
  if (d.samples != 1 && (d.samples != 2 && d.samples != 4)) [[unlikely]] return DescriptorError::BadArgument;
  if (d.samples != 1 && d.kind != SurfaceKind::Texture2D) [[unlikely]] return DescriptorError::BadArgument;
  if (d.kind == SurfaceKind::Cube && d.layers % 6 != 0) [[unlikely]] return DescriptorError::BadArgument;
  if (d.texture_format > 0xFF || d.swap > 3) [[unlikely]] return DescriptorError::BadFormat;
  for (const Swizzle s : d.swizzle) {
    if (static_cast<uint32_t>(s) > 5) [[unlikely]] return DescriptorError::BadArgument;
  }
  const LevelLayout& base = layout.level[d.base_level];
  if (d.address > ~uint64_t{0} - base.offset) [[unlikely]] return DescriptorError::BadArgument;
  const uint64_t address = d.address + base.offset;
  if ((address & 31) != 0 || (address >> 32) > 0x1FFFF) [[unlikely]] return DescriptorError::BadArgument;
  const uint32_t width = d.width >> d.base_level ? d.width >> d.base_level : 1;
  const uint32_t height = d.height >> d.base_level ? d.height >> d.base_level : 1;
  if (width > 0x7FFF || height > 0x7FFF || base.pitch >= (1u << 22)) [[unlikely]] return DescriptorError::BadArgument;
  uint32_t depth = 1;
  uint64_t array_pitch = layout.layer_bytes;
  uint64_t min_layer = 0;
  if (d.kind == SurfaceKind::Array) depth = d.layers;
  if (d.kind == SurfaceKind::Cube) depth = d.layers / 6;
  if (d.kind == SurfaceKind::Texture3D) {
    depth = d.depth >> d.base_level ? d.depth >> d.base_level : 1;
    array_pitch = base.slice_bytes;
    min_layer = layout.level[d.base_level + d.level_count - 1].slice_bytes;
  }
  if (depth > 0x1FFF || (array_pitch >> 12) > 0x3FFF || (min_layer >> 12) > 0xF) [[unlikely]] return DescriptorError::BadArgument;
  const uint32_t tile = base.tiled ? e::a5xx_tile_mode::kTile53 : e::a5xx_tile_mode::kTile5Linear;
  out[0] = t::kDword0_TileMode.place(tile) | t::kDword0_Srgb.place(d.srgb ? 1 : 0) | t::kDword0_SwizX.place(static_cast<uint32_t>(d.swizzle[0])) |
           t::kDword0_SwizY.place(static_cast<uint32_t>(d.swizzle[1])) | t::kDword0_SwizZ.place(static_cast<uint32_t>(d.swizzle[2])) |
           t::kDword0_SwizW.place(static_cast<uint32_t>(d.swizzle[3])) | t::kDword0_Miplvls.place(d.level_count - 1) |
           t::kDword0_Samples.place(samples_field(d.samples)) | t::kDword0_Fmt.place(d.texture_format) | t::kDword0_Swap.place(d.swap);
  out[1] = t::kDword1_Width.place(width) | t::kDword1_Height.place(height);
  out[2] = t::kDword2_Type.place(texture_type(d.kind)) | t::kDword2_Pitch.place(base.pitch) | t::kDword2_Pitchalign.place(layout.descriptor_pitchalign());
  out[3] = t::kDword3_ArrayPitch.place(static_cast<uint32_t>(array_pitch >> 12)) | t::kDword3_MinLayersz.place(static_cast<uint32_t>(min_layer >> 12));
  out[4] = t::kDword4_BaseLo.place(static_cast<uint32_t>(address) >> 5);
  out[5] = t::kDword5_BaseHi.place(static_cast<uint32_t>(address >> 32)) | t::kDword5_Depth.place(depth);
  for (uint32_t i = 6; i < kTextureDwords; ++i) out[i] = 0;
  return DescriptorError::None;
}

DescriptorError encode_texel_buffer(uint64_t address, uint32_t texture_format, uint8_t swap, uint32_t elements, ArrayView<uint32_t> out) {
  namespace t = reg::a5xx_tex_const;
  if (out.size() < kTextureDwords || address == 0 || (address & 31) != 0 || (address >> 32) > 0x1FFFF || elements == 0 || elements >= (1u << 30))
      [[unlikely]]
    return DescriptorError::BadArgument;
  if (texture_format > 0xFF || swap > 3) [[unlikely]] return DescriptorError::BadFormat;
  out[0] = t::kDword0_Fmt.place(texture_format) | t::kDword0_Swap.place(swap) | t::kDword0_SwizX.place(0) | t::kDword0_SwizY.place(1) |
           t::kDword0_SwizZ.place(2) | t::kDword0_SwizW.place(3);
  out[1] = t::kDword1_Width.place(elements & 0x7FFF) | t::kDword1_Height.place(elements >> 15);
  out[2] = t::kDword2_Type.place(e::a5xx_tex_type::kA5xxTexBuffer) | t::kDword2_Buffer.place(1);
  out[3] = 0;
  out[4] = t::kDword4_BaseLo.place(static_cast<uint32_t>(address) >> 5);
  out[5] = t::kDword5_BaseHi.place(static_cast<uint32_t>(address >> 32));
  for (uint32_t i = 6; i < kTextureDwords; ++i) out[i] = 0;
  return DescriptorError::None;
}

// --- Border colours ---

DescriptorError encode_border_color(const BorderColor& c, ByteView out) {
  if (out.size() < kBorderColorBytes) [[unlikely]] return DescriptorError::BadArgument;
  if (c.kind != BorderKind::Float && c.channel_bits != 8 && c.channel_bits != 10 && c.channel_bits != 16 && c.channel_bits != 32) [[unlikely]]
    return DescriptorError::BadArgument;
  out.first(kBorderColorBytes).fill(0);
  for (uint32_t i = 0; i < 4; ++i) put32(out, 4 * i, c.value[i]);
  if (c.kind == BorderKind::Float) {
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t v = c.value[i];
      put16(out, 0x10 + 2 * i, float_to_unorm(v, 16));
      put16(out, 0x18 + 2 * i, static_cast<uint32_t>(float_to_snorm(v, 16)));
      put16(out, 0x20 + 2 * i, float_to_half(v));
      out[0x30 + i] = static_cast<uint8_t>(float_to_unorm(v, 8));
      out[0x34 + i] = static_cast<uint8_t>(float_to_snorm(v, 8));
      // sRGB slots: the value clamped to [0, 1] first (NaN and negatives to 0).
      const uint32_t clamped = (v & 0x7FFFFFFFu) > 0x7F800000u || (v >> 31) != 0 ? 0u : v > kFloatOne ? kFloatOne : v;
      put16(out, 0x40 + 2 * i, float_to_half(clamped));
    }
    const uint32_t* v = c.value;
    put16(out, 0x28, float_to_unorm(v[0], 5) | float_to_unorm(v[1], 6) << 5 | float_to_unorm(v[2], 5) << 11);
    put16(out, 0x2a, float_to_unorm(v[0], 5) | float_to_unorm(v[1], 5) << 5 | float_to_unorm(v[2], 5) << 10 | float_to_unorm(v[3], 1) << 15);
    put16(out, 0x2c, float_to_unorm(v[0], 4) | float_to_unorm(v[1], 4) << 4 | float_to_unorm(v[2], 4) << 8 | float_to_unorm(v[3], 4) << 12);
    put32(out, 0x38, float_to_unorm(v[0], 10) | float_to_unorm(v[1], 10) << 10 | float_to_unorm(v[2], 10) << 20 | float_to_unorm(v[3], 2) << 30);
    put32(out, 0x3c, float_to_unorm(v[0], 24));
    return DescriptorError::None;
  }
  // Pure-integer formats: the fp32 slots hold the raw integers (above); the fp16 slots the integer clamped to the channel range (at most 16 bits);
  // the 16- and 8-bit integer slots and RGB10A2 the integer clamped to their own width.
  const bool is_signed = c.kind == BorderKind::Sint;
  const uint32_t channel = c.channel_bits < 16 ? c.channel_bits : 16;
  const int64_t lo = is_signed ? -(int64_t{1} << (channel - 1)) : 0;
  const int64_t hi = is_signed ? (int64_t{1} << (channel - 1)) - 1 : (int64_t{1} << channel) - 1;
  int64_t value[4];
  for (uint32_t i = 0; i < 4; ++i) value[i] = is_signed ? int64_t{static_cast<int32_t>(c.value[i])} : int64_t{c.value[i]};
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t clamped = static_cast<uint32_t>(clamp64(value[i], lo, hi));
    put16(out, 0x20 + 2 * i, clamped);
    put16(out, 0x40 + 2 * i, clamped);
    put16(out, 0x10 + 2 * i, static_cast<uint32_t>(clamp64(value[i], 0, 0xFFFF)));
    put16(out, 0x18 + 2 * i, static_cast<uint32_t>(clamp64(value[i], -0x8000, 0x7FFF)));
    out[0x30 + i] = static_cast<uint8_t>(clamp64(value[i], 0, 0xFF));
    out[0x34 + i] = static_cast<uint8_t>(clamp64(value[i], -0x80, 0x7F));
  }
  if (!is_signed) {
    put32(out, 0x38, static_cast<uint32_t>(clamp64(value[0], 0, 0x3FF) | clamp64(value[1], 0, 0x3FF) << 10 | clamp64(value[2], 0, 0x3FF) << 20 |
                                           clamp64(value[3], 0, 3) << 30));
  }
  return DescriptorError::None;
}

DescriptorError emit_border_color_base(StreamWriter& out, bool compute, uint64_t address) {
  if (address == 0 || (address & (kBorderColorBytes - 1)) != 0) [[unlikely]] return DescriptorError::BadArgument;
  out.write_register64(compute ? reg::kTpl1CsBorderColorBase : reg::kTpl1GfxBorderColorBase, address);
  return finish(out);
}

// --- SSBOs and images ---

DescriptorError encode_ssbo(const SsboDesc& d, SsboWords* out) {
  if (d.address == 0 || d.cpp == 0 || d.cpp > 0x3F || d.texture_format > 0xFF || d.swap > 3) [[unlikely]] return DescriptorError::BadArgument;
  uint32_t width, height, depth;
  if (d.buffer) {
    if (d.elements == 0) [[unlikely]] return DescriptorError::BadArgument;
    width = d.elements & 0xFFFF;
    height = d.elements >> 16;
    depth = 0;
  } else {
    if (d.width == 0 || d.width > 0xFFFF || d.height == 0 || d.height > 0xFFFF || d.depth == 0 || d.depth > 0xFFFF || d.pitch >= (1u << 22) ||
        (d.array_pitch & 0xFFF) != 0 || (d.array_pitch >> 12) > 0x3FFF) [[unlikely]]
      return DescriptorError::BadArgument;
    width = d.width;
    height = d.height;
    depth = d.depth;
  }
  out->d0[0] = 0;   // the base is in A5XX_SSBO_2 (11: "base 0")
  out->d0[1] = reg::a5xx_ssbo_0::kDword1_Pitch.place(d.buffer ? 0 : d.pitch);
  out->d0[2] = reg::a5xx_ssbo_0::kDword2_ArrayPitch.place(d.buffer ? 0 : d.array_pitch >> 12);
  out->d0[3] = reg::a5xx_ssbo_0::kDword3_Cpp.place(d.cpp);
  out->d1[0] = reg::a5xx_ssbo_1::kDword0_Fmt.place(d.texture_format) | reg::a5xx_ssbo_1::kDword0_Swap.place(d.swap) | reg::a5xx_ssbo_1::kDword0_Width.place(width);
  out->d1[1] = reg::a5xx_ssbo_1::kDword1_Height.place(height) | reg::a5xx_ssbo_1::kDword1_Depth.place(depth);
  out->d2[0] = static_cast<uint32_t>(d.address);
  out->d2[1] = static_cast<uint32_t>(d.address >> 32);
  return DescriptorError::None;
}

namespace {
constexpr uint32_t kMaxSsboSlots = 32;
}

DescriptorError emit_ssbos(StreamWriter& out, ShaderStage stage, uint32_t first, ArrayView<const SsboWords> slots) {
  if (stage == ShaderStage::Vertex || slots.empty() || slots.size() > kMaxSsboSlots || first > kLoadStateMaxOffset) [[unlikely]]
    return DescriptorError::BadArgument;
  const uint32_t count = static_cast<uint32_t>(slots.size());
  uint32_t d0[kMaxSsboSlots * 4], d1[kMaxSsboSlots * 2], d2[kMaxSsboSlots * 2];
  uint32_t i = 0;
  for (const SsboWords& s : slots) {
    for (uint32_t k = 0; k < 4; ++k) d0[4 * i + k] = s.d0[k];
    for (uint32_t k = 0; k < 2; ++k) d1[2 * i + k] = s.d1[k];
    for (uint32_t k = 0; k < 2; ++k) d2[2 * i + k] = s.d2[k];
    ++i;
  }
  const uint32_t block = ssbo_block(stage);
  DescriptorError error = emit_load_state4(out, block, st::kSt4Shader, first, count, ArrayView<const uint32_t>(d0, 4 * count));
  if (error != DescriptorError::None) [[unlikely]] return error;
  error = emit_load_state4(out, block, st::kSt4Constants, first, count, ArrayView<const uint32_t>(d1, 2 * count));
  if (error != DescriptorError::None) [[unlikely]] return error;
  return emit_load_state4(out, block, st::kSt4Ubo, first, count, ArrayView<const uint32_t>(d2, 2 * count));
}

// --- UBOs ---

DescriptorError emit_ubos(StreamWriter& out, ShaderStage stage, ArrayView<const UboBinding> ubos) {
  if (ubos.empty() || ubos.size() > kMaxUbos) [[unlikely]] return DescriptorError::BadArgument;
  const uint32_t count = static_cast<uint32_t>(ubos.size());
  uint32_t bases[kMaxUbos * 2] = {};
  uint32_t sizes[kMaxUbos / 2] = {};
  uint32_t i = 0;
  for (const UboBinding& u : ubos) {
    if (u.address != 0 && (u.address >> 32) > 0x1FFFF) [[unlikely]] return DescriptorError::BadArgument;
    bases[2 * i] = reg::a5xx_ubo::kDword0_BaseLo.place(static_cast<uint32_t>(u.address));
    bases[2 * i + 1] = reg::a5xx_ubo::kDword1_BaseHi.place(static_cast<uint32_t>(u.address >> 32));
    const uint64_t vec4s = u.address == 0 ? 0 : u.bytes / 16;
    const uint32_t size = static_cast<uint32_t>(vec4s < 0xFFFF ? vec4s : 0xFFFF);
    sizes[i / 2] |= size << (16 * (i & 1));
    ++i;
  }
  const bool fs = stage == ShaderStage::Fragment;
  const uint32_t block = ubo_block(stage);
  DescriptorError error = emit_load_state4(out, block, st::kSt4Ubo, fs ? 80 : 0, count, ArrayView<const uint32_t>(bases, 2 * count));
  if (error != DescriptorError::None) [[unlikely]] return error;
  const uint32_t units = (count + 3) / 4;
  return emit_load_state4(out, block, st::kSt4Constants, fs ? 16 : 0, units, ArrayView<const uint32_t>(sizes, 2 * units));
}

// --- Textures and samplers ---

DescriptorError emit_textures(StreamWriter& out, ShaderStage stage, uint32_t first, ArrayView<const uint32_t> descriptors) {
  if (descriptors.empty() || descriptors.size() % kTextureDwords != 0) [[unlikely]] return DescriptorError::BadArgument;
  return emit_load_state4(out, texture_block(stage), st::kSt4Constants, first, static_cast<uint32_t>(descriptors.size() / kTextureDwords), descriptors);
}

DescriptorError emit_samplers(StreamWriter& out, ShaderStage stage, uint32_t first, ArrayView<const uint32_t> samplers) {
  if (samplers.empty() || samplers.size() % kSamplerDwords != 0) [[unlikely]] return DescriptorError::BadArgument;
  return emit_load_state4(out, texture_block(stage), st::kSt4Shader, first, static_cast<uint32_t>(samplers.size() / kSamplerDwords), samplers);
}

void emit_texture_count(StreamWriter& out, ShaderStage stage, uint32_t count) {
  out.write_register(stage == ShaderStage::Vertex ? reg::kTpl1VsTexCount : stage == ShaderStage::Fragment ? reg::kTpl1FsTexCount : reg::kTpl1CsTexCount, count);
}

DescriptorError write_texture_table(ArrayView<uint32_t> table, uint32_t slot, ArrayView<const uint32_t> descriptor) {
  if (descriptor.size() != kTextureDwords || slot >= table.size() / kTextureTableStride) [[unlikely]] return DescriptorError::BadArgument;
  ArrayView<uint32_t> entry = table.subview(uint64_t{slot} * kTextureTableStride, kTextureTableStride);
  entry.first(kTextureDwords).copy_from(descriptor);
  entry.subview(kTextureDwords, kTextureTableStride - kTextureDwords).fill(0);
  return DescriptorError::None;
}

DescriptorError write_sampler_table(ArrayView<uint32_t> table, uint32_t slot, ArrayView<const uint32_t> sampler) {
  if (sampler.size() != kSamplerDwords || slot >= table.size() / kSamplerDwords) [[unlikely]] return DescriptorError::BadArgument;
  table.subview(uint64_t{slot} * kSamplerDwords, kSamplerDwords).copy_from(sampler);
  return DescriptorError::None;
}

DescriptorError emit_texture_tables(StreamWriter& out, ShaderStage stage, uint64_t descriptors, uint64_t samplers) {
  if (descriptors == 0 || samplers == 0 || (descriptors & 63) != 0 || (samplers & 63) != 0) [[unlikely]] return DescriptorError::BadArgument;
  const uint32_t tex = stage == ShaderStage::Vertex ? reg::kTpl1VsTexConst : stage == ShaderStage::Fragment ? reg::kTpl1FsTexConst : reg::kTpl1CsTexConst;
  const uint32_t samp = stage == ShaderStage::Vertex ? reg::kTpl1VsTexSamp : stage == ShaderStage::Fragment ? reg::kTpl1FsTexSamp : reg::kTpl1CsTexSamp;
  out.write_register64(tex, descriptors);
  out.write_register64(samp, samplers);
  return finish(out);
}

}  // namespace hardware::adreno_a5xx
