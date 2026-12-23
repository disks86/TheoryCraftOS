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

// The R600/R700 surface rules (R600R700/AmdR600Surface, docs/Hardware/AMD/R600R700.md 9.4 and 9.5): the alignment table for every
// array mode, element sizes, the mip chain with offsets and register fields for 2D, cube, volume and block-compressed surfaces, the
// checker's surface test, and the CMASK, FMASK and HTILE sizes for each pipe count, with every refusal (bad mode, tiling, block,
// samples, sizes, overflow). The expected numbers are worked out by hand from the document's formulas.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Surface.hpp"

using namespace hardware::amd_r600;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdR600Tiling tiling(uint32_t banks, uint32_t pipes) { return AmdR600Tiling{banks, pipes, 256}; }

void test_alignment_table() {
  AmdR600Alignment a;
  CHECK(surface_alignment(AmdR600ArrayMode::LinearGeneral, tiling(4, 2), 4, 1, &a) && a.pitch == 1 && a.height == 1 && a.base == 1);
  CHECK(surface_alignment(AmdR600ArrayMode::LinearAligned, tiling(4, 2), 4, 1, &a) && a.pitch == 64 && a.height == 1 && a.base == 256);
  CHECK(surface_alignment(AmdR600ArrayMode::LinearAligned, tiling(4, 2), 1, 1, &a) && a.pitch == 256);
  CHECK(surface_alignment(AmdR600ArrayMode::LinearAligned, tiling(4, 2), 12, 1, &a) && a.pitch == 64);
  CHECK(surface_alignment(AmdR600ArrayMode::Tiled1DThin, tiling(4, 2), 4, 1, &a) && a.pitch == 8 && a.height == 8 && a.base == 256);
  CHECK(surface_alignment(AmdR600ArrayMode::Tiled1DThin, tiling(4, 2), 1, 1, &a) && a.pitch == 32);
  CHECK(surface_alignment(AmdR600ArrayMode::Tiled1DThin, tiling(4, 2), 16, 8, &a) && a.pitch == 8);
  CHECK(surface_alignment(AmdR600ArrayMode::Tiled2DThin, tiling(4, 2), 4, 1, &a) && a.pitch == 32 && a.height == 16 && a.base == 2048);
  CHECK(surface_alignment(AmdR600ArrayMode::Tiled2DThin, tiling(8, 4), 1, 1, &a) && a.pitch == 256 && a.height == 32 && a.base == 8192);
  CHECK(surface_alignment(AmdR600ArrayMode::Tiled2DThin, tiling(4, 1), 16, 8, &a) && a.pitch == 32 && a.height == 8 && a.base == 32768);
  // Refusals.
  CHECK(!surface_alignment(static_cast<AmdR600ArrayMode>(3), tiling(4, 2), 4, 1, &a));
  CHECK(!surface_alignment(AmdR600ArrayMode::Tiled2DThin, tiling(3, 2), 4, 1, &a));
  CHECK(!surface_alignment(AmdR600ArrayMode::Tiled2DThin, tiling(4, 3), 4, 1, &a));
  CHECK(!surface_alignment(AmdR600ArrayMode::Tiled2DThin, tiling(4, 2), 0, 1, &a));
  CHECK(!surface_alignment(AmdR600ArrayMode::Tiled2DThin, tiling(4, 2), 4, 3, &a));
  CHECK(!surface_alignment(AmdR600ArrayMode::Tiled2DThin, AmdR600Tiling{4, 2, 0}, 4, 1, &a));
  AmdR600ArrayMode mode;
  CHECK(array_mode_from_field(4, &mode) && mode == AmdR600ArrayMode::Tiled2DThin);
  CHECK(!array_mode_from_field(3, &mode) && !array_mode_from_field(5, &mode) && !array_mode_from_field(15, &mode));
}

