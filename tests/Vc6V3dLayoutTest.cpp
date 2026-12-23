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

// Image layouts, bin buffer sizes, tile sizes, supertiles, clear colours and the compute configuration of
// docs/Hardware/Broadcom/VideoCoreVIandVII.md sections 9.5, 9.6, 11.2, 11.4 and 11.7. The golden values were worked out by hand from the document's
// rules (the working is in the comments); the address functions are also checked to be one-to-one over every level of several images.
#include <stdio.h>
#include <set>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dTiles.hpp"

using namespace hardware::vc6_v3d;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

ImageDescription image(uint32_t w, uint32_t h, uint32_t cpp, uint32_t levels = 1) {
  ImageDescription d;
  d.width = w;
  d.height = h;
  d.cpp = cpp;
  d.levels = levels;
  return d;
}

// Every block of every level (and slice) maps to its own byte range inside the level: the address functions are one-to-one and stay in bounds.
bool addresses_one_to_one(const ImageLayout& layout) {
  for (uint32_t n = 0; n < layout.level_count; ++n) {
    const LevelLayout& level = layout.levels[n];
    std::set<uint64_t> seen;
    for (uint32_t y = 0; y < level.height; ++y)
      for (uint32_t x = 0; x < level.width; ++x) {
        uint64_t offset = 0;
        if (!block_offset(level, layout.cpp, x, y, &offset)) return false;
        if (offset % layout.cpp != 0 || offset + layout.cpp > level.slice_bytes) return false;
        if (!seen.insert(offset).second) return false;
      }
    uint64_t outside = 0;
    if (block_offset(level, layout.cpp, level.width, 0, &outside) || block_offset(level, layout.cpp, 0, level.height, &outside)) return false;
  }
  return true;
}

void test_utiles_and_pad() {
  const uint32_t want[5][3] = {{1, 8, 8}, {2, 8, 4}, {4, 4, 4}, {8, 4, 2}, {16, 2, 2}};
  for (const auto& w : want) {
    UtileSize u;
    CHECK(utile_size(w[0], &u) && u.width == w[1] && u.height == w[2]);
    CHECK(u.width * u.height * w[0] == kUtileBytes);
  }
  UtileSize u;
  CHECK(!utile_size(0, &u) && !utile_size(3, &u) && !utile_size(32, &u));
  // Step 4: r = rows mod 32.
  CHECK(uif_height_pad(0) == 0 && uif_height_pad(32) == 0 && uif_height_pad(64) == 0);   // aligned
  CHECK(uif_height_pad(3) == 0);    // r = 3 but the level fits the page cache
  CHECK(uif_height_pad(35) == 3);   // r = 3, 35 rows: pad to r = 6
  CHECK(uif_height_pad(37) == 1);
  CHECK(uif_height_pad(38) == 0 && uif_height_pad(10) == 0 && uif_height_pad(26) == 0 && uif_height_pad(58) == 0);   // 6 <= r <= 26
  CHECK(uif_height_pad(30) == 2 && uif_height_pad(27) == 5 && uif_height_pad(63) == 1);   // r > 26: round up to XOR
}

