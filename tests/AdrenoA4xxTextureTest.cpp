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

// Host test of the A4xx surfaces, textures and samplers (AdrenoA4xxTexture, docs/Hardware/Qualcomm/AdrenoA4xx.md 9 and 11): the format blocks; the
// linear layout of 2D, array, cube, 3D (with the 0xf000 keep rule) and compressed surfaces worked out by hand from section 9; TEX_CONST for every
// view kind, texel buffers, the gather and ASTC sRGB descriptors of section 16; TEX_SAMP with the anisotropy, LOD and clamp rules; border-colour
// entries; SSBO and image descriptors; every refusal; and a sweep of generated requests whose layouts must keep the section 9 invariants.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxTexture.hpp"

using namespace hardware::adreno_a4xx;
using formats::ApiFormat;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// TEX_CONST_0 from its fields at the bit positions of the register database.
constexpr uint32_t const0(uint32_t srgb, uint32_t sx, uint32_t sy, uint32_t sz, uint32_t sw, uint32_t miplvls, uint32_t fmt, uint32_t type) {
  return (srgb << 2) | (sx << 4) | (sy << 7) | (sz << 10) | (sw << 13) | (miplvls << 16) | (fmt << 22) | (type << 29);
}
constexpr uint32_t kRgba8Fmt = 28;   // TFMT4_8_8_8_8_UNORM

SurfaceRequest rgba8_2d(uint32_t w, uint32_t h, uint32_t levels) {
  SurfaceRequest r;
  r.format = ApiFormat::R8G8B8A8_UNORM;
  r.type = TextureType::Tex2D;
  r.width = w;
  r.height = h;
  r.levels = levels;
  return r;
}

void test_blocks() {
  CHECK(format_block(ApiFormat::R8G8B8A8_UNORM).bytes == 4 && format_block(ApiFormat::R8G8B8A8_UNORM).width == 1);
  CHECK(format_block(ApiFormat::Z16_UNORM).bytes == 2 && format_block(ApiFormat::X32_S8X24_UINT).bytes == 1);
  CHECK(format_block(ApiFormat::Z32_FLOAT_S8X24_UINT).bytes == 4 && format_block(ApiFormat::S8_UINT).bytes == 1);
  CHECK(format_block(ApiFormat::R8G8B8_UNORM).bytes == 3 && format_block(ApiFormat::R16G16B16_FLOAT).bytes == 6);
  CHECK(format_block(ApiFormat::R32G32B32_FLOAT).bytes == 12 && format_block(ApiFormat::R32G32B32A32_FLOAT).bytes == 16);
  const FormatBlock dxt1 = format_block(ApiFormat::DXT1_RGB), dxt5 = format_block(ApiFormat::DXT5_RGBA);
  CHECK(dxt1.width == 4 && dxt1.height == 4 && dxt1.bytes == 8 && dxt5.bytes == 16);
  CHECK(format_block(ApiFormat::ETC1_RGB8).bytes == 8 && format_block(ApiFormat::ETC2_RGBA8).bytes == 16 &&
        format_block(ApiFormat::ETC2_SRGB8A1).bytes == 8 && format_block(ApiFormat::ETC2_R11_SNORM).bytes == 8 &&
        format_block(ApiFormat::ETC2_RG11_UNORM).bytes == 16 && format_block(ApiFormat::RGTC1_UNORM).bytes == 8 &&
        format_block(ApiFormat::RGTC2_SNORM).bytes == 16 && format_block(ApiFormat::LATC1_SNORM).bytes == 8 &&
        format_block(ApiFormat::LATC2_UNORM).bytes == 16 && format_block(ApiFormat::BPTC_RGB_FLOAT).bytes == 16);
  const FormatBlock a54 = format_block(ApiFormat::ASTC_5x4), a1212 = format_block(ApiFormat::ASTC_12x12_SRGB), a106 = format_block(ApiFormat::ASTC_10x6);
  CHECK(a54.width == 5 && a54.height == 4 && a54.bytes == 16 && a1212.width == 12 && a1212.height == 12 && a106.width == 10 && a106.height == 6);
  for (uint32_t i = 0; i < formats::kFormatCount; ++i) {
    const FormatBlock b = format_block(static_cast<ApiFormat>(i));
    CHECK(b.bytes >= 1 && b.bytes <= 16 && b.width >= 1 && b.width <= 12 && b.height >= 1 && b.height <= 12);
  }
  CHECK(cpp_power_of_two(1) == 1 && cpp_power_of_two(2) == 2 && cpp_power_of_two(3) == 4 && cpp_power_of_two(6) == 8 && cpp_power_of_two(12) == 16 &&
        cpp_power_of_two(16) == 16);
}

