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

// Host test of the surface layout and tiled addressing of docs/Hardware/AMD/SouthernSeaIslands.md sections 9.8 to 9.10.
//
// Three kinds of checks:
//   - values worked out here by hand from the rules of the document (field decodes, tile parameters, adjustments, alignments, element
//     addresses of small surfaces, metadata sizes, FMASK formats, PRT shapes and indices);
//   - the "increase the pitch until" rules of 9.8, compared with a literal loop written here for many sizes, element sizes and sample counts;
//   - every tile-mode entry of every chip table (and synthetic entries for the 3D, PRT and xthick modes) laid out over two macro tiles and
//     every element addressed: the addresses must be distinct, aligned to the element and inside the level, so the layout and the address
//     function agree with each other (a bijection). The metadata addresses are checked the same way.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSurface.hpp"

using namespace hardware::amd_si;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t ramcfg(uint32_t columns) { return columns << 6; }  // rows of 1, 2, 4 KiB
constexpr uint32_t kRow2K = 2048;

// A GFX6 tile-mode word from the field table of 9.8 (codes, not values).
constexpr uint32_t gfx6_word(uint32_t micro, uint32_t mode, uint32_t pipe, uint32_t split, uint32_t bw, uint32_t bh, uint32_t aspect,
                             uint32_t banks) {
  return micro | mode << 2 | pipe << 6 | split << 11 | bw << 14 | bh << 16 | aspect << 18 | banks << 20;
}

AmdSiSurfaceLayout chip_layout(Chip chip, uint32_t columns = 1) {
  const ChipInfo& info = chip_info(chip);
  const TileModes tiles = resolve_tile_modes(tile_mode_table(chip), ramcfg(columns));
  const uint32_t row = 64u << row_tile_split_code(ramcfg(columns));
  return AmdSiSurfaceLayout(info.generation, tiles, row, info.geometry.tile_pipes);
}

AmdSiSurfaceLayout synthetic_gfx6(const uint32_t* words, uint32_t count, uint32_t row = kRow2K, uint32_t chip_pipes = 4) {
  TileModes tiles;
  for (uint32_t i = 0; i < count && i < kTileModeCount; ++i) tiles.modes[i] = words[i];
  return AmdSiSurfaceLayout(Generation::Gfx6, tiles, row, chip_pipes);
}

SurfaceDesc surface(uint32_t w, uint32_t h, uint32_t bits, uint32_t index, uint32_t samples = 1) {
  SurfaceDesc d;
  d.width = w;
  d.height = h;
  d.bits_per_element = bits;
  d.tile_index = index;
  d.samples = samples;
  return d;
}

void test_field_decode() {
  // Cape Verde index 0 (companion 1.1): 2D thin1, depth, P4_8x16, 64B, bank width 1, height 4, aspect 4, 16 banks.
  const TileModeFields f = decode_tile_mode(tile_mode_table(Chip::CapeVerde).modes[0]);
  CHECK_EQ(f.micro_tile_mode, 2);
  CHECK_EQ(f.array_mode, 4);
  CHECK_EQ(f.pipe_config, 4);
  CHECK_EQ(f.tile_split, 0);
  CHECK_EQ(f.bank_width, 0);
  CHECK_EQ(f.bank_height, 2);
  CHECK_EQ(f.macro_tile_aspect, 2);
  CHECK_EQ(f.num_banks, 3);
  // GFX7 fields: MICRO_TILE_MODE_NEW 24:22, SAMPLE_SPLIT 26:25.
  const TileModeFields g = decode_tile_mode((4u << 22) | (3u << 25) | (13u << 2) | (17u << 6) | (5u << 11));
  CHECK_EQ(g.micro_tile_mode_new, 4);
  CHECK_EQ(g.sample_split, 3);
  CHECK_EQ(g.array_mode, 13);
  CHECK_EQ(g.pipe_config, 17);
  CHECK_EQ(g.tile_split, 5);
  const MacroTileFields m = decode_macro_tile_mode(0xE4);  // bw 0, bh 1, aspect 2, banks 3
  CHECK_EQ(m.bank_width, 0);
  CHECK_EQ(m.bank_height, 1);
  CHECK_EQ(m.macro_tile_aspect, 2);
  CHECK_EQ(m.num_banks, 3);
  // GB_ADDR_CONFIG.
  const AddrConfig a = decode_addr_config(0x3 | (1u << 4) | (2u << 8) | (1u << 12) | (4u << 16) | (1u << 20) | (2u << 24) | (2u << 28) |
                                          (1u << 30));
  CHECK_EQ(a.pipes, 8);
  CHECK_EQ(a.pipe_interleave_bytes, 512);
  CHECK_EQ(a.bank_interleave, 2);
  CHECK_EQ(a.shader_engines_code, 1);
  CHECK_EQ(a.shader_engine_tile_size, 4);
  CHECK_EQ(a.gpus, 1);
  CHECK_EQ(a.multi_gpu_tile_size, 2);
  CHECK_EQ(a.row_size, 2);
  CHECK(a.num_lower_pipes);
  // Array-mode classes and pipe counts.
  CHECK_EQ(array_mode_thickness(ArrayMode::Tiled1DThick), 4);
  CHECK_EQ(array_mode_thickness(ArrayMode::Tiled3DXThick), 8);
  CHECK_EQ(array_mode_thickness(ArrayMode::Prt3DTiledThin1), 1);
  CHECK(array_mode_is_macro(ArrayMode::PrtTiledThin1));
  CHECK(!array_mode_is_macro(ArrayMode::Tiled1DThick));
  CHECK(array_mode_is_3d(ArrayMode::Prt3DTiledThin1) && !array_mode_is_3d(ArrayMode::Prt2DTiledThick));
  CHECK(array_mode_is_prt(ArrayMode::Prt2DTiledThick) && !array_mode_is_prt(ArrayMode::Tiled3DThin1));
  CHECK_EQ(*pipe_config_pipes(0), 2);
  CHECK_EQ(*pipe_config_pipes(7), 4);
  CHECK_EQ(*pipe_config_pipes(14), 8);
  CHECK_EQ(*pipe_config_pipes(17), 16);
  CHECK(!pipe_config_pipes(1));
  CHECK(!pipe_config_pipes(15));
  CHECK(!pipe_config_pipes(18));
}