void test_layouts() {
  ImageLayout l;
  // 256x256 RGBA8: UIF (wider than two UIF blocks of 8), 32 block rows: no pad, XOR.
  CHECK(layout_image(image(256, 256, 4), &l) == LayoutError::None);
  CHECK(l.levels[0].tiling == Tiling::UifXor && l.levels[0].stride == 1024 && l.levels[0].height == 256 && l.levels[0].padded_height_ub == 32);
  CHECK(l.levels[0].offset == 0 && l.bytes == 262144 && l.layer_stride == 262144);
  // 9x9 RGBA8 with 4 levels: pot = 2 * npot(minify(9, 1) = 4) = 8; level 2 = 2, level 3 = 1 (LT, 64 bytes each), level 1 4x4 (LT),
  // level 0 9x9 -> UB-linear 2 columns (16 x 16, 1024 bytes). Offsets 0, 64, 128, 192 then moved up by 3904 so level 0 starts at 4096.
  CHECK(layout_image(image(9, 9, 4, 4), &l) == LayoutError::None);
  CHECK(l.levels[3].tiling == Tiling::LinearTile && l.levels[2].tiling == Tiling::LinearTile && l.levels[1].tiling == Tiling::LinearTile);
  CHECK(l.levels[0].tiling == Tiling::UbLinear2 && l.levels[0].width == 16 && l.levels[0].height == 16 && l.levels[0].slice_bytes == 1024);
  CHECK(l.levels[3].offset == 3904 && l.levels[2].offset == 3968 && l.levels[1].offset == 4032 && l.levels[0].offset == 4096);
  CHECK(l.levels[2].width == 4 && l.levels[2].height == 4 && l.bytes == 5120 && l.layer_stride == 5120);
  CHECK(addresses_one_to_one(l));
  // 12x12: level 0 is at most one UIF block (8) wide? No: 12 > 8 -> two columns; 8x8 -> one column.
  CHECK(layout_image(image(8, 8, 4), &l) == LayoutError::None && l.levels[0].tiling == Tiling::UbLinear1 && l.levels[0].width == 8);
  // Shared 16x16: level 0 is UIF whatever its size: width to 4 blocks (32), height to one block (16), 2 rows, no pad, not a multiple of 32: no XOR.
  ImageDescription shared = image(16, 16, 4);
  shared.shared = true;
  CHECK(layout_image(shared, &l) == LayoutError::None && l.levels[0].tiling == Tiling::UifNoXor && l.levels[0].width == 32 && l.levels[0].height == 16);
  CHECK(l.levels[0].padded_height_ub == 2 && l.levels[0].ub_pad == 0 && addresses_one_to_one(l));
  // 64x280: 35 rows, r = 3: pad 3 -> 38 rows (304 pixels), no XOR.
  CHECK(layout_image(image(64, 280, 4), &l) == LayoutError::None);
  CHECK(l.levels[0].ub_pad == 3 && l.levels[0].height == 304 && l.levels[0].padded_height_ub == 38 && l.levels[0].tiling == Tiling::UifNoXor);
  CHECK(l.levels[0].slice_bytes == 304 * 256 && addresses_one_to_one(l));
  // 64x240: 30 rows, r = 30: pad 2 -> 32 rows, XOR.
  CHECK(layout_image(image(64, 240, 4), &l) == LayoutError::None && l.levels[0].ub_pad == 2 && l.levels[0].tiling == Tiling::UifXor);
  CHECK(addresses_one_to_one(l));
  // MSAA 16x16: 32x32, UIF.
  ImageDescription msaa = image(16, 16, 4);
  msaa.msaa = true;
  CHECK(layout_image(msaa, &l) == LayoutError::None && l.levels[0].width == 32 && l.levels[0].height == 32 && l.levels[0].tiling == Tiling::UifNoXor);
  // Level-1 page rule: 128x656 RGBA8, 2 levels. Level 1 64x328: UIF, 41 rows (r = 9: no pad), 64 > 4 blocks of 8 and 41 > 26 rows:
  // 83968 bytes rounded to 86016; level 0 128x656 (82 rows, no pad) at 86016 (already page aligned), 335872 bytes.
  CHECK(layout_image(image(128, 656, 4, 2), &l) == LayoutError::None);
  CHECK(l.levels[1].offset == 0 && l.levels[1].slice_bytes == 83968 && l.levels[0].offset == 86016 && l.levels[0].slice_bytes == 335872);
  CHECK(l.bytes == 86016 + 335872);
  // Raster 1D: the stride padded to 64 bytes.
  ImageDescription line = image(10, 1, 4);
  line.tiled = false;
  line.one_dimensional = true;
  CHECK(layout_image(line, &l) == LayoutError::None && l.levels[0].stride == 64 && l.levels[0].tiling == Tiling::Raster);
  ImageDescription raster = image(10, 3, 4);
  raster.tiled = false;
  CHECK(layout_image(raster, &l) == LayoutError::None && l.levels[0].stride == 40 && l.bytes == 120 && addresses_one_to_one(l));
  // Three array layers: stride = whole chain rounded to 64.
  ImageDescription array = image(256, 256, 4);
  array.layers = 3;
  CHECK(layout_image(array, &l) == LayoutError::None && l.layer_stride == 262144 && l.bytes == 3 * 262144);
  uint64_t offset = 0;
  CHECK(surface_offset(l, 0, 2, &offset) && offset == 2 * 262144 && !surface_offset(l, 0, 3, &offset) && !surface_offset(l, 1, 0, &offset));
  // 3D 8x8x4: UB-linear 1 column 8x8 (256 bytes a slice), the stride between slices the slice size.
  ImageDescription volume = image(8, 8, 4);
  volume.depth = 4;
  volume.three_dimensional = true;
  CHECK(layout_image(volume, &l) == LayoutError::None && l.levels[0].depth == 4 && l.layer_stride == 256);
  CHECK(surface_offset(l, 0, 3, &offset) && offset == l.levels[0].offset + 768 && !surface_offset(l, 0, 4, &offset));
  // A full chain of a non-square compressed-like format (4x4 blocks of 16 bytes) and of every cpp: one-to-one.
  for (uint32_t cpp : {1u, 2u, 4u, 8u, 16u}) {
    CHECK(layout_image(image(300, 77, cpp, 9), &l) == LayoutError::None);
    CHECK(addresses_one_to_one(l));
    for (uint32_t n = 1; n < l.level_count; ++n) CHECK(l.levels[n].offset + l.levels[n].slice_bytes <= l.levels[n - 1].offset);
    CHECK(l.levels[0].offset % 4096 == 0);
  }
  ImageDescription bc = image(64, 64, 16, 4);
  bc.block_width = bc.block_height = 4;
  CHECK(layout_image(bc, &l) == LayoutError::None && l.levels[0].width == 16 && addresses_one_to_one(l));
  // Refusals.
  CHECK(layout_image(image(0, 4, 4), &l) == LayoutError::BadSize && layout_image(image(16385, 4, 4), &l) == LayoutError::BadSize);
  CHECK(layout_image(image(4, 4, 3), &l) == LayoutError::BadFormat && layout_image(image(4, 4, 4, 4), &l) == LayoutError::TooManyLevels);
  CHECK(layout_image(image(4, 4, 4, 0), &l) == LayoutError::TooManyLevels);
  ImageDescription huge = image(16384, 16384, 16);
  huge.layers = 2048;
  CHECK(layout_image(huge, &l) == LayoutError::TooLarge);
  msaa.levels = 2;
  CHECK(layout_image(msaa, &l) == LayoutError::BadFormat);
}

