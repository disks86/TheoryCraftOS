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

// Surface layout arithmetic of docs/Hardware/Nvidia/NV50Tesla.md 9.6 and the VRAM row block of 7.2 step 5, with values worked out by
// hand from the document's formulas (the 3D offset also against the document's second, Mesa-style, z-slice formula), plus invalid
// modes, out-of-range positions and overflow.
#include "FakeNv50Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Tiling.hpp"

using namespace hardware::nv_nv50;

namespace {

void tile_modes() {
  CHECK(nv50_tile_rows(0x00) == 4 && nv50_tile_rows(0x40) == 64 && nv50_tile_rows(0x50) == 128);
  CHECK(nv50_tile_rows(0x60) == 0 && !nv50_tile_mode_valid(0x60) && !nv50_tile_mode_valid(0x600) && !nv50_tile_mode_valid(0x21));
  CHECK(nv50_tile_slices(0x500) == 32 && nv50_tile_slices(0x020) == 1);
  CHECK(nv50_tile_bytes(0x00) == 256 && nv50_tile_bytes(0x20) == 1024 && nv50_tile_bytes(0x520) == 32768);
  // Height: 4 if > 32, 3 if > 16, 2 if > 8, 1 if > 4.
  CHECK(nv50_choose_tile_mode(33, 1, false) == 0x40);
  CHECK(nv50_choose_tile_mode(32, 1, false) == 0x30 && nv50_choose_tile_mode(17, 1, false) == 0x30);
  CHECK(nv50_choose_tile_mode(16, 1, false) == 0x20 && nv50_choose_tile_mode(9, 1, false) == 0x20);
  CHECK(nv50_choose_tile_mode(8, 1, false) == 0x10 && nv50_choose_tile_mode(5, 1, false) == 0x10);
  CHECK(nv50_choose_tile_mode(4, 1, false) == 0x00 && nv50_choose_tile_mode(1, 1, false) == 0x00);
  CHECK(nv50_choose_tile_mode(1000, 64, false) == 0x40);   // 2D: no depth code
  // 3D: height capped at 0x20; depth 5 only when depth > 16 and the height code is below 0x20.
  CHECK(nv50_choose_tile_mode(100, 1, true) == 0x20);
  CHECK(nv50_choose_tile_mode(8, 17, true) == 0x510);
  CHECK(nv50_choose_tile_mode(16, 17, true) == 0x420);
  CHECK(nv50_choose_tile_mode(1, 9, true) == 0x400 && nv50_choose_tile_mode(1, 5, true) == 0x300);
  CHECK(nv50_choose_tile_mode(1, 3, true) == 0x200 && nv50_choose_tile_mode(1, 2, true) == 0x100);
  CHECK(nv50_choose_tile_mode(1, 1, true) == 0x000);
}

void levels() {
  uint64_t bytes = 0;
  CHECK(nv50_level_bytes({256, 20, 1, 0x20}, &bytes) && bytes == 256 * 32);
  CHECK(nv50_level_bytes({256, 20, 3, 0x120}, &bytes) && bytes == 256 * 32 * 4);
  CHECK(!nv50_level_bytes({100, 20, 1, 0x20}, &bytes));      // pitch not a multiple of 64
  CHECK(!nv50_level_bytes({256, 20, 1, 0x60}, &bytes));      // invalid mode
  CHECK(!nv50_level_bytes({256, 20, 0, 0x20}, &bytes));      // no slices
  CHECK(!nv50_level_bytes({0xffffffc0u, 0xffffffffu, 0xffffffffu, 0x520}, &bytes));   // overflows 64 bits
  uint64_t stride = 0;
  const Nv50Level two[] = {{256, 20, 1, 0x20}, {128, 10, 1, 0x10}};
  CHECK(nv50_layer_stride(two, 2, &stride) && stride == 10240);
  const Nv50Level small[] = {{64, 4, 1, 0x20}, {64, 2, 1, 0x00}};
  CHECK(nv50_layer_stride(small, 2, &stride) && stride == 2048);   // 1280 aligned to the 1 KiB level-0 tile
  CHECK(!nv50_layer_stride(two, 0, &stride) && !nv50_layer_stride(nullptr, 1, &stride));
}

void offsets() {
  uint64_t offset = 0;
  // 2D, pitch 256 (4 tiles per row), 8-row tiles of 512 bytes: (70, 13) is in tile (1, 1) = index 5, row 5, byte 6.
  CHECK(nv50_block_linear_offset({256, 40, 1, 0x10}, 70, 13, 0, &offset) && offset == 5 * 512 + 5 * 64 + 6);
  CHECK(nv50_block_linear_offset({256, 40, 1, 0x10}, 0, 0, 0, &offset) && offset == 0);
  CHECK(nv50_block_linear_offset({256, 40, 1, 0x10}, 63, 0, 0, &offset) && offset == 63);
  CHECK(nv50_block_linear_offset({256, 40, 1, 0x10}, 64, 0, 0, &offset) && offset == 512);
  CHECK(nv50_block_linear_offset({256, 40, 1, 0x10}, 0, 1, 0, &offset) && offset == 64);
  // 3D: pitch 128, 8 rows, 6 slices, 8-row 2-slice tiles of 1 KiB. (65, 2, 3).
  const Nv50Level cube{128, 8, 6, 0x110};
  CHECK(nv50_block_linear_offset(cube, 65, 2, 3, &offset) && offset == 3713);
  // The z part by the document's other formula: (z % td) x 64 x th + (z / td) x align(rows, th) x pitch x td.
  const uint64_t z_part = (3 % 2) * 64 * 8 + (3 / 2) * 8 * 128 * 2;
  const uint64_t xy_part = 1 * 1024 + 2 * 64 + 1;
  CHECK(offset == z_part + xy_part);
  // Every offset of a small level is distinct and inside the level.
  uint64_t total = 0;
  CHECK(nv50_level_bytes(cube, &total));
  static bool seen[128 * 8 * 6] = {};
  bool unique = true;
  for (uint32_t z = 0; z < 6; ++z)
    for (uint32_t y = 0; y < 8; ++y)
      for (uint32_t x = 0; x < 128; ++x) {
        if (!nv50_block_linear_offset(cube, x, y, z, &offset) || offset >= total || seen[offset]) unique = false;
        else seen[offset] = true;
      }
  CHECK(unique);
  // Outside the level.
  CHECK(!nv50_block_linear_offset({256, 40, 1, 0x10}, 256, 0, 0, &offset));
  CHECK(!nv50_block_linear_offset({256, 40, 1, 0x10}, 0, 40, 0, &offset));
  CHECK(!nv50_block_linear_offset({256, 40, 1, 0x10}, 0, 0, 1, &offset));
  CHECK(!nv50_block_linear_offset({256, 40, 1, 0x70}, 0, 0, 0, &offset));
}

void other_surfaces() {
  uint32_t pitch = 0;
  CHECK(nv50_align_pitch(1, &pitch) && pitch == 64);
  CHECK(nv50_align_pitch(128, &pitch) && pitch == 128);
  CHECK(!nv50_align_pitch(0xfffffff0u, &pitch));
  uint64_t bytes = 0;
  CHECK(nv50_linear_allocation(64, 5, &bytes) && bytes == 64 * 8);
  CHECK(nv50_linear_allocation(64, 8, &bytes) && bytes == 64 * 8);
  CHECK(nv50_linear_allocation(64, 9, &bytes) && bytes == 64 * 16);
  CHECK(nv50_linear_allocation(256, 1024, &bytes) && bytes == 256 * 1024);
  CHECK(!nv50_linear_allocation(65, 9, &bytes) && !nv50_linear_allocation(64, 0, &bytes));
  Nv50VideoSurface video;
  CHECK(nv50_video_surface(100, 30, &video) && video.pitch == 128 && video.rows == 32 && video.layer_bytes == 8192 &&
        video.tile_mode == 0x20);
  CHECK(nv50_video_surface(1920, 1080, &video) && video.pitch == 1920 && video.rows == 1088 && video.layer_bytes == 1920 * 1088);
  CHECK(nv50_video_surface(720, 488, &video) && video.pitch == 768 && video.rows == 496 && video.layer_bytes == 385024);   // 768 x 496 = 380928, rounded up to 8 KiB
  CHECK(!nv50_video_surface(0, 16, &video) && !nv50_video_surface(16, 0, &video));
  uint32_t lx = 9, ly = 9;
  CHECK(nv50_msaa_factors(1, &lx, &ly) && lx == 0 && ly == 0);
  CHECK(nv50_msaa_factors(2, &lx, &ly) && lx == 1 && ly == 0);
  CHECK(nv50_msaa_factors(4, &lx, &ly) && lx == 1 && ly == 1);
  CHECK(nv50_msaa_factors(8, &lx, &ly) && lx == 2 && ly == 1);
  CHECK(!nv50_msaa_factors(3, &lx, &ly) && !nv50_msaa_factors(16, &lx, &ly));
}

void vram() {
  // 10 column bits, 13 row bits per rank, 8 banks, 4 partitions.
  const uint32_t cfg1 = (1u << 24) | (5u << 20) | (5u << 16) | (0xau << 12);
  Nv50VramGeometry g;
  CHECK(nv50_vram_geometry(0, cfg1, 0, 4, &g));
  CHECK(g.column_bits == 10 && g.row_bits_a == 13 && g.row_bits_b == 13 && g.banks == 8 && !g.two_ranks);
  CHECK(g.row_bytes == 4 * 8 * 1024 * 8 && g.expected_bytes == (uint64_t{1} << 31) && g.row_block == 262144);
  CHECK(nv50_vram_geometry(1u << 2, cfg1, 1, 3, &g));
  CHECK(g.two_ranks && g.row_bytes == 3 * 8 * 1024 * 8 && g.expected_bytes == 2 * (uint64_t{196608} << 13) && g.row_block == 3 * 196608);
  CHECK(!nv50_vram_geometry(0, cfg1, 0, 0, &g) && !nv50_vram_geometry(0, cfg1, 0, 9, &g));
  CHECK(nv50_vram_geometry(0xffffffffu, 0xffffffffu, 1, 8, &g));   // every field at its maximum: no overflow
  CHECK(g.banks == 32 && g.column_bits == 15 && g.row_bits_a == 23);
}

}  // namespace

int main() {
  tile_modes();
  levels();
  offsets();
  other_surfaces();
  vram();
  return nv50test::report("Nv50TilingTest");
}
