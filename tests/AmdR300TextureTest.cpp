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

// Texture units of R300-R500 (AMD/R300/AmdR300Texture) against docs/Hardware/AMD/R300.md 11.12: register words worked out by hand
// from the field tables, the sampler rules (nearest + GL clamp, the R500 border fix, the DXTC swizzle of the R400/R500 groups), the
// explicit pitch, the R500 bit-11 size extension and the R520 US_FORMAT0 fold, the API formats, every rejection, and the emission order
// with the cache invalidation.
#include <stdint.h>
#include <stdio.h>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Texture.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdR300Chip chip(uint16_t id) {
  AmdR300Chip c;
  if (!AmdR300Chip::identify(id, BusFacts{}, &c)) CHECK(false);
  return c;
}
constexpr uint16_t kR300 = 0x4144, kRv350 = 0x4150, kR420 = 0x4A48, kRv515 = 0x7140, kR520 = 0x7100;

BufferLayout layout_for(const AmdR300Chip& c, const TextureDesc& desc, uint32_t levels) {
  LayoutRequest r;
  r.kind = desc.kind, r.width = desc.width, r.height = desc.height, r.depth = desc.kind == TextureKind::Texture3D ? desc.depth : 1;
  r.levels = levels, r.format = desc.view.format, r.second_table = desc.view.second_table;
  BufferLayout l;
  if (compute_layout(c, r, &l) != LayoutStatus::Ok) CHECK(false);
  return l;
}

TextureDesc desc_of(const AmdR300Chip& c, ApiFormat format, uint32_t w, uint32_t h) {
  TextureDesc d;
  d.width = w, d.height = h;
  if (!api_texture_view(c, format, &d.view)) CHECK(false);
  return d;
}

void test_api_formats() {
  TextureView v;
  CHECK(api_texture_view(chip(kRv350), ApiFormat::B8G8R8A8, &v));
  CHECK(v.format == 0x0C && v.a == Swizzle::W && v.r == Swizzle::Z && v.g == Swizzle::Y && v.b == Swizzle::X);
  CHECK(api_texture_view(chip(kRv350), ApiFormat::R8G8B8A8, &v) && v.r == Swizzle::X && v.b == Swizzle::Z);
  CHECK(api_texture_view(chip(kRv350), ApiFormat::L8, &v) && v.format == 0 && v.a == Swizzle::One && v.r == Swizzle::X &&
        v.g == Swizzle::X && v.b == Swizzle::X);
  CHECK(api_texture_view(chip(kRv350), ApiFormat::B8G8R8X8, &v) && v.a == Swizzle::One);
  CHECK(api_texture_view(chip(kRv350), ApiFormat::B5G6R5, &v) && v.format == 0x06);
  CHECK(api_texture_view(chip(kRv350), ApiFormat::R8G8B8A8Srgb, &v) && v.srgb);
  CHECK(api_texture_view(chip(kRv350), ApiFormat::Yuy2, &v) && v.format == 0x14 && v.yuv_to_rgb);
  CHECK(api_texture_view(chip(kRv350), ApiFormat::Uyvy, &v) && v.format == 0x15);
  CHECK(!api_texture_view(chip(kRv350), ApiFormat::Rgtc1, &v));
  CHECK(api_texture_view(chip(kRv515), ApiFormat::Rgtc1, &v) && v.format == 5 && v.second_table);
  CHECK(!api_texture_view(chip(kR300), ApiFormat::Rgtc2, &v));
  CHECK(api_texture_view(chip(kR420), ApiFormat::Rgtc2, &v) && v.format == 0x1F);
  CHECK(api_texture_view(chip(kRv350), ApiFormat::Z24S8, &v) && v.format == 0x04 && !v.second_table && v.depth_fixup);
  CHECK(api_texture_view(chip(kR520), ApiFormat::Z24S8, &v) && v.format == 6 && v.second_table && !v.depth_fixup);
  CHECK(!api_texture_view(chip(kRv350), ApiFormat::Count, &v));
  // Every API format is usable on the R520 (it has every format) and its layout can be computed.
  for (uint32_t f = 0; f < static_cast<uint32_t>(ApiFormat::Count); ++f) {
    TextureDesc d;
    d.width = 64, d.height = 64;
    CHECK(api_texture_view(chip(kR520), static_cast<ApiFormat>(f), &d.view));
    const BufferLayout l = layout_for(chip(kR520), d, 1);
    TextureRegisters regs;
    CHECK(encode_texture(chip(kR520), 0, d, l, SamplerState{}, 0x1000, &regs) == TextureStatus::Ok);
  }
}

