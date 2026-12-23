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

// Host test of the A2xx format tables and fetch constants (docs/Hardware/Qualcomm/AdrenoA2xx.md 11 "Vertex input", "Textures", "Format mapping"): every
// row of the texture/vertex, render-target and depth tables, the per-format SIGN / NUM_FORMAT / EXP_ADJUST rules, the texture fetch constant of each
// dimension dword by dword with every refusal, the vertex fetch constant, and the vertex attribute fetch fields patched into a compiled vertex shader.
#include <stdio.h>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"

using namespace hardware::adreno_a2xx;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

namespace sf = reg::e::a2xx_sq_surfaceformat;
namespace cx = reg::e::a2xx_colorformatx;

uint32_t format_of(ChannelType type, uint32_t bits, uint32_t channels, FormatUse use) {
  const Optional<FetchFormat> f = fetch_format(type, bits, channels, use);
  return f ? f.value().format : 0xFFFFFFFFu;
}

void test_fetch_formats() {
  const FormatUse T = FormatUse::Texture, V = FormatUse::Vertex;
  // 8-bit rows: no float; three channels for vertex fetch only (as FMT_8_8_8_8).
  CHECK_EQ(format_of(ChannelType::Unorm, 8, 1, T), sf::kFmt8);
  CHECK_EQ(format_of(ChannelType::Unorm, 8, 2, T), sf::kFmt8_8);
  CHECK_EQ(format_of(ChannelType::Unorm, 8, 3, V), sf::kFmt8_8_8_8);
  CHECK_EQ(format_of(ChannelType::Unorm, 8, 3, T), 0xFFFFFFFFu);
  CHECK_EQ(format_of(ChannelType::Snorm, 8, 4, T), sf::kFmt8_8_8_8);
  CHECK_EQ(format_of(ChannelType::Float, 8, 1, V), 0xFFFFFFFFu);
  // 16-bit rows.
  CHECK_EQ(format_of(ChannelType::Float, 16, 1, T), sf::kFmt16Float);
  CHECK_EQ(format_of(ChannelType::Float, 16, 2, T), sf::kFmt16_16Float);
  CHECK_EQ(format_of(ChannelType::Float, 16, 3, V), sf::kFmt16_16_16_16Float);
  CHECK_EQ(format_of(ChannelType::Float, 16, 3, T), 0xFFFFFFFFu);
  CHECK_EQ(format_of(ChannelType::Float, 16, 4, T), sf::kFmt16_16_16_16Float);
  CHECK_EQ(format_of(ChannelType::Uint, 16, 1, T), sf::kFmt16);
  CHECK_EQ(format_of(ChannelType::Sint, 16, 2, T), sf::kFmt16_16);
  CHECK_EQ(format_of(ChannelType::Unorm, 16, 3, V), sf::kFmt16_16_16_16);
  CHECK_EQ(format_of(ChannelType::Unorm, 16, 4, T), sf::kFmt16_16_16_16);
  // 32-bit rows: FMT_32_32_32_FLOAT is a real three-channel format (textures too); three 32-bit integers are vertex only.
  CHECK_EQ(format_of(ChannelType::Float, 32, 1, T), sf::kFmt32Float);
  CHECK_EQ(format_of(ChannelType::Float, 32, 2, T), sf::kFmt32_32Float);
  CHECK_EQ(format_of(ChannelType::Float, 32, 3, T), sf::kFmt32_32_32Float);
  CHECK_EQ(format_of(ChannelType::Float, 32, 4, T), sf::kFmt32_32_32_32Float);
  CHECK_EQ(format_of(ChannelType::Uint, 32, 1, T), sf::kFmt32);
  CHECK_EQ(format_of(ChannelType::Uint, 32, 2, T), sf::kFmt32_32);
  CHECK_EQ(format_of(ChannelType::Sint, 32, 3, V), sf::kFmt32_32_32_32);
  CHECK_EQ(format_of(ChannelType::Sint, 32, 3, T), 0xFFFFFFFFu);
  CHECK_EQ(format_of(ChannelType::Uint, 32, 4, T), sf::kFmt32_32_32_32);
  // Shapes that do not exist.
  CHECK_EQ(format_of(ChannelType::Unorm, 24, 1, T), 0xFFFFFFFFu);
  CHECK_EQ(format_of(ChannelType::Unorm, 8, 0, T), 0xFFFFFFFFu);
  CHECK_EQ(format_of(ChannelType::Unorm, 8, 5, T), 0xFFFFFFFFu);
  CHECK_EQ(format_of(ChannelType::Fixed16_16, 16, 2, V), 0xFFFFFFFFu);
  // SIGN, NUM_FORMAT, EXP_ADJUST and the bytes read.
  namespace sign = reg::e::sq_tex_sign;
  namespace num = reg::e::sq_tex_num_format;
  FetchFormat f = fetch_format(ChannelType::Snorm, 16, 2, T).value();
  CHECK(f.sign == sign::kSqTexSignSigned && f.num_format == num::kSqTexNumFormatFrac && f.exp_adjust == 0 && f.bytes == 4 && f.channels == 2);
  f = fetch_format(ChannelType::Uint, 8, 4, T).value();
  CHECK(f.sign == sign::kSqTexSignUnsigned && f.num_format == num::kSqTexNumFormatInt);
  f = fetch_format(ChannelType::Sint, 16, 3, V).value();
  CHECK(f.sign == sign::kSqTexSignSigned && f.num_format == num::kSqTexNumFormatInt && f.bytes == 8 && f.channels == 3);
  f = fetch_format(ChannelType::Fixed16_16, 32, 2, V).value();
  CHECK(f.format == sf::kFmt32_32 && f.sign == sign::kSqTexSignSigned && f.num_format == num::kSqTexNumFormatInt && f.exp_adjust == -16);
  f = fetch_format(ChannelType::Float, 32, 3, V).value();
  CHECK(f.sign == sign::kSqTexSignUnsigned && f.num_format == num::kSqTexNumFormatFrac && f.bytes == 12);
  f = fetch_format(ChannelType::Unorm, 8, 3, V).value();
  CHECK_EQ(f.bytes, 4);   // the fourth byte is read too (11 "Vertex input")

  // Packed, compressed and video formats.
  CHECK_EQ(packed_fetch_format(PackedFormat::R4G4B4A4).fetch.format, sf::kFmt4_4_4_4);
  CHECK_EQ(packed_fetch_format(PackedFormat::R5G5B5A1).fetch.format, sf::kFmt1_5_5_5);
  CHECK_EQ(packed_fetch_format(PackedFormat::R5G6B5).fetch.format, sf::kFmt5_6_5);
  CHECK_EQ(packed_fetch_format(PackedFormat::R10G10B10A2).fetch.format, sf::kFmt2_10_10_10);
  CHECK_EQ(packed_fetch_format(PackedFormat::D24S8).fetch.format, sf::kFmt24_8);
  CHECK_EQ(packed_fetch_format(PackedFormat::B2G3R3).fetch.format, sf::kFmt2_3_3);
  CHECK_EQ(packed_fetch_format(PackedFormat::Etc1Rgb).fetch.format, sf::kFmtEtc1Rgb);
  CHECK_EQ(packed_fetch_format(PackedFormat::Dxt1).fetch.format, sf::kFmtDxt1);
  CHECK_EQ(packed_fetch_format(PackedFormat::Dxt3).fetch.format, sf::kFmtDxt2_3);
  CHECK_EQ(packed_fetch_format(PackedFormat::Dxt5).fetch.format, sf::kFmtDxt4_5);
  CHECK_EQ(packed_fetch_format(PackedFormat::AtcRgb).fetch.format, sf::kFmtAtiTc555_565Rgb);
  CHECK_EQ(packed_fetch_format(PackedFormat::AtcExplicitAlpha).fetch.format, sf::kFmtAtiTc555_565Rgba);
  CHECK_EQ(packed_fetch_format(PackedFormat::AtcInterpolatedAlpha).fetch.format, sf::kFmtAtiTc555_565RgbaInterp);
  CHECK_EQ(packed_fetch_format(PackedFormat::Uyvy).fetch.format, sf::kFmtY1CrY0Cb);
  CHECK_EQ(packed_fetch_format(PackedFormat::Yuyv).fetch.format, sf::kFmtCrY1CbY0);
  const PackedFetchFormat dxt1 = packed_fetch_format(PackedFormat::Dxt1);
  CHECK(dxt1.block_width == 4 && dxt1.block_height == 4 && dxt1.block_bytes == 8);
  CHECK_EQ(packed_fetch_format(PackedFormat::Dxt5).block_bytes, 16);
  CHECK_EQ(packed_fetch_format(PackedFormat::Uyvy).block_width, 2);
}

