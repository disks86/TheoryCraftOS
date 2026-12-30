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

// Host test of the GFX8 surface-layout rules (docs/Hardware/AMD/VolcanicIslandsPolaris.md 9.7, field encodings of SouthernSeaIslands.md
// 9.8): tile-mode words of the generated tables decoded field by field, macro-tile sizes, the macro-tile mode index (depth, sample split,
// row clamp, FMASK, PRT), DCC sizing with the MSAA split, the MSAA DCC padding, Fiji's pipe workaround, the metadata alignment and the
// texture-compatible nibble address, all worked out by hand from the document's steps; every refusal of an out-of-range input.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSurface.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisTables.hpp"

using namespace hardware::amd_polaris;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const unsigned long long va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, va, vb); ++g_failed; } } while (0)

namespace {

void test_decode() {
  // Polaris 10 index 10: 0x02000310 = 2D thin1, P8_32x32_16x16, display, sample split 2.
  const TileMode display = decode_tile_mode(tables::kTilePolaris10.tile[10]);
  CHECK(display.array_mode == ArrayMode::Tiled2dThin1);
  CHECK_EQ(display.pipe_config, 12);
  CHECK_EQ(display.pipes, 8);
  CHECK(display.micro_tile_mode == MicroTileMode::Display);
  CHECK_EQ(display.sample_split, 2);
  CHECK_EQ(display.tile_split_bytes, 64);
  // Index 0 and 1: depth entries, tile split 64 and 128.
  const TileMode depth0 = decode_tile_mode(tables::kTilePolaris10.tile[0]);
  CHECK(depth0.micro_tile_mode == MicroTileMode::Depth);
  CHECK_EQ(depth0.tile_split_bytes, 64);
  CHECK_EQ(decode_tile_mode(tables::kTilePolaris10.tile[1]).tile_split_bytes, 128);
  // The pipe configurations of 9.7 per chip group.
  CHECK_EQ(decode_tile_mode(tables::kTileTopaz.tile[0]).pipes, 2);
  CHECK_EQ(decode_tile_mode(tables::kTilePolaris11.tile[0]).pipe_config, 5);
  CHECK_EQ(decode_tile_mode(tables::kTilePolaris11.tile[0]).pipes, 4);
  CHECK_EQ(decode_tile_mode(tables::kTileFijiVegaM.tile[0]).pipe_config, 17);
  CHECK_EQ(decode_tile_mode(tables::kTileFijiVegaM.tile[0]).pipes, 16);
  CHECK_EQ(pipes_of_config(1), 0);
  CHECK_EQ(pipes_of_config(15), 0);
  CHECK_EQ(pipes_of_config(31), 0);
  CHECK_EQ(pipes_of_config(200), 0);
  CHECK(array_mode_thickness(ArrayMode::Tiled2dThick) == 4);
  CHECK(array_mode_thickness(ArrayMode::Tiled3dXthick) == 8);
  CHECK(array_mode_thickness(ArrayMode::Prt2dTiledThin1) == 1);
  CHECK(array_mode_prt(ArrayMode::PrtTiledThin1) && array_mode_prt(ArrayMode::Prt3dTiledThick) && !array_mode_prt(ArrayMode::Tiled3dThin1));
  CHECK(!array_mode_macro_tiled(ArrayMode::Tiled1dThick) && array_mode_macro_tiled(ArrayMode::Tiled2dThin1));

  // Macro word 0xD4: bank width 1, height 2, aspect 2, 16 banks.
  const MacroTileMode macro = decode_macro_tile_mode(0xD4);
  CHECK_EQ(macro.bank_width, 1);
  CHECK_EQ(macro.bank_height, 2);
  CHECK_EQ(macro.macro_aspect, 2);
  CHECK_EQ(macro.banks, 16);
  const Optional<MacroTileSize> size = macro_tile_size(macro, 8);
  CHECK(size.has_value());
  if (size) {
    CHECK_EQ(size->width, 8 * 1 * 8 * 2);
    CHECK_EQ(size->height, 8 * 2 * 16 / 2);
  }
  CHECK(!macro_tile_size(macro, 0).has_value());
  CHECK(!macro_tile_size(MacroTileMode{1, 1, 8, 0}, 2).has_value());
}

void test_macro_index() {
  const TileMode display = decode_tile_mode(tables::kTilePolaris10.tile[10]);
  MacroIndexInput in{32, 1, false, 2048};
  // tile_bytes_1x 256; split max(256, 2 * 256) = 512; tile bytes min(512, 256) = 256: index 2.
  CHECK_EQ(macro_tile_mode_index(display, in).value_or(99), 2);
  in.samples = 4;   // min(512, 1024) = 512: index 3
  CHECK_EQ(macro_tile_mode_index(display, in).value_or(99), 3);
  CHECK_EQ(macro_tile_bytes(display, in).value_or(0), 512);
  in.fmask = true;  // FMASK without the sample factor: 256
  CHECK_EQ(macro_tile_mode_index(display, in).value_or(99), 2);
  // Depth entry: tile split 64 bytes from TILE_SPLIT, at least 64: index 0.
  CHECK_EQ(macro_tile_mode_index(decode_tile_mode(tables::kTilePolaris10.tile[0]), MacroIndexInput{32, 1, false, 2048}).value_or(99), 0);
  // 8-bit single-sample: tile_bytes_1x 64, split 256, tile bytes 64: index 0.
  CHECK_EQ(macro_tile_mode_index(display, MacroIndexInput{8, 1, false, 2048}).value_or(99), 0);
  // Row clamp: 128 bpp, 8 samples, sample split 8: split 8192 clamped to 1024, index 4.
  const TileMode wide = decode_tile_mode((4u << 2) | (12u << 6) | (3u << 25));
  CHECK_EQ(macro_tile_mode_index(wide, MacroIndexInput{128, 8, false, 1024}).value_or(99), 4);
  // PRT adds 8.
  const TileMode prt = decode_tile_mode((6u << 2) | (12u << 6) | (1u << 25));
  CHECK_EQ(macro_tile_mode_index(prt, MacroIndexInput{32, 1, false, 2048}).value_or(99), 10);
  // Thick: tile_bytes_1x = 32 * 64 * 4 / 8 = 1024 > split 512 (sample split 1, 1024)? split = max(256, 1024) = 1024: index 4.
  const TileMode thick = decode_tile_mode((7u << 2) | (12u << 6) | (4u << 22));
  CHECK_EQ(macro_tile_mode_index(thick, MacroIndexInput{32, 1, false, 4096}).value_or(99), 4);
  // Refusals.
  CHECK(!macro_tile_mode_index(decode_tile_mode(tables::kTilePolaris10.tile[8]), MacroIndexInput{32, 1, false, 2048}).has_value());
  CHECK(!macro_tile_mode_index(display, MacroIndexInput{0, 1, false, 2048}).has_value());
  CHECK(!macro_tile_mode_index(display, MacroIndexInput{256, 1, false, 2048}).has_value());
  CHECK(!macro_tile_mode_index(display, MacroIndexInput{32, 0, false, 2048}).has_value());
  CHECK(!macro_tile_mode_index(display, MacroIndexInput{32, 32, false, 2048}).has_value());
  CHECK(!macro_tile_mode_index(display, MacroIndexInput{32, 1, false, 0}).has_value());
  // A PRT index past 15 is refused: PRT 3D thick, 128 bpp, 16 samples, sample split 8, row 65536 => 32768 tile bytes, log2 9 + 8.
  const TileMode prt_wide = decode_tile_mode((15u << 2) | (12u << 6) | (3u << 25));
  CHECK(!macro_tile_mode_index(prt_wide, MacroIndexInput{128, 16, false, 65536}).has_value());
}

void test_dcc() {
  DccInput in;
  in.surface_bytes = 1u << 20;
  in.macro_tiled = true;
  in.banks = 16;
  in.pipes = 8;
  in.pipe_interleave_bytes = 256;
  in.bits_per_element = 32;
  // 4096 DCC bytes, not a multiple of 16 * 8 * 256: rounded to pipes * interleave (already), levels not compressible.
  Optional<DccInfo> info = dcc_info(in);
  CHECK(info.has_value());
  if (info) {
    CHECK_EQ(info->dcc_bytes, 4096);
    CHECK_EQ(info->base_alignment, 32768);
    CHECK(!info->levels_compressible);
    CHECK_EQ(info->fast_clear_bytes, 4096);
  }
  in.surface_bytes = (1u << 20) + 256 * 100;   // 4196 bytes -> rounded up to 6144
  info = dcc_info(in);
  CHECK(info.has_value() && info->dcc_bytes == 6144 && !info->levels_compressible);
  in.surface_bytes = 8u << 20;   // 32768: aligned
  info = dcc_info(in);
  CHECK(info.has_value() && info->dcc_bytes == 32768 && info->levels_compressible);
  // MSAA split: 8 samples, 32 bpp, TILE_SPLIT 512 -> 2 samples per split; share 32768 * 2 / 8 = 8192, a multiple of 2048.
  in.samples = 8;
  in.tile_split_bytes = 512;
  CHECK_EQ(samples_per_split(512, 32), 2);
  info = dcc_info(in);
  CHECK(info.has_value() && info->fast_clear_bytes == 8192);
  // Share 4096 * 2 / 8 = 1024, not a multiple of 2048: no fast clear.
  in.surface_bytes = 1u << 20;
  info = dcc_info(in);
  CHECK(info.has_value() && info->fast_clear_bytes == 0);
  // Not split (TILE_SPLIT holds every sample): the whole size.
  in.tile_split_bytes = 4096;
  info = dcc_info(in);
  CHECK(info.has_value() && info->fast_clear_bytes == info->dcc_bytes);
  // Refusals.
  DccInput bad = in;
  bad.macro_tiled = false;
  CHECK(!dcc_info(bad).has_value());
  bad = in;
  bad.banks = 12;
  CHECK(!dcc_info(bad).has_value());
  bad = in;
  bad.pipes = 0;
  CHECK(!dcc_info(bad).has_value());
  bad = in;
  bad.surface_bytes = 0;
  CHECK(!dcc_info(bad).has_value());
  bad = in;
  bad.samples = 0;
  CHECK(!dcc_info(bad).has_value());
  CHECK_EQ(samples_per_split(512, 0), 0);
}

void test_padding_and_workarounds() {
  DccPadInput in;
  in.pitch = 1000;
  in.height = 64;
  in.pitch_alignment = 8;
  in.bits_per_element = 32;
  in.samples = 4;
  in.samples_per_split = 2;
  in.pipes = 8;
  in.pipe_interleave_bytes = 256;
  in.dcc_compatible = in.macro_tiled = in.base_level = true;
  // pitch * 64 * 32 * 2 bits must be a multiple of 8 * 256 * 256 bytes: pitch a multiple of 1024.
  CHECK_EQ(dcc_padded_pitch(in).value_or(0), 1024);
  in.pitch = 1024;
  CHECK_EQ(dcc_padded_pitch(in).value_or(0), 1024);
  // The rule does not apply: one split, not the base level, not DCC-compatible.
  DccPadInput other = in;
  other.pitch = 1000;
  other.samples_per_split = 4;
  CHECK_EQ(dcc_padded_pitch(other).value_or(0), 1000);
  other.samples_per_split = 2;
  other.base_level = false;
  CHECK_EQ(dcc_padded_pitch(other).value_or(0), 1000);
  other.base_level = true;
  other.dcc_compatible = false;
  CHECK_EQ(dcc_padded_pitch(other).value_or(0), 1000);
  // Unreachable (odd pitch, even alignment) and invalid inputs are refused.
  other = in;
  other.pitch = 1;
  other.pitch_alignment = 2;
  CHECK(!dcc_padded_pitch(other).has_value());
  other = in;
  other.pitch_alignment = 0;
  CHECK(!dcc_padded_pitch(other).has_value());
  other = in;
  other.height = 0xFFFFFFFF;
  other.pitch = 0xFFFFFF00;
  CHECK(!dcc_padded_pitch(other).has_value());

  // Fiji's workaround.
  DccWorkaround w = fiji_dcc_pipe_workaround(Chip::Fiji, ArrayMode::PrtTiledThin1, true, false, 64);
  CHECK(w.dcc_allowed && w.pitch_alignment == 256);
  w = fiji_dcc_pipe_workaround(Chip::Fiji, ArrayMode::PrtTiledThin1, true, false, 512);
  CHECK(w.dcc_allowed && w.pitch_alignment == 512);
  w = fiji_dcc_pipe_workaround(Chip::Tonga, ArrayMode::PrtTiledThin1, true, false, 64);
  CHECK(!w.dcc_allowed && w.pitch_alignment == 64);
  w = fiji_dcc_pipe_workaround(Chip::Fiji, ArrayMode::Tiled2dThin1, true, false, 64);
  CHECK(!w.dcc_allowed && w.pitch_alignment == 64);
  w = fiji_dcc_pipe_workaround(Chip::Fiji, ArrayMode::PrtTiledThin1, false, false, 64);
  CHECK(!w.dcc_allowed && w.pitch_alignment == 64);

  // Metadata alignment.
  CHECK_EQ(meta_base_alignment(2048, 16).value_or(0), 32768);
  CHECK(!meta_base_alignment(~uint64_t{0}, 2).has_value());
  CHECK(!meta_base_alignment(2048, 0).has_value());
  uint32_t macro[16] = {};
  macro[0] = 0xC0;   // 16 banks, not written
  macro[1] = 0x80;   // 8 banks
  macro[2] = 0x40;   // 4 banks
  CHECK_EQ(largest_bank_count(macro, 0x6), 8);
  CHECK_EQ(largest_bank_count(macro, 0x7), 16);
  CHECK_EQ(largest_bank_count(macro, 0), 0);
  CHECK(largest_bank_count(tables::kTilePolaris10.macro, tables::kTilePolaris10.macro_written) >= 2);
}

void test_nibble() {
  NibbleInput in;
  in.bits_per_element = 32;
  in.samples_per_split = 1;
  in.pipe_interleave_bytes = 256;
  in.pipes = 8;
  in.banks = 16;
  // I 8, P 3, B 4. High part 5, bank 3, pipe 6, low 0x40.
  in.data_address = (5ull << 15) | (3ull << 11) | (6ull << 8) | 0x40;
  // index (0x540 / 256 = 5) with the bank at 0: 0x53; nibble 0x53 * 8 = 0x298; pipe at bit 9: 0x98 | 6 << 9 | 1 << 12.
  CHECK_EQ(metadata_nibble_address(in).value_or(0), 0x1C98);
  // Data base with low bits (cleared) changes nothing.
  in.data_base = 0x7FFF;
  CHECK_EQ(metadata_nibble_address(in).value_or(0), 0x1C98);
  // Metadata base 0x10000: offset + 0x10000 * 64 -> high part 133: index 133 << 4 | 3 = 2131, nibble 0x4298 -> 0x21C98.
  in.metadata_base = 0x10000 | 0x123;   // the low bits are cleared first
  CHECK_EQ(metadata_nibble_address(in).value_or(0), 0x21C98);
  // CMASK: 2 * 4 / 8 = 1 nibble per block: 0x53 -> 0x53 | 6 << 9.
  in.metadata_base = 0;
  in.kind = MetadataKind::Cmask;
  CHECK_EQ(metadata_nibble_address(in).value_or(0), 0xC53);
  // Four samples per split: the bank goes in at bit 2: (5 & 3) | 3 << 2 | (5 >> 2) << 6 = 77; HTILE nibble 616 = 0x268 -> 0x1C68.
  in.kind = MetadataKind::Htile;
  in.samples_per_split = 4;
  CHECK_EQ(metadata_nibble_address(in).value_or(0), 0x1C68);
  // Refusals.
  NibbleInput bad = in;
  bad.data_base = in.data_address + 0x100000;
  CHECK(!metadata_nibble_address(bad).has_value());
  bad = in;
  bad.bits_per_element = 24;
  CHECK(!metadata_nibble_address(bad).has_value());
  bad = in;
  bad.pipes = 3;
  CHECK(!metadata_nibble_address(bad).has_value());
  bad = in;
  bad.banks = 0;
  CHECK(!metadata_nibble_address(bad).has_value());
  bad = in;
  bad.metadata_base = 1ull << 62;
  CHECK(!metadata_nibble_address(bad).has_value());
  bad = in;
  bad.data_address = ~uint64_t{0};
  CHECK(!metadata_nibble_address(bad).has_value());
}

}  // namespace