void test_layout_2d() {
  SurfaceLayout l;
  CHECK(layout_surface(rgba8_2d(100, 60, 3), l));
  CHECK(l.pitch_alignment == 128);
  CHECK(l.levels[0].offset == 0 && l.levels[0].pitch == 512 && l.levels[0].rows == 60 && l.levels[0].size == 30720);
  CHECK(l.levels[1].offset == 30720 && l.levels[1].pitch == 256 && l.levels[1].width == 50 && l.levels[1].height == 30 && l.levels[1].size == 7680);
  CHECK(l.levels[2].offset == 38400 && l.levels[2].pitch == 128 && l.levels[2].size == 1920);
  CHECK(l.layer_stride == 40960 && l.total_size == 40960);
  CHECK(*surface_offset(l, 2, 0) == 38400 && !surface_offset(l, 3, 0) && !surface_offset(l, 0, 1));

  SurfaceRequest a = rgba8_2d(100, 60, 3);
  a.type = TextureType::Tex2DArray;
  a.layers = 4;
  CHECK(layout_surface(a, l));
  CHECK(l.layer_stride == 40960 && l.total_size == 4 * 40960 && *surface_offset(l, 1, 2) == 2 * 40960 + 30720 && !surface_offset(l, 0, 4));

  SurfaceRequest c = rgba8_2d(16, 16, 1);
  c.type = TextureType::Cube;
  c.layers = 6;
  CHECK(layout_surface(c, l));
  CHECK(l.levels[0].pitch == 128 && l.levels[0].size == 2048 && l.layer_stride == 4096 && l.total_size == 24576);

  // 3-byte texels: the pitch aligns to 4 << 5 = 128 bytes.
  SurfaceRequest rgb = rgba8_2d(10, 2, 1);
  rgb.format = ApiFormat::R32G32B32_FLOAT;   // 12 bytes: 16 << 5 = 512
  CHECK(layout_surface(rgb, l) && l.levels[0].pitch == 512);

  // 1D: height 1.
  SurfaceRequest one = rgba8_2d(64, 1, 7);
  one.type = TextureType::Tex1DArray;
  one.layers = 3;
  CHECK(layout_surface(one, l) && l.levels[6].width == 1 && l.levels[6].rows == 1 && l.total_size == 3 * 4096);
}

void test_layout_3d() {
  SurfaceLayout l;
  SurfaceRequest r = rgba8_2d(64, 64, 4);
  r.type = TextureType::Tex3D;
  r.depth = 8;
  CHECK(layout_surface(r, l));
  CHECK(l.levels[0].slice_size == 16384 && l.levels[0].size == 131072 && l.levels[0].depth == 8);
  CHECK(l.levels[1].offset == 131072 && l.levels[1].slice_size == 4096 && l.levels[1].depth == 4 && l.levels[1].size == 16384);
  // 16x16 (1 KiB) keeps level 1's 4 KiB slice: 4096 <= 0xf000.
  CHECK(l.levels[2].offset == 147456 && l.levels[2].slice_size == 4096 && l.levels[2].size == 8192);
  CHECK(l.levels[3].offset == 155648 && l.levels[3].slice_size == 4096 && l.levels[3].depth == 1);
  CHECK(l.total_size == 159744);
  CHECK(*surface_offset(l, 1, 3) == 131072 + 3 * 4096 && !surface_offset(l, 1, 4));

  // Large slices: level 2 is computed (level 1's 64 KiB is above 0xf000), level 3 keeps level 2's 16 KiB.
  SurfaceRequest big = rgba8_2d(256, 256, 4);
  big.type = TextureType::Tex3D;
  big.depth = 4;
  CHECK(layout_surface(big, l));
  CHECK(l.levels[0].slice_size == 262144 && l.levels[1].slice_size == 65536 && l.levels[2].slice_size == 16384 && l.levels[3].slice_size == 16384);
}