void test_render_targets() {
  struct Row {
    ColorFormat format;
    uint32_t colorx, swap, cpp, fetch;
  };
  const Row rows[] = {
      {ColorFormat::R8, cx::kColorx8, 0, 1, sf::kFmt8},
      {ColorFormat::R8G8, cx::kColorx8_8, 0, 2, sf::kFmt8_8},
      {ColorFormat::B2G3R3, cx::kColorx2_3_3, 1, 1, sf::kFmt2_3_3},
      {ColorFormat::B5G6R5, cx::kColorx5_6_5, 1, 2, sf::kFmt5_6_5},
      {ColorFormat::B5G5R5A1, cx::kColorx1_5_5_5, 1, 2, sf::kFmt1_5_5_5},
      {ColorFormat::B4G4R4A4, cx::kColorx4_4_4_4, 1, 2, sf::kFmt4_4_4_4},
      {ColorFormat::B8G8R8A8, cx::kColorx8_8_8_8, 1, 4, sf::kFmt8_8_8_8},
      {ColorFormat::R8G8B8A8, cx::kColorx8_8_8_8, 0, 4, sf::kFmt8_8_8_8},
      {ColorFormat::R8G8B8A8Snorm, cx::kColorxS8_8_8_8, 0, 4, sf::kFmt8_8_8_8},
      {ColorFormat::R16Float, cx::kColorx16Float, 0, 2, sf::kFmt16Float},
      {ColorFormat::R16G16Float, cx::kColorx16_16Float, 0, 4, sf::kFmt16_16Float},
      {ColorFormat::R16G16B16A16Float, cx::kColorx16_16_16_16Float, 0, 8, sf::kFmt16_16_16_16Float},
      {ColorFormat::R32Float, cx::kColorx32Float, 0, 4, sf::kFmt32Float},
      {ColorFormat::R32G32Float, cx::kColorx32_32Float, 0, 8, sf::kFmt32_32Float},
      {ColorFormat::R32G32B32A32Float, cx::kColorx32_32_32_32Float, 0, 16, sf::kFmt32_32_32_32Float},
  };
  static_assert(sizeof(rows) / sizeof(rows[0]) == kColorFormatCount);
  for (const Row& r : rows) {
    const RenderTargetFormat f = render_target_format(r.format);
    CHECK_EQ(f.colorx, r.colorx);
    CHECK_EQ(f.swap, r.swap);
    CHECK_EQ(f.cpp, r.cpp);
    CHECK_EQ(f.fetch, r.fetch);
  }
  CHECK(render_target_format(ColorFormat::B2G3R3).untested && render_target_format(ColorFormat::R8G8B8A8Snorm).untested);
  CHECK(!render_target_format(ColorFormat::B8G8R8A8).untested);
  CHECK_EQ(render_target_format(ColorFormat::R8G8B8A8Snorm).sign, reg::e::sq_tex_sign::kSqTexSignSigned);
  // Swizzles: BGR formats read R from Z; missing channels are 0 and alpha 1.
  uint8_t s[4];
  color_format_swizzle(ColorFormat::B8G8R8A8, s);
  CHECK(s[0] == 2 && s[1] == 1 && s[2] == 0 && s[3] == 3);
  color_format_swizzle(ColorFormat::B5G6R5, s);
  CHECK(s[0] == 2 && s[1] == 1 && s[2] == 0 && s[3] == 5);
  color_format_swizzle(ColorFormat::R8G8B8A8, s);
  CHECK(s[0] == 0 && s[1] == 1 && s[2] == 2 && s[3] == 3);
  color_format_swizzle(ColorFormat::R8, s);
  CHECK(s[0] == 0 && s[1] == 4 && s[2] == 4 && s[3] == 5);
  color_format_swizzle(ColorFormat::R32G32Float, s);
  CHECK(s[0] == 0 && s[1] == 1 && s[2] == 4 && s[3] == 5);
  // Depth.
  CHECK_EQ(depth_format(DepthFormat::D16).depthx, reg::e::adreno_rb_depth_format::kDepthx16);
  CHECK_EQ(depth_format(DepthFormat::D16).cpp, 2);
  CHECK_EQ(depth_format(DepthFormat::D16).fetch, sf::kFmt16);
  CHECK_EQ(depth_format(DepthFormat::D24S8).depthx, reg::e::adreno_rb_depth_format::kDepthx24_8);
  CHECK_EQ(depth_format(DepthFormat::D24S8).cpp, 4);
  CHECK_EQ(depth_format(DepthFormat::D24S8).fetch, sf::kFmt24_8);
}

