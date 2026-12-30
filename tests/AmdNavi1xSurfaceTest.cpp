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

// Host test of Navi1x.md 11.7 and 11.12: every swizzle-mode code and the reserved ones, the CB_COLORn register of each target in both
// arrays, every colour-target register with hand-computed values (tile swizzle in BASE and limited to the DCC alignment, FMASK with its
// swizzle, the 13-bit layer fields), every refusal; the depth-stencil rows with and without HTILE and stencil, the 4-sample
// DECOMPRESS_ON_N_ZPLANES rule, the HTILE-with-stencil-and-mipmaps refusal and the HTILE alignment; metadata blocks worked by hand for each
// branch of GetMetaBlkSize (not pipe-aligned, S/D, Z/R with few and many pipes and the 16-byte 8-sample reduction, HTILE, CMASK, thick);
// modifier encoding word by word, decoding, every validity rule, both offer lists and their intersection.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xSurface.hpp"

using namespace hardware::amd_navi1x;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_swizzle() {
  uint32_t valid = 0;
  for (uint32_t m = 0; m < 40; ++m) valid += swizzle_info(m) ? 1 : 0;
  CHECK(valid == 24);
  for (uint32_t m = 12; m < 16; ++m) CHECK(!swizzle_info(m));
  CHECK(!swizzle_info(28));
  CHECK(swizzle_info(0)->kind == SwizzleKind::kLinear && swizzle_info(0)->block_log2 == 0);
  CHECK(swizzle_info(1)->kind == SwizzleKind::kStandard && swizzle_info(1)->block_log2 == 8 && !swizzle_info(1)->xor_mode);
  CHECK(swizzle_info(4)->kind == SwizzleKind::kDepth && swizzle_info(4)->block_log2 == 12);
  CHECK(swizzle_info(7)->kind == SwizzleKind::kRender && swizzle_info(7)->block_log2 == 12);
  CHECK(swizzle_info(10)->kind == SwizzleKind::kDisplay && swizzle_info(10)->block_log2 == 16);
  CHECK(swizzle_info(17)->kind == SwizzleKind::kStandard && swizzle_info(17)->xor_mode && swizzle_info(17)->block_log2 == 16);
  CHECK(swizzle_info(20)->kind == SwizzleKind::kDepth && swizzle_info(20)->block_log2 == 12 && swizzle_info(20)->xor_mode);
  CHECK(swizzle_info(24)->kind == SwizzleKind::kDepth && swizzle_info(24)->block_log2 == 16);
  CHECK(swizzle_info(27)->kind == SwizzleKind::kRender && swizzle_info(27)->block_log2 == 16 && swizzle_info(27)->xor_mode);
}

void test_color_register() {
  using namespace hardware::amd_navi1x::st;
  CHECK(*color_register(kCbColor0Base, 0) == 0x28C60 && *color_register(kCbColor0Base, 7) == 0x28E04);
  CHECK(*color_register(kCbColor0Info, 3) == 0x28C70 + 3 * 0x3C && *color_register(kCbColor0DccBase, 1) == 0x28C94 + 0x3C);
  CHECK(*color_register(kCbColor0BaseExt, 5) == 0x28E40 + 20 && *color_register(kCbColor0Attrib3, 7) == 0x28EFC);
  CHECK(*color_register(kCbColor0Attrib2, 1) == 0x28EC4 && *color_register(kCbColor0DccBaseExt, 2) == 0x28EA8);
  CHECK(*color_register(kCbColor0CmaskBaseExt, 1) == 0x28E64 && *color_register(kCbColor0FmaskBaseExt, 1) == 0x28E84);
  CHECK(!color_register(kCbColor0Base, 8) && !color_register(0x28000, 0) && !color_register(kCbColor0Base + 2, 0));
}