void test_layout_compressed() {
  SurfaceLayout l;
  SurfaceRequest r = rgba8_2d(64, 64, 2);
  r.format = ApiFormat::DXT1_RGB;
  CHECK(layout_surface(r, l));
  CHECK(l.pitch_alignment == 256 && l.levels[0].pitch == 256 && l.levels[0].rows == 16 && l.levels[0].size == 4096);
  CHECK(l.levels[1].pitch == 256 && l.levels[1].rows == 8 && l.levels[1].offset == 4096);
  SurfaceRequest astc = rgba8_2d(30, 17, 1);
  astc.format = ApiFormat::ASTC_6x5;
  CHECK(layout_surface(astc, l) && l.levels[0].rows == 4 && l.levels[0].pitch == 512);   // 5 blocks x 16 = 80 -> 512
}

void test_layout_refused() {
  SurfaceLayout l;
  CHECK(!layout_surface(rgba8_2d(0, 4, 1), l));
  CHECK(!layout_surface(rgba8_2d(0x8000, 4, 1), l));
  CHECK(!layout_surface(rgba8_2d(4, 4, 4), l));      // the chain of 4x4 has 3 levels
  CHECK(layout_surface(rgba8_2d(4, 4, 3), l));
  CHECK(!layout_surface(rgba8_2d(0x7fff, 0x7fff, 17), l));
  SurfaceRequest r = rgba8_2d(4, 2, 1);
  r.type = TextureType::Tex1D;
  CHECK(!layout_surface(r, l));                      // 1D with a height
  r = rgba8_2d(4, 4, 1);
  r.depth = 2;
  CHECK(!layout_surface(r, l));                      // depth on 2D
  r = rgba8_2d(4, 4, 1);
  r.layers = 2;
  CHECK(!layout_surface(r, l));                      // layers on 2D
  r.type = TextureType::CubeArray;
  r.layers = 7;
  CHECK(!layout_surface(r, l));
  r.layers = 12;
  CHECK(layout_surface(r, l));
  r.type = TextureType::Cube;
  CHECK(!layout_surface(r, l));                      // a cube has 6 layers
  r = rgba8_2d(8, 4, 1);
  r.type = TextureType::Cube;
  r.layers = 6;
  CHECK(!layout_surface(r, l));                      // not square
  r = rgba8_2d(8, 8, 2);
  r.type = TextureType::Rectangle;
  CHECK(!layout_surface(r, l));
  r = rgba8_2d(8, 8, 1);
  r.format = ApiFormat::R8_USCALED;                  // a vertex-only format
  CHECK(!layout_surface(r, l));
  r = rgba8_2d(0x7fff, 0x7fff, 1);
  r.format = ApiFormat::R32G32B32A32_FLOAT;          // 16 GiB
  CHECK(!layout_surface(r, l));
  r = rgba8_2d(8, 8, 0);
  CHECK(!layout_surface(r, l));
}