void test_element_sizes() {
  uint32_t b = 0;
  const uint32_t bits[] = {8, 16, 24, 32, 48, 64, 96, 128};
  const uint32_t want[] = {1, 2, 4, 4, 8, 8, 12, 16};
  for (uint32_t i = 0; i < 8; ++i) CHECK(element_bytes_for_bits(bits[i], &b) && b == want[i]);
  CHECK(!element_bytes_for_bits(0, &b) && !element_bytes_for_bits(12, &b) && !element_bytes_for_bits(256, &b));
  CHECK(kBlockBc1Bc4.valid() && kBlockBc2Bc3Bc5.valid() && kBlockSubsampled.valid());
  CHECK(!AmdR600Block{3, 1, 4}.valid() && !AmdR600Block{1, 1, 3}.valid() && !AmdR600Block{4, 2, 8}.valid());
}

void test_mip_chain_2d() {
  AmdR600SurfaceDesc d;
  d.mode = AmdR600ArrayMode::Tiled2DThin;
  d.width = 100;
  d.height = 50;
  d.levels = 3;
  AmdR600SurfaceLayout l;
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::Ok);
  CHECK(l.level_count == 3);
  CHECK(l.levels[0].pitch == 128 && l.levels[0].aligned_height == 64 && l.levels[0].bytes == 32768 && l.levels[0].offset == 0);
  CHECK(l.levels[1].width == 64 && l.levels[1].height == 32 && l.levels[1].pitch == 64 && l.levels[1].aligned_height == 32);
  CHECK(l.levels[1].bytes == 8192 && l.levels[1].offset == 32768);
  CHECK(l.levels[2].width == 32 && l.levels[2].height == 16 && l.levels[2].bytes == 2048 && l.levels[2].offset == 40960);
  CHECK(l.total_bytes == 43008 && l.base_bytes == 32768 && l.mip_bytes == 10240);
  CHECK(l.pitch_field() == 15 && l.slice_field() == 127);
  CHECK(base_field(0x12345600ull) == 0x123456u && base_field(0xFF00000000ull) == 0xFF000000u);
  // Level 1 is placed at the next base-aligned offset even when level 0 ends off the alignment.
  d.mode = AmdR600ArrayMode::LinearAligned;
  d.width = 65;
  d.height = 3;
  d.levels = 2;
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::Ok);
  CHECK(l.levels[0].pitch == 128 && l.levels[0].bytes == 128 * 3 * 4 && l.levels[1].offset == 1536);
  CHECK(l.levels[1].width == 32 && l.levels[1].height == 1 && l.levels[1].pitch == 64);
}

void test_cube_volume_array_blocks() {
  AmdR600SurfaceDesc d;
  d.kind = AmdR600SurfaceKind::Cube;
  d.width = d.height = 64;
  AmdR600SurfaceLayout l;
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::Ok && l.levels[0].depth == 6 && l.total_bytes == 98304);
  d.height = 32;
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::BadSize);
  d = AmdR600SurfaceDesc{};
  d.mode = AmdR600ArrayMode::Tiled1DThin;
  d.kind = AmdR600SurfaceKind::Volume;
  d.width = d.height = 16;
  d.depth = 5;
  d.levels = 2;
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::Ok);
  CHECK(l.levels[0].bytes == 5120 && l.levels[1].depth == 2 && l.levels[1].bytes == 512 && l.levels[1].offset == 5120 && l.total_bytes == 5632);
  d = AmdR600SurfaceDesc{};
  d.kind = AmdR600SurfaceKind::Array;
  d.width = 64;
  d.height = 8;
  d.depth = 3;
  d.samples = 4;
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::Ok && l.total_bytes == 64ull * 8 * 4 * 4 * 3);
  d.levels = 2;
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::BadSamples);   // MSAA has one level
  d = AmdR600SurfaceDesc{};
  d.block = kBlockBc1Bc4;
  d.width = d.height = 256;
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::Ok && l.levels[0].pitch == 64 && l.total_bytes == 32768);
  d.block = kBlockSubsampled;
  d.width = 7;
  d.height = 2;
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::Ok && l.levels[0].pitch == 64 && l.total_bytes == 64 * 2 * 4);
}