void test_addresses() {
  LevelLayout raster;
  raster.tiling = Tiling::Raster;
  raster.width = 16;
  raster.height = 4;
  raster.stride = 64;
  raster.slice_bytes = 256;
  uint64_t o = 0;
  CHECK(block_offset(raster, 4, 3, 2, &o) && o == 2 * 64 + 12);
  // LT 8 wide, cpp 4 (utile 4x4): (5, 1) is utile 1, row 1 column 1 inside: 64 + (4 + 1) * 4.
  LevelLayout lt{Tiling::LinearTile, 0, 8, 4, 1, 32, 128, 0, 0};
  CHECK(block_offset(lt, 4, 5, 1, &o) && o == 84);
  CHECK(block_offset(lt, 4, 1, 2, &o) && o == (2 * 4 + 1) * 4);
  // UB-linear 2 columns 16x16 cpp 4: (9, 5) is block 1, bottom-left utile (+128), row 1 column 1: 256 + 128 + 20.
  LevelLayout ub2{Tiling::UbLinear2, 0, 16, 16, 1, 64, 1024, 0, 0};
  CHECK(block_offset(ub2, 4, 9, 5, &o) && o == 404);
  // UIF 64 wide (8 blocks: two columns), 256 high (32 rows). x = 40: mb_x 5, column 1 (odd), y = 0.
  LevelLayout uif{Tiling::UifNoXor, 0, 64, 256, 1, 256, 65536, 0, 32};
  CHECK(block_offset(uif, 4, 40, 0, &o) && o == 129 * 256);            // (5 / 4) * (4 * 32) + 1 + 0
  uif.tiling = Tiling::UifXor;
  CHECK(block_offset(uif, 4, 40, 0, &o) && o == (128 + 1 + 64) * 256);  // mb_y 0 ^ 16 = 16: + 4 * 16
  CHECK(block_offset(uif, 4, 0, 8, &o) && o == 4 * 256);               // even column: no XOR, block row 1 = block 4
  CHECK(!block_offset(uif, 4, 64, 0, &o) && !block_offset(uif, 3, 0, 0, &o));
}