TextureConstant rgba_64x32() {
  TextureConstant t;
  t.kind = SurfaceKind::Texture2d;
  t.width = 64;
  t.height = 32;
  t.pitch_field = 2;
  t.base_address = 0x10000;
  t.format = fetch_format(ChannelType::Unorm, 8, 4, FormatUse::Texture).value();
  t.clamp_x = t.clamp_y = t.clamp_z = reg::e::sq_tex_clamp::kSqTexClampLastTexel;
  return t;
}

void test_texture_constant() {
  uint32_t c[6] = {};
  const ArrayView<uint32_t> out(c, 6);
  CHECK(texture_constant(rgba_64x32(), out));
  CHECK_EQ(c[0], 0x00824802u);   // TYPE 2, CLAMP_X/Y/Z 2, PITCH 2
  CHECK_EQ(c[1], 0x00010806u);   // address, CLAMP_POLICY OGL, FMT_8_8_8_8
  CHECK_EQ(c[2], 0x0003E03Fu);   // width 63, height 31
  CHECK_EQ(c[3], 0x01000D10u);   // identity swizzle, POINT, BASEMAP
  CHECK_EQ(c[4], 0);
  CHECK_EQ(c[5], 0x00000200u);   // DIMENSION 2D
  // Cube: DEPTH 6, as Mesa writes it.
  TextureConstant t = rgba_64x32();
  t.kind = SurfaceKind::Cube;
  t.height = 64;
  CHECK(texture_constant(t, out));
  CHECK_EQ(c[2], 63u | 63u << 13 | 6u << 26);
  CHECK_EQ(c[5], 3u << 9);
  t.height = 32;   // faces are square
  CHECK(!texture_constant(t, out));
  // 3D.
  t = rgba_64x32();
  t.kind = SurfaceKind::Texture3d;
  t.width = 16;
  t.height = 8;
  t.depth = 4;
  t.vol_mag_filter = 1;
  t.vol_min_filter = 1;
  CHECK(texture_constant(t, out));
  CHECK_EQ(c[2], 15u | 7u << 11 | 3u << 22);
  CHECK_EQ(c[4], 3u);
  CHECK_EQ(c[5], 2u << 9);
  t.width = 2049;
  CHECK(!texture_constant(t, out));
  t.width = 2048;
  t.depth = 1024;
  CHECK(texture_constant(t, out));
  CHECK_EQ(c[2] >> 22, 1023);
  t.depth = 1025;
  CHECK(!texture_constant(t, out));
  // 1D.
  t = rgba_64x32();
  t.kind = SurfaceKind::Texture1d;
  t.width = 1000;
  t.height = 1;
  CHECK(texture_constant(t, out));
  CHECK_EQ(c[2], 999);
  CHECK_EQ(c[5], 0);
  t.width = kMaxTextureWidth1d;
  CHECK(texture_constant(t, out));
  CHECK_EQ(c[2], 0xFFFFFF);
  t.width = kMaxTextureWidth1d + 1;
  CHECK(!texture_constant(t, out));
  t.width = 4;
  t.height = 2;
  CHECK(!texture_constant(t, out));
  // Mipmaps with a LOD bias of -1.0 (-32 / 32), bilinear, anisotropy 4:1, 16.16 data (signed, EXP_ADJUST -16), a BGR swizzle, tiled.
  t = rgba_64x32();
  t.format = fetch_format(ChannelType::Fixed16_16, 32, 1, FormatUse::Texture).value();
  t.mip_address = 0x20000;
  t.mip_min_level = 1;
  t.mip_max_level = 6;
  t.mip_filter = 1;
  t.mag_filter = t.min_filter = 1;
  t.lod_bias = -32;
  t.aniso_filter = reg::e::sq_tex_aniso_filter::kSqTexAnisoFilterMax4_1;
  t.swizzle[0] = 2;
  t.swizzle[2] = 0;
  t.tiled = true;
  t.border_color = 1;
  CHECK(texture_constant(t, out));
  CHECK_EQ(c[0], 0x00824802u | 0x154u | 1u << 31);
  CHECK_EQ(c[1], 0x10000u | 1u << 11 | sf::kFmt32);
  CHECK_EQ(c[3], 1u | 2u << 1 | 1u << 4 | 0u << 7 | 3u << 10 | 0x30u << 13 | 1u << 19 | 1u << 21 | 1u << 23 | 3u << 25);
  CHECK_EQ(c[4], 1u << 2 | 6u << 6 | 0x3E0u << 12);
  CHECK_EQ(c[5], 0x20000u | 1u << 9 | 1u);
  // The bias is only written with mip filtering.
  t.mip_filter = 2;
  CHECK(texture_constant(t, out));
  CHECK_EQ(c[4], 1u << 2 | 6u << 6);
  t.lod_bias = 511;
  t.mip_filter = 0;
  CHECK(texture_constant(t, out));
  CHECK_EQ(c[4] >> 12 & 0x3FF, 511);
  t.lod_bias = -512;
  CHECK(texture_constant(t, out));
  CHECK_EQ(c[4] >> 12 & 0x3FF, 0x200);

  // Refusals: each limit, with nothing written.
  const auto refused = [&](const TextureConstant& bad) {
    uint32_t d[6] = {1, 2, 3, 4, 5, 6};
    const bool ok = texture_constant(bad, ArrayView<uint32_t>(d, 6));
    return !ok && d[0] == 1 && d[5] == 6;
  };
  t = rgba_64x32();
  t.width = 0;
  CHECK(refused(t));
  t = rgba_64x32();
  t.width = 8193;
  CHECK(refused(t));
  t = rgba_64x32();
  t.depth = 2;   // 2D has no layers
  CHECK(refused(t));
  t = rgba_64x32();
  t.base_address = 0x10100;
  CHECK(refused(t));
  t = rgba_64x32();
  t.mip_max_level = 1;   // no level-1 address
  CHECK(refused(t));
  t.mip_address = 0x20800;
  CHECK(refused(t));
  t = rgba_64x32();
  t.mip_address = 0x20000;
  t.mip_max_level = 16;
  CHECK(refused(t));
  t.mip_max_level = 2;
  t.mip_min_level = 3;
  CHECK(refused(t));
  t = rgba_64x32();
  t.pitch_field = 512;
  CHECK(refused(t));
  t = rgba_64x32();
  t.clamp_x = 8;
  CHECK(refused(t));
  t = rgba_64x32();
  t.mag_filter = 2;
  CHECK(refused(t));
  t = rgba_64x32();
  t.mip_filter = 3;
  CHECK(refused(t));
  t = rgba_64x32();
  t.aniso_filter = 6;
  CHECK(refused(t));
  t = rgba_64x32();
  t.swizzle[3] = 6;
  CHECK(refused(t));
  t = rgba_64x32();
  t.lod_bias = 512;
  CHECK(refused(t));
  t = rgba_64x32();
  t.format.format = 17;
  CHECK(refused(t));
  t = rgba_64x32();
  t.format.exp_adjust = 32;
  CHECK(refused(t));
  t = rgba_64x32();
  t.format.sign = 4;
  CHECK(refused(t));
  t = rgba_64x32();
  t.border_color = 4;
  CHECK(refused(t));
  t = rgba_64x32();
  t.vol_min_filter = 2;
  CHECK(refused(t));
  CHECK(!texture_constant(rgba_64x32(), ArrayView<uint32_t>(c, 5)));
}