void test_tile_info() {
  const AmdSiSurfaceLayout verde = chip_layout(Chip::CapeVerde);
  // Index 14: 2D thin, thin, P4_8x16, 256B, bank width 1, height 4, aspect 2, 16 banks.
  TileQuery q;
  q.index = 14;
  Optional<TileInfo> t = verde.tile_info(q);
  CHECK(t.has_value());
  CHECK(t->array_mode == ArrayMode::Tiled2DThin1);
  CHECK(t->micro == MicroTileType::Thin);
  CHECK_EQ(t->pipes, 4);
  CHECK_EQ(t->banks, 16);
  CHECK_EQ(t->bank_width, 1);
  CHECK_EQ(t->bank_height, 4);
  CHECK_EQ(t->macro_aspect, 2);
  CHECK_EQ(t->tile_split_bytes, 256);
  // ROW entry 17 with 2 KiB rows: tile split 2048.
  q.index = 17;
  CHECK_EQ(verde.tile_info(q)->tile_split_bytes, 2048);
  CHECK_EQ(chip_layout(Chip::CapeVerde, 0).tile_info(q)->tile_split_bytes, 1024);
  // Linear general pseudo-index.
  q.index = kLinearGeneralIndex;
  t = verde.tile_info(q);
  CHECK(t->array_mode == ArrayMode::LinearGeneral && t->banks == 2 && t->pipes == 2 && t->tile_split_bytes == 64);
  // Refusals.
  q.index = 32;
  CHECK(!verde.tile_info(q));
  q.index = 14;
  q.bits_per_element = 24;
  CHECK(!verde.tile_info(q));
  q.bits_per_element = 32;
  q.samples = 3;
  CHECK(!verde.tile_info(q));

  // GFX7 Bonaire index 14: 2D thin, sample split 2. 32 bits: tile split = min(2048, max(256, 2 * 8 * 32 = 512)) = 512, tile bytes =
  // min(512, 256) = 256 -> macro index 2 (bank width 1, height 1, aspect 2, 16 banks).
  const AmdSiSurfaceLayout bonaire = chip_layout(Chip::Bonaire);
  q = TileQuery{};
  q.index = 14;
  t = bonaire.tile_info(q);
  CHECK(t.has_value());
  CHECK_EQ(t->tile_split_bytes, 512);
  CHECK_EQ(t->macro_index, 2);
  CHECK_EQ(t->pipes, 4);
  CHECK_EQ(t->banks, 16);
  CHECK_EQ(t->bank_width, 1);
  CHECK_EQ(t->bank_height, 1);
  CHECK_EQ(t->macro_aspect, 2);
  // 8 bits: tile split max(256, 128) = 256, tile bytes 64 -> macro 0 (1, 4, 4, 16).
  q.bits_per_element = 8;
  t = bonaire.tile_info(q);
  CHECK_EQ(t->tile_split_bytes, 256);
  CHECK_EQ(t->macro_index, 0);
  CHECK_EQ(t->bank_height, 4);
  CHECK_EQ(t->macro_aspect, 4);
  // 128 bits, 4 samples: split = min(2048, 2 * 8 * 128 = 2048), tile bytes min(2048, 4096) = 2048 -> macro 5 (1, 1, 2, 8).
  q.bits_per_element = 128;
  q.samples = 4;
  t = bonaire.tile_info(q);
  CHECK_EQ(t->tile_split_bytes, 2048);
  CHECK_EQ(t->macro_index, 5);
  CHECK_EQ(t->banks, 8);
  // PRT adds 8: macro 13 (1, 1, 2, 8).
  q.prt = true;
  t = bonaire.tile_info(q);
  CHECK_EQ(t->macro_index, 13);
  CHECK_EQ(t->banks, 8);
  // Depth entry 2: TILE_SPLIT 256B whatever the element size; 32 bits 4 samples: tile bytes min(256, 1024) = 256 -> macro 2.
  q = TileQuery{};
  q.index = 2;
  q.samples = 4;
  t = bonaire.tile_info(q);
  CHECK(t->micro == MicroTileType::Depth);
  CHECK_EQ(t->tile_split_bytes, 256);
  CHECK_EQ(t->macro_index, 2);
  // FMASK selection value 32: tile bytes min(split, 64 * 32 / 8 = 256) = 256 -> macro 2, without the sample factor.
  q = TileQuery{};
  q.index = 14;
  q.bits_per_element = 4;
  q.samples = 8;
  q.fmask_selection_bits = 32;
  CHECK_EQ(bonaire.tile_info(q)->macro_index, 2);
  // P8_16x16_8x16 (register value 8) is refused for macro-tiled entries (9.9 step 8).
  const uint32_t words[2] = {gfx6_word(1, 4, 8, 2, 0, 1, 0, 2), gfx6_word(1, 2, 8, 0, 0, 0, 0, 0)};
  const AmdSiSurfaceLayout bad = synthetic_gfx6(words, 2);
  q = TileQuery{};
  q.index = 0;
  CHECK(!bad.tile_info(q));
  q.index = 1;  // 1D: the pipe function is not used
  CHECK(bad.tile_info(q).has_value());
}

// The literal rules of 9.8, written as loops.
uint32_t linear_aligned_pitch_loop(uint32_t w, uint32_t h, uint32_t bits, uint32_t samples) {
  const uint32_t align = 512 / bits > 8 ? 512 / bits : 8;
  const uint32_t multiple = 2048 / bits > 64 ? 2048 / bits : 64;
  uint32_t pitch = (w + align - 1) / align * align;
  while ((static_cast<uint64_t>(pitch) * h * samples) % multiple != 0) pitch += align;
  return pitch;
}
uint32_t tiled_1d_pitch_loop(uint32_t w, uint32_t h, uint32_t thickness, uint32_t bits, uint32_t samples, bool stencil) {
  uint32_t pitch = (w + 7) / 8 * 8;
  const uint32_t height = (h + 7) / 8 * 8;
  const auto ok = [&](uint32_t b) { return (static_cast<uint64_t>(pitch) * height * thickness * b * samples / 8) % 256 == 0; };
  while (!ok(bits) || (stencil && !ok(8))) pitch += 8;
  return pitch;
}

void test_linear_and_1d() {
  const AmdSiSurfaceLayout verde = chip_layout(Chip::CapeVerde);
  // Linear aligned (index 8) 100 x 100 32 bits: pitch 104 by the alignment, then 112 so that 112 * 100 is a multiple of 64.
  Optional<SurfaceLayout> s = verde.layout(surface(100, 100, 32, 8));
  CHECK(s.has_value());
  CHECK_EQ(s->levels[0].pitch, 112);
  CHECK_EQ(s->levels[0].height, 100);
  CHECK_EQ(s->levels[0].base_alignment, 256);
  CHECK_EQ(s->levels[0].size, 112 * 100 * 4);
  // Linear general: no alignment beyond the element.
  s = verde.layout(surface(100, 7, 64, kLinearGeneralIndex));
  CHECK_EQ(s->levels[0].pitch, 100);
  CHECK_EQ(s->levels[0].height, 7);
  CHECK_EQ(s->levels[0].base_alignment, 8);
  CHECK_EQ(s->total_bytes, 100 * 7 * 8);
  const uint32_t bits_list[] = {8, 16, 32, 64, 128};
  const uint32_t sample_list[] = {1, 2, 4, 8};
  for (uint32_t bits : bits_list) {
    for (uint32_t samples : sample_list) {
      for (uint32_t w = 1; w < 300; w += 37) {
        for (uint32_t h = 1; h < 200; h += 23) {
          s = verde.layout(surface(w, h, bits, 8, samples));
          CHECK(s.has_value() && s->levels[0].pitch == linear_aligned_pitch_loop(w, h, bits, samples));
          // Index 13: 1D thin; index 18: 1D thick (4 slices).
          s = verde.layout(surface(w, h, bits, 13, samples));
          CHECK(s.has_value() && s->levels[0].pitch == tiled_1d_pitch_loop(w, h, 1, bits, samples, false));
          CHECK(s->levels[0].height == (h + 7) / 8 * 8 && s->levels[0].base_alignment == 256);
          SurfaceDesc d = surface(w, h, bits, 18, samples);
          d.array_layers = 6;
          s = verde.layout(d);
          CHECK(s.has_value() && s->levels[0].pitch == tiled_1d_pitch_loop(w, h, 4, bits, samples, false));
          CHECK(s->levels[0].slices == 8);
          // Depth with stencil on the 1D depth entry 4.
          d = surface(w, h, bits, 4, samples);
          d.is_depth = true;
          d.has_stencil = true;
          s = verde.layout(d);
          CHECK(s.has_value() && s->levels[0].pitch == tiled_1d_pitch_loop(w, h, 1, bits, samples, true));
        }
      }
    }
  }
  // 96-bit elements: three 32-bit elements, linear aligned only. 10 x 4: 30 units, pitch alignment 16 -> 32; 32 * 4 is a multiple of 64.
  s = verde.layout(surface(10, 4, 96, 8));
  CHECK(s.has_value());
  CHECK_EQ(s->bits_per_element, 32);
  CHECK_EQ(s->width_multiplier, 3);
  CHECK_EQ(s->levels[0].pitch, 32);
  CHECK(!verde.layout(surface(10, 4, 96, 13)));
  CHECK(!verde.layout(surface(10, 4, 96, kLinearGeneralIndex)));
  // Two levels: level 1 is 5 * 3 = 15 units padded to 16 (a power of two in 32-bit units).
  SurfaceDesc d = surface(10, 4, 96, 8);
  d.levels = 2;
  s = verde.layout(d);
  CHECK_EQ(s->levels[1].width, 16);
}

