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

// Tiling and surface layout of the Sandy Bridge unit (Gen6SandyBridge.md 9.5, 9.6, 9.7, 9.8). The tile formulas are compared with a
// second reading of the 9.7 prose (columns of 16 bytes, 8 x 8 blocks in column order with Morton order inside), and the layouts with
// values worked out by hand from the 9.8 rules (the arithmetic is written next to each case).
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelGen6Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Layout.hpp"

using namespace hardware::intel_gen6;
using hardware::intel_mem::FenceRegion;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// 9.7 prose, read independently of the bit lists.
uint32_t prose_y(uint32_t u, uint32_t v) { return (u / 16) * (16 * 32) + v * 16 + u % 16; }   // columns of 16 bytes x 32 rows
uint32_t prose_x(uint32_t u, uint32_t v) { return v * 512 + u; }                               // 8 rows of 512 bytes
uint32_t morton8(uint32_t x, uint32_t y) {                                                     // x bit 0 lowest
  uint32_t m = 0;
  for (uint32_t b = 0; b < 3; ++b) m |= ((x >> b) & 1u) << (2 * b) | ((y >> b) & 1u) << (2 * b + 1);
  return m;
}
uint32_t prose_w(uint32_t u, uint32_t v) { return ((u / 8) * 8 + v / 8) * 64 + morton8(u % 8, v % 8); }

void test_tile_formulas() {
  std::vector<uint8_t> seen_x(4096), seen_y(4096), seen_w(4096);
  for (uint32_t v = 0; v < 8; ++v)
    for (uint32_t u = 0; u < 512; ++u) {
      CHECK(x_tile_offset(u, v) == prose_x(u, v));
      seen_x[x_tile_offset(u, v)]++;
    }
  for (uint32_t v = 0; v < 32; ++v)
    for (uint32_t u = 0; u < 128; ++u) {
      CHECK(y_tile_offset(u, v) == prose_y(u, v));
      seen_y[y_tile_offset(u, v)]++;
    }
  for (uint32_t v = 0; v < 64; ++v)
    for (uint32_t u = 0; u < 64; ++u) {
      CHECK(w_tile_offset(u, v) == prose_w(u, v));
      seen_w[w_tile_offset(u, v)]++;
    }
  // Each is a bijection onto the 4 KiB tile.
  for (uint32_t i = 0; i < 4096; ++i) CHECK(seen_x[i] == 1 && seen_y[i] == 1 && seen_w[i] == 1);
  // Single bits of the W list: u0 u1 u2 at 0, 2, 4; v0 v1 at 1, 3; v[5:2] at 8:5; u[5:3] at 11:9.
  CHECK(w_tile_offset(1, 0) == 1 && w_tile_offset(0, 1) == 2 && w_tile_offset(2, 0) == 4 && w_tile_offset(0, 2) == 8);
  CHECK(w_tile_offset(4, 0) == 16 && w_tile_offset(0, 4) == 32 && w_tile_offset(0, 32) == 256 && w_tile_offset(8, 0) == 512);
  CHECK(w_tile_offset(63, 63) == 4095 && y_tile_offset(16, 0) == 512 && y_tile_offset(0, 1) == 16 && x_tile_offset(0, 1) == 512);
  CHECK(tile_shape(TileMode::X).pitch_bytes == 512 && tile_shape(TileMode::X).rows == 8);
  CHECK(tile_shape(TileMode::Y).pitch_bytes == 128 && tile_shape(TileMode::Y).rows == 32);
  CHECK(tile_shape(TileMode::W).pitch_bytes == 128 && tile_shape(TileMode::W).rows == 32);
}

