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

// Tiling and surface layout (docs/Hardware/AMD/EvergreenNorthernIslands.md 9.5): the tile_config codes, the 2D parameter codes, Mesa's
// parameter choice, the constraints, and miptree layouts in every array mode worked out by hand from the document's rules, with the
// 1D fallback of small levels, MSAA tile splits and the stencil plane of a depth/stencil surface. A random sweep checks the invariants
// (aligned pitches, increasing offsets, nothing wraps) under ASan/UBSan.
#include <stdint.h>
#include <stdio.h>
#include <random>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSurface.hpp"

using namespace hardware::amd_evergreen::surface;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

TilingConfig config(uint32_t pipes, uint32_t banks, uint32_t group, uint32_t row) {
  TilingConfig c;
  c.pipes = pipes, c.banks = banks, c.group_bytes = group, c.row_bytes = row;
  return c;
}

void codes() {
  TilingConfig c;
  CHECK(decode_tile_config(0x1012, &c) && c.pipes == 4 && c.banks == 8 && c.group_bytes == 256 && c.row_bytes == 2048);
  CHECK(decode_tile_config(0x2123, &c) && c.pipes == 8 && c.banks == 16 && c.group_bytes == 512 && c.row_bytes == 4096);
  CHECK(!decode_tile_config(0x0004, &c) && !decode_tile_config(0x0030, &c) && !decode_tile_config(0x0200, &c) &&
        !decode_tile_config(0x3000, &c));
  uint32_t round = 0;
  for (uint32_t p = 0; p < 4; ++p)
    for (uint32_t b = 0; b < 3; ++b)
      for (uint32_t g = 0; g < 2; ++g)
        for (uint32_t r = 0; r < 3; ++r) {
          const uint32_t word = p | (b << 4) | (g << 8) | (r << 12);
          uint32_t back = 0;
          CHECK(decode_tile_config(word, &c) && encode_tile_config(c, &back) && back == word);
          ++round;
        }
  CHECK(round == 72);
  CHECK(!encode_tile_config(config(3, 8, 256, 1024), &round) && !encode_tile_config(config(4, 32, 256, 1024), &round));

  uint32_t code = 99, value = 0;
  CHECK(num_banks_code(2, &code) && code == 0 && num_banks_code(16, &code) && code == 3);
  CHECK(!num_banks_code(1, &code) && !num_banks_code(32, &code) && !num_banks_code(6, &code));
  CHECK(tile_split_code(64, &code) && code == 0 && tile_split_code(4096, &code) && code == 6 && !tile_split_code(8192, &code) &&
        !tile_split_code(32, &code) && !tile_split_code(96, &code));
  CHECK(dimension_code(1, &code) && code == 0 && dimension_code(8, &code) && code == 3 && !dimension_code(16, &code) &&
        !dimension_code(0, &code) && !dimension_code(3, &code));
  CHECK(num_banks_from_code(3, &value) && value == 16 && !num_banks_from_code(4, &value));
  CHECK(tile_split_from_code(6, &value) && value == 4096 && !tile_split_from_code(7, &value));
  CHECK(dimension_from_code(2, &value) && value == 4 && !dimension_from_code(4, &value));
}

SurfaceRequest colour(uint32_t w, uint32_t h, uint32_t bpe, ArrayMode mode) {
  SurfaceRequest r;
  r.width = w, r.height = h, r.bpe = bpe, r.mode = mode;
  return r;
}

