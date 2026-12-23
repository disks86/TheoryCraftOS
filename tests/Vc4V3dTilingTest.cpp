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

// Vc4V3dTiling against docs/Hardware/Broadcom/VideoCoreIV.md section 9: the worked example (pixel (37, 5) of a 32-bit T image at byte 4436), every
// layout being a one-to-one map of the padded image onto [0, size) for every element size, the serpentine tile order, the layout chosen per mip level,
// the mip chain (smallest level first, level 0 on 4 KiB, the hardware's "subtract the level sizes" agreeing with it), cube maps, ETC1, the MSAA tile
// images, and every input that breaks a rule.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dTiling.hpp"

using namespace hardware::vc4_v3d;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void utiles() {
  CHECK(utile_of(1)->width == 8 && utile_of(1)->height == 8);
  CHECK(utile_of(2)->width == 8 && utile_of(2)->height == 4);
  CHECK(utile_of(4)->width == 4 && utile_of(4)->height == 4);
  CHECK(utile_of(8)->width == 2 && utile_of(8)->height == 4);
  for (uint32_t cpp : {0u, 3u, 5u, 6u, 7u, 16u, 0x80000000u}) CHECK(!utile_of(cpp));
  // Each utile is 64 bytes.
  for (uint32_t cpp : {1u, 2u, 4u, 8u}) CHECK(utile_of(cpp)->width * utile_of(cpp)->height * cpp == kUtileBytes);
}

void worked_example() {
  CHECK(t_offset(4, 64, 37, 5).value_or(0) == 4436);
  CHECK(element_offset(Layout::T, 4, 64, 64, 37, 5).value_or(0) == 4436);
  // Raster and LT of the same pixel.
  CHECK(element_offset(Layout::Raster, 4, 64, 64, 37, 5).value_or(0) == 5 * 256 + 37 * 4);
  // LT: utile row 1 (stride 256 * 4 rows), utile column 9, pixel (1, 1) in it.
  CHECK(lt_offset(4, 256, 37, 5).value_or(0) == 1 * 1024 + 9 * 64 + 16 + 4);
}

// Every element of the padded image lands at a distinct offset below the level size, each byte of each element inside it.
bool bijective(Layout layout, uint32_t cpp, uint32_t width, uint32_t height) {
  const Optional<LevelSize> size = layout_size(layout, cpp, width, height);
  if (!size) return false;
  std::vector<uint8_t> seen(size->bytes / cpp, 0);
  for (uint32_t y = 0; y < size->aligned_height; ++y) {
    for (uint32_t x = 0; x < size->aligned_width; ++x) {
      Optional<uint64_t> offset;
      if (layout == Layout::Lt) offset = lt_offset(cpp, size->stride, x, y);
      else if (layout == Layout::T) offset = t_offset(cpp, size->aligned_width, x, y);
      else offset = uint64_t{y} * size->stride + uint64_t{x} * cpp;
      if (!offset || *offset % cpp != 0 || *offset + cpp > size->bytes) return false;
      if (seen[*offset / cpp]++) return false;
    }
  }
  for (uint8_t s : seen) if (s != 1) return false;
  return true;
}

void bijections() {
  for (uint32_t cpp : {1u, 2u, 4u, 8u}) {
    CHECK(bijective(Layout::T, cpp, 100, 70));
    CHECK(bijective(Layout::T, cpp, 300, 33));
    CHECK(bijective(Layout::Lt, cpp, 13, 7));
    CHECK(bijective(Layout::Lt, cpp, 64, 3));
    CHECK(bijective(Layout::Raster, cpp, 17, 9));
  }
}