void test_tiled_offsets() {
  // X, pitch 1024 (2 tiles per row): pixel byte 600 of row 9 is in tile (row 1, column 1) = tile 3, at v 1, u 88.
  CHECK(tiled_offset(TileMode::X, 1024, 600, 9).value_or(0) == 3 * 4096 + 512 + 88);
  // Y, pitch 256 (2 tiles per row): byte 130 of row 33: tile (1, 1) = 3, u 2, v 1.
  CHECK(tiled_offset(TileMode::Y, 256, 130, 33).value_or(0) == 3 * 4096 + 16 + 2);
  // W, pitch 256 (two 64-pixel tiles): pixel 70 of row 65: tile (1, 1) = 3, u 6, v 1.
  CHECK(tiled_offset(TileMode::W, 256, 70, 65).value_or(0) == 3 * 4096 + w_tile_offset(6, 1));
  CHECK(tiled_offset(TileMode::Linear, 100, 99, 3).value_or(0) == 399);
  // Rejected: pitch not a multiple of the tile width, x past the pitch, HiZ, a zero or too large pitch.
  CHECK(!tiled_offset(TileMode::X, 640, 0, 0).has_value());
  CHECK(!tiled_offset(TileMode::Y, 200, 0, 0).has_value());
  CHECK(!tiled_offset(TileMode::Y, 256, 256, 0).has_value());
  CHECK(!tiled_offset(TileMode::W, 256, 128, 0).has_value());
  CHECK(!tiled_offset(TileMode::Linear, 100, 100, 0).has_value());
  CHECK(!tiled_offset(TileMode::HiZ, 256, 0, 0).has_value());
  CHECK(!tiled_offset(TileMode::Linear, 0, 0, 0).has_value());
  CHECK(!tiled_offset(TileMode::Y, 256 * 1024, 0, 0).has_value());
  CHECK(pitch_valid(TileMode::Y, 128 * 1024) && !pitch_valid(TileMode::Y, 128 * 1024 + 128) && !pitch_valid(TileMode::HiZ, 256));
  // An offset at or past 2^48 is refused (nothing wraps).
  CHECK(!tiled_offset(TileMode::Linear, 128 * 1024, 0, 0xFFFFFFFFu).has_value());
  CHECK(tiled_offset(TileMode::Linear, 128 * 1024, 0, 0x7FFFFFFu).has_value());
  // 9.6 swizzle on the CPU path: X uses bit 9 ^ bit 10, Y and W bit 9 (W: the reference driver's stencil mapping, status file).
  const uint64_t x = tiled_offset(TileMode::X, 1024, 0, 1).value_or(0);   // 512: bit 9 set
  CHECK(cpu_offset(TileMode::X, 1024, 0, 1, true).value_or(0) == (x ^ 64));
  CHECK(cpu_offset(TileMode::X, 1024, 0, 3, true).value_or(0) == 1536);  // bits 9 and 10: no flip
  CHECK(cpu_offset(TileMode::Y, 256, 0, 32 + 0, true).value_or(0) == tiled_offset(TileMode::Y, 256, 0, 32).value_or(1));
  CHECK(cpu_offset(TileMode::Y, 256, 16, 0, true).value_or(0) == (512u ^ 64u));
  CHECK(cpu_offset(TileMode::W, 256, 8, 0, true).value_or(0) == (512u ^ 64u));
  CHECK(cpu_offset(TileMode::W, 256, 8, 8, true).value_or(0) == 512u);   // (row 8 sets bit 6, which bit 9 clears)
  CHECK(cpu_offset(TileMode::W, 256, 8, 0, false).value_or(0) == 512);
  CHECK(cpu_offset(TileMode::Y, 256, 16, 0, false).value_or(0) == 512);
  // Stencil pitch: twice the width in whole tiles.
  CHECK(stencil_pitch(1).value_or(0) == 128 && stencil_pitch(64).value_or(0) == 128 && stencil_pitch(65).value_or(0) == 256);
  CHECK(stencil_pitch(8192).value_or(0) == 16384 && !stencil_pitch(0).has_value() && !stencil_pitch(8193).has_value());
}

SurfaceDesc color(uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, TileMode tiling, uint16_t fmt = format::kR8g8b8a8Unorm) {
  SurfaceDesc d;
  d.format = fmt;
  d.width = w;
  d.height = h;
  d.levels = levels;
  d.layers = layers;
  d.tiling = tiling;
  return d;
}

// 11.11: the Y-tiled view of a W-tiled stencil buffer reaches the same byte as the stencil pixel it stands for, every pixel of two tile
// rows and columns; the reverse formula undoes it, and the 16 x 2 blocks of the view are the 8 x 4 blocks of the buffer.
void test_stencil_view() {
  printf("stencil view\n");
  constexpr uint32_t kPitch = 256;   // two W tiles across: 128 pixels, a 256-pixel-wide view
  uint32_t bad = 0, round_trip = 0, blocks = 0;
  std::vector<uint8_t> seen(size_t(kPitch) * 64, 0);
  for (uint32_t y = 0; y < 64; ++y)
    for (uint32_t x = 0; x < kPitch; ++x) {
      uint32_t wx = 0, wy = 0, bx = 0, by = 0;
      stencil_view_to_w(x, y, &wx, &wy);
      const Optional<uint64_t> as_y = tiled_offset(TileMode::Y, kPitch, x, y), as_w = tiled_offset(TileMode::W, kPitch, wx, wy);
      bad += !as_y.has_value() || !as_w.has_value() || as_y.value() != as_w.value();
      bad += cpu_offset(TileMode::Y, kPitch, x, y, true).value_or(1) != cpu_offset(TileMode::W, kPitch, wx, wy, true).value_or(2);
      w_to_stencil_view(wx, wy, &bx, &by);
      round_trip += bx != x || by != y;
      blocks += (wx >> 3) != (x >> 4) || (wy >> 2) != (y >> 1);
      if (wx < 128 && wy < 128) bad += seen[size_t(wy) * 128 + wx]++ != 0;   // (every stencil pixel once)
    }
  CHECK(bad == 0 && round_trip == 0 && blocks == 0);
}