void test_layout_refusals() {
  AmdR600SurfaceLayout l;
  AmdR600SurfaceDesc d;
  d.width = 100;
  d.height = 50;
  d.levels = 7;
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::Ok);
  d.levels = 8;
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::BadSize);
  d.levels = 0;
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::BadSize);
  d.levels = 1;
  d.width = 0;
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::BadSize);
  d.width = kMaxSurfaceDimension + 1;
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::BadSize);
  d.width = kMaxSurfaceDimension;
  d.height = kMaxSurfaceDimension;
  d.block.bytes = 16;
  d.samples = 8;
  d.kind = AmdR600SurfaceKind::Array;
  d.depth = kMaxSurfaceLayers;   // 8192 x 8192 x 16 x 8 x 8192 = 2^46 bytes
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::Ok && l.total_bytes == (1ull << 46));
  d.depth = kMaxSurfaceLayers + 1;
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::BadSize);
  d = AmdR600SurfaceDesc{};
  d.depth = 2;   // a plain 2D surface has one slice
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::BadSize);
  d = AmdR600SurfaceDesc{};
  d.samples = 3;
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::BadSamples);
  d.samples = 2;
  d.kind = AmdR600SurfaceKind::Cube;
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::BadSamples);
  d = AmdR600SurfaceDesc{};
  d.mode = static_cast<AmdR600ArrayMode>(5);
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::BadMode);
  d = AmdR600SurfaceDesc{};
  d.block.bytes = 5;
  CHECK(surface_layout(d, tiling(4, 2), &l) == AmdR600SurfaceStatus::BadBlock);
  CHECK(surface_layout(AmdR600SurfaceDesc{}, tiling(2, 2), &l) == AmdR600SurfaceStatus::BadTiling);
  CHECK(surface_status_name(AmdR600SurfaceStatus::TooLarge)[0] != 0);
}

void test_checker_surface_test() {
  AmdR600SurfaceCheck c;
  c.mode = AmdR600ArrayMode::Tiled2DThin;
  c.pitch = 128;
  c.height = 64;
  c.offset = 2048;
  c.buffer_bytes = 2048 + 32768;
  CHECK(check_surface(c, tiling(4, 2)) == AmdR600SurfaceStatus::Ok);
  c.buffer_bytes -= 1;
  CHECK(check_surface(c, tiling(4, 2)) == AmdR600SurfaceStatus::TooLarge);
  c.buffer_bytes += 1;
  c.slices = 2;
  CHECK(check_surface(c, tiling(4, 2)) == AmdR600SurfaceStatus::TooLarge);
  c.slices = 1;
  c.pitch = 100;
  CHECK(check_surface(c, tiling(4, 2)) == AmdR600SurfaceStatus::BadSize);
  c.pitch = 128;
  c.height = 60;
  CHECK(check_surface(c, tiling(4, 2)) == AmdR600SurfaceStatus::BadSize);
  c.height = 64;
  c.offset = 1024;
  CHECK(check_surface(c, tiling(4, 2)) == AmdR600SurfaceStatus::BadSize);
  c.offset = 1ull << 40;
  CHECK(check_surface(c, tiling(4, 2)) == AmdR600SurfaceStatus::TooLarge);
  c.offset = 0;
  c.pitch = 0xFFFFFFE0u;
  c.height = 0xFFFFFFF0u;
  c.slices = 0xFFFFFFFFu;
  c.bpe = 16;
  c.samples = 8;
  CHECK(check_surface(c, tiling(4, 2)) == AmdR600SurfaceStatus::TooLarge);   // overflow, refused
  c = AmdR600SurfaceCheck{};
  c.pitch = 64;
  c.height = 1;
  c.buffer_bytes = 256;
  CHECK(check_surface(c, tiling(4, 2)) == AmdR600SurfaceStatus::Ok);
  c.mode = static_cast<AmdR600ArrayMode>(3);
  CHECK(check_surface(c, tiling(4, 2)) == AmdR600SurfaceStatus::BadMode);
}