void test_encode_basic() {
  const AmdR300Chip c = chip(kRv350);
  TextureDesc d = desc_of(c, ApiFormat::R8G8B8A8, 256, 256);
  const BufferLayout l = layout_for(c, d, 9);
  SamplerState s;
  s.wrap_s = TexWrap::Repeat, s.wrap_t = TexWrap::ClampToEdge, s.wrap_r = TexWrap::Repeat;
  s.mag = TexFilter::Linear, s.min = TexFilter::Linear, s.mip = MipFilter::Linear;
  s.max_level = 8, s.max_anisotropy = 4, s.lod_bias_32nds = -32, s.border_argb = 0xFF00FF00u, s.chroma_key = 0x12345678;
  TextureRegisters regs;
  CHECK(encode_texture(c, 3, d, l, s, 0x10000000, &regs) == TextureStatus::Ok);
  CHECK(regs.filter0 == (0u | 2u << 3 | 0u << 6 | 2u << 9 | 2u << 11 | 2u << 13 | 8u << 17 | 2u << 21 | 3u << 28));
  CHECK(regs.filter1 == (0x3E0u << 3));
  CHECK(regs.format0 == (255u | 255u << 11 | 8u << 26));
  CHECK(regs.format1 == (0x0Cu | 3u << 9 | 0u << 12 | 1u << 15 | 2u << 18));
  CHECK(regs.format2 == 0);
  CHECK(regs.offset == (0x10000000u | 1u << 2 | 1u << 3));   // macro, micro tiled
  CHECK(regs.border_color == 0xFF00FF00u && regs.chroma_key == 0x12345678u && !regs.has_us_format0);
}

void test_sampler_rules() {
  SamplerState s;
  s.mag = TexFilter::Nearest, s.min = TexFilter::Nearest;
  CHECK(effective_wrap(TexWrap::Clamp, s) == TexWrap::ClampToEdge);
  CHECK(effective_wrap(TexWrap::MirrorOnceClamp, s) == TexWrap::MirrorOnceToEdge);
  CHECK(effective_wrap(TexWrap::ClampToBorder, s) == TexWrap::ClampToBorder);
  s.min = TexFilter::Linear;
  CHECK(effective_wrap(TexWrap::Clamp, s) == TexWrap::Clamp);
  uint32_t code = 0;
  CHECK(anisotropy_code(1, &code) && code == 0);
  CHECK(anisotropy_code(16, &code) && code == 4);
  CHECK(!anisotropy_code(3, &code) && !anisotropy_code(32, &code) && !anisotropy_code(0, &code));
  CHECK(lod_bias_field(0) == 0 && lod_bias_field(32) == 32 && lod_bias_field(-1) == 0x3FF);
  CHECK(lod_bias_field(100000) == 511 && lod_bias_field(-100000) == 0x200);

  // The wrap rule lands in the register; R500 always sets the border fix; DXT on the R400/R500 groups sets the DXTC swizzle.
  const AmdR300Chip rv350 = chip(kRv350);
  TextureDesc d = desc_of(rv350, ApiFormat::B8G8R8A8, 16, 16);
  SamplerState n;
  n.mag = TexFilter::Nearest, n.min = TexFilter::Nearest, n.wrap_s = TexWrap::Clamp, n.wrap_t = TexWrap::MirrorOnceClamp;
  TextureRegisters regs;
  CHECK(encode_texture(rv350, 0, d, layout_for(rv350, d, 1), n, 0, &regs) == TextureStatus::Ok);
  CHECK((regs.filter0 & 0x3Fu) == (2u | 3u << 3) && (regs.filter1 & tex_reg::kBorderFix) == 0);
  const AmdR300Chip rv515 = chip(kRv515);
  CHECK(encode_texture(rv515, 0, d, layout_for(rv515, d, 1), n, 0, &regs) == TextureStatus::Ok);
  CHECK((regs.filter1 & tex_reg::kBorderFix) != 0);
  const AmdR300Chip r420 = chip(kR420), r300 = chip(kR300);
  TextureDesc dxt = desc_of(r420, ApiFormat::Dxt5, 64, 64);
  CHECK(encode_texture(r420, 0, dxt, layout_for(r420, dxt, 1), SamplerState{}, 0, &regs) == TextureStatus::Ok);
  CHECK((regs.filter1 & tex_reg::kDxtcSwizzle) != 0 && (regs.format1 & 0x1Fu) == 0x11);
  CHECK(encode_texture(r300, 0, dxt, layout_for(r300, dxt, 1), SamplerState{}, 0, &regs) == TextureStatus::Ok);
  CHECK((regs.filter1 & tex_reg::kDxtcSwizzle) == 0);
  TextureDesc plain = desc_of(r420, ApiFormat::B8G8R8A8, 64, 64);
  CHECK(encode_texture(r420, 0, plain, layout_for(r420, plain, 1), SamplerState{}, 0, &regs) == TextureStatus::Ok);
  CHECK((regs.filter1 & tex_reg::kDxtcSwizzle) == 0);
}