void test_format_lookup() {
  const format::FormatInfo* rgba = format_info(format::kR8g8b8a8Unorm);
  CHECK(rgba != nullptr && rgba->bits_per_block == 32 && strcmp(rgba->name, "R8G8B8A8_UNORM") == 0);
  const format::FormatInfo* bc1 = format_info(0x186);
  CHECK(bc1 != nullptr && bc1->block_width == 4 && bc1->block_height == 4 && bc1->bits_per_block == 64);
  CHECK(format_info(0x000) != nullptr && format_info(0x19F) != nullptr);
  CHECK(format_info(0x009) == nullptr && format_info(0xFFFF) == nullptr);
  for (const format::FormatInfo& f : format::kFormats) CHECK(format_info(f.value) == &f);
}

void test_2d_mipmapped() {
  // 256 x 256 RGBA8, 9 levels, Y: i 4, j 2. h = 256 128 64 32 16 8 4 2 2, w1 128, w2 64.
  SurfaceLayout l;
  CHECK(compute_layout(color(256, 256, 9, 1, TileMode::Y), &l) == LayoutError::Ok);
  CHECK(l.scheme == LayoutScheme::Gen4_2d && l.align_i == 4 && l.align_j == 2 && l.vertical_alignment == 0);
  CHECK(l.level[1].x == 0 && l.level[1].y == 256 && l.level[2].x == 128 && l.level[2].y == 256);
  CHECK(l.level[3].x == 128 && l.level[3].y == 320 && l.level[4].y == 352 && l.level[5].y == 368);
  CHECK(l.level[6].y == 376 && l.level[7].y == 380 && l.level[8].y == 382 && l.level[8].height == 2 && l.level[8].width == 4);
  CHECK(l.slice_width == 256 && l.slice_height == 384);           // max(256, 128 + 64); max(256 + 128, 256 + 64 + ... + 2 + 2)
  CHECK(l.row_pitch == 1024 && l.rows == 384 && l.size == 1024 * 384);
  uint32_t x = 0, y = 0;
  CHECK(image_position(l, 3, 0, &x, &y) && x == 128 && y == 320);
  CHECK(!image_position(l, 9, 0, &x, &y) && !image_position(l, 0, 1, &x, &y));
  // Level 3 at byte 512 of row 320 of a Y surface with 8 tiles per row: tile (10, 4), no remainder.
  ImageAddress a;
  CHECK(image_address(l, 3, 0, &a) && a.offset == (10ull * 8 + 4) * 4096 && a.x_elements == 0 && a.y_rows == 0);
  // Level 5 at (128, 368): tile row 11, remainder 16 rows.
  CHECK(image_address(l, 5, 0, &a) && a.offset == (11ull * 8 + 4) * 4096 && a.y_rows == 16);
  uint64_t off = 0;
  CHECK(element_offset(l, 3, 0, 1, 2, false, &off) && off == tiled_offset(TileMode::Y, 1024, 512 + 4, 322).value_or(1));
  CHECK(!element_offset(l, 3, 0, 32, 0, false, &off));   // level 3 is 32 wide
  CHECK(!element_offset(l, 3, 0, 0, 32, false, &off));
}