void test_texture_descriptors() {
  SurfaceLayout l;
  CHECK(layout_surface(rgba8_2d(100, 60, 3), l));
  TextureView v;
  v.layout = &l;
  v.address = 0x100000;
  v.type = TextureType::Tex2D;
  v.first_level = 1;
  v.last_level = 2;
  uint32_t d[8];
  CHECK(texture_descriptor(v, d));
  CHECK(d[0] == const0(0, 0, 1, 2, 3, 1, kRgba8Fmt, 1));
  CHECK(d[1] == ((50u << 15) | 30u));
  CHECK(d[2] == (2u | (256u << 9)));
  CHECK(d[3] == 0 && d[4] == 0x100000 + 30720 && d[5] == 0 && d[6] == 0 && d[7] == 0);

  v.swizzle[0] = 5;   // one
  v.swizzle[3] = 4;   // zero
  CHECK(texture_descriptor(v, d) && d[0] == const0(0, 5, 1, 2, 4, 1, kRgba8Fmt, 1));
  v.swizzle[0] = 6;
  CHECK(!texture_descriptor(v, d));
  v.swizzle[0] = 0;
  v.swizzle[3] = 3;

  // sRGB view of the same texels, with and without decoding.
  v.format = ApiFormat::R8G8B8A8_SRGB;
  CHECK(texture_descriptor(v, d) && (d[0] & 4) != 0);
  v.srgb_decode = false;
  CHECK(texture_descriptor(v, d) && (d[0] & 4) == 0);
  v.srgb_decode = true;
  v.format = ApiFormat::R16G16_UNORM;   // same 4-byte block: a reinterpretation
  CHECK(texture_descriptor(v, d) && ((d[0] >> 22) & 0x7f) == 38);
  v.format = ApiFormat::R16_UNORM;      // another block size
  CHECK(!texture_descriptor(v, d));
  v.format = Optional<ApiFormat>();

  // Refusals.
  v.address = 0x100010;
  CHECK(!texture_descriptor(v, d));
  v.address = 0x100000;
  v.last_level = 3;
  CHECK(!texture_descriptor(v, d));
  v.first_level = 2;
  v.last_level = 1;
  CHECK(!texture_descriptor(v, d));
  v.first_level = v.last_level = 0;
  v.type = TextureType::Tex3D;
  CHECK(!texture_descriptor(v, d));
  v.type = TextureType::Tex2DArray;
  v.layer_count = 2;
  CHECK(!texture_descriptor(v, d));   // one layer only
  TextureView empty;
  CHECK(!texture_descriptor(empty, d));

  // An array view.
  SurfaceRequest a = rgba8_2d(100, 60, 3);
  a.type = TextureType::Tex2DArray;
  a.layers = 4;
  CHECK(layout_surface(a, l));
  v = TextureView{};
  v.layout = &l;
  v.address = 0x200000;
  v.type = TextureType::Tex2DArray;
  v.first_layer = 1;
  v.layer_count = 2;
  CHECK(texture_descriptor(v, d));
  CHECK(d[0] == const0(0, 0, 1, 2, 3, 0, kRgba8Fmt, 1) && d[3] == ((2u << 18) | 10u) && d[4] == 0x200000 + 40960);
  v.layer_count = 4;
  CHECK(!texture_descriptor(v, d));   // past the last layer
  v.type = TextureType::Tex2D;
  v.layer_count = 1;
  v.first_layer = 3;
  CHECK(texture_descriptor(v, d) && d[3] == 0 && d[4] == 0x200000 + 3 * 40960);

  // A cube and a cube array.
  SurfaceRequest c = rgba8_2d(16, 16, 1);
  c.type = TextureType::CubeArray;
  c.layers = 12;
  CHECK(layout_surface(c, l));
  v = TextureView{};
  v.layout = &l;
  v.address = 0x300000;
  v.type = TextureType::Cube;
  v.layer_count = 6;
  v.first_layer = 6;
  CHECK(texture_descriptor(v, d) && ((d[0] >> 29) == 2) && d[3] == ((1u << 18) | 1u) && d[4] == 0x300000 + 6 * 4096);
  v.type = TextureType::CubeArray;
  v.first_layer = 0;
  v.layer_count = 12;
  CHECK(texture_descriptor(v, d) && d[3] == ((2u << 18) | 1u));
  v.layer_count = 5;
  CHECK(!texture_descriptor(v, d));
  v.type = TextureType::Cube;
  v.layer_count = 12;
  CHECK(!texture_descriptor(v, d));

  // 3D: the view's base slice in dword 3, the resource's last slice in dword 4.
  SurfaceRequest t = rgba8_2d(64, 64, 4);
  t.type = TextureType::Tex3D;
  t.depth = 8;
  CHECK(layout_surface(t, l));
  v = TextureView{};
  v.layout = &l;
  v.address = 0x400000;
  v.type = TextureType::Tex3D;
  v.first_level = 0;
  v.last_level = 3;
  CHECK(texture_descriptor(v, d));
  CHECK(d[0] == const0(0, 0, 1, 2, 3, 3, kRgba8Fmt, 3) && d[3] == ((8u << 18) | 4u) && d[4] == (0x400000u | 1u));
  v.first_level = 1;
  CHECK(texture_descriptor(v, d) && d[1] == ((32u << 15) | 32u) && d[3] == ((4u << 18) | 1u) && d[4] == ((0x400000u + 131072u) | 1u));

  // Depth and stencil views (Formats.md): X24S8 samples 8_8_8_8_UINT with swap XYZW.
  SurfaceRequest z = rgba8_2d(32, 32, 1);
  z.format = ApiFormat::Z24_UNORM_S8_UINT;
  CHECK(layout_surface(z, l));
  v = TextureView{};
  v.layout = &l;
  v.address = 0x500000;
  CHECK(texture_descriptor(v, d) && ((d[0] >> 22) & 0x7f) == 71);
  v.format = ApiFormat::X24S8_UINT;
  CHECK(texture_descriptor(v, d) && ((d[0] >> 22) & 0x7f) == 30 && (d[2] >> 30) == 3);
}