void t_order() {
  // 32-bit, 3 tiles per row (96 pixels): row 0 left to right, row 1 right to left.
  CHECK(t_offset(4, 96, 0, 0).value_or(1) == 0);
  CHECK(t_offset(4, 96, 32, 0).value_or(0) == 4096);
  CHECK(t_offset(4, 96, 64, 0).value_or(0) == 8192);
  CHECK(t_offset(4, 96, 64, 32).value_or(0) == 3 * 4096 + 0 * 4096 + 2048);   // odd row: column 2 first, subtile i=0 maps to 2
  CHECK(t_offset(4, 96, 0, 32).value_or(0) == 3 * 4096 + 2 * 4096 + 2048);
  // Subtile maps of an even tile: i = 0, 1, 2, 3 at 0, 3, 1, 2 KiB.
  CHECK(t_offset(4, 32, 0, 0).value_or(1) == 0);
  CHECK(t_offset(4, 32, 16, 0).value_or(0) == 3072);
  CHECK(t_offset(4, 32, 0, 16).value_or(0) == 1024);
  CHECK(t_offset(4, 32, 16, 16).value_or(0) == 2048);
  // Odd tile row: 2, 1, 3, 0.
  CHECK(t_offset(4, 32, 0, 32).value_or(0) == 4096 + 2048);
  CHECK(t_offset(4, 32, 16, 32).value_or(0) == 4096 + 1024);
  CHECK(t_offset(4, 32, 0, 48).value_or(0) == 4096 + 3072);
  CHECK(t_offset(4, 32, 16, 48).value_or(1) == 4096 + 0);
  // Out of range.
  CHECK(!t_offset(4, 32, 32, 0));
  CHECK(!t_offset(4, 0, 0, 0));
  CHECK(!t_offset(3, 32, 0, 0));
  CHECK(!t_offset(4, kMaxExtent + 1, 0, 0));
  CHECK(!t_offset(4, 32, 0, kMaxExtent));
  CHECK(!lt_offset(4, 0, 0, 0));
  CHECK(!lt_offset(4, 24, 0, 0));      // not a whole utile row
  CHECK(!lt_offset(4, 16, 4, 0));      // past the stride
  CHECK(!lt_offset(4, ~uint64_t{0} - 15, 0, 0));
  CHECK(!element_offset(Layout::T, 4, 64, 64, 64, 0));
  CHECK(!element_offset(Layout::T, 4, 64, 64, 0, 64));
  CHECK(!element_offset(static_cast<Layout>(3), 4, 64, 64, 0, 0));
}

void sizes() {
  // Raster: width aligned to the utile width.
  Optional<LevelSize> s = layout_size(Layout::Raster, 4, 17, 9);
  CHECK(s && s->aligned_width == 20 && s->stride == 80 && s->bytes == 720);
  s = layout_size(Layout::Raster, 1, 17, 9);
  CHECK(s && s->aligned_width == 24 && s->stride == 24);
  // 4x MSAA raster: 32x32 alignment, stride width * cpp * 4.
  s = layout_size(Layout::Raster, 4, 33, 1, true);
  CHECK(s && s->aligned_width == 64 && s->aligned_height == 32 && s->stride == 64 * 4 * 4);
  // T: 8 utiles both ways (32x32 at cpp 4, 64x32 at cpp 2, 64x64 at cpp 1, 16x32 at cpp 8); a pitch of a multiple of 128 bytes.
  s = layout_size(Layout::T, 4, 33, 33);
  CHECK(s && s->aligned_width == 64 && s->aligned_height == 64 && s->bytes == 4 * 4096);
  s = layout_size(Layout::T, 2, 65, 1);
  CHECK(s && s->aligned_width == 128 && s->aligned_height == 32);
  s = layout_size(Layout::T, 1, 1, 65);
  CHECK(s && s->aligned_width == 64 && s->aligned_height == 128);
  s = layout_size(Layout::T, 8, 17, 1);
  CHECK(s && s->aligned_width == 32 && s->aligned_height == 32 && s->stride % 128 == 0);
  // LT: one utile both ways.
  s = layout_size(Layout::Lt, 4, 5, 5);
  CHECK(s && s->aligned_width == 8 && s->aligned_height == 8 && s->bytes == 256);
  // Rules.
  CHECK(!layout_size(Layout::T, 4, 8, 8, true));
  CHECK(!layout_size(Layout::Lt, 4, 8, 8, true));
  CHECK(!layout_size(Layout::Raster, 4, 0, 8));
  CHECK(!layout_size(Layout::Raster, 4, 8, kMaxExtent + 1));
  CHECK(layout_size(Layout::Raster, 8, kMaxExtent, kMaxExtent).has_value());

  // Layout per level: LT when either side is at most 4 utiles.
  CHECK(tiled_level_layout(4, 16, 1024).value_or(Layout::T) == Layout::Lt);
  CHECK(tiled_level_layout(4, 1024, 16).value_or(Layout::T) == Layout::Lt);
  CHECK(tiled_level_layout(4, 17, 17).value_or(Layout::Lt) == Layout::T);
  CHECK(tiled_level_layout(1, 32, 33).value_or(Layout::T) == Layout::Lt);
  CHECK(tiled_level_layout(1, 33, 33).value_or(Layout::Lt) == Layout::T);
  CHECK(tiled_level_layout(8, 9, 17).value_or(Layout::Lt) == Layout::T);
  CHECK(!tiled_level_layout(4, 0, 17));
}

