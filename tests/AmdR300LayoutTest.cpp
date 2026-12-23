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

// Buffer layout of R300-R500 (AMD/R300/AmdR300Layout) against docs/Hardware/AMD/R300.md 11.18 and the format tables of 11.12 and
// 11.13: the alignment table, the micro and macro choice (including the R300/R350 "strictly larger" rule), whole mip trees worked out
// by hand, non-power-of-two padding and the explicit pitch with its doubled macro alignment, block formats and the one-bit formats,
// cube and 3D textures, the RS600/RS690/RS740 row rules, multisampled targets and their R500 width limits, the combined-clear depth
// rule, fixed tiling, and every rejection.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Layout.hpp"

using namespace hardware;
using namespace hardware::amd_r300;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdR300Chip chip(uint16_t id) {
  AmdR300Chip c;
  if (!AmdR300Chip::identify(id, BusFacts{}, &c)) CHECK(false);
  return c;
}
constexpr uint16_t kR300 = 0x4144, kRv350 = 0x4150, kR420 = 0x4A48, kRs690 = 0x791E, kRv515 = 0x7140, kR520 = 0x7100;
constexpr uint32_t kArgb8888 = 0x0C, kX16 = 0x01, kY16X16 = 0x04, kDxt1 = 0x0F, kDxt5 = 0x11, kAti2n = 0x1F, kFloat16x4 = 0x1A;

LayoutRequest texture(uint32_t w, uint32_t h, uint32_t levels = 1, uint32_t format = kArgb8888) {
  LayoutRequest r;
  r.width = w, r.height = h, r.levels = levels, r.format = format;
  return r;
}

void test_tables() {
  TileAlignment a;
  CHECK(tile_alignment(1, false, MicroTile::Linear, &a) && a.width == 32 && a.height == 1);
  CHECK(tile_alignment(1, false, MicroTile::Tiled, &a) && a.width == 8 && a.height == 4);
  CHECK(!tile_alignment(1, false, MicroTile::Square, &a));
  CHECK(tile_alignment(2, true, MicroTile::Square, &a) && a.width == 32 && a.height == 32);
  CHECK(tile_alignment(2, false, MicroTile::Square, &a) && a.width == 4 && a.height == 4);
  CHECK(tile_alignment(4, true, MicroTile::Tiled, &a) && a.width == 32 && a.height == 16);
  CHECK(tile_alignment(4, true, MicroTile::Linear, &a) && a.width == 64 && a.height == 8);
  CHECK(tile_alignment(8, false, MicroTile::Tiled, &a) && a.width == 2 && a.height == 2);
  CHECK(tile_alignment(16, true, MicroTile::Linear, &a) && a.width == 16 && a.height == 8);
  CHECK(!tile_alignment(16, false, MicroTile::Tiled, &a));
  CHECK(!tile_alignment(3, false, MicroTile::Linear, &a));
  CHECK(!tile_alignment(4, false, static_cast<MicroTile>(3), &a));

  FormatInfo f;
  CHECK(texture_format_info(kArgb8888, false, &f) && f.bits == 32 && !f.compressed && f.block_width == 1);
  CHECK(texture_format_info(kDxt1, false, &f) && f.compressed && f.bits == 64 && f.block_width == 4 && f.block_height == 4);
  CHECK(texture_format_info(kDxt5, false, &f) && format_block_bytes(f) == 16);
  CHECK(texture_format_info(0x1D, false, &f) && format_block_bytes(f) == 16);   // 32F x4
  CHECK(texture_format_info(0x14, false, &f) && f.bits == 16);                    // VYUY422: two texels in 32 bits
  CHECK(texture_format_info(5, true, &f) && f.compressed && format_block_bytes(f) == 8);   // ATI1N
  CHECK(texture_format_info(0, true, &f) && f.block_width == 8 && format_block_bytes(f) == 1);   // X1: eight texels per byte
  CHECK(texture_format_info(3, true, &f) && f.bits == 32);                        // Y10X10 in 32 bits
  CHECK(!texture_format_info(32, false, &f) && !texture_format_info(7, true, &f));

  CHECK(!texture_format_supported(chip(kR300), kAti2n, false) && texture_format_supported(chip(kR420), kAti2n, false));
  CHECK(!texture_format_supported(chip(kRv350), 5, true) && texture_format_supported(chip(kRv515), 5, true));

  // 11.13 bytes per pixel and format 5 only on R500.
  CHECK(color_bytes_per_pixel(6) == 4 && color_bytes_per_pixel(4) == 2 && color_bytes_per_pixel(9) == 1);
  CHECK(color_bytes_per_pixel(10) == 8 && color_bytes_per_pixel(7) == 16 && color_bytes_per_pixel(0) == 0);
  CHECK(color_bytes_per_pixel(16) == 0);
  CHECK(!color_format_supported(chip(kR420), 5) && color_format_supported(chip(kRv515), 5));
  CHECK(!color_format_supported(chip(kRv515), 8));
}