void test_pitch_sizes_kinds() {
  const AmdR300Chip rv350 = chip(kRv350);
  TextureRegisters regs;
  // NPOT single level: explicit pitch 128 (the doubled macro alignment), pitch - 1 in TX_FORMAT2.
  TextureDesc npot = desc_of(rv350, ApiFormat::B8G8R8A8, 100, 50);
  CHECK(encode_texture(rv350, 0, npot, layout_for(rv350, npot, 1), SamplerState{}, 0, &regs) == TextureStatus::Ok);
  CHECK((regs.format0 & tex_reg::kPitchEnable) != 0 && regs.format2 == 127 && (regs.format0 & 0x7FFu) == 99);

  // R520 4096 x 4096: bit 11 in TX_FORMAT2 and US_FORMAT0 folded with depth 0xD | 0xE.
  const AmdR300Chip r520 = chip(kR520);
  TextureDesc big = desc_of(r520, ApiFormat::B8G8R8A8, 4096, 4096);
  CHECK(encode_texture(r520, 1, big, layout_for(r520, big, 1), SamplerState{}, 0, &regs) == TextureStatus::Ok);
  CHECK((regs.format0 & 0x3FFFFFu) == (0x7FFu | 0x7FFu << 11));
  CHECK((regs.format2 & tex_reg::kWidthBit11) != 0 && (regs.format2 & tex_reg::kHeightBit11) != 0);
  CHECK(regs.has_us_format0 && regs.us_format0 == (0x7FFu | 0x7FFu << 11 | 0xFu << 22));
  TextureDesc wide = desc_of(r520, ApiFormat::B8G8R8A8, 3000, 100);
  CHECK(encode_texture(r520, 1, wide, layout_for(r520, wide, 1), SamplerState{}, 0, &regs) == TextureStatus::Ok);
  CHECK(regs.us_format0 == (1499u | 99u << 11 | 0xDu << 22));
  TextureDesc small = desc_of(r520, ApiFormat::B8G8R8A8, 64, 32);
  CHECK(encode_texture(r520, 1, small, layout_for(r520, small, 1), SamplerState{}, 0, &regs) == TextureStatus::Ok);
  CHECK(regs.us_format0 == (63u | 31u << 11) && (regs.format2 & (tex_reg::kWidthBit11 | tex_reg::kHeightBit11)) == 0);
  const AmdR300Chip rv515 = chip(kRv515);
  TextureDesc rv515_big = desc_of(rv515, ApiFormat::B8G8R8A8, 3000, 100);
  CHECK(encode_texture(rv515, 1, rv515_big, layout_for(rv515, rv515_big, 1), SamplerState{}, 0, &regs) == TextureStatus::Ok);
  CHECK(!regs.has_us_format0 && (regs.format2 & tex_reg::kWidthBit11) != 0);
  // RGTC1 on R500 sets the format MSB.
  TextureDesc ati1 = desc_of(rv515, ApiFormat::Rgtc1, 64, 64);
  CHECK(encode_texture(rv515, 0, ati1, layout_for(rv515, ati1, 1), SamplerState{}, 0, &regs) == TextureStatus::Ok);
  CHECK((regs.format2 & tex_reg::kFormatMsb) != 0 && (regs.format1 & 0x1Fu) == 5);

  // 3D and cube coordinate types and the log2 depth.
  TextureDesc vol = desc_of(rv350, ApiFormat::B8G8R8A8, 32, 32);
  vol.kind = TextureKind::Texture3D, vol.depth = 12;
  CHECK(encode_texture(rv350, 0, vol, layout_for(rv350, vol, 1), SamplerState{}, 0, &regs) == TextureStatus::Ok);
  CHECK(((regs.format1 >> 25) & 3u) == 1 && ((regs.format0 >> 22) & 0xFu) == 4);
  TextureDesc cube = desc_of(rv350, ApiFormat::B8G8R8A8, 32, 32);
  cube.kind = TextureKind::Cube;
  CHECK(encode_texture(rv350, 0, cube, layout_for(rv350, cube, 6), SamplerState{}, 0, &regs) == TextureStatus::Ok);
  CHECK(((regs.format1 >> 25) & 3u) == 2 && ((regs.format0 >> 26) & 0xFu) == 5);
  // sRGB, YUV, signed and the endian swap.
  TextureDesc flags = desc_of(rv350, ApiFormat::B8G8R8A8Srgb, 16, 16);
  flags.view.signed_components = tex_reg::kSignedX | tex_reg::kSignedW;
  flags.endian_swap = 2;
  CHECK(encode_texture(rv350, 0, flags, layout_for(rv350, flags, 1), SamplerState{}, 0x2000, &regs) == TextureStatus::Ok);
  CHECK((regs.format1 & tex_reg::kGamma) != 0 && (regs.format1 & (tex_reg::kSignedX | tex_reg::kSignedW)) != 0);
  CHECK((regs.offset & 3u) == 2);
  TextureDesc yuv = desc_of(rv350, ApiFormat::Uyvy, 16, 16);
  CHECK(encode_texture(rv350, 0, yuv, layout_for(rv350, yuv, 1), SamplerState{}, 0, &regs) == TextureStatus::Ok);
  CHECK((regs.format1 & tex_reg::kYuvToRgb) != 0);
}

