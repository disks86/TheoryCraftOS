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

// The TFU register values of docs/Hardware/Broadcom/VideoCoreVIandVII.md section 11.8 for 4.2 and 7.1. The golden words are worked out by hand from
// the field layouts of the section's table (the working is beside each); every refusal rule has its case.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dTfu.hpp"

using namespace hardware::vc6_v3d;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

TfuConversion raster_input(uint32_t address, uint32_t stride, uint32_t width, uint32_t height, uint32_t cpp) {
  TfuConversion c;
  c.input = TfuInput::Image;
  c.input_tiling = Tiling::Raster;
  c.input_address = address;
  c.input_stride_pixels = stride;
  c.input_bytes = uint64_t(stride) * height * cpp;
  c.input_buffer_end = address + c.input_bytes + kTfuReadAhead;
  c.width = width;
  c.height = height;
  c.cpp = cpp;
  return c;
}

void test_42() {
  TfuRegisters r;
  // 256x256 RGBA8 (type 4) from a raster image into a UIF XOR image with 8 levels generated below it.
  // ICFG = NUMMM 8 << 5 | TTYPE 4 << 9 | FORMAT raster 0 << 18 | OPAD 0 = 0x100 | 0x800 = 0x900.
  // IOA = 0x100000 | FORMAT UIF XOR 7 << 3 | DIMTW 1 = 0x100039. IOS = 256 << 16 | 256.
  TfuConversion c = raster_input(0x200000, 256, 256, 256, 4);
  c.output_address = 0x100000;
  c.output_tiling = Tiling::UifXor;
  c.output_padded_height_ub = 32;
  c.generate_levels = 8;
  c.texture_type = 4;
  CHECK(tfu_registers(42, c, &r) == TfuError::None);
  CHECK(r.icfg == 0x900 && r.ioa == 0x100039 && r.iis == 256 && r.ios == 0x01000100 && r.iia == 0x200000 && r.ioc == 0);
  CHECK(r.coef[0] == 0);
  // The extra UIF blocks below the image go to OPAD (shift 22): 3 << 22 = 0xC00000; no levels: no DIMTW.
  c.output_ub_pad = 3;
  c.generate_levels = 0;
  CHECK(tfu_registers(42, c, &r) == TfuError::None && r.icfg == (0x800 | 0xC00000) && r.ioa == 0x100038);
  // OPAD only for a UIF output.
  c.output_tiling = Tiling::LinearTile;
  CHECK(tfu_registers(42, c, &r) == TfuError::None && r.icfg == 0x800 && r.ioa == (0x100000 | 3u << 3));
  // A UIF input (no XOR) of padded height 40 copied into UB-linear 2: plain copy of 16-byte texels becomes RGBA32F (31).
  // ICFG = 31 << 9 | 14 << 18 = 0x3E00 | 0x380000 = 0x383E00; IIS = 40; IOA = addr | 5 << 3.
  TfuConversion u = raster_input(0x300000, 64, 64, 64, 16);
  u.input_tiling = Tiling::UifNoXor;
  u.input_padded_height_ub = 40;
  u.output_address = 0x500000;
  u.output_tiling = Tiling::UbLinear2;
  u.plain_copy = true;
  u.texture_type = 99;   // replaced
  CHECK(tfu_registers(42, u, &r) == TfuError::None && r.icfg == 0x383E00 && r.iis == 40 && r.ioa == 0x500028);
  // LT and UB-linear inputs: IIS 0; formats 11 and 12.
  u.input_tiling = Tiling::LinearTile;
  CHECK(tfu_registers(42, u, &r) == TfuError::None && r.iis == 0 && r.icfg == (31u << 9 | 11u << 18));
  u.input_tiling = Tiling::UbLinear1;
  CHECK(tfu_registers(42, u, &r) == TfuError::None && r.icfg == (31u << 9 | 12u << 18));
  // YUV coefficients: COEF0.USECOEF (bit 31); chroma addresses passed through.
  TfuConversion y = c;
  y.use_coefficients = true;
  y.coefficients[0] = 0x1234;
  y.coefficients[3] = 0x5678;
  y.chroma_address = 0x600000;
  y.second_chroma_address = 0x610000;
  CHECK(tfu_registers(42, y, &r) == TfuError::None && r.coef[0] == 0x80001234 && r.coef[3] == 0x5678 && r.ica == 0x600000 && r.iua == 0x610000);
  // 4.2 sand-128 and sand-256: FORMAT 1 and 2, IIS the sand stride, 1 KiB aligned input.
  TfuConversion s = raster_input(0x400000, 64, 64, 64, 1);
  s.input = TfuInput::Sand128;
  s.sand_stride = 0x780;
  s.output_address = 0x100000;
  s.output_tiling = Tiling::UifNoXor;
  s.output_padded_height_ub = 8;
  CHECK(tfu_registers(42, s, &r) == TfuError::None && r.icfg == 1u << 18 && r.iis == 0x780);
  s.input = TfuInput::Sand256;
  CHECK(tfu_registers(42, s, &r) == TfuError::None && r.icfg == 2u << 18);
  // 4x MSAA doubles IOS.
  TfuConversion m = c;
  m.msaa = true;
  m.width = 8192;
  m.height = 100;
  CHECK(tfu_registers(42, m, &r) == TfuError::None && r.ios == (200u << 16 | 16384u));
  m.width = 8193;
  CHECK(tfu_registers(42, m, &r) == TfuError::BadSize);
}