void test_bin_sizes() {
  // 1920x1080 in 64x64 tiles: 30 x 17. s = 510 * 128 = 65280. align(s, 4096) = 65536, + 8192, + min(65280 * 10 / 2, 512 KiB) = 326400.
  CHECK(tile_alloc_bytes(1, 30, 17, 10, 4096) == align_up(65536 + 8192 + 326400, 4096));
  CHECK(tile_alloc_bytes(1, 30, 17, 100, 4096) == 65536 + 8192 + 524288);           // the pool is capped at 512 KiB
  CHECK(tile_alloc_bytes(1, 30, 17, 0, 16384) == align_up(65536 + 8192, 16384));    // a 16 KiB-page kernel rounds to 16 KiB
  CHECK(tile_alloc_bytes(1, 30, 17, 1, 3000) == 0 && tile_alloc_bytes(0xFFFFFFFFu, 0xFFFF, 0xFFFF, 1, 4096) == 0);
  CHECK(tile_state_bytes(2, 30, 17) == 2 * 510 * 256 && tile_state_bytes(0xFFFFFFFFu, 0xFFFF, 0xFFFF) == 0);
}

void test_tile_sizes() {
  TileSize t;
  TileConfig c;
  // 4.2.
  CHECK(tile_size(42, c, &t) && t.width == 64 && t.height == 64 && t.index == 0);
  c.render_targets = 2;
  CHECK(tile_size(42, c, &t) && t.width == 64 && t.height == 32);
  c.render_targets = 4;
  c.msaa = true;
  for (InternalBpp& b : c.bpp) b = InternalBpp::Bpp128;
  CHECK(tile_size(42, c, &t) && t.width == 8 && t.height == 8 && t.index == 6);   // 2 + 2 + 2
  c = TileConfig{};
  c.render_targets = 3;
  c.double_buffer = true;
  c.bpp[1] = InternalBpp::Bpp64;
  CHECK(tile_size(42, c, &t) && t.width == 16 && t.height == 16);                 // 2 + 1 + 1
  c.render_targets = 5;
  CHECK(!tile_size(42, c, &t));
  c.render_targets = 1;
  c.msaa = true;
  CHECK(!tile_size(42, c, &t) && !tile_size(71, c, &t));                         // MSAA with double-buffering
  // 7.1.
  c = TileConfig{};
  CHECK(tile_size(71, c, &t) && t.width == 64 && t.height == 64 && t.log2_width_code == 3 && t.log2_height_code == 3);   // 16 KiB + 16 KiB
  c.bpp[0] = InternalBpp::Bpp64;   // 64x64: 32 KiB colour, 16 KiB depth: neither; 64x32: 16 KiB, 8 KiB depth: the auxiliary buffer
  CHECK(tile_size(71, c, &t) && t.width == 64 && t.height == 32 && t.log2_width_code == 3 && t.log2_height_code == 2);
  c = TileConfig{};
  c.render_targets = 8;
  for (InternalBpp& b : c.bpp) b = InternalBpp::Bpp128;   // 128 bytes a pixel: 16x16 = 32 KiB with 1 KiB depth
  CHECK(tile_size(71, c, &t) && t.width == 16 && t.height == 16);
  c = TileConfig{};
  c.msaa = true;   // 16 bytes colour and 16 depth a pixel: 32x32 = 16 KiB + 16 KiB
  CHECK(tile_size(71, c, &t) && t.width == 32 && t.height == 32);
  c = TileConfig{};
  c.double_buffer = true;
  CHECK(tile_size(71, c, &t) && t.width == 64 && t.height == 32);
  c.render_targets = 9;
  CHECK(!tile_size(71, c, &t));
  c.render_targets = 1;
  c.bpp[0] = static_cast<InternalBpp>(3);
  CHECK(!tile_size(71, c, &t));
}