void test_color_target() {
  using namespace hardware::amd_navi1x::st;
  ColorTargetSetup c;
  c.index = 2;
  c.address = 0x0000123456780000ull;
  c.tile_swizzle = 0x15;
  c.first_layer = 3;
  c.last_layer = 8191;
  c.mip_level = 2;
  c.format = en::ColorFormat::kColor8888;
  c.number_type = en::SurfaceNumber::kNumberSrgb;
  c.comp_swap = en::SurfaceSwap::kSwapAlt;
  c.blend_clamp = true;
  c.fmask = true;
  c.fast_clear = true;
  c.dcc = true;
  c.samples_log2 = 2;
  c.fragments_log2 = 1;
  c.force_dst_alpha_1 = true;
  c.width = 1920;
  c.height = 1080;
  c.levels = 11;
  c.depth = 6;
  c.color_sw_mode = swizzle::k64kbRX;
  c.fmask_sw_mode = swizzle::k64kbZX;
  c.dcc_pipe_aligned = true;
  c.dcc_max_compressed_block = 1;
  c.dcc_min_compressed_block = 1;
  c.dcc_independent_128b = true;
  c.dcc_address = 0x0000123456800000ull;
  c.dcc_alignment = 4096;    // the swizzle keeps its low 4 bits there
  c.cmask_address = 0x0000AB0000001000ull;
  c.fmask_address = 0x0000123456900000ull;
  c.fmask_tile_swizzle = 0x07;
  ColorTargetRegisters r;
  CHECK(color_target_registers(c, &r));
  CHECK(r.count == 14);
  const uint32_t n = 2 * 0x3C;
  CHECK(*r.find(0x28C60 + n) == (0x34567800u | 0x15));
  CHECK(*r.find(0x28E40 + 8) == 0x12);
  CHECK(*r.find(0x28C6C + n) == (3u | 8191u << 13 | 2u << 26));
  // FORMAT [6:2] 10, NUMBER_TYPE [10:8] 6, COMP_SWAP [12:11] 1, FAST_CLEAR 13, COMPRESSION 14, BLEND_CLAMP 15, DCC_ENABLE 28.
  CHECK(*r.find(0x28C70 + n) == (10u << 2 | 6u << 8 | 1u << 11 | 1u << 13 | 1u << 14 | 1u << 15 | 1u << 28));
  CHECK(*r.find(0x28C74 + n) == (2u << 12 | 1u << 15 | 1u << 17));
  CHECK(*r.find(0x28EC0 + 8) == (1079u | 1919u << 14 | 10u << 28));
  // MIP0_DEPTH 5, COLOR_SW_MODE 27 [18:14], FMASK_SW_MODE 24 [23:19], RESOURCE_TYPE 1 [25:24], CMASK_PIPE_ALIGNED 26, RESOURCE_LEVEL 1
  // [29:27], DCC_PIPE_ALIGNED 30.
  CHECK(*r.find(0x28EE0 + 8) == (5u | 27u << 14 | 24u << 19 | 1u << 24 | 1u << 26 | 1u << 27 | 1u << 30));
  // MAX_UNCOMPRESSED 256 B (2) [3:2], MIN 64 B [4], MAX compressed 128 B [6:5], independent 128 B [20].
  CHECK(*r.find(0x28C78 + n) == (2u << 2 | 1u << 4 | 1u << 5 | 1u << 20));
  CHECK(*r.find(0x28C94 + n) == (0x34568000u | 0x5));
  CHECK(*r.find(0x28EA0 + 8) == 0x12);
  CHECK(*r.find(0x28C7C + n) == 0x00000010u && *r.find(0x28E60 + 8) == 0xAB);
  CHECK(*r.find(0x28C84 + n) == (0x34569000u | 0x07) && *r.find(0x28E80 + 8) == 0x12);
  // Without DCC, FMASK and CMASK: their bases are 0 and the DCC fields carry only the uncompressed block size.
  ColorTargetSetup plain;
  plain.address = 0x100000;
  plain.color_sw_mode = swizzle::k64kbRX;
  CHECK(color_target_registers(plain, &r));
  CHECK(*r.find(0x28C60) == 0x1000 && *r.find(0x28C94) == 0 && *r.find(0x28C84) == 0 && *r.find(0x28C7C) == 0);
  CHECK(*r.find(0x28C78) == 2u << 2 && *r.find(0x28C70) == 0 && *r.find(0x28EE0) == (1u << 24 | 1u << 26 | 1u << 27 | 27u << 14));
  // Refusals, leaving the list untouched.
  const uint32_t before = r.count;
  auto refused = [&](ColorTargetSetup bad) {
    ColorTargetRegisters keep = r;
    return !color_target_registers(bad, &keep) && keep.count == before && keep.values[0].value == r.values[0].value;
  };
  ColorTargetSetup b = plain;
  b.index = 8;
  CHECK(refused(b));
  b = plain;
  b.address = 0x100080;   // not 256-byte aligned
  CHECK(refused(b));
  b = plain;
  b.address = uint64_t{1} << 48;
  CHECK(refused(b));
  b = plain;
  b.last_layer = 8192;    // 13 bits
  CHECK(refused(b));
  b = plain;
  b.first_layer = 2;      // after the last
  CHECK(refused(b));
  b = plain;
  b.width = 16385;        // MIP0_WIDTH is 14 bits
  CHECK(refused(b));
  b = plain;
  b.width = 0;
  CHECK(refused(b));
  b = plain;
  b.levels = 17;
  CHECK(refused(b));
  b = plain;
  b.format = 32;
  CHECK(refused(b));
  b = plain;
  b.color_sw_mode = 13;
  CHECK(refused(b));
  b = plain;
  b.fragments_log2 = 1;   // more fragments than samples
  CHECK(refused(b));
  b = plain;
  b.dcc = true;
  b.dcc_address = 0x80;
  CHECK(refused(b));
  b = plain;
  b.dcc_alignment = 768;
  CHECK(refused(b));
  b = plain;
  b.dcc_max_compressed_block = 3;
  CHECK(refused(b));
  b = plain;
  b.tile_swizzle = 0x100;
  CHECK(refused(b));
  b = plain;
  b.resource_type = 4;
  CHECK(refused(b));
}

