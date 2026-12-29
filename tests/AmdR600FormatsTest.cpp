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

// Format translation of the R600/R700 unit (R600R700/AmdR600Formats, docs/Hardware/AMD/R600R700.md 11.14 and the Formats companion):
// the generated tables have the companion's row counts and spot values; the rules of 11.14 applied to each row's description give
// exactly the companion's codes for every texture, colour and vertex row (data format, COMP_SWAP, NUMBER_TYPE, blend and export
// bits, signedness, number format, swizzles); the register words carry the fields at the StateRegisters positions; the view swizzle
// and the constant-only switch; the depth-texture table; the big-endian swaps; and every refusal.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Formats.hpp"

using namespace hardware::amd_r600;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdR600FormatId id(const char* name) {
  AmdR600FormatId out = 0xFFFF;
  if (!find_format(name, &out)) printf("no format %s\n", name);
  return out;
}

void test_tables() {
  CHECK(texture_row_count() == 246 && colour_row_count() == 237 && depth_row_count() == 5 && vertex_row_count() == 191);
  AmdR600FormatId f;
  CHECK(!find_format("NO_SUCH_FORMAT", &f) && !find_format("", &f));
  CHECK(find_format("B8G8R8A8_UNORM", &f) && f == 0);
  const AmdR600FormatRow& bgra = format_row(f);
  CHECK(bgra.channel_count == 4 && bgra.channels[0].kind == AmdR600ChannelKind::Unorm && bgra.channels[0].bits == 8);
  CHECK(bgra.swizzle[0] == kSelZ && bgra.swizzle[1] == kSelY && bgra.swizzle[2] == kSelX && bgra.swizzle[3] == kSelW);
  CHECK(!bgra.srgb && !bgra.depth_stencil);
  CHECK(format_row(0xFFFF).name == format_row(0).name);   // out of range reads row 0, never past the table
  const AmdR600FormatRow& dxt1 = format_row(id("DXT1_RGB"));
  CHECK(dxt1.layout == AmdR600FormatLayout::Bc1 && dxt1.channel_count == 0);
  CHECK(format_row(id("RGTC2_SNORM")).layout == AmdR600FormatLayout::Bc5);
  CHECK(format_row(id("Z24_UNORM_S8_UINT")).depth_stencil && !format_row(id("Z24_UNORM_S8_UINT_AS_R8G8B8A8")).depth_stencil);
  CHECK(format_row(id("B8G8R8A8_SRGB")).srgb);
  AmdR600TextureRow t;
  CHECK(!texture_row_at(texture_row_count(), &t) && texture_row_at(0, &t));
  AmdR600ColourRow c;
  CHECK(!colour_row_at(colour_row_count(), &c) && colour_row_at(0, &c));
  AmdR600DepthRow d;
  CHECK(!depth_row_at(5, &d) && depth_row_at(4, &d));
  AmdR600VertexRow v;
  CHECK(!vertex_row_at(vertex_row_count(), &v) && vertex_row_at(0, &v));
}