void test_71() {
  TfuRegisters r;
  // Raster to raster (7.1 only): 1920x1080 RGBA8, output stride 2048. ICFG = OTYPE 4 << 16 | IFORMAT 0 = 0x40000;
  // IOC = DIMTW 0 | NUMMM 0 | FORMAT raster 0 << 12 | STRIDE 2048 << 16 = 0x08000000; IOS = 1080 << 16 | 1920 = 0x04380780.
  TfuConversion c = raster_input(0x200000, 1920, 1920, 1080, 4);
  c.output_address = 0x900001;   // no flag bits share IOA on 7.1
  c.output_tiling = Tiling::Raster;
  c.output_stride_pixels = 2048;
  c.texture_type = 4;
  CHECK(tfu_registers(71, c, &r) == TfuError::None);
  CHECK(r.icfg == 0x40000 && r.ioc == 0x08000000 && r.ios == 0x04380780 && r.ioa == 0x900001 && r.iis == 1920);
  // LT input into UIF XOR with 3 levels: ICFG = 4 << 16 | IFORMAT LT 3 << 23 = 0x1840000;
  // IOC = DIMTW 1 | 3 << 4 | FORMAT UIF XOR 7 << 12 | STRIDE (the whole padded height, 34) << 16 = 0x227031.
  TfuConversion t = c;
  t.input_tiling = Tiling::LinearTile;
  t.output_tiling = Tiling::UifXor;
  t.output_padded_height_ub = 34;
  t.output_ub_pad = 2;   // not used on 7.1
  t.generate_levels = 3;
  CHECK(tfu_registers(71, t, &r) == TfuError::None && r.icfg == 0x1840000 && r.ioc == 0x227031 && r.iis == 0);
  // UB-linear output: STRIDE 0.
  t.output_tiling = Tiling::UbLinear1;
  CHECK(tfu_registers(71, t, &r) == TfuError::None && r.ioc == (1u | 3u << 4 | 4u << 12));
  // Sand, 8-bit luma to R8: ICFG = OTYPE 0 | IFORMAT sand 1 << 23 | ICFMT 1 << 8 | SVTWID 0 | SVSWIZ 15 << 28 = 0xF0800100.
  TfuConversion s = raster_input(0x400000, 64, 1920, 1080, 1);
  s.input = TfuInput::Sand;
  s.sand_stride = 0x780;
  s.output_address = 0x800000;
  s.output_tiling = Tiling::UifNoXor;
  s.output_padded_height_ub = 20;
  s.texture_type = kTfuTypeR8;
  CHECK(tfu_registers(71, s, &r) == TfuError::None && r.icfg == 0xF0800100 && r.iis == 0x780 && r.ioc == (6u << 12 | 20u << 16));
  s.texture_type = kTfuTypeRg8;   // chroma
  CHECK(tfu_registers(71, s, &r) == TfuError::None && r.icfg == (0xF0800100 | 2u << 16));
  // 10-bit (P030) to R10X6 (118): ICFG = 118 << 16 | 1 << 23 | ICFMT 3 << 8 | 15 << 28 = 0xF0F60300.
  s.sand_ten_bit = true;
  s.texture_type = kTfuTypeR10x6;
  CHECK(tfu_registers(71, s, &r) == TfuError::None && r.icfg == 0xF0F60300);
  s.texture_type = kTfuTypeRg10x6;
  CHECK(tfu_registers(71, s, &r) == TfuError::None);
  // The coefficients are written as given (no USECOEF bit on 7.1).
  TfuConversion y = c;
  y.use_coefficients = true;
  y.coefficients[0] = 7;
  CHECK(tfu_registers(71, y, &r) == TfuError::None && r.coef[0] == 7);
}