void test_depth_target() {
  using namespace hardware::amd_navi1x::st;
  DepthTargetSetup d;
  d.address = 0x0000020000100000ull;
  d.stencil = true;
  d.stencil_address = 0x0000020000300000ull;
  d.first_layer = 0x900;          // 2304: low 11 bits 0x100, high 1
  d.last_layer = 0x1FFF;
  d.mip_level = 0;
  d.stencil_read_only = true;
  d.z_format = en::ZFormat::kZ32Float;
  d.samples_log2 = 2;
  d.sw_mode = swizzle::k64kbZX;
  d.stencil_sw_mode = swizzle::k64kbZX;
  d.width = 2560;
  d.height = 1440;
  d.htile = true;
  d.allow_expclear = true;
  d.pipes_log2 = 4;
  d.htile_address = 0x0000020000400000ull;
  DepthTargetRegisters r;
  CHECK(depth_target_registers(d, &r));
  CHECK(r.count == 15);
  CHECK(*r.find(kDbDepthView) == (0x100u | 1u << 11 | 0x7FFu << 13 | 3u << 30 | 1u << 25));
  // FORMAT 3, NUM_SAMPLES 2, SW_MODE 24, MAXMIP 0, DECOMPRESS_ON_N_ZPLANES 2 (4-sample depth-stencil), ALLOW_EXPCLEAR, TILE_SURFACE_ENABLE.
  CHECK(*r.find(kDbZInfo) == (3u | 2u << 2 | 24u << 4 | 2u << 23 | 1u << 27 | 1u << 29));
  CHECK(*r.find(kDbStencilInfo) == (1u | 24u << 4 | 1u << 27));
  CHECK(*r.find(kDbDepthSizeXy) == (2559u | 1439u << 16));
  CHECK(*r.find(kDbZReadBase) == 0x00001000u && *r.find(kDbZWriteBase) == 0x00001000u);
  CHECK(*r.find(kDbZReadBaseHi) == 0x02 && *r.find(kDbZWriteBaseHi) == 0x02);
  CHECK(*r.find(kDbStencilReadBase) == 0x00003000u && *r.find(kDbStencilWriteBase) == 0x00003000u && *r.find(kDbStencilWriteBaseHi) == 2);
  CHECK(*r.find(kDbHtileDataBase) == 0x00004000u && *r.find(kDbHtileDataBaseHi) == 2);
  CHECK(*r.find(kDbHtileSurface) == (1u << 1 | 1u << 18));
  // HTILE without stencil: TILE_STENCIL_DISABLE; 2 samples: no Z-plane rule.
  d.htile_stencil = false;
  d.samples_log2 = 1;
  CHECK(depth_target_registers(d, &r));
  CHECK(*r.find(kDbStencilInfo) == (1u | 24u << 4 | 1u << 27 | 1u << 29) && (*r.find(kDbZInfo) >> 23 & 0xF) == 0);
  // No HTILE, no stencil, mipmapped 16-bit depth.
  DepthTargetSetup p;
  p.address = 0x200000;
  p.z_format = en::ZFormat::kZ16;
  p.sw_mode = swizzle::k64kbZX;
  p.levels = 5;
  p.width = 64;
  p.height = 32;
  CHECK(depth_target_registers(p, &r));
  CHECK(*r.find(kDbZInfo) == (1u | 24u << 4 | 4u << 16) && *r.find(kDbStencilInfo) == 0 && *r.find(kDbHtileSurface) == 0);
  CHECK(*r.find(kDbStencilReadBase) == 0 && *r.find(kDbHtileDataBase) == 0);
  // Refusals: HTILE with stencil and mipmaps (section 16), an unaligned HTILE, layers above 13 bits, an unaligned surface.
  DepthTargetSetup b = d;
  b.levels = 2;
  CHECK(!depth_target_registers(b, &r));
  b = d;
  b.htile_address += 0x4000;   // 16 KiB: below the 32 KiB alignment with 16 pipes
  CHECK(!depth_target_registers(b, &r));
  b = d;
  b.last_layer = 0x2000;
  CHECK(!depth_target_registers(b, &r));
  b = d;
  b.address += 0x80;
  CHECK(!depth_target_registers(b, &r));
  b = d;
  b.width = 16385;
  CHECK(!depth_target_registers(b, &r));
  b = d;
  b.mip_level = 16;
  CHECK(!depth_target_registers(b, &r));
}

