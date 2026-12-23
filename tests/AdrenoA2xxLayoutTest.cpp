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

// Host test of the A2xx surface and GMEM layout (docs/Hardware/Qualcomm/AdrenoA2xx.md 9 and 11, GMEM tiling steps 1-2): level pitches, rows, sizes and
// offsets worked out by hand from the document's formulas (power-of-two and odd sizes, mips, 3D, cubes, arrays, compressed and 12-byte blocks), every
// refusal, the Xenos tiled address at hand-computed points and as a one-to-one map onto the macro-tile area, the GMEM placement with both alignments,
// the bin search on a worked example, and the serpentine tile order with clipped edges.
#include <stdio.h>
#include <set>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxLayout.hpp"

using namespace hardware;
using namespace hardware::adreno_a2xx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

SurfaceDesc desc2d(uint32_t w, uint32_t h, uint32_t cpp, uint32_t levels = 1) {
  SurfaceDesc d;
  d.width = w;
  d.height = h;
  d.block_bytes = cpp;
  d.levels = levels;
  return d;
}

void test_helpers() {
  CHECK_EQ(next_power_of_two(0), 1);
  CHECK_EQ(next_power_of_two(1), 1);
  CHECK_EQ(next_power_of_two(3), 4);
  CHECK_EQ(next_power_of_two(512), 512);
  CHECK_EQ(next_power_of_two(513), 1024);
  CHECK_EQ(next_power_of_two(0x80000001u), 0);
  CHECK_EQ(align_up(400, 128), 512);
}

void test_linear_layout() {
  SurfaceLayout l;
  // 100 x 60 RGBA8: pitch align(400, 128) = 512, rows 64, one 32 KiB slice; texture PITCH 512 / 4 / 32 = 4.
  CHECK(surface_layout(desc2d(100, 60, 4), l) == LayoutError::None);
  CHECK_EQ(l.level[0].pitch_bytes, 512);
  CHECK_EQ(l.level[0].rows, 64);
  CHECK_EQ(l.level[0].slice_bytes, 32768);
  CHECK_EQ(l.total_bytes, 32768);
  CHECK_EQ(l.texture_pitch_field(), 4);
  // With mips: level 1 = npot(align(256, 128)) = 256 by npot(align(30, 32)) = 32 -> 8 KiB; level 2 = 128 by 32 -> 4 KiB.
  CHECK(surface_layout(desc2d(100, 60, 4, 3), l) == LayoutError::None);
  CHECK_EQ(l.level[1].pitch_bytes, 256);
  CHECK_EQ(l.level[1].rows, 32);
  CHECK_EQ(l.level[1].slice_bytes, 8192);
  CHECK_EQ(l.level[1].offset, 32768);
  CHECK_EQ(l.level[2].pitch_bytes, 128);
  CHECK_EQ(l.level[2].offset, 40960);
  CHECK_EQ(l.total_bytes, 45056);
  CHECK_EQ(l.level[1].width_blocks, 50);
  CHECK_EQ(l.level[2].height_blocks, 15);
  // 256 x 256 RGBA8, full chain: 1024 x 256, 512 x 128, 256 x 64, 128 x 32, then the pitch stays 128 (32 texels x 4) and the rows 32.
  CHECK(surface_layout(desc2d(256, 256, 4, 9), l) == LayoutError::None);
  CHECK_EQ(l.level[0].slice_bytes, 262144);
  CHECK_EQ(l.level[1].offset, 262144);
  CHECK_EQ(l.level[1].slice_bytes, 65536);
  CHECK_EQ(l.level[2].offset, 327680);
  CHECK_EQ(l.level[3].pitch_bytes, 128);
  CHECK_EQ(l.level[4].pitch_bytes, 128);
  CHECK_EQ(l.level[4].rows, 32);
  CHECK_EQ(l.level[8].slice_bytes, 4096);
  CHECK_EQ(l.total_bytes, 262144 + 65536 + 16384 + 6 * 4096);   // levels 3 to 8 are 4 KiB each
  CHECK_EQ(l.resolve_pitch_field(1), 4);   // 512 bytes = 128 pixels
  CHECK_EQ(l.resolve_pitch_field(9), 0);   // no such level
  // 16-bit 33 x 33: pitch align(66, 64) = 128, rows 64 -> 8 KiB.
  CHECK(surface_layout(desc2d(33, 33, 2), l) == LayoutError::None);
  CHECK_EQ(l.level[0].pitch_bytes, 128);
  CHECK_EQ(l.level[0].slice_bytes, 8192);
  // DXT1 64 x 64 (8-byte 4 x 4 blocks): 16 blocks a row -> align(128, 256) = 256 bytes, rows 32; PITCH = 32 blocks x 4 texels / 32 = 4.
  SurfaceDesc dxt = desc2d(64, 64, 8);
  dxt.block_width = dxt.block_height = 4;
  CHECK(surface_layout(dxt, l) == LayoutError::None);
  CHECK_EQ(l.level[0].pitch_bytes, 256);
  CHECK_EQ(l.level[0].rows, 32);
  CHECK_EQ(l.level[0].slice_bytes, 8192);
  CHECK_EQ(l.texture_pitch_field(), 4);
  // 32_32_32_FLOAT (12 bytes): pitch align(120, 384) = 384.
  CHECK(surface_layout(desc2d(10, 10, 12), l) == LayoutError::None);
  CHECK_EQ(l.level[0].pitch_bytes, 384);
  CHECK_EQ(l.level[0].slice_bytes, 12288);
  CHECK_EQ(l.texture_pitch_field(), 1);
  // 3D 64 x 64 x 8: level 0 = 8 slices of 16 KiB, level 1 = 4 slices of 4 KiB.
  SurfaceDesc vol = desc2d(64, 64, 4, 2);
  vol.kind = SurfaceKind::Texture3d;
  vol.depth = 8;
  CHECK(surface_layout(vol, l) == LayoutError::None);
  CHECK_EQ(l.level[0].depth, 8);
  CHECK_EQ(l.level[1].offset, 131072);
  CHECK_EQ(l.level[1].depth, 4);
  CHECK_EQ(l.total_bytes, 131072 + 16384);
  CHECK(l.offset_of(1, 0, 3).has_value() && *l.offset_of(1, 0, 3) == 131072 + 3 * 4096);
  CHECK(!l.offset_of(1, 0, 4).has_value());
  CHECK(!l.offset_of(1, 1, 0).has_value());
  CHECK(!l.offset_of(2, 0, 0).has_value());
  // Cube 32 x 32 16-bit: six 4 KiB faces.
  SurfaceDesc cube = desc2d(32, 32, 2);
  cube.kind = SurfaceKind::Cube;
  cube.array_size = 6;
  CHECK(surface_layout(cube, l) == LayoutError::None);
  CHECK_EQ(l.total_bytes, 6 * 4096);
  CHECK(l.offset_of(0, 5).has_value() && *l.offset_of(0, 5) == 5 * 4096);
  // A 2D array with mips: each level holds all layers.
  SurfaceDesc array = desc2d(64, 64, 4, 2);
  array.array_size = 3;
  CHECK(surface_layout(array, l) == LayoutError::None);
  CHECK_EQ(l.level[1].offset, 3 * 16384);
  CHECK_EQ(l.total_bytes, 3 * 16384 + 3 * 4096);
  // 1D.
  SurfaceDesc line = desc2d(1000, 1, 1);
  line.kind = SurfaceKind::Texture1d;
  CHECK(surface_layout(line, l) == LayoutError::None);
  CHECK_EQ(l.level[0].pitch_bytes, 1024);
}