void test_buffer_descriptor() {
  BufferView b;
  b.address = 0x200000;
  b.offset = 0x40;
  b.range = 0x40000;
  b.format = ApiFormat::R32_FLOAT;
  uint32_t d[8];
  CHECK(buffer_texture_descriptor(b, d));
  CHECK(d[0] == const0(0, 0, 1, 2, 3, 0, 43, 4));
  CHECK(d[1] == ((0u << 15) | 2u) && d[2] == (1u << 6) && d[3] == 0 && d[4] == 0x200040);
  b.range = 4 * 100;
  CHECK(buffer_texture_descriptor(b, d) && d[1] == (100u << 15));
  b.range = 4 * (1u << 27);
  b.address = 0x1000;
  b.offset = 0;
  CHECK(buffer_texture_descriptor(b, d) && d[1] == ((0u << 15) | (1u << 12)));
  b.range = 4 * ((1u << 27) + 1);
  CHECK(!buffer_texture_descriptor(b, d));
  b.range = 6;
  CHECK(!buffer_texture_descriptor(b, d));   // not whole elements
  b.range = 0;
  CHECK(!buffer_texture_descriptor(b, d));
  b.range = 64;
  b.offset = 0x44;
  CHECK(!buffer_texture_descriptor(b, d));   // base not 32-byte aligned
  b.offset = 0;
  b.address = 0xffffffe0u;
  CHECK(!buffer_texture_descriptor(b, d));   // past 4 GiB
  b.address = 0x1000;
  b.format = ApiFormat::DXT1_RGB;
  CHECK(!buffer_texture_descriptor(b, d));
  b.format = ApiFormat::R8_USCALED;
  CHECK(!buffer_texture_descriptor(b, d));
}

void test_workaround_descriptors() {
  SurfaceLayout l;
  SurfaceRequest r = rgba8_2d(16, 16, 1);
  r.format = ApiFormat::R8G8B8A8_UINT;
  CHECK(layout_surface(r, l));
  TextureView v;
  v.layout = &l;
  v.address = 0x1000;
  v.swizzle[0] = 2;
  v.swizzle[2] = 0;
  uint32_t d[8];
  CHECK(texture_descriptor(v, d) && d[0] == const0(0, 2, 1, 0, 3, 0, 30, 1));
  CHECK(gather_descriptor(v, d) && d[0] == const0(0, 0, 1, 2, 3, 0, kRgba8Fmt, 1));
  r.format = ApiFormat::R32_SINT;
  CHECK(layout_surface(r, l));
  CHECK(gather_descriptor(v, d) && ((d[0] >> 22) & 0x7f) == 43);   // 32_FLOAT
  r.format = ApiFormat::R16G16B16A16_UINT;
  CHECK(layout_surface(r, l));
  CHECK(gather_descriptor(v, d) && ((d[0] >> 22) & 0x7f) == 0x33);
  r.format = ApiFormat::R16G16_FLOAT;
  CHECK(layout_surface(r, l));
  CHECK(gather_descriptor(v, d) && ((d[0] >> 22) & 0x7f) == 0x28 && ((d[0] >> 4) & 0xfff) == ((0u) | (1u << 3) | (2u << 6) | (3u << 9)));

  r.format = ApiFormat::ASTC_4x4_SRGB;
  CHECK(layout_surface(r, l));
  CHECK(is_astc_srgb(ApiFormat::ASTC_4x4_SRGB) && !is_astc_srgb(ApiFormat::ASTC_4x4) && !is_astc_srgb(ApiFormat::R8G8B8A8_SRGB));
  CHECK(texture_descriptor(v, d) && (d[0] & 4) != 0 && ((d[0] >> 22) & 0x7f) == 111);
  CHECK(astc_srgb_alpha_descriptor(v, d) && (d[0] & 4) == 0 && ((d[0] >> 22) & 0x7f) == 111);
  r.format = ApiFormat::ASTC_4x4;
  CHECK(layout_surface(r, l));
  CHECK(!astc_srgb_alpha_descriptor(v, d));
}