void test_2d_array_and_levels() {
  // 64 x 64 RGBA8, 1 level, 3 layers, X: h0 64, h1 32, QPitch 64 + 32 + 11 * 2 = 118; height 118 * 2 + 64 = 300.
  SurfaceLayout l;
  CHECK(compute_layout(color(64, 64, 1, 3, TileMode::X), &l) == LayoutError::Ok);
  CHECK(l.layer_pitch == 118 && l.qpitch_elements == 118 && l.total_height == 300);
  CHECK(l.row_pitch == 512 && l.rows == 300 && l.size == 512 * 304);   // 256 bytes rounded to an X tile; 300 rows to 304
  uint32_t x = 0, y = 0;
  CHECK(image_position(l, 0, 2, &x, &y) && x == 0 && y == 236);
  CHECK(!image_position(l, 0, 3, &x, &y));
  ImageAddress a;
  CHECK(image_address(l, 0, 1, &a) && a.offset == 14ull * 4096 && a.y_rows == 6);   // row 118: tile row 14, 6 rows in
  // Two levels: slice height max(h0 + h1, h0) = 96, width 64.
  CHECK(compute_layout(color(64, 64, 2, 1, TileMode::X), &l) == LayoutError::Ok);
  CHECK(l.slice_height == 96 && l.slice_width == 64 && l.layer_pitch == 0);
  // Narrow: 4 x 64, 3 levels: w0 4, w1 4 (2 aligned up), w2 4: width max(4, 8) = 8.
  CHECK(compute_layout(color(4, 64, 3, 1, TileMode::Linear), &l) == LayoutError::Ok);
  CHECK(l.slice_width == 8 && l.level[2].x == 4 && l.row_pitch == 32);
  // Linear 1D array of RGBA8: rows are its layers, QPitch h0 2 + h1 2 + 22.
  SurfaceDesc d = color(100, 1, 1, 4, TileMode::Linear);
  d.dim = SurfaceDim::D1;
  CHECK(compute_layout(d, &l) == LayoutError::Ok && l.layer_pitch == 26 && l.total_height == 26 * 3 + 2 && l.row_pitch == 400);
  CHECK(image_address(l, 0, 2, &a) && a.offset == 52ull * 400);
  // Cube: 6 layers.
  d = color(32, 32, 1, 1, TileMode::Y);
  d.dim = SurfaceDim::Cube;
  CHECK(compute_layout(d, &l) == LayoutError::Ok && l.layers == 6 && l.layer_pitch == 32 + 16 + 22 && l.total_height == 70 * 5 + 32);
}

void test_compressed() {
  // BC1 64 x 64, 2 levels, 2 layers, Y: i = j = 4; QPitch (64 + 32 + 44) / 4 = 35 element rows; height 140 + 96 = 236 samples, 59 rows.
  SurfaceLayout l;
  CHECK(compute_layout(color(64, 64, 2, 2, TileMode::Y, 0x186), &l) == LayoutError::Ok);
  CHECK(l.align_i == 4 && l.align_j == 4 && l.vertical_alignment == 1);
  CHECK(l.layer_pitch == 140 && l.qpitch_elements == 35 && l.total_height == 236 && l.rows == 59);
  CHECK(l.row_pitch == 128 && l.size == 128 * 64);   // 16 blocks of 8 bytes; 59 rows to 64
  ImageAddress a;
  CHECK(image_address(l, 1, 1, &a) && a.offset == 4096 && a.y_rows == 19);   // element row (140 + 64) / 4 = 51: tile row 1, 19 rows in
  uint64_t off = 0;
  CHECK(element_offset(l, 1, 0, 7, 7, false, &off) && off == tiled_offset(TileMode::Y, 128, 56, 23).value_or(1));
  CHECK(!element_offset(l, 1, 0, 8, 0, false, &off));   // level 1 is 32 samples = 8 blocks wide
  // FXT1 has 8 x 4 blocks: i 8.
  CHECK(compute_layout(color(64, 64, 1, 1, TileMode::Y, 0x192), &l) == LayoutError::Ok && l.align_i == 8 && l.align_j == 4);
}

