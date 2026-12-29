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

// Mali Utgard rendering state and surfaces (docs/Hardware/Arm/MaliUtgard.md 9.6, 11.1, 11.2, 11.5-11.10, MaliUtgard.Descriptors.md): the field
// packer (word-crossing fields, every modifier, failures that change nothing), the binary32 conversions, attribute and varying descriptors and the
// GP output layout, the uniform buffer, the RSW (Mesa's defaults, blending, depth, stencil, varyings, uniforms, early Z), texture descriptors (LOD
// rules, the GL_CLAMP quirk, mip addresses), PP frame words, write-back units and the format table, the static buffer and the reload draw (checked
// by the PLBU validator), the u-interleaved layout, tiling round trips and Mesa's miptree.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <set>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardSurface.hpp"

using namespace hardware;
using namespace hardware::mali_utgard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t fb(float f) { return __builtin_bit_cast(uint32_t, f); }
uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | uint32_t{p[3]} << 24; }
ArrayView<const uint32_t> cview(const uint32_t* w, uint64_t n) { return ArrayView<const uint32_t>(w, n); }

// --- fields and conversions

void test_fields() {
  uint32_t w[16] = {};
  ArrayView<uint32_t> v(w, 16);
  // Mip 0: 26 bits from bit 222 (word 6 bit 30 into word 7), shr(6).
  CHECK(put_field(v, desc::texture_descriptor::kMip0, 0x12345640));
  const uint32_t stored = 0x12345640 >> 6;
  CHECK(w[6] == (stored & 3) << 30 && w[7] == stored >> 2);
  CHECK(raw_field(cview(w, 16), desc::texture_descriptor::kMip0) == stored);
  CHECK(field_value(cview(w, 16), desc::texture_descriptor::kMip0) == 0x12345640);
  // The neighbours are untouched by a later write to the field.
  w[6] |= 0x3FFFFFFF;
  w[7] |= 0xFF000000;
  CHECK(put_field(v, desc::texture_descriptor::kMip0, 0));
  CHECK(w[6] == 0x3FFFFFFF && w[7] == 0xFF000000);
  // Modifiers: shr needs the low bits clear, minus needs value >= minus, log2 needs a power of two; too wide fails; failures change nothing.
  uint32_t before[16];
  memcpy(before, w, sizeof w);
  CHECK(!put_field(v, desc::texture_descriptor::kMip1, 0x12345641));
  CHECK(!put_field(v, desc::pp_frame::kOriginY, 0));
  CHECK(!put_field(v, desc::texture_descriptor::kMaxAnisotropy, 3));
  CHECK(!put_field(v, desc::texture_descriptor::kTexelFormat, 64));
  CHECK(!put_field(v, desc::texture_descriptor::kMaxAnisotropy, 256));   // log2 8 does not fit 3 bits
  CHECK(memcmp(before, w, sizeof w) == 0);
  CHECK(put_field(v, desc::texture_descriptor::kMaxAnisotropy, 16) && raw_field(cview(w, 16), desc::texture_descriptor::kMaxAnisotropy) == 4);
  CHECK(field_value(cview(w, 16), desc::texture_descriptor::kMaxAnisotropy) == 16);
  uint32_t frame[23] = {};
  CHECK(!put_field(v, desc::pp_frame::kOriginY, 960));   // word 17 lies outside 16 words
  CHECK(put_field(ArrayView<uint32_t>(frame, 23), desc::pp_frame::kOriginY, 960) && frame[17] == 959);
  CHECK(field_value(cview(frame, 23), desc::pp_frame::kOriginY) == 960);
  // A field outside the words.
  CHECK(!put_field(ArrayView<uint32_t>(w, 6), desc::texture_descriptor::kMip0, 0));
  CHECK(raw_field(cview(w, 6), desc::texture_descriptor::kMip0) == 0);
  // Every field of the texture descriptor and the RSW at its largest value sets exactly its own bits.
  const desc::DescriptorField texture_fields[] = {
      desc::texture_descriptor::kTexelFormat, desc::texture_descriptor::kStride, desc::texture_descriptor::kUnknown1,
      desc::texture_descriptor::kLodBias,     desc::texture_descriptor::kWidth,  desc::texture_descriptor::kHeight,
      desc::texture_descriptor::kDepth,       desc::texture_descriptor::kBorderRed, desc::texture_descriptor::kBorderGreen,
      desc::texture_descriptor::kBorderBlue,  desc::texture_descriptor::kBorderAlpha, desc::texture_descriptor::kUnknown4,
      desc::texture_descriptor::kUnknown5,    desc::texture_descriptor::kMip0,   desc::texture_descriptor::kMip1,
      desc::texture_descriptor::kMip2,        desc::texture_descriptor::kMip3,   desc::texture_descriptor::kMip4,
      desc::texture_descriptor::kMip5,        desc::texture_descriptor::kMip6,   desc::texture_descriptor::kMip7,
      desc::texture_descriptor::kMip8,        desc::texture_descriptor::kMip9,   desc::texture_descriptor::kMip10,
      desc::texture_descriptor::kUnknown6,    desc::render_state::kShaderAddress, desc::render_state::kVaryingsAddress,
      desc::render_state::kSamplerCount,      desc::render_state::kVaryingType10Low, desc::render_state::kStencilFront};
  bool fields_ok = true;
  for (const desc::DescriptorField& f : texture_fields) {
    uint32_t words[16] = {};
    const uint64_t raw = (uint64_t{1} << f.size) - 1;
    fields_ok &= put_field(ArrayView<uint32_t>(words, 16), f, (raw << f.shift) + f.minus);
    uint32_t bits = 0;
    for (uint32_t x : words) bits += static_cast<uint32_t>(__builtin_popcount(x));
    fields_ok &= bits == f.size && raw_field(cview(words, 16), f) == raw;
  }
  CHECK(fields_ok);
  // The generated mip fields follow each other with no gap (26 bits each from bit 222) and end before Unknown 6 (bit 508).
  CHECK(desc::texture_descriptor::kMip10.bit == 222 + 10 * 26 && desc::texture_descriptor::kUnknown6.bit == 508);
  CHECK(desc::render_state::kBytes == 64 && desc::pp_frame::kWords == 23 && desc::texture_descriptor::kWords == 16);
}

void test_conversions() {
  CHECK(unorm8_of(fb(0)) == 0 && unorm8_of(fb(1)) == 255 && unorm8_of(fb(0.5f)) == 128 && unorm8_of(fb(-3)) == 0 && unorm8_of(fb(2)) == 255);
  CHECK(unorm8_of(0x7FC00000) == 0 && unorm8_of(fb(-0.0f)) == 0 && unorm8_of(fb(0.2f)) == 51);
  CHECK(unorm16_of(fb(0.5f)) == 32768 && unorm16_of(fb(1)) == 65535 && unorm16_of(fb(0.25f)) == 16384);
  CHECK(ulod_of(fb(1.5f), 8) == 24 && ulod_of(fb(20), 8) == 255 && ulod_of(fb(-1), 8) == 0 && ulod_of(0x7FC00000, 8) == 0);
  CHECK(slod_of(fb(-1.5f), 9) == 0x1E8 && slod_of(fb(100), 9) == 255 && slod_of(fb(-100), 9) == 0x100 && slod_of(fb(0.5f), 9) == 8);
  CHECK(sixteenths_of(fb(2.25f)) == 36 && sixteenths_of(fb(-0.0625f)) == -1 && sixteenths_of(fb(1e30f)) == (1 << 20));
}