void test_layout_refusals() {
  SurfaceLayout l;
  CHECK(surface_layout(desc2d(16, 16, 3), l) == LayoutError::BadFormat);
  SurfaceDesc odd_block = desc2d(16, 16, 8);
  odd_block.block_width = 2;
  CHECK(surface_layout(odd_block, l) == LayoutError::BadFormat);
  CHECK(surface_layout(desc2d(0, 16, 4), l) == LayoutError::BadSize);
  CHECK(surface_layout(desc2d(8193, 16, 4), l) == LayoutError::BadSize);
  CHECK(surface_layout(desc2d(8, 8, 4, 5), l) == LayoutError::BadLevels);   // 8 x 8 has 4 levels
  CHECK(surface_layout(desc2d(8, 8, 4, 0), l) == LayoutError::BadLevels);
  CHECK(surface_layout(desc2d(8, 8, 4, 4), l) == LayoutError::None);
  SurfaceDesc cube = desc2d(32, 16, 4);
  cube.kind = SurfaceKind::Cube;
  cube.array_size = 6;
  CHECK(surface_layout(cube, l) == LayoutError::BadSize);
  cube.height = 32;
  cube.array_size = 1;
  CHECK(surface_layout(cube, l) == LayoutError::BadSize);
  SurfaceDesc vol = desc2d(16, 16, 4);
  vol.kind = SurfaceKind::Texture3d;
  vol.depth = 1025;
  CHECK(surface_layout(vol, l) == LayoutError::BadSize);
  vol.depth = 4;
  vol.width = 2049;
  CHECK(surface_layout(vol, l) == LayoutError::BadSize);
  SurfaceDesc array = desc2d(16, 16, 4);
  array.array_size = 65;
  CHECK(surface_layout(array, l) == LayoutError::BadSize);
  SurfaceDesc line = desc2d(16, 2, 4);
  line.kind = SurfaceKind::Texture1d;
  CHECK(surface_layout(line, l) == LayoutError::BadSize);
  // 8192 x 8192 x 16 bytes x 64 layers is 64 GiB: refused, not wrapped; the output is left empty.
  SurfaceDesc huge = desc2d(8192, 8192, 16);
  huge.array_size = 64;
  CHECK(surface_layout(huge, l) == LayoutError::TooLarge);
  CHECK_EQ(l.levels, 0);
  CHECK_EQ(l.total_bytes, 0);
  for (uint32_t e = 0; e <= 4; ++e) CHECK(layout_error_name(static_cast<LayoutError>(e))[0] != '?');
}