void test_multisampled() {
  // 4x 100 x 50 RGBA8, Y: physically 200 x 100, i = j = 4; pitch 800 -> 896, rows 100 -> 128.
  SurfaceDesc d = color(100, 50, 1, 1, TileMode::Y);
  d.samples = 4;
  SurfaceLayout l;
  CHECK(compute_layout(d, &l) == LayoutError::Ok);
  CHECK(l.phys_width == 200 && l.phys_height == 100 && l.align_j == 4 && l.vertical_alignment == 1);
  CHECK(l.row_pitch == 896 && l.size == 896 * 128);
  // An array whose height modulo 4 is 1 gets 4 more rows: 4x 49 high: H0 98, h0 100, h1 52 (49 aligned to 4): 100 + 52 + 44 + 4.
  d = color(16, 49, 1, 2, TileMode::Y);
  d.samples = 4;
  CHECK(compute_layout(d, &l) == LayoutError::Ok && l.layer_pitch == 200);
  d.height = 48;
  CHECK(compute_layout(d, &l) == LayoutError::Ok && l.layer_pitch == 96 + 48 + 44);
  uint32_t sx = 0, sy = 0;
  // 11.11's interleave: pixel 5 is the odd one of the pair 4, 5 (view columns 8 to 11), row 7 the odd one of 6, 7 (rows 12 to 15).
  CHECK(interleaved_sample(5, 7, 0, &sx, &sy) && sx == 9 && sy == 13);
  CHECK(interleaved_sample(5, 7, 3, &sx, &sy) && sx == 11 && sy == 15);
  CHECK(interleaved_sample(5, 7, 1, &sx, &sy) && sx == 11 && sy == 13 && !interleaved_sample(5, 7, 4, &sx, &sy));
  CHECK(interleaved_sample(4, 6, 2, &sx, &sy) && sx == 8 && sy == 14);
  // Every sample of a 4 x 4 block of pixels lands on its own position of the 8 x 8 view block: a bijection.
  {
    bool seen[8][8] = {};
    uint32_t distinct = 0;
    for (uint32_t y = 0; y < 4; ++y)
      for (uint32_t x = 0; x < 4; ++x)
        for (uint32_t s = 0; s < 4; ++s)
          if (interleaved_sample(x, y, s, &sx, &sy) && sx < 8 && sy < 8 && !seen[sy][sx]) {
            seen[sy][sx] = true;
            ++distinct;
          }
    CHECK(distinct == 64);
  }
  CHECK(!interleaved_sample(PipelineLimits::kMax2dSize, 0, 0, &sx, &sy));
  // Forbidden multisampled surfaces.
  d = color(64, 64, 2, 1, TileMode::Y);
  d.samples = 4;
  CHECK(compute_layout(d, &l) == LayoutError::BadSamples);                 // more than one level
  d.levels = 1;
  d.tiling = TileMode::Linear;
  CHECK(compute_layout(d, &l) == LayoutError::BadSamples);                 // linear
  d.tiling = TileMode::X;
  d.scanout = true;
  CHECK(compute_layout(d, &l) == LayoutError::BadSamples);                 // scanout
  d.scanout = false;
  d.format = format::kR32g32b32a32Float;                                   // 128 bits: no 4x MSAA
  CHECK(compute_layout(d, &l) == LayoutError::BadSamples);
  d.format = format::kR8g8b8a8Unorm;
  d.samples = 2;
  CHECK(compute_layout(d, &l) == LayoutError::BadSamples);
  d.samples = 8;
  CHECK(compute_layout(d, &l) == LayoutError::BadSamples);
  d.samples = 4;
  d.dim = SurfaceDim::Cube;
  CHECK(compute_layout(d, &l) == LayoutError::BadSamples);
}

void test_3d() {
  // 8 x 8 x 8 RGBA8, 4 levels, linear: rows 8 * 8, 4 * 2, 2 * 1, 2 * 1; starts 0, 64, 72, 74; width max(8, 8, 8, 4).
  SurfaceDesc d = color(8, 8, 4, 1, TileMode::Linear);
  d.dim = SurfaceDim::D3;
  d.depth = 8;
  SurfaceLayout l;
  CHECK(compute_layout(d, &l) == LayoutError::Ok && l.scheme == LayoutScheme::Gen4_3d);
  CHECK(l.level[1].y == 64 && l.level[2].y == 72 && l.level[3].y == 74 && l.total_height == 76 && l.total_width == 8);
  CHECK(l.level[1].depth == 4 && l.level[3].depth == 1 && l.row_pitch == 32 && l.size == 4096);
  uint32_t x = 0, y = 0;
  CHECK(image_position(l, 1, 3, &x, &y) && x == 4 && y == 68);   // 2 across: slice 3 at column 1, row 1
  CHECK(image_position(l, 0, 7, &x, &y) && x == 0 && y == 56);
  CHECK(image_position(l, 2, 1, &x, &y) && x == 4 && y == 72);
  CHECK(!image_position(l, 1, 4, &x, &y));
  // 3D rules: layers, a depth buffer, the 2048 limit.
  d.layers = 2;
  CHECK(compute_layout(d, &l) == LayoutError::BadLayers);
  d.layers = 1;
  d.depth = 2049;
  CHECK(compute_layout(d, &l) == LayoutError::BadSize);
  d.depth = 2048;
  d.levels = 12;
  CHECK(compute_layout(d, &l) == LayoutError::Ok);   // the depth allows 12 levels
  d.levels = 13;
  CHECK(compute_layout(d, &l) == LayoutError::BadLevels);
}