void test_rules() {
  CHECK(preferred_micro_tile(2, 64, false, false) == MicroTile::Square);
  CHECK(preferred_micro_tile(1, 64, false, false) == MicroTile::Tiled);
  CHECK(preferred_micro_tile(4, 64, false, false) == MicroTile::Tiled);
  CHECK(preferred_micro_tile(8, 64, false, false) == MicroTile::Tiled);
  CHECK(preferred_micro_tile(16, 64, false, false) == MicroTile::Linear);
  CHECK(preferred_micro_tile(4, 1, false, false) == MicroTile::Linear);   // one row high
  CHECK(preferred_micro_tile(4, 1, true, false) == MicroTile::Tiled);     // except depth buffers
  CHECK(preferred_micro_tile(4, 64, false, true) == MicroTile::Linear);   // scanout

  // RV350 and later: at least one macro tile (32 x 16 for 4-byte micro-tiled); R300 and R350: strictly larger.
  CHECK(macro_tile_fits(chip(kRv350), 32, 16, 4, MicroTile::Tiled));
  CHECK(!macro_tile_fits(chip(kRv350), 31, 16, 4, MicroTile::Tiled));
  CHECK(!macro_tile_fits(chip(kR300), 32, 16, 4, MicroTile::Tiled));
  CHECK(macro_tile_fits(chip(kR300), 33, 17, 4, MicroTile::Tiled));
  CHECK(!macro_tile_fits(chip(kRv350), 64, 64, 16, MicroTile::Tiled));    // no such tiling

  CHECK(max_texture_dimension(chip(kRv350)) == 2048 && max_texture_dimension(chip(kRv515)) == 4096);
  CHECK(max_render_dimension(chip(kR300)) == 2560 && max_render_dimension(chip(kR420)) == 4021);
  CHECK(round_up_power_of_two(100) == 128 && round_up_power_of_two(1) == 1 && round_up_power_of_two(0x80000001u) == 0);
  CHECK(log2_ceil(100) == 7 && log2_ceil(64) == 6 && log2_floor(100) == 6);
}

void test_mip_tree() {
  // 256 x 256 ARGB8888, full chain, RV350: hand-computed from 11.18.
  BufferLayout l;
  CHECK(compute_layout(chip(kRv350), texture(256, 256, 9), &l) == LayoutStatus::Ok);
  struct Expect { uint32_t stride, rows; bool macro; MicroTile micro; };
  const Expect want[9] = {
      {1024, 256, true, MicroTile::Tiled}, {512, 128, true, MicroTile::Tiled}, {256, 64, true, MicroTile::Tiled},
      {128, 32, true, MicroTile::Tiled},   {64, 16, false, MicroTile::Tiled},  {32, 8, false, MicroTile::Tiled},
      {16, 4, false, MicroTile::Tiled},    {16, 2, false, MicroTile::Tiled},   {32, 1, false, MicroTile::Linear},
  };
  uint64_t offset = 0;
  CHECK(l.level_count == 9);
  for (uint32_t i = 0; i < 9; ++i) {
    CHECK(l.level[i].stride_bytes == want[i].stride);
    CHECK(l.level[i].rows == want[i].rows);
    CHECK(l.level[i].macro == want[i].macro);
    CHECK(l.level[i].micro == want[i].micro);
    CHECK(l.level[i].offset == offset);
    CHECK(l.level[i].bytes == uint64_t{want[i].stride} * want[i].rows);
    offset += l.level[i].bytes;
  }
  CHECK(l.total_bytes == 349568 && offset == 349568);
  CHECK(!l.explicit_pitch && l.pitch_texels == 256);

  // The same on R300: level 3 (32 x 32) is not strictly larger than 32 x 16 in width, so it is not macro-tiled there.
  CHECK(compute_layout(chip(kR300), texture(256, 256, 9), &l) == LayoutStatus::Ok);
  CHECK(l.level[2].macro && !l.level[3].macro);
  CHECK(l.level[3].stride_bytes == 128 && l.level[3].rows == 32);   // micro 4 x 2 alignment
}