void test_refusals() {
  TfuRegisters r;
  TfuConversion c = raster_input(0x200000, 256, 256, 256, 4);
  c.output_address = 0x100000;
  c.output_tiling = Tiling::UifNoXor;
  c.output_padded_height_ub = 32;
  c.texture_type = 4;
  CHECK(tfu_registers(41, c, &r) == TfuError::BadVersion && tfu_registers(33, c, &r) == TfuError::BadVersion);
  // Raster output: never on 4.2; on 7.1 not with mipmaps.
  TfuConversion o = c;
  o.output_tiling = Tiling::Raster;
  o.output_stride_pixels = 256;
  CHECK(tfu_registers(42, o, &r) == TfuError::BadOutput);
  o.generate_levels = 1;
  CHECK(tfu_registers(71, o, &r) == TfuError::BadOutput);
  o.generate_levels = 0;
  o.output_stride_pixels = 0;
  CHECK(tfu_registers(71, o, &r) == TfuError::BadSize);
  o.output_stride_pixels = 65536;
  CHECK(tfu_registers(71, o, &r) == TfuError::BadField);
  // The 4.2 IOA flags share the address word.
  TfuConversion a = c;
  a.output_address = 0x100020;
  CHECK(tfu_registers(42, a, &r) == TfuError::BadAddress);
  CHECK(tfu_registers(71, a, &r) == TfuError::None);
  // Sand inputs of the other version, and the sand rules.
  TfuConversion s = raster_input(0x400000, 64, 64, 64, 1);
  s.input = TfuInput::Sand;
  s.sand_stride = 0x780;
  s.output_address = 0x100000;
  s.output_tiling = Tiling::UifNoXor;
  s.output_padded_height_ub = 8;
  s.texture_type = kTfuTypeR8;
  CHECK(tfu_registers(42, s, &r) == TfuError::BadInput);
  s.input = TfuInput::Sand128;
  CHECK(tfu_registers(71, s, &r) == TfuError::BadInput);
  s.input = TfuInput::Sand;
  s.sand_ten_bit = true;
  CHECK(tfu_registers(71, s, &r) == TfuError::BadSand);            // R8 from 10-bit
  s.sand_ten_bit = false;
  s.texture_type = kTfuTypeR10x6;
  CHECK(tfu_registers(71, s, &r) == TfuError::BadSand);            // R10X6 from 8-bit
  s.texture_type = kTfuTypeR8;
  s.sand_stride = 0x8000;
  CHECK(tfu_registers(71, s, &r) == TfuError::BadSand);
  s.sand_stride = 12;
  CHECK(tfu_registers(71, s, &r) == TfuError::BadSand);
  s.sand_stride = 0;
  CHECK(tfu_registers(71, s, &r) == TfuError::BadSand);
  s.sand_stride = 0x7ff8;
  CHECK(tfu_registers(71, s, &r) == TfuError::None);
  s.input_address = 0x400200;
  s.input_buffer_end += 0x200;
  CHECK(tfu_registers(71, s, &r) == TfuError::BadSand);
  TfuConversion s42 = s;
  s42.input = TfuInput::Sand128;
  s42.input_address = 0x400000;
  s42.sand_ten_bit = true;
  CHECK(tfu_registers(42, s42, &r) == TfuError::BadSand);
  TfuConversion notsand = c;
  notsand.sand_ten_bit = true;
  CHECK(tfu_registers(71, notsand, &r) == TfuError::BadInput);
  // The read-ahead: exactly 64 bytes past the input is enough, 63 is not; nothing to read, or a buffer before the input, is refused.
  TfuConversion ra = c;
  CHECK(tfu_registers(42, ra, &r) == TfuError::None);
  ra.input_buffer_end -= 1;
  CHECK(tfu_registers(42, ra, &r) == TfuError::ReadAhead && tfu_registers(71, ra, &r) == TfuError::ReadAhead);
  ra = c;
  ra.input_bytes = 0;
  CHECK(tfu_registers(42, ra, &r) == TfuError::ReadAhead);
  ra = c;
  ra.input_buffer_end = 0x100;
  CHECK(tfu_registers(42, ra, &r) == TfuError::ReadAhead);
  ra = c;
  ra.input_bytes = ~0ull;
  CHECK(tfu_registers(42, ra, &r) == TfuError::ReadAhead);
  // Sizes and fields.
  TfuConversion z = c;
  z.width = 0;
  CHECK(tfu_registers(42, z, &r) == TfuError::BadSize);
  z.width = 16385;
  CHECK(tfu_registers(42, z, &r) == TfuError::BadSize);
  z.width = 16384;
  z.height = 16384;
  CHECK(tfu_registers(42, z, &r) == TfuError::None && r.ios == 0x40004000);
  TfuConversion f = c;
  f.generate_levels = 15;
  CHECK(tfu_registers(42, f, &r) == TfuError::BadField);
  f.generate_levels = 14;
  CHECK(tfu_registers(42, f, &r) == TfuError::None && ((r.icfg >> 5) & 0xF) == 14);
  f = c;
  f.plain_copy = true;
  f.cpp = 3;
  CHECK(tfu_registers(42, f, &r) == TfuError::BadField);
  f = c;
  f.texture_type = 128;
  CHECK(tfu_registers(71, f, &r) == TfuError::BadField);
  f.texture_type = 512;
  CHECK(tfu_registers(42, f, &r) == TfuError::BadField);
  f = c;
  f.output_ub_pad = 1024;
  CHECK(tfu_registers(42, f, &r) == TfuError::BadField);
  f = c;
  f.input_stride_pixels = 0;
  CHECK(tfu_registers(42, f, &r) == TfuError::BadSize);
  f = c;
  f.input_tiling = Tiling::UifXor;
  f.input_padded_height_ub = 0;
  CHECK(tfu_registers(42, f, &r) == TfuError::BadSize);
  f = c;
  f.output_padded_height_ub = 0;
  CHECK(tfu_registers(71, f, &r) == TfuError::BadSize);
  f = c;
  f.output_tiling = static_cast<Tiling>(9);
  CHECK(tfu_registers(42, f, &r) == TfuError::BadInput);
  // Constant colour: refused on 7.1 (CCOL offsets unknown) and not a 4.2 input.
  TfuConversion cc = c;
  cc.input = TfuInput::ConstantColour;
  CHECK(tfu_registers(71, cc, &r) == TfuError::Unsupported && tfu_registers(42, cc, &r) == TfuError::BadInput);
  // Plain-copy types by texel size.
  uint32_t type = 0;
  CHECK(tfu_copy_type(1, &type) && type == 0 && tfu_copy_type(2, &type) && type == 16 && tfu_copy_type(4, &type) && type == 29);
  CHECK(tfu_copy_type(8, &type) && type == 18 && tfu_copy_type(16, &type) && type == 31 && !tfu_copy_type(0, &type) && !tfu_copy_type(32, &type));
}