void test_supertiles() {
  TileSize t64{64, 64, 3, 3, 0}, t8{8, 8, 0, 0, 6};
  FrameTiles f;
  CHECK(frame_tiles(1920, 1080, t64, 4096, &f) && f.tiles_x == 30 && f.tiles_y == 17);
  CHECK(f.supertile_width == 2 && f.supertile_height == 1 && f.frame_width_supertiles == 15 && f.frame_height_supertiles == 17);
  CHECK(frame_tiles(7680, 7680, t8, 7680, &f) && f.tiles_x == 960 && f.supertile_width == 60 && f.supertile_height == 60);
  CHECK(f.frame_width_supertiles == 16 && f.frame_height_supertiles == 16);
  // 512 x 1 tiles: 256 x 1 supertiles is not allowed (section 16), grow on.
  CHECK(frame_tiles(4096, 8, t8, 4096, &f) && f.supertile_width == 3 && f.supertile_height == 2 && f.frame_width_supertiles == 171);
  CHECK(f.frame_height_supertiles == 1);
  CHECK(frame_tiles(1, 1, t64, 4096, &f) && f.tiles_x == 1 && f.supertile_width == 1 && f.frame_width_supertiles == 1);
  CHECK(!frame_tiles(4097, 8, t8, 4096, &f) && !frame_tiles(0, 8, t8, 4096, &f));
  // Every legal frame of 4.2 and 7.1 sizes keeps the limits.
  for (uint32_t w = 1; w <= 7680; w += 97)
    for (uint32_t h = 1; h <= 7680; h += 211) {
      CHECK(frame_tiles(w, h, t8, 7680, &f));
      CHECK(f.frame_width_supertiles * f.frame_height_supertiles <= 256 && f.frame_width_supertiles < 256 && f.frame_height_supertiles < 256);
      CHECK(f.frame_width_supertiles * f.supertile_width >= f.tiles_x && f.frame_height_supertiles * f.supertile_height >= f.tiles_y);
    }
}

void test_render_targets_and_clears() {
  TileSize t32{32, 32, 2, 2, 2};
  TileConfig c;
  c.render_targets = 3;
  c.bpp[0] = InternalBpp::Bpp32;
  c.bpp[1] = InternalBpp::Bpp64;
  c.bpp[2] = InternalBpp::Bpp128;
  RenderTargetPlacement p[8];
  CHECK(place_render_targets_71(t32, c, p, 8));
  CHECK(p[0].stride == 16 && p[1].stride == 32 && p[2].stride == 64);
  CHECK(p[0].base == 0 && p[1].base == 64 && p[2].base == 64 + 128);
  CHECK(!place_render_targets_71(t32, c, p, 2));
  const uint32_t color[4] = {0x11223344u, 0x55667788u, 0x99AABBCCu, 0xDDEEFF00u};
  const ClearColorParts42 a = split_clear_color_42(color);
  CHECK(a.part1_low == 0x11223344u && a.part1_next24 == 0x667788u && a.part2_mid_low == 0xAABBCC55u && a.part2_mid_high24 == 0xFF0099u);
  CHECK(a.part3_high16 == 0xDDEEu);
  const ClearColorParts71 b = split_clear_color_71(color);
  CHECK(b.part1_low == 0x11223344u && b.part2_40 == 0xCC55667788ull && b.part3_56 == 0xDDEEFF0099AABBull);
  CHECK(!needs_part2(InternalBpp::Bpp32) && needs_part2(InternalBpp::Bpp64) && !needs_part3(InternalBpp::Bpp64) && needs_part3(InternalBpp::Bpp128));
  // 280 pixels in blocks of 8: 35; padded 38 is 3 more (no), 50 is 15 more (yes).
  CHECK(!part3_carries_padded_height_42(38, 280, 8) && part3_carries_padded_height_42(50, 280, 8) && !part3_carries_padded_height_42(20, 280, 8));
}