// 1D thin tiling (SouthernSeaIslands.md 9.8, 9.9): the pitch growth to a 256-byte slice, the micro-tile element order of each thin
// type, the byte offset, and the refusals.
void test_tiled_1d() {
  const Optional<Tiled1dLayout> a = tiled_1d_thin_layout(100, 50, 32);
  CHECK(a.has_value());
  if (a.has_value()) {
    CHECK_EQ(a.value().pitch, 104);
    CHECK_EQ(a.value().height, 56);
    CHECK_EQ(a.value().slice_bytes, 104ull * 56 * 4);
    // (9, 17): micro tile 2 * 13 + 1, element x0 y0 = 3 of the depth order.
    const Optional<uint64_t> o = tiled_1d_thin_offset(a.value(), MicroTileMode::Depth, 9, 17);
    CHECK(o.has_value() && o.value() == 27ull * 256 + 3 * 4);
    CHECK(!tiled_1d_thin_offset(a.value(), MicroTileMode::Depth, 104, 0).has_value());
    CHECK(!tiled_1d_thin_offset(a.value(), MicroTileMode::Depth, 0, 56).has_value());
    CHECK(!tiled_1d_thin_offset(a.value(), MicroTileMode::Thick, 0, 0).has_value());
    // Every element of the surface has its own offset inside the slice.
    std::vector<uint8_t> seen(a.value().slice_bytes / 4, 0);
    bool unique = true;
    for (uint32_t y = 0; y < 56; ++y) {
      for (uint32_t x = 0; x < 104; ++x) {
        const Optional<uint64_t> e = tiled_1d_thin_offset(a.value(), MicroTileMode::Depth, x, y);
        unique = unique && e.has_value() && e.value() % 4 == 0 && e.value() < a.value().slice_bytes && seen[e.value() / 4]++ == 0;
      }
    }
    CHECK(unique);
  }
  // The pitch grows by 8 until a slice is a multiple of 256 bytes: 8 x 8 of one byte needs 32, of two bytes 16, of four 8.
  CHECK(tiled_1d_thin_layout(8, 8, 8).has_value() && tiled_1d_thin_layout(8, 8, 8).value().pitch == 32);
  CHECK(tiled_1d_thin_layout(8, 8, 16).has_value() && tiled_1d_thin_layout(8, 8, 16).value().pitch == 16);
  CHECK(tiled_1d_thin_layout(1, 1, 32).has_value() && tiled_1d_thin_layout(1, 1, 32).value().pitch == 8);
  CHECK(tiled_1d_thin_layout(3, 9, 128).has_value() && tiled_1d_thin_layout(3, 9, 128).value().height == 16);
  CHECK(!tiled_1d_thin_layout(0, 8, 32).has_value());
  CHECK(!tiled_1d_thin_layout(8, 0, 32).has_value());
  CHECK(!tiled_1d_thin_layout(16385, 8, 32).has_value());
  CHECK(!tiled_1d_thin_layout(8, 8, 24).has_value());
  CHECK(!tiled_1d_thin_layout(8, 8, 4).has_value());
  CHECK(!tiled_1d_thin_layout(8, 8, 256).has_value());
  // Element order: depth / thin x0 y0 x1 y1 x2 y2; display 32 x0 x1 y0 x2 y1 y2; rotated 16 y0 y1 y2 x0 x1 x2.
  struct Case {
    MicroTileMode mode;
    uint32_t bpp, x, y, index;
  };
  const Case cases[] = {
      {MicroTileMode::Depth, 32, 1, 0, 1},   {MicroTileMode::Depth, 32, 0, 1, 2},  {MicroTileMode::Depth, 32, 2, 0, 4},
      {MicroTileMode::Depth, 32, 0, 2, 8},   {MicroTileMode::Depth, 32, 4, 0, 16}, {MicroTileMode::Depth, 32, 0, 4, 32},
      {MicroTileMode::Depth, 32, 3, 5, 39},  {MicroTileMode::Thin, 8, 7, 7, 63},   {MicroTileMode::Depth, 16, 15, 9, 0x17},
      {MicroTileMode::Display, 32, 0, 1, 4}, {MicroTileMode::Display, 32, 4, 0, 8}, {MicroTileMode::Display, 32, 2, 0, 2},
      {MicroTileMode::Display, 8, 0, 1, 16}, {MicroTileMode::Display, 128, 0, 1, 1}, {MicroTileMode::Display, 64, 1, 1, 3},
      {MicroTileMode::Rotated, 16, 1, 0, 8}, {MicroTileMode::Rotated, 16, 0, 4, 4},  {MicroTileMode::Rotated, 8, 1, 0, 16},
  };
  for (const Case& c : cases) {
    const Optional<uint32_t> index = micro_tile_thin_index(c.mode, c.bpp, c.x, c.y);
    if (!index.has_value() || index.value() != c.index) {
      printf("FAILED: micro index mode %u bpp %u (%u, %u)\n", static_cast<unsigned>(c.mode), c.bpp, c.x, c.y);
      ++g_failed;
    }
  }
  CHECK(!micro_tile_thin_index(MicroTileMode::Rotated, 128, 0, 0).has_value());
  CHECK(!micro_tile_thin_index(MicroTileMode::Thick, 32, 0, 0).has_value());
  CHECK(!micro_tile_thin_index(MicroTileMode::Depth, 12, 0, 0).has_value());
}