// Every row of every table: the rules of 11.14 on the row's description give the companion's codes.
void test_rules_against_every_row() {
  uint32_t mismatches = 0;
  for (uint32_t i = 0; i < texture_row_count(); ++i) {
    AmdR600TextureRow r;
    CHECK(texture_row_at(i, &r));
    const AmdR600FormatRow& f = format_row(r.format);
    uint8_t sel[4];
    derive_texture_dst_sel(f, sel);
    const bool ok = derive_data_format(f, AmdR600FormatUse::Texture) == r.data_format && derive_texture_comp_signed(f) == r.comp_signed &&
                    derive_texture_num_format(f) == r.num_format && f.srgb == r.degamma && sel[0] == r.dst_sel[0] &&
                    sel[1] == r.dst_sel[1] && sel[2] == r.dst_sel[2] && sel[3] == r.dst_sel[3];
    if (!ok) {
      printf("texture rule mismatch: %s (df %02X vs %02X, comp %X vs %X, num %u vs %u)\n", f.name,
             derive_data_format(f, AmdR600FormatUse::Texture), r.data_format, derive_texture_comp_signed(f), r.comp_signed,
             derive_texture_num_format(f), r.num_format);
      ++mismatches;
    }
  }
  for (uint32_t i = 0; i < colour_row_count(); ++i) {
    AmdR600ColourRow r;
    CHECK(colour_row_at(i, &r));
    const AmdR600FormatRow& f = format_row(r.format);
    const bool ok = derive_data_format(f, AmdR600FormatUse::Colour) == r.format_code && derive_comp_swap(f) == r.comp_swap &&
                    derive_number_type(f) == r.number_type && derive_blend_clamp(f) == r.blend_clamp &&
                    derive_blend_bypass(f) == r.blend_bypass && derive_export_norm(f, AmdR600Generation::R6xx) == r.export_norm_r6xx &&
                    derive_export_norm(f, AmdR600Generation::R7xx) == r.export_norm_r7xx;
    if (!ok) {
      printf("colour rule mismatch: %s (fmt %02X/%02X swap %u/%u type %u/%u clamp %d/%d bypass %d/%d n6 %d/%d n7 %d/%d)\n", f.name,
             derive_data_format(f, AmdR600FormatUse::Colour), r.format_code, derive_comp_swap(f), r.comp_swap, derive_number_type(f),
             r.number_type, derive_blend_clamp(f), r.blend_clamp, derive_blend_bypass(f), r.blend_bypass,
             derive_export_norm(f, AmdR600Generation::R6xx), r.export_norm_r6xx, derive_export_norm(f, AmdR600Generation::R7xx),
             r.export_norm_r7xx);
      ++mismatches;
    }
    // Blend and MSAA columns follow from the type (11.14 "Format support summary").
    const bool integer = r.number_type == 4 || r.number_type == 5;
    CHECK(r.blendable == (!integer && !f.depth_stencil));
    const AmdR600Msaa msaa = f.depth_stencil ? AmdR600Msaa::NotApplicable
                             : integer       ? AmdR600Msaa::No
                             : r.format_code == 0x16 ? AmdR600Msaa::R7xxOnly
                                                     : AmdR600Msaa::Yes;
    if (r.msaa != msaa) {
      printf("colour msaa mismatch: %s\n", f.name);
      ++mismatches;
    }
  }
  for (uint32_t i = 0; i < vertex_row_count(); ++i) {
    AmdR600VertexRow r;
    CHECK(vertex_row_at(i, &r));
    const AmdR600FormatRow& f = format_row(r.format);
    uint8_t sel[4];
    derive_vertex_dst_sel(f, sel);
    const bool ok = derive_data_format(f, AmdR600FormatUse::Vertex) == r.data_format && derive_vertex_num_format(f) == r.num_format &&
                    derive_vertex_comp_signed(f) == r.comp_signed && sel[0] == r.dst_sel[0] && sel[1] == r.dst_sel[1] &&
                    sel[2] == r.dst_sel[2] && sel[3] == r.dst_sel[3];
    if (!ok) {
      printf("vertex rule mismatch: %s (df %02X vs %02X num %u/%u signed %d/%d)\n", f.name, derive_data_format(f, AmdR600FormatUse::Vertex),
             r.data_format, derive_vertex_num_format(f), r.num_format, derive_vertex_comp_signed(f), r.comp_signed);
      ++mismatches;
    }
  }
  CHECK(mismatches == 0);
}