// --- 11.1, 11.2

void test_vertex_descriptors() {
  VertexDescriptor d;
  CHECK(attribute_descriptor(0x10000000, 12, AttributeType::Float32, 3, &d) && d.w0 == 0x10000000 && d.w1 == (12u << 11 | 2));
  CHECK(attribute_descriptor(0x10000000, 4, AttributeType::Fixed16_16, 1, &d) && d.w1 == (4u << 11 | 0x101u << 2));
  CHECK(attribute_descriptor(0x10000000, 2, AttributeType::Uint8Normalized, 2, &d) && d.w1 == (2u << 11 | 9u << 2 | 1));
  CHECK(!attribute_descriptor(0, 4, AttributeType::Float32, 0, &d) && !attribute_descriptor(0, 4, AttributeType::Float32, 5, &d));
  CHECK(!attribute_descriptor(0, 4, static_cast<AttributeType>(0xC), 1, &d) && !attribute_descriptor(0, 1u << 21, AttributeType::Float32, 1, &d));
  CHECK(varying_descriptor(0x2000, 8, 4, true, &d) && d.w1 == (8u << 11 | 3 | 0x0C) && varying_descriptor(0x2000, 16, 3, false, &d) && d.w1 == (16u << 11 | 2));
  CHECK(position_varying(5).w1 == 0x8020 && (position_varying(5).w1 >> 11) == 16 && point_size_varying(5).w1 == 0x2021);

  const VaryingFormat formats[] = {{2, false}, {4, true}, {3, false}};
  GpOutputLayout l;
  CHECK(plan_gp_outputs(3, ArrayView<const VaryingFormat>(formats, 3), true, &l));
  CHECK(l.offset[0] == 0 && l.offset[1] == 8 && l.offset[2] == 16 && l.stride == 32 && l.varyings_offset == 64);
  CHECK(l.point_size_offset == 192 && l.total_bytes == 204 && l.descriptor_count() == 5);
  VertexDescriptor out[5];
  CHECK(write_varying_descriptors(l, ArrayView<const VaryingFormat>(formats, 3), 0x10000000, ArrayView<VertexDescriptor>(out, 5)));
  CHECK(out[0].w0 == 0x10000000 && out[0].w1 == 0x8020);
  CHECK(out[1].w0 == 0x10000040 && out[1].w1 == (32u << 11 | 1) && out[2].w0 == 0x10000048 && out[2].w1 == (32u << 11 | 3 | 0xC));
  CHECK(out[3].w0 == 0x10000050 && out[3].w1 == (32u << 11 | 2) && out[4].w0 == 0x100000C0 && out[4].w1 == 0x2021);
  CHECK(!write_varying_descriptors(l, ArrayView<const VaryingFormat>(formats, 3), 0x10000020, ArrayView<VertexDescriptor>(out, 5)));
  CHECK(!write_varying_descriptors(l, ArrayView<const VaryingFormat>(formats, 3), 0x10000000, ArrayView<VertexDescriptor>(out, 4)));
  CHECK(plan_gp_outputs(100, ArrayView<const VaryingFormat>(), false, &l) && l.stride == 0 && l.total_bytes == 1600 + 0 && l.varyings_offset == 1600);
  VaryingFormat many[13];
  CHECK(!plan_gp_outputs(3, ArrayView<const VaryingFormat>(many, 13), false, &l) && plan_gp_outputs(3, ArrayView<const VaryingFormat>(many, 12), false, &l));
  CHECK(l.stride == 192);
  many[0].components = 0;
  CHECK(!plan_gp_outputs(3, ArrayView<const VaryingFormat>(many, 1), false, &l) && !plan_gp_outputs(0, ArrayView<const VaryingFormat>(), false, &l));
  CHECK(!plan_gp_outputs(65536, ArrayView<const VaryingFormat>(), false, &l));
  CHECK(rsw_varying_type({2, false}) == 1 && rsw_varying_type({1, true}) == 3 && rsw_varying_type({3, false}) == 0 && rsw_varying_type({4, true}) == 2);
}