MetaBlock meta(MetaBlockInput in) {
  MetaBlock b{};
  if (!meta_block(in, &b)) b.size_log2 = 999;
  return b;
}

void test_meta() {
  MetaBlockInput in;
  // DCC, 64 KiB R_X, 32 bpp, 16 pipes: overlap 0, M = max(10, 12) = 12; bits 12 + 8 - 2 = 18: 512 x 512.
  in.pipes_log2 = 4;
  in.max_frags_log2 = 3;
  MetaBlock b = meta(in);
  CHECK(b.size_log2 == 12 && b.width == 512 && b.height == 512 && b.depth == 1);
  in.pipes_log2 = 2;   // fewer than 16 pipes: M = max(8 + p, 12)
  b = meta(in);
  CHECK(b.size_log2 == 12 && b.width == 512);
  in.pipes_log2 = 6;
  b = meta(in);
  CHECK(b.size_log2 == 14 && b.width == 1024 && b.height == 1024);
  // 128 pipes, 16-byte elements: overlap 7 - 4 = 3, M = 16; at 8 samples the overlap drops to 2, M = max(15, 15).
  in.pipes_log2 = 7;
  in.element_log2 = 4;
  in.samples_log2 = 2;
  b = meta(in);
  CHECK(b.size_log2 == 16 && b.width == 512 && b.height == 512);   // bits 16 + 8 - 4 - 2
  in.samples_log2 = 3;
  b = meta(in);
  CHECK(b.size_log2 == 15 && b.width == 256 && b.height == 256);   // bits 15 + 8 - 4 - 3
  // Not pipe-aligned: min(data block, 12); the 256-byte R mode gives 8: bits 8 + 8 - 2 = 14, 128 x 128.
  in = MetaBlockInput{};
  in.pipe_aligned = false;
  in.pipes_log2 = 4;
  b = meta(in);
  CHECK(b.size_log2 == 12);
  in.sw_mode = swizzle::k256bR;
  b = meta(in);
  CHECK(b.size_log2 == 8 && b.width == 128 && b.height == 128);
  // Pipe-aligned S/D: min(max(8 + p, 12), data block).
  in = MetaBlockInput{};
  in.sw_mode = swizzle::k64kbSX;
  in.pipes_log2 = 5;
  CHECK(meta(in).size_log2 == 13);
  in.sw_mode = swizzle::k4kbSX;
  CHECK(meta(in).size_log2 == 12);
  in.sw_mode = swizzle::k64kbDX;
  in.pipes_log2 = 2;
  CHECK(meta(in).size_log2 == 12);
  // HTILE, 64 KiB Z_X, 32-bit depth, 16 pipes: M = max(12, 11 + 4) = 15; bits 15 + 8 - 2 - 0 - 2 = 19: 1024 x 512; alignment 32 KiB.
  in = MetaBlockInput{};
  in.kind = MetaKind::kDepthStencil;
  in.sw_mode = swizzle::k64kbZX;
  in.pipes_log2 = 4;
  b = meta(in);
  CHECK(b.size_log2 == 15 && b.width == 1024 && b.height == 512);
  CHECK(*htile_alignment(in) == 32768);
  // 64 pipes, 4 samples: M = 17, bits 17 + 10 - 2 - 2 - 2 = 21: 2048 x 1024; alignment max(128 KiB, 128 KiB).
  in.pipes_log2 = 6;
  in.samples_log2 = 2;
  b = meta(in);
  CHECK(b.size_log2 == 17 && b.width == 2048 && b.height == 1024 && *htile_alignment(in) == 131072);
  // 1 pipe: M = max(12, 11) = 12; the HTILE floor 1 << 11 is below it.
  in.pipes_log2 = 0;
  in.samples_log2 = 0;
  b = meta(in);
  CHECK(b.size_log2 == 12 && *htile_alignment(in) == 4096);
  // CMASK over an FMASK of 4 samples (8-bit elements), 32 pipes, 4 fragments: M = 13, bits 13 + 8 - 0 - 2 + 1 = 20: 1024 x 1024.
  in = MetaBlockInput{};
  in.kind = MetaKind::kFmask;
  in.element_log2 = 0;
  in.samples_log2 = 2;
  in.max_frags_log2 = 2;
  in.pipes_log2 = 5;
  b = meta(in);
  CHECK(b.size_log2 == 13 && b.width == 1024 && b.height == 1024);
  // Thick: S modes have no overlap: M = max(10, 12, 12) = 12, bits 18 in thirds: 64 x 64 x 64.
  in = MetaBlockInput{};
  in.thick = true;
  in.sw_mode = swizzle::k64kbSX;
  in.pipes_log2 = 4;
  b = meta(in);
  CHECK(b.size_log2 == 12 && b.width == 64 && b.height == 64 && b.depth == 64);
  // Thick R_X with 64 pipes: overlap3d 6 - 2 = 4, M = 16, bits 22: 256 x 128 x 128.
  in.sw_mode = swizzle::k64kbRX;
  in.pipes_log2 = 6;
  b = meta(in);
  CHECK(b.size_log2 == 16 && b.width == 256 && b.height == 128 && b.depth == 128);
  in.pipe_aligned = false;
  CHECK(meta(in).size_log2 == 12);
  // Refusals.
  in = MetaBlockInput{};
  in.sw_mode = swizzle::kLinear;
  CHECK(meta(in).size_log2 == 999);
  in.sw_mode = 14;
  CHECK(meta(in).size_log2 == 999);
  in = MetaBlockInput{};
  in.element_log2 = 5;
  CHECK(meta(in).size_log2 == 999);
  in = MetaBlockInput{};
  in.thick = true;
  in.samples_log2 = 1;
  CHECK(meta(in).size_log2 == 999);
  in = MetaBlockInput{};
  in.pipes_log2 = 8;
  CHECK(meta(in).size_log2 == 999 && !htile_alignment(in));
}