void test_samplers() {
  CHECK(anisotropy_code(1) == 0 && anisotropy_code(2) == 1 && anisotropy_code(3) == 1 && anisotropy_code(4) == 2 && anisotropy_code(8) == 3 &&
        anisotropy_code(16) == 4);
  SamplerDesc s;
  s.mag = s.min = Filter::Linear;
  s.mip = MipFilter::Linear;
  s.wrap_s = Wrap::ClampToEdge;
  s.wrap_t = Wrap::MirrorRepeat;
  s.wrap_r = Wrap::ClampToBorder;
  s.max_anisotropy = 16;
  s.lod_bias = 0xbfc00000u;   // -1.5
  s.min_lod = 0x3f000000u;    // 0.5
  s.max_lod = 0x41200000u;    // 10
  s.compare = true;
  s.compare_func = 3;
  s.seamless_cube = false;
  s.unnormalized = true;
  uint32_t d[2];
  CHECK(sampler_descriptor(s, d));
  const uint32_t bias = (0x2000u - 384u) & 0x1fffu;
  CHECK(d[0] == (1u | (2u << 1) | (2u << 3) | (1u << 5) | (2u << 8) | (3u << 11) | (4u << 14) | (bias << 19)));
  CHECK(d[1] == ((3u << 1) | (1u << 4) | (1u << 5) | (2560u << 8) | (128u << 20)));
  CHECK(uses_border(s));
  // No anisotropy: LINEAR stays LINEAR; no compare: no function bits.
  s.max_anisotropy = 1;
  s.compare = false;
  s.seamless_cube = true;
  s.unnormalized = false;
  s.lod_bias = 0;
  CHECK(sampler_descriptor(s, d) && d[0] == (1u | (1u << 1) | (1u << 3) | (1u << 5) | (2u << 8) | (3u << 11)) && d[1] == ((2560u << 8) | (128u << 20)));
  // Without mipmapping both LODs are clamped to 0.125 (32 in 4.8).
  s.mip = MipFilter::None;
  CHECK(sampler_descriptor(s, d) && (d[0] & 1) == 0 && d[1] == ((32u << 8) | (32u << 20)));
  s.min_lod = 0x3d800000u;   // 0.0625 stays
  CHECK(sampler_descriptor(s, d) && ((d[1] >> 20) & 0xfff) == 16);
  // Nearest mip: no LINEAR_NEAR bit; saturation of the bias and the LODs.
  s.mip = MipFilter::Nearest;
  s.lod_bias = 0x42c80000u;    // 100
  s.max_lod = 0x42c80000u;
  s.min_lod = 0xbf800000u;     // -1 -> 0
  CHECK(sampler_descriptor(s, d) && (d[0] & 1) == 0 && (d[0] >> 19) == 0xfffu && ((d[1] >> 8) & 0xfff) == 0xfffu && (d[1] >> 20) == 0);
  s.lod_bias = 0xc2c80000u;    // -100 -> -16
  CHECK(sampler_descriptor(s, d) && (d[0] >> 19) == 0x1000u);
  s.wrap_r = Wrap::Repeat;
  CHECK(!uses_border(s));
  // Refusals.
  s.max_anisotropy = 0;
  CHECK(!sampler_descriptor(s, d));
  s.max_anisotropy = 17;
  CHECK(!sampler_descriptor(s, d));
  s.max_anisotropy = 1;
  s.compare_func = 8;
  CHECK(!sampler_descriptor(s, d));
  s.compare_func = 0;
  s.min_lod = 0x7fc00000u;
  CHECK(!sampler_descriptor(s, d));
}

uint16_t u16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t u32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }

void test_border_colors() {
  uint8_t e[kBorderColorBytes];
  const uint32_t rgba[4] = {0x3f800000u, 0x3f000000u, 0, 0x3e800000u};   // 1, 0.5, 0, 0.25
  border_color_entry(ApiFormat::R8G8B8A8_UNORM, rgba, e);
  CHECK(u16(e + 0) == 0x3c00 && u16(e + 2) == 0x3800 && u16(e + 4) == 0 && u16(e + 6) == 0x3400);
  CHECK(u32(e + 32) == rgba[0] && u32(e + 36) == rgba[1] && u32(e + 40) == 0 && u32(e + 44) == rgba[3]);
  for (uint32_t i = 8; i < 32; ++i) CHECK(e[i] == 0);
  for (uint32_t i = 48; i < 64; ++i) CHECK(e[i] == 0);

  const uint32_t abc[4] = {0x3dcccccdu, 0x3e4ccccdu, 0x3e99999au, 0x3f800000u};   // 0.1, 0.2, 0.3, 1
  border_color_entry(ApiFormat::A8_UNORM, abc, e);
  CHECK(u16(e + 0) == 0x3c00 && u16(e + 2) == 0 && u32(e + 32) == abc[3] && u32(e + 36) == 0);
  border_color_entry(ApiFormat::L8_UNORM, abc, e);
  CHECK(u32(e + 32) == abc[2] && u32(e + 36) == 0);   // luminance: blue is written last
  border_color_entry(ApiFormat::I8_UNORM, abc, e);
  CHECK(u32(e + 32) == abc[3]);
  border_color_entry(ApiFormat::L8A8_UNORM, abc, e);
  CHECK(u32(e + 32) == abc[2] && u32(e + 36) == abc[3]);
  border_color_entry(ApiFormat::B8G8R8A8_UNORM, abc, e);
  CHECK(u32(e + 32) == abc[2] && u32(e + 36) == abc[1] && u32(e + 40) == abc[0] && u32(e + 44) == abc[3]);
  border_color_entry(ApiFormat::R8G8B8X8_UNORM, abc, e);
  CHECK(u32(e + 44) == 0);
  border_color_entry(ApiFormat::Z32_FLOAT, abc, e);
  CHECK(u32(e + 32) == abc[0] && u32(e + 36) == 0);
  border_color_entry(ApiFormat::R9G9B9E5_FLOAT, abc, e);
  CHECK(u32(e + 32) == abc[0] && u32(e + 40) == abc[2] && u32(e + 44) == 0);
  border_color_entry(ApiFormat::DXT5_RGBA, abc, e);
  CHECK(u32(e + 44) == abc[3]);

  const uint32_t ints[4] = {1, 70000, 3, 0xffffffffu};
  border_color_entry(ApiFormat::R32G32B32A32_UINT, ints, e);
  CHECK(u16(e + 16) == 1 && u16(e + 18) == (70000 & 0xffff) && u16(e + 22) == 0xffff);
  CHECK(u32(e + 48) == 1 && u32(e + 52) == 70000 && u32(e + 60) == 0xffffffffu);
  for (uint32_t i = 0; i < 16; ++i) CHECK(e[i] == 0);
  for (uint32_t i = 32; i < 48; ++i) CHECK(e[i] == 0);
  const uint32_t stencil[4] = {5, 6, 7, 8};
  border_color_entry(ApiFormat::X24S8_UINT, stencil, e);
  CHECK(u16(e + 16) == 5 && u32(e + 48) == 5 && u32(e + 52) == 0);
  border_color_entry(ApiFormat::X32_S8X24_UINT, stencil, e);
  CHECK(u32(e + 48) == 5 && u32(e + 52) == 0);
}

void test_storage() {
  uint32_t p0[4], p1[2];
  CHECK(storage_buffer_descriptor(0x1000, 0x40000, p0, p1));
  CHECK(p0[0] == 0x1000 && p0[1] == 0 && p0[2] == 0 && p0[3] == 0 && p1[0] == 0 && p1[1] == 1);
  CHECK(storage_buffer_descriptor(0x1000, 400, p0, p1) && p1[0] == (100u << 16) && p1[1] == 0);
  CHECK(!storage_buffer_descriptor(0x1010, 64, p0, p1));
  CHECK(!storage_buffer_descriptor(0x1000, 6, p0, p1));
  CHECK(!storage_buffer_descriptor(0xffffff00u, 0x200, p0, p1));

  SurfaceLayout l;
  CHECK(layout_surface(rgba8_2d(100, 60, 3), l));
  TextureView v;
  v.layout = &l;
  v.address = 0x100000;
  CHECK(storage_image_descriptor(v, p0, p1));
  CHECK(p0[0] == 0x100000 && p0[1] == 512 && p0[2] == 40960 && p0[3] == 4);
  CHECK(p1[0] == (4u | (28u << 8) | (100u << 16)) && p1[1] == (60u | (1u << 16)));
  v.first_level = v.last_level = 1;
  CHECK(storage_image_descriptor(v, p0, p1) && p0[0] == 0x100000 + 30720 && p0[1] == 256 && p1[0] == (4u | (28u << 8) | (50u << 16)));
  v.last_level = 2;
  CHECK(!storage_image_descriptor(v, p0, p1));   // one level

  SurfaceRequest a = rgba8_2d(64, 1, 1);
  a.type = TextureType::Tex1DArray;
  a.layers = 5;
  CHECK(layout_surface(a, l));
  v = TextureView{};
  v.layout = &l;
  v.address = 0x200000;
  v.type = TextureType::Tex1DArray;
  v.layer_count = 5;
  CHECK(storage_image_descriptor(v, p0, p1));
  CHECK(p0[1] == 4096 && p0[2] == 4096 && p1[1] == (5u | (1u << 16)) && (p1[0] >> 16) == 64);

  SurfaceRequest t = rgba8_2d(64, 64, 2);
  t.type = TextureType::Tex3D;
  t.depth = 8;
  CHECK(layout_surface(t, l));
  v = TextureView{};
  v.layout = &l;
  v.address = 0x300000;
  v.type = TextureType::Tex3D;
  CHECK(storage_image_descriptor(v, p0, p1) && p0[2] == 16384 && p1[1] == (64u | (8u << 16)));

  BufferView b;
  b.address = 0x10000;
  b.range = 4 * 0x30000;
  b.format = ApiFormat::R32_UINT;
  CHECK(storage_buffer_image_descriptor(b, p0, p1));
  CHECK(p0[0] == 0x10000 && p0[3] == 4 && p1[0] == (4u | (44u << 8)) && p1[1] == 3);
  b.range = 5;
  CHECK(!storage_buffer_image_descriptor(b, p0, p1));
}