void linear() {
  const TilingConfig c = config(4, 8, 256, 2048);
  SurfaceLayout s;
  CHECK(layout_surface(c, colour(100, 10, 4, ArrayMode::LinearAligned), &s) == SurfaceError::Ok);
  CHECK(s.mode == ArrayMode::LinearAligned && s.level[0].nblk_x == 128 && s.level[0].nblk_y == 10 && s.level[0].slice_bytes == 5120 &&
        s.base_alignment == 256 && s.bytes == 5120 && s.total_bytes == 5120);
  // Linear general: group / bpe (bpe 1: 256), the scanout minimum (64 or 32).
  CHECK(layout_surface(c, colour(10, 3, 1, ArrayMode::LinearGeneral), &s) == SurfaceError::Ok && s.level[0].nblk_x == 256);
  SurfaceRequest r = colour(10, 3, 16, ArrayMode::LinearGeneral);
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.level[0].nblk_x == 16);
  r.scanout = true;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.level[0].nblk_x == 32);
  // Group 512 raises the base alignment.
  CHECK(layout_surface(config(4, 8, 512, 2048), colour(10, 3, 16, ArrayMode::LinearGeneral), &s) == SurfaceError::Ok &&
        s.base_alignment == 512 && s.level[0].nblk_x == 32);
  // Mip levels: level 0 aligned to the base alignment, later levels power-of-two sized and packed.
  r = colour(100, 30, 4, ArrayMode::LinearAligned);
  r.levels = 3;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok);
  // L0 128 x 30 x 4 = 15360 (a multiple of 256); L1 50 -> 64 wide, 15 -> 16 high: 64 x 16 x 4 = 4096; L2 32 x 8: 64 x 8 x 4 = 2048.
  CHECK(s.level[0].bytes == 15360 && s.level[1].offset == 15360 && s.level[1].width == 64 && s.level[1].height == 16 &&
        s.level[1].bytes == 4096 && s.level[2].offset == 19456 && s.level[2].nblk_x == 64 && s.level[2].bytes == 2048 &&
        s.bytes == 21504);
  r = colour(65, 1, 4, ArrayMode::LinearAligned);
  r.levels = 2;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.level[0].bytes == 512 && s.level[1].offset == 512);
  r = colour(1, 1, 1, ArrayMode::LinearGeneral);
  r.levels = 2;   // level 0 of 256 bytes ends aligned
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.level[0].bytes == 256 && s.level[1].offset == 256);
  r = colour(1, 1, 2, ArrayMode::LinearGeneral);
  r.levels = 2;   // 128 x 1 x 2 = 256
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.level[1].offset == 256);
  r = colour(1, 1, 4, ArrayMode::LinearAligned);
  r.levels = 2;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.level[0].bytes == 256);
}

void tiled_1d() {
  const TilingConfig c = config(4, 8, 256, 2048);
  SurfaceLayout s;
  SurfaceRequest r = colour(1920, 1080, 4, ArrayMode::Tiled1D);
  r.scanout = true;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.level[0].nblk_x == 1920 && s.level[0].nblk_y == 1080 &&
        s.level[0].slice_bytes == 8294400 && s.base_alignment == 256);
  // bpe 1: group / (8 x 1) = 32, scanout 64.
  r = colour(10, 10, 1, ArrayMode::Tiled1D);
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.level[0].nblk_x == 32 && s.level[0].nblk_y == 16);
  r.scanout = true;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.level[0].nblk_x == 64);
  // Compressed 4x4 blocks of 8 bytes: 100 x 50 pixels -> 25 x 13 blocks -> pitch 8 (group / 64 = 4), height 16.
  r = colour(100, 50, 8, ArrayMode::Tiled1D);
  r.block_width = r.block_height = 4;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.level[0].nblk_x == 32 && s.level[0].nblk_y == 16 &&
        s.level[0].slice_bytes == 32 * 16 * 8);
  // Array of 6 (a cube): layers multiply, not mip-reduced.
  r = colour(64, 64, 4, ArrayMode::Tiled1D);
  r.array_size = 6;
  r.levels = 2;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.level[0].layers == 6 && s.level[0].bytes == 6 * 64 * 64 * 4 &&
        s.level[1].layers == 6 && s.level[1].offset == s.level[0].bytes);
  // 3D: depth mip-reduced and rounded to a power of two.
  r = colour(64, 64, 4, ArrayMode::Tiled1D);
  r.depth = 5;
  r.levels = 3;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.level[0].layers == 5 && s.level[1].layers == 2 && s.level[2].layers == 1);
  // A depth surface asking for linear becomes 1D.
  r = colour(64, 64, 4, ArrayMode::LinearGeneral);
  r.depth_surface = true;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.mode == ArrayMode::Tiled1D);
}