void test_uniforms() {
  GpUniformLayout l;
  CHECK(plan_gp_uniforms(10, 5, &l) && l.viewport_vec4 == 10 && l.constants_vec4 == 12 && l.total_vec4 == 17 && l.bytes() == 272);
  CHECK(!plan_gp_uniforms(303, 0, &l) && plan_gp_uniforms(302, 0, &l) && !plan_gp_uniforms(0, 303, &l));
  CHECK(plan_gp_uniforms(1, 1, &l));
  std::vector<uint8_t> out(64, 0xEE);
  const uint8_t app[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  const uint8_t constants[4] = {9, 9, 9, 9};
  const uint32_t scale[3] = {fb(400), fb(-240), fb(0.5f)}, translate[3] = {fb(400), fb(240), fb(0.5f)};
  CHECK(write_gp_uniforms(l, ConstByteView(app, 8), scale, translate, ConstByteView(constants, 4), ByteView(out.data(), out.size())));
  CHECK(out[0] == 1 && out[7] == 8 && out[8] == 0 && out[15] == 0);
  CHECK(le32(&out[16]) == fb(400) && le32(&out[20]) == fb(-240) && le32(&out[24]) == fb(0.5f) && le32(&out[28]) == 0);
  CHECK(le32(&out[32]) == fb(400) && le32(&out[36]) == fb(240) && le32(&out[44]) == 0 && out[48] == 9 && out[52] == 0);
  std::vector<uint8_t> small(63, 0xEE);
  CHECK(!write_gp_uniforms(l, ConstByteView(app, 8), scale, translate, ConstByteView(constants, 4), ByteView(small.data(), small.size())) && small[0] == 0xEE);
  uint8_t big[17] = {};
  CHECK(!write_gp_uniforms(l, ConstByteView(big, 17), scale, translate, ConstByteView(), ByteView(out.data(), out.size())));
  CHECK(!write_gp_uniforms(l, ConstByteView(), scale, translate, ConstByteView(big, 17), ByteView(out.data(), out.size())));
}

// --- 11.5

RenderStateDesc basic_rsw() {
  RenderStateDesc d;
  d.shader_va = 0x10000040;
  d.first_instruction_length = 5;
  return d;
}

void test_render_state() {
  // The uniform count code: the smallest c with s <= 8 x 2^c, 0 below 8, at most 15.
  CHECK(uniform_count_code(0) == 0 && uniform_count_code(7) == 0 && uniform_count_code(8) == 0 && uniform_count_code(9) == 1);
  CHECK(uniform_count_code(16) == 1 && uniform_count_code(17) == 2 && uniform_count_code(33) == 3 && uniform_count_code(1u << 20) == 15);
  bool code_ok = true;
  for (uint32_t s = 8; s <= 1u << 17; ++s) {
    uint32_t c = 0;
    while (s > (8u << c)) ++c;
    code_ok &= uniform_count_code(s) == (c < 15 ? c : 15);
  }
  CHECK(code_ok);

  uint32_t w[16];
  ArrayView<uint32_t> v(w, 16);
  CHECK(build_render_state(basic_rsw(), v) == RswError::None);
  const uint32_t blend_off = 2 | 2u << 3 | 0xBu << 6 | 3u << 11 | 0xBu << 16 | 3u << 20 | 0xCu << 24 | 0xFu << 28;
  CHECK(w[0] == 0 && w[1] == 0 && w[2] == blend_off);
  CHECK(w[3] == (7u << 1 | 1u << 4 | 1u << 5) && w[4] == 0xFFFF0000u);
  CHECK(w[5] == 0xFF000007u && w[6] == 0xFF000007u && w[7] == 0xFFFF);
  CHECK(w[8] == (7u | 2u << 10 | 0xFu << 12) && w[9] == (0x10000040u | 5));
  CHECK(w[10] == 0 && w[11] == 0 && w[12] == 0 && w[13] == (1u << 9 | 1u << 12) && w[14] == 1u << 12 && w[15] == 0);

  // Blending: MIN gets ONE/ZERO, SRC_ALPHA_SATURATE as an alpha factor is ONE, the constant colour in unorm8.
  RenderStateDesc d = basic_rsw();
  d.blend = true;
  d.rgb_func = desc::blend_func::kMin;
  d.rgb_src = desc::blend_factor_color::kSrcAlpha, d.rgb_dst = desc::blend_factor_color::kInvSrcAlpha;
  d.alpha_func = desc::blend_func::kAdd;
  d.alpha_src = desc::blend_factor_alpha::kSrcAlphaSat, d.alpha_dst = desc::blend_factor_alpha::kInvSrcAlpha;
  d.blend_constant[0] = fb(1), d.blend_constant[1] = fb(0.5f), d.blend_constant[2] = fb(0), d.blend_constant[3] = fb(0.2f);
  d.color_mask = 0x7;
  CHECK(build_render_state(d, v) == RswError::None);
  CHECK((w[2] & 7) == 4 && (w[2] >> 6 & 0x1F) == 0xB && (w[2] >> 11 & 0x1F) == 3 && (w[2] >> 16 & 0xF) == 0xB && (w[2] >> 20 & 0xF) == 8);
  CHECK(w[2] >> 28 == 7 && w[0] == (0u | 128u << 16) && w[1] == (255u | 51u << 16));
  CHECK((w[13] & (1u << 12)) == 0 && (w[13] & (1u << 9)) != 0);   // blending turns pixel kill off; early Z stays
  // Logic op: both functions 3 and the code in both source-factor positions.
  d = basic_rsw();
  d.logic_op = true, d.logic_op_code = desc::logic_op::kXor;
  CHECK(build_render_state(d, v) == RswError::None && (w[2] & 0x3F) == (3u | 3u << 3) && (w[2] >> 6 & 0xF) == 6 && (w[2] >> 16 & 0xF) == 6);
  // Depth: bit 0 only with test and write; the function ALWAYS without the test; the shader's depth register; polygon offset.
  d = basic_rsw();
  d.depth_test = true, d.depth_write = false, d.depth_func = desc::compare_func::kLequal;
  d.depth_near = fb(0.25f), d.depth_far = fb(0.75f);
  d.offset_factor = fb(1.5f), d.offset_units = fb(-2);
  CHECK(build_render_state(d, v) == RswError::None && (w[3] & 1) == 0 && (w[3] >> 1 & 7) == 3 && (w[3] & 0x30) == 0);
  CHECK((w[3] >> 16 & 0xFF) == 6 && w[3] >> 24 == 0xFC && w[4] == (16384u | 49151u << 16));
  d.depth_write = true, d.offset_factor = fb(100), d.offset_units = fb(-1000), d.depth_clip_far = false;
  CHECK(build_render_state(d, v) == RswError::None && (w[3] & 1) == 1 && (w[3] >> 16 & 0xFF) == 127 && w[3] >> 24 == 0x80 && (w[3] & 0x20) != 0);
  d = basic_rsw();
  d.writes_depth = true, d.depth_register = 3;
  CHECK(build_render_state(d, v) == RswError::None && (w[3] & 1) == 1 && (w[3] >> 6 & 0xF) == 3 && (w[3] & (1u << 11)) != 0);
  CHECK((w[13] & (1u << 9)) == 0 && (w[13] & (1u << 12)) == 0);   // a shader that writes depth: no early Z, no pixel kill
  // Stencil: one-sided copies the front face, two-sided keeps both.
  d = basic_rsw();
  d.stencil = true;
  d.front = StencilFace{desc::compare_func::kEqual, 1, 2, 3, 0x42, 0x0F, 0xF0};
  CHECK(build_render_state(d, v) == RswError::None && w[5] == (2u | 1u << 3 | 2u << 6 | 3u << 9 | 0x42u << 16 | 0x0Fu << 24) && w[6] == w[5]);
  CHECK((w[7] & 0xFFFF) == 0xF0F0);
  d.two_sided = true, d.back = StencilFace{};
  CHECK(build_render_state(d, v) == RswError::None && w[6] == 0xFF000007u && (w[7] & 0xFFFF) == (0xF0u | 0xFFu << 8));
  // Alpha test and multisampling, draw modes, colour registers.
  d = basic_rsw();
  d.alpha_test = true, d.alpha_test_func = desc::compare_func::kGreater, d.alpha_reference = fb(0.5f);
  d.multisample = true, d.alpha_to_coverage = true, d.sample_mask = 0x5, d.mode = PrimitiveMode::LineStrip, d.color_register = 2;
  d.color1_register = 4;
  CHECK(build_render_state(d, v) == RswError::None);
  CHECK(w[8] == (4u | 0xDu << 3 | 1u << 7 | 1u << 10 | 5u << 12 | 0x2222u << 16) && (w[7] >> 16 & 0xFF) == 128 && w[13] >> 28 == 4);
  CHECK((w[13] & (1u << 9)) == 0);   // alpha test: no early Z
  d.mode = PrimitiveMode::Points;
  CHECK(build_render_state(d, v) == RswError::None && (w[8] >> 10 & 3) == 0);
  // Twelve varying types across words 10, 11 and 15; uniforms; textures.
  d = basic_rsw();
  d.varying_count = 12;
  for (uint32_t i = 0; i < 12; ++i) d.varying_types[i] = static_cast<uint8_t>(i % 8);
  d.varying_types[10] = 6, d.varying_types[11] = 5;
  d.varyings_va = 0x10002000, d.varying_stride = 64;
  d.uniforms_va = 0x10003000, d.uniform_bytes = 64;
  d.textures_va = 0x10004000, d.sampler_count = 2;
  CHECK(build_render_state(d, v) == RswError::None);
  uint32_t want10 = 0;
  for (uint32_t i = 0; i < 10; ++i) want10 |= (i % 8) << (3 * i);
  CHECK(w[10] == (want10 | 2u << 30) && (w[15] & 1) == 1 && (w[15] >> 1 & 7) == 5 && (w[15] & ~0xFu) == 0x10002000);
  CHECK(w[11] == (3u | 0x10003000) && w[12] == 0x10004000);
  CHECK((w[13] & 0x1F) == 8 && (w[13] & (1u << 5)) != 0 && (w[13] & (1u << 7)) != 0 && (w[13] >> 14 & 0x3FFF) == 2 && (w[14] & (1u << 16)) != 0);
  // Discard: early Z and pixel kill off; a partial colour mask: pixel kill off.
  d = basic_rsw();
  d.discards = true;
  CHECK(build_render_state(d, v) == RswError::None && (w[13] & (1u << 9 | 1u << 12)) == 0);
  d = basic_rsw();
  d.color_mask = 0xE;
  CHECK(build_render_state(d, v) == RswError::None && (w[13] & (1u << 9)) != 0 && (w[13] & (1u << 12)) == 0);
  // Errors.
  d = basic_rsw(), d.shader_va = 0x10000050;
  CHECK(build_render_state(d, v) == RswError::BadAlignment);
  d = basic_rsw(), d.varyings_va = 8;
  CHECK(build_render_state(d, v) == RswError::BadAlignment);
  d = basic_rsw(), d.first_instruction_length = 32;
  CHECK(build_render_state(d, v) == RswError::BadField);
  d = basic_rsw(), d.varying_count = 13;
  CHECK(build_render_state(d, v) == RswError::BadField);
  d = basic_rsw(), d.varying_stride = 256;
  CHECK(build_render_state(d, v) == RswError::BadField);
  d = basic_rsw(), d.varying_count = 1, d.varying_types[0] = 8;
  CHECK(build_render_state(d, v) == RswError::BadField);
  d = basic_rsw(), d.sampler_count = 1u << 14;
  CHECK(build_render_state(d, v) == RswError::BadField);
  CHECK(build_render_state(basic_rsw(), ArrayView<uint32_t>(w, 15)) == RswError::BadField);
}

// --- 11.6

TextureDesc basic_texture() {
  TextureDesc t;
  t.format = desc::texel_format::kRgba8888;
  t.width = 256, t.height = 128;
  t.tiled = true;
  t.levels = 9;
  for (uint32_t i = 0; i < 9; ++i) t.mip_va[i] = 0x20000000 + 0x10000 * i;
  t.mip_filter = MipFilter::Linear;
  return t;
}

void test_texture_descriptor() {
  namespace tdf = desc::texture_descriptor;
  uint32_t w[16];
  ArrayView<uint32_t> v(w, 16);
  const ArrayView<const uint32_t> r(w, 16);
  TextureDesc t = basic_texture();
  CHECK(build_texture_descriptor(t, v));
  CHECK(field_value(r, tdf::kTexelFormat) == 0x16 && field_value(r, tdf::kLayout) == 3 && field_value(r, tdf::kHasStride) == 0);
  CHECK(field_value(r, tdf::kWidth) == 256 && field_value(r, tdf::kHeight) == 128 && field_value(r, tdf::kDepth) == 1);
  CHECK(field_value(r, tdf::kSamplerDim) == 1 && field_value(r, tdf::kMipfilter) == 3 && field_value(r, tdf::kMinLod) == 0);
  CHECK(field_value(r, tdf::kMaxLod) == 128 && field_value(r, tdf::kLodBias) == 0 && field_value(r, tdf::kMaxAnisotropy) == 1);
  CHECK(field_value(r, tdf::kMip0) == 0x20000000 && field_value(r, tdf::kMip8) == 0x20080000 && field_value(r, tdf::kMip9) == 0);
  // LOD rules (11.6): +0.5 for nearest minification; -1/16 instead when both filters are nearest, the mip field 0 and min != max.
  t = basic_texture(), t.min_nearest = true;
  CHECK(texture_lods(t).bias == 8);
  t.mag_nearest = true;
  CHECK(texture_lods(t).bias == 8);   // the mip field is 3 (linear)
  t.mip_filter = MipFilter::Nearest, t.levels = 4;
  CHECK(texture_lods(t).min == 0 && texture_lods(t).max == 48 && texture_lods(t).bias == -1);
  CHECK(build_texture_descriptor(t, v) && raw_field(r, tdf::kLodBias) == 0x1FF);
  t.mip_filter = MipFilter::None;   // max = min: the +0.5 again
  CHECK(texture_lods(t).max == 0 && texture_lods(t).bias == 8);
  t = basic_texture(), t.lod_bias = fb(1), t.min_nearest = true;
  CHECK(texture_lods(t).bias == 24);
  t = basic_texture(), t.min_lod = fb(2), t.max_lod = fb(3.5f);
  CHECK(texture_lods(t).min == 32 && texture_lods(t).max == 56);
  t = basic_texture(), t.lod_bias = fb(-40);
  CHECK(texture_lods(t).bias == -256);
  // The GL_CLAMP quirk.
  t = basic_texture(), t.wrap_s = Wrap::Clamp, t.wrap_t = Wrap::MirrorClamp, t.wrap_r = Wrap::ClampToBorder, t.min_nearest = true;
  CHECK(build_texture_descriptor(t, v) && field_value(r, tdf::kWrapS) == 1 && field_value(r, tdf::kWrapT) == 5 && field_value(r, tdf::kWrapR) == 3);
  t.min_nearest = false;
  CHECK(build_texture_descriptor(t, v) && field_value(r, tdf::kWrapS) == 2 && field_value(r, tdf::kWrapT) == 6);
  // Linear with a stride, cube maps, anisotropy, border colour, unnormalised coordinates.
  t = basic_texture(), t.tiled = false, t.stride = 1024, t.cube = true, t.max_anisotropy = 16, t.unnormalized = true;
  t.border[0] = fb(1), t.border[3] = fb(0.5f);
  CHECK(build_texture_descriptor(t, v) && field_value(r, tdf::kHasStride) == 1 && field_value(r, tdf::kStride) == 1024 && field_value(r, tdf::kLayout) == 0);
  CHECK(field_value(r, tdf::kCubeMap) == 1 && field_value(r, tdf::kSamplerDim) == 2 && field_value(r, tdf::kMaxAnisotropy) == 16);
  CHECK(field_value(r, tdf::kBorderRed) == 0xFFFF && field_value(r, tdf::kBorderAlpha) == 32768 && field_value(r, tdf::kUnnormCoords) == 1);
  // Errors.
  t = basic_texture(), t.tiled = false, t.stride = 40000;
  CHECK(!build_texture_descriptor(t, v));
  t = basic_texture(), t.levels = 12;
  CHECK(!build_texture_descriptor(t, v));
  t = basic_texture(), t.mip_va[3] += 0x20;
  CHECK(!build_texture_descriptor(t, v));
  t = basic_texture(), t.max_anisotropy = 3;
  CHECK(!build_texture_descriptor(t, v));
  t = basic_texture(), t.width = 8192;
  CHECK(!build_texture_descriptor(t, v));
  CHECK(!build_texture_descriptor(basic_texture(), ArrayView<uint32_t>(w, 15)));
}

// --- 11.7-11.9

void test_pp_frame_and_write_back() {
  PpFrameDesc d;
  CHECK(compute_geometry(800, 480, 512, &d.geometry));
  d.background_rsw_va = 0x10000000;
  d.clear.color[0] = fb(1), d.clear.color[3] = fb(1), d.clear.depth = fb(1), d.clear.stencil = 0x5A;
  d.stack_va = 0x10010000, d.stack_slots = 3;
  PpFrame f;
  CHECK(build_pp_frame(d, &f));
  CHECK(f.frame[0] == 0 && f.frame[1] == 0x10000000 && f.frame[2] == 0 && f.frame[3] == 0x2 && f.frame[4] == 0xFFFFFF && f.frame[5] == 0x5A);
  CHECK(f.frame[6] == 0xFF0000FF && f.frame[7] == 0xFF0000FF && f.frame[8] == 0xFF0000FF && f.frame[9] == 0xFF0000FF);
  CHECK(f.frame[10] == 799 && f.frame[11] == 479 && f.frame[12] == 0 && f.frame[13] == (3u | 3u << 16));
  CHECK(f.frame[16] == 1 && f.frame[17] == 959 && f.frame[18] == 0x77 && f.frame[19] == 1 && f.frame[20] == (2u | 0u << 16 | 0u << 28));
  CHECK(f.frame[21] == 0xE0C && f.frame[22] == 0x8888);
  // fp16 tile buffer: words 6-7 hold unorm16 RGBA.
  d.fp16_tilebuffer = true, d.tilebuffer_layout = 0, d.clear.color[1] = fb(0.5f);
  CHECK(build_pp_frame(d, &f) && (f.frame[3] & 1) == 1 && f.frame[6] == (0xFFFFu | 0x8000u << 16) && f.frame[7] == 0xFFFF0000u && f.frame[22] == 0);
  CHECK(f.frame[8] == f.frame[6] && f.frame[9] == f.frame[7]);
  CHECK(compute_geometry(4096, 4096, 512, &d.geometry) && build_pp_frame(d, &f) && f.frame[20] == (6u | 1u << 16 | 1u << 28));
  d.background_rsw_va = 0x10000020;
  CHECK(!build_pp_frame(d, &f));
  CHECK(pp_stack_address(0x1000, 3, 2) == 0x1000 + 2 * 3 * 0x400 && pp_stack_bytes(3, 4) == 12 * 0x400);

  // 11.8 table.
  struct Row {
    RenderFormat f;
    uint8_t code;
    bool swap;
    uint16_t layout;
    bool fp16;
  };
  const Row rows[] = {{RenderFormat::B5G6R5, 0, false, 0x8565, false},   {RenderFormat::B5G5R5A1, 1, false, 0x8565, false},
                      {RenderFormat::B4G4R4A4, 2, false, 0x8444, false}, {RenderFormat::Bgra8, 3, false, 0x8888, false},
                      {RenderFormat::Rgba8, 3, true, 0x8888, false},     {RenderFormat::R8, 4, true, 0x8888, false},
                      {RenderFormat::Rg8, 5, true, 0, false},            {RenderFormat::Rgba16F, 6, true, 0, true},
                      {RenderFormat::R16F, 7, true, 0, true},            {RenderFormat::Rg16F, 8, true, 0, true},
                      {RenderFormat::Z16, 0xE, false, 0, false},         {RenderFormat::Z24S8, 0xF, false, 0, false}};
  bool table_ok = true;
  for (const Row& row : rows) {
    const RenderFormatInfo i = render_format_info(row.f);
    table_ok &= i.code == row.code && i.swap_rb == row.swap && i.tilebuffer_layout == row.layout && i.fp16 == row.fp16;
  }
  CHECK(table_ok && render_format_info(RenderFormat::Z16).depth && !render_format_info(RenderFormat::Rgba8).depth);

  uint32_t wb[reg::kWbWords];
  WriteBackTarget t;
  t.source = WbSource::Color, t.format = RenderFormat::Rgba8, t.va = 0x30000000, t.stride = 3200;
  CHECK(build_write_back(t, wb) && wb[0] == 2 && wb[1] == 0x30000000 && wb[2] == 3 && wb[3] == 0 && wb[4] == 0 && wb[5] == 400 && wb[6] == 4);
  CHECK(wb[7] == 0 && wb[8] == 0 && wb[9] == 0 && wb[10] == 0 && wb[11] == 0);
  t.format = RenderFormat::Bgra8, t.tiled = true, t.width = 800, t.samples = 4, t.mrt_pitch = 0x180000;
  CHECK(build_write_back(t, wb) && wb[4] == 2 && wb[5] == 50 && wb[6] == 0 && wb[7] == 0xF && wb[8] == 0x180000);
  t = WriteBackTarget{};
  t.source = WbSource::DepthStencil, t.format = RenderFormat::Z24S8, t.va = 0x30000000, t.stride = 3200;
  CHECK(build_write_back(t, wb) && wb[0] == 1 && wb[2] == 0xF);
  t.format = RenderFormat::Rgba8;
  CHECK(!build_write_back(t, wb));
  t.source = WbSource::Color, t.format = RenderFormat::Z16;
  CHECK(!build_write_back(t, wb));
  t.format = RenderFormat::Rgba8, t.stride = 3204;
  CHECK(!build_write_back(t, wb));
  t.stride = 3200, t.va = 0x30000004;
  CHECK(!build_write_back(t, wb));
  t.va = 0x30000000, t.samples = 2;
  CHECK(!build_write_back(t, wb));
  t = WriteBackTarget{};
  wb[0] = 7;
  CHECK(build_write_back(t, wb) && wb[0] == 0 && wb[1] == 0);
}

// --- 11.10

void test_static_buffer_and_reload() {
  std::vector<uint8_t> buffer(4096, 0xCC);
  CHECK(write_static_buffer(ByteView(buffer.data(), buffer.size()), 0x10000000));
  CHECK(le32(&buffer[8 * 4]) == 0x0000F008 && le32(&buffer[9 * 4]) == 0x10000040 && le32(&buffer[13 * 4]) == 0x100 && le32(&buffer[0]) == 0);
  CHECK(le32(&buffer[0x40]) == 0x00020425 && le32(&buffer[0x48]) == 0x01E007CF && le32(&buffer[0x50]) == 0x000005F5 && le32(&buffer[0x54]) == 0);
  CHECK(le32(&buffer[0x80]) == 0x000005E6 && le32(&buffer[0x84]) == 0xF1003C20 && le32(&buffer[0x8C]) == 0x39001000 && le32(&buffer[0x94]) == 0x7CF);
  CHECK(buffer[0xC0] == 0 && buffer[0xC1] == 1 && buffer[0xC2] == 2 && buffer[0xC3] == 0);
  CHECK(le32(&buffer[0x100]) == fb(4096) && le32(&buffer[0x104]) == 0 && le32(&buffer[0x108]) == fb(1) && le32(&buffer[0x120]) == 0);
  CHECK(le32(&buffer[0x124]) == fb(4096) && buffer[4095] == 0);
  CHECK(!write_static_buffer(ByteView(buffer.data(), 4095), 0x10000000) && !write_static_buffer(ByteView(buffer.data(), 4096), 0x10000020));

  // A colour reload at the head of a PLBU list, checked by the validator.
  ReloadDesc r;
  r.static_va = 0x10000000;
  CHECK(compute_geometry(800, 480, 512, &r.geometry));
  r.x = 0, r.y = 0, r.w = 800, r.h = 480;
  r.texture.format = desc::texel_format::kRgba8888;
  r.texture.width = 800, r.texture.height = 480, r.texture.tiled = true, r.texture.mip_va[0] = 0x30000000;
  std::vector<uint8_t> scratch(kReloadScratchBytes);
  std::vector<uint8_t> list(1024);
  CommandWriter plbu(ByteView(list.data(), list.size()));
  CHECK(write_plbu_job_head(plbu, r.geometry, 0x10040000));
  CHECK(write_reload_draw(r, ByteView(scratch.data(), scratch.size()), 0x10020000, plbu) == DrawResult::Written);
  write_plbu_end(plbu);
  ListLimits limits;
  limits.max_blocks = 512;
  ListReport report;
  CHECK(validate_plbu(plbu.written(), limits, &report) == ListError::None && report.draws == 1);
  std::vector<Command> commands;
  Command c;
  for (uint64_t i = 0; command_at(plbu.written(), i, &c); ++i) commands.push_back(c);
  CHECK(commands.size() == 5 + 11 + 1);
  CHECK(commands[5].w1 == 0x10000107 && commands[6].w0 == fb(800) && commands[8].w0 == fb(480));
  CHECK(commands[9].w0 == 0x10020000 && commands[9].w1 == (0x80000000u | 0x10020040u >> 4));
  CHECK(decode_plbu(commands[10]).op == PlbuOp::Scissors && decode_plbu(commands[10]).scissor.maxx == 800);
  CHECK(commands[11].w0 == 0x200 && commands[11].w1 == 0x1000010B && commands[12].w1 == 0x1000010A);
  CHECK(commands[13].w0 == 0x100000C0 && commands[13].w1 == 0x10000101 && commands[14].w0 == 0x10020040 && commands[14].w1 == 0x10000100);
  CHECK(commands[15].w0 == 0x03000000 && commands[15].w1 == 0x002F0000);
  // The scratch: RSW, positions, coordinates, the texture list and its descriptor.
  uint32_t rsw[16];
  for (uint32_t i = 0; i < 16; ++i) rsw[i] = le32(&scratch[4 * i]);
  CHECK((rsw[2] >> 24 & 0xF) == 0 && rsw[9] == (0x10000080u | 6) && (rsw[10] & 7) == 1 && (rsw[13] & 0x1F) == 1);
  CHECK((rsw[13] >> 14 & 0x3FFF) == 1 && rsw[12] == 0x100200C0 && (rsw[15] & ~0xFu) == 0x10020080 && (rsw[3] >> 1 & 7) == 7);
  CHECK(le32(&scratch[0x40]) == fb(800) && le32(&scratch[0x44]) == 0 && le32(&scratch[0x48]) == fb(1) && le32(&scratch[0x50]) == 0);
  CHECK(le32(&scratch[0x64]) == fb(480) && le32(&scratch[0x80]) == fb(800) && le32(&scratch[0x94]) == fb(480));
  CHECK(le32(&scratch[0xC0]) == 0x10020100);
  uint32_t tex[16];
  for (uint32_t i = 0; i < 16; ++i) tex[i] = le32(&scratch[0x100 + 4 * i]);
  const ArrayView<const uint32_t> tv(tex, 16);
  CHECK(field_value(tv, desc::texture_descriptor::kUnnormCoords) == 1 && field_value(tv, desc::texture_descriptor::kMinImgFilterNearest) == 1);
  CHECK(field_value(tv, desc::texture_descriptor::kWrapS) == 1 && field_value(tv, desc::texture_descriptor::kMip0) == 0x30000000);
  CHECK(field_value(tv, desc::texture_descriptor::kTexelFormat) == 0x16 && field_value(tv, desc::texture_descriptor::kWidth) == 800);
  // Depth/stencil reload with MSAA sample 2.
  r.depth_stencil = true, r.multisample = true, r.sample = 2;
  CommandWriter p2(ByteView(list.data(), list.size()));
  CHECK(write_reload_draw(r, ByteView(scratch.data(), scratch.size()), 0x10020000, p2) == DrawResult::Written);
  for (uint32_t i = 0; i < 16; ++i) rsw[i] = le32(&scratch[4 * i]);
  CHECK(rsw[2] >> 28 == 0 && (rsw[3] & 1) == 1 && (rsw[3] & (1u << 10)) != 0 && (rsw[3] >> 1 & 7) == 7);
  CHECK(rsw[5] == (7u | 1u << 3 | 1u << 6 | 1u << 9 | 0xFFu << 24) && (rsw[7] & 0xFFFF) == 0xFFFF && (rsw[8] >> 12 & 0xF) == 4 && (rsw[8] >> 3 & 0xF) == 0xD);
  CHECK((rsw[13] & (1u << 9)) == 0);
  for (uint32_t i = 0; i < 16; ++i) tex[i] = le32(&scratch[0x100 + 4 * i]);
  CHECK(field_value(tv, desc::texture_descriptor::kTexelFormat) == 0x32);
  r.z16 = true;
  CommandWriter p3(ByteView(list.data(), list.size()));
  CHECK(write_reload_draw(r, ByteView(scratch.data(), scratch.size()), 0x10020000, p3) == DrawResult::Written && (le32(&scratch[12]) & (1u << 10)) == 0);
  // Errors write nothing to the list.
  r = ReloadDesc{};
  r.static_va = 0x10000000;
  CHECK(compute_geometry(800, 480, 512, &r.geometry));
  r.x = 700, r.w = 200, r.h = 10;
  r.texture.width = 800, r.texture.height = 480, r.texture.mip_va[0] = 0x30000000, r.texture.stride = 3200;
  CommandWriter p4(ByteView(list.data(), list.size()));
  CHECK(write_reload_draw(r, ByteView(scratch.data(), scratch.size()), 0x10020000, p4) == DrawResult::BadDraw && p4.bytes() == 0);
  r.x = 0;
  CHECK(write_reload_draw(r, ByteView(scratch.data(), scratch.size()), 0x10020010, p4) == DrawResult::BadDraw);
  CHECK(write_reload_draw(r, ByteView(scratch.data(), 0x1FF), 0x10020000, p4) == DrawResult::BadDraw);
  CommandWriter p5(ByteView(list.data(), 87));
  CHECK(write_reload_draw(r, ByteView(scratch.data(), scratch.size()), 0x10020000, p5) == DrawResult::NoSpace && p5.bytes() == 0);
  CommandWriter p6(ByteView(list.data(), 88));
  CHECK(write_reload_draw(r, ByteView(scratch.data(), scratch.size()), 0x10020000, p6) == DrawResult::Written && p6.bytes() == 88);
}

// The resolve draw of a 4x surface: a reload-shaped rectangle with the caller's program, four descriptors one copy apart, vec4 coordinates.
void test_resolve_draw() {
  ResolveDrawDesc r;
  r.static_va = 0x10000000;
  CHECK(compute_geometry(100, 60, 512, &r.geometry));
  r.w = 100, r.h = 60;
  r.shader_va = 0x10008000;
  r.first_instruction_length = 9;
  r.color_register = 2;
  r.samples = 4;
  r.mrt_pitch = 112 * 64 * 4;
  r.texture.format = desc::texel_format::kRgba8888;
  r.texture.width = 100, r.texture.height = 60, r.texture.stride = 448, r.texture.mip_va[0] = 0x30000000;
  std::vector<uint8_t> scratch(kResolveScratchBytes, 0xEE);
  std::vector<uint8_t> list(1024);
  CommandWriter plbu(ByteView(list.data(), list.size()));
  CHECK(write_plbu_job_head(plbu, r.geometry, 0x10040000));
  CHECK(write_resolve_draw(r, ByteView(scratch.data(), scratch.size()), 0x10020000, plbu) == DrawResult::Written);
  write_plbu_end(plbu);
  ListLimits limits;
  limits.max_blocks = 512;
  ListReport report;
  CHECK(validate_plbu(plbu.written(), limits, &report) == ListError::None && report.draws == 1);
  std::vector<Command> commands;
  Command c;
  for (uint64_t i = 0; command_at(plbu.written(), i, &c); ++i) commands.push_back(c);
  CHECK(commands.size() == 5 + 11 + 1);
  CHECK(commands[9].w0 == 0x10020000 && commands[9].w1 == (0x80000000u | 0x10020040u >> 4));
  CHECK(decode_plbu(commands[10]).op == PlbuOp::Scissors && decode_plbu(commands[10]).scissor.maxx == 100 && decode_plbu(commands[10]).scissor.maxy == 60);
  CHECK(commands[15].w0 == 0x03000000 && commands[15].w1 == 0x002F0000);
  uint32_t rsw[16];
  for (uint32_t i = 0; i < 16; ++i) rsw[i] = le32(&scratch[4 * i]);
  const ArrayView<const uint32_t> rv(rsw, 16);
  CHECK(field_value(rv, desc::render_state::kShaderAddress) == 0x10008000 && (rsw[9] & 0x1F) == 9);
  CHECK(field_value(rv, desc::render_state::kSamplerCount) == 4 && field_value(rv, desc::render_state::kVaryingStride) == 16);
  CHECK((rsw[10] & 7) == desc::varying_type::kVec4Fp32 && (rsw[15] & ~0xFu) == 0x10020080 && rsw[12] == 0x100200C0);
  CHECK(field_value(rv, desc::render_state::kFragColorRegister0) == 2 && (rsw[8] >> 3 & 0xF) == 0 && (rsw[2] >> 24 & 0xF) == 0);
  CHECK((rsw[3] & 1) == 0 && (rsw[5] & 7) == 7);   // no depth write, stencil ALWAYS (off)
  // Positions and vec4 coordinates (x, y, 0, 1) of the corners (100, 0), (0, 0), (0, 60).
  CHECK(le32(&scratch[0x40]) == fb(100) && le32(&scratch[0x64]) == fb(60));
  CHECK(le32(&scratch[0x80]) == fb(100) && le32(&scratch[0x84]) == 0 && le32(&scratch[0x88]) == 0 && le32(&scratch[0x8C]) == fb(1));
  CHECK(le32(&scratch[0xA4]) == fb(60) && le32(&scratch[0xAC]) == fb(1));
  for (uint32_t sm = 0; sm < 4; ++sm) {
    CHECK(le32(&scratch[0xC0 + 4 * sm]) == 0x10020100u + sm * 64);
    uint32_t tex[16];
    for (uint32_t i = 0; i < 16; ++i) tex[i] = le32(&scratch[0x100 + sm * 64 + 4 * i]);
    const ArrayView<const uint32_t> tv(tex, 16);
    CHECK(field_value(tv, desc::texture_descriptor::kMip0) == 0x30000000u + sm * r.mrt_pitch);
    CHECK(field_value(tv, desc::texture_descriptor::kUnnormCoords) == 1 && field_value(tv, desc::texture_descriptor::kWrapT) == 1);
    CHECK(field_value(tv, desc::texture_descriptor::kMagImgFilterNearest) == 1 && field_value(tv, desc::texture_descriptor::kStride) == 448);
  }
  CHECK(le32(&scratch[0xD0]) == 0);   // pointers past the four units are zero
  // Refused, writing nothing: no program, a misaligned program or pitch, 0 or 5 samples, a pitch of 0, larger than the frame, wrapping addresses,
  // a short or misaligned scratch.
  auto refused = [&](const ResolveDrawDesc& d, uint32_t scratch_va = 0x10020000, uint64_t bytes = kResolveScratchBytes) {
    CommandWriter w(ByteView(list.data(), list.size()));
    return write_resolve_draw(d, ByteView(scratch.data(), bytes), scratch_va, w) == DrawResult::BadDraw && w.bytes() == 0;
  };
  ResolveDrawDesc bad = r;
  bad.shader_va = 0;
  CHECK(refused(bad));
  bad = r, bad.shader_va = 0x10008010;
  CHECK(refused(bad));
  bad = r, bad.samples = 0;
  CHECK(refused(bad));
  bad = r, bad.samples = 5;
  CHECK(refused(bad));
  bad = r, bad.mrt_pitch = 100;
  CHECK(refused(bad));
  bad = r, bad.mrt_pitch = 0;
  CHECK(refused(bad));
  bad = r, bad.w = 101;
  CHECK(refused(bad));
  bad = r, bad.texture.mip_va[0] = 0xFFFF0000u;
  CHECK(refused(bad));
  CHECK(refused(r, 0x10020020));
  CHECK(refused(r, 0x10020000, kResolveScratchBytes - 1));
  bad = r, bad.samples = 1, bad.mrt_pitch = 0;   // one sample needs no pitch
  CommandWriter one(ByteView(list.data(), list.size()));
  CHECK(write_resolve_draw(bad, ByteView(scratch.data(), scratch.size()), 0x10020000, one) == DrawResult::Written);
  CommandWriter tight(ByteView(list.data(), 87));
  CHECK(write_resolve_draw(r, ByteView(scratch.data(), scratch.size()), 0x10020000, tight) == DrawResult::NoSpace && tight.bytes() == 0);
}

// --- 9.6

void test_surfaces() {
  CHECK(u_interleave_index(0, 0) == 0 && u_interleave_index(1, 0) == 1 && u_interleave_index(0, 1) == 3 && u_interleave_index(1, 1) == 2);
  CHECK(u_interleave_index(2, 0) == 4 && u_interleave_index(15, 0) == 0x55 && u_interleave_index(0, 15) == 0xFF && u_interleave_index(15, 15) == 0xAA);
  std::set<uint32_t> seen;
  for (uint32_t y = 0; y < 16; ++y)
    for (uint32_t x = 0; x < 16; ++x) seen.insert(u_interleave_index(x, y));
  CHECK(seen.size() == 256 && *seen.rbegin() == 255);
  // The formula of 9.6 written out bit by bit.
  bool formula_ok = true;
  for (uint32_t y = 0; y < 16; ++y)
    for (uint32_t x = 0; x < 16; ++x) {
      uint32_t i = 0;
      for (uint32_t k = 0; k < 4; ++k) i |= (y >> k & 1) << (2 * k) | (y >> k & 1) << (2 * k + 1);
      uint32_t s = 0;
      for (uint32_t k = 0; k < 4; ++k) s |= (x >> k & 1) << (2 * k);
      formula_ok &= u_interleave_index(x, y) == (i ^ s);
    }
  CHECK(formula_ok);

  SurfaceShape s{32, 32, 4, Layout::Tiled};
  CHECK(surface_stride(s) == 128 && tiled_offset(17, 1, 128, 4) == 1024 + 8 && tiled_offset(3, 17, 128, 4) == 128 * 16 + u_interleave_index(3, 1) * 4);
  // Round trips through the tiled layout: odd sizes, 3 bytes per pixel, ETC1 blocks.
  const SurfaceShape shapes[] = {{37, 21, 4, Layout::Tiled}, {37, 21, 3, Layout::Tiled}, {16, 16, 2, Layout::Tiled}, {64, 64, 8, Layout::Tiled, true},
                                 {100, 3, 1, Layout::Tiled}};
  for (const SurfaceShape& shape : shapes) {
    const uint32_t columns = shape.compressed ? (shape.width + 3) / 4 : shape.width, rows = shape.compressed ? (shape.height + 3) / 4 : shape.height;
    const uint64_t linear_stride = uint64_t{columns} * shape.bytes_per_pixel + 5;
    std::vector<uint8_t> linear(linear_stride * rows), back(linear.size(), 0);
    for (size_t i = 0; i < linear.size(); ++i) linear[i] = static_cast<uint8_t>(i * 131 + 7);
    const uint64_t tiled_rows = (rows + 15) / 16 * 16;
    std::vector<uint8_t> tiled(surface_stride(shape) * tiled_rows, 0);
    CHECK(tile_rows(shape, ConstByteView(linear.data(), linear.size()), linear_stride, ByteView(tiled.data(), tiled.size())));
    CHECK(untile_rows(shape, ConstByteView(tiled.data(), tiled.size()), ByteView(back.data(), back.size()), linear_stride));
    bool same = true;
    for (uint32_t y = 0; y < rows; ++y)
      same &= memcmp(&linear[y * linear_stride], &back[y * linear_stride], uint64_t{columns} * shape.bytes_per_pixel) == 0;
    CHECK(same);
    // A pixel lands where the formula says.
    const uint32_t x = columns - 1, y = rows - 1;
    CHECK(memcmp(&tiled[tiled_offset(x, y, surface_stride(shape), shape.bytes_per_pixel)], &linear[y * linear_stride + x * shape.bytes_per_pixel],
                 shape.bytes_per_pixel) == 0);
    // Too small buffers copy nothing.
    std::vector<uint8_t> small(tiled.size() - 1, 0xAB);
    CHECK(!tile_rows(shape, ConstByteView(linear.data(), linear.size()), linear_stride, ByteView(small.data(), small.size())) && small[0] == 0xAB);
    const uint64_t need = (rows - 1) * linear_stride + uint64_t{columns} * shape.bytes_per_pixel;   // the last row needs no padding
    CHECK(tile_rows(shape, ConstByteView(linear.data(), need), linear_stride, ByteView(tiled.data(), tiled.size())));
    CHECK(!tile_rows(shape, ConstByteView(linear.data(), need - 1), linear_stride, ByteView(tiled.data(), tiled.size())));
    CHECK(!untile_rows(shape, ConstByteView(tiled.data(), tiled.size()), ByteView(back.data(), need - 1), linear_stride));
    CHECK(!tile_rows(shape, ConstByteView(linear.data(), linear.size()), uint64_t{columns} * shape.bytes_per_pixel - 1, ByteView(tiled.data(), tiled.size())));
  }
  SurfaceShape linear_shape{16, 16, 4, Layout::Linear};
  std::vector<uint8_t> a(4096), b(4096);
  CHECK(!tile_rows(linear_shape, ConstByteView(a.data(), a.size()), 64, ByteView(b.data(), b.size())));

  // Mesa's miptree.
  Miptree tree;
  CHECK(plan_miptree(SurfaceShape{256, 256, 4, Layout::Tiled}, 9, 1, 1, 1, true, &tree));
  CHECK(tree.level[0].stride == 1024 && tree.level[0].size == 262144 && tree.level[0].offset == 0);
  CHECK(tree.level[1].width == 128 && tree.level[1].offset == 262144 && tree.level[1].size == 65536);
  CHECK(tree.level[4].width == 16 && tree.level[4].stride == 64 && tree.level[4].size == 1024);
  CHECK(tree.level[5].width == 8 && tree.level[5].stride == 64 && tree.level[5].size == 1024 && tree.level[8].width == 1 && tree.level[8].size == 1024);
  uint64_t sum = 0;
  for (uint32_t l = 0; l < 9; ++l) sum += tree.level[l].size;
  CHECK(tree.mrt_pitch == sum && tree.total_bytes == sum);
  CHECK(plan_miptree(SurfaceShape{256, 256, 4, Layout::Tiled}, 1, 6, 1, 4, true, &tree) && tree.level[0].layer_stride == 262144);
  CHECK(tree.level[0].size == 6 * 262144 && tree.mrt_pitch == 6 * 262144 && tree.total_bytes == 4 * tree.mrt_pitch);
  CHECK(plan_miptree(SurfaceShape{100, 10, 4, Layout::Linear}, 1, 1, 1, 1, false, &tree) && tree.level[0].stride == 400 && tree.level[0].size == 4032);
  CHECK(plan_miptree(SurfaceShape{100, 10, 4, Layout::Linear}, 1, 1, 1, 1, true, &tree) && tree.level[0].stride == 448 && tree.level[0].size == 448 * 16);
  CHECK(plan_miptree(SurfaceShape{64, 64, 8, Layout::Linear, true}, 1, 1, 1, 1, true, &tree) && tree.level[0].stride == 128);
  CHECK(tree.level[0].layer_stride == 128 * 64 / 4);   // stride(align16(w)) x align16(h) / 4 (9.6 step 3)
  CHECK(plan_miptree(SurfaceShape{64, 64, 4, Layout::Tiled}, 7, 1, 8, 1, true, &tree) && tree.level[0].size == 64 * 4 * 64 * 8 && tree.level[3].depth == 1);
  CHECK(!plan_miptree(SurfaceShape{256, 256, 4, Layout::Tiled}, 10, 1, 1, 1, true, &tree));
  CHECK(!plan_miptree(SurfaceShape{256, 256, 4, Layout::Tiled}, 1, 1, 1, 2, true, &tree));
  CHECK(!plan_miptree(SurfaceShape{0, 256, 4, Layout::Tiled}, 1, 1, 1, 1, true, &tree));
  CHECK(!plan_miptree(SurfaceShape{4097, 256, 4, Layout::Tiled}, 1, 1, 1, 1, true, &tree));
  CHECK(!plan_miptree(SurfaceShape{256, 256, 5, Layout::Tiled}, 1, 1, 1, 1, true, &tree));
  CHECK(!plan_miptree(SurfaceShape{256, 256, 4, Layout::Tiled}, 1, 0, 1, 1, true, &tree));
  CHECK(!plan_miptree(SurfaceShape{4096, 4096, 16, Layout::Tiled}, 1, 2048, 1, 4, true, &tree));   // past 4 GiB

  // Mesa's import check (16).
  CHECK(import_acceptable(SurfaceShape{100, 10, 4, Layout::Linear}, 448, 0) && import_acceptable(SurfaceShape{100, 10, 4, Layout::Linear}, 512, 64));
  CHECK(!import_acceptable(SurfaceShape{100, 10, 4, Layout::Linear}, 400, 0) && !import_acceptable(SurfaceShape{100, 10, 4, Layout::Linear}, 452, 0));
  CHECK(!import_acceptable(SurfaceShape{100, 10, 4, Layout::Linear}, 448, 32));
  CHECK(import_acceptable(SurfaceShape{100, 10, 4, Layout::Tiled}, 448, 0) && !import_acceptable(SurfaceShape{100, 10, 4, Layout::Tiled}, 512, 0));
}

}  // namespace

int main() {
  test_fields();
  test_conversions();
  test_vertex_descriptors();
  test_uniforms();
  test_render_state();
  test_texture_descriptor();
  test_pp_frame_and_write_back();
  test_static_buffer_and_reload();
  test_resolve_draw();
  test_surfaces();
  if (g_failed) {
    printf("MaliUtgardDescriptorsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliUtgardDescriptorsTest: all passed\n");
  return 0;
}