void test_depth() {
  SurfaceDesc d;
  d.usage = SurfaceUsage::Depth;
  d.depth_format = DepthFormat::D16Unorm;
  d.width = 100;
  d.height = 30;
  SurfaceLayout l;
  CHECK(compute_layout(d, &l) == LayoutError::Ok && l.align_i == 4 && l.align_j == 4 && l.bytes_per_block == 2);
  CHECK(l.slice_height == 32 && l.row_pitch == 256 && l.size == 8192);   // 200 bytes -> 256; 32 rows: 2 tiles
  d.tiling = TileMode::X;
  CHECK(compute_layout(d, &l) == LayoutError::BadTiling);   // depth is Y only
  d.tiling = TileMode::Linear;
  CHECK(compute_layout(d, &l) == LayoutError::BadTiling);
  d.tiling = TileMode::Y;
  d.depth_format = static_cast<DepthFormat>(2);
  CHECK(compute_layout(d, &l) == LayoutError::BadFormat);
}

void test_stencil_hiz() {
  // Stencil 100 x 60, one level: H 60; 128 x 64 samples; pitch 256; 2 tiles.
  SurfaceDesc d;
  d.usage = SurfaceUsage::Stencil;
  d.tiling = TileMode::W;
  d.width = 100;
  d.height = 60;
  SurfaceLayout l;
  CHECK(compute_layout(d, &l) == LayoutError::Ok && l.scheme == LayoutScheme::Gen6StencilHiz);
  CHECK(l.row_pitch == 256 && l.size == 8192 && l.total_width == 128 && l.total_height == 64);
  CHECK(l.row_pitch == stencil_pitch(100).value_or(0));
  // Three levels, two layers: H 60, H * A 120 -> 128; level 1 at (0, 128), level 2 at (64, 128) (level 1 is 50 -> 64 wide).
  d.levels = 3;
  d.layers = 2;
  CHECK(compute_layout(d, &l) == LayoutError::Ok);
  CHECK(l.level[1].x == 0 && l.level[1].y == 128 && l.level[2].x == 64 && l.level[2].y == 128 && l.level[2].height == 128);
  CHECK(l.total_width == 128 && l.total_height == 256 && l.size == 8 * 4096 && l.layer_pitch == 60);
  uint32_t x = 0, y = 0;
  CHECK(image_position(l, 2, 1, &x, &y) && x == 64 && y == 188);
  ImageAddress a;
  CHECK(image_address(l, 2, 0, &a) && a.offset == (2ull * 2 + 1) * 4096 && a.x_elements == 0 && a.y_rows == 0);
  CHECK(!image_address(l, 2, 1, &a));   // the layer is chosen by "minimum array element", not by address
  uint64_t off = 0;
  CHECK(element_offset(l, 2, 1, 3, 4, false, &off) && off == tiled_offset(TileMode::W, 256, 67, 192).value_or(1));
  CHECK(!element_offset(l, 2, 1, 0, 60, false, &off));   // a layer is H = 60 rows
  // Four levels: level 3 right of level 2.
  d.levels = 4;
  d.width = 256;
  CHECK(compute_layout(d, &l) == LayoutError::Ok && l.level[2].x == 128 && l.level[3].x == 192 && l.total_width == 256);
  // HiZ of a 1920 x 1080 depth buffer: pitch align(1920, 128) / 8 * 16 = 3840, rows align(1080, 64) / 4 = 272.
  SurfaceDesc h;
  h.usage = SurfaceUsage::HiZ;
  h.tiling = TileMode::HiZ;
  h.width = 1920;
  h.height = 1080;
  CHECK(compute_layout(h, &l) == LayoutError::Ok && l.row_pitch == 3840 && l.rows == 272 && l.size == 3840ull * 272);
  CHECK(l.align_i == 8 && l.align_j == 4);
  CHECK(!element_offset(l, 0, 0, 0, 0, false, &off));   // opaque
  // Two levels of HiZ: level 1 at y 1088, its tile row 1088 / 64 = 17 of 15 tiles.
  h.levels = 2;
  CHECK(compute_layout(h, &l) == LayoutError::Ok && l.level[1].y == 1088);
  CHECK(image_address(l, 1, 0, &a) && a.offset == 17ull * 15 * 4096 && a.y_rows == 0);
  // Tilings each usage must have.
  d.tiling = TileMode::Y;
  CHECK(compute_layout(d, &l) == LayoutError::BadTiling);
  h.tiling = TileMode::Y;
  CHECK(compute_layout(h, &l) == LayoutError::BadTiling);
}