void test_npot_and_pitch() {
  BufferLayout l;
  // NPOT single level: no padding, macro tile width doubled (64), explicit pitch 128.
  CHECK(compute_layout(chip(kRv350), texture(100, 50), &l) == LayoutStatus::Ok);
  CHECK(l.level[0].width == 100 && l.level[0].macro && l.level[0].stride_bytes == 512 && l.level[0].rows == 64);
  CHECK(l.explicit_pitch && l.pitch_texels == 128 && l.total_bytes == 32768);
  // Mipmapped NPOT: every level padded to a power of two; no explicit pitch.
  CHECK(compute_layout(chip(kRv350), texture(100, 50, 2), &l) == LayoutStatus::Ok);
  CHECK(l.level[0].width == 128 && l.level[0].height == 64 && l.level[0].stride_bytes == 512 && l.level[0].rows == 64);
  CHECK(l.level[1].width == 64 && l.level[1].height == 32 && l.level[1].stride_bytes == 256 && l.level[1].rows == 32);
  CHECK(l.level[1].offset == 32768 && !l.explicit_pitch);
  // A POT width whose stride is padded (4 texels, 8-texel linear alignment) also needs the explicit pitch when it has one level.
  LayoutRequest narrow = texture(4, 1);
  CHECK(compute_layout(chip(kRv350), narrow, &l) == LayoutStatus::Ok);
  CHECK(l.level[0].micro == MicroTile::Linear && l.level[0].stride_bytes == 32 && l.explicit_pitch && l.pitch_texels == 8);
  // A rectangle texture.
  LayoutRequest rect = texture(640, 480);
  rect.kind = TextureKind::Rectangle;
  CHECK(compute_layout(chip(kRv350), rect, &l) == LayoutStatus::Ok);
  CHECK(l.level[0].macro && l.level[0].stride_bytes == 2560 && l.explicit_pitch && l.pitch_texels == 640);
  rect.levels = 2;
  CHECK(compute_layout(chip(kRv350), rect, &l) == LayoutStatus::BadLevels);
}

void test_blocks() {
  BufferLayout l;
  CHECK(compute_layout(chip(kRv350), texture(64, 64, 1, kDxt1), &l) == LayoutStatus::Ok);
  CHECK(l.level[0].stride_bytes == 128 && l.level[0].rows == 16 && l.total_bytes == 2048 && !l.level[0].macro);
  CHECK(l.level[0].micro == MicroTile::Linear);
  CHECK(compute_layout(chip(kRv350), texture(4, 4, 1, kDxt1), &l) == LayoutStatus::Ok);
  CHECK(l.level[0].stride_bytes == 32 && l.level[0].rows == 1);
  CHECK(compute_layout(chip(kRs690), texture(4, 4, 1, kDxt1), &l) == LayoutStatus::Ok);
  CHECK(l.level[0].stride_bytes == 64);   // 64-byte stride on RS600/RS690/RS740
  CHECK(compute_layout(chip(kRv350), texture(8, 8, 1, kDxt5), &l) == LayoutStatus::Ok);
  CHECK(l.level[0].stride_bytes == 32 && l.level[0].rows == 2 && l.total_bytes == 64);
  // A mipmapped DXT1 chain: 16x16 (4x4 blocks), 8x8, 4x4, 2x2 and 1x1 (one block each).
  CHECK(compute_layout(chip(kRv350), texture(16, 16, 5, kDxt1), &l) == LayoutStatus::Ok);
  CHECK(l.level[0].rows == 4 && l.level[1].rows == 2 && l.level[2].rows == 1 && l.level[4].rows == 1);
  CHECK(l.total_bytes == 32 * 4 + 32 * 2 + 32 * 3);
  // One-bit X1 (R500): 100 texels = 13 bytes, aligned to 32.
  LayoutRequest x1 = texture(100, 3, 1, 0);
  x1.second_table = true;
  CHECK(compute_layout(chip(kR520), x1, &l) == LayoutStatus::Ok);
  CHECK(l.level[0].stride_bytes == 32 && l.level[0].rows == 3 && l.pitch_texels == 256);
  CHECK(compute_layout(chip(kRv350), x1, &l) == LayoutStatus::BadFormat);
  // ATI2N needs the R400 class.
  CHECK(compute_layout(chip(kR300), texture(16, 16, 1, kAti2n), &l) == LayoutStatus::BadFormat);
  CHECK(compute_layout(chip(kR420), texture(16, 16, 1, kAti2n), &l) == LayoutStatus::Ok);
}

