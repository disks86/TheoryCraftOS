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

// Host test of the A5xx texture, sampler, border-colour, SSBO and UBO state (docs/Hardware/Qualcomm/AdrenoA5xx.md 11 "Constants, textures,
// samplers, images"): CP_LOAD_STATE4 direct and indirect, the sampler fields and the LOD clamp without mip filtering, texture descriptors from the
// section 9 layout (2D, mip view, array, cube, 3D, MSAA, texel buffers), the 128-byte border-colour entry against host float arithmetic for every
// slot, the SSBO descriptors and loads, the UBO address and size loads, the indirect tables, and every refusal.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "DmaArena.hpp"
#include "FakeAdrenoA5xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"
#include "ObjectContainer/List.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::FakeAdrenoA5xxStream;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

uint32_t bits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

// Reference conversions with host floats.
uint32_t ref_unorm(float f, uint32_t n) {
  if (isnan(f) || f <= 0) return 0;
  if (f >= 1) return n >= 32 ? 0xFFFFFFFFu : (1u << n) - 1;
  return static_cast<uint32_t>(llround(static_cast<double>(f) * ((n >= 32 ? 4294967295.0 : static_cast<double>((1u << n) - 1)))));
}
int32_t ref_snorm(float f, uint32_t n) {
  if (isnan(f)) return 0;
  const double max = static_cast<double>((1u << (n - 1)) - 1);
  double v = f > 1 ? 1 : f < -1 ? -1 : f;
  return static_cast<int32_t>(llround(v * max));
}

uint16_t get16(const uint8_t* p, uint32_t o) { return static_cast<uint16_t>(p[o] | p[o + 1] << 8); }
uint32_t get32(const uint8_t* p, uint32_t o) { return get16(p, o) | static_cast<uint32_t>(get16(p, o + 2)) << 16; }

void test_float_conversions() {
  // Half: exact values, rounding to nearest even, subnormals, overflow, infinities, NaN.
  CHECK_EQ(float_to_half(bits(1.0f)), 0x3C00);
  CHECK_EQ(float_to_half(bits(-2.0f)), 0xC000);
  CHECK_EQ(float_to_half(bits(0.5f)), 0x3800);
  CHECK_EQ(float_to_half(bits(65504.0f)), 0x7BFF);
  CHECK_EQ(float_to_half(bits(65520.0f)), 0x7C00);              // rounds up to infinity
  CHECK_EQ(float_to_half(bits(1e10f)), 0x7C00);
  CHECK_EQ(float_to_half(bits(5.9604645e-8f)), 0x0001);         // the smallest half subnormal
  CHECK_EQ(float_to_half(bits(1e-9f)), 0x0000);
  CHECK_EQ(float_to_half(bits(-0.0f)), 0x8000);
  CHECK_EQ(float_to_half(bits(INFINITY)), 0x7C00);
  CHECK_EQ(float_to_half(bits(-INFINITY)), 0xFC00);
  CHECK((float_to_half(0x7FC00000u) & 0x7C00) == 0x7C00 && (float_to_half(0x7FC00000u) & 0x3FF) != 0);
  CHECK_EQ(float_to_half(bits(1.0f + 1.0f / 2048)), 0x3C00);    // a tie: to even
  CHECK_EQ(float_to_half(bits(1.0f + 3.0f / 2048)), 0x3C02);    // a tie: to even (up)
  CHECK_EQ(float_to_half(bits(6.1035156e-5f)), 0x0400);         // the smallest normal
  // Sweep against a host reference built from the same rule through double rounding is not possible: spot ranges instead.
  for (float f = -2.0f; f <= 2.0f; f += 0.0137f) {
    for (uint32_t n : {1u, 2u, 4u, 5u, 6u, 8u, 10u, 16u, 24u}) {
      CHECK_EQ(float_to_unorm(bits(f), n), ref_unorm(f, n));
      if (n >= 2) CHECK_EQ(static_cast<uint32_t>(float_to_snorm(bits(f), n)), static_cast<uint32_t>(ref_snorm(f, n)));
    }
  }
  CHECK_EQ(float_to_unorm(0x7FC00000u, 8), 0);
  CHECK_EQ(float_to_unorm(bits(INFINITY), 8), 255);
  CHECK_EQ(float_to_unorm(bits(-INFINITY), 8), 0);
  CHECK_EQ(float_to_unorm(1, 8), 0);   // the smallest subnormal
  CHECK_EQ(float_to_unorm(bits(1.0f), 32), 0xFFFFFFFFu);
  CHECK_EQ(static_cast<uint32_t>(float_to_snorm(bits(-INFINITY), 8)), static_cast<uint32_t>(-127));
}