void test_with_layout() {
  // A 4.2 UIF image laid out by section 9.5: the TFU takes its padded height and pad from the layout.
  ImageDescription d;
  d.width = 300;
  d.height = 200;
  d.cpp = 4;
  d.levels = 4;
  ImageLayout layout;
  CHECK(layout_image(d, &layout) == LayoutError::None);
  const LevelLayout& base = layout.levels[0];
  TfuConversion c = raster_input(0x200000, 300, 300, 200, 4);
  c.output_address = 0x1000000 + uint32_t(base.offset);
  c.output_tiling = base.tiling;
  c.output_padded_height_ub = base.padded_height_ub;
  c.output_ub_pad = base.ub_pad;
  c.generate_levels = layout.level_count - 1;
  c.texture_type = 4;
  TfuRegisters r;
  CHECK(tfu_registers(42, c, &r) == TfuError::None);
  CHECK(((r.icfg >> 22) & 0x3FF) == base.ub_pad && ((r.icfg >> 5) & 0xF) == 3 && (r.ioa & 1) == 1);
  CHECK(tfu_registers(71, c, &r) == TfuError::None && (r.ioc >> 16) == base.padded_height_ub);
}

}  // namespace

int main() {
  test_42();
  test_71();
  test_refusals();
  test_with_layout();
  if (g_failed) {
    printf("Vc6V3dTfuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc6V3dTfuTest: all passed\n");
  return 0;
}