void test_vertex_constant() {
  uint32_t c[2] = {};
  const ArrayView<uint32_t> out(c, 2);
  CHECK(vertex_constant(0x01000000u, 64, out));
  CHECK_EQ(c[0], 0x01000003u);
  CHECK_EQ(c[1], 64);
  CHECK(vertex_constant(0x01000004u, kMaxVertexBufferBytes - 4, out));
  CHECK_EQ(c[1], kMaxVertexBufferBytes - 4);
  CHECK(!vertex_constant(0x01000002u, 64, out));
  CHECK(!vertex_constant(0x01000000u, 62, out));
  CHECK(!vertex_constant(0x01000000u, 0, out));
  CHECK(!vertex_constant(0x01000000u, kMaxVertexBufferBytes, out));
  CHECK(!vertex_constant(0x01000000u, 64, ArrayView<uint32_t>(c, 1)));
}

void test_vertex_attributes(DmaArena& arena) {
  // Mesa's internal formats: 32_32_32_FLOAT XYZ1 (0xa88) and 32_32_FLOAT XY01 (0xb08).
  isa::VertexFetchFormat f = vertex_attribute_fetch(ChannelType::Float, 32, 3, 0, 12, 0).value();
  CHECK(f.format == sf::kFmt32_32_32Float && f.dst_swizzle == 0xA88 && f.const_index == 20 && f.const_index_sel == 0 && f.stride == 12);
  f = vertex_attribute_fetch(ChannelType::Float, 32, 2, 4, 8, 0).value();
  CHECK(f.format == sf::kFmt32_32Float && f.dst_swizzle == 0xB08 && f.const_index == 21 && f.const_index_sel == 1);
  f = vertex_attribute_fetch(ChannelType::Unorm, 8, 3, 35, 4, 0x3FFFFF).value();
  CHECK(f.format == sf::kFmt8_8_8_8 && f.dst_swizzle == 0xA88 && f.const_index == 31 && f.const_index_sel == 2 && f.offset == 0x3FFFFF);
  CHECK(!f.is_signed && !f.integer);
  f = vertex_attribute_fetch(ChannelType::Fixed16_16, 32, 1, 0, 4, 0).value();
  CHECK(f.is_signed && f.integer && f.exp_adjust == -16 && f.dst_swizzle == isa::fetch_dst_swizzle(0, 4, 4, 5));
  f = vertex_attribute_fetch(ChannelType::Snorm, 16, 4, 0, 8, 0).value();
  CHECK(f.is_signed && !f.integer && f.dst_swizzle == isa::fetch_dst_swizzle(0, 1, 2, 3));
  CHECK(!vertex_attribute_fetch(ChannelType::Float, 32, 3, kMaxVertexStreams, 12, 0));
  CHECK(!vertex_attribute_fetch(ChannelType::Float, 32, 3, 0, 256, 0));
  CHECK(!vertex_attribute_fetch(ChannelType::Float, 32, 3, 0, 12, 0x400000));
  CHECK(!vertex_attribute_fetch(ChannelType::Float, 8, 3, 0, 12, 0));

  // Patched into a compiled vertex shader (L3): the fetch reads the new layout, the rest of the program is untouched.
  isa::ProgramBuilder b(arena);
  isa::VertexFetch v;
  v.dst_reg = 1;
  v.const_index = 20;
  v.format = sf::kFmt32_32_32Float;
  v.stride = 12;
  v.dst_swizzle = 0xA88;
  b.vertex_fetch(v);
  b.alloc(isa::kBufferSqPosition, 0);
  isa::AluInstruction a;
  a.vector_opcode = isa::kVecMaxv;
  a.vector_dest = isa::kExportVsPosition;
  a.export_data = true;
  a.vector_write_mask = 0xF;
  a.src[0].index = 1;
  a.src[1].index = 1;
  b.alu(a);
  b.alloc(isa::kBufferSqParameterPixel, 0);
  b.alu(a);
  List<uint32_t> program(arena);
  isa::ProgramInfo info;
  CHECK(b.finish(program, &info) == isa::ProgramError::None);
  f = vertex_attribute_fetch(ChannelType::Snorm, 16, 2, 5, 20, 8).value();
  CHECK(isa::patch_vertex_fetch(program.view(), info.cf_slots, f));
  isa::Program decoded(arena);
  CHECK(isa::decode_program(program.view(), decoded) == isa::ProgramError::None);
  const isa::VertexFetch& p = decoded.slots[0].vertex;
  CHECK(p.format == sf::kFmt16_16 && p.is_signed && !p.integer && p.stride == 20 && p.offset == 8 && p.const_index == 21 && p.const_index_sel == 2);
  CHECK(p.dst_swizzle == isa::fetch_dst_swizzle(0, 1, 4, 5) && p.dst_reg == 1);
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  test_fetch_formats();
  test_render_targets();
  test_texture_constant();
  test_vertex_constant();
  test_vertex_attributes(arena);
  CHECK_EQ(arena.live_heap_allocations(), heap);
  if (g_failed) {
    printf("AdrenoA2xxFormatsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA2xxFormatsTest: all passed\n");
  return 0;
}