void test_cube_3d() {
  BufferLayout l;
  LayoutRequest cube = texture(64, 64);
  cube.kind = TextureKind::Cube;
  CHECK(compute_layout(chip(kRv350), cube, &l) == LayoutStatus::Ok);
  CHECK(l.level[0].bytes == 256u * 64 * 6 && l.total_bytes == 98304);
  cube.height = 32;
  CHECK(compute_layout(chip(kRv350), cube, &l) == LayoutStatus::BadSize);

  LayoutRequest vol = texture(16, 16, 2);
  vol.kind = TextureKind::Texture3D;
  vol.depth = 12;   // padded to 16
  CHECK(compute_layout(chip(kRv350), vol, &l) == LayoutStatus::Ok);
  CHECK(l.level[0].depth == 16 && l.level[0].stride_bytes == 64 && l.level[0].rows == 16 && l.level[0].bytes == 1024u * 16);
  CHECK(l.level[1].depth == 8 && l.level[1].bytes == 32u * 8 * 8);
  LayoutRequest flat = texture(16, 16);
  flat.depth = 2;
  CHECK(compute_layout(chip(kRv350), flat, &l) == LayoutStatus::BadSize);
}

void test_rs6xx_rows() {
  BufferLayout l;
  LayoutRequest lin = texture(10, 3);
  lin.tiling = TilingRequest::Linear;
  CHECK(compute_layout(chip(kRs690), lin, &l) == LayoutStatus::Ok);
  CHECK(l.level[0].stride_bytes == 64 && l.level[0].rows == 3);    // 16 pixels: a multiple of 64 / 4
  CHECK(compute_layout(chip(kRv515), lin, &l) == LayoutStatus::Ok);
  CHECK(l.level[0].stride_bytes == 64);                            // 8-pixel alignment gives 16 anyway
  lin.width = 6;
  CHECK(compute_layout(chip(kRv515), lin, &l) == LayoutStatus::Ok && l.level[0].stride_bytes == 32);
  CHECK(compute_layout(chip(kRs690), lin, &l) == LayoutStatus::Ok && l.level[0].stride_bytes == 64);

  LayoutRequest scan = texture(1366, 768);
  scan.scanout = true, scan.render_target = true;
  CHECK(compute_layout(chip(kRs690), scan, &l) == LayoutStatus::Ok);
  CHECK(l.level[0].micro == MicroTile::Linear && l.level[0].macro && l.level[0].stride_bytes == 5632 && l.level[0].rows == 768);
  scan.tiling = TilingRequest::Linear;
  CHECK(compute_layout(chip(kRs690), scan, &l) == LayoutStatus::Ok);
  CHECK(!l.level[0].macro && l.level[0].stride_bytes == 1408u * 4);   // 64-pixel multiple
  CHECK(compute_layout(chip(kRv515), scan, &l) == LayoutStatus::Ok && l.level[0].stride_bytes == 1368u * 4);
}