void test_modifiers() {
  Modifier m;
  m.tile_version = tile_version::kGfx10;
  m.tile = swizzle::k64kbRX;
  m.dcc = m.dcc_pipe_align = m.dcc_independent_128b = m.dcc_constant_encode = true;
  m.dcc_max_compressed_block = 1;
  m.pipe_xor_bits = 4;
  CHECK(*encode_modifier(m) == 0x020000000096BB02ull);
  Optional<Modifier> d = decode_modifier(0x020000000096BB02ull);
  CHECK(d && d->tile_version == 2 && d->tile == 27 && d->dcc && d->dcc_pipe_align && d->dcc_independent_128b && !d->dcc_independent_64b &&
        d->dcc_constant_encode && d->dcc_max_compressed_block == 1 && d->pipe_xor_bits == 4 && !d->dcc_retile);
  // Every field at its position.
  Modifier all;
  all.tile_version = 0xFF;
  all.tile = 31;
  all.dcc = all.dcc_retile = all.dcc_pipe_align = all.dcc_independent_64b = all.dcc_independent_128b = all.dcc_constant_encode = true;
  all.dcc_max_compressed_block = 2;
  all.pipe_xor_bits = all.bank_xor_bits = all.packers = all.rb = all.pipe = 7;
  CHECK(*encode_modifier(all) == (0x0200000000000000ull | 0xFF | 31u << 8 | 0x1Fu << 13 | 2u << 18 | 1u << 20 | 7u << 21 | 7u << 24 |
                                  7u << 27 | 7ull << 30 | 7ull << 33));
  all.pipe_xor_bits = 8;
  CHECK(!encode_modifier(all));
  all.pipe_xor_bits = 7;
  all.dcc_max_compressed_block = 3;
  CHECK(!encode_modifier(all));
  all.dcc_max_compressed_block = 2;
  all.tile = 32;
  CHECK(!encode_modifier(all));
  CHECK(!decode_modifier(0x0100000000000001ull));            // another vendor
  CHECK(!decode_modifier(0x0200001000000002ull));            // reserved bit 36
  CHECK(pipe_xor_bits(4, 16) == 4 && pipe_xor_bits(5, 12) == 4 && pipe_xor_bits(2, 12) == 2 && pipe_xor_bits(3, 8) == 0);
  // Validity.
  CHECK(modifier_supported(0x020000000096BB02ull, 4));
  CHECK(!modifier_supported(0x020000000096BB02ull, 3));      // wrong PIPE_XOR_BITS for 8 pipes
  CHECK(modifier_supported(kModifierLinear, 4));
  auto mod = [](uint32_t ver, uint32_t tile, uint32_t pxor) {
    Modifier x;
    x.tile_version = ver;
    x.tile = tile;
    x.pipe_xor_bits = pxor;
    return *encode_modifier(x);
  };
  CHECK(modifier_supported(mod(1, 9, 0), 4) && modifier_supported(mod(1, 10, 0), 4) && modifier_supported(mod(1, 5, 0), 4) &&
        modifier_supported(mod(1, 6, 0), 4));
  CHECK(!modifier_supported(mod(2, 9, 0), 4));               // non-XOR modes are version 1
  CHECK(!modifier_supported(mod(1, 9, 1), 4));
  CHECK(!modifier_supported(mod(1, 11, 0), 4) && !modifier_supported(mod(1, 1, 0), 4) && !modifier_supported(mod(1, 8, 0), 4));
  CHECK(modifier_supported(mod(2, 27, 4), 4) && modifier_supported(mod(2, 25, 4), 4) && modifier_supported(mod(2, 22, 4), 4) &&
        modifier_supported(mod(2, 21, 4), 4) && modifier_supported(mod(2, 26, 4), 4));
  CHECK(modifier_supported(mod(2, 22, 4), 6) && !modifier_supported(mod(2, 22, 6), 6));   // 4 KiB: at most 4 XOR bits
  CHECK(!modifier_supported(mod(1, 27, 0), 4) && !modifier_supported(mod(2, 24, 4), 4) && !modifier_supported(mod(2, 20, 4), 4));
  CHECK(modifier_supported(mod(1, 17, 0), 4) && modifier_supported(mod(2, 18, 0), 4) && !modifier_supported(mod(1, 16, 0), 4));
  CHECK(!modifier_supported(mod(3, 27, 4), 4));              // RB+ version
  Modifier bad = *decode_modifier(mod(2, 25, 4));
  bad.dcc = true;                                            // DCC only with 64 KiB R_X
  CHECK(!modifier_supported(*encode_modifier(bad), 4));
  bad = *decode_modifier(mod(2, 27, 4));
  bad.bank_xor_bits = 1;
  CHECK(!modifier_supported(*encode_modifier(bad), 4));
  bad = *decode_modifier(mod(2, 27, 4));
  bad.dcc_independent_64b = true;                            // a DCC field without DCC
  CHECK(!modifier_supported(*encode_modifier(bad), 4));
  // Mesa's list for a 32-bit format with 16 pipes: DCC R_X, R_X, 4 KiB D_X, 64 KiB S v1, linear (no 64 KiB D at 32 bpp).
  FormatTraits f32;
  ModifierList ml = mesa_modifiers(f32, 4, true);
  CHECK(ml.count == 5 && ml.values[0] == 0x020000000096BB02ull && ml.values[1] == mod(2, 27, 4) && ml.values[2] == mod(2, 22, 4) &&
        ml.values[3] == mod(1, 9, 0) && ml.values[4] == kModifierLinear);
  for (uint32_t i = 0; i < ml.count; ++i) CHECK(modifier_supported(ml.values[i], 4));
  FormatTraits f64;
  f64.bits_per_pixel = 64;
  ml = mesa_modifiers(f64, 4, false);   // no graphics: no DCC; 64 bpp: 64 KiB D v1 too
  CHECK(ml.count == 5 && ml.values[0] == mod(2, 27, 4) && ml.values[2] == mod(1, 10, 0) && ml.values[3] == mod(1, 9, 0));
  FormatTraits multi = f32;
  multi.single_plane = false;
  CHECK(mesa_modifiers(multi, 4, true).values[0] == mod(2, 27, 4));
  FormatTraits bc;
  bc.compressed = true;
  CHECK(mesa_modifiers(bc, 4, true).count == 1 && mesa_modifiers(bc, 4, true).values[0] == kModifierLinear);
  FormatTraits ds;
  ds.depth_stencil = true;
  CHECK(mesa_modifiers(ds, 4, true).count == 1);
  FormatTraits wide;
  wide.bits_per_pixel = 128;
  CHECK(mesa_modifiers(wide, 4, true).count == 1 && display_modifiers(wide, 4).count == 1);
  // The display list for 16 pipes: DCC 64 B (0x913B02 | vendor), with DCC_RETILE, R_X, S_X, (D v1 at 64 bpp), S v1, linear.
  ModifierList dl = display_modifiers(f32, 4);
  CHECK(dl.count == 6 && dl.values[0] == 0x0200000000913B02ull && dl.values[1] == 0x0200000000917B02ull && dl.values[2] == mod(2, 27, 4) &&
        dl.values[3] == mod(2, 25, 4) && dl.values[4] == mod(1, 9, 0) && dl.values[5] == kModifierLinear);
  for (uint32_t i = 0; i < dl.count; ++i) CHECK(modifier_supported(dl.values[i], 4));
  dl = display_modifiers(f64, 4);
  CHECK(dl.count == 7 && dl.values[4] == mod(1, 10, 0));
  // Sharing with the display: Mesa's DCC entry (128 B) is not offered by the display; R_X, S v1 and linear are in both.
  ml = mesa_modifiers(f32, 4, true);
  dl = display_modifiers(f32, 4);
  CHECK(!dl.contains(ml.values[0]) && dl.contains(ml.values[1]) && !dl.contains(ml.values[2]) && dl.contains(ml.values[3]) &&
        dl.contains(ml.values[4]));
}

}  // namespace

int main() {
  test_swizzle();
  test_color_register();
  test_color_target();
  test_depth_target();
  test_meta();
  test_modifiers();
  if (g_failed) {
    printf("AmdNavi1xSurfaceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xSurfaceTest: all passed\n");
  return 0;
}