void mips() {
  // Level extents: Mesa from the power of two, the kernel from the real size.
  CHECK(level_extent(100, 0, LevelRule::Mesa) == 100 && level_extent(100, 1, LevelRule::Mesa) == 64 && level_extent(100, 1, LevelRule::Kernel) == 50);
  CHECK(level_extent(100, 7, LevelRule::Mesa) == 1 && level_extent(100, 7, LevelRule::Kernel) == 1 && level_extent(100, 40, LevelRule::Mesa) == 1);
  for (uint32_t base = 1; base < 300; ++base)
    for (uint32_t level = 0; level < 10; ++level) CHECK(level_extent(base, level, LevelRule::Kernel) <= level_extent(base, level, LevelRule::Mesa));

  // 256x256 RGBA8888, 9 levels.
  TextureShape shape;
  shape.width = 256;
  shape.height = 256;
  shape.levels = 9;
  Optional<MipChain> chain = mip_chain(shape);
  CHECK(chain.has_value());
  if (chain) {
    CHECK(chain->layouts[0] == Layout::T && chain->sizes[0].bytes == 256 * 256 * 4);
    CHECK(chain->layouts[3] == Layout::T);    // 32x32: 8 utiles
    CHECK(chain->layouts[4] == Layout::Lt);   // 16x16
    CHECK(chain->layouts[8] == Layout::Lt && chain->sizes[8].bytes == 64);   // 1x1 takes a utile
    CHECK(chain->offsets[0] % 4096 == 0);
    // Smallest first: level n-1 at the lowest offset, each level right below the next larger one.
    for (uint32_t k = 1; k < chain->levels; ++k) CHECK(chain->offsets[k] + chain->sizes[k].bytes == chain->offsets[k - 1]);
    for (uint32_t k = 0; k < chain->levels; ++k) CHECK(level_offset_from_base(*chain, k).value_or(1) == chain->offsets[k]);
    CHECK(!level_offset_from_base(*chain, 9));
    CHECK(chain->bytes == chain->offsets[0] + chain->sizes[0].bytes);
  }
  // Cube map: six faces at align(level0 end, 4096).
  shape.cube = true;
  shape.width = shape.height = 20;
  shape.levels = 3;
  chain = mip_chain(shape);
  CHECK(chain && chain->cube_stride % 4096 == 0 && chain->cube_stride >= chain->offsets[0] + chain->sizes[0].bytes && chain->bytes == 6 * chain->cube_stride);
  // ETC1 in 4x4 blocks of 8 bytes: a 64x64 texture is 16x16 blocks (8-byte elements, utile 2x4): LT, as 16 rows are at most 4 utiles.
  shape = TextureShape();
  shape.width = 64;
  shape.height = 64;
  shape.etc1 = true;
  shape.levels = 1;
  chain = mip_chain(shape);
  CHECK(chain && chain->sizes[0].aligned_width == 16 && chain->sizes[0].stride == 128 && chain->layouts[0] == Layout::Lt);
  shape.width = shape.height = 256;   // 64x64 blocks: T
  chain = mip_chain(shape);
  CHECK(chain && chain->layouts[0] == Layout::T && chain->sizes[0].bytes == 64 * 64 * 8);
  CHECK(element_extent(5, true) == 2 && element_extent(5, false) == 5);
  // A linear resource is raster at every level.
  shape = TextureShape();
  shape.width = 100;
  shape.height = 100;
  shape.levels = 3;
  shape.raster = true;
  chain = mip_chain(shape);
  CHECK(chain && chain->layouts[0] == Layout::Raster && chain->layouts[2] == Layout::Raster);
  // Kernel rule gives a chain no larger than Mesa's.
  shape.raster = false;
  Optional<MipChain> mesa = mip_chain(shape, LevelRule::Mesa), kernel = mip_chain(shape, LevelRule::Kernel);
  CHECK(mesa && kernel && kernel->bytes <= mesa->bytes);

  // Rules.
  shape = TextureShape();
  shape.width = 64;
  shape.height = 64;
  shape.levels = 0;
  CHECK(!mip_chain(shape));
  shape.levels = kMaxLevels + 1;
  CHECK(!mip_chain(shape));
  shape.levels = 1;
  shape.cpp = 3;
  CHECK(!mip_chain(shape));
  shape.cpp = 4;
  shape.width = 0;
  CHECK(!mip_chain(shape));
  shape.width = kMaxExtent + 1;
  CHECK(!mip_chain(shape));
  shape.width = 64;
  shape.etc1 = true;
  shape.raster = true;
  CHECK(!mip_chain(shape));
  MipChain broken;
  broken.levels = 2;
  broken.offsets[0] = 10;
  broken.sizes[1].bytes = 20;
  CHECK(!level_offset_from_base(broken, 1));
  broken.levels = kMaxLevels + 1;
  CHECK(!level_offset_from_base(broken, 0));
}