void test_2d_layout() {
  const AmdSiSurfaceLayout verde = chip_layout(Chip::CapeVerde);
  // Index 14, 32 bits: tile bytes min(256, 256) = 256; bank height stays 4 (minimum 1); aspect stays 2 (minimum 1); 256 * 1 * 4 = 1 KiB fits
  // the 2 KiB row. W = 8 * 1 * 4 * 2 = 64, Hm = 8 * 4 * 16 / 2 = 256; base = 4 * 1 * 16 * 4 * 256 = 64 KiB.
  Optional<SurfaceLayout> s = verde.layout(surface(1920, 1080, 32, 14));
  CHECK(s.has_value());
  const LevelLayout& l = s->levels[0];
  CHECK(l.tile.array_mode == ArrayMode::Tiled2DThin1);
  CHECK_EQ(l.macro_width, 64);
  CHECK_EQ(l.macro_height, 256);
  CHECK_EQ(l.pitch, 1920);
  CHECK_EQ(l.height, 1280);
  CHECK_EQ(l.base_alignment, 65536);
  CHECK_EQ(l.size, 1920ull * 1280 * 4);
  CHECK_EQ(l.tile_bytes, 256);
  // 8 bits: tile bytes 64, bank height minimum 256 / 64 = 4, aspect minimum 256 / (64 * 4) = 1 -> base 4 * 16 * 4 * 64 = 16 KiB.
  s = verde.layout(surface(1920, 1080, 8, 14));
  CHECK_EQ(s->levels[0].base_alignment, 16384);
  CHECK_EQ(s->levels[0].tile.bank_height, 4);

  // Row limit: 2D thin, P4_8x16, 1 KiB split, bank width 2, height 4, aspect 1, 8 banks; 128 bits: tile bytes 1024; 1024 * 2 * 4 = 8 KiB
  // exceeds the 2 KiB row: width 2 -> 1 (4 KiB), then height 4 -> 2 (2 KiB). W = 8 * 1 * 4 * 1 = 32, Hm = 8 * 2 * 8 = 128.
  const uint32_t words[3] = {gfx6_word(1, 4, 4, 4, 1, 2, 0, 2), gfx6_word(2, 4, 4, 4, 1, 2, 0, 2), gfx6_word(1, 4, 0, 6, 0, 0, 0, 0)};
  const AmdSiSurfaceLayout synth = synthetic_gfx6(words, 3);
  s = synth.layout(surface(256, 256, 128, 0));
  CHECK(s.has_value());
  CHECK_EQ(s->levels[0].tile.bank_width, 1);
  CHECK_EQ(s->levels[0].tile.bank_height, 2);
  CHECK_EQ(s->levels[0].macro_width, 32);
  CHECK_EQ(s->levels[0].macro_height, 128);
  CHECK_EQ(s->levels[0].base_alignment, 4ull * 1 * 8 * 2 * 1024);
  // Depth with 64 or more bits skips the bank-height reduction: height stays 4, Hm 256.
  SurfaceDesc depth = surface(256, 256, 128, 1);
  depth.is_depth = true;
  s = synth.layout(depth);
  CHECK_EQ(s->levels[0].tile.bank_width, 1);
  CHECK_EQ(s->levels[0].tile.bank_height, 4);
  CHECK_EQ(s->levels[0].macro_height, 256);
  // Aspect raised for single-sample surfaces: P2, bank width 1, 32 bits: 256 / (256 * 2 * 1) rounds to 1; 8 bits: 256 / (64 * 2) = 2.
  s = synth.layout(surface(64, 64, 8, 2));
  CHECK_EQ(s->levels[0].tile.macro_aspect, 2);
  CHECK_EQ(s->levels[0].tile.bank_height, 4);  // 256 / 64
  // A level smaller than the macro tile degrades to 1D.
  s = verde.layout(surface(32, 1080, 32, 14));
  CHECK(s->levels[0].tile.array_mode == ArrayMode::Tiled1DThin1);
  s = verde.layout(surface(1920, 100, 32, 14));
  CHECK(s->levels[0].tile.array_mode == ArrayMode::Tiled1DThin1);

  // Mip chain: 256 x 256, 9 levels. Level 0 and 1 are 2D (W 64, Hm 256 needs 256 rows: level 1 is 128 high, so 1D); offsets aligned.
  SurfaceDesc mip = surface(256, 256, 32, 14);
  mip.levels = 9;
  s = verde.layout(mip);
  CHECK(s.has_value());
  CHECK_EQ(s->level_count, 9);
  CHECK(s->levels[0].tile.array_mode == ArrayMode::Tiled2DThin1);
  CHECK(s->levels[1].tile.array_mode == ArrayMode::Tiled1DThin1);
  uint64_t end = 0;
  for (uint32_t i = 0; i < 9; ++i) {
    const LevelLayout& lv = s->levels[i];
    CHECK_EQ(lv.offset % lv.base_alignment, 0);
    CHECK(lv.offset >= end);
    end = lv.offset + lv.size;
    CHECK_EQ(lv.width, 256u >> i);
  }
  CHECK_EQ(s->total_bytes, end);
  CHECK_EQ(s->base_alignment, 65536);
  // Power-of-two padding of the levels after the first.
  mip = surface(100, 60, 32, 13);
  mip.levels = 3;
  s = verde.layout(mip);
  CHECK_EQ(s->levels[0].width, 100);
  CHECK_EQ(s->levels[1].width, 64);
  CHECK_EQ(s->levels[1].height_unaligned, 32);
  CHECK_EQ(s->levels[2].width, 32);

  // GFX6 thick degrade by slices: index 20 (2D thick) with 2 slices -> 2D thin; index 19 (2D xthick) with 5 slices -> 2D thick, with 3 -> thin.
  SurfaceDesc thick = surface(512, 512, 32, 20);
  thick.array_layers = 2;
  s = verde.layout(thick);
  CHECK(s->levels[0].tile.array_mode == ArrayMode::Tiled2DThin1);
  thick.tile_index = 19;
  thick.array_layers = 5;
  s = verde.layout(thick);
  CHECK(s->levels[0].tile.array_mode == ArrayMode::Tiled2DThick);
  CHECK_EQ(s->levels[0].slices, 8);
  thick.array_layers = 3;
  s = verde.layout(thick);
  CHECK(s->levels[0].tile.array_mode == ArrayMode::Tiled2DThin1);
  thick.array_layers = 8;
  s = verde.layout(thick);
  CHECK(s->levels[0].tile.array_mode == ArrayMode::Tiled2DXThick);
  // GFX7 keeps the thick mode with fewer slices.
  TileModes gfx7;
  gfx7.has_macro = true;
  gfx7.modes[0] = (7u << 2) | (5u << 6) | (4u << 22);  // 2D thick, P4_16x16, thick micro mode
  for (uint32_t i = 0; i < kMacroTileModeCount; ++i) gfx7.macro[i] = (0u) | (0u << 2) | (0u << 4) | (1u << 6);  // 4 banks
  const AmdSiSurfaceLayout gfx7_layout(Generation::Gfx7, gfx7, kRow2K, 4);
  thick = surface(512, 512, 32, 0);
  thick.array_layers = 2;
  s = gfx7_layout.layout(thick);
  CHECK(s->levels[0].tile.array_mode == ArrayMode::Tiled2DThick);
  CHECK_EQ(s->levels[0].slices, 4);

  // Refusals.
  CHECK(!verde.layout(surface(0, 1, 32, 14)));
  CHECK(!verde.layout(surface(16385, 1, 32, 14)));
  CHECK(!verde.layout(surface(16, 16, 24, 14)));
  CHECK(!verde.layout(surface(16, 16, 32, 14, 3)));
  CHECK(!verde.layout(surface(16, 16, 32, 40)));
  SurfaceDesc bad = surface(16, 16, 32, 14);
  bad.levels = 6;  // 16 x 16 has 5 levels
  CHECK(!verde.layout(bad));
  bad.levels = 5;
  CHECK(verde.layout(bad).has_value());
  bad.levels = 1;
  bad.array_layers = 8192;
  bad.depth = 2;
  CHECK(!verde.layout(bad));
}