void test_tiled_address() {
  // Hand-computed points (4-byte blocks, pitch 64).
  CHECK_EQ(tiled_offset_2d(0, 0, 64, 4), 0);
  CHECK_EQ(tiled_offset_2d(1, 0, 64, 4), 4);
  CHECK_EQ(tiled_offset_2d(8, 0, 64, 4), 64);      // pipe 1
  CHECK_EQ(tiled_offset_2d(0, 1, 64, 4), 16);      // y & 1 at bit 4
  CHECK_EQ(tiled_offset_2d(0, 2, 64, 4), 256);     // inner 8 -> t = 32 -> bit 8
  CHECK_EQ(tiled_offset_2d(0, 8, 64, 4), 0x480);   // inner 32 -> t = 128 -> bits 10:8 = 4; pipe = 0 ^ (1 << 1) = 2 at bit 6
  CHECK_EQ(tiled_offset_2d(0, 16, 64, 4), 2048);   // bank 1
  CHECK_EQ(tiled_offset_2d(32, 0, 64, 4), 4096);   // the next macro tile: t = 64 << 2 = 256
  // A one-to-one map of a 64 x 64 surface onto its macro tiles, for every power-of-two block size.
  for (uint32_t cpp = 1; cpp <= 16; cpp <<= 1) {
    const Optional<uint64_t> bytes = tiled_surface_bytes(64, 64, 1, cpp, false);
    CHECK(bytes.has_value() && *bytes == 64u * 64u * cpp);
    std::set<uint64_t> seen;
    bool ok = true;
    for (uint32_t y = 0; y < 64; ++y)
      for (uint32_t x = 0; x < 64; ++x) {
        const uint64_t o = tiled_offset_2d(x, y, 64, cpp);
        ok &= o % cpp == 0 && o + cpp <= *bytes && seen.insert(o).second;
      }
    CHECK(ok);
  }
  // 3D: 32 x 32 x 8 one-to-one too.
  {
    const Optional<uint64_t> bytes = tiled_surface_bytes(32, 32, 8, 4, true);
    CHECK(bytes.has_value() && *bytes == 32u * 32u * 8u * 4u);
    std::set<uint64_t> seen;
    bool ok = true;
    for (uint32_t z = 0; z < 8; ++z)
      for (uint32_t y = 0; y < 32; ++y)
        for (uint32_t x = 0; x < 32; ++x) {
          const uint64_t o = tiled_offset_3d(x, y, z, 32, 32, 4);
          ok &= o % 4 == 0 && o + 4 <= *bytes && seen.insert(o).second;
        }
    CHECK(ok);
    CHECK_EQ(tiled_offset_3d(0, 0, 1, 32, 32, 4), 1024);   // inner (z & 3) << 5 = 32, t = 128: (t >> 5) & 7 = 4 lands at bits 10:8
  }
  CHECK_EQ(tiled_offset_3d(0, 0, 0, 32, 32, 4), 0);
  // Sizes: whole macro tiles; refused for a non-power-of-two block and for zero sizes.
  CHECK(*tiled_surface_bytes(33, 1, 1, 4, false) == 64u * 32u * 4u);
  CHECK(*tiled_surface_bytes(32, 32, 5, 1, true) == 32u * 32u * 8u);
  CHECK(!tiled_surface_bytes(32, 32, 1, 12, false).has_value());
  CHECK(!tiled_surface_bytes(0, 32, 1, 4, false).has_value());
  CHECK(!tiled_surface_bytes(65536, 65536, 1, 16, false).has_value());
}

