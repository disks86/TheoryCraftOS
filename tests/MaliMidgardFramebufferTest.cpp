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

// Host test: framebuffer descriptors, textures and samplers (docs/Hardware/Arm/MaliMidgard.md 11.5 and 11.8; MaliMidgardFramebuffer,
// MaliMidgardTexture): golden SFBD and MFBD words from the companion's field tables, the tagged MFBD pointer, the v5 tile-size selection
// worked by hand for one, two and eight targets with MSAA, CRC only with 16 x 16 tiles and one target, the tile-enable map, texture headers
// and surface lists for 2D mipmaps, cube maps, 3D, multisampled, ASTC (tags, TEXTURE_FEATURES_0 gating) and AFBC, sampler words with the
// reversed compare and the legacy clamp modes, and the refusals of each encoder leaving its output untouched.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardIdentity.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardTexture.hpp"

using namespace hardware::mali_midgard;

static int g_failed = 0;
#define CHECK(condition)                                              \
  do {                                                                \
    if (!(condition)) {                                               \
      printf("FAILED line %d: %s\n", __LINE__, #condition);           \
      ++g_failed;                                                     \
    }                                                                 \
  } while (0)

static framebuffer::ColorTarget rgba8_target(uint64_t base, uint32_t row) {
  framebuffer::ColorTarget c;
  c.present = true;
  c.internal_format = desc::enums::ColorBufferInternalFormat::kR8g8b8a8;
  c.writeback_format = desc::enums::v5::ColorFormat::kR8g8b8a8;
  c.tile_bytes = 4;
  c.swizzle = 0x688;
  c.block_format = 2;
  c.base = base;
  c.row_stride = row;
  c.clear = true;
  c.clear_words[0] = 0xFF000000;
  return c;
}

static framebuffer::Pass base_pass(uint32_t width, uint32_t height) {
  framebuffer::Pass pass;
  pass.width = width;
  pass.height = height;
  pass.tiler = tiler::plan(true, width, height, false, 0).value();
  pass.polygon_list = 0x3000'0000;
  return pass;
}

static void test_sfbd() {
  framebuffer::Pass pass = base_pass(1920, 1080);
  pass.color[0] = rgba8_target(0x1000'0000, 7680);
  pass.zs.depth = pass.zs.stencil = true;
  pass.zs.zs_format = desc::enums::ZsFormat::kD24s8;
  pass.zs.zs_block_format = 0;
  pass.zs.zs_base = 0x2000'0000;
  pass.zs.zs_row_stride = 30720;
  pass.zs.z_clear = true;
  pass.zs.s_clear = true;
  pass.zs.s_clear_value = 0x80;
  static uint32_t w[framebuffer::kSfbdWords];
  memset(w, 0xFF, sizeof(w));
  framebuffer::Encoded e;
  CHECK(framebuffer::encode_sfbd(Words(w, framebuffer::kSfbdWords), 0x0500'0000, pass, &e));
  CHECK(e.pointer == 0x0500'0000 && e.bytes == 320 && e.tile_pixels == 256 && !e.crc_used);
  CHECK(w[0] == 0 && w[1] == 31 && w[2] == 0);   // Local Storage: no TLS, no workgroup memory
  CHECK(w[8] == (1u | 0x688u << 6 | 19u << 18 | 2u << 26 | 1u << 28 | 1u << 29 | 1u << 31));
  CHECK(w[9] == (2u << 11 | 5u << 18 | 1u << 23));
  CHECK(w[10] == 0 && w[11] == (1919u | 1079u << 16));
  CHECK(w[20] == 0x1000'0000 && w[21] == 0 && w[22] == 7680 && w[23] == 0);   // colour writeback
  CHECK(w[24] == 0x2000'0000 && w[26] == 30720);                              // ZS writeback
  CHECK(w[32] == 0xFF000000 && w[33] == 0 && w[36] == 0x3F800000 && w[40] == 0x80);
  CHECK(w[48] == 512 && w[49] == 0x1000 && w[50] == 0x3000'0000 && w[52] == 0x3000'0200 && w[54] == 0x3000'0000 && w[56] == 0x3000'0000);
  bool rest_zero = true;
  for (uint32_t i = 58; i < 80; ++i) rest_zero &= w[i] == 0;
  CHECK(rest_zero);
  // Preload instead of clear: the load address overlays the clear words.
  pass.color[0].clear = false;
  pass.color[0].preload = true;
  CHECK(framebuffer::encode_sfbd(Words(w, framebuffer::kSfbdWords), 0x0500'0000, pass, &e));
  CHECK(w[32] == 0x1000'0000 && w[34] == 7680 && (w[8] >> 30) == 3 && ((w[8] >> 29) & 1) == 0);
  // CRC on v4.
  pass.crc.enable = true;
  pass.crc.base = 0x1080'0000;
  pass.crc.row_stride = 960;
  CHECK(framebuffer::encode_sfbd(Words(w, framebuffer::kSfbdWords), 0x0500'0000, pass, &e) && e.crc_used);
  CHECK(((w[9] >> 14) & 3) == 3 && w[16] == 0x1080'0000 && w[18] == 960);
  // Refusals.
  uint32_t before[framebuffer::kSfbdWords];
  memcpy(before, w, sizeof(w));
  framebuffer::Pass bad = pass;
  bad.color[0].clear = true;   // clear and preload at once
  CHECK(!framebuffer::encode_sfbd(Words(w, framebuffer::kSfbdWords), 0x0500'0000, bad, &e));
  bad = pass;
  bad.color[0].internal_format = desc::enums::ColorBufferInternalFormat::kRaw32;   // v4: Raw Value (0) instead
  CHECK(!framebuffer::encode_sfbd(Words(w, framebuffer::kSfbdWords), 0x0500'0000, bad, &e));
  bad = pass;
  bad.color_count = 2;
  CHECK(!framebuffer::encode_sfbd(Words(w, framebuffer::kSfbdWords), 0x0500'0000, bad, &e));
  bad = pass;
  bad.color[0].block_format = desc::enums::v5::BlockFormat::kAfbc;
  CHECK(!framebuffer::encode_sfbd(Words(w, framebuffer::kSfbdWords), 0x0500'0000, bad, &e));
  bad = pass;
  bad.samples = 16;   // the 16x grid is v5 only
  bad.color[0].msaa = desc::enums::Msaa::kAverage;
  CHECK(!framebuffer::encode_sfbd(Words(w, framebuffer::kSfbdWords), 0x0500'0000, bad, &e));
  bad = pass;
  bad.samples = 4;   // MSAA mode Single with 4 samples
  CHECK(!framebuffer::encode_sfbd(Words(w, framebuffer::kSfbdWords), 0x0500'0000, bad, &e));
  CHECK(!framebuffer::encode_sfbd(Words(w, framebuffer::kSfbdWords), 0x0500'0020, pass, &e));
  CHECK(!framebuffer::encode_sfbd(Words(w, framebuffer::kSfbdWords - 1), 0x0500'0000, pass, &e));
  bad = pass;
  bad.polygon_list = 0;   // the tiler context needs its list
  CHECK(!framebuffer::encode_sfbd(Words(w, framebuffer::kSfbdWords), 0x0500'0000, bad, &e));
  CHECK(memcmp(before, w, sizeof(w)) == 0);
  // 4x MSAA: rotated grid, log2 2.
  bad = pass;
  bad.samples = 4;
  bad.color[0].msaa = desc::enums::Msaa::kAverage;
  CHECK(framebuffer::encode_sfbd(Words(w, framebuffer::kSfbdWords), 0x0500'0000, bad, &e));
  CHECK(((w[8] >> 3) & 7) == 2 && ((w[8] >> 23) & 3) == 1 && ((w[9] >> 8) & 3) == 1);
}

static void test_tile_size() {
  framebuffer::Pass pass = base_pass(1920, 1080);
  pass.color[0] = rgba8_target(0x1000'0000, 7680);
  framebuffer::TileSize t = framebuffer::select_tile_size(pass, 4096, 4096).value();
  CHECK(t.tile_pixels == 256 && t.bytes_per_pixel == 4 && t.colour_allocation == 1024 && t.offsets[0] == 0);
  // RGBA8 + RGBA32F (RAW128, 16 bytes) + D24S8: 20 bytes -> 4096 >> 5 = 128 pixels; 2560 -> 3 KiB; RT1 at 4 x 128.
  pass.color_count = 2;
  pass.color[1] = rgba8_target(0x1100'0000, 30720);
  pass.color[1].internal_format = desc::enums::ColorBufferInternalFormat::kRaw128;
  pass.color[1].writeback_format = desc::enums::v5::ColorFormat::kRaw128;
  pass.color[1].tile_bytes = 16;
  pass.zs.depth = true;
  pass.zs.zs_format = desc::enums::ZsFormat::kD24s8;
  pass.zs.zs_base = 0x2000'0000;
  pass.zs.zs_row_stride = 7680;
  t = framebuffer::select_tile_size(pass, 4096, 4096).value();
  CHECK(t.tile_pixels == 128 && t.bytes_per_pixel == 20 && t.colour_allocation == 3072 && t.offsets[1] == 512);
  // 16x MSAA of one RGBA8 target: 64 bytes -> 64 pixels.
  framebuffer::Pass msaa = base_pass(64, 64);
  msaa.color[0] = rgba8_target(0x1000'0000, 256);
  msaa.samples = 16;
  t = framebuffer::select_tile_size(msaa, 4096, 4096).value();
  CHECK(t.tile_pixels == 64 && t.colour_allocation == 4096);
  // Eight RAW128 targets at 4x: 512 bytes -> 8 pixels, doubled to 16; 8 KiB; offsets of 1 KiB.
  framebuffer::Pass eight = base_pass(64, 64);
  eight.color_count = 8;
  eight.samples = 4;
  for (uint32_t i = 0; i < 8; ++i) {
    eight.color[i] = rgba8_target(0x1000'0000 + i * 0x10'0000, 1024);
    eight.color[i].tile_bytes = 16;
  }
  t = framebuffer::select_tile_size(eight, 4096, 4096).value();
  CHECK(t.tile_pixels == 16 && t.colour_allocation == 8192 && t.offsets[3] == 3 * 1024 && t.offsets[7] == 7 * 1024);
  // An empty slot raises the total to 4 x samples.
  framebuffer::Pass empty = base_pass(64, 64);
  empty.color[0].present = false;
  t = framebuffer::select_tile_size(empty, 4096, 4096).value();
  CHECK(t.bytes_per_pixel == 4 && t.tile_pixels == 256);
  // Too large for the tile buffer.
  for (uint32_t i = 0; i < 8; ++i) eight.color[i].tile_bytes = 256;
  eight.samples = 16;
  CHECK(!framebuffer::select_tile_size(eight, 4096, 4096).has_value());
  CHECK(!framebuffer::select_tile_size(pass, 3000, 4096).has_value());
}

static void test_mfbd() {
  framebuffer::Pass pass = base_pass(1920, 1080);
  pass.color_count = 2;
  pass.color[0] = rgba8_target(0x1000'0000, 7680);
  pass.color[1] = rgba8_target(0x1100'0000, 30720);
  pass.color[1].internal_format = desc::enums::ColorBufferInternalFormat::kRaw128;
  pass.color[1].writeback_format = desc::enums::v5::ColorFormat::kRaw128;
  pass.color[1].tile_bytes = 16;
  pass.color[1].clear = false;
  pass.zs.depth = true;
  pass.zs.zs_format = desc::enums::ZsFormat::kD24s8;
  pass.zs.zs_base = 0x2000'0000;
  pass.zs.zs_row_stride = 7680;
  pass.zs.z_clear = true;
  static uint32_t w[framebuffer::mfbd_bytes(8, true) / 4];
  memset(w, 0xFF, sizeof(w));
  framebuffer::Encoded e;
  CHECK(framebuffer::encode_mfbd(Words(w, 176), 0x0600'0000, pass, 4096, 4096, &e));
  CHECK(e.bytes == 320 && e.pointer == (0x0600'0000u | 1u | 2u | 1u << 2) && e.tile_pixels == 128 && !e.crc_used);
  CHECK(w[8] == (1919u | 1079u << 16) && w[9] == 0 && w[10] == (1919u | 1079u << 16));
  CHECK(w[11] == (2u << 6 | 7u << 9 | 1u << 19 | 3u << 24));
  CHECK(w[12] == (1u << 16 | 1u << 18 | 1u << 21) && w[13] == 0x3F800000);
  CHECK(w[14] == 512 && w[15] == 0x1000);   // tiler context at 56
  CHECK(w[24] == 0 && w[31] == 0);          // weights at 96
  // The ZS target in the extension at 128.
  CHECK(w[35] == (5u | 2u << 4 | 1u << 10) && w[36] == 0x2000'0000 && w[38] == 7680);
  // RT 0 at 192 and RT 1 at 256.
  CHECK(w[48] == (1u << 26) && w[49] == (1u | 19u << 3 | 2u << 10 | 1u << 15 | 0x688u << 16 | 1u << 31));
  CHECK(w[50] == (19u << 3 | 2u << 10) && w[56] == 0x1000'0000 && w[58] == 7680 && w[60] == 0xFF000000 && w[61] == 0);
  CHECK(w[64] == (512u | 36u << 26) && w[65] == (1u | 7u << 3 | 2u << 10 | 1u << 15 | 0x688u << 16) && w[72] == 0x1100'0000);
  CHECK(w[80] == 0xFFFFFFFF);   // nothing beyond the descriptor
  // One target with CRC: 16 x 16 tiles, the CRC in the extension.
  framebuffer::Pass one = base_pass(1920, 1080);
  one.color[0] = rgba8_target(0x1000'0000, 7680);
  one.crc.enable = true;
  one.crc.base = 0x1080'0000;
  one.crc.row_stride = 960;
  CHECK(framebuffer::encode_mfbd(Words(w, 176), 0x0600'0000, one, 4096, 4096, &e));
  CHECK(e.crc_used && e.tile_pixels == 256 && e.bytes == 256 && e.pointer == (0x0600'0000u | 3u));
  CHECK(w[32] == 0x1080'0000 && w[34] == 960 && (w[12] >> 30) == 3 && ((w[11] >> 9) & 15) == 8);
  // Two targets: tiles of 128 pixels, so no CRC even when asked; no extension then.
  pass.zs = framebuffer::DepthStencilTarget{};
  pass.crc = one.crc;
  CHECK(framebuffer::encode_mfbd(Words(w, 176), 0x0600'0000, pass, 4096, 4096, &e) && !e.crc_used && e.bytes == 256);
  CHECK(e.pointer == (0x0600'0000u | 1u | 1u << 2) && (w[12] & (1u << 21)) == 0);
  // A missing slot: RGBA8, dithering on, no writes.
  pass.color[1].present = false;
  CHECK(framebuffer::encode_mfbd(Words(w, 176), 0x0600'0000, pass, 4096, 4096, &e));
  CHECK(w[48] == (1024u | 1u << 26) && w[49] == (1u << 15) && w[52] == 0);   // RT 1 (no extension): after RT 0's 4 x 256 bytes
  // AFBC target.
  framebuffer::Pass afbc = base_pass(100, 40);
  afbc.color[0] = rgba8_target(0x1000'0000, 0);
  afbc.color[0].block_format = 3;
  afbc.color[0].afbc_body = 0x1000'0180;
  afbc.color[0].afbc_body_size = 21504;
  afbc.color[0].afbc_ytr = true;
  CHECK(framebuffer::encode_mfbd(Words(w, 176), 0x0600'0000, afbc, 4096, 4096, &e));
  CHECK(w[32 + 4] == 0x1000'0000 && w[32 + 7] == (9u | 1u << 16 | 1u << 17) && w[32 + 8] == 0x1000'0180 && w[32 + 10] == 21504);
  CHECK(((w[33] >> 10) & 3) == 3);
  afbc.color[0].preload = true;
  afbc.color[0].clear = false;
  CHECK(!framebuffer::encode_mfbd(Words(w, 176), 0x0600'0000, afbc, 4096, 4096, &e));   // no preload of AFBC
  // Refusals.
  CHECK(!framebuffer::encode_mfbd(Words(w, 63), 0x0600'0000, one, 4096, 4096, &e));
  CHECK(!framebuffer::encode_mfbd(Words(w, 176), 0x0600'0010, one, 4096, 4096, &e));
  framebuffer::Pass none = one;
  none.color_count = 0;
  CHECK(!framebuffer::encode_mfbd(Words(w, 176), 0x0600'0000, none, 4096, 4096, &e));
  none = one;
  none.samples = 2;   // never on Midgard
  none.color[0].msaa = desc::enums::Msaa::kAverage;
  CHECK(!framebuffer::encode_mfbd(Words(w, 176), 0x0600'0000, none, 4096, 4096, &e));
  none = one;
  none.zs.stencil = true;   // stencil in a ZS surface that does not exist
  CHECK(!framebuffer::encode_mfbd(Words(w, 176), 0x0600'0000, none, 4096, 4096, &e));
  // 16x: the other tie-break rule.
  none = one;
  none.crc.enable = false;
  none.samples = 16;
  none.color[0].msaa = desc::enums::Msaa::kAverage;
  CHECK(framebuffer::encode_mfbd(Words(w, 176), 0x0600'0000, none, 4096, 4096, &e) && ((w[11] >> 6) & 7) == 3 && ((w[11] >> 3) & 7) == 4);
  CHECK(!framebuffer::mfbd_pointer(0x0600'0000, 9, false).has_value() && !framebuffer::mfbd_pointer(0x0600'0001, 1, false).has_value());
}

static void test_tile_enable_map() {
  const framebuffer::TileEnableMap m = framebuffer::tile_enable_map(1920, 1080).value();
  CHECK(m.row_stride == 64 && m.rows == 34);
  static uint8_t map[64 * 34];
  memset(map, 0, sizeof(map));
  CHECK(framebuffer::mark_damage(ArrayView<uint8_t>(map, sizeof(map)), m, 1920, 1080, 40, 40, 100, 70));
  CHECK(map[64] == 0x0E && map[128] == 0x0E && map[0] == 0 && map[192] == 0);
  uint32_t set = 0;
  for (uint8_t b : map) set += static_cast<uint32_t>(__builtin_popcount(b));
  CHECK(set == 6);
  CHECK(framebuffer::mark_damage(ArrayView<uint8_t>(map, sizeof(map)), m, 1920, 1080, 5000, 5000, 6000, 6000));   // outside: nothing
  CHECK(framebuffer::mark_damage(ArrayView<uint8_t>(map, sizeof(map)), m, 1920, 1080, 1900, 1070, 4000, 4000));   // clipped
  CHECK((map[33 * 64 + 7] & 0x08) != 0);   // region (59, 33): bit 33 x 512 + 59
  CHECK(!framebuffer::mark_damage(ArrayView<uint8_t>(map, 100), m, 1920, 1080, 0, 0, 10, 10));
  CHECK(!framebuffer::tile_enable_map(60000, 10).has_value() && framebuffer::tile_enable_map(49152, 10).value().row_stride == 192);
}

static void test_texture() {
  const formats::FormatInfo* rgba8 = formats::find_format("R8G8B8A8_UNORM", 14);
  CHECK(rgba8 != nullptr);
  if (rgba8 == nullptr) return;
  surface::ImageDesc image;
  image.element.bytes = 4;
  image.width = image.height = 64;
  image.levels = 3;
  const surface::Plan plan = surface::plan(image).value();
  texture::TextureDesc t;
  t.format = rgba8;
  t.width = t.height = 64;
  t.levels = 3;
  t.base = 0x4000'0000;
  uint32_t w[8 + 4 * 24];
  memset(w, 0xFF, sizeof(w));
  CHECK(texture::surface_count(t) == 3 && texture::descriptor_words(t) == 20);
  CHECK(texture::encode_texture(Words(w, 20), 5, nullptr, t, plan));
  CHECK(w[0] == (63u | 63u << 16) && w[1] == 0);
  CHECK(w[2] == (formats::format_word(*rgba8) | 2u << 22 | 2u << 24 | 3u << 28) && w[3] == 2u << 24 && w[4] == 0x688);
  CHECK(w[8] == 0x4000'0000 && w[9] == 0 && w[10] == 256 && w[11] == 16384);
  CHECK(w[12] == 0x4000'4000 && w[14] == 128 && w[16] == 0x4000'5000 && w[18] == 64);
  CHECK(w[20] == 0xFFFFFFFF);
  // Refusals.
  uint32_t before[sizeof(w) / 4];
  memcpy(before, w, sizeof(w));
  CHECK(!texture::encode_texture(Words(w, 19), 5, nullptr, t, plan));
  texture::TextureDesc bad = t;
  bad.base = 0x4000'0020;
  CHECK(!texture::encode_texture(Words(w, 20), 5, nullptr, bad, plan));
  bad = t;
  bad.levels = 2;   // not the plan's
  CHECK(!texture::encode_texture(Words(w, 20), 5, nullptr, bad, plan));
  bad = t;
  bad.afbc_ytr = true;   // YTR without AFBC
  CHECK(!texture::encode_texture(Words(w, 20), 5, nullptr, bad, plan));
  bad = t;
  bad.swizzle = 0x1000;
  CHECK(!texture::encode_texture(Words(w, 20), 5, nullptr, bad, plan));
  CHECK(memcmp(before, w, sizeof(w)) == 0);

  // A cube map: per layer, then level, then face.
  surface::ImageDesc cube_image;
  cube_image.layout = surface::Layout::kUInterleaved;
  cube_image.element.bytes = 4;
  cube_image.width = cube_image.height = 16;
  cube_image.levels = 2;
  cube_image.layers = 6;
  const surface::Plan cube_plan = surface::plan(cube_image).value();
  texture::TextureDesc cube = t;
  cube.dimension = texture::Dimension::kCube;
  cube.width = cube.height = 16;
  cube.levels = 2;
  cube.layout = surface::Layout::kUInterleaved;
  CHECK(texture::surface_count(cube) == 12);
  CHECK(texture::encode_texture(Words(w, 8 + 48), 5, nullptr, cube, cube_plan));
  CHECK(((w[2] >> 22) & 3) == 0 && ((w[2] >> 24) & 15) == 1 && w[1] == 0);
  const uint32_t entry = 8 + 4 * (6 + 2);   // level 1, face 2
  CHECK(w[entry] == 0x4000'0000 + 2 * cube_plan.array_stride + cube_plan.levels[1].offset && w[entry + 2] == cube_plan.levels[1].row_stride);
  // 3D: one entry per level, the surface stride is the slice pitch.
  surface::ImageDesc volume_image;
  volume_image.element.bytes = 4;
  volume_image.width = volume_image.height = 16;
  volume_image.depth = 8;
  volume_image.levels = 2;
  const surface::Plan volume_plan = surface::plan(volume_image).value();
  texture::TextureDesc volume = t;
  volume.dimension = texture::Dimension::k3d;
  volume.width = volume.height = 16;
  volume.depth = 8;
  volume.levels = 2;
  CHECK(texture::surface_count(volume) == 2 && texture::encode_texture(Words(w, 16), 5, nullptr, volume, volume_plan));
  CHECK(w[1] == 7 && w[11] == 1024 && w[12] == 0x4000'0000 + 8192 && w[15] == 512);
  // Multisampled.
  surface::ImageDesc ms_image;
  ms_image.element.bytes = 4;
  ms_image.width = ms_image.height = 16;
  ms_image.samples = 4;
  const surface::Plan ms_plan = surface::plan(ms_image).value();
  texture::TextureDesc ms = t;
  ms.width = ms.height = 16;
  ms.levels = 1;
  ms.samples = 4;
  CHECK(texture::encode_texture(Words(w, 24), 5, nullptr, ms, ms_plan) && w[1] == 3 && w[8 + 12] == 0x4000'0000 + 3 * 1024);
  ms.dimension = texture::Dimension::kCube;
  CHECK(!texture::encode_texture(Words(w, 24), 5, nullptr, ms, ms_plan));

  // ASTC: v5 only, gated by TEXTURE_FEATURES_0, tagged with the block size.
  const formats::FormatInfo* astc = formats::find_format("ASTC_8x5", 8);
  CHECK(astc != nullptr);
  if (astc != nullptr) {
    Features features;
    features.texture_features[0] = 1u << astc->value;
    surface::ImageDesc astc_image;
    astc_image.element.block_width = 8;
    astc_image.element.block_height = 5;
    astc_image.element.bytes = 16;
    astc_image.width = 64;
    astc_image.height = 40;
    const surface::Plan astc_plan = surface::plan(astc_image).value();
    texture::TextureDesc a = t;
    a.format = astc;
    a.width = 64;
    a.height = 40;
    a.levels = 1;
    a.astc_block[0] = 8;
    a.astc_block[1] = 5;
    CHECK(texture::pointer_tag(a).value() == (4u | 1u << 3));
    CHECK(texture::encode_texture(Words(w, 12), 5, &features, a, astc_plan) && w[8] == (0x4000'0000u | 12u));
    CHECK(!texture::encode_texture(Words(w, 12), 5, nullptr, a, astc_plan));     // registers unknown: refused
    Features without;
    CHECK(!texture::encode_texture(Words(w, 12), 5, &without, a, astc_plan));    // bit clear
    CHECK(!texture::encode_texture(Words(w, 12), 4, &features, a, astc_plan));   // v4 has no ASTC
    a.astc_block[0] = 7;
    CHECK(!texture::pointer_tag(a).has_value());
  }
  // AFBC: v5, compressible formats, YTR tag.
  surface::ImageDesc afbc_image;
  afbc_image.layout = surface::Layout::kAfbc;
  afbc_image.element.bytes = 4;
  afbc_image.width = 100;
  afbc_image.height = 40;
  const surface::Plan afbc_plan = surface::plan(afbc_image).value();
  texture::TextureDesc af = t;
  af.width = 100;
  af.height = 40;
  af.levels = 1;
  af.layout = surface::Layout::kAfbc;
  af.afbc_ytr = true;
  CHECK(texture::encode_texture(Words(w, 12), 5, nullptr, af, afbc_plan));
  CHECK(((w[2] >> 24) & 15) == 12 && w[8] == (0x4000'0000u | 1u) && w[10] == 112 && w[11] == 21888);
  CHECK(!texture::encode_texture(Words(w, 12), 4, nullptr, af, afbc_plan));
  const formats::FormatInfo* r16 = formats::find_format("R16_UNORM", 9);
  if (r16 != nullptr) {
    af.format = r16;
    af.afbc_ytr = false;
    CHECK(!texture::encode_texture(Words(w, 12), 5, nullptr, af, afbc_plan));
  }
}

static void test_sampler() {
  uint32_t w[8];
  memset(w, 0xFF, sizeof(w));
  texture::SamplerDesc s;
  CHECK(texture::encode_sampler(Words(w, 8), s));
  CHECK(w[0] == 0x23 && w[1] == 0 && w[2] == (9u | 9u << 4 | 9u << 8 | 1u << 15) && w[3] == 0 && w[4] == 0);
  s.magnify_linear = s.minify_linear = true;
  s.mip = texture::Mip::kLinear;
  s.lod_bias_256 = -384;
  s.min_lod_256 = 256;
  s.max_lod_256 = 2560;
  s.compare = true;
  s.compare_function = texture::Compare::kLess;
  s.wrap[0] = texture::Wrap::kClamp;
  s.wrap[1] = texture::Wrap::kMirroredClamp;
  s.wrap[2] = texture::Wrap::kRepeat;
  s.border[3] = 0x3F800000;
  CHECK(texture::encode_sampler(Words(w, 8), s));
  CHECK(w[0] == (3u << 3 | 1u << 5 | 0xFE80u << 16) && w[1] == (256u | 2560u << 16));
  CHECK(w[2] == (10u | 14u << 4 | 8u << 8 | 4u << 12 | 1u << 15) && w[7] == 0x3F800000);
  // Nearest filtering: the legacy clamps become their clamp-to-edge forms.
  s.magnify_linear = s.minify_linear = false;
  CHECK(texture::encode_sampler(Words(w, 8), s) && (w[2] & 0xFF) == (9u | 13u << 4));
  // No mip filter: one level.
  s.mip = texture::Mip::kNone;
  CHECK(texture::encode_sampler(Words(w, 8), s) && w[1] == (256u | 256u << 16) && ((w[0] >> 3) & 3) == 0);
  // Compare functions reversed.
  CHECK(texture::compare_func(texture::Compare::kLessEqual) == desc::enums::Func::kGequal);
  CHECK(texture::compare_func(texture::Compare::kGreaterEqual) == desc::enums::Func::kLequal);
  CHECK(texture::compare_func(texture::Compare::kGreater) == desc::enums::Func::kLess);
  CHECK(texture::compare_func(texture::Compare::kEqual) == desc::enums::Func::kEqual);
  CHECK(texture::compare_func(texture::Compare::kAlways) == desc::enums::Func::kAlways);
  // Refusals.
  uint32_t before[8];
  memcpy(before, w, sizeof(w));
  texture::SamplerDesc bad = s;
  bad.min_lod_256 = 3000;   // above the maximum
  CHECK(!texture::encode_sampler(Words(w, 8), bad));
  bad = s;
  bad.lod_bias_256 = 40000;
  CHECK(!texture::encode_sampler(Words(w, 8), bad));
  bad = s;
  bad.max_lod_256 = 0x10000;
  CHECK(!texture::encode_sampler(Words(w, 8), bad));
  CHECK(!texture::encode_sampler(Words(w, 7), s));
  CHECK(memcmp(before, w, sizeof(w)) == 0);
}

int main() {
  test_sfbd();
  test_tile_size();
  test_mfbd();
  test_tile_enable_map();
  test_texture();
  test_sampler();
  if (g_failed != 0) {
    printf("MaliMidgardFramebufferTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliMidgardFramebufferTest: all passed\n");
  return 0;
}