void test_micro_index() {
  // Display 8 bits: x0 x1 x2 y1 y0 y2.
  CHECK_EQ(*micro_tile_element_index(MicroTileType::Display, 1, 8, 1, 0, 0), 1);
  CHECK_EQ(*micro_tile_element_index(MicroTileType::Display, 1, 8, 4, 0, 0), 4);
  CHECK_EQ(*micro_tile_element_index(MicroTileType::Display, 1, 8, 0, 1, 0), 16);
  CHECK_EQ(*micro_tile_element_index(MicroTileType::Display, 1, 8, 0, 2, 0), 8);
  CHECK_EQ(*micro_tile_element_index(MicroTileType::Display, 1, 8, 0, 4, 0), 32);
  // Display 128: y0 x0 x1 x2 y1 y2.
  CHECK_EQ(*micro_tile_element_index(MicroTileType::Display, 1, 128, 1, 1, 0), 3);
  // Thin and depth: x0 y0 x1 y1 x2 y2, any size (also below 8 bits).
  CHECK_EQ(*micro_tile_element_index(MicroTileType::Thin, 1, 32, 5, 3, 0), 1 | 2 | 8 | 16);
  CHECK_EQ(*micro_tile_element_index(MicroTileType::Depth, 1, 1, 7, 7, 0), 63);
  // Rotated 32: y0 y1 x0 y2 x1 x2.
  CHECK_EQ(*micro_tile_element_index(MicroTileType::Rotated, 1, 32, 1, 0, 0), 4);
  CHECK_EQ(*micro_tile_element_index(MicroTileType::Rotated, 1, 32, 0, 4, 0), 8);
  // Thick 32: x0 y0 x1 z0 y1 z1; bits 6, 7 = x2, y2; thickness 8 bit 8 = z2.
  CHECK_EQ(*micro_tile_element_index(MicroTileType::Thick, 4, 32, 0, 0, 1), 8);
  CHECK_EQ(*micro_tile_element_index(MicroTileType::Thick, 4, 32, 4, 4, 2), 32 | 64 | 128);
  CHECK_EQ(*micro_tile_element_index(MicroTileType::Thick, 8, 32, 0, 0, 4), 256);
  // Thin micro type with a thick array mode: bits 6, 7 = z0, z1; bit 8 = z2.
  CHECK_EQ(*micro_tile_element_index(MicroTileType::Thin, 4, 32, 0, 0, 3), 64 | 128);
  CHECK_EQ(*micro_tile_element_index(MicroTileType::Thin, 8, 32, 0, 0, 5), 64 | 256);
  // No table: rotated 128, display below 8 bits, thick 4 bits, thick type with thickness 1, bad sizes.
  CHECK(!micro_tile_element_index(MicroTileType::Rotated, 1, 128, 0, 0, 0));
  CHECK(!micro_tile_element_index(MicroTileType::Display, 1, 4, 0, 0, 0));
  CHECK(!micro_tile_element_index(MicroTileType::Thick, 4, 4, 0, 0, 0));
  CHECK(!micro_tile_element_index(MicroTileType::Thick, 1, 32, 0, 0, 0));
  CHECK(!micro_tile_element_index(MicroTileType::Thin, 1, 24, 0, 0, 0));
  CHECK(!micro_tile_element_index(MicroTileType::Thin, 2, 32, 0, 0, 0));
}

void test_pipe_bank() {
  // P2: x3^y3.
  CHECK_EQ(*pipe_from_coord(0, 8, 0), 1);
  CHECK_EQ(*pipe_from_coord(0, 8, 8), 0);
  // P4_8x16: bit 0 x4^y3, bit 1 x3^y4.
  CHECK_EQ(*pipe_from_coord(4, 16, 0), 1);
  CHECK_EQ(*pipe_from_coord(4, 8, 0), 2);
  CHECK_EQ(*pipe_from_coord(4, 0, 24), 3);
  // P16_32x32_16x16: x3^y3^x4, x4^y4, x5^y6, x6^y5 at x = 32 + 64 (x5, x6), y = 0 -> bits 2 and 3.
  CHECK_EQ(*pipe_from_coord(17, 96, 0), 4 | 8);
  CHECK_EQ(*pipe_from_coord(17, 0, 64), 4);  // y6 -> bit 2
  // P8_32x64_32x32 bit 1 x6^y5.
  CHECK_EQ(*pipe_from_coord(14, 64, 0), 2);
  // P8_16x16_8x16 is not supported; unlisted values neither.
  CHECK(!pipe_from_coord(8, 0, 0));
  CHECK(!pipe_from_coord(15, 0, 0));
  // Banks 4, bank width 1, 2 pipes, height 1: tx = x / 8 / 2; x = 16 -> x3 -> bit 0 (x3^y4).
  CHECK_EQ(bank_from_coord(4, 1, 2, 1, 0, 16, 0), 1);
  CHECK_EQ(bank_from_coord(4, 1, 2, 1, 0, 0, 8), 2);  // y3 -> bit 1 (x4^y3)
  // 16 banks: bit 1 is x4^y5^y6: ty = 4 (y5) and 8 (y6) cancel.
  // ty = 12 (y5, y6): bit 0 x3^y6 = 1, bit 1 x4^y5^y6 = 0, bit 2 x5^y4 = 0.
  CHECK_EQ(bank_from_coord(16, 1, 1, 1, 0, 0, 96), 1);
  CHECK_EQ(bank_from_coord(16, 1, 1, 1, 0, 0, 32), 2);  // ty = 4 (y5): bit 1 only
  // P4_32x32 with bank width 1: bit 0 ORed with (bit 0 ^ bit 1 of x / 8 ^ bit 2 of x / 8). x = 16: tx = 0, bit 0 = 0, x / 8 = 2 -> 1.
  CHECK_EQ(bank_from_coord(2, 1, 4, 1, 7, 16, 0), 1);
  CHECK_EQ(bank_from_coord(2, 1, 4, 1, 7, 0, 0), 0);
  CHECK_EQ(bank_from_coord(2, 1, 4, 1, 7, 48, 0), 1);  // x / 8 = 6: tx = 1 gives bit 0 = 1, kept by the OR
  CHECK_EQ(bank_from_coord(2, 2, 4, 1, 7, 16, 0), 0);  // bank width 2: no adjustment
  // Swizzles.
  const Swizzle b = base_swizzle(0x12300, 4, 16);  // base / 256 = 0x123: pipe 3, bank 0x123 >> 2 & 15 = 8
  CHECK_EQ(b.pipe, 3);
  CHECK_EQ(b.bank, 8);
  TileInfo t;
  t.array_mode = ArrayMode::Tiled2DThin1;
  t.pipes = 4;
  t.banks = 16;
  Swizzle s = slice_swizzle(t, {1, 2}, 3);  // bank += 3 * 7 mod 16
  CHECK_EQ(s.pipe, 1);
  CHECK_EQ(s.bank, (2 + 21) % 16);
  t.array_mode = ArrayMode::Tiled3DThin1;
  t.pipes = 8;
  s = slice_swizzle(t, {1, 2}, 5);  // rotation 3: pipe += 15 mod 8, bank += 15 / 8 mod 16
  CHECK_EQ(s.pipe, (1 + 15) % 8);
  CHECK_EQ(s.bank, 3);
}