void test_texture_words() {
  AmdR600TextureFormat t;
  CHECK(texture_format(id("B8G8R8A8_UNORM"), kIdentitySwizzle, &t));
  CHECK(t.data_format == 0x1A && t.word1 == 0x1Au << 26);
  // DST_SEL Z Y X W at bits 18:16, 21:19, 24:22, 27:25; NUM_FORMAT 0; unsigned.
  CHECK(t.word4 == (2u << 16 | 1u << 19 | 0u << 22 | 3u << 25));
  // A view swizzle composed on top: view (B, G, R, A) of BGRA reads memory X Y Z W.
  const uint8_t bgra_view[4] = {kSelZ, kSelY, kSelX, kSelW};
  CHECK(texture_format(id("B8G8R8A8_UNORM"), bgra_view, &t) && t.word4 == (0u << 16 | 1u << 19 | 2u << 22 | 3u << 25));
  // Constants are kept.
  const uint8_t r001[4] = {kSelX, kSel0, kSel0, kSel1};
  CHECK(texture_format(id("R8G8B8A8_SNORM"), r001, &t));
  CHECK(t.word4 == (0x55u | 0u << 16 | 4u << 19 | 4u << 22 | 5u << 25));   // FORMAT_COMP_X..W = SIGNED (1 at bits 0, 2, 4, 6)
  // Rule 6: a constant-only view switches 32_32_32_32_FLOAT to 32_FLOAT and 16_16 to 32.
  const uint8_t ones[4] = {kSel1, kSel1, kSel0, kSel1};
  CHECK(texture_format(id("R32G32B32A32_FLOAT"), ones, &t) && t.data_format == 0x0E);
  CHECK(texture_format(id("R16G16_UNORM"), ones, &t) && t.data_format == 0x0D);
  CHECK(texture_format(id("R8G8B8A8_UNORM"), ones, &t) && t.data_format == 0x1A);   // others keep their code
  // sRGB and integer formats.
  CHECK(texture_format(id("R8G8B8A8_SRGB"), kIdentitySwizzle, &t) && (t.word4 & (1u << 11)));
  CHECK(texture_format(id("R32G32B32A32_UINT"), kIdentitySwizzle, &t) && ((t.word4 >> 8) & 3) == 1 && t.data_format == 0x22);
  // Compressed.
  CHECK(texture_format(id("DXT5_RGBA"), kIdentitySwizzle, &t) && t.data_format == 0x33);
  CHECK(texture_format(id("RGTC1_SNORM"), kIdentitySwizzle, &t) && (t.word4 & 0xFF) == 0x01);
  // Refusals: no texture row (three-channel 8 bit), a bad view select, an id past the end.
  CHECK(!texture_format(id("R8G8B8_UNORM"), kIdentitySwizzle, &t));
  const uint8_t bad[4] = {0, 1, 2, 6};
  CHECK(!texture_format(id("R8G8B8A8_UNORM"), bad, &t));
  CHECK(!texture_format(static_cast<AmdR600FormatId>(kFormatCount), kIdentitySwizzle, &t));
}

void test_depth_textures() {
  AmdR600TextureFormat t;
  CHECK(depth_texture_format(id("Z16_UNORM"), AmdR600DepthAspect::Depth, &t) && t.data_format == 0x05 && ((t.word4 >> 16) & 0xFFF) == 0);
  CHECK(depth_texture_format(id("Z24_UNORM_S8_UINT"), AmdR600DepthAspect::Depth, &t) && t.data_format == 0x11);
  CHECK(depth_texture_format(id("Z24X8_UNORM"), AmdR600DepthAspect::Depth, &t) && t.data_format == 0x11);
  CHECK(depth_texture_format(id("Z32_FLOAT"), AmdR600DepthAspect::Depth, &t) && t.data_format == 0x0E);
  CHECK(depth_texture_format(id("Z32_FLOAT_S8X24_UINT"), AmdR600DepthAspect::Depth, &t) && t.data_format == 0x1C);
  // Stencil views: INT, Y Y Y Y for the packed formats, X X X X for S8.
  const uint32_t yyyy = 1u << 16 | 1u << 19 | 1u << 22 | 1u << 25;
  CHECK(depth_texture_format(id("Z24_UNORM_S8_UINT"), AmdR600DepthAspect::Stencil, &t) && t.data_format == 0x11 &&
        t.word4 == (yyyy | 1u << 8));
  CHECK(depth_texture_format(id("Z32_FLOAT_S8X24_UINT"), AmdR600DepthAspect::Stencil, &t) && t.data_format == 0x1C &&
        t.word4 == (yyyy | 1u << 8));
  CHECK(depth_texture_format(id("S8_UINT"), AmdR600DepthAspect::Stencil, &t) && t.data_format == 0x01 && t.word4 == 1u << 8);
  // Refusals: no stencil to read, the stencil-low layout, a colour format.
  CHECK(!depth_texture_format(id("Z16_UNORM"), AmdR600DepthAspect::Stencil, &t));
  CHECK(!depth_texture_format(id("S8_UINT_Z24_UNORM"), AmdR600DepthAspect::Depth, &t));
  CHECK(!depth_texture_format(id("R8G8B8A8_UNORM"), AmdR600DepthAspect::Depth, &t));
  CHECK(!depth_texture_format(static_cast<AmdR600FormatId>(kFormatCount), AmdR600DepthAspect::Depth, &t));
}