void test_compute() {
  ComputeDispatch d;
  ComputeConfig c;
  // 10 workgroups of 8: two per supergroup leave no idle lane; 5 supergroups of one batch.
  d.groups[0] = 10;
  d.local_size[0] = 8;
  d.shader_address = 0x10000;
  d.uniforms_address = 0x20004;
  d.four_threads = true;
  d.propagate_nans = true;
  CHECK(compute_config(42, false, d, &c) == ComputeError::None);
  CHECK(c.workgroups_per_supergroup == 2 && c.batches_per_supergroup == 1 && c.total_batches == 5);
  CHECK(c.cfg[0] == (10u << 16) && c.cfg[1] == (1u << 16) && c.cfg[2] == (1u << 16) && c.cfg[3] == 0x208 && c.cfg[4] == 4);
  CHECK(c.cfg[5] == (0x10000u | 1u | 4u) && c.cfg[6] == 0x20004);
  CHECK(compute_config(71, true, d, &c) == ComputeError::None && c.cfg[4] == 5 && c.cfg[5] == (0x10000u | 1u));   // 7.1 rev 6+: the number; no NaN bit
  // Size 16: no supergroups. 256: the field wraps to 0, 16 batches.
  d.local_size[0] = 16;
  CHECK(compute_config(42, false, d, &c) == ComputeError::None && c.workgroups_per_supergroup == 1 && c.total_batches == 10);
  d.local_size[0] = 16;
  d.local_size[1] = 16;
  CHECK(compute_config(42, false, d, &c) == ComputeError::None && (c.cfg[3] & 0xFF) == 0 && c.batches_per_supergroup == 16 && ((c.cfg[3] >> 12) & 0xFF) == 15);
  // 3 workgroups of 24: two per supergroup (48 lanes: none idle); 1 whole supergroup (3 batches) and one rest workgroup (2 batches).
  d.local_size[1] = 1;
  d.local_size[0] = 24;
  d.groups[0] = 3;
  CHECK(compute_config(42, false, d, &c) == ComputeError::None && c.workgroups_per_supergroup == 2 && c.total_batches == 5);
  // With a barrier and 2 QPUs of 1 thread, one batch per supergroup at most: no packing.
  d.has_barrier = true;
  d.qpus = 2;
  d.threads = 1;
  CHECK(compute_config(42, false, d, &c) == ComputeError::None && c.workgroups_per_supergroup == 1);
  // Fewest idle lanes when no size fills a batch: 7 lanes, 2 workgroups at most -> 14 lanes (2 idle) beats 7 (9 idle).
  d = ComputeDispatch{};
  d.local_size[0] = 7;
  d.groups[0] = 2;
  CHECK(compute_config(42, false, d, &c) == ComputeError::None && c.workgroups_per_supergroup == 2);
  d.max_workgroups_per_supergroup = 1;
  CHECK(compute_config(42, false, d, &c) == ComputeError::None && c.workgroups_per_supergroup == 1);
  d.supergroups_allowed = false;
  d.max_workgroups_per_supergroup = 16;
  CHECK(compute_config(42, false, d, &c) == ComputeError::None && c.workgroups_per_supergroup == 1);
  // A zero count: empty (the job completes at once), CFG4 left 0.
  d.groups[1] = 0;
  CHECK(compute_config(42, false, d, &c) == ComputeError::None && c.empty && c.cfg[4] == 0);
  // Refusals.
  d = ComputeDispatch{};
  d.local_size[0] = 257;
  CHECK(compute_config(42, false, d, &c) == ComputeError::BadSize);
  d.local_size[0] = 0;
  CHECK(compute_config(42, false, d, &c) == ComputeError::BadSize);
  d.local_size[0] = 1;
  d.groups[0] = 0x10000;
  CHECK(compute_config(42, false, d, &c) == ComputeError::BadSize);
  d.groups[0] = 1;
  d.shader_address = 4;
  CHECK(compute_config(42, false, d, &c) == ComputeError::BadAddress);
  d.shader_address = 0;
  d.uniforms_address = 2;
  CHECK(compute_config(42, false, d, &c) == ComputeError::BadAddress);
  // The largest dispatch: 65535^3 workgroups of 256 lanes: 16 * 65535^3 batches do not fit 32 bits.
  d = ComputeDispatch{};
  d.groups[0] = d.groups[1] = d.groups[2] = 0xFFFF;
  d.local_size[0] = 256;
  CHECK(compute_config(42, false, d, &c) == ComputeError::TooManyBatches);
  // Indirect CSD (section 17.4).
  uint32_t cfg4 = 0;
  CHECK(indirect_cfg4(24, 2, 3, 4, false, &cfg4) && cfg4 == 47 && indirect_cfg4(24, 2, 3, 4, true, &cfg4) && cfg4 == 48);
  CHECK(!indirect_cfg4(24, 0, 3, 4, false, &cfg4) && !indirect_cfg4(256, 0xFFFFFFFFu, 2, 1, false, &cfg4));
  CHECK(indirect_cfg4(16, 0xFFFFFFFFu, 1, 1, true, &cfg4) && cfg4 == 0xFFFFFFFFu);
}

}  // namespace

int main() {
  test_utiles_and_pad();
  test_layouts();
  test_addresses();
  test_bin_sizes();
  test_tile_sizes();
  test_supertiles();
  test_render_targets_and_clears();
  test_compute();
  if (g_failed) {
    printf("Vc6V3dLayoutTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc6V3dLayoutTest: all passed\n");
  return 0;
}