void test_multisample_and_depth() {
  BufferLayout l;
  LayoutRequest ms = texture(640, 480);
  ms.render_target = true, ms.samples = 4;
  CHECK(compute_layout(chip(kRv515), ms, &l) == LayoutStatus::Ok);
  CHECK(l.level[0].macro && l.level[0].micro == MicroTile::Tiled && l.level[0].stride_bytes == 2560 && l.level[0].rows == 480);
  CHECK(l.total_bytes == 2560u * 480 * 4 && l.samples == 4);
  ms.samples = 5;
  CHECK(compute_layout(chip(kRv515), ms, &l) == LayoutStatus::BadSamples);
  ms.samples = 2, ms.levels = 2;
  CHECK(compute_layout(chip(kRv515), ms, &l) == LayoutStatus::BadLevels);
  ms.levels = 1, ms.render_target = false;
  CHECK(compute_layout(chip(kRv515), ms, &l) == LayoutStatus::BadSamples);
  ms.render_target = true, ms.format = 0x1D;   // 16-byte pixels have no micro tiling
  CHECK(compute_layout(chip(kRv515), ms, &l) == LayoutStatus::BadSamples);
  ms.format = kDxt1;
  CHECK(compute_layout(chip(kRv515), ms, &l) == LayoutStatus::BadSamples);
  // R500 width limits.
  LayoutRequest fp16 = texture(1400, 64, 1, kFloat16x4);
  fp16.render_target = true, fp16.samples = 6;
  CHECK(compute_layout(chip(kR520), fp16, &l) == LayoutStatus::TooLarge);
  fp16.width = 1360;
  CHECK(compute_layout(chip(kR520), fp16, &l) == LayoutStatus::Ok);
  fp16.width = 2100, fp16.samples = 4;
  CHECK(compute_layout(chip(kR520), fp16, &l) == LayoutStatus::TooLarge);
  LayoutRequest c32 = texture(2800, 64);
  c32.render_target = true, c32.samples = 6;
  CHECK(compute_layout(chip(kR520), c32, &l) == LayoutStatus::TooLarge);
  c32.width = 2720;
  CHECK(compute_layout(chip(kR520), c32, &l) == LayoutStatus::Ok);
  c32.samples = 2, c32.width = 2800;
  CHECK(compute_layout(chip(kR520), c32, &l) == LayoutStatus::Ok);

  // A 64 x 48 24/8 depth buffer: 48 rows are three 16-row macro tiles; the combined clear rounds them to four.
  LayoutRequest z = texture(64, 48, 1, kY16X16);
  z.depth_buffer = true, z.render_target = true;
  CHECK(compute_layout(chip(kRv515), z, &l) == LayoutStatus::Ok && l.level[0].rows == 48 && l.level[0].macro);
  z.combined_clear = true;
  CHECK(compute_layout(chip(kRv515), z, &l) == LayoutStatus::Ok && l.level[0].rows == 64);
  z.height = 32;   // two tiles: unchanged
  CHECK(compute_layout(chip(kRv515), z, &l) == LayoutStatus::Ok && l.level[0].rows == 32);
  // A one-row depth buffer stays micro-tiled; 16-bit depth is square-tiled.
  LayoutRequest z16 = texture(64, 1, 1, kX16);
  z16.depth_buffer = true;
  CHECK(compute_layout(chip(kRv515), z16, &l) == LayoutStatus::Ok && l.level[0].micro == MicroTile::Square && l.level[0].rows == 4);
}