void test_rejections() {
  const AmdR300Chip c = chip(kRv350);
  TextureDesc d = desc_of(c, ApiFormat::B8G8R8A8, 64, 64);
  const BufferLayout l = layout_for(c, d, 7);
  SamplerState s;
  s.max_level = 6;
  TextureRegisters regs;
  regs.filter0 = 0xABCD;
  CHECK(encode_texture(c, 16, d, l, s, 0, &regs) == TextureStatus::BadUnit && regs.filter0 == 0xABCD);
  CHECK(encode_texture(c, 0, d, l, s, 0x10, &regs) == TextureStatus::BadAddress);
  CHECK(encode_texture(c, 0, d, l, s, 0x100000000ull, &regs) == TextureStatus::BadAddress);
  CHECK(encode_texture(c, 0, d, l, s, 0xFFFFFFE0ull, &regs) == TextureStatus::BadAddress);   // the levels run past 4 GiB
  SamplerState bad = s;
  bad.max_anisotropy = 3;
  CHECK(encode_texture(c, 0, d, l, bad, 0, &regs) == TextureStatus::BadSampler);
  bad = s, bad.max_level = 7;
  CHECK(encode_texture(c, 0, d, l, bad, 0, &regs) == TextureStatus::BadSampler);
  bad = s, bad.mag = static_cast<TexFilter>(0);
  CHECK(encode_texture(c, 0, d, l, bad, 0, &regs) == TextureStatus::BadSampler);
  bad = s, bad.min = static_cast<TexFilter>(4);
  CHECK(encode_texture(c, 0, d, l, bad, 0, &regs) == TextureStatus::BadSampler);
  bad = s, bad.mip = static_cast<MipFilter>(3);
  CHECK(encode_texture(c, 0, d, l, bad, 0, &regs) == TextureStatus::BadSampler);
  bad = s, bad.wrap_r = static_cast<TexWrap>(8);
  CHECK(encode_texture(c, 0, d, l, bad, 0, &regs) == TextureStatus::BadSampler);
  bad = s, bad.chroma_key_mode = 3;
  CHECK(encode_texture(c, 0, d, l, bad, 0, &regs) == TextureStatus::BadSampler);
  TextureDesc other = d;
  other.view.format = 0x06;   // 16-bit: not the format the layout was made for
  CHECK(encode_texture(c, 0, other, l, s, 0, &regs) == TextureStatus::BadLayout);
  other = d, other.width = 65;
  CHECK(encode_texture(c, 0, other, l, s, 0, &regs) == TextureStatus::BadLayout);
  other = d, other.view.a = static_cast<Swizzle>(6);
  CHECK(encode_texture(c, 0, other, l, s, 0, &regs) == TextureStatus::BadFormat);
  other = d, other.view.signed_components = 1;
  CHECK(encode_texture(c, 0, other, l, s, 0, &regs) == TextureStatus::BadFormat);
  other = d, other.endian_swap = 4;
  CHECK(encode_texture(c, 0, other, l, s, 0, &regs) == TextureStatus::BadFormat);
  other = d, other.view.format = 0x1F;   // ATI2N on RV350 (R300 class)
  CHECK(encode_texture(c, 0, other, l, s, 0, &regs) == TextureStatus::BadFormat);
  BufferLayout empty;
  CHECK(encode_texture(c, 0, d, empty, s, 0, &regs) == TextureStatus::BadLayout);
  for (uint32_t i = 0; i <= static_cast<uint32_t>(TextureStatus::BadAddress); ++i) {
    CHECK(texture_status_name(static_cast<TextureStatus>(i))[0] != '?');
  }
}

