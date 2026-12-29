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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardDescriptors.hpp"
#include "Emulation/SoftFloat.hpp"

namespace hardware::mali_utgard {

namespace {

using emulation::softfloat::Env;
using emulation::softfloat::Format;
using emulation::softfloat::Rounding;
namespace rs = desc::render_state;
namespace td = desc::texture_descriptor;
namespace pf = desc::pp_frame;

constexpr bool aligned(uint32_t value, uint32_t alignment) { return (value & (alignment - 1)) == 0; }
constexpr uint32_t align_up(uint32_t value, uint32_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
constexpr bool is_nan(uint32_t f) { return (f & 0x7FFFFFFFu) > 0x7F800000u; }
constexpr bool not_positive(uint32_t f) { return (f & 0x80000000u) != 0 || (f & 0x7FFFFFFFu) == 0; }
constexpr uint32_t kF255 = 0x437F0000, kF65535 = 0x477FFF00, kF16777215 = 0x4B7FFFFF;

// round(clamp(f, 0, 1) x scale): positive floats order like their bit patterns, so 1.0 and above is a compare of bits.
uint32_t unorm_of(uint32_t f, uint32_t scale_bits, uint32_t max) {
  if (is_nan(f) || not_positive(f)) return 0;
  if (f >= kFloatOne) return max;
  Env env;
  const uint64_t scaled = emulation::softfloat::mul(Format::F32, f, scale_bits, env);
  const uint64_t v = emulation::softfloat::to_integer_saturating(Format::F32, scaled, Rounding::NearestEven, 32, true, 0, env);
  return v > max ? max : static_cast<uint32_t>(v);
}

// round(f x 2^fbits) as a signed 32-bit value (saturating; NaN 0).
int32_t scaled_int(uint32_t f, uint32_t fbits) {
  if (is_nan(f)) return 0;
  Env env;
  return static_cast<int32_t>(static_cast<uint32_t>(emulation::softfloat::to_integer_saturating(Format::F32, f, Rounding::NearestEven, 32, false, fbits, env)));
}

int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }

uint32_t float_of_int(int64_t v) {
  Env env;
  return static_cast<uint32_t>(emulation::softfloat::from_int(Format::F32, v, env));
}

void store_le32(ByteView out, uint64_t at, uint32_t value) {
  ByteView b = out.subview(at, 4);
  b[0] = static_cast<uint8_t>(value);
  b[1] = static_cast<uint8_t>(value >> 8);
  b[2] = static_cast<uint8_t>(value >> 16);
  b[3] = static_cast<uint8_t>(value >> 24);
}

// Packs a series of fields; the first failure sticks.
class Packer {
 public:
  explicit Packer(ArrayView<uint32_t> words) : words_(words) {}
  void put(desc::DescriptorField f, uint64_t value) { ok_ = ok_ && put_field(words_, f, value); }
  bool ok() const { return ok_; }