void test_hand_addresses() {
  // P2, 2D thin1, thin, 4 KiB split, bank width 1, height 1, aspect 1, 2 banks; 32 bits: W = 16, Hm = 16, macro bytes per pipe and bank
  // M = 256 * 2 * 2 / 4 = 256.
  const uint32_t words[1] = {gfx6_word(1, 4, 0, 6, 0, 0, 0, 0)};
  const AmdSiSurfaceLayout synth = synthetic_gfx6(words, 1, kRow2K, 2);
  Optional<SurfaceLayout> s = synth.layout(surface(32, 32, 32, 0));
  CHECK(s.has_value());
  const LevelLayout& l = s->levels[0];
  CHECK(l.tile.array_mode == ArrayMode::Tiled2DThin1);
  CHECK_EQ(l.macro_width, 16);
  CHECK_EQ(l.macro_height, 16);
  CHECK_EQ(l.base_alignment, 1024);
  // (9, 0): element index 1 -> 4 bytes; pipe x3 = 1; bank 0 -> 4 | 1 << 8 = 260.
  CHECK_EQ(*element_bit_address(l, 32, 1, {9, 0, 0, 0}), 260 * 8);
  // (16, 0): second macro tile, total 256; pipe 0; bank tx = 1 -> 1: (256 mod 256) | 1 << 9 | (256 / 256) << 10 = 1536.
  CHECK_EQ(*element_bit_address(l, 32, 1, {16, 0, 0, 0}), 1536 * 8);
  // (0, 8): pipe y3 = 1, bank y3 = 1 -> 256 | 512 = 768.
  CHECK_EQ(*element_bit_address(l, 32, 1, {0, 8, 0, 0}), 768 * 8);
  // (0, 16): macro row 1 (2 macro tiles per row): total 512 -> 2 << 10.
  CHECK_EQ(*element_bit_address(l, 32, 1, {0, 16, 0, 0}), 2048 * 8);
  // Pipe and bank swizzle XOR in.
  CHECK_EQ(*element_bit_address(l, 32, 1, {0, 0, 0, 0}, {1, 1}), (256 + 512) * 8);
  // Outside the level.
  CHECK(!element_bit_address(l, 32, 1, {32, 0, 0, 0}));
  CHECK(!element_bit_address(l, 32, 1, {0, 32, 0, 0}));
  CHECK(!element_bit_address(l, 32, 1, {0, 0, 1, 0}));
  CHECK(!element_bit_address(l, 32, 1, {0, 0, 0, 1}));
  // Linear: ((z + s * slices) * P * H + y * P + x) * bits.
  s = synth.layout(surface(32, 32, 32, kLinearGeneralIndex, 2));
  CHECK_EQ(*element_bit_address(s->levels[0], 32, 2, {3, 2, 0, 1}), (32ull * 32 + 2 * 32 + 3) * 32);
  // 1D thin (Cape Verde 13), 32 bits, 64 x 16: micro tile bytes 256; (9, 8): tile (1, 1) -> (1 * 8 + 1) * 256 + index 1 * 4.
  const AmdSiSurfaceLayout verde = chip_layout(Chip::CapeVerde);
  s = verde.layout(surface(64, 16, 32, 13));
  CHECK_EQ(*element_bit_address(s->levels[0], 32, 1, {9, 8, 0, 0}), ((8 + 1) * 256 + 4) * 8);
  // Depth micro type keeps the samples of a pixel together: 1D depth entry 4, 32 bits, 4 samples: (1, 0) sample 2 = (1 * 32 * 4 + 2 * 32).
  s = verde.layout(surface(64, 16, 32, 4, 4));
  CHECK_EQ(*element_bit_address(s->levels[0], 32, 4, {1, 0, 0, 2}), 1 * 32 * 4 + 2 * 32);
  // Thin micro type stores sample planes: index 13, sample 2 = 2 * 64 * 32 bits after the pixel.
  s = verde.layout(surface(64, 16, 32, 13, 4));
  CHECK_EQ(*element_bit_address(s->levels[0], 32, 4, {1, 0, 0, 2}), 32 + 2 * 64 * 32);
}

// Every element of the level addressed: distinct, element-aligned, inside the level.
bool check_bijection(const LevelLayout& l, uint32_t bits, uint32_t samples, const char* what) {
  const uint64_t slots = l.size * 8 / bits;
  std::vector<uint8_t> used(slots, 0);
  for (uint32_t z = 0; z < l.slices; ++z) {
    for (uint32_t s = 0; s < samples; ++s) {
      for (uint32_t y = 0; y < l.height; ++y) {
        for (uint32_t x = 0; x < l.pitch; ++x) {
          Optional<uint64_t> a = element_bit_address(l, bits, samples, {x, y, z, s});
          if (!a || *a % bits != 0 || *a / bits >= slots || used[*a / bits]) {
            printf("FAILED bijection %s: mode %u pipe %u banks %u bw %u bh %u a %u bits %u samples %u at (%u, %u, %u, %u)\n", what,
                   static_cast<unsigned>(l.tile.array_mode), l.tile.pipe_config, l.tile.banks, l.tile.bank_width, l.tile.bank_height,
                   l.tile.macro_aspect, bits, samples, x, y, z, s);
            ++g_failed;
            return false;
          }
          used[*a / bits] = 1;
        }
      }
    }
  }
  return true;
}

void test_bijection_chip_tables() {
  const Chip chips[] = {Chip::Tahiti, Chip::CapeVerde, Chip::Oland, Chip::Hainan, Chip::Bonaire, Chip::Hawaii, Chip::Kabini};
  uint32_t checked = 0;
  for (Chip chip : chips) {
    const AmdSiSurfaceLayout layout = chip_layout(chip);
    for (uint32_t index = 0; index < kTileModeCount; ++index) {
      const TileModeFields f = decode_tile_mode(resolve_tile_modes(tile_mode_table(chip), ramcfg(1)).modes[index]);
      const ArrayMode mode = static_cast<ArrayMode>(f.array_mode);
      const uint32_t bit_list[] = {8, 32, 128};
      for (uint32_t bits : bit_list) {
        for (uint32_t samples = 1; samples <= 4; samples *= 4) {
          TileQuery q;
          q.index = index;
          q.bits_per_element = bits;
          q.samples = samples;
          Optional<TileInfo> t = layout.tile_info(q);
          if (!t) continue;  // P8_16x16_8x16 entries
          // A large probe gives the macro tile the entry ends up with; the checked surface is two macro tiles across (plus a
          // remainder) and one high, thick modes two slice groups deep.
          SurfaceDesc d = surface(4096, 4096, bits, index, samples);
          d.array_layers = 2 * array_mode_thickness(mode);
          d.is_depth = t->micro == MicroTileType::Depth;
          Optional<SurfaceLayout> probe = layout.layout(d);
          CHECK(probe.has_value());
          if (!probe) continue;
          d.width = array_mode_is_macro(probe->levels[0].tile.array_mode) ? 2 * probe->levels[0].macro_width + 5 : 40;
          d.height = array_mode_is_macro(probe->levels[0].tile.array_mode) ? probe->levels[0].macro_height + 3 : 24;
          probe = layout.layout(d);
          CHECK(probe.has_value());
          if (!probe) continue;
          const LevelLayout& l = probe->levels[0];
          if (!micro_tile_element_index(l.tile.micro, array_mode_thickness(l.tile.array_mode), bits, 0, 0, 0) &&
              !array_mode_is_linear(l.tile.array_mode)) {
            continue;
          }
          if (l.tile.bank_width == 1 && (l.tile.pipe_config == 7 || l.tile.pipe_config == 14) && array_mode_is_macro(l.tile.array_mode)) {
            continue;  // the bank bit-0 rule of 9.9 step 9 (see the status file)
          }
          check_bijection(l, bits, samples, chip_info(chip).name);
          ++checked;
        }
      }
    }
  }
  CHECK(checked > 300);
}