void test_gmem() {
  CHECK_EQ(gmem_alignment(false), 16384);
  CHECK_EQ(gmem_alignment(true), 32768);
  GmemTile t = gmem_tile_layout(4, 4, 32, 32, false);
  CHECK_EQ(t.color_base, 0);
  CHECK_EQ(t.depth_base, 16384);
  CHECK_EQ(t.bytes, 16384 + 4096);
  t = gmem_tile_layout(4, 4, 32, 32, true);
  CHECK_EQ(t.depth_base, 32768);
  t = gmem_tile_layout(4, 0, 64, 64, false);
  CHECK_EQ(t.depth_base, 0);
  CHECK_EQ(t.bytes, 16384);
  t = gmem_tile_layout(4, 4, 128, 128, false);   // colour 64 KiB exactly: depth right after
  CHECK_EQ(t.depth_base, 65536);
}

void test_bins() {
  // 800 x 480, RGBA8 + 24/8 depth, 512 KiB (A22x): the search ends at 3 x 3 (288 x 160), then 2 x 4 (416 x 128) makes fewer tiles and fits.
  BinPlan p;
  CHECK(plan_bins(0, 0, 800, 480, 4, 4, false, 512 * 1024, p) == BinError::None);
  CHECK_EQ(p.bin_w, 416);
  CHECK_EQ(p.bin_h, 128);
  CHECK_EQ(p.nx, 2);
  CHECK_EQ(p.ny, 4);
  CHECK_EQ(p.gmem.depth_base, 212992);
  CHECK_EQ(p.gmem.bytes, 425984);
  CHECK(p.gmem.bytes <= 512u * 1024u);
  // Serpentine order: row 0 right to left, row 1 left to right; edge tiles clipped.
  Optional<Tile> t = tile(p, 0);
  CHECK(t && t->x == 416 && t->y == 0 && t->w == 384 && t->h == 128 && t->column == 1 && t->row == 0);
  t = tile(p, 1);
  CHECK(t && t->x == 0 && t->w == 416 && t->column == 0);
  t = tile(p, 2);
  CHECK(t && t->x == 0 && t->y == 128 && t->row == 1);
  t = tile(p, 3);
  CHECK(t && t->x == 416 && t->row == 1);
  t = tile(p, 6);
  CHECK(t && t->x == 0 && t->y == 384 && t->h == 96 && t->row == 3);
  CHECK(!tile(p, 8).has_value());
  // Every pixel of the area is covered exactly once.
  uint64_t covered = 0;
  for (uint32_t i = 0; i < p.tiles(); ++i) covered += uint64_t{tile(p, i)->w} * tile(p, i)->h;
  CHECK_EQ(covered, 800u * 480u);
  // A small target in one tile; the origin rounded down to 32 and the area widened by it.
  CHECK(plan_bins(10, 40, 100, 50, 4, 0, false, 256 * 1024, p) == BinError::None);
  CHECK_EQ(p.origin_x, 0);
  CHECK_EQ(p.origin_y, 32);
  CHECK_EQ(p.width, 110);
  CHECK_EQ(p.height, 58);
  CHECK_EQ(p.tiles(), 1);
  CHECK_EQ(p.bin_w, 128);
  CHECK_EQ(p.bin_h, 64);
  // Wide targets: no tile wider than 512.
  CHECK(plan_bins(0, 0, 1920, 64, 2, 0, false, 512 * 1024, p) == BinError::None);
  CHECK(p.bin_w <= 512);
  CHECK_EQ(p.nx, 4);
  // A20x with a clear: depth at 32 KiB alignment, everything in 128 KiB (A201).
  CHECK(plan_bins(0, 0, 640, 480, 4, 4, true, 128 * 1024, p) == BinError::None);
  CHECK_EQ(p.gmem.depth_base % 32768, 0);
  CHECK(p.gmem.bytes <= 128u * 1024u);
  // Refusals.
  CHECK(plan_bins(0, 0, 0, 10, 4, 4, false, 512 * 1024, p) == BinError::EmptyArea);
  CHECK(plan_bins(0, 0, 0x8001, 10, 4, 4, false, 512 * 1024, p) == BinError::EmptyArea);
  CHECK(plan_bins(0, 0, 64, 64, 4, 4, false, 4096, p) == BinError::DoesNotFit);
  CHECK(!tile(BinPlan(), 0).has_value());
}

}  // namespace

int main() {
  test_helpers();
  test_linear_layout();
  test_layout_refusals();
  test_tiled_address();
  test_gmem();
  test_bins();
  if (g_failed) {
    printf("AdrenoA2xxLayoutTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA2xxLayoutTest: all passed\n");
  return 0;
}