void msaa() {
  CHECK(msaa_tiles_per_row(1) == 1 && msaa_tiles_per_row(32) == 1 && msaa_tiles_per_row(33) == 2);
  CHECK(msaa_sample_offset(64, 0, 0, 0).value_or(1) == 0);
  CHECK(msaa_sample_offset(64, 1, 0, 0).value_or(0) == 4);
  CHECK(msaa_sample_offset(64, 0, 1, 0).value_or(0) == 8);
  CHECK(msaa_sample_offset(64, 0, 0, 3).value_or(0) == 48);
  CHECK(msaa_sample_offset(64, 2, 0, 0).value_or(0) == 64);
  CHECK(msaa_sample_offset(64, 0, 2, 0).value_or(0) == 1024);
  CHECK(msaa_sample_offset(64, 31, 31, 3).value_or(0) == 16384 - 4);
  CHECK(msaa_sample_offset(64, 32, 0, 0).value_or(0) == 16384);
  CHECK(msaa_sample_offset(64, 0, 32, 0).value_or(0) == 2 * 16384);
  CHECK(msaa_sample_offset(65, 0, 32, 0).value_or(0) == 3 * 16384);
  CHECK(!msaa_sample_offset(64, 0, 0, 4));
  CHECK(!msaa_sample_offset(64, 64, 0, 0));
  CHECK(!msaa_sample_offset(0, 0, 0, 0));
  // Every sample of a 64x64 image distinct and inside the image.
  std::vector<uint8_t> seen(msaa_image_bytes(64, 64).value_or(0) / 4, 0);
  bool ok = !seen.empty();
  for (uint32_t y = 0; y < 64; ++y)
    for (uint32_t x = 0; x < 64; ++x)
      for (uint32_t s = 0; s < 4; ++s) {
        const Optional<uint64_t> offset = msaa_sample_offset(64, x, y, s);
        ok = ok && offset && *offset / 4 < seen.size() && seen[*offset / 4]++ == 0;
      }
  CHECK(ok);
  CHECK(msaa_tile_offset(100, 3, 2).value_or(0) == (2 * 4 + 3) * 16384);
  CHECK(!msaa_tile_offset(100, 4, 0));
  CHECK(msaa_image_bytes(100, 40).value_or(0) == 4 * 2 * 16384);
  CHECK(!msaa_image_bytes(0, 1));
  CHECK(msaa_bounds_bytes(100, 3, 1).value_or(0) == 16384 * (4 * 1 + 3));
  CHECK(!msaa_bounds_bytes(100, 256, 0));
}

}  // namespace

int main() {
  utiles();
  worked_example();
  bijections();
  t_order();
  sizes();
  mips();
  msaa();
  if (g_failed) return 1;
  printf("Vc4V3dTilingTest: all passed\n");
  return 0;
}