void test_bijection_synthetic() {
  // Modes the chip tables do not use: 3D thin, thick, xthick, PRT 2D / 3D / unrotated, the P16 and P8 pipe configurations with every
  // bank count, tile split with multisampling.
  struct Case {
    uint32_t word;
    uint32_t bits;
    uint32_t samples;
    uint32_t slices;
  };
  const Case cases[] = {
      {gfx6_word(1, 12, 5, 2, 0, 1, 0, 2), 32, 1, 3},   // 3D thin1, P4_16x16, 8 banks
      {gfx6_word(1, 13, 12, 6, 1, 0, 1, 1), 32, 1, 8},  // 3D thick, P8_32x32_16x16
      {gfx6_word(1, 14, 16, 6, 0, 0, 0, 3), 16, 1, 16}, // 3D xthick, P16_32x32_8x16
      {gfx6_word(1, 8, 9, 6, 0, 1, 1, 2), 8, 1, 16},    // 2D xthick, P8_16x32_8x16
      {gfx6_word(1, 7, 10, 6, 0, 0, 0, 1), 64, 1, 8},   // 2D thick, P8_32x32_8x16
      {gfx6_word(1, 5, 6, 2, 0, 2, 0, 3), 32, 1, 1},    // PRT tiled thin1 (unrotated), P4_16x32
      {gfx6_word(1, 6, 11, 2, 0, 1, 0, 2), 32, 2, 1},   // PRT 2D thin1, P8_16x32_16x16, tile split with 2 samples
      {gfx6_word(1, 11, 13, 1, 0, 1, 1, 2), 64, 1, 2},  // PRT 3D thin1, P8_32x32_16x32, tile split
      {gfx6_word(1, 9, 17, 6, 0, 0, 0, 1), 32, 1, 8},   // PRT tiled thick (unrotated), P16_32x32_16x16
      {gfx6_word(1, 10, 4, 6, 0, 0, 0, 3), 16, 1, 4},   // PRT 2D thick, P4_8x16, 16 banks
      {gfx6_word(1, 15, 5, 6, 0, 0, 0, 0), 32, 1, 4},   // PRT 3D thick, P4_16x16, 2 banks
      {gfx6_word(2, 4, 12, 0, 0, 2, 2, 3), 32, 8, 1},   // depth, 64B split, 8 samples: 16 split slices
      {gfx6_word(0, 4, 0, 2, 1, 0, 0, 0), 64, 4, 1},    // display, P2, tile split
      {gfx6_word(3, 4, 4, 3, 1, 1, 1, 1), 16, 1, 2},    // rotated, P4_8x16, bank width 2
  };
  for (const Case& c : cases) {
    const AmdSiSurfaceLayout layout = synthetic_gfx6(&c.word, 1, 4096, 4);
    TileQuery q;
    q.bits_per_element = c.bits;
    q.samples = c.samples;
    Optional<TileInfo> t = layout.tile_info(q);
    CHECK(t.has_value());
    if (!t) continue;
    SurfaceDesc d = surface(4096, 4096, c.bits, 0, c.samples);
    d.array_layers = c.slices;
    d.prt = array_mode_is_prt(t->array_mode);
    d.is_depth = t->micro == MicroTileType::Depth;
    Optional<SurfaceLayout> probe = layout.layout(d);
    CHECK(probe.has_value());
    if (!probe) continue;
    d.width = 2 * probe->levels[0].macro_width + 1;
    d.height = probe->levels[0].macro_height + 1;
    probe = layout.layout(d);
    CHECK(probe.has_value());
    if (!probe) continue;
    CHECK(array_mode_is_macro(probe->levels[0].tile.array_mode));
    check_bijection(probe->levels[0], c.bits, c.samples, "synthetic");
  }
  // With a base swizzle and a slice swizzle the mapping is still a bijection inside the level.
  const uint32_t word = gfx6_word(1, 4, 12, 2, 0, 1, 0, 2);
  const AmdSiSurfaceLayout layout = synthetic_gfx6(&word, 1, 4096, 8);
  Optional<SurfaceLayout> s = layout.layout(surface(300, 70, 32, 0));
  const LevelLayout& l = s->levels[0];
  std::vector<uint8_t> used(l.size / 4, 0);
  bool ok = true;
  for (uint32_t y = 0; y < l.height && ok; ++y) {
    for (uint32_t x = 0; x < l.pitch && ok; ++x) {
      Optional<uint64_t> a = element_bit_address(l, 32, 1, {x, y, 0, 0}, {5, 3});
      ok = a && *a / 32 < used.size() && !used[*a / 32];
      if (ok) used[*a / 32] = 1;
    }
  }
  CHECK(ok);
}