// 2D thin layouts (SouthernSeaIslands.md 9.8), FMASK (9.10) and CMASK, worked out by hand from the document's steps.
void test_tiled_2d() {
  const tables::TileTable& p10 = tables::kTilePolaris10;
  const TileMode thin = decode_tile_mode(p10.tile[14]);   // 2D thin1, P8_32x32_16x16, thin micro tiles, sample split 2
  CHECK(thin.array_mode == ArrayMode::Tiled2dThin1 && thin.micro_tile_mode == MicroTileMode::Thin && thin.sample_split == 2 && thin.pipes == 8);
  // 4 samples of 32 bits, 100 x 50, 2 KiB rows: split max(256, 2 * 256) = 512; tile bytes min(512, 1024) = 512; index 3 (0xE8: bank width
  // 1, height 4, aspect 4, 16 banks); macro tile 8 * 1 * 8 * 4 = 256 wide, 8 * 4 * 16 / 4 = 128 high; base 8 * 1 * 16 * 4 * 512.
  Tiled2dInput in;
  in.width = 100;
  in.height = 50;
  in.bits_per_element = 32;
  in.samples = 4;
  in.row_size_bytes = 2048;
  Optional<Tiled2dLayout> l = tiled_2d_thin_layout(thin, p10.macro, p10.macro_written, in);
  CHECK(l.has_value());
  if (l.has_value()) {
    CHECK_EQ(l->macro_index, 3);
    CHECK_EQ(l->tile_bytes, 512);
    CHECK_EQ(l->tile_split_bytes, 512);
    CHECK(l->macro.bank_width == 1 && l->macro.bank_height == 4 && l->macro.macro_aspect == 4 && l->macro.banks == 16);
    CHECK_EQ(l->macro_size.width, 256);
    CHECK_EQ(l->macro_size.height, 128);
    CHECK_EQ(l->pitch, 256);
    CHECK_EQ(l->height, 128);
    CHECK_EQ(l->base_alignment, 262144);
    CHECK_EQ(l->bytes, 256 * 128 * 4 * 4);
  }
  // The same with 1 KiB rows: tile bytes * bank width * bank height = 2048 exceeds the row, and the bank height (4, its minimum 1) would be
  // halved: refused.
  in.row_size_bytes = 1024;
  CHECK(!tiled_2d_thin_layout(thin, p10.macro, p10.macro_written, in).has_value());
  // One sample: tile bytes 256, index 2 (also 0xE8); the aspect needs at least 256 / (256 * 8 * 1) = 0, kept.
  in.row_size_bytes = 2048;
  in.samples = 1;
  l = tiled_2d_thin_layout(thin, p10.macro, p10.macro_written, in);
  CHECK(l.has_value() && l->macro_index == 2 && l->tile_bytes == 256 && l->base_alignment == 131072 && l->pitch == 256 && l->height == 128 &&
        l->bytes == 256 * 128 * 4);
  // 8 samples, 4 KiB rows: split 512 (the sample split), tile bytes 512, index 3.
  in.samples = 8;
  in.row_size_bytes = 4096;
  l = tiled_2d_thin_layout(thin, p10.macro, p10.macro_written, in);
  CHECK(l.has_value() && l->macro_index == 3 && l->bytes == 256ull * 128 * 4 * 8);
  // A depth entry (index 3: 2D thin1, depth micro tiles, TILE_SPLIT 512): 4 samples of 32 bits, tile bytes min(512, 1024).
  const TileMode depth = decode_tile_mode(p10.tile[3]);
  CHECK(depth.array_mode == ArrayMode::Tiled2dThin1 && depth.micro_tile_mode == MicroTileMode::Depth && depth.tile_split_bytes == 512);
  Tiled2dInput d;
  d.width = 64;
  d.height = 64;
  d.bits_per_element = 32;
  d.samples = 4;
  d.depth = true;
  d.row_size_bytes = 2048;
  l = tiled_2d_thin_layout(depth, p10.macro, p10.macro_written, d);
  CHECK(l.has_value() && l->macro_index == 3 && l->tile_bytes == 512 && l->tile_split_bytes == 512 && l->pitch == 256 && l->height == 128);
  // 1 KiB rows: refused at 32 bits, but kept at 64 bits (depth of 64 or more bits skips the bank-height step): tile bytes 512, index 3.
  d.row_size_bytes = 1024;
  CHECK(!tiled_2d_thin_layout(depth, p10.macro, p10.macro_written, d).has_value());
  d.bits_per_element = 64;
  d.samples = 1;
  l = tiled_2d_thin_layout(depth, p10.macro, p10.macro_written, d);
  CHECK(l.has_value() && l->macro_index == 3 && l->tile_bytes == 512);
  // Refusals: not a 2D thin entry, bad sizes, an FMASK with samples, a row size, an index the table does not write.
  Tiled2dInput ok;
  ok.width = 16;
  ok.height = 16;
  ok.bits_per_element = 32;
  ok.row_size_bytes = 2048;
  CHECK(tiled_2d_thin_layout(thin, p10.macro, p10.macro_written, ok).has_value());
  CHECK(!tiled_2d_thin_layout(decode_tile_mode(p10.tile[8]), p10.macro, p10.macro_written, ok).has_value());   // linear aligned
  for (int k = 0; k < 9; ++k) {
    Tiled2dInput bad = ok;
    switch (k) {
      case 0: bad.width = 0; break;
      case 1: bad.height = 16385; break;
      case 2: bad.bits_per_element = 12; break;
      case 3: bad.bits_per_element = 256; break;
      case 4: bad.samples = 3; break;
      case 5: bad.samples = 32; break;
      case 6: bad.fmask = true, bad.samples = 2; break;
      case 7: bad.row_size_bytes = 3000; break;
      default: bad.bits_per_element = 4; break;
    }
    if (tiled_2d_thin_layout(thin, p10.macro, p10.macro_written, bad).has_value()) {
      printf("FAILED: 2D layout refusal %d accepted\n", k);
      ++g_failed;
    }
  }
  CHECK(!tiled_2d_thin_layout(thin, p10.macro, 0, ok).has_value());   // GB_MACROTILE_MODE2 not written
  // A table entry the bank-height raise would change: bank height 1 for 64-byte FMASK tiles needs 256 / 64 = 4.
  uint32_t low[16] = {};
  low[0] = 0x0u | 3u << 6;   // bank width 1, height 1, aspect 1, 16 banks
  CHECK(!fmask_layout(thin, low, 0x1, 64, 64, 2, 2, 2048).has_value());
  // ... and one the single-sample aspect raise would: P2, bank width 1, height 4, aspect 1 with 64-byte tiles needs aspect 256 / 128 = 2.
  const TileMode p2 = decode_tile_mode(tables::kTileTopaz.tile[14]);
  CHECK(p2.pipes == 2 && p2.array_mode == ArrayMode::Tiled2dThin1);
  low[0] = 2u << 2 | 3u << 6;
  CHECK(!fmask_layout(p2, low, 0x1, 64, 64, 2, 2, 2048).has_value());
  low[0] = 2u << 2 | 1u << 4 | 3u << 6;   // aspect 2: accepted
  CHECK(fmask_layout(p2, low, 0x1, 64, 64, 2, 2, 2048).has_value());

  // FMASK elements (9.10 step 1).
  struct E {
    uint32_t samples, fragments;
    bool resolved;
    uint32_t bits, element_samples;
  };
  const E elements[] = {
      {2, 2, false, 1, 8},  {4, 4, false, 2, 4},  {8, 8, false, 4, 8},  {2, 2, true, 8, 1},   {4, 4, true, 8, 1},    {8, 8, true, 32, 1},
      {4, 1, false, 1, 8},  {16, 1, false, 1, 16}, {8, 2, false, 2, 8}, {16, 4, false, 4, 16}, {16, 8, false, 4, 16},
      {8, 1, true, 8, 1},   {16, 1, true, 16, 1}, {8, 2, true, 16, 1},  {4, 2, true, 8, 1},    {16, 4, true, 64, 1},  {16, 8, true, 64, 1},
  };
  for (const E& e : elements) {
    const Optional<FmaskElement> f = fmask_element(e.samples, e.fragments, e.resolved);
    if (!f.has_value() || f->bits_per_element != e.bits || f->samples != e.element_samples) {
      printf("FAILED: FMASK element %u samples %u fragments %s\n", e.samples, e.fragments, e.resolved ? "resolved" : "unresolved");
      ++g_failed;
    }
  }
  CHECK(!fmask_element(1, 1, false).has_value());
  CHECK(!fmask_element(16, 16, false).has_value());
  CHECK(!fmask_element(8, 8 * 2, false).has_value());
  CHECK(!fmask_element(4, 8, false).has_value());
  CHECK(!fmask_element(3, 1, false).has_value());
  CHECK(!fmask_element(8, 3, false).has_value());
  // The macro selection value: log2(F) (+1 when S > F), 3 -> 4, max(8, bits * S).
  CHECK_EQ(fmask_macro_bits(2, 2).value_or(0), 8);
  CHECK_EQ(fmask_macro_bits(4, 4).value_or(0), 8);
  CHECK_EQ(fmask_macro_bits(8, 8).value_or(0), 32);
  CHECK_EQ(fmask_macro_bits(2, 1).value_or(0), 8);
  CHECK_EQ(fmask_macro_bits(16, 1).value_or(0), 16);
  CHECK_EQ(fmask_macro_bits(8, 4).value_or(0), 32);
  CHECK_EQ(fmask_macro_bits(16, 8).value_or(0), 64);
  CHECK(!fmask_macro_bits(16, 16).has_value());
  // FMASK surfaces of Polaris 10 (index 14): 4x is 8 bits a pixel (2 bits, 4 samples), macro index 0 (64-byte tiles, the bank height 4
  // already at its minimum 256 / 64), 100 x 50 laid out 256 x 128.
  Optional<FmaskLayout> f = fmask_layout(thin, p10.macro, p10.macro_written, 100, 50, 4, 4, 2048);
  CHECK(f.has_value());
  if (f.has_value()) {
    CHECK_EQ(f->element.bits_per_pixel(), 8);
    CHECK_EQ(f->surface.macro_index, 0);
    CHECK_EQ(f->surface.tile_bytes, 64);
    CHECK_EQ(f->surface.pitch, 256);
    CHECK_EQ(f->surface.height, 128);
    CHECK_EQ(f->surface.bytes, 256 * 128);
    CHECK_EQ(f->surface.base_alignment, 8 * 1 * 16 * 4 * 64);
    CHECK_EQ(f->slice_tile_max, 256 * 128 / 64 - 1);
    CHECK_EQ(f->pitch_tile_max, 31);
  }
  // 8x: 32 bits a pixel, selection 32, index 2 (256-byte tiles).
  f = fmask_layout(thin, p10.macro, p10.macro_written, 100, 50, 8, 8, 2048);
  CHECK(f.has_value() && f->element.bits_per_pixel() == 32 && f->surface.macro_index == 2 && f->surface.bytes == 256 * 128 * 4);
  // 2x: 8 bits (1 bit, 8 samples), index 0.
  f = fmask_layout(thin, p10.macro, p10.macro_written, 100, 50, 2, 2, 2048);
  CHECK(f.has_value() && f->element.bits_per_pixel() == 8 && f->surface.macro_index == 0);
  // Topaz (P2): index 0 is 0x9A (bank width 4, height 4, aspect 2, 8 banks): 64 * 4 = 256 needs no raise; macro tile 128 x 128.
  f = fmask_layout(p2, tables::kTileTopaz.macro, tables::kTileTopaz.macro_written, 100, 50, 4, 4, 1024);
  CHECK(f.has_value() && f->surface.macro_size.width == 128 && f->surface.macro_size.height == 128 && f->surface.pitch == 128);
  CHECK(!fmask_layout(thin, p10.macro, p10.macro_written, 100, 50, 4, 3, 2048).has_value());
  CHECK(!fmask_layout(thin, p10.macro, p10.macro_written, 0, 50, 4, 4, 2048).has_value());

  // CMASK: 256 x 128 on 8 pipes: aligned to (8 * 64, 8 * 32) = 512 x 256; 512 * 256 / 128 = 1024 bytes, aligned to 2048; TILE_MAX 15.
  Optional<CmaskLayout> c = cmask_layout(256, 128, 8);
  CHECK(c.has_value() && c->pitch == 512 && c->height == 256 && c->slice_bytes == 2048 && c->base_alignment == 2048 && c->slice_tile_max == 15);
  // 2 pipes (32, 16): 300 x 100 -> 512 x 128, 512 bytes (a multiple of 512), base 512.
  c = cmask_layout(300, 100, 2);
  CHECK(c.has_value() && c->pitch == 512 && c->height == 128 && c->slice_bytes == 512 && c->base_alignment == 512 && c->slice_tile_max == 3);
  // 4 pipes (32, 32) and 16 (64, 64).
  c = cmask_layout(256, 256, 4);
  CHECK(c.has_value() && c->pitch == 256 && c->height == 256 && c->slice_bytes == 1024 && c->base_alignment == 1024);
  c = cmask_layout(16384, 16384, 16);
  CHECK(c.has_value() && c->slice_tile_max == 16383);
  CHECK(!cmask_layout(256, 256, 3).has_value());
  CHECK(!cmask_layout(0, 256, 8).has_value());
  CHECK(!cmask_layout(256, 16385, 8).has_value());

  // Register codes.
  CHECK(macro_field_code(1) == 0 && macro_field_code(2) == 1 && macro_field_code(4) == 2 && macro_field_code(8) == 3);
  CHECK(bank_count_code(2) == 0 && bank_count_code(4) == 1 && bank_count_code(8) == 2 && bank_count_code(16) == 3);

  // Every chip's table lays out what the 3D device makes: 32-bit colour of 1, 2, 4 and 8 samples and their FMASKs on index 14 with
  // 2 KiB rows.
  const tables::TileTable* all[] = {&tables::kTileTopaz, &tables::kTileFijiVegaM, &tables::kTileTonga, &tables::kTilePolaris11, &tables::kTilePolaris10, &tables::kTileStoney, &tables::kTileCarrizo};
  for (const tables::TileTable* t : all) {
    const TileMode m = decode_tile_mode(t->tile[14]);
    for (uint32_t s : {1u, 2u, 4u, 8u}) {
      Tiled2dInput c32 = ok;
      c32.width = 640;
      c32.height = 480;
      c32.samples = s;
      if (!tiled_2d_thin_layout(m, t->macro, t->macro_written, c32).has_value() ||
          (s > 1 && !fmask_layout(m, t->macro, t->macro_written, 640, 480, s, s, 2048).has_value())) {
        printf("FAILED: table %p, %u samples\n", static_cast<const void*>(t), s);
        ++g_failed;
      }
    }
  }
}

int main() {
  test_tiled_2d();
  test_tiled_1d();
  test_decode();
  test_macro_index();
  test_dcc();
  test_padding_and_workarounds();
  test_nibble();
  if (g_failed != 0) {
    printf("AmdPolarisSurfaceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdPolarisSurfaceTest: all passed\n");
  return 0;
}