void test_rejections() {
  SurfaceLayout l;
  l.row_pitch = 12345;
  CHECK(compute_layout(color(0, 4, 1, 1, TileMode::Y), &l) == LayoutError::BadSize);
  CHECK(l.row_pitch == 12345);   // untouched on failure
  CHECK(compute_layout(color(8193, 4, 1, 1, TileMode::Y), &l) == LayoutError::BadSize);
  CHECK(compute_layout(color(8192, 8192, 14, 1, TileMode::Y), &l) == LayoutError::Ok);
  CHECK(compute_layout(color(8192, 8192, 15, 1, TileMode::Y), &l) == LayoutError::BadLevels);
  CHECK(compute_layout(color(4, 4, 4, 1, TileMode::Y), &l) == LayoutError::BadLevels);   // 4 allows 3 levels
  CHECK(compute_layout(color(4, 4, 0, 1, TileMode::Y), &l) == LayoutError::BadLevels);
  CHECK(compute_layout(color(4, 4, 1, 0, TileMode::Y), &l) == LayoutError::BadLayers);
  CHECK(compute_layout(color(4, 4, 1, 513, TileMode::Y), &l) == LayoutError::BadLayers);
  CHECK(compute_layout(color(4, 4, 1, 512, TileMode::Y), &l) == LayoutError::Ok);
  CHECK(compute_layout(color(4, 4, 1, 1, TileMode::Y, 0x009), &l) == LayoutError::BadFormat);   // no such format
  CHECK(compute_layout(color(4, 4, 1, 1, TileMode::Y, 0x18E), &l) == LayoutError::BadFormat);   // MONO8: 1 bit per block
  CHECK(compute_layout(color(4, 4, 1, 1, TileMode::Y, 0x193), &l) == LayoutError::BadFormat);   // R8G8B8_UNORM: vertex input only
  CHECK(compute_layout(color(4, 4, 1, 1, TileMode::Y, format::kR32g32b32Float), &l) == LayoutError::BadTiling);   // 12 bytes, tiled
  CHECK(compute_layout(color(4, 4, 1, 1, TileMode::Linear, format::kR32g32b32Float), &l) == LayoutError::Ok);
  CHECK(compute_layout(color(4, 4, 1, 1, TileMode::W), &l) == LayoutError::BadTiling);
  SurfaceDesc d = color(4, 4, 1, 1, TileMode::Y);
  d.scanout = true;
  CHECK(compute_layout(d, &l) == LayoutError::BadTiling);   // scanout: X or linear
  d.tiling = TileMode::Linear;
  d.width = 10;
  CHECK(compute_layout(d, &l) == LayoutError::Ok && l.row_pitch == 64);   // 40 bytes, 64-byte aligned for the display
  d = color(4, 2, 1, 1, TileMode::Y);
  d.dim = SurfaceDim::D1;
  CHECK(compute_layout(d, &l) == LayoutError::BadSize);
  d = color(4, 8, 1, 1, TileMode::Y);
  d.dim = SurfaceDim::Cube;
  CHECK(compute_layout(d, &l) == LayoutError::BadSize);
  d.height = 4;
  d.layers = 2;
  CHECK(compute_layout(d, &l) == LayoutError::BadLayers);
  // The widest pitch: 8192 x 16 bytes is exactly 128 KiB.
  CHECK(compute_layout(color(8192, 1, 1, 1, TileMode::Linear, format::kR32g32b32a32Float), &l) == LayoutError::Ok);
  CHECK(l.row_pitch == 128 * 1024);
  // The largest array is bounded in 64 bits.
  CHECK(compute_layout(color(8192, 8192, 1, 512, TileMode::Y, format::kR32g32b32a32Float), &l) == LayoutError::Ok);
  CHECK(l.size == uint64_t{128 * 1024} * ((uint64_t{8192 + 4096 + 22} * 511 + 8192 + 31) / 32 * 32));
}

