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

// The image layouts of 9.6 (MaliValhallJm.md): linear strides and alignment, the U-interleaved space-filling curve checked against its bit
// formula for every element of a tile, AFBC header and body sizes with and without tiled headers, the CRC buffer, mip chains, arrays, and the
// refusals (bad extents, formats, overflow).
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmImageLayout.hpp"

using namespace hardware::mali_valhall_jm;
using formats::PixelFormat;
using layout::ImageDesc;
using layout::ImageLayout;
using layout::LayoutError;
using layout::Modifier;

namespace {

int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

ImageLayout g_layout;

void test_curve() {
  // Every element of a tile lands on a distinct index, as the bit formula of 9.6 gives it.
  bool seen[256] = {};
  for (uint32_t y = 0; y < 16; ++y) {
    for (uint32_t x = 0; x < 16; ++x) {
      const uint32_t index = layout::u_interleaved_index(x, y);
      uint32_t expected = 0;
      for (int bit = 3; bit >= 0; --bit) {
        expected = (expected << 1) | ((y >> bit) & 1u);
        expected = (expected << 1) | (((x >> bit) ^ (y >> bit)) & 1u);
      }
      CHECK(index == expected);
      CHECK(index < 256 && !seen[index]);
      seen[index] = true;
    }
  }
  CHECK(layout::u_interleaved_index(0, 0) == 0);
  CHECK(layout::u_interleaved_index(1, 0) == 1);
  CHECK(layout::u_interleaved_index(1, 1) == 2);
  CHECK(layout::u_interleaved_index(0, 1) == 3);
  CHECK(layout::u_interleaved_index(15, 15) == 0xAA);
}

void test_linear() {
  ImageDesc image;
  image.format = PixelFormat::kR8G8B8A8_UNORM;
  image.width = 17;
  image.height = 5;
  CHECK(layout::compute(image, g_layout) == LayoutError::None);
  CHECK(g_layout.levels[0].row_stride == 128);   // 68 bytes rounded to 64
  CHECK(g_layout.levels[0].surface_stride == 128 * 5);
  CHECK(g_layout.levels[0].size == 640);
  CHECK(g_layout.size == 4096);
  CHECK(*layout::texel_offset(image, g_layout, 0, 0, 0, 3, 2, 0) == 2 * 128 + 3 * 4);
  CHECK(!layout::texel_offset(image, g_layout, 0, 0, 0, 17, 0, 0).has_value());
  CHECK(!layout::texel_offset(image, g_layout, 1, 0, 0, 0, 0, 0).has_value());

  // A full mip chain with layers: level offsets 64-aligned, array stride the sum, total 4 KiB-aligned.
  image.width = 64;
  image.height = 32;
  image.levels = 7;
  image.layers = 3;
  CHECK(layout::compute(image, g_layout) == LayoutError::None);
  CHECK(g_layout.level_count == 7);
  uint64_t expected = 0;
  for (uint32_t l = 0; l < 7; ++l) {
    const layout::LevelLayout& level = g_layout.levels[l];
    CHECK(level.offset == expected);
    CHECK(level.offset % 64 == 0);
    const uint32_t w = 64 >> l ? 64 >> l : 1, h = 32 >> l ? 32 >> l : 1;
    CHECK(level.width == w && level.height == h);
    const uint64_t row = (uint64_t{w} * 4 + 63) / 64 * 64;
    CHECK(level.row_stride == row && level.size == row * h);
    expected = (level.offset + level.size + 63) / 64 * 64;
  }
  CHECK(g_layout.array_stride == expected);
  CHECK(g_layout.size == (expected * 3 + 4095) / 4096 * 4096);
  CHECK(*layout::texel_offset(image, g_layout, 2, 1, 0, 1, 1, 0) == g_layout.array_stride + g_layout.levels[2].offset + 64 + 4);

  // Multisampled: one surface per sample.
  image = ImageDesc{};
  image.width = 16;
  image.height = 16;
  image.samples = 4;
  CHECK(layout::compute(image, g_layout) == LayoutError::None);
  CHECK(g_layout.levels[0].surface_stride == 1024 && g_layout.levels[0].size == 4096);
  CHECK(*layout::texel_offset(image, g_layout, 0, 0, 3, 0, 0, 0) == 3 * 1024);

  // 3D: depth slices halve with the level.
  image = ImageDesc{};
  image.width = 8;
  image.height = 8;
  image.depth = 8;
  image.levels = 4;
  CHECK(layout::compute(image, g_layout) == LayoutError::None);
  CHECK(g_layout.levels[1].depth == 4 && g_layout.levels[1].size == 64 * 4 * 4);
  CHECK(*layout::texel_offset(image, g_layout, 0, 0, 0, 0, 0, 5) == 5 * 64 * 8);

  // Block-compressed linear: rows of blocks.
  image = ImageDesc{};
  image.format = PixelFormat::kDXT5_RGBA;
  image.width = 30;
  image.height = 30;
  CHECK(layout::compute(image, g_layout) == LayoutError::None);
  CHECK(g_layout.levels[0].row_stride == 128 && g_layout.levels[0].size == 128 * 8);   // 8 blocks of 16 bytes per row, 8 rows
  CHECK(*layout::texel_offset(image, g_layout, 0, 0, 0, 29, 5, 0) == 1 * 128 + 7 * 16);
}

void test_u_interleaved() {
  ImageDesc image;
  image.format = PixelFormat::kR8G8B8A8_UNORM;
  image.modifier = Modifier::UInterleaved;
  image.width = 40;
  image.height = 20;
  CHECK(layout::compute(image, g_layout) == LayoutError::None);
  // 3 x 2 tiles of 1 KiB.
  CHECK(g_layout.levels[0].row_stride == 3 * 1024);
  CHECK(g_layout.levels[0].surface_stride == 6 * 1024);
  CHECK(*layout::texel_offset(image, g_layout, 0, 0, 0, 17, 18, 0) == 3 * 1024 + 1 * 1024 + layout::u_interleaved_index(1, 2) * 4);
  // A small format: a tile row of 256 bytes x 1 tile, aligned to 64.
  image.format = PixelFormat::kR8_UNORM;
  image.width = 3;
  image.height = 3;
  CHECK(layout::compute(image, g_layout) == LayoutError::None);
  CHECK(g_layout.levels[0].row_stride == 256 && g_layout.levels[0].surface_stride == 256);
  // Compressed: tiles of 4x4 blocks (16x16 texels of a 4x4-block format).
  image.format = PixelFormat::kETC2_RGB8;
  image.width = 33;
  image.height = 16;
  CHECK(layout::compute(image, g_layout) == LayoutError::None);
  CHECK(g_layout.levels[0].row_stride == 3 * 16 * 8);
  CHECK(g_layout.levels[0].surface_stride == 384);
  CHECK(*layout::texel_offset(image, g_layout, 0, 0, 0, 20, 4, 0) == 1 * 128 + layout::u_interleaved_index(1, 1) * 8);
}

void test_afbc() {
  ImageDesc image;
  image.format = PixelFormat::kR8G8B8A8_UNORM;
  image.modifier = Modifier::Afbc;
  image.width = 100;
  image.height = 50;
  CHECK(layout::compute(image, g_layout) == LayoutError::None);
  const layout::LevelLayout* level = &g_layout.levels[0];
  CHECK(level->afbc_superblocks_x == 7 && level->afbc_superblocks_y == 4);
  CHECK(level->row_stride == 7 * 16);
  CHECK(level->afbc_header_bytes == 28 * 16);
  CHECK(level->afbc_body_offset == 512);                 // 448 rounded to 128
  CHECK(level->afbc_superblock_bytes == 1024);
  CHECK(level->surface_stride == 512 + 28 * 1024);
  CHECK(!layout::texel_offset(image, g_layout, 0, 0, 0, 0, 0, 0).has_value());

  // Wide superblocks (32x8).
  image.afbc.superblock = desc::AfbcSuperblockSize::kN32x8;
  CHECK(layout::compute(image, g_layout) == LayoutError::None);
  CHECK(g_layout.levels[0].afbc_superblocks_x == 4 && g_layout.levels[0].afbc_superblocks_y == 7);

  // Tiled headers: 8x8 superblocks per header tile up to 32 bits per pixel, 4x4 above; 4 KiB alignment.
  image.afbc.superblock = desc::AfbcSuperblockSize::kN16x16;
  image.afbc.tiled_headers = true;
  CHECK(layout::compute(image, g_layout) == LayoutError::None);
  level = &g_layout.levels[0];
  CHECK(level->afbc_superblocks_x == 8 && level->afbc_superblocks_y == 8);
  CHECK(level->row_stride == 1024);
  CHECK(level->afbc_header_bytes == 1024 && level->afbc_body_offset == 4096);
  CHECK(level->surface_stride == 4096 + 64 * 1024);
  image.format = PixelFormat::kR16G16B16A16_FLOAT;
  CHECK(layout::compute(image, g_layout) == LayoutError::None);
  CHECK(g_layout.levels[0].afbc_superblocks_x == 8 && g_layout.levels[0].row_stride == 8 * 16 * 4);
  // RGB565 superblock payload 512 bytes: already a multiple of 128.
  image.format = PixelFormat::kR5G6B5_UNORM;
  image.width = 16;
  image.height = 16;
  image.levels = 5;
  CHECK(layout::compute(image, g_layout) == LayoutError::None);
  for (uint32_t l = 0; l < 5; ++l) {
    CHECK(g_layout.levels[l].offset % 4096 == 0);
  }
  CHECK(g_layout.levels[0].afbc_superblock_bytes == 512);
  // Refusals.
  image.afbc.superblock = 3;
  CHECK(layout::compute(image, g_layout) == LayoutError::Unsupported);
  image.afbc.superblock = 0;
  image.format = PixelFormat::kDXT1_RGB;
  CHECK(layout::compute(image, g_layout) == LayoutError::BadFormat);
}

void test_crc() {
  ImageDesc image;
  image.format = PixelFormat::kR8G8B8A8_UNORM;
  image.modifier = Modifier::UInterleaved;
  image.width = 100;
  image.height = 40;
  image.levels = 2;
  image.crc = true;
  CHECK(layout::compute(image, g_layout) == LayoutError::None);
  const layout::LevelLayout& level = g_layout.levels[0];
  // 4 regions x 2 tiles = 8 tiles across (64 bytes), 2 regions x 2 = 4 tile rows.
  CHECK(level.crc_stride == 64 && level.crc_size == 256);
  CHECK(level.crc_offset == level.offset + level.size);
  CHECK(g_layout.levels[1].offset == level.crc_offset + 256);
  CHECK(g_layout.levels[1].crc_size == 0);
}

void test_refusals() {
  ImageDesc image;
  image.width = 0;
  CHECK(layout::compute(image, g_layout) == LayoutError::BadExtent);
  image.width = 8;
  image.layers = 0;
  CHECK(layout::compute(image, g_layout) == LayoutError::BadExtent);
  image.layers = 1;
  image.levels = 5;   // 8x1 has 4 levels
  CHECK(layout::compute(image, g_layout) == LayoutError::BadExtent);
  image.levels = 1;
  image.depth = 2;
  image.samples = 2;
  CHECK(layout::compute(image, g_layout) == LayoutError::BadExtent);
  image.samples = 1;
  image.layers = 2;
  CHECK(layout::compute(image, g_layout) == LayoutError::BadExtent);
  image = ImageDesc{};
  image.format = PixelFormat::kR8_G8B8_420_UNORM;
  CHECK(layout::compute(image, g_layout) == LayoutError::BadFormat);
  image.format = PixelFormat::kL8A8_UNORM;
  CHECK(layout::compute(image, g_layout) == LayoutError::BadFormat);
  image.format = PixelFormat::kNONE;
  CHECK(layout::compute(image, g_layout) == LayoutError::BadFormat);
  image.format = static_cast<PixelFormat>(0xFFFF);
  CHECK(layout::compute(image, g_layout) == LayoutError::BadFormat);
  // Sizes that do not fit 64 bits.
  image = ImageDesc{};
  image.format = PixelFormat::kR32G32B32A32_FLOAT;
  image.width = 0xFFFFFFFFu;
  image.height = 0xFFFFFFFFu;
  image.layers = 0xFFFFFFFFu;
  CHECK(layout::compute(image, g_layout) == LayoutError::Overflow);
  image.layers = 1;
  image.samples = 0xFFFFFFFFu;
  CHECK(layout::compute(image, g_layout) == LayoutError::Overflow);
  image.modifier = Modifier::Afbc;
  image.samples = 1;
  CHECK(layout::compute(image, g_layout) == LayoutError::Overflow);
  image.modifier = Modifier::UInterleaved;
  CHECK(layout::compute(image, g_layout) == LayoutError::Overflow);
}

}  // namespace

int main() {
  test_curve();
  test_linear();
  test_u_interleaved();
  test_afbc();
  test_crc();
  test_refusals();
  if (g_failed) {
    printf("MaliValhallJmImageLayoutTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("MaliValhallJmImageLayoutTest: all passed\n");
  return 0;
}