void test_load_state() {
  drivertest::DmaArena arena;
  List<uint32_t> words(arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  const uint32_t payload[4] = {1, 2, 3, 4};
  CHECK(emit_load_state4(out, penum::a4xx_state_block::kSb4FsTex, penum::a4xx_state_type::kSt4Shader, 3, 1, ArrayView<const uint32_t>(payload, 4)) ==
        DescriptorError::None);
  CHECK(emit_load_state4(out, penum::a4xx_state_block::kSb4VsShader, penum::a4xx_state_type::kSt4Shader, 0, 5, ArrayView<const uint32_t>(),
                         0x1234567890ull) == DescriptorError::None);
  FakeAdrenoA5xxStream s;
  CHECK(s.decode(words.view()));
  const auto loads = s.packets(op::kCpLoadState4);
  CHECK_EQ(loads.size(), 2);
  CHECK_EQ(loads[0]->payload.size(), 7);
  CHECK_EQ(loads[0]->payload[0], 3u | 0u << 16 | 4u << 18 | 1u << 22);
  CHECK_EQ(loads[0]->payload[1], 0);
  CHECK_EQ(loads[0]->payload[2], 0);
  CHECK_EQ(loads[0]->payload[3], 1);
  CHECK_EQ(loads[1]->payload.size(), 3);
  CHECK_EQ(loads[1]->payload[0], 2u << 16 | 8u << 18 | 5u << 22);
  CHECK_EQ(loads[1]->payload[1], 0x34567890u);   // (address >> 2) << 2 | ST4_SHADER
  CHECK_EQ(loads[1]->payload[2], 0x12);
  // Refused.
  CHECK(emit_load_state4(out, 16, 0, 0, 1, ArrayView<const uint32_t>(payload, 4)) == DescriptorError::BadArgument);
  CHECK(emit_load_state4(out, 0, 3, 0, 1, ArrayView<const uint32_t>(payload, 4)) == DescriptorError::BadArgument);
  CHECK(emit_load_state4(out, 0, 0, 0x4000, 1, ArrayView<const uint32_t>(payload, 4)) == DescriptorError::BadArgument);
  CHECK(emit_load_state4(out, 0, 0, 0, 0, ArrayView<const uint32_t>(payload, 4)) == DescriptorError::BadArgument);
  CHECK(emit_load_state4(out, 0, 0, 0, 0x400, ArrayView<const uint32_t>(payload, 4)) == DescriptorError::BadArgument);
  CHECK(emit_load_state4(out, 0, 0, 0, 1, ArrayView<const uint32_t>(), 0x1002) == DescriptorError::BadArgument);
  CHECK(emit_load_state4(out, 0, 0, 0, 1, ArrayView<const uint32_t>(), 0) == DescriptorError::BadArgument);
  CHECK_EQ(texture_block(ShaderStage::Vertex), penum::a4xx_state_block::kSb4VsTex);
  CHECK_EQ(texture_block(ShaderStage::Compute), penum::a4xx_state_block::kSb4CsTex);
  CHECK_EQ(ubo_block(ShaderStage::Fragment), penum::a4xx_state_block::kSb4Ubo);
  CHECK_EQ(ubo_block(ShaderStage::Compute), penum::a4xx_state_block::kSb4CsUbo);
  CHECK_EQ(ssbo_block(ShaderStage::Compute), penum::a4xx_state_block::kSb4CsSsbo);
}

void test_sampler() {
  uint32_t w[4];
  SamplerDesc d;
  d.mag = Filter::Linear;
  d.min = Filter::Nearest;
  d.mip = MipFilter::Linear;
  d.wrap_s = Wrap::ClampToEdge;
  d.wrap_t = Wrap::MirrorRepeat;
  d.wrap_r = Wrap::ClampToBorder;
  d.lod_bias_256 = -384;   // -1.5
  d.min_lod_256 = 128;
  d.max_lod_256 = 10 * 256;
  d.compare = true;
  d.compare_func = enums::adreno_compare_func::kFuncLequal;
  d.seamless_cube = false;
  d.border_color_index = 5;
  CHECK(encode_sampler(d, ArrayView<uint32_t>(w, 4)) == DescriptorError::None);
  CHECK_EQ(w[0], 1u | 1u << 1 | 0u << 3 | 1u << 5 | 2u << 8 | 3u << 11 | 0u << 14 | ((static_cast<uint32_t>(-384) & 0x1FFF) << 19));
  CHECK_EQ(w[1], 3u << 1 | 1u << 4 | 1u << 6 | 2560u << 8 | 128u << 20);
  CHECK_EQ(w[2], 5u << 7);   // entry 5 at 128 bytes each
  CHECK_EQ(w[3], 0);
  // Anisotropic: both filters ANISO, the log2 level.
  d.max_anisotropy = 8;
  CHECK(encode_sampler(d, ArrayView<uint32_t>(w, 4)) == DescriptorError::None);
  CHECK_EQ(w[0] >> 1 & 3, 2);
  CHECK_EQ(w[0] >> 3 & 3, 2);
  CHECK_EQ(w[0] >> 14 & 7, 3);
  d.max_anisotropy = 16;
  CHECK(encode_sampler(d, ArrayView<uint32_t>(w, 4)) == DescriptorError::None);
  CHECK_EQ(w[0] >> 14 & 7, 4);
  // No mip filter: LODs clamped to 0.125 (32), no mip bits; no compare: func 0.
  d = SamplerDesc();
  d.min_lod_256 = 10;
  d.max_lod_256 = 4000;
  CHECK(encode_sampler(d, ArrayView<uint32_t>(w, 4)) == DescriptorError::None);
  CHECK_EQ(w[1] >> 20 & 0xFFF, 10);
  CHECK_EQ(w[1] >> 8 & 0xFFF, 32);
  CHECK_EQ(w[0] & 1, 0);
  CHECK_EQ(w[1] >> 6 & 1, 0);
  CHECK_EQ(w[1] >> 1 & 7, 0);
  d.min_lod_256 = 100;
  CHECK(encode_sampler(d, ArrayView<uint32_t>(w, 4)) == DescriptorError::None);
  CHECK_EQ(w[1] >> 20 & 0xFFF, 32);
  // Refused.
  d = SamplerDesc();
  d.lod_bias_256 = 16 * 256;
  CHECK(encode_sampler(d, ArrayView<uint32_t>(w, 4)) == DescriptorError::BadArgument);
  d.lod_bias_256 = -16 * 256;
  CHECK(encode_sampler(d, ArrayView<uint32_t>(w, 4)) == DescriptorError::None);
  d.max_lod_256 = 0x1000;
  CHECK(encode_sampler(d, ArrayView<uint32_t>(w, 4)) == DescriptorError::BadArgument);
  d = SamplerDesc();
  d.border_color_index = 1u << 25;
  CHECK(encode_sampler(d, ArrayView<uint32_t>(w, 4)) == DescriptorError::BadArgument);
  d = SamplerDesc();
  CHECK(encode_sampler(d, ArrayView<uint32_t>(w, 3)) == DescriptorError::BadArgument);
}

void test_textures() {
  uint32_t w[12];
  // A tiled 2D RGBA8 texture with a full mip chain, viewed from level 2.
  SurfaceDesc sd;
  sd.width = 256;
  sd.height = 128;
  sd.levels = 9;
  sd.cpp = 4;
  sd.tiled = true;
  SurfaceLayout layout;
  CHECK(compute_layout(sd, &layout) == LayoutError::None);
  TextureDesc t;
  t.address = 0x40000000;
  t.width = 256;
  t.height = 128;
  t.texture_format = enums::a5xx_tex_fmt::kTfmt58888Unorm;
  t.srgb = true;
  t.swizzle[3] = Swizzle::One;
  t.base_level = 2;
  t.level_count = 5;
  CHECK(encode_texture(t, layout, ArrayView<uint32_t>(w, 12)) == DescriptorError::None);
  CHECK_EQ(w[0] & 3, layout.level[2].tiled ? 3 : 0);
  CHECK_EQ(w[0] >> 2 & 1, 1);
  CHECK_EQ(w[0] >> 4 & 0x1FF, 0u | 1u << 3 | 2u << 6);   // X Y Z
  CHECK_EQ(w[0] >> 13 & 7, 5);                          // ONE
  CHECK_EQ(w[0] >> 16 & 0xF, 4);
  CHECK_EQ(w[0] >> 22 & 0xFF, enums::a5xx_tex_fmt::kTfmt58888Unorm);
  CHECK_EQ(w[1], 64u | 32u << 15);
  CHECK_EQ(w[2] >> 29, enums::a5xx_tex_type::kA5xxTex2d);
  CHECK_EQ(w[2] >> 7 & 0x3FFFFF, layout.level[2].pitch);
  CHECK_EQ(w[2] & 0xF, layout.descriptor_pitchalign());
  const uint64_t base = 0x40000000 + layout.level[2].offset;
  CHECK_EQ(w[4], static_cast<uint32_t>(base) & ~31u);
  CHECK_EQ(w[5] & 0x1FFFF, base >> 32);
  CHECK_EQ(w[5] >> 17, 1);
  for (uint32_t i = 6; i < 12; ++i) CHECK_EQ(w[i], 0);
  // A cube array of 12 layers: depth = 2, array pitch = the 4 KiB aligned layer.
  SurfaceDesc cube;
  cube.kind = SurfaceKind::Cube;
  cube.width = cube.height = 64;
  cube.layers = 12;
  cube.cpp = 4;
  SurfaceLayout cl;
  CHECK(compute_layout(cube, &cl) == LayoutError::None);
  TextureDesc ct;
  ct.kind = SurfaceKind::Cube;
  ct.address = 0x1000;
  ct.width = ct.height = 64;
  ct.layers = 12;
  CHECK(encode_texture(ct, cl, ArrayView<uint32_t>(w, 12)) == DescriptorError::None);
  CHECK_EQ(w[2] >> 29, enums::a5xx_tex_type::kA5xxTexCube);
  CHECK_EQ(w[5] >> 17, 2);
  CHECK_EQ(w[3] & 0x3FFF, cl.layer_bytes >> 12);
  // 3D: array pitch = the base level's slice, MIN_LAYERSZ = the last level's slice.
  SurfaceDesc vol;
  vol.kind = SurfaceKind::Texture3D;
  vol.width = vol.height = 64;
  vol.depth = 16;
  vol.levels = 3;
  vol.cpp = 4;
  SurfaceLayout vl;
  CHECK(compute_layout(vol, &vl) == LayoutError::None);
  TextureDesc vt;
  vt.kind = SurfaceKind::Texture3D;
  vt.address = 0x2000;
  vt.width = vt.height = 64;
  vt.depth = 16;
  vt.level_count = 3;
  CHECK(encode_texture(vt, vl, ArrayView<uint32_t>(w, 12)) == DescriptorError::None);
  CHECK_EQ(w[2] >> 29, enums::a5xx_tex_type::kA5xxTex3d);
  CHECK_EQ(w[5] >> 17, 16);
  CHECK_EQ(w[3] & 0x3FFF, vl.level[0].slice_bytes >> 12);
  CHECK_EQ(w[3] >> 23 & 0xF, vl.level[2].slice_bytes >> 12);
  // MSAA 4x.
  SurfaceDesc ms;
  ms.width = ms.height = 32;
  ms.cpp = 4;
  ms.samples = 4;
  SurfaceLayout ml;
  CHECK(compute_layout(ms, &ml) == LayoutError::None);
  TextureDesc mt;
  mt.address = 0x3000;
  mt.width = mt.height = 32;
  mt.samples = 4;
  CHECK(encode_texture(mt, ml, ArrayView<uint32_t>(w, 12)) == DescriptorError::None);
  CHECK_EQ(w[0] >> 20 & 3, enums::a3xx_msaa_samples::kMsaaFour);
  // Refused.
  TextureDesc bad = t;
  bad.address = 0x40000010;
  CHECK(encode_texture(bad, layout, ArrayView<uint32_t>(w, 12)) == DescriptorError::BadArgument);   // not 32-byte aligned
  bad = t;
  bad.base_level = 9;
  CHECK(encode_texture(bad, layout, ArrayView<uint32_t>(w, 12)) == DescriptorError::BadArgument);
  bad = t;
  bad.level_count = 8;
  CHECK(encode_texture(bad, layout, ArrayView<uint32_t>(w, 12)) == DescriptorError::BadArgument);
  bad = t;
  bad.address = 0x2000000000000ull;
  CHECK(encode_texture(bad, layout, ArrayView<uint32_t>(w, 12)) == DescriptorError::BadArgument);   // above the 49-bit base
  bad = mt;
  bad.kind = SurfaceKind::Array;
  CHECK(encode_texture(bad, ml, ArrayView<uint32_t>(w, 12)) == DescriptorError::BadArgument);
  bad = ct;
  bad.layers = 7;
  CHECK(encode_texture(bad, cl, ArrayView<uint32_t>(w, 12)) == DescriptorError::BadArgument);
  bad = t;
  bad.texture_format = 0x100;
  CHECK(encode_texture(bad, layout, ArrayView<uint32_t>(w, 12)) == DescriptorError::BadFormat);
  CHECK(encode_texture(t, layout, ArrayView<uint32_t>(w, 11)) == DescriptorError::BadArgument);
  // Texel buffer: 100000 elements = 0x186A0: WIDTH = 0x6A0 (low 15 bits), HEIGHT = 3.
  CHECK(encode_texel_buffer(0x5000, enums::a5xx_tex_fmt::kTfmt532Float, 0, 100000, ArrayView<uint32_t>(w, 12)) == DescriptorError::None);
  CHECK_EQ(w[1] & 0x7FFF, 100000 & 0x7FFF);
  CHECK_EQ(w[1] >> 15, 100000 >> 15);
  CHECK_EQ(w[2] >> 29, enums::a5xx_tex_type::kA5xxTexBuffer);
  CHECK_EQ(w[2] >> 4 & 1, 1);
  CHECK_EQ(w[4], 0x5000);
  CHECK(encode_texel_buffer(0x5000, 1, 0, 0, ArrayView<uint32_t>(w, 12)) == DescriptorError::BadArgument);
  CHECK(encode_texel_buffer(0x5008, 1, 0, 1, ArrayView<uint32_t>(w, 12)) == DescriptorError::BadArgument);
  CHECK(encode_texel_buffer(0x5000, 1, 0, 1u << 30, ArrayView<uint32_t>(w, 12)) == DescriptorError::BadArgument);
}

void test_border_color() {
  uint8_t entry[128];
  BorderColor c;
  const float rgba[4] = {1.0f, 0.5f, -0.25f, 0.75f};
  for (uint32_t i = 0; i < 4; ++i) c.value[i] = bits(rgba[i]);
  CHECK(encode_border_color(c, ByteView(entry, 128)) == DescriptorError::None);
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK_EQ(get32(entry, 4 * i), c.value[i]);
    CHECK_EQ(get16(entry, 0x10 + 2 * i), ref_unorm(rgba[i], 16));
    CHECK_EQ(get16(entry, 0x18 + 2 * i), static_cast<uint16_t>(ref_snorm(rgba[i], 16)));
    CHECK_EQ(get16(entry, 0x20 + 2 * i), float_to_half(c.value[i]));
    CHECK_EQ(entry[0x30 + i], ref_unorm(rgba[i], 8));
    CHECK_EQ(entry[0x34 + i], static_cast<uint8_t>(ref_snorm(rgba[i], 8)));
  }
  CHECK_EQ(get16(entry, 0x20), 0x3C00);
  CHECK_EQ(get16(entry, 0x24), 0xB400);   // -0.25
  CHECK_EQ(get16(entry, 0x28), ref_unorm(1.0f, 5) | ref_unorm(0.5f, 6) << 5 | 0u << 11);
  CHECK_EQ(get16(entry, 0x2a), ref_unorm(1.0f, 5) | ref_unorm(0.5f, 5) << 5 | 0u << 10 | 1u << 15);
  CHECK_EQ(get16(entry, 0x2c), 15u | ref_unorm(0.5f, 4) << 4 | 0u << 8 | ref_unorm(0.75f, 4) << 12);
  CHECK_EQ(get32(entry, 0x38), 1023u | ref_unorm(0.5f, 10) << 10 | 0u << 20 | ref_unorm(0.75f, 2) << 30);
  CHECK_EQ(get32(entry, 0x3c), 0xFFFFFF);
  CHECK_EQ(get16(entry, 0x40), 0x3C00);
  CHECK_EQ(get16(entry, 0x44), 0);         // -0.25 clamped to 0 for the sRGB slots
  for (uint32_t o = 0x48; o < 0x80; ++o) CHECK_EQ(entry[o], 0);
  // Pure integers: raw in the fp32 slots, clamped to the channel range in the fp16 slots.
  BorderColor u;
  u.kind = BorderKind::Uint;
  u.channel_bits = 8;
  u.value[0] = 300;
  u.value[1] = 7;
  u.value[2] = 70000;
  u.value[3] = 0;
  CHECK(encode_border_color(u, ByteView(entry, 128)) == DescriptorError::None);
  CHECK_EQ(get32(entry, 0), 300);
  CHECK_EQ(get16(entry, 0x20), 255);
  CHECK_EQ(get16(entry, 0x22), 7);
  CHECK_EQ(get16(entry, 0x10 + 4), 0xFFFF);
  CHECK_EQ(entry[0x30], 255);
  CHECK_EQ(get32(entry, 0x38), 300u > 1023 ? 1023u : 300u | 7u << 10 | 1023u << 20);
  BorderColor si;
  si.kind = BorderKind::Sint;
  si.channel_bits = 16;
  si.value[0] = static_cast<uint32_t>(-40000);
  si.value[1] = static_cast<uint32_t>(-5);
  CHECK(encode_border_color(si, ByteView(entry, 128)) == DescriptorError::None);
  CHECK_EQ(get16(entry, 0x20), 0x8000);
  CHECK_EQ(get16(entry, 0x22), static_cast<uint16_t>(-5));
  CHECK_EQ(entry[0x34], 0x80);
  CHECK_EQ(get16(entry, 0x10), 0);
  CHECK_EQ(get32(entry, 0x38), 0);
  // Refused.
  CHECK(encode_border_color(c, ByteView(entry, 127)) == DescriptorError::BadArgument);
  si.channel_bits = 12;
  CHECK(encode_border_color(si, ByteView(entry, 128)) == DescriptorError::BadArgument);
  CHECK_EQ(border_color_entry(ShaderStage::Fragment, 2, 5), 7);
  CHECK_EQ(border_color_entry(ShaderStage::Vertex, 2, 5), 2);
  CHECK_EQ(border_color_entry(ShaderStage::Compute, 3, 5), 3);
  drivertest::DmaArena arena;
  List<uint32_t> words(arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  CHECK(emit_border_color_base(out, false, 0x100080) == DescriptorError::None);
  CHECK(emit_border_color_base(out, true, 0x200000) == DescriptorError::None);
  CHECK(emit_border_color_base(out, true, 0x200040) == DescriptorError::BadArgument);
  FakeAdrenoA5xxStream s;
  CHECK(s.decode(words.view()));
  CHECK_EQ(s.value(reg::kTpl1GfxBorderColorBase), 0x100080);
  CHECK_EQ(s.value(reg::kTpl1CsBorderColorBase), 0x200000);
}

void test_ssbo_ubo() {
  drivertest::DmaArena arena;
  List<uint32_t> words(arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  SsboWords slots[2];
  SsboDesc buffer;
  buffer.address = 0x123456700ull;
  buffer.elements = 0x12345;
  buffer.cpp = 4;
  buffer.texture_format = enums::a5xx_tex_fmt::kTfmt532Uint;
  CHECK(encode_ssbo(buffer, &slots[0]) == DescriptorError::None);
  CHECK_EQ(slots[0].d0[0], 0);
  CHECK_EQ(slots[0].d0[3], 4);
  CHECK_EQ(slots[0].d1[0], enums::a5xx_tex_fmt::kTfmt532Uint << 8 | 0x2345u << 16);
  CHECK_EQ(slots[0].d1[1], 1);
  CHECK_EQ(slots[0].d2[0], 0x23456700u);
  CHECK_EQ(slots[0].d2[1], 1);
  SsboDesc image;
  image.buffer = false;
  image.address = 0x8000;
  image.width = 100;
  image.height = 50;
  image.depth = 3;
  image.pitch = 512;
  image.array_pitch = 0x10000;
  image.cpp = 8;
  CHECK(encode_ssbo(image, &slots[1]) == DescriptorError::None);
  CHECK_EQ(slots[1].d0[1], 512);
  CHECK_EQ(slots[1].d0[2], 0x10u << 12);
  CHECK_EQ(slots[1].d1[0] >> 16, 100);
  CHECK_EQ(slots[1].d1[1], 50u | 3u << 16);
  CHECK(emit_ssbos(out, ShaderStage::Compute, 1, ArrayView<const SsboWords>(slots, 2)) == DescriptorError::None);
  // UBOs: three, one unbound; FS offsets 80 / 16.
  const UboBinding ubos[3] = {{0x10000, 256}, {0, 0}, {0x20000, 0x200000}};
  CHECK(emit_ubos(out, ShaderStage::Fragment, ArrayView<const UboBinding>(ubos, 3)) == DescriptorError::None);
  CHECK(emit_ubos(out, ShaderStage::Vertex, ArrayView<const UboBinding>(ubos, 1)) == DescriptorError::None);
  FakeAdrenoA5xxStream s;
  CHECK(s.decode(words.view()));
  const auto loads = s.packets(op::kCpLoadState4);
  CHECK_EQ(loads.size(), 7);
  // SSBO: SHADER (4 dwords each), CONSTANTS (2), UBO (2) into SB4_CS_SSBO at slot 1, two units.
  CHECK_EQ(loads[0]->payload[0], 1u | penum::a4xx_state_block::kSb4CsSsbo << 18 | 2u << 22);
  CHECK_EQ(loads[0]->payload[1], penum::a4xx_state_type::kSt4Shader);
  CHECK_EQ(loads[0]->payload.size(), 3 + 8);
  CHECK_EQ(loads[1]->payload[1], penum::a4xx_state_type::kSt4Constants);
  CHECK_EQ(loads[1]->payload.size(), 3 + 4);
  CHECK_EQ(loads[2]->payload[1], penum::a4xx_state_type::kSt4Ubo);
  CHECK_EQ(loads[2]->payload[3], 0x23456700u);
  CHECK_EQ(loads[2]->payload[5], 0x8000);
  // FS UBO bases at 80, three units; sizes at 16 in one unit of four (two dwords): 16 vec4, 0, 0xffff (clamped).
  CHECK_EQ(loads[3]->payload[0], 80u | penum::a4xx_state_block::kSb4Ubo << 18 | 3u << 22);
  CHECK_EQ(loads[3]->payload[1], penum::a4xx_state_type::kSt4Ubo);
  CHECK_EQ(loads[3]->payload[3], 0x10000);
  CHECK_EQ(loads[3]->payload[5], 0);
  CHECK_EQ(loads[3]->payload[7], 0x20000);
  CHECK_EQ(loads[4]->payload[0], 16u | penum::a4xx_state_block::kSb4Ubo << 18 | 1u << 22);
  CHECK_EQ(loads[4]->payload[1], penum::a4xx_state_type::kSt4Constants);
  CHECK_EQ(loads[4]->payload.size(), 3 + 2);
  CHECK_EQ(loads[4]->payload[3], 16u);
  CHECK_EQ(loads[4]->payload[4], 0xFFFFu);
  CHECK_EQ(loads[5]->payload[0] & 0x3FFF, 0);
  CHECK_EQ(loads[6]->payload[0] & 0x3FFF, 0);
  // Refused.
  CHECK(emit_ssbos(out, ShaderStage::Vertex, 0, ArrayView<const SsboWords>(slots, 1)) == DescriptorError::BadArgument);
  CHECK(emit_ssbos(out, ShaderStage::Fragment, 0, ArrayView<const SsboWords>()) == DescriptorError::BadArgument);
  UboBinding many[17] = {};
  CHECK(emit_ubos(out, ShaderStage::Fragment, ArrayView<const UboBinding>(many, 17)) == DescriptorError::BadArgument);
  const UboBinding high[1] = {{0x2000000000000ull, 16}};
  CHECK(emit_ubos(out, ShaderStage::Fragment, ArrayView<const UboBinding>(high, 1)) == DescriptorError::BadArgument);
  SsboDesc bad = buffer;
  bad.elements = 0;
  CHECK(encode_ssbo(bad, &slots[0]) == DescriptorError::BadArgument);
  bad = image;
  bad.array_pitch = 0x10001;
  CHECK(encode_ssbo(bad, &slots[0]) == DescriptorError::BadArgument);
  bad = image;
  bad.width = 0x10000;
  CHECK(encode_ssbo(bad, &slots[0]) == DescriptorError::BadArgument);
}

void test_tables() {
  drivertest::DmaArena arena;
  uint32_t table[16 * 4];
  for (uint32_t& v : table) v = 0xAAAAAAAA;
  uint32_t desc[12];
  for (uint32_t i = 0; i < 12; ++i) desc[i] = i + 1;
  CHECK(write_texture_table(ArrayView<uint32_t>(table, 64), 2, ArrayView<const uint32_t>(desc, 12)) == DescriptorError::None);
  for (uint32_t i = 0; i < 12; ++i) CHECK_EQ(table[32 + i], i + 1);
  for (uint32_t i = 12; i < 16; ++i) CHECK_EQ(table[32 + i], 0);
  CHECK_EQ(table[31], 0xAAAAAAAA);
  CHECK_EQ(table[48], 0xAAAAAAAA);
  CHECK(write_texture_table(ArrayView<uint32_t>(table, 64), 4, ArrayView<const uint32_t>(desc, 12)) == DescriptorError::BadArgument);
  CHECK(write_texture_table(ArrayView<uint32_t>(table, 64), 0, ArrayView<const uint32_t>(desc, 11)) == DescriptorError::BadArgument);
  uint32_t samplers[8] = {};
  const uint32_t samp[4] = {9, 8, 7, 6};
  CHECK(write_sampler_table(ArrayView<uint32_t>(samplers, 8), 1, ArrayView<const uint32_t>(samp, 4)) == DescriptorError::None);
  CHECK_EQ(samplers[4], 9);
  CHECK_EQ(samplers[7], 6);
  CHECK(write_sampler_table(ArrayView<uint32_t>(samplers, 8), 2, ArrayView<const uint32_t>(samp, 4)) == DescriptorError::BadArgument);
  List<uint32_t> words(arena);
  adreno_cs::StreamWriter out(adreno_cs::Generation::A5xx, words);
  CHECK(emit_texture_tables(out, ShaderStage::Fragment, 0x100000, 0x200040) == DescriptorError::None);
  CHECK(emit_texture_tables(out, ShaderStage::Compute, 0x100020, 0x200000) == DescriptorError::BadArgument);
  CHECK(emit_textures(out, ShaderStage::Vertex, 0, ArrayView<const uint32_t>(desc, 12)) == DescriptorError::None);
  CHECK(emit_textures(out, ShaderStage::Vertex, 0, ArrayView<const uint32_t>(desc, 11)) == DescriptorError::BadArgument);
  CHECK(emit_samplers(out, ShaderStage::Fragment, 2, ArrayView<const uint32_t>(samp, 4)) == DescriptorError::None);
  CHECK(emit_samplers(out, ShaderStage::Fragment, 2, ArrayView<const uint32_t>(samp, 3)) == DescriptorError::BadArgument);
  emit_texture_count(out, ShaderStage::Compute, 3);
  FakeAdrenoA5xxStream s;
  CHECK(s.decode(words.view()));
  CHECK_EQ(s.value(reg::kTpl1FsTexConst), 0x100000);
  CHECK_EQ(s.value(reg::kTpl1FsTexSamp), 0x200040);
  CHECK_EQ(s.value(reg::kTpl1CsTexCount), 3);
  const auto loads = s.packets(op::kCpLoadState4);
  CHECK_EQ(loads.size(), 2);
  CHECK_EQ(loads[0]->payload[0], penum::a4xx_state_block::kSb4VsTex << 18 | 1u << 22);
  CHECK_EQ(loads[0]->payload[1], penum::a4xx_state_type::kSt4Constants);
  CHECK_EQ(loads[1]->payload[0], 2u | penum::a4xx_state_block::kSb4FsTex << 18 | 1u << 22);
  CHECK_EQ(loads[1]->payload[1], penum::a4xx_state_type::kSt4Shader);
}

}  // namespace

int main() {
  test_float_conversions();
  test_load_state();
  test_sampler();
  test_textures();
  test_border_color();
  test_ssbo_ubo();
  test_tables();
  if (g_failed) {
    printf("AdrenoA5xxDescriptorsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxDescriptorsTest: all passed\n");
  return 0;
}