void test_metadata() {
  // HTILE macro tiles from the halving rule: 256 x 256 (2 pipes), 512 x 256 (4), 512 x 512 (8), 1024 x 512 (16).
  const uint32_t configs[4] = {0, 5, 12, 17};
  const uint32_t expected_w[4] = {256, 512, 512, 1024};
  const uint32_t expected_h[4] = {256, 256, 512, 512};
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t word = gfx6_word(2, 4, configs[i], 2, 0, 1, 0, 2);
    const AmdSiSurfaceLayout layout = synthetic_gfx6(&word, 1, kRow2K, 4);
    SurfaceDesc d = surface(1000, 600, 32, 0);
    d.is_depth = true;
    Optional<SurfaceLayout> s = layout.layout(d);
    CHECK(s.has_value());
    Optional<MetadataLayout> h = layout.htile_layout(s->levels[0], 2);
    CHECK(h.has_value());
    CHECK_EQ(h->macro_width, expected_w[i]);
    CHECK_EQ(h->macro_height, expected_h[i]);
    CHECK_EQ(h->pitch % expected_w[i], 0);
    CHECK_EQ(h->height % expected_h[i], 0);
    CHECK_EQ(h->slice_bytes % (2048 * 4), 0);
    CHECK(h->slice_bytes >= static_cast<uint64_t>(h->pitch) * h->height / 16);
    CHECK_EQ(h->base_alignment, 256ull * (2u << i));
    CHECK_EQ(h->size, h->slice_bytes * 2);
  }
  // HTILE 1024 x 1024, 4 pipes (P4_16x16), chip pipes 4: 1024 * 1024 / 16 = 64 KiB per slice (already a multiple of 8 KiB).
  {
    const uint32_t word = gfx6_word(2, 4, 5, 2, 0, 1, 0, 2);
    const AmdSiSurfaceLayout layout = synthetic_gfx6(&word, 1, kRow2K, 4);
    SurfaceDesc d = surface(1024, 1024, 32, 0);
    d.is_depth = true;
    Optional<MetadataLayout> h = layout.htile_layout(layout.layout(d)->levels[0], 1);
    CHECK_EQ(h->slice_bytes, 65536);
  }
  // CMASK, chip pipes 4: cache line 32 x 32 tiles = 256 x 256 pixels; 1024 x 1024: 8 KiB per slice, CMASK_SLICE 63.
  const AmdSiSurfaceLayout verde = chip_layout(Chip::CapeVerde);
  Optional<SurfaceLayout> color = verde.layout(surface(1024, 1024, 32, 14));
  Optional<MetadataLayout> c = verde.cmask_layout(color->levels[0], 1);
  CHECK(c.has_value());
  CHECK_EQ(c->macro_width, 256);
  CHECK_EQ(c->macro_height, 256);
  CHECK_EQ(c->slice_bytes, 8192);
  CHECK_EQ(c->slice_register, 63);
  CHECK_EQ(c->base_alignment, 1024);
  // 1000 x 600: pitch 1024, height 768: 6 KiB per slice.
  color = verde.layout(surface(1000, 600, 32, 13));
  c = verde.cmask_layout(color->levels[0], 3);
  CHECK_EQ(c->pitch, 1024);
  CHECK_EQ(c->height, 768);
  CHECK_EQ(c->slice_bytes, 6144);
  CHECK_EQ(c->size, 3 * 6144);
  // Not for linear surfaces.
  color = verde.layout(surface(1000, 600, 32, 8));
  CHECK(!verde.cmask_layout(color->levels[0], 1));
  CHECK(!verde.htile_layout(color->levels[0], 1));
  CHECK(!verde.cmask_layout(color->levels[0], 0));
  // Linear-layout metadata tile sizes.
  CHECK_EQ(metadata_linear_tile_size(Generation::Gfx6, 14), 64);
  CHECK_EQ(metadata_linear_tile_size(Generation::Gfx6, 10), 32);
  CHECK_EQ(metadata_linear_tile_size(Generation::Gfx7, 10), 64);
  CHECK_EQ(metadata_linear_tile_size(Generation::Gfx7, 7), 64);
  CHECK_EQ(metadata_linear_tile_size(Generation::Gfx7, 5), 32);

  // Metadata element addresses: one slot per 8 x 8 tile (32 bits HTILE, 4 bits CMASK), distinct and inside the metadata, for the pipe
  // configurations whose index bits do not overlap the macro-tile bits (see the status file for the others).
  const uint32_t injective[] = {0, 4, 5, 6, 7, 9, 10, 11, 12, 13, 14, 16, 17};
  for (uint32_t config : injective) {
    const uint32_t word = gfx6_word(2, 4, config, 2, 0, 1, 0, 2);
    const uint32_t chip_pipes = *pipe_config_pipes(config);
    const AmdSiSurfaceLayout layout = synthetic_gfx6(&word, 1, kRow2K, chip_pipes);
    SurfaceDesc d = surface(700, 500, 32, 0);
    d.is_depth = true;
    Optional<SurfaceLayout> s = layout.layout(d);
    const MetadataKind kinds[2] = {MetadataKind::Htile, MetadataKind::Cmask};
    for (MetadataKind kind : kinds) {
      Optional<MetadataLayout> m = kind == MetadataKind::Htile ? layout.htile_layout(s->levels[0], 2) : layout.cmask_layout(s->levels[0], 2);
      CHECK(m.has_value());
      if (!m) continue;
      const uint32_t e = kind == MetadataKind::Htile ? 32 : 4;
      std::vector<uint8_t> used(m->size * 8 / e, 0);
      bool ok = true;
      for (uint32_t slice = 0; slice < 2 && ok; ++slice) {
        for (uint32_t y = 0; y < m->height && ok; y += 8) {
          for (uint32_t x = 0; x < m->pitch && ok; x += 8) {
            Optional<uint64_t> a = metadata_bit_address(kind, *m, x, y, slice);
            ok = a && *a % e == 0 && *a / e < used.size() && !used[*a / e];
            if (!ok) printf("FAILED metadata config %u kind %u at (%u, %u, %u)\n", config, static_cast<unsigned>(kind), x, y, slice);
            if (ok) used[*a / e] = 1;
          }
        }
      }
      CHECK(ok);
      CHECK(!metadata_bit_address(kind, *m, m->pitch, 0, 0));
      CHECK(!metadata_bit_address(kind, *m, 0, 0, 2));
    }
  }
  // A hand value: HTILE P2 (shift 3, index tx1, tx1^ty1, tx1^ty0), pixel (16, 0): tx = 2: index = 1 | 2 | 4 = 7 -> u = 7, o = 224 bits;
  // pipe x3^y3 = 0 -> bit address 224.
  {
    const uint32_t word = gfx6_word(2, 4, 0, 2, 0, 1, 0, 2);
    const AmdSiSurfaceLayout layout = synthetic_gfx6(&word, 1, kRow2K, 2);
    SurfaceDesc d = surface(512, 512, 32, 0);
    d.is_depth = true;
    Optional<MetadataLayout> m = layout.htile_layout(layout.layout(d)->levels[0], 1);
    CHECK_EQ(*metadata_bit_address(MetadataKind::Htile, *m, 16, 0, 0), 224);
    // (8, 0): tx = 1: index 0, pipe 1 -> 2048 bits.
    CHECK_EQ(*metadata_bit_address(MetadataKind::Htile, *m, 8, 0, 0), 2048);
    // (32, 0): second 32-pixel block: u = 1 << 3 = 8 -> 256 bits.
    CHECK_EQ(*metadata_bit_address(MetadataKind::Htile, *m, 32, 0, 0), 256);
  }
}

void test_fmask() {
  // 9.10 step 1, GFX6 table (unresolved, resolved), EQAA.
  struct Row {
    uint32_t samples, fragments;
    bool resolved;
    uint32_t bits, out_samples;
  };
  const Row rows[] = {
      {2, 2, false, 1, 8}, {4, 4, false, 2, 4}, {8, 8, false, 4, 8},
      {2, 2, true, 8, 1}, {4, 4, true, 8, 1}, {8, 8, true, 32, 1},
      {8, 1, false, 1, 8}, {16, 1, false, 1, 16}, {4, 2, false, 2, 4}, {8, 4, false, 4, 8}, {16, 8, false, 4, 16},
      {8, 1, true, 8, 1}, {16, 1, true, 16, 1}, {8, 2, true, 16, 1}, {16, 4, true, 64, 1}, {16, 8, true, 64, 1},
  };
  for (const Row& r : rows) {
    Optional<FmaskFormat> f = fmask_format(r.samples, r.fragments, r.resolved);
    CHECK(f.has_value() && f->bits_per_element == r.bits && f->samples == r.out_samples);
  }
  CHECK(!fmask_format(1, 1, false));
  CHECK(!fmask_format(16, 16, false));
  CHECK(!fmask_format(2, 4, false));
  CHECK(fmask_format(2, 1, false)->bits_per_element == 1 && fmask_format(2, 1, false)->samples == 8);
  CHECK(fmask_format(2, 1, true).has_value());
  CHECK(!fmask_format(8, 8 * 2, false));
  CHECK(!fmask_format(8, 3, false));
  // GFX7 selection value.
  CHECK_EQ(*fmask_gfx7_selection_bits(2, 2), 8);
  CHECK_EQ(*fmask_gfx7_selection_bits(4, 4), 8);
  CHECK_EQ(*fmask_gfx7_selection_bits(8, 8), 32);   // log2 8 = 3 -> 4
  CHECK_EQ(*fmask_gfx7_selection_bits(16, 8), 64);  // 3 + 1 = 4
  CHECK_EQ(*fmask_gfx7_selection_bits(8, 1), 8);
  CHECK_EQ(*fmask_gfx7_selection_bits(16, 4), 64);  // 2 + 1 = 3 becomes 4
  CHECK(!fmask_gfx7_selection_bits(1, 1));
  // GFX6 tile index by FMASK pixel size.
  CHECK_EQ(*gfx6_fmask_tile_index(8), 14);
  CHECK_EQ(*gfx6_fmask_tile_index(64), 17);
  CHECK(!gfx6_fmask_tile_index(128));

  // GFX6 Cape Verde, 4x MSAA 256 x 256: 2 bits x 4 samples = 8 -> index 14; micro tile 64 bytes, bank height 256 / 64 = 4, aspect 2
  // (multisampled: not raised). W 64, Hm 256: pitch 256, height 256, TILE_MAX 1023, bank height code 2.
  const AmdSiSurfaceLayout verde = chip_layout(Chip::CapeVerde);
  Optional<FmaskLayout> f = verde.fmask_layout(surface(256, 256, 32, 14, 4), 4, false);
  CHECK(f.has_value());
  CHECK_EQ(f->tile_index, 14);
  CHECK_EQ(f->format.bits_per_element, 2);
  CHECK_EQ(f->surface.levels[0].pitch, 256);
  CHECK_EQ(f->surface.levels[0].height, 256);
  CHECK_EQ(f->slice_tile_max, 1023);
  CHECK_EQ(f->pitch_tile_max, 31);
  CHECK_EQ(f->bank_height_code, 2);
  CHECK_EQ(f->surface.total_bytes, 256ull * 256 * 2 * 4 / 8);
  CHECK(check_bijection(f->surface.levels[0], 2, 4, "fmask"));
  // 8x MSAA: 4 bits x 8 = 32 -> index 16.
  f = verde.fmask_layout(surface(256, 256, 32, 14, 8), 8, false);
  CHECK_EQ(f->tile_index, 16);
  // GFX7 Bonaire: index 14 and the selection value; 8 samples: selection 32 -> macro index 2.
  const AmdSiSurfaceLayout bonaire = chip_layout(Chip::Bonaire);
  f = bonaire.fmask_layout(surface(256, 256, 32, 14, 8), 8, false);
  CHECK(f.has_value());
  CHECK_EQ(f->tile_index, 14);
  CHECK_EQ(f->surface.levels[0].tile.macro_index, 2);
  CHECK(!verde.fmask_layout(surface(256, 256, 32, 14, 1), 1, false));
}