void tiled_2d() {
  const TilingConfig c = config(4, 8, 256, 2048);
  SurfaceLayout s;
  SurfaceRequest r = colour(1920, 1080, 4, ArrayMode::Tiled2D);
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok);
  // Split = row 2048; tile bytes 256 -> bank height 2; aspect 1 << (log2(2 x 8 / 4) >> 1) = 2; macro tile 64 x 64, 16 KiB.
  CHECK(s.mode == ArrayMode::Tiled2D && s.tiling.tile_split == 2048 && s.tiling.stencil_tile_split == 1024 &&
        s.tiling.bank_width == 1 && s.tiling.bank_height == 2 && s.tiling.macro_aspect == 2);
  CHECK(s.level[0].nblk_x == 1920 && s.level[0].nblk_y == 1088 && s.level[0].slice_bytes == 30ull * 17 * 16384 &&
        s.base_alignment == 16384);
  // Small levels fall back to 1D (single sample).
  r = colour(64, 64, 4, ArrayMode::Tiled2D);
  r.levels = 3;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok);
  CHECK(s.level[0].mode == ArrayMode::Tiled2D && s.level[0].bytes == 16384 && s.level[1].mode == ArrayMode::Tiled1D &&
        s.level[1].offset == 16384 && s.level[1].bytes == 4096 && s.level[2].mode == ArrayMode::Tiled1D &&
        s.level[2].offset == 20480 && s.level[2].bytes == 1024 && s.bytes == 21504);
  // An FMASK surface never falls back.
  r.fmask = true;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.level[2].mode == ArrayMode::Tiled2D && s.level[2].nblk_x == 64);
  // Without 2D support (DRM minor < 16) a single-sample request is 1D.
  r = colour(64, 64, 4, ArrayMode::Tiled2D);
  r.tiling_2d_supported = false;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.mode == ArrayMode::Tiled1D);
  // bpe 1: tile bytes 64 -> bank height 4; aspect 1 << (log2(4 x 8 / 4) >> 1) = 2.
  r = colour(256, 256, 1, ArrayMode::Tiled2D);
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.tiling.bank_height == 4 && s.tiling.macro_aspect == 2);
  // Group 512 raises the bank height until 64 x bh >= 512.
  CHECK(layout_surface(config(2, 4, 512, 1024), r, &s) == SurfaceError::Ok && s.tiling.bank_height == 8 && s.tiling.macro_aspect == 4);
  // 8 pipes, 4 banks, bpe 16: tile 1024 bytes; split = row 1024; bank height 1; ratio 4 / 8 = 0 -> aspect 1.
  CHECK(layout_surface(config(8, 4, 256, 1024), colour(256, 256, 16, ArrayMode::Tiled2D), &s) == SurfaceError::Ok &&
        s.tiling.bank_height == 1 && s.tiling.macro_aspect == 1);
}