 private:
  ArrayView<uint32_t> words_;
  bool ok_ = true;
};

}  // namespace

// ----------------------------------------------------------------------------------------------------------------------------------- fields

bool put_field(ArrayView<uint32_t> words, desc::DescriptorField f, uint64_t value) {
  if (f.size == 0 || f.size > 64 || uint64_t{f.bit} + f.size > words.size() * 32) [[unlikely]] return false;
  if (f.log2) {
    if (value == 0 || (value & (value - 1)) != 0) [[unlikely]] return false;
    value = static_cast<uint64_t>(__builtin_ctzll(value));
  }
  if (value < f.minus) [[unlikely]] return false;
  value -= f.minus;
  if (f.shift) {
    if ((value & ((uint64_t{1} << f.shift) - 1)) != 0) [[unlikely]] return false;
    value >>= f.shift;
  }
  if (f.size < 64 && (value >> f.size) != 0) [[unlikely]] return false;
  uint32_t bit = f.bit, left = f.size;
  while (left) {
    const uint32_t offset = bit % 32, n = 32 - offset < left ? 32 - offset : left;
    const uint32_t mask = (n == 32 ? 0xFFFFFFFFu : (1u << n) - 1) << offset;
    uint32_t& word = words[bit / 32];
    word = (word & ~mask) | (static_cast<uint32_t>(value) << offset & mask);
    value = n == 64 ? 0 : value >> n;
    bit += n;
    left -= n;
  }
  return true;
}

uint64_t raw_field(ArrayView<const uint32_t> words, desc::DescriptorField f) {
  if (f.size == 0 || f.size > 64 || uint64_t{f.bit} + f.size > words.size() * 32) [[unlikely]] return 0;
  uint64_t value = 0;
  uint32_t bit = f.bit, left = f.size, at = 0;
  while (left) {
    const uint32_t offset = bit % 32, n = 32 - offset < left ? 32 - offset : left;
    const uint32_t mask = n == 32 ? 0xFFFFFFFFu : (1u << n) - 1;
    value |= uint64_t{(words[bit / 32] >> offset) & mask} << at;
    at += n;
    bit += n;
    left -= n;
  }
  return value;
}

uint64_t field_value(ArrayView<const uint32_t> words, desc::DescriptorField f) {
  uint64_t v = raw_field(words, f);
  v <<= f.shift;
  v += f.minus;
  return f.log2 ? uint64_t{1} << (v & 63) : v;
}

uint32_t unorm8_of(uint32_t f32) { return unorm_of(f32, kF255, 255); }
uint32_t unorm16_of(uint32_t f32) { return unorm_of(f32, kF65535, 65535); }

uint32_t ulod_of(uint32_t f32, uint32_t bits) {
  const int32_t v = scaled_int(f32, 4);
  const int32_t max = static_cast<int32_t>((1u << bits) - 1);
  return static_cast<uint32_t>(clamp_i32(v, 0, max));
}

uint32_t slod_of(uint32_t f32, uint32_t bits) {
  const int32_t half = static_cast<int32_t>(1u << (bits - 1));
  return static_cast<uint32_t>(clamp_i32(scaled_int(f32, 4), -half, half - 1)) & ((1u << bits) - 1);
}

int32_t sixteenths_of(uint32_t f32) { return clamp_i32(scaled_int(f32, 4), -(1 << 20), 1 << 20); }

// ----------------------------------------------------------------------------------------------------------------------------------- 11.1

bool attribute_type_valid(uint32_t type) { return type <= 0xB || type == 0xD || type == 0xE || type == 0x101; }

bool attribute_descriptor(uint32_t va, uint32_t stride, AttributeType type, uint32_t components, VertexDescriptor* out) {
  const uint32_t t = static_cast<uint32_t>(type);
  if (components < 1 || components > 4 || stride > kMaxDescriptorStride || !attribute_type_valid(t)) [[unlikely]] return false;
  *out = VertexDescriptor{va, stride << 11 | t << 2 | (components - 1)};
  return true;
}

bool varying_descriptor(uint32_t va, uint32_t stride, uint32_t components, bool fp16, VertexDescriptor* out) {
  if (components < 1 || components > 4 || stride > kMaxDescriptorStride) [[unlikely]] return false;
  *out = VertexDescriptor{va, stride << 11 | (components - 1) | (fp16 ? 0x0Cu : 0u)};
  return true;
}

bool plan_gp_outputs(uint32_t vertices, ArrayView<const VaryingFormat> varyings, bool point_size, GpOutputLayout* out) {
  if (vertices == 0 || vertices > kMaxVsDrawVertices || varyings.size() > kMaxVaryings) [[unlikely]] return false;
  GpOutputLayout l;
  l.vertices = vertices;
  l.varying_count = static_cast<uint32_t>(varyings.size());
  l.point_size = point_size;
  uint32_t record = 0, i = 0;
  for (const VaryingFormat& v : varyings) {
    if (v.components < 1 || v.components > 4) [[unlikely]] return false;
    record = align_up(record, v.fp16 ? 8 : 16);
    l.offset[i++] = record;
    record += v.components * (v.fp16 ? 2u : 4u);
  }
  l.stride = align_up(record, 16);
  if (l.stride > 31 * 8) [[unlikely]] return false;   // RSW word 13 holds stride >> 3 in 5 bits
  l.varyings_offset = align_up(16 * vertices, 0x40);
  const uint32_t varyings_end = l.varyings_offset + l.stride * vertices;
  l.point_size_offset = point_size ? align_up(varyings_end, 0x40) : 0;
  l.total_bytes = point_size ? l.point_size_offset + 4 * vertices : varyings_end;
  *out = l;
  return true;
}

bool write_varying_descriptors(const GpOutputLayout& layout, ArrayView<const VaryingFormat> varyings, uint32_t buffer_va,
                               ArrayView<VertexDescriptor> out) {
  if (out.size() < layout.descriptor_count() || varyings.size() != layout.varying_count || !aligned(buffer_va, 64)) [[unlikely]] return false;
  if (layout.total_bytes > 0xFFFFFFFFu - buffer_va) [[unlikely]] return false;
  out[0] = position_varying(buffer_va);
  for (uint32_t i = 0; i < layout.varying_count; ++i) {
    if (!varying_descriptor(buffer_va + layout.varyings_offset + layout.offset[i], layout.stride, varyings[i].components, varyings[i].fp16,
                            &out[1 + i])) [[unlikely]]
      return false;
  }
  if (layout.point_size) out[1 + layout.varying_count] = point_size_varying(buffer_va + layout.point_size_offset);
  return true;
}

uint32_t rsw_varying_type(const VaryingFormat& v) {
  namespace vt = desc::varying_type;
  if (v.components <= 2) return v.fp16 ? vt::kVec2Fp16 : vt::kVec2Fp32;
  return v.fp16 ? vt::kVec4Fp16 : vt::kVec4Fp32;
}

// ----------------------------------------------------------------------------------------------------------------------------------- 11.2

bool plan_gp_uniforms(uint32_t application_vec4, uint32_t constants_vec4, GpUniformLayout* out) {
  if (application_vec4 > kMaxGpUniformVec4 || constants_vec4 > kMaxGpUniformVec4 || application_vec4 + 2 + constants_vec4 > kMaxGpUniformVec4)
      [[unlikely]]
    return false;
  out->application_vec4 = application_vec4;
  out->viewport_vec4 = application_vec4;
  out->constants_vec4 = application_vec4 + 2;
  out->total_vec4 = application_vec4 + 2 + constants_vec4;
  return true;
}

bool write_gp_uniforms(const GpUniformLayout& layout, ConstByteView application, const uint32_t (&scale)[3], const uint32_t (&translate)[3],
                       ConstByteView constants, ByteView out) {
  if (out.size() < layout.bytes() || application.size() > uint64_t{layout.application_vec4} * 16 ||
      constants.size() > uint64_t{layout.total_vec4 - layout.constants_vec4} * 16) [[unlikely]]
    return false;
  out.first(layout.bytes()).fill(0);
  (void)out.subview(0, application.size()).copy_from(application);
  const uint64_t vp = uint64_t{layout.viewport_vec4} * 16;
  for (uint32_t k = 0; k < 3; ++k) {
    store_le32(out, vp + 4 * k, scale[k]);
    store_le32(out, vp + 16 + 4 * k, translate[k]);
  }
  (void)out.subview(uint64_t{layout.constants_vec4} * 16, constants.size()).copy_from(constants);
  return true;
}

// ----------------------------------------------------------------------------------------------------------------------------------- 11.5

uint32_t uniform_count_code(uint32_t bytes) {
  if (bytes < 8) return 0;
  uint32_t c = 31 - static_cast<uint32_t>(__builtin_clz(bytes / 8));
  c += (bytes & ((1u << (c + 3)) - 1)) != 0;
  return c < 0xF ? c : 0xF;
}

bool early_z_allowed(const RenderStateDesc& d) {
  return !d.discards && !d.writes_depth && !d.writes_stencil && !d.writes_depth_stencil && !(d.alpha_test && d.alpha_test_func != desc::compare_func::kAlways) &&
         !d.alpha_to_coverage;
}

bool pixel_kill_allowed(const RenderStateDesc& d) {
  return early_z_allowed(d) && !d.blend && !d.logic_op && (d.color_mask & 0xF) == 0xF;
}

RswError build_render_state(const RenderStateDesc& d, ArrayView<uint32_t> out) {
  namespace bf = desc::blend_func;
  namespace cf = desc::compare_func;
  if (out.size() < kRswWords) [[unlikely]] return RswError::BadField;
  if (!aligned(d.shader_va, 32) || !aligned(d.varyings_va, 16) || !aligned(d.uniforms_va, 16) || !aligned(d.textures_va, 16)) [[unlikely]]
    return RswError::BadAlignment;
  if (d.varying_count > kMaxVaryings || !aligned(d.varying_stride, 8) || d.first_instruction_length > 31 || d.color_register > 15 ||
      d.color1_register > 15 || d.depth_register > 15 || d.rgb_func > bf::kMax || d.alpha_func > bf::kMax || d.depth_func > cf::kAlways ||
      d.alpha_test_func > cf::kAlways) [[unlikely]]
    return RswError::BadField;
  ArrayView<uint32_t> w = out.first(kRswWords);
  w.fill(0);
  Packer p(w);
  // Words 0, 1: the blend constant.
  p.put(rs::kBlendColorR, unorm8_of(d.blend_constant[0]));
  p.put(rs::kBlendColorG, unorm8_of(d.blend_constant[1]));
  p.put(rs::kBlendColorB, unorm8_of(d.blend_constant[2]));
  p.put(rs::kBlendColorA, unorm8_of(d.blend_constant[3]));
  // Word 2.
  if (d.logic_op) {
    p.put(rs::kBlendFuncRgb, bf::kLogicop);
    p.put(rs::kBlendFuncA, bf::kLogicop);
    p.put(rs::kLogicopRgb, d.logic_op_code);
    p.put(rs::kLogicopA, d.logic_op_code);
  } else {
    namespace fc = desc::blend_factor_color;
    namespace fa = desc::blend_factor_alpha;
    uint32_t rgb_func = bf::kAdd, alpha_func = bf::kAdd, rgb_src = fc::kOne, rgb_dst = fc::kZero, alpha_src = fa::kOne, alpha_dst = fa::kZero;
    if (d.blend) {
      rgb_func = d.rgb_func, alpha_func = d.alpha_func;
      rgb_src = d.rgb_src, rgb_dst = d.rgb_dst;
      alpha_src = d.alpha_src & 0xF, alpha_dst = d.alpha_dst & 0xF;
      if (alpha_src == fa::kSrcAlphaSat) alpha_src = fa::kOne;   // SRC_ALPHA_SATURATE as an alpha factor is ONE
      if (alpha_dst == fa::kSrcAlphaSat) alpha_dst = fa::kOne;
      // MIN and MAX compute op(src x S + dst x D, dst): S = ONE, D = ZERO.
      if (rgb_func == bf::kMin || rgb_func == bf::kMax) rgb_src = fc::kOne, rgb_dst = fc::kZero;
      if (alpha_func == bf::kMin || alpha_func == bf::kMax) alpha_src = fa::kOne, alpha_dst = fa::kZero;
    }
    p.put(rs::kBlendFuncRgb, rgb_func);
    p.put(rs::kBlendFuncA, alpha_func);
    p.put(rs::kBlendFactorSrcRgb, rgb_src);
    p.put(rs::kBlendFactorDstRgb, rgb_dst);
    p.put(rs::kBlendFactorSrcA, alpha_src);
    p.put(rs::kBlendFactorDstA, alpha_dst);
  }
  p.put(rs::kUnknown0, d.reload ? 0 : 0xC);
  p.put(rs::kColorMask, d.color_mask & 0xF);
  // Word 3: bit 0 is set only with depth test and depth write (Mesa); the function is ALWAYS without the depth test.
  const bool shader_depth = d.writes_depth;
  p.put(rs::kDepthTest, (d.depth_test && d.depth_write) || shader_depth ? 1 : 0);
  p.put(rs::kDepthCompareFunc, d.depth_test ? d.depth_func : cf::kAlways);
  p.put(rs::kDepthTestNearClipDisable, !d.depth_clip_near || d.depth_near == kFloatZero || d.depth_near == 0x80000000u ? 1 : 0);
  p.put(rs::kDepthTestFarClipDisable, !d.depth_clip_far || d.depth_far == kFloatOne ? 1 : 0);
  if (shader_depth) {
    p.put(rs::kShaderWritesDepth, 1);
    p.put(rs::kFragDepthRegister, d.depth_register);
  }
  p.put(rs::kShaderWritesStencil, d.writes_stencil ? 1 : 0);
  p.put(rs::kShaderWritesDepthStencil, d.writes_depth_stencil ? 1 : 0);
  p.put(rs::kDepthOffsetScale, static_cast<uint32_t>(clamp_i32(scaled_int(d.offset_factor, 2), -128, 127)) & 0xFF);
  p.put(rs::kDepthOffsetUnits, static_cast<uint32_t>(clamp_i32(scaled_int(d.offset_units, 1), -128, 127)) & 0xFF);
  // Word 4.
  p.put(rs::kViewportNear, unorm16_of(d.depth_near));
  p.put(rs::kViewportFar, unorm16_of(d.depth_far));
  // Words 5-7: stencil disabled is ALWAYS with mask and write mask 0xFF; a one-sided state copies the front face.
  const StencilFace off{};
  const StencilFace& front = d.stencil ? d.front : off;
  const StencilFace& back = d.stencil ? (d.two_sided ? d.back : d.front) : off;
  const desc::DescriptorField stencil_fields[2] = {rs::kStencilFront, rs::kStencilBack};
  const StencilFace* faces[2] = {&front, &back};
  for (uint32_t k = 0; k < 2; ++k) {
    const StencilFace& f = *faces[k];
    uint32_t word = 0;
    ArrayView<uint32_t> one(&word, 1);
    Packer sp(one);
    sp.put(desc::stencil::kCompareFunction, f.func);
    sp.put(desc::stencil::kStencilFail, f.fail);
    sp.put(desc::stencil::kDepthFail, f.depth_fail);
    sp.put(desc::stencil::kDepthPass, f.pass);
    sp.put(desc::stencil::kReferenceValue, f.reference);
    sp.put(desc::stencil::kMask, f.mask);
    if (!sp.ok()) [[unlikely]] return RswError::BadField;
    p.put(stencil_fields[k], word);
  }
  p.put(rs::kStencilWriteMaskFront, front.write_mask);
  p.put(rs::kStencilWriteMaskBack, back.write_mask);
  p.put(rs::kAlphaReferenceValue, unorm8_of(d.alpha_reference));
  // Word 8.
  p.put(rs::kAlphaTestFunc, d.alpha_test ? d.alpha_test_func : cf::kAlways);
  p.put(rs::kMsaa, d.multisample ? 0xD : 0);
  p.put(rs::kAlphaToCoverage, d.alpha_to_coverage ? 1 : 0);
  p.put(rs::kAlphaToOne, d.alpha_to_one ? 1 : 0);
  const uint32_t draw_mode = d.mode == PrimitiveMode::Points ? desc::draw_mode::kPoints
                             : is_line_mode(d.mode)          ? desc::draw_mode::kLines
                                                             : desc::draw_mode::kTriangles;
  p.put(rs::kDrawMode, draw_mode);
  p.put(rs::kSampleMask, d.sample_mask & 0xF);
  p.put(rs::kFragColorRegister0, d.color_register);
  p.put(rs::kFragColorRegister1, d.color_register);
  p.put(rs::kFragColorRegister2, d.color_register);
  p.put(rs::kFragColorRegister3, d.color_register);
  // Word 9.
  p.put(rs::kFsFirstInstrLength, d.first_instruction_length);
  p.put(rs::kShaderAddress, d.shader_va);
  // Words 10, 11, 15: the varying types.
  const desc::DescriptorField types[10] = {rs::kVaryingType0, rs::kVaryingType1, rs::kVaryingType2, rs::kVaryingType3, rs::kVaryingType4,
                                           rs::kVaryingType5, rs::kVaryingType6, rs::kVaryingType7, rs::kVaryingType8, rs::kVaryingType9};
  for (uint32_t i = 0; i < d.varying_count; ++i) {
    const uint32_t t = d.varying_types[i];
    if (t > desc::varying_type::kVec4Unorm8) [[unlikely]] return RswError::BadField;
    if (i < 10) {
      p.put(types[i], t);
    } else if (i == 10) {
      p.put(rs::kVaryingType10Low, t & 3);
      p.put(rs::kVaryingType10High, t >> 2);
    } else {
      p.put(rs::kVaryingType11, t);
    }
  }
  // Word 11: uniforms (the PP reads fp16 uniforms; the address is of a 4-byte array holding the block's VA).
  const bool uniforms = d.uniforms_va != 0 && d.uniform_bytes != 0;
  if (uniforms) {
    p.put(rs::kUniformCount, uniform_count_code(d.uniform_bytes));
    p.put(rs::kUniformsAddress, d.uniforms_va);
  }
  // Word 12.
  if (d.sampler_count) p.put(rs::kTexturesAddress, d.textures_va);
  // Word 13.
  p.put(rs::kVaryingStride, d.varying_stride);
  p.put(rs::kHasSamplers, d.sampler_count ? 1 : 0);
  p.put(rs::kHasUniforms, uniforms ? 1 : 0);
  p.put(rs::kEarlyZ, early_z_allowed(d) ? 1 : 0);
  p.put(rs::kPixelKill, pixel_kill_allowed(d) ? 1 : 0);
  p.put(rs::kSamplerCount, d.sampler_count);
  p.put(rs::kFragColor1Register, d.color1_register);
  // Word 14.
  p.put(rs::kFrontFaceCcw, d.front_ccw ? 1 : 0);
  p.put(rs::kDithering, d.dithering ? 1 : 0);
  p.put(rs::kUniformBit, uniforms ? 1 : 0);
  // Word 15.
  if (d.varying_count) p.put(rs::kVaryingsAddress, d.varyings_va);
  return p.ok() ? RswError::None : RswError::BadField;
}

// ----------------------------------------------------------------------------------------------------------------------------------- 11.6

Wrap effective_wrap(Wrap wrap, bool min_nearest) {
  if (!min_nearest) return wrap;
  if (wrap == Wrap::Clamp) return Wrap::ClampToEdge;
  if (wrap == Wrap::MirrorClamp) return Wrap::MirrorClampToEdge;
  return wrap;
}

TextureLods texture_lods(const TextureDesc& t) {
  TextureLods l;
  l.min = clamp_i32(sixteenths_of(t.min_lod), 0, 255);
  const int32_t levels = t.levels ? static_cast<int32_t>(t.levels) : 1;
  const int32_t sampler_max = clamp_i32(sixteenths_of(t.max_lod), 0, 255);
  const int32_t by_levels = l.min + (levels - 1) * 16;
  l.max = t.mip_filter == MipFilter::None ? l.min : (sampler_max < by_levels ? sampler_max : by_levels);
  l.max = clamp_i32(l.max, 0, 255);
  int32_t delta = 0;
  const bool mip_field_zero = t.mip_filter != MipFilter::Linear;
  if (t.min_nearest) delta = 8;   // +0.5
  if (t.min_nearest && t.mag_nearest && mip_field_zero && l.min != l.max) delta = -1;   // -1/16 instead
  l.bias = clamp_i32(sixteenths_of(t.lod_bias) + delta, -256, 255);
  return l;
}

bool build_texture_descriptor(const TextureDesc& t, ArrayView<uint32_t> out) {
  if (out.size() < kTextureDescriptorWords || t.levels == 0 || t.levels > kTextureMipAddresses || t.width == 0 || t.height == 0 || t.depth == 0)
      [[unlikely]]
    return false;
  if (t.max_anisotropy == 0 || t.max_anisotropy > 16) [[unlikely]] return false;
  ArrayView<uint32_t> w = out.first(kTextureDescriptorWords);
  w.fill(0);
  Packer p(w);
  p.put(td::kTexelFormat, t.format);
  p.put(td::kReverseComponentOrder, t.reverse_order ? 1 : 0);
  p.put(td::kSwapRb, t.swap_rb ? 1 : 0);
  p.put(td::kRange, t.range);
  if (!t.tiled) {
    p.put(td::kHasStride, 1);
    p.put(td::kStride, t.stride);
  }
  p.put(td::kUnnormCoords, t.unnormalized ? 1 : 0);
  p.put(td::kCubeMap, t.cube ? 1 : 0);
  p.put(td::kSamplerDim, t.cube ? desc::sampler_dimension::k3D : t.dimension);
  const TextureLods lods = texture_lods(t);
  p.put(td::kMinLod, static_cast<uint32_t>(lods.min));
  p.put(td::kMaxLod, static_cast<uint32_t>(lods.max));
  p.put(td::kLodBias, static_cast<uint32_t>(lods.bias) & 0x1FF);
  p.put(td::kMaxAnisotropy, t.max_anisotropy);
  p.put(td::kMipfilter, t.mip_filter == MipFilter::Linear ? desc::mipfilter::kLinear : desc::mipfilter::kNearest);
  p.put(td::kMinImgFilterNearest, t.min_nearest ? 1 : 0);
  p.put(td::kMagImgFilterNearest, t.mag_nearest ? 1 : 0);
  p.put(td::kWrapS, static_cast<uint32_t>(effective_wrap(t.wrap_s, t.min_nearest)));
  p.put(td::kWrapT, static_cast<uint32_t>(effective_wrap(t.wrap_t, t.min_nearest)));
  p.put(td::kWrapR, static_cast<uint32_t>(effective_wrap(t.wrap_r, t.min_nearest)));
  p.put(td::kWidth, t.width);
  p.put(td::kHeight, t.height);
  p.put(td::kDepth, t.depth);
  p.put(td::kBorderRed, unorm16_of(t.border[0]));
  p.put(td::kBorderGreen, unorm16_of(t.border[1]));
  p.put(td::kBorderBlue, unorm16_of(t.border[2]));
  p.put(td::kBorderAlpha, unorm16_of(t.border[3]));
  p.put(td::kLayout, t.tiled ? desc::texture_layout::kTiled : desc::texture_layout::kLinear);
  const desc::DescriptorField mips[kTextureMipAddresses] = {td::kMip0, td::kMip1, td::kMip2, td::kMip3, td::kMip4, td::kMip5,
                                                            td::kMip6, td::kMip7, td::kMip8, td::kMip9, td::kMip10};
  for (uint32_t i = 0; i < t.levels; ++i) p.put(mips[i], t.mip_va[i]);
  return p.ok();
}

// ----------------------------------------------------------------------------------------------------------------------------------- 11.7-11.9

RenderFormatInfo render_format_info(RenderFormat f) {
  // code, swap R/B, tile-buffer layout (R in bits 3:0 .. A in 15:12), fp16 tile buffer, depth, bytes per pixel (11.8).
  static constexpr RenderFormatInfo kTable[] = {
      {0x00, false, 0x8565, false, false, 2},   // B5G6R5
      {0x01, false, 0x8565, false, false, 2},   // B5G5R5A1, programmed as 5/6/5/8 like Mesa (16)
      {0x02, false, 0x8444, false, false, 2},   // B4G4R4A4
      {0x03, false, 0x8888, false, false, 4},   // BGRA8
      {0x03, true, 0x8888, false, false, 4},    // RGBA8
      {0x04, true, 0x8888, false, false, 1},    // R8
      {0x05, true, 0x0000, false, false, 2},    // RG8
      {0x06, true, 0x0000, true, false, 8},     // RGBA16F
      {0x07, true, 0x0000, true, false, 2},     // R16F
      {0x08, true, 0x0000, true, false, 4},     // RG16F
      {0x0E, false, 0x0000, false, true, 2},    // Z16
      {0x0F, false, 0x0000, false, true, 4},    // Z24S8 (and Z24X8)
  };
  const uint32_t i = static_cast<uint32_t>(f);
  return kTable[i < sizeof(kTable) / sizeof(kTable[0]) ? i : 3];
}

bool build_write_back(const WriteBackTarget& t, uint32_t (&out)[reg::kWbWords]) {
  for (uint32_t& w : out) w = 0;
  if (t.source == WbSource::Disabled) return true;
  const RenderFormatInfo info = render_format_info(t.format);
  if (info.depth != (t.source == WbSource::DepthStencil)) [[unlikely]] return false;
  if (!aligned(t.va, 8) || (t.samples != 1 && t.samples != 4)) [[unlikely]] return false;
  if (t.tiled ? (t.width == 0 || t.width > kMaxFrameSide) : (t.stride == 0 || !aligned(t.stride, 8))) [[unlikely]] return false;
  out[0] = static_cast<uint32_t>(t.source);
  out[1] = t.va;
  out[2] = info.code;
  out[3] = 0;                                                   // no downsampling (every driver)
  out[4] = t.tiled ? 2 : 0;                                     // interleaved blocks, or linear
  out[5] = t.tiled ? (t.width + kTilePixels - 1) / kTilePixels : t.stride / 8;
  out[6] = info.swap_rb ? 1u << 2 : 0;
  out[7] = t.samples == 4 ? 0xF : 0;
  out[8] = t.samples == 4 ? t.mrt_pitch : 0;
  return true;
}

bool build_pp_frame(const PpFrameDesc& d, PpFrame* out) {
  const FrameGeometry& g = d.geometry;
  if (g.width == 0 || g.height == 0 || !aligned(d.background_rsw_va, 64) || !aligned(d.stack_va, 64) || d.stack_slots > 0xFFFF) [[unlikely]]
    return false;
  PpFrame frame;
  ArrayView<uint32_t> w(frame.frame, kPpFrameWords);
  Packer p(w);
  p.put(pf::kRenderAddress, d.background_rsw_va);
  p.put(pf::kVertexAddress, 0);
  p.put(pf::kFp16Tilebuffer, d.fp16_tilebuffer ? 1 : 0);
  p.put(pf::kEarlyZ, d.early_z ? 1 : 0);
  p.put(pf::kClearValueDepth, unorm_of(d.clear.depth, kF16777215, 0xFFFFFF));
  p.put(pf::kClearValueStencil, d.clear.stencil);
  if (d.fp16_tilebuffer) {
    const uint32_t lo = unorm16_of(d.clear.color[0]) | unorm16_of(d.clear.color[1]) << 16;
    const uint32_t hi = unorm16_of(d.clear.color[2]) | unorm16_of(d.clear.color[3]) << 16;
    // Words 6-7 hold the 16-bit value; 8-9 repeat it, as the 8-bit case repeats its word (no source gives 8-9 for this case).
    frame.frame[6] = frame.frame[8] = lo;
    frame.frame[7] = frame.frame[9] = hi;
  } else {
    const uint32_t rgba = unorm8_of(d.clear.color[0]) | unorm8_of(d.clear.color[1]) << 8 | unorm8_of(d.clear.color[2]) << 16 |
                          unorm8_of(d.clear.color[3]) << 24;
    frame.frame[6] = frame.frame[7] = frame.frame[8] = frame.frame[9] = rgba;
  }
  p.put(pf::kBoundingBoxRight, g.width);
  p.put(pf::kBoundingBoxLeft, 0);
  p.put(pf::kBoundingBoxBottom, g.height);
  p.put(pf::kFragmentStackSize, d.stack_slots);
  p.put(pf::kFragmentStackPointerInitialValue, d.stack_slots);
  p.put(pf::kOriginX, 1);
  p.put(pf::kOriginY, 2 * g.height);   // Mesa: 2 x height, stored 2 x height - 1 (16, "Origin Y")
  p.put(pf::kSubpixelSpecifier, 0x77);
  p.put(pf::kTiebreakMode, 1);
  p.put(pf::kPolygonTileAmountX, g.shift_w);
  p.put(pf::kPolygonTileAmountY, g.shift_h);
  p.put(pf::kPolygonTileSize, g.shift_min);
  p.put(pf::kScaleFragcoord, 1);
  p.put(pf::kScaleDerivatives, 1);
  p.put(pf::kFlipDitheringMatrix, 1);
  p.put(pf::kFlipFragcoord, 1);
  p.put(pf::kFlipDerivatives, 1);
  p.put(pf::kTilebufferChannelLayout, d.tilebuffer_layout);
  if (!p.ok()) [[unlikely]] return false;
  for (uint32_t i = 0; i < kPpFrameWords; ++i) out->frame[i] = frame.frame[i];
  return true;
}

// ----------------------------------------------------------------------------------------------------------------------------------- 11.10

namespace {

constexpr uint32_t kClearProgram[8] = {0x00020425, 0x0000000C, 0x01E007CF, 0xB0000000, 0x000005F5, 0, 0, 0};
constexpr uint32_t kReloadProgram[8] = {0x000005E6, 0xF1003C20, 0, 0x39001000, 0x00000E4E, 0x000007CF, 0, 0};
constexpr uint32_t kF4096 = 0x45800000;

void store_words(ByteView out, uint64_t at, ArrayView<const uint32_t> words) {
  for (uint64_t i = 0; i < words.size(); ++i) store_le32(out, at + 4 * i, words[i]);
}

}  // namespace

bool write_static_buffer(ByteView out, uint32_t va) {
  if (out.size() < kStaticBufferBytes || !aligned(va, 64) || va > 0xFFFFFFFFu - kStaticBufferBytes) [[unlikely]] return false;
  ByteView b = out.first(kStaticBufferBytes);
  b.fill(0);
  uint32_t rsw[kRswWords] = {};
  rsw[8] = 0x0000F008;
  rsw[9] = va + kClearProgramOffset;   // the address alone (Mesa)
  rsw[13] = 0x100;
  store_words(b, kStaticRswOffset, ArrayView<const uint32_t>(rsw, kRswWords));
  store_words(b, kClearProgramOffset, ArrayView<const uint32_t>(kClearProgram, 8));
  store_words(b, kReloadProgramOffset, ArrayView<const uint32_t>(kReloadProgram, 8));
  b[kReloadIndicesOffset] = 0, b[kReloadIndicesOffset + 1] = 1, b[kReloadIndicesOffset + 2] = 2;
  const uint32_t positions[12] = {kF4096, kFloatZero, kFloatOne, kFloatOne, kFloatZero, kFloatZero, kFloatOne, kFloatOne,
                                  kFloatZero, kF4096, kFloatOne, kFloatOne};
  store_words(b, kStaticPositionsOffset, ArrayView<const uint32_t>(positions, 12));
  return true;
}

DrawResult write_reload_draw(const ReloadDesc& d, ByteView scratch, uint32_t scratch_va, CommandWriter& plbu) {
  constexpr uint32_t kRsw = 0x000, kPositions = 0x040, kTexcoords = 0x080, kTextureList = 0x0C0, kTexture = 0x100;
  const FrameGeometry& g = d.geometry;
  if (scratch.size() < kReloadScratchBytes || !aligned(scratch_va, 64) || scratch_va > 0xFFFFFFFFu - kReloadScratchBytes ||
      !aligned(d.static_va, 64) || d.w == 0 || d.h == 0 || d.x >= g.width || d.y >= g.height || d.w > g.width - d.x || d.h > g.height - d.y ||
      d.sample > 3) [[unlikely]]
    return DrawResult::BadDraw;
  constexpr uint32_t kCommands = 4 + 1 + 1 + 1 + 1 + 1 + 1 + 1;
  if (plbu.space() < kCommands * kCommandBytes) [[unlikely]] return DrawResult::NoSpace;

  // The texture: the old surface, unnormalised, 2D, nearest, clamp to edge (11.10).
  TextureDesc tex = d.texture;
  tex.unnormalized = true;
  tex.dimension = desc::sampler_dimension::k2D;
  tex.cube = false;
  tex.depth = 1;
  tex.min_nearest = tex.mag_nearest = true;
  tex.mip_filter = MipFilter::None;
  tex.wrap_s = tex.wrap_t = tex.wrap_r = Wrap::ClampToEdge;
  tex.levels = 1;
  tex.min_lod = tex.max_lod = tex.lod_bias = kFloatZero;
  tex.max_anisotropy = 1;
  if (d.depth_stencil) tex.format = desc::texel_format::kZ24s8Rld;
  uint32_t texture_words[kTextureDescriptorWords] = {};
  if (!build_texture_descriptor(tex, ArrayView<uint32_t>(texture_words, kTextureDescriptorWords))) [[unlikely]] return DrawResult::BadDraw;

  // The RSW: the reload program, one sampler, varying 0 a vec2 fp32 of stride 8, ONE/ZERO, every function ALWAYS.
  RenderStateDesc r;
  r.reload = true;
  r.shader_va = d.static_va + kReloadProgramOffset;
  r.first_instruction_length = kReloadProgram[0] & 0x1F;
  r.varying_count = 1;
  r.varying_types[0] = desc::varying_type::kVec2Fp32;
  r.varyings_va = scratch_va + kTexcoords;
  r.varying_stride = 8;
  r.textures_va = scratch_va + kTextureList;
  r.sampler_count = 1;
  r.depth_test = false;
  r.multisample = d.multisample;
  r.sample_mask = d.multisample ? static_cast<uint8_t>(1u << d.sample) : 0xF;
  if (d.depth_stencil) {
    r.color_mask = 0;
    r.writes_depth_stencil = !d.z16;
    r.depth_test = true, r.depth_write = true, r.depth_func = desc::compare_func::kAlways;
    r.stencil = true;
    r.front.func = desc::compare_func::kAlways;
    r.front.fail = r.front.depth_fail = r.front.pass = desc::stencil_op::kReplace;
    r.front.write_mask = 0xFF;
  }
  uint32_t rsw[kRswWords] = {};
  if (build_render_state(r, ArrayView<uint32_t>(rsw, kRswWords)) != RswError::None) [[unlikely]] return DrawResult::BadDraw;

  // Positions (x+w, y), (x, y), (x, y+h) and the matching coordinates.
  const uint32_t x0 = float_of_int(d.x), y0 = float_of_int(d.y), x1 = float_of_int(int64_t{d.x} + d.w), y1 = float_of_int(int64_t{d.y} + d.h);
  const uint32_t positions[12] = {x1, y0, kFloatOne, kFloatOne, x0, y0, kFloatOne, kFloatOne, x0, y1, kFloatOne, kFloatOne};
  const uint32_t coords[6] = {x1, y0, x0, y0, x0, y1};
  ByteView s = scratch.first(kReloadScratchBytes);
  s.fill(0);
  store_words(s, kRsw, ArrayView<const uint32_t>(rsw, kRswWords));
  store_words(s, kPositions, ArrayView<const uint32_t>(positions, 12));
  store_words(s, kTexcoords, ArrayView<const uint32_t>(coords, 6));
  store_le32(s, kTextureList, scratch_va + kTexture);
  store_words(s, kTexture, ArrayView<const uint32_t>(texture_words, kTextureDescriptorWords));

  // VIEWPORT (full frame), RSW_VERTEX_ARRAY, SCISSORS, UNKNOWN2, UNKNOWN1, INDICES, INDEXED_DEST, DRAW_ELEMENTS(0xF, 0, 3).
  Command scissors;
  if (!pack_scissor(Scissor{d.x, d.y, d.x + d.w, d.y + d.h}, &scissors)) [[unlikely]] return DrawResult::BadDraw;
  const auto state = [&](uint32_t reg, uint32_t value) { plbu.put(value, plbu::kStateW1 | reg); };
  state(plbu::kViewportLeft, kFloatZero);
  state(plbu::kViewportRight, float_of_int(g.width));
  state(plbu::kViewportBottom, kFloatZero);
  state(plbu::kViewportTop, float_of_int(g.height));
  plbu.put(scratch_va + kRsw, plbu::kRswVertexArrayW1 | (scratch_va + kPositions) >> 4);
  plbu.put(scissors);
  state(plbu::kPrimitiveSetup, plbu::kUnknown2W0);
  state(plbu::kUnknown1, 0);
  state(plbu::kIndices, d.static_va + kReloadIndicesOffset);
  state(plbu::kIndexedDest, scratch_va + kPositions);
  plbu.put(3u << 24 | 0, plbu::kDrawElementsW1 | static_cast<uint32_t>(PrimitiveMode::Rectangle) << 16);
  return plbu.ok() ? DrawResult::Written : DrawResult::NoSpace;
}

DrawResult write_fill_draw(const FillDesc& d, ByteView scratch, uint32_t scratch_va, CommandWriter& plbu) {
  constexpr uint32_t kRsw = 0x000, kPositions = 0x040;
  const FrameGeometry& g = d.geometry;
  const bool depth_in_range = (d.depth & 0x80000000u) == 0 && d.depth <= kFloatOne;   // +0 .. 1.0 (bit patterns order like the values)
  if (scratch.size() < kFillScratchBytes || !aligned(scratch_va, 64) || scratch_va > 0xFFFFFFFFu - kFillScratchBytes || !aligned(d.static_va, 64) ||
      d.w == 0 || d.h == 0 || d.x >= g.width || d.y >= g.height || d.w > g.width - d.x || d.h > g.height - d.y || !depth_in_range) [[unlikely]]
    return DrawResult::BadDraw;
  if (plbu.space() < fill_draw_commands() * kCommandBytes) [[unlikely]] return DrawResult::NoSpace;

  RenderStateDesc r;
  r.shader_va = d.static_va + kClearProgramOffset;
  r.first_instruction_length = kClearProgram[0] & 0x1F;
  r.color_mask = 0;
  r.multisample = d.multisample;
  if (d.write_depth) r.depth_test = true, r.depth_write = true, r.depth_func = desc::compare_func::kAlways;
  if (d.write_stencil) {
    r.stencil = true;
    r.front.func = desc::compare_func::kAlways;
    r.front.fail = r.front.depth_fail = r.front.pass = desc::stencil_op::kReplace;
    r.front.reference = d.stencil;
    r.front.write_mask = 0xFF;
  }
  uint32_t rsw[kRswWords] = {};
  if (build_render_state(r, ArrayView<uint32_t>(rsw, kRswWords)) != RswError::None) [[unlikely]] return DrawResult::BadDraw;
  const uint32_t x0 = float_of_int(d.x), y0 = float_of_int(d.y), x1 = float_of_int(int64_t{d.x} + d.w), y1 = float_of_int(int64_t{d.y} + d.h);
  const uint32_t positions[12] = {x1, y0, d.depth, kFloatOne, x0, y0, d.depth, kFloatOne, x0, y1, d.depth, kFloatOne};
  ByteView s = scratch.first(kFillScratchBytes);
  s.fill(0);
  store_words(s, kRsw, ArrayView<const uint32_t>(rsw, kRswWords));
  store_words(s, kPositions, ArrayView<const uint32_t>(positions, 12));

  Command scissors;
  if (!pack_scissor(Scissor{d.x, d.y, d.x + d.w, d.y + d.h}, &scissors)) [[unlikely]] return DrawResult::BadDraw;
  const auto state = [&](uint32_t reg, uint32_t value) { plbu.put(value, plbu::kStateW1 | reg); };
  state(plbu::kViewportLeft, kFloatZero);
  state(plbu::kViewportRight, float_of_int(g.width));
  state(plbu::kViewportBottom, kFloatZero);
  state(plbu::kViewportTop, float_of_int(g.height));
  state(plbu::kDepthRangeNear, kFloatZero);
  state(plbu::kDepthRangeFar, kFloatOne);
  plbu.put(scratch_va + kRsw, plbu::kRswVertexArrayW1 | (scratch_va + kPositions) >> 4);
  plbu.put(scissors);
  state(plbu::kPrimitiveSetup, plbu::kUnknown2W0);
  state(plbu::kUnknown1, 0);
  state(plbu::kIndices, d.static_va + kReloadIndicesOffset);
  state(plbu::kIndexedDest, scratch_va + kPositions);
  plbu.put(3u << 24 | 0, plbu::kDrawElementsW1 | static_cast<uint32_t>(PrimitiveMode::Rectangle) << 16);
  return plbu.ok() ? DrawResult::Written : DrawResult::NoSpace;
}

DrawResult write_resolve_draw(const ResolveDrawDesc& d, ByteView scratch, uint32_t scratch_va, CommandWriter& plbu) {
  constexpr uint32_t kRsw = 0x000, kPositions = 0x040, kTexcoords = 0x080, kTextureList = 0x0C0, kTextures = 0x100;
  const FrameGeometry& g = d.geometry;
  if (scratch.size() < kResolveScratchBytes || !aligned(scratch_va, 64) || scratch_va > 0xFFFFFFFFu - kResolveScratchBytes ||
      !aligned(d.static_va, 64) || !aligned(d.shader_va, 32) || d.shader_va == 0 || d.w == 0 || d.h == 0 || d.w > g.width || d.h > g.height ||
      d.samples == 0 || d.samples > 4 || !aligned(d.mrt_pitch, 64) || (d.samples > 1 && d.mrt_pitch == 0)) [[unlikely]]
    return DrawResult::BadDraw;
  if (uint64_t{d.texture.mip_va[0]} + uint64_t{d.samples - 1} * d.mrt_pitch > 0xFFFFFFFFull) [[unlikely]] return DrawResult::BadDraw;
  constexpr uint32_t kCommands = 4 + 1 + 1 + 1 + 1 + 1 + 1 + 1;
  if (plbu.space() < kCommands * kCommandBytes) [[unlikely]] return DrawResult::NoSpace;

  ByteView s = scratch.first(kResolveScratchBytes);
  s.fill(0);
  // One descriptor per sample: the copy of that sample, unnormalised, 2D, nearest, clamp to edge.
  for (uint32_t sample = 0; sample < d.samples; ++sample) {
    TextureDesc tex = d.texture;
    tex.unnormalized = true;
    tex.dimension = desc::sampler_dimension::k2D;
    tex.cube = false;
    tex.depth = 1;
    tex.min_nearest = tex.mag_nearest = true;
    tex.mip_filter = MipFilter::None;
    tex.wrap_s = tex.wrap_t = tex.wrap_r = Wrap::ClampToEdge;
    tex.levels = 1;
    tex.min_lod = tex.max_lod = tex.lod_bias = kFloatZero;
    tex.max_anisotropy = 1;
    tex.mip_va[0] = d.texture.mip_va[0] + sample * d.mrt_pitch;
    uint32_t words[kTextureDescriptorWords] = {};
    if (!build_texture_descriptor(tex, ArrayView<uint32_t>(words, kTextureDescriptorWords))) [[unlikely]] return DrawResult::BadDraw;
    const uint32_t at = kTextures + sample * kTextureDescriptorWords * 4;
    store_words(s, at, ArrayView<const uint32_t>(words, kTextureDescriptorWords));
    store_le32(s, kTextureList + 4 * sample, scratch_va + at);
  }

  RenderStateDesc r;
  r.reload = true;
  r.shader_va = d.shader_va;
  r.first_instruction_length = d.first_instruction_length;
  r.color_register = d.color_register;
  r.varying_count = 1;
  r.varying_types[0] = desc::varying_type::kVec4Fp32;
  r.varyings_va = scratch_va + kTexcoords;
  r.varying_stride = 16;
  r.textures_va = scratch_va + kTextureList;
  r.sampler_count = d.samples;
  uint32_t rsw[kRswWords] = {};
  if (build_render_state(r, ArrayView<uint32_t>(rsw, kRswWords)) != RswError::None) [[unlikely]] return DrawResult::BadDraw;

  const uint32_t x1 = float_of_int(d.w), y1 = float_of_int(d.h);
  const uint32_t positions[12] = {x1, kFloatZero, kFloatOne, kFloatOne, kFloatZero, kFloatZero, kFloatOne, kFloatOne, kFloatZero, y1, kFloatOne, kFloatOne};
  const uint32_t coords[12] = {x1, kFloatZero, kFloatZero, kFloatOne, kFloatZero, kFloatZero, kFloatZero, kFloatOne, kFloatZero, y1, kFloatZero, kFloatOne};
  store_words(s, kRsw, ArrayView<const uint32_t>(rsw, kRswWords));
  store_words(s, kPositions, ArrayView<const uint32_t>(positions, 12));
  store_words(s, kTexcoords, ArrayView<const uint32_t>(coords, 12));

  Command scissors;
  if (!pack_scissor(Scissor{0, 0, d.w, d.h}, &scissors)) [[unlikely]] return DrawResult::BadDraw;
  const auto state = [&](uint32_t reg, uint32_t value) { plbu.put(value, plbu::kStateW1 | reg); };
  state(plbu::kViewportLeft, kFloatZero);
  state(plbu::kViewportRight, float_of_int(g.width));
  state(plbu::kViewportBottom, kFloatZero);
  state(plbu::kViewportTop, float_of_int(g.height));
  plbu.put(scratch_va + kRsw, plbu::kRswVertexArrayW1 | (scratch_va + kPositions) >> 4);
  plbu.put(scissors);
  state(plbu::kPrimitiveSetup, plbu::kUnknown2W0);
  state(plbu::kUnknown1, 0);
  state(plbu::kIndices, d.static_va + kReloadIndicesOffset);
  state(plbu::kIndexedDest, scratch_va + kPositions);
  plbu.put(3u << 24 | 0, plbu::kDrawElementsW1 | static_cast<uint32_t>(PrimitiveMode::Rectangle) << 16);
  return plbu.ok() ? DrawResult::Written : DrawResult::NoSpace;
}

}  // namespace hardware::mali_utgard