void test_prt_and_indices() {
  CHECK(prt_tile_shape(8, false, 1, false)->width == 256 && prt_tile_shape(8, false, 1, false)->height == 256);
  CHECK(prt_tile_shape(16, false, 1, false)->width == 256 && prt_tile_shape(16, false, 1, false)->height == 128);
  CHECK(prt_tile_shape(64, false, 1, false)->width == 128 && prt_tile_shape(64, false, 1, false)->height == 64);
  CHECK(prt_tile_shape(128, false, 1, false)->width == 64);
  CHECK(prt_tile_shape(64, true, 1, false)->width == 512 && prt_tile_shape(64, true, 1, false)->height == 256);
  CHECK(prt_tile_shape(128, true, 1, false)->width == 256);
  Optional<PrtShape> p = prt_tile_shape(32, false, 2, false);
  CHECK(p->width == 64 && p->height == 128);
  p = prt_tile_shape(32, false, 4, false);
  CHECK(p->width == 64 && p->height == 64);
  p = prt_tile_shape(32, false, 8, false);
  CHECK(p->width == 32 && p->height == 64);
  p = prt_tile_shape(16, false, 1, true);
  CHECK(p->width == 32768 && p->height == 1);
  CHECK(prt_tile_shape(128, false, 1, true)->width == 4096);
  CHECK(!prt_tile_shape(24, false, 1, false));
  CHECK(!prt_tile_shape(96, false, 1, false));
  CHECK(!prt_tile_shape(4, false, 1, false));
  CHECK(!prt_tile_shape(32, true, 1, false));
  CHECK(!prt_tile_shape(32, false, 3, false));
  CHECK_EQ(*gfx6_prt_tile_index(true, 16), 3);
  CHECK_EQ(*gfx6_prt_tile_index(true, 32), 6);
  CHECK(!gfx6_prt_tile_index(true, 8));
  CHECK_EQ(*gfx6_prt_tile_index(false, 8), 21);
  CHECK_EQ(*gfx6_prt_tile_index(false, 128), 25);
  CHECK(!gfx6_prt_tile_index(false, 96));
  // Mesa's indices.
  CHECK_EQ(default_tile_index(Generation::Gfx6, false, true, 32), 9);
  CHECK_EQ(default_tile_index(Generation::Gfx6, false, false, 32), 13);
  CHECK_EQ(default_tile_index(Generation::Gfx6, true, true, 8), 10);
  CHECK_EQ(default_tile_index(Generation::Gfx6, true, true, 16), 11);
  CHECK_EQ(default_tile_index(Generation::Gfx6, true, true, 32), 12);
  CHECK_EQ(default_tile_index(Generation::Gfx6, true, false, 8), 14);
  CHECK_EQ(default_tile_index(Generation::Gfx6, true, false, 16), 15);
  CHECK_EQ(default_tile_index(Generation::Gfx6, true, false, 32), 16);
  CHECK_EQ(default_tile_index(Generation::Gfx6, true, false, 64), 17);
  CHECK_EQ(default_tile_index(Generation::Gfx7, true, true, 64), 10);
  CHECK_EQ(default_tile_index(Generation::Gfx7, true, false, 8), 14);
  CHECK_EQ(default_tile_index(Generation::Gfx7, false, true, 8), 9);

  // GFX6 PRT level 0: Cape Verde index 21 (2D thin, P4_8x16, 256B, 1, 4, 1, 8 banks), 32 bits: W 32, Hm 256, macro bytes 32 KiB < 64 KiB:
  // pitch alignment and base alignment doubled (64, 64 KiB). PRT surfaces do not degrade.
  const AmdSiSurfaceLayout verde = chip_layout(Chip::CapeVerde);
  SurfaceDesc d = surface(100, 100, 32, 21);
  d.prt = true;
  Optional<SurfaceLayout> s = verde.layout(d);
  CHECK(s.has_value());
  CHECK(s->levels[0].tile.array_mode == ArrayMode::Tiled2DThin1);
  CHECK_EQ(s->levels[0].macro_width, 32);
  CHECK_EQ(s->levels[0].pitch, 128);
  CHECK_EQ(s->levels[0].height, 256);
  CHECK_EQ(s->levels[0].base_alignment, 65536);
  // Without PRT the same surface degrades (100 < 256 rows).
  d.prt = false;
  CHECK(verde.layout(d)->levels[0].tile.array_mode == ArrayMode::Tiled1DThin1);
  // GFX7 PRT: base alignment at least 64 KiB (Bonaire 4 pipes, PRT index 11).
  const AmdSiSurfaceLayout bonaire = chip_layout(Chip::Bonaire);
  d = surface(64, 64, 8, 11);
  d.prt = true;
  s = bonaire.layout(d);
  CHECK(s.has_value());
  CHECK(s->levels[0].base_alignment >= 65536);
  CHECK_EQ(s->levels[0].tile.macro_index, 8);
  // GFX7 PRT with 8 or more pipes (Hawaii): the macro tile is 64 KiB, from the entry or the next one.
  const AmdSiSurfaceLayout hawaii = chip_layout(Chip::Hawaii);
  d = surface(512, 512, 32, 11);
  d.prt = true;
  s = hawaii.layout(d);
  CHECK(s.has_value());
  if (s) {
    const LevelLayout& l = s->levels[0];
    CHECK_EQ(static_cast<uint64_t>(l.macro_width) * l.macro_height * 4, 65536);
  }
}

}  // namespace

int main() {
  test_field_decode();
  test_tile_info();
  test_linear_and_1d();
  test_2d_layout();
  test_micro_index();
  test_pipe_bank();
  test_hand_addresses();
  test_bijection_chip_tables();
  test_bijection_synthetic();
  test_metadata();
  test_fmask();
  test_prt_and_indices();
  if (g_failed != 0) {
    printf("AmdSiSurfaceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiSurfaceTest: all passed\n");
  return 0;
}