void msaa() {
  const TilingConfig c = config(4, 8, 256, 2048);
  SurfaceLayout s;
  SurfaceRequest r = colour(64, 64, 4, ArrayMode::LinearGeneral);
  r.samples = 4;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok);
  // Always 2D. Split max(2 x 4 x 64, 256) = 512; tile 1024 bytes -> 2 pieces; macro tile 32 x 64.
  CHECK(s.mode == ArrayMode::Tiled2D && s.tiling.tile_split == 512 && s.tiling.bank_height == 1 && s.tiling.macro_aspect == 1);
  CHECK(s.level[0].nblk_x == 64 && s.level[0].nblk_y == 64 && s.level[0].slice_bytes == 65536 && s.base_alignment == 16384);
  // The colour split is capped at 4096 (bpe 16 at 8x: 2048, still under).
  r.bpe = 16;
  r.samples = 8;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.tiling.tile_split == 2048);
  // Below one macro tile MSAA stays 2D (padded).
  r = colour(4, 4, 4, ArrayMode::Tiled2D);
  r.samples = 2;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.level[0].mode == ArrayMode::Tiled2D && s.level[0].nblk_x >= 32);
  // Depth splits 128 (2x, 4x), 256 (8x), 512 (16x, Cayman only); stencil 64.
  r = colour(64, 64, 4, ArrayMode::Tiled2D);
  r.depth_surface = true;
  r.samples = 2;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.tiling.tile_split == 128 && s.tiling.stencil_tile_split == 64);
  r.samples = 8;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.tiling.tile_split == 256);
  r.samples = 16;
  CHECK(layout_surface(c, r, &s) == SurfaceError::BadArgument);
  r.cayman = true;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.tiling.tile_split == 512);
  // MSAA without 2D tiling fails; MSAA with mip levels or depth is not a surface.
  r = colour(64, 64, 4, ArrayMode::Tiled2D);
  r.samples = 4;
  r.tiling_2d_supported = false;
  CHECK(layout_surface(c, r, &s) == SurfaceError::No2DTiling);
  r.tiling_2d_supported = true;
  r.levels = 2;
  CHECK(layout_surface(c, r, &s) == SurfaceError::BadArgument);
}

void depth_stencil() {
  const TilingConfig c = config(4, 8, 256, 2048);
  SurfaceLayout s;
  // 1D, width 16 (4 <= w < 32): level 0 pitch alignment x bpe -> 32, so that the stencil plane (bpe 1: alignment 32) matches.
  SurfaceRequest r = colour(16, 16, 4, ArrayMode::Tiled1D);
  r.depth_surface = r.has_stencil = true;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok);
  CHECK(s.level[0].nblk_x == 32 && s.level[0].bytes == 2048 && s.has_stencil && s.stencil_offset == 2048 &&
        s.stencil_level[0].nblk_x == 32 && s.stencil_level[0].bytes == 512 && s.stencil_level[0].offset == 2048 &&
        s.total_bytes == 2560);
  // Same surface with mips: only level 0 gets the multiplier.
  r.levels = 2;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.level[0].nblk_x == 32 && s.level[1].nblk_x == 8);
  // Width 2 (< 4): every level.
  r.width = 2;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.level[0].nblk_x == 32 && s.level[1].nblk_x == 32);
  // Width 64 (power of two, >= 32): no multiplier.
  r.width = 64;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.level[0].nblk_x == 64);
  // Width 100, one level, not a power of two: multiplier.
  r.width = 100;
  r.levels = 1;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.level[0].nblk_x == 128);
  // 2D: the bank height comes from the stencil tile bytes (split row / 2 = 1024; min(1024, 64) = 64 -> 4); aspect 2 -> macro tile
  // 64 x 128. The stencil plane sits after the depth miptree aligned to the base alignment.
  r = colour(256, 256, 4, ArrayMode::Tiled2D);
  r.depth_surface = r.has_stencil = true;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok);
  CHECK(s.tiling.bank_height == 4 && s.tiling.macro_aspect == 2 && s.tiling.stencil_tile_split == 1024);
  CHECK(s.stencil_offset % s.base_alignment == 0 && s.stencil_offset >= s.bytes && s.stencil_level[0].nblk_x == s.level[0].nblk_x &&
        s.stencil_level[0].nblk_y == s.level[0].nblk_y && s.stencil_level[0].slice_bytes == 256ull * 256);
  // 2D, width 8 (< 16): pitch alignment x 4 for every level.
  r.width = 8;
  r.height = 512;
  // Macro tile 64 wide: level 0 (8 blocks) falls back to 1D, with the 2D surface's multiplier: 8 x 4.
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.level[0].mode == ArrayMode::Tiled1D && s.level[0].nblk_x == 32 &&
        s.stencil_level[0].nblk_x == 32);
  // A stencil plane without a depth surface is refused.
  r = colour(64, 64, 4, ArrayMode::Tiled1D);
  r.has_stencil = true;
  CHECK(layout_surface(c, r, &s) == SurfaceError::BadArgument);
}