void test_colour_words() {
  AmdR600ColourFormat c;
  CHECK(colour_format(id("B8G8R8A8_UNORM"), AmdR600Generation::R6xx, &c));
  // FORMAT 0x1A at 7:2, COMP_SWAP ALT (1) at 17:16, BLEND_CLAMP 20, SIMPLE_FLOAT 24, SOURCE_FORMAT EXPORT_NORM 27.
  CHECK(c.info == (0x1Au << 2 | 1u << 16 | 1u << 20 | 1u << 24 | 1u << 27));
  CHECK(c.export_norm && c.blendable && c.msaa && !c.integer && !c.alpha_test_bypass);
  CHECK(colour_format(id("R16G16B16A16_FLOAT"), AmdR600Generation::R6xx, &c) && !c.export_norm);
  CHECK(colour_format(id("R16G16B16A16_FLOAT"), AmdR600Generation::R7xx, &c) && c.export_norm && (c.info >> 27 & 1));
  CHECK(colour_format(id("R32G32B32A32_FLOAT"), AmdR600Generation::R7xx, &c) && !c.export_norm && ((c.info >> 12) & 7) == 7);
  CHECK(colour_format(id("R8G8B8A8_UINT"), AmdR600Generation::R7xx, &c) && c.integer && c.alpha_test_bypass && !c.blendable &&
        !c.msaa && (c.info & (1u << 22)) && !(c.info & (1u << 20)));
  // 10_11_11_FLOAT: MSAA on R7xx only.
  CHECK(colour_format(id("R11G11B10_FLOAT"), AmdR600Generation::R6xx, &c) && !c.msaa);
  CHECK(colour_format(id("R11G11B10_FLOAT"), AmdR600Generation::R7xx, &c) && c.msaa);
  // The depth copies of 11.15 render to the depth format's colour code with BLEND_BYPASS.
  CHECK(colour_format(id("Z24_UNORM_S8_UINT"), AmdR600Generation::R6xx, &c) && ((c.info >> 2) & 0x3F) == 0x11 && (c.info & (1u << 22)));
  CHECK(!colour_format(id("DXT1_RGBA"), AmdR600Generation::R6xx, &c));
  CHECK(!colour_format(static_cast<AmdR600FormatId>(kFormatCount + 5), AmdR600Generation::R6xx, &c));
}