void test_emission() {
  DmaArena arena;
  const AmdR300Chip r520 = chip(kR520);
  TextureDesc d = desc_of(r520, ApiFormat::B8G8R8A8, 64, 64);
  TextureRegisters regs;
  CHECK(encode_texture(r520, 2, d, layout_for(r520, d, 1), SamplerState{}, 0x4000, &regs) == TextureStatus::Ok);
  {
    List<uint32_t> words(arena);
    AmdR300CommandWriter writer(words);
    append_texture(writer, 2, regs);
    append_texture_enable(writer, 0x10004);
    CHECK(writer.ok());
    const uint32_t want[] = {
        packet::type0(0x4408, 1), regs.filter0, packet::type0(0x4448, 1), regs.filter1, packet::type0(0x4488, 1), regs.format0,
        packet::type0(0x44C8, 1), regs.format1, packet::type0(0x4508, 1), regs.format2, packet::type0(0x4548, 1), regs.offset,
        packet::type0(0x4588, 1), regs.chroma_key, packet::type0(0x45C8, 1), regs.border_color, packet::type0(0x4648, 1),
        regs.us_format0, packet::type0(0x4100, 1), 0, packet::type0(0x4104, 1), 0x0004,
    };
    CHECK(words.count() == sizeof(want) / sizeof(want[0]));
    for (uint32_t i = 0; i < words.count() && i < sizeof(want) / sizeof(want[0]); ++i) CHECK(words[i] == want[i]);
    // A bad unit makes the writer fail.
    append_texture(writer, 16, regs);
    CHECK(!writer.ok());
  }
  {
    // Allocation failure at every point of the emission is reported through ok().
    for (uint32_t n = 0; n < 8; ++n) {
      List<uint32_t> words(arena);
      AmdR300CommandWriter writer(words);
      arena.fail_after(n);
      append_texture(writer, 2, regs);
      append_texture_enable(writer, 4);
      arena.clear_failures();
      if (writer.ok()) CHECK(words.count() == 22);
    }
    List<uint32_t> words(arena);
    AmdR300CommandWriter writer(words);
    arena.fail_after(0);
    writer.reg(0x4100, 0);
    arena.clear_failures();
    CHECK(!writer.ok());
    writer.regs(0x4100, ArrayView<const uint32_t>());
    CHECK(!writer.ok());
  }
  CHECK(arena.live_heap_allocations() == 0);
}

}  // namespace

int main() {
  test_api_formats();
  test_encode_basic();
  test_sampler_rules();
  test_pitch_sizes_kinds();
  test_rejections();
  test_emission();
  if (g_failed) {
    printf("AmdR300TextureTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300TextureTest: all passed\n");
  return 0;
}