void parameters() {
  const TilingConfig c = config(4, 8, 256, 2048);
  Tiling2D t;
  t.bank_width = 1, t.bank_height = 1, t.macro_aspect = 1;
  CHECK(tiling_2d_valid(c, t, 4, 1, 1024));   // min(1024, 256) x 1 x 1 >= 256
  CHECK(!tiling_2d_valid(c, t, 1, 1, 1024));  // 64 < 256
  CHECK(!tiling_2d_valid(c, t, 4, 1, 32) && !tiling_2d_valid(c, t, 4, 1, 8192) && !tiling_2d_valid(c, t, 4, 1, 1000));
  t.macro_aspect = 16;
  CHECK(!tiling_2d_valid(c, t, 4, 1, 1024));
  t.macro_aspect = 8;
  CHECK(tiling_2d_valid(c, t, 4, 1, 1024) && !tiling_2d_valid(config(4, 4, 256, 2048), t, 4, 1, 1024));   // aspect <= banks
  t.macro_aspect = 1;
  t.bank_height = 3;
  CHECK(!tiling_2d_valid(c, t, 4, 1, 1024));
  t.bank_height = 16;
  CHECK(!tiling_2d_valid(c, t, 4, 1, 1024));
  t.bank_height = 1;
  t.bank_width = 0;
  CHECK(!tiling_2d_valid(c, t, 4, 1, 1024));
  // Given parameters are used as given and checked.
  SurfaceRequest r = colour(256, 256, 1, ArrayMode::Tiled2D);
  r.choose_2d = false;
  r.tiling.tile_split = 1024, r.tiling.bank_width = 1, r.tiling.bank_height = 1, r.tiling.macro_aspect = 1;
  SurfaceLayout s;
  CHECK(layout_surface(c, r, &s) == SurfaceError::BadTiling);
  r.tiling.bank_height = 4;
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.tiling.bank_height == 4 && s.tiling.macro_aspect == 1);
  // Non-2D surfaces get the sanity values: split 1024, aspect min(banks, 8), bank height raised for bpe 1.
  Tiling2D chosen;
  CHECK(choose_tiling_2d(c, colour(64, 64, 4, ArrayMode::Tiled1D), &chosen) == SurfaceError::Ok && chosen.tile_split == 1024 &&
        chosen.bank_width == 1 && chosen.bank_height == 1 && chosen.macro_aspect == 8);
  CHECK(choose_tiling_2d(c, colour(64, 64, 1, ArrayMode::Tiled1D), &chosen) == SurfaceError::Ok && chosen.bank_height == 4);
  CHECK(choose_tiling_2d(config(4, 4, 512, 2048), colour(64, 64, 1, ArrayMode::LinearAligned), &chosen) == SurfaceError::Ok &&
        chosen.bank_height == 8 && chosen.macro_aspect == 4);
}