void test_depth_and_vertex() {
  AmdR600DepthFormat d;
  CHECK(depth_format(id("Z16_UNORM"), &d) && d.code == 1 && !d.has_stencil && !d.is_float && d.depth_bits == 16);
  CHECK(depth_format(id("Z24X8_UNORM"), &d) && d.code == 2 && !d.has_stencil && d.depth_bits == 24);
  CHECK(depth_format(id("Z24_UNORM_S8_UINT"), &d) && d.code == 3 && d.has_stencil);
  CHECK(depth_format(id("Z32_FLOAT"), &d) && d.code == 6 && d.is_float && d.depth_bits == 32);
  CHECK(depth_format(id("Z32_FLOAT_S8X24_UINT"), &d) && d.code == 7 && d.has_stencil && d.is_float);
  CHECK(!depth_format(id("S8_UINT"), &d) && !depth_format(id("R8G8B8A8_UNORM"), &d));

  AmdR600VertexFormat v;
  CHECK(vertex_format(id("R32G32B32_FLOAT"), &v) && v.data_format == 0x30 && v.fetch_bytes == 12 && v.element_bytes == 12);
  // DST_SEL X Y Z 1 at 11:9 .. 20:18; DATA_FORMAT at 27:22.
  CHECK(v.vtx_word1 == (0u << 9 | 1u << 12 | 2u << 15 | 5u << 18 | 0x30u << 22));
  CHECK(v.resource_word2 == 0x30u << 20);
  // A three-channel 8-bit element is fetched with the four-channel code: 4 bytes for a 3-byte element.
  CHECK(vertex_format(id("R8G8B8_UNORM"), &v) && v.data_format == 0x1A && v.fetch_bytes == 4 && v.element_bytes == 3);
  CHECK(!buffer_texture_format(id("R8G8B8_UNORM"), &v));   // buffer textures refuse three-channel 8-bit
  CHECK(vertex_format(id("R16G16_SSCALED"), &v) && v.num_format == 2 && v.comp_signed &&
        v.vtx_word1 == (0u << 9 | 1u << 12 | 4u << 15 | 5u << 18 | 0x0Fu << 22 | 2u << 28 | 1u << 30));
  CHECK(vertex_format(id("R32G32B32A32_SINT"), &v) && v.num_format == 1 && (v.resource_word2 == (0x22u << 20 | 1u << 26 | 1u << 28)));
  CHECK(!vertex_format(id("Z24_UNORM_S8_UINT"), &v) && !vertex_format(id("DXT1_RGB"), &v));
}

void test_swizzle_and_endian() {
  const uint8_t fmt[4] = {kSelZ, kSelY, kSelX, kSel1};
  const uint8_t view[4] = {kSelW, kSel0, kSelX, kSel1};
  uint8_t out[4];
  compose_swizzle(fmt, view, out);
  CHECK(out[0] == kSel1 && out[1] == kSel0 && out[2] == kSelZ && out[3] == kSel1);
  CHECK(constant_only_data_format(0x23) == 0x0E && constant_only_data_format(0x1E) == 0x0E && constant_only_data_format(0x1F) == 0x0D &&
        constant_only_data_format(0x0F) == 0x0D && constant_only_data_format(0x1A) == 0x1A);
  // 11.14 big-endian swaps.
  const uint8_t by16[] = {0x08, 0x0A, 0x0B, 0x05, 0x06, 0x0F, 0x10, 0x1F, 0x20};
  for (uint8_t f : by16) CHECK(big_endian_swap(f) == 1);
  const uint8_t by32[] = {0x16, 0x19, 0x11, 0x13, 0x0D, 0x0E, 0x1D, 0x1E, 0x1C, 0x22, 0x23};
  for (uint8_t f : by32) CHECK(big_endian_swap(f) == 2);
  const uint8_t none[] = {0x01, 0x02, 0x07, 0x1A, 0x31};
  for (uint8_t f : none) CHECK(big_endian_swap(f) == 0);
  CHECK(big_endian_vertex_swap(8) == 0 && big_endian_vertex_swap(16) == 1 && big_endian_vertex_swap(32) == 2 &&
        big_endian_vertex_swap(64) == 3);
  CHECK(data_format_bytes(0x1A) == 4 && data_format_bytes(0x31) == 8 && data_format_bytes(0x33) == 16 && data_format_bytes(0x2F) == 12 &&
        data_format_bytes(0x00) == 0 && data_format_bytes(0xFF) == 0);
}

}  // namespace

int main() {
  test_tables();
  test_rules_against_every_row();
  test_texture_words();
  test_depth_textures();
  test_colour_words();
  test_depth_and_vertex();
  test_swizzle_and_endian();
  if (g_failed) {
    printf("AmdR600FormatsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600FormatsTest: all passed\n");
  return 0;
}