void test_cmask() {
  AmdR600Cmask c;
  CHECK(cmask_layout(300, 100, 1, tiling(4, 2), &c));
  CHECK(c.macro_width == 256 && c.macro_height == 128 && c.width == 512 && c.height == 128);
  CHECK(c.slice_bytes == 512 && c.bytes == 512 && c.alignment == 512 && c.block_max == 3);
  CHECK(cmask_layout(100, 100, 3, tiling(4, 1), &c));
  CHECK(c.macro_width == 128 && c.macro_height == 128 && c.slice_bytes == 256 && c.bytes == 768 && c.alignment == 256 && c.block_max == 0);
  CHECK(cmask_layout(8, 8, 1, tiling(8, 4), &c) && c.macro_width == 256 && c.macro_height == 256);
  CHECK(cmask_layout(8, 8, 1, tiling(8, 8), &c) && c.macro_width == 512 && c.macro_height == 256 && c.alignment == 2048);
  CHECK(!cmask_layout(0, 8, 1, tiling(4, 2), &c) && !cmask_layout(8, 8, 0, tiling(4, 2), &c) && !cmask_layout(8, 8, 1, tiling(4, 3), &c));
  CHECK(kClearedCmaskByte == 0xCC);
}

void test_fmask() {
  AmdR600Fmask f;
  CHECK(fmask_layout(100, 50, 1, 4, tiling(4, 2), &f));
  CHECK(f.bpe == 2 && f.pitch == 128 && f.aligned_height == 64 && f.slice_bytes == 16384 && f.tile_max == 127 && f.alignment == 2048);
  CHECK(fmask_layout(100, 50, 2, 2, tiling(4, 2), &f) && f.bpe == 2 && f.bytes == 32768);
  CHECK(fmask_layout(32, 16, 1, 8, tiling(4, 2), &f) && f.bpe == 8 && f.pitch == 32 && f.alignment == 4096);
  CHECK(!fmask_layout(32, 16, 1, 1, tiling(4, 2), &f) && !fmask_layout(32, 16, 1, 16, tiling(4, 2), &f));
  CHECK(!fmask_layout(32, 16, 0, 4, tiling(4, 2), &f) && !fmask_layout(0, 16, 1, 4, tiling(4, 2), &f));
}

void test_htile() {
  AmdR600Htile h;
  CHECK(htile_layout(1000, 300, 2, false, tiling(4, 4), &h));
  CHECK(h.cache_width == 64 && h.cache_height == 32 && h.width == 1024 && h.height == 512 && h.slice_bytes == 32768 && h.bytes == 65536);
  CHECK(htile_layout(100, 100, 1, true, tiling(4, 1), &h) && h.cache_width == 32 && h.cache_height == 16 && h.slice_bytes == 2048);
  CHECK(htile_layout(8, 8, 1, true, tiling(4, 2), &h) && h.cache_width == 32 && h.cache_height == 32 && h.slice_bytes == 4096);
  CHECK(htile_layout(8, 8, 1, false, tiling(8, 8), &h) && h.cache_width == 64 && h.cache_height == 64 && h.slice_bytes == 16384);
  CHECK(!htile_layout(7681, 100, 1, true, tiling(4, 2), &h));    // R6xx above 7680: no HTILE
  CHECK(!htile_layout(100, 7681, 1, true, tiling(4, 2), &h));
  CHECK(htile_layout(7681, 100, 1, false, tiling(4, 2), &h));    // R7xx has no such limit
  CHECK(htile_layout(7680, 7680, 1, true, tiling(4, 2), &h));
  CHECK(!htile_layout(0, 1, 1, false, tiling(4, 2), &h) && !htile_layout(1, 1, 1, false, tiling(4, 5), &h));
}

}  // namespace

int main() {
  test_alignment_table();
  test_element_sizes();
  test_mip_chain_2d();
  test_cube_volume_array_blocks();
  test_layout_refusals();
  test_checker_surface_test();
  test_cmask();
  test_fmask();
  test_htile();
  if (g_failed) {
    printf("AmdR600SurfaceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600SurfaceTest: all passed\n");
  return 0;
}