void bad_requests() {
  const TilingConfig c = config(4, 8, 256, 2048);
  SurfaceLayout s;
  SurfaceRequest r = colour(0, 1, 4, ArrayMode::Tiled1D);
  CHECK(layout_surface(c, r, &s) == SurfaceError::BadArgument);
  r = colour(16385, 1, 4, ArrayMode::Tiled1D);
  CHECK(layout_surface(c, r, &s) == SurfaceError::BadArgument);
  r = colour(16384, 16384, 16, ArrayMode::Tiled2D);   // the largest surface
  CHECK(layout_surface(c, r, &s) == SurfaceError::Ok && s.bytes >= 16384ull * 16384 * 16);
  r.levels = 17;
  CHECK(layout_surface(c, r, &s) == SurfaceError::BadArgument);
  r = colour(64, 64, 3, ArrayMode::Tiled1D);
  CHECK(layout_surface(c, r, &s) == SurfaceError::BadArgument);
  r = colour(64, 64, 4, ArrayMode::Tiled1D);
  r.samples = 3;
  CHECK(layout_surface(c, r, &s) == SurfaceError::BadArgument);
  r.samples = 1;
  r.depth = 4, r.array_size = 2;
  CHECK(layout_surface(c, r, &s) == SurfaceError::BadArgument);
  r = colour(64, 64, 4, static_cast<ArrayMode>(3));
  CHECK(layout_surface(c, r, &s) == SurfaceError::BadArgument);
  r = colour(64, 64, 4, ArrayMode::Tiled1D);
  r.block_width = 2;
  CHECK(layout_surface(c, r, &s) == SurfaceError::BadArgument);
  CHECK(surface_error_name(SurfaceError::BadTiling)[0] != 0);
}

void sweep() {
  std::mt19937 rng(77);
  const ArrayMode modes[] = {ArrayMode::LinearGeneral, ArrayMode::LinearAligned, ArrayMode::Tiled1D, ArrayMode::Tiled2D};
  const uint32_t bpes[] = {1, 2, 4, 8, 16};
  const uint32_t samples[] = {1, 1, 1, 2, 4, 8};
  uint32_t laid = 0;
  for (int i = 0; i < 20000; ++i) {
    TilingConfig c;
    if (!decode_tile_config((rng() % 4) | ((rng() % 3) << 4) | ((rng() % 2) << 8) | ((rng() % 3) << 12), &c)) continue;
    SurfaceRequest r;
    r.width = 1 + rng() % 4096;
    r.height = 1 + rng() % 4096;
    r.bpe = bpes[rng() % 5];
    r.mode = modes[rng() % 4];
    r.samples = samples[rng() % 6];
    r.levels = r.samples > 1 ? 1 : 1 + rng() % 13;
    r.array_size = 1 + rng() % 3;
    r.scanout = rng() % 4 == 0;
    r.depth_surface = rng() % 3 == 0;
    r.has_stencil = r.depth_surface && rng() % 2 == 0;
    SurfaceLayout s;
    const SurfaceError e = layout_surface(c, r, &s);
    if (e != SurfaceError::Ok) {
      CHECK(e == SurfaceError::BadTiling);   // only when the chosen parameters cannot meet the group constraint
      continue;
    }
    ++laid;
    uint64_t end = 0;
    for (uint32_t l = 0; l < s.levels; ++l) {
      const SurfaceLevel& v = s.level[l];
      CHECK(v.offset >= end && v.nblk_x >= (v.width + r.block_width - 1) / r.block_width && v.nblk_y >= v.height);
      CHECK(v.bytes == v.slice_bytes * v.layers && v.slice_bytes >= uint64_t{v.nblk_x} * v.nblk_y * r.bpe * r.samples);
      end = v.offset + v.bytes;
    }
    CHECK(s.bytes >= end && s.level[0].offset == 0 && (s.levels < 2 || s.level[1].offset % s.base_alignment == 0));
    if (s.has_stencil) {
      CHECK(s.stencil_offset >= s.bytes && s.stencil_offset % s.base_alignment == 0 && s.total_bytes > s.stencil_offset);
      for (uint32_t l = 0; l < s.levels; ++l) {
        CHECK(s.stencil_level[l].width == s.level[l].width && s.stencil_level[l].offset >= s.stencil_offset);
      }
    }
  }
  CHECK(laid > 10000);
}

}  // namespace

int main() {
  codes();
  linear();
  tiled_1d();
  tiled_2d();
  msaa();
  depth_stencil();
  parameters();
  bad_requests();
  sweep();
  if (g_failed) {
    printf("AmdEvergreenSurfaceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenSurfaceTest: all passed\n");
  return 0;
}