// Generated requests: every layout that is accepted must keep the section 9 invariants, and every level of it must give a descriptor.
void test_sweep() {
  uint32_t seed = 0x1234567u;
  const auto next = [&seed]() {
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
  };
  constexpr TextureType kTypes[] = {TextureType::Tex1D, TextureType::Tex1DArray, TextureType::Tex2D, TextureType::Tex2DArray,
                                    TextureType::Rectangle, TextureType::Cube, TextureType::CubeArray, TextureType::Tex3D};
  uint32_t accepted = 0;
  for (uint32_t i = 0; i < 4000; ++i) {
    SurfaceRequest r;
    r.format = static_cast<ApiFormat>(next() % formats::kFormatCount);
    r.type = kTypes[next() % 8];
    r.width = 1 + next() % 700;
    r.height = (r.type == TextureType::Tex1D || r.type == TextureType::Tex1DArray) ? 1 : 1 + next() % 700;
    if (r.type == TextureType::Cube || r.type == TextureType::CubeArray) r.height = r.width;
    r.depth = r.type == TextureType::Tex3D ? 1 + next() % 40 : 1;
    r.layers = r.type == TextureType::Tex1DArray || r.type == TextureType::Tex2DArray ? 1 + next() % 9
               : r.type == TextureType::Cube                                          ? 6
               : r.type == TextureType::CubeArray                                     ? 6 * (1 + next() % 3)
                                                                                      : 1;
    r.levels = 1 + next() % 11;
    SurfaceLayout l;
    if (!layout_surface(r, l)) continue;
    ++accepted;
    uint64_t end = 0;
    for (uint32_t k = 0; k < r.levels; ++k) {
      const LevelLayout& lv = l.levels[k];
      CHECK(lv.offset == end && lv.pitch % l.pitch_alignment == 0 && lv.pitch >= 32 && lv.offset % 32 == 0);
      CHECK(uint64_t{lv.slice_size} * lv.depth == lv.size);
      if (r.type == TextureType::Tex3D) CHECK(lv.slice_size % 4096 == 0);
      end += lv.size;
    }
    CHECK(l.layer_stride >= end && l.layer_stride % 4096 == 0 && uint64_t{l.layer_stride} * r.layers == l.total_size);
    if (!texture_format(r.format)) continue;
    for (uint32_t k = 0; k < r.levels; ++k) {
      TextureView v;
      v.layout = &l;
      v.address = 0x1000;
      v.type = r.type;
      v.first_level = k;
      v.last_level = r.levels - 1;
      v.layer_count = r.type == TextureType::Tex3D ? 1 : r.layers;
      uint32_t d[8];
      CHECK(texture_descriptor(v, d));
      CHECK((d[4] & ~31u) == ((0x1000u + l.levels[k].offset) & ~31u) && ((d[0] >> 16) & 0xf) == r.levels - 1 - k);
    }
  }
  CHECK(accepted > 1000);
}

}  // namespace

int main() {
  test_blocks();
  test_layout_2d();
  test_layout_3d();
  test_layout_compressed();
  test_layout_refused();
  test_texture_descriptors();
  test_buffer_descriptor();
  test_workaround_descriptors();
  test_samplers();
  test_border_colors();
  test_storage();
  test_sweep();
  if (g_failed) {
    printf("AdrenoA4xxTextureTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA4xxTextureTest: all passed\n");
  return 0;
}