void test_fences() {
  const Optional<Identity> id = identify(0x8086, 0x0116, 0x03, 0x00, 9);
  CHECK(id.has_value());
  const auto dev = id.value().device();
  // A 1024 x 768 X-tiled RGBA8 scanout: pitch 4096, 768 rows (96 tile rows), 3 MiB.
  SurfaceDesc d = color(1024, 768, 1, 1, TileMode::X);
  d.scanout = true;
  SurfaceLayout l;
  CHECK(compute_layout(d, &l) == LayoutError::Ok && l.row_pitch == 4096 && l.size == 3u << 20);
  FenceRegion r;
  CHECK(fence_region(l, 0x00400000, &r) && r.start == 0x00400000 && r.size == 3u << 20 && r.stride == 4096);
  uint64_t value = 0;
  CHECK(hardware::intel_mem::fence_encode(dev, r, &value) == MemStatus::Ok);
  // 9.5: valid, X, start bits 31:12, pitch / 128 - 1 at 43:32, last page at 63:44.
  const uint64_t last = 0x00400000 + (3u << 20) - 4096;
  CHECK(value == ((last >> 12) << 44 | uint64_t{4096 / 128 - 1} << 32 | 0x00400000 | 1));
  // Y tiling sets bit 1.
  CHECK(compute_layout(color(256, 64, 1, 1, TileMode::Y), &l) == LayoutError::Ok);
  CHECK(fence_region(l, 0x10000, &r) && hardware::intel_mem::fence_encode(dev, r, &value) == MemStatus::Ok && (value & 3) == 3);
  CHECK(hardware::intel_mem::max_pitch(dev) == 0x400);
  // Not fenceable: linear, W, an unaligned address, past 4 GiB, a pitch beyond 0x400 units.
  CHECK(!fence_region(l, 0x10001, &r));
  CHECK(!fence_region(l, (uint64_t{1} << 32) - 4096, &r));
  CHECK(compute_layout(color(64, 64, 1, 1, TileMode::Linear), &l) == LayoutError::Ok && !fence_region(l, 0, &r));
}

// 9.5 and 7.2 step 5 through intel_mem::IntelMemFences on the GT model: 16 fences at 0x100000 + 8 n, the update order (low 0, read back,
// high, low with valid, read back), clearing, the restore after resume, and the Sandy Bridge pitch limit.
void test_fence_registers() {
  using namespace hardware::intel_mem;
  const IntelMemDevice dev = identify(0x8086, 0x0102, 0x03, 0x00, 9).value().device();
  drivertest::FakeIntelGen6Gt gt;
  drivertest::FakeDriverTime time;
  IntelMemForcewake::Config fc;
  fc.device = dev;
  IntelMemForcewake fw(gt.regs, time, fc);
  IntelMemUncore uncore(gt.regs, time, fw, dev);
  CHECK(fw.reset() == ForcewakeStatus::Ok && uncore.start());
  IntelMemFences fences(uncore);
  CHECK(fences.count() == 16);
  for (uint32_t n = 0; n < 16; ++n) CHECK(fence_register(dev, n) == 0x100000 + 8 * n);
  SurfaceLayout l;
  CHECK(compute_layout(color(1024, 768, 1, 1, TileMode::X), &l) == LayoutError::Ok);
  FenceRegion r;
  CHECK(fence_region(l, 0x00400000, &r));
  uint64_t value = 0;
  CHECK(fence_encode(dev, r, &value) == MemStatus::Ok);
  gt.regs.clear_log();
  uint32_t index = 99;
  CHECK(fences.pin(7, r, nullptr, &index) == MemStatus::Ok && index == 0);
  CHECK(gt.regs.wrote_exactly({{0x100000, 0}, {0x100004, value >> 32}, {0x100000, value & 0xFFFFFFFFu}}));
  CHECK(gt.regs.read_count(0x100000) == 2);   // read back after the clear and after the final write
  fences.unpin(7);
  gt.regs.clear_log();
  CHECK(fences.release(7) == MemStatus::Ok);
  CHECK(gt.regs.wrote_exactly({{0x100000, 0}, {0x100004, 0}}));
  // Resume: the registers written again from the software state.
  CHECK(fences.pin(8, r, nullptr, &index) == MemStatus::Ok);
  gt.regs.poke(0x100000, 0);
  gt.regs.poke(0x100004, 0);
  CHECK(fences.restore() == MemStatus::Ok);
  CHECK(gt.regs.peek(0x100000) == (value & 0xFFFFFFFFu) && gt.regs.peek(0x100004) == (value >> 32));
  // 0x400 units of 128 bytes is the largest pitch; one more X tile is refused.
  r.stride = 0x400 * 128;
  r.size = uint64_t{r.stride} * 8;
  CHECK(fence_encode(dev, r, &value) == MemStatus::Ok);
  r.stride += 512;
  r.size = uint64_t{r.stride} * 8;
  CHECK(fence_encode(dev, r, &value) == MemStatus::BadArgument);
  CHECK(gt.regs.violations().empty());
}

}  // namespace

int main() {
  test_stencil_view();
  test_tile_formulas();
  test_tiled_offsets();
  test_format_lookup();
  test_2d_mipmapped();
  test_2d_array_and_levels();
  test_compressed();
  test_multisampled();
  test_3d();
  test_depth();
  test_stencil_hiz();
  test_rejections();
  test_fences();
  test_fence_registers();
  if (g_failed) {
    printf("IntelGen6LayoutTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen6LayoutTest: all passed\n");
  return 0;
}