void test_fixed_tiling_and_errors() {
  BufferLayout l;
  LayoutRequest fixed = texture(256, 256, 9);
  fixed.tiling = TilingRequest::Fixed, fixed.fixed_macro = true, fixed.fixed_micro = MicroTile::Tiled;
  CHECK(compute_layout(chip(kRv350), fixed, &l) == LayoutStatus::Ok);
  CHECK(l.level[0].macro && l.level[0].micro == MicroTile::Tiled && !l.level[4].macro && l.level[8].micro == MicroTile::Linear);
  fixed.fixed_micro = MicroTile::Square;   // 4-byte pixels have no square tiling
  CHECK(compute_layout(chip(kRv350), fixed, &l) == LayoutStatus::BadTiling);
  LayoutRequest dxt = texture(64, 64, 1, kDxt1);
  dxt.tiling = TilingRequest::Fixed, dxt.fixed_macro = true;
  CHECK(compute_layout(chip(kRv350), dxt, &l) == LayoutStatus::BadTiling);
  LayoutRequest none = texture(256, 256);
  none.tiling = TilingRequest::Linear;
  CHECK(compute_layout(chip(kRv350), none, &l) == LayoutStatus::Ok && !l.level[0].macro && l.level[0].micro == MicroTile::Linear);

  CHECK(compute_layout(chip(kRv350), texture(0, 4), &l) == LayoutStatus::BadSize);
  CHECK(compute_layout(chip(kRv350), texture(2049, 4), &l) == LayoutStatus::TooLarge);
  CHECK(compute_layout(chip(kRv515), texture(4096, 4), &l) == LayoutStatus::Ok);
  CHECK(compute_layout(chip(kR520), texture(4097, 4), &l) == LayoutStatus::TooLarge);
  LayoutRequest rt = texture(2561, 16);
  rt.render_target = true;
  CHECK(compute_layout(chip(kR300), rt, &l) == LayoutStatus::TooLarge);
  CHECK(compute_layout(chip(kR420), rt, &l) == LayoutStatus::Ok);
  CHECK(compute_layout(chip(kRv350), texture(256, 256, 10), &l) == LayoutStatus::BadLevels);
  CHECK(compute_layout(chip(kRv350), texture(256, 256, 0), &l) == LayoutStatus::BadLevels);
  CHECK(compute_layout(chip(kRv350), texture(16, 16, 1, 40), &l) == LayoutStatus::BadFormat);
  for (uint32_t s = 0; s <= static_cast<uint32_t>(LayoutStatus::BadTiling); ++s) {
    CHECK(layout_status_name(static_cast<LayoutStatus>(s))[0] != '?');
  }
  // A failed request leaves the output untouched.
  BufferLayout keep;
  keep.total_bytes = 1234;
  CHECK(compute_layout(chip(kRv350), texture(0, 0), &keep) == LayoutStatus::BadSize && keep.total_bytes == 1234);
}

// Every size up to 70 x 70 with full chains on every group: levels are contiguous, every stride and row count obeys the table, and the
// level sizes add up.
void test_sweep() {
  const uint16_t ids[] = {kR300, kRv350, kR420, kRs690, kRv515, kR520};
  const uint32_t formats[] = {0x00, kX16, kArgb8888, 0x0E, 0x1D, kDxt1, kDxt5};
  for (uint16_t id : ids) {
    const AmdR300Chip c = chip(id);
    for (uint32_t format : formats) {
      for (uint32_t w = 1; w <= 70; w += 3) {
        for (uint32_t h = 1; h <= 70; h += 5) {
          const uint32_t chain = log2_floor(w > h ? w : h) + 1;
          BufferLayout l;
          if (compute_layout(c, texture(w, h, chain, format), &l) != LayoutStatus::Ok) {
            CHECK(false);
            continue;
          }
          uint64_t offset = 0;
          for (uint32_t i = 0; i < l.level_count; ++i) {
            const LevelLayout& v = l.level[i];
            CHECK(v.offset == offset);
            CHECK(v.bytes == uint64_t{v.stride_bytes} * v.rows);
            CHECK(v.stride_bytes % 32 == 0 || (format != kDxt1 && format != kDxt5 && v.stride_bytes % 8 == 0));
            if (!l.format.compressed) {
              TileAlignment a;
              CHECK(tile_alignment(format_block_bytes(l.format), v.macro, v.micro, &a));
              CHECK(v.rows % a.height == 0 && v.rows >= v.height);
              CHECK(v.stride_bytes / format_block_bytes(l.format) >= v.width);
            }
            offset += v.bytes;
          }
          CHECK(offset == l.total_bytes);
        }
      }
    }
  }
}

}  // namespace

int main() {
  test_tables();
  test_rules();
  test_mip_tree();
  test_npot_and_pitch();
  test_blocks();
  test_cube_3d();
  test_rs6xx_rows();
  test_multisample_and_depth();
  test_fixed_tiling_and_errors();
  test_sweep();
  if (g_failed) {
    printf("AmdR300LayoutTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300LayoutTest: all passed\n");
  return 0;
}
