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

// Image layouts, compression and sparse tables (Agx.md 9.3 to 9.5), the format table (Agx.Formats.md), descriptors (11.4), the tilebuffer
// (11.3) and ZLS state (11.7). Sizes and offsets are worked out by hand from the document's algorithm in the comments next to them; field
// positions are checked against the bit tables of Agx.Structures.md by reading raw bits, not through the generated unpacker.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxTilebuffer.hpp"

using namespace hardware;
using namespace hardware::agx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// Bits [first, first + width) of a little-endian byte array.
uint64_t bits(const uint8_t* bytes, uint32_t first, uint32_t width) {
  uint64_t value = 0;
  for (uint32_t i = 0; i < width; ++i) value |= static_cast<uint64_t>(bytes[(first + i) / 8] >> ((first + i) % 8) & 1) << i;
  return value;
}

uint32_t f32(float value) {
  uint32_t bits32;
  memcpy(&bits32, &value, 4);
  return bits32;
}

AgxImageDesc rgba8(uint32_t width, uint32_t height, uint32_t levels = 1, uint32_t layers = 1) {
  AgxImageDesc desc;
  desc.channels = 0x28;
  desc.width = width;
  desc.height = height;
  desc.levels = levels;
  desc.layers = layers;
  return desc;
}

void test_formats() {
  const AgxFormatInfo* bgra = agx_format("B8G8R8A8_UNORM");
  CHECK(bgra && bgra->channels == 0x28 && bgra->render_format == 4 && bgra->swizzle[0] == 2 && bgra->swizzle[2] == 0);
  const AgxFormatInfo* srgb = agx_format("R8G8_SRGB");
  CHECK(srgb && srgb->srgb && srgb->srgb_two_channel && srgb->render_format == 10);
  CHECK(agx_format("R8G8B8A8_SRGB")->srgb && !agx_format("R8G8B8A8_SRGB")->srgb_two_channel);
  const AgxFormatInfo* alpha = agx_format("A8_UNORM");
  CHECK(alpha && alpha->swizzle[0] == kAgxSwizzleZero && alpha->swizzle[3] == 0 && alpha->render_format == kAgxNoRenderFormat);
  CHECK(agx_format("R8G8B8X8_UNORM")->swizzle[3] == kAgxSwizzleOne && agx_format("R8G8B8X8_UNORM")->api_components == 4);
  CHECK(agx_format("NOT_A_FORMAT") == nullptr && agx_format(nullptr) == nullptr);
  CHECK(sizeof(kAgxFormats) / sizeof(kAgxFormats[0]) == 211);
  const AgxChannelGeometry* bc1 = agx_channel_geometry(0x74);
  CHECK(bc1 && bc1->bytes == 8 && bc1->block_width == 4 && bc1->compressed);
  const AgxChannelGeometry* astc = agx_channel_geometry(0x6d);
  CHECK(astc && astc->bytes == 16 && astc->block_width == 12 && astc->block_height == 12);
  CHECK(agx_channel_geometry(0x26)->bytes == 4 && agx_channel_geometry(0x32)->bytes == 8 && agx_channel_geometry(0x38)->bytes == 16);
  CHECK(agx_channel_geometry(0x7f) == nullptr);
  uint32_t b = 0;
  bool packed = false;
  CHECK(agx_render_format_bytes(8, &b, &packed) && b == 4 && packed);
  CHECK(agx_render_format_bytes(3, &b, &packed) && b == 2 && !packed);
  CHECK(!agx_render_format_bytes(9, &b, &packed) && !agx_render_format_bytes(14, &b, &packed));
  // Every row: a known channel code, a renderable row's render format has a size.
  for (const AgxFormatInfo& format : kAgxFormats) {
    CHECK(agx_channel_geometry(format.channels) != nullptr);
    if (format.render_format != kAgxNoRenderFormat) CHECK(agx_render_format_bytes(format.render_format, &b, &packed));
  }
}

void test_linear() {
  AgxImageDesc desc = rgba8(100, 50);
  desc.layout = AgxLayout::Linear;
  AgxImagePlan plan;
  CHECK(agx_plan_image(desc, &plan) == Status::Ok);
  CHECK(plan.linear_stride == 512 && plan.layer_stride == 512 * 50);   // align(400, 128) = 512
  uint64_t offset = 0;
  CHECK(agx_element_offset(plan, 0, 0, 3, 2, &offset) && offset == 2 * 512 + 12);
  CHECK(!agx_element_offset(plan, 0, 0, 100, 0, &offset));
  desc.linear_stride = 416;
  desc.layers = 3;
  CHECK(agx_plan_image(desc, &plan) == Status::Ok && plan.linear_stride == 416 && plan.layer_stride == 20864);   // align(416 x 50, 128)
  desc.linear_stride = 408;   // not a multiple of 16
  CHECK(agx_plan_image(desc, &plan) == Status::Invalid);
  desc.linear_stride = 384;   // narrower than a row
  CHECK(agx_plan_image(desc, &plan) == Status::Invalid);
  desc.linear_stride = 0;
  desc.levels = 2;
  CHECK(agx_plan_image(desc, &plan) == Status::Invalid);   // one level only
  desc.levels = 1;
  desc.samples = 4;
  CHECK(agx_plan_image(desc, &plan) == Status::Invalid);
  desc.samples = 1;
  desc.channels = 0x74;   // BC1
  CHECK(agx_plan_image(desc, &plan) == Status::Invalid);
}

void test_tiled() {
  // 256 x 256 RGBA8, full chain (9 levels). Tile 64 x 64 (B = 4); stx = sty = 4; p = 3 (32 < 64).
  AgxImagePlan plan;
  CHECK(agx_plan_image(rgba8(256, 256, 9), &plan) == Status::Ok);
  CHECK(plan.levels == 9 && plan.first_small_level == 3 && plan.element_bytes == 4);
  const uint64_t offsets[9] = {0, 262144, 327680, 344064, 348160, 349184, 349440, 349568, 349696};
  const uint64_t sizes[9] = {262144, 65536, 16384, 4096, 1024, 256, 128, 128, 128};
  for (uint32_t l = 0; l < 9; ++l) CHECK(plan.level[l].offset == offsets[l] && plan.level[l].bytes == sizes[l]);
  CHECK(plan.level[3].tile_width == 32 && plan.level[3].width == 32 && plan.level[8].tile_width == 1);
  CHECK(plan.layer_size == 349824 && !plan.page_aligned_layers && plan.layer_stride == 349824);
  // A mipmapped level only needs levels >= 2 to get the full chain.
  CHECK(agx_plan_image(rgba8(256, 256, 2), &plan) == Status::Ok && plan.levels == 9);
  CHECK(agx_plan_image(rgba8(256, 256, 10), &plan) == Status::Invalid);
  // Two layers: page aligned (more than one level, more than a page, not a single colour layer).
  CHECK(agx_plan_image(rgba8(256, 256, 9, 2), &plan) == Status::Ok && plan.page_aligned_layers && plan.layer_stride == 360448);
  // Element offsets: (65, 1) is in tile 1, Morton index 3.
  CHECK(agx_plan_image(rgba8(256, 256), &plan) == Status::Ok && plan.levels == 1 && plan.layer_size == 262144);
  uint64_t offset = 0;
  CHECK(agx_element_offset(plan, 0, 0, 65, 1, &offset) && offset == 16384 + 12);
  CHECK(agx_element_offset(plan, 0, 0, 2, 64, &offset) && offset == 4 * 16384 + 16);
  // Padding rows and columns: 150 x 150 RGBA8 with mips: stx = sty = 3, p = 2 (37 < 64).
  // Level 1: 9 >> 2 = 2 tiles + a padding column (sty >> 1 = 1) + a padding row (1) + the corner (1) = 5 tiles.
  CHECK(agx_plan_image(rgba8(150, 150, 2), &plan) == Status::Ok);
  CHECK(plan.first_small_level == 2 && plan.level[0].bytes == 9 * 16384 && plan.level[1].bytes == 5 * 16384);
  // Level 2 starts the power-of-two levels: next_pow2(37) = 64 x 64 x 4.
  CHECK(plan.level[2].offset == 14 * 16384 && plan.level[2].bytes == 16384 && plan.level[2].tile_width == 64);
  // Every element of every level lies inside its level.
  for (uint32_t l = 0; l < plan.levels; ++l)
    for (uint32_t y = 0; y < plan.level[l].height; y += 7)
      for (uint32_t x = 0; x < plan.level[l].width; x += 5)
        CHECK(agx_element_offset(plan, l, 0, x, y, &offset) && offset >= plan.level[l].offset &&
              offset < plan.level[l].offset + plan.level[l].bytes);
  // A 1-byte format uses 128 x 128 tiles; 16-byte 32 x 32; 4x MSAA of 16 bytes = 64-byte elements, 16 x 16.
  AgxImageDesc r8 = rgba8(300, 130);
  r8.channels = 0x00;
  CHECK(agx_plan_image(r8, &plan) == Status::Ok && plan.level[0].tile_width == 128 && plan.level[0].bytes == 6 * 16384);
  // Shorter than one tile: level 0 is already a power-of-two tail level (p = 0): 512 x 16, square 16 x 16 tiles.
  r8.height = 10;
  CHECK(agx_plan_image(r8, &plan) == Status::Ok && plan.first_small_level == 0 && plan.level[0].tile_width == 16 &&
        plan.level[0].bytes == 512 * 16);
  AgxImageDesc ms = rgba8(64, 64);
  ms.channels = 0x38;
  ms.samples = 4;
  CHECK(agx_plan_image(ms, &plan) == Status::Ok && plan.element_bytes == 64 && plan.level[0].tile_width == 16 && plan.level[0].bytes == 16 * 16384);
  // 12-byte elements have no tile size.
  AgxImageDesc rgb32 = rgba8(16, 16);
  rgb32.channels = 0x36;
  CHECK(agx_plan_image(rgb32, &plan) == Status::Invalid);
  // Block-compressed: BC1 256 x 256 is 64 x 64 blocks of 8 bytes: tile 64 x 32, 1 x 2 tiles.
  AgxImageDesc bc1 = rgba8(256, 256);
  bc1.channels = 0x74;
  CHECK(agx_plan_image(bc1, &plan) == Status::Ok && plan.block_width == 4 && plan.level[0].width == 64 && plan.level[0].bytes == 2 * 16384);
  // Storage images and layered render targets are page aligned even with one level.
  AgxImageDesc storage = rgba8(16, 16);
  storage.storage_written = true;
  CHECK(agx_plan_image(storage, &plan) == Status::Ok && plan.page_aligned_layers && plan.layer_stride == 16384);
  AgxImageDesc layered = rgba8(16, 16, 1, 4);
  layered.renderable = true;
  CHECK(agx_plan_image(layered, &plan) == Status::Ok && plan.page_aligned_layers && plan.body_bytes == 4 * 16384);
  // 3D: every level in every slice; cube maps: square, layers in sixes.
  AgxImageDesc volume = rgba8(64, 64);
  volume.kind = AgxImageKind::D3;
  volume.depth = 8;
  CHECK(agx_plan_image(volume, &plan) == Status::Ok && plan.layer_count == 8 && plan.body_bytes == 8 * 16384);
  AgxImageDesc cube = rgba8(64, 64, 1, 6);
  cube.kind = AgxImageKind::Cube;
  CHECK(agx_plan_image(cube, &plan) == Status::Ok && plan.layer_count == 6);
  cube.layers = 5;
  CHECK(agx_plan_image(cube, &plan) == Status::Invalid);
  // Refusals: zero or huge sizes, MSAA with mips, MSAA 3D, layers on a 3D image.
  CHECK(agx_plan_image(rgba8(0, 1), &plan) == Status::Invalid && agx_plan_image(rgba8(16385, 1), &plan) == Status::Invalid);
  AgxImageDesc bad = rgba8(64, 64, 2);
  bad.samples = 2;
  CHECK(agx_plan_image(bad, &plan) == Status::Invalid);
  volume.layers = 2;
  CHECK(agx_plan_image(volume, &plan) == Status::Invalid);
}

void test_twiddled() {
  // 100 x 60 RGBA8: one 128 x 64 power-of-two rectangle (32 KiB), tiles of 64 x 64, two per row; layers page aligned.
  AgxImageDesc desc = rgba8(100, 60, 2);
  desc.layout = AgxLayout::Twiddled;
  AgxImagePlan plan;
  CHECK(agx_plan_image(desc, &plan) == Status::Ok && plan.levels == 7);
  CHECK(plan.level[0].bytes == 32768 && plan.level[0].tile_width == 64 && plan.level[0].tiles_per_row == 2);
  CHECK(plan.level[0].stride_elements == 128);
  CHECK(plan.level[1].offset == 32768 && plan.level[1].bytes == 8192 && plan.level[1].tile_width == 32);   // 64 x 32, tile min(64, 32)
  CHECK(plan.page_aligned_layers && plan.layer_stride % 16384 == 0);
  uint64_t offset = 0;
  CHECK(agx_element_offset(plan, 0, 0, 64, 0, &offset) && offset == 64 * 64 * 4);
  CHECK(agx_element_offset(plan, 0, 0, 3, 5, &offset) && offset == agx_interleave(3, 5) * 4);
  CHECK(agx_interleave(3, 5) == 0x27);   // x 0b011 -> bits 0, 2; y 0b101 -> bits 1, 5
}

void test_compression() {
  // 256 x 256 RGBA8 render target: 16 x 16 metadata tiles of 8 bytes = 2048 bytes per layer after the body.
  AgxImageDesc desc = rgba8(256, 256);
  desc.renderable = true;
  desc.compressed = true;
  AgxImagePlan plan;
  CHECK(agx_plan_image(desc, &plan) == Status::Ok && plan.compressed && plan.metadata_offset == 262144);
  CHECK(plan.metadata_layer_stride == 2048 && plan.total_bytes == 262144 + 2048 && plan.compressed_levels == 1);
  uint64_t entry = 0;
  CHECK(agx_metadata_entry_offset(plan, 0, 0, 5, 3, &entry) && entry == 262144 + agx_interleave(5, 3) * 8);
  CHECK(!agx_metadata_entry_offset(plan, 0, 0, 16, 0, &entry));
  // Non-square: 512 x 256 -> 32 x 16 tiles; k = 4; tile (17, 3) = interleave(1, 3) + (16 << 4) = 11 + 256.
  desc.width = 512;
  CHECK(agx_plan_image(desc, &plan) == Status::Ok && plan.metadata_tiles_x[0] == 32 && plan.metadata_tiles_y[0] == 16);
  CHECK(agx_metadata_entry_offset(plan, 0, 0, 17, 3, &entry) && entry == plan.metadata_offset + 267 * 8);
  // Mipmapped 64 x 64 (7 levels): metadata while the larger side >= 16: 64, 32, 16 (3 levels); entries 16, 4, 1 -> 128 each.
  AgxImageDesc mip = rgba8(64, 64, 2);
  mip.renderable = true;
  mip.compressed = true;
  CHECK(agx_plan_image(mip, &plan) == Status::Ok && plan.metadata_layer_stride == 3 * 128 && plan.compressed_levels == 3);
  CHECK(plan.metadata_level_offset[1] == 128 && plan.metadata_level_offset[2] == 256);
  // 4x MSAA doubles both effective sides: 8 x 8 pixels are 16 x 16 samples, the smallest compressible image.
  AgxImageDesc ms = rgba8(8, 8);
  ms.samples = 4;
  ms.renderable = true;
  CHECK(agx_can_compress(ms));
  ms.samples = 2;
  CHECK(!agx_can_compress(ms));   // 2x doubles only the height
  // Not compressible: linear, block-compressed, written storage, neither renderable nor depth, too small.
  AgxImageDesc no = rgba8(64, 64);
  CHECK(!agx_can_compress(no));
  no.renderable = true;
  no.storage_written = true;
  CHECK(!agx_can_compress(no));
  no.storage_written = false;
  no.layout = AgxLayout::Twiddled;
  CHECK(!agx_can_compress(no));
  AgxImageDesc tiny = rgba8(15, 64);
  tiny.depth_stencil = true;
  tiny.channels = 0x21;
  CHECK(!agx_can_compress(tiny));
  tiny.compressed = true;
  CHECK(agx_plan_image(tiny, &plan) == Status::Invalid);
  // Modes per bytes per sample.
  uint8_t u = 0, s = 0;
  CHECK(agx_compression_modes(1, &u, &s) && u == 0x1f && s == 0x60);
  CHECK(agx_compression_modes(2, &u, &s) && u == 0x3f && s == 0x01);
  CHECK(agx_compression_modes(4, &u, &s) && u == 0x7f && s == 0x03);
  CHECK(agx_compression_modes(16, &u, &s) && u == 0xff && s == 0x07 && !agx_compression_modes(3, &u, &s));
  // Fast clear of tile (1, 0): solid mode in the entry, the value in the first eight elements at pixel (16, 0).
  CHECK(agx_plan_image(desc = rgba8(256, 256), &plan) == Status::Ok);
  desc.renderable = true;
  desc.compressed = true;
  CHECK(agx_plan_image(desc, &plan) == Status::Ok);
  std::vector<uint8_t> image(plan.total_bytes, 0);
  const uint8_t colour[4] = {1, 2, 3, 4};
  CHECK(agx_fast_clear_tile(plan, desc, 0, 0, 1, 0, ConstByteView(colour, 4), ByteView(image.data(), image.size())) == Status::Ok);
  CHECK(agx_metadata_entry_offset(plan, 0, 0, 1, 0, &entry));
  for (uint32_t i = 0; i < 8; ++i) CHECK(image[entry + i] == 0x03);
  uint64_t body = 0;
  CHECK(agx_element_offset(plan, 0, 0, 16, 0, &body) && body == agx_interleave(16, 0) * 4);
  for (uint32_t i = 0; i < 8; ++i) CHECK(memcmp(&image[body + 4 * i], colour, 4) == 0);
  CHECK(image[body + 32] == 0);
  CHECK(agx_fast_clear_tile(plan, desc, 0, 0, 1, 0, ConstByteView(colour, 3), ByteView(image.data(), image.size())) == Status::Invalid);
  CHECK(agx_fast_clear_tile(plan, desc, 0, 0, 1, 0, ConstByteView(colour, 4), ByteView(image.data(), 100)) == Status::Invalid);
}

void test_sparse() {
  uint64_t folios = 0, bytes = 0;
  CHECK(agx_sparse_table_bytes(5ull << 20, 3, &folios, &bytes) && folios == 2 && bytes == 3 * 2 * 2048);
  CHECK(agx_sparse_table_bytes(4ull << 20, 1, &folios, &bytes) && folios == 1);
  CHECK(!agx_sparse_table_bytes(0, 1, &folios, &bytes));
  CHECK(agx_sparse_entry_index(2, 1, 300) == (1 * 2 + 1) * 512 + 44);
  uint32_t entry = 0;
  CHECK(agx_sparse_entry(0x12344000, true, &entry) && entry == (0x12344000u >> 14 | 1u << 30 | 1u << 31));
  CHECK(agx_sparse_entry(0, false, &entry) && entry == 0);
  CHECK(!agx_sparse_entry(0x12345000, true, &entry) && !agx_sparse_entry(1ull << 40, true, &entry));
}

void test_descriptors() {
  uint8_t d[24];
  // Null texture: twiddled R8 1x1 reading zero at the zero page.
  CHECK(agx_null_texture(0x1'0000'0000ull, ByteView(d, 24)) == Status::Ok);
  CHECK(bits(d, 0, 4) == 2 && bits(d, 4, 2) == 1 && bits(d, 6, 7) == 0 && bits(d, 16, 3) == 5 && bits(d, 25, 3) == 5);
  CHECK(bits(d, 28, 14) == 0 && bits(d, 66, 36) == 0x1'0000'0000ull >> 4);
  CHECK(agx_null_pbe(0x1'0000'4000ull, ByteView(d, 24)) == Status::Ok && bits(d, 64, 36) == 0x1'0000'4000ull >> 4 && bits(d, 16, 8) == 0);

  // A GPU-tiled 256 x 256 BGRA8 texture, all 9 levels, viewing levels 2..4 with the API swizzle (R, G, B, one).
  AgxImageDesc desc = rgba8(256, 256, 9, 4);
  AgxImagePlan plan;
  CHECK(agx_plan_image(desc, &plan) == Status::Ok);
  AgxView view;
  view.format = agx_format("B8G8R8A8_UNORM");
  view.dimension = cs::TextureDimension::k2DArray;
  view.first_level = 2;
  view.level_count = 3;
  view.first_layer = 1;
  view.layer_count = 3;
  view.swizzle[3] = kAgxSwizzleOne;
  CHECK(agx_texture_descriptor(desc, plan, 0x40'0000'0000ull, view, ByteView(d, 24)) == Status::Ok);
  CHECK(bits(d, 0, 4) == 3 && bits(d, 4, 2) == 2 && bits(d, 6, 7) == 0x28 && bits(d, 13, 3) == 0);
  CHECK(bits(d, 16, 3) == 2 && bits(d, 19, 3) == 1 && bits(d, 22, 3) == 0 && bits(d, 25, 3) == 4);   // B G R one
  CHECK(bits(d, 28, 14) == 255 && bits(d, 42, 14) == 255 && bits(d, 56, 4) == 2 && bits(d, 60, 4) == 4);
  CHECK(bits(d, 66, 36) == (0x40'0000'0000ull + plan.layer_stride) >> 4 && bits(d, 102, 1) == 1 && bits(d, 103, 1) == 0);
  CHECK(bits(d, 110, 14) == 2 && bits(d, 126, 1) == 1 && bits(d, 127, 1) == 0);   // depth = layers - 1; page-aligned layers
  // A linear 2D array: the stride in the depth bits, the extended words with the layer count and stride.
  AgxImageDesc linear = rgba8(64, 16, 1, 5);
  linear.layout = AgxLayout::Linear;
  CHECK(agx_plan_image(linear, &plan) == Status::Ok && plan.linear_stride == 256 && plan.layer_stride == 4096);
  AgxView lv;
  lv.format = agx_format("R8G8B8A8_UNORM");
  lv.dimension = cs::TextureDimension::k2DArray;
  lv.layer_count = 5;
  CHECK(agx_texture_descriptor(linear, plan, 0x10000, lv, ByteView(d, 24)) == Status::Ok);
  CHECK(bits(d, 4, 2) == 0 && bits(d, 110, 18) == (1u << 17 | (256 - 16) >> 4));   // extended (bit 127) on top of the stride
  CHECK(bits(d, 128, 11) == 4 && bits(d, 139, 27) == (4096 - 128) >> 7);
  // PBE of the same linear image: stride - 4 over bits 104..124.
  CHECK(agx_pbe_descriptor(linear, plan, 0x10000, lv, ByteView(d, 24)) == Status::Ok);
  CHECK(bits(d, 104, 21) == 252 && bits(d, 127, 1) == 1 && bits(d, 16, 8) == 0xe4);   // swizzles R G B A = 0 1 2 3
  // Compressed render target: extended with the metadata address for the view's first layer.
  AgxImageDesc rt = rgba8(256, 256, 1, 2);
  rt.renderable = true;
  rt.compressed = true;
  CHECK(agx_plan_image(rt, &plan) == Status::Ok);
  AgxView rv;
  rv.format = agx_format("B8G8R8A8_UNORM");
  rv.first_layer = 1;
  CHECK(agx_pbe_descriptor(rt, plan, 0x80000, rv, ByteView(d, 24)) == Status::Ok);
  CHECK(bits(d, 59, 1) == 1 && bits(d, 127, 1) == 1);
  CHECK(bits(d, 128, 64) == (0x80000 + plan.metadata_offset + plan.metadata_layer_stride) >> 4);
  CHECK(bits(d, 16, 2) == 2 && bits(d, 20, 2) == 0);   // BGRA: hardware channel 0 stores API blue
  CHECK(bits(d, 64, 36) == (0x80000 + plan.layer_stride) >> 4 && bits(d, 104, 4) == 0 && bits(d, 108, 14) == 0);
  // Multisampled PBE: the software words.
  AgxImageDesc ms = rgba8(64, 64);
  ms.samples = 4;
  CHECK(agx_plan_image(ms, &plan) == Status::Ok);
  AgxView mv;
  mv.format = agx_format("R8G8B8A8_UNORM");
  mv.dimension = cs::TextureDimension::k2DMultisampled;
  CHECK(agx_pbe_descriptor(ms, plan, 0x100000, mv, ByteView(d, 24)) == Status::Ok);
  CHECK(bits(d, 56, 1) == 1 && bits(d, 127, 1) == 0 && bits(d, 128, 15) == 64 && bits(d, 143, 2) == 2);
  CHECK(bits(d, 155, 4) == 5 && bits(d, 159, 4) == 5 && bits(d, 163, 27) == plan.layer_stride >> 7);   // 32 x 32 tiles
  // Refusals: wrong channel code for the view, levels past the image, a cube view without six layers, a misaligned address,
  // a non-renderable PBE, multisampled dimension on a single-sample image.
  AgxImageDesc img = rgba8(64, 64, 1, 6);
  CHECK(agx_plan_image(img, &plan) == Status::Ok);
  AgxView bad;
  bad.format = agx_format("R16_UNORM");
  CHECK(agx_texture_descriptor(img, plan, 0x1000, bad, ByteView(d, 24)) == Status::Invalid);
  bad.format = agx_format("R8G8B8A8_UNORM");
  bad.level_count = 2;
  CHECK(agx_texture_descriptor(img, plan, 0x1000, bad, ByteView(d, 24)) == Status::Invalid);
  bad.level_count = 1;
  bad.dimension = cs::TextureDimension::k2DMultisampled;
  CHECK(agx_texture_descriptor(img, plan, 0x1000, bad, ByteView(d, 24)) == Status::Invalid);
  bad.dimension = cs::TextureDimension::k2D;
  CHECK(agx_texture_descriptor(img, plan, 0x1008, bad, ByteView(d, 24)) == Status::Invalid);
  CHECK(agx_texture_descriptor(img, plan, 0x1000, bad, ByteView(d, 23)) == Status::Invalid);
  bad.swizzle[0] = 6;
  CHECK(agx_texture_descriptor(img, plan, 0x1000, bad, ByteView(d, 24)) == Status::Invalid);
  bad.swizzle[0] = 0;
  bad.format = agx_format("A8_UNORM");
  AgxImageDesc a8 = img;
  a8.channels = 0x00;
  AgxImagePlan a8plan;
  CHECK(agx_plan_image(a8, &a8plan) == Status::Ok && agx_pbe_descriptor(a8, a8plan, 0x1000, bad, ByteView(d, 24)) == Status::Invalid);
  // Buffer textures: 16384 wide, ceil(n / 16384) rows, stride field (16384 x 4 - 16) >> 4, software count.
  CHECK(agx_buffer_texture(*agx_format("R32_FLOAT"), 0x2000, 40000, ByteView(d, 24)) == Status::Ok);
  CHECK(bits(d, 28, 14) == 16383 && bits(d, 42, 14) == 2 && bits(d, 110, 18) == (16384 * 4 - 16) >> 4 && bits(d, 127, 1) == 0);
  CHECK(bits(d, 128, 32) == 40000 && bits(d, 4, 2) == 0);
  CHECK(agx_buffer_pbe(*agx_format("R32_FLOAT"), 0x2000, 40000, ByteView(d, 24)) == Status::Ok && bits(d, 104, 21) == 16384 * 4 - 4);
  CHECK(agx_buffer_texture(*agx_format("R32_FLOAT"), 0x2008, 1, ByteView(d, 24)) == Status::Invalid);
  CHECK(agx_buffer_texture(*agx_format("DXT1_RGB"), 0x2000, 1, ByteView(d, 24)) == Status::Invalid);
}

void test_samplers() {
  uint8_t s[8];
  CHECK(agx_txf_sampler(ByteView(s, 8)) == Status::Ok);
  // min LOD 0, max 0x380, aniso 1 (log2 0), nearest x2, mip nearest (1), clamp to border (3) on S, T, R, border 0.
  CHECK(bits(s, 0, 10) == 0 && bits(s, 10, 10) == 0x380 && bits(s, 20, 3) == 0 && bits(s, 23, 2) == 0 && bits(s, 25, 2) == 0);
  CHECK(bits(s, 27, 2) == 1 && bits(s, 29, 3) == 3 && bits(s, 32, 3) == 3 && bits(s, 35, 3) == 3 && bits(s, 55, 2) == 0);
  AgxSamplerDesc desc;
  desc.max_anisotropy = 16;
  desc.compare = true;
  desc.compare_func = cs::CompareFunc::kGreater;
  desc.border = cs::BorderColour::kCustom;
  desc.min_lod = agx_lod_raw(256 * 2 + 64);   // 2.25 -> 0x90
  CHECK(desc.min_lod == 0x90 && agx_lod_raw(-5) == 0 && agx_lod_raw(256 * 20) == 0x380);
  CHECK(agx_sampler(desc, ByteView(s, 8)) == Status::Ok);
  CHECK(bits(s, 0, 10) == 0x90 && bits(s, 20, 3) == 4 && bits(s, 39, 3) == 3 && bits(s, 42, 1) == 1 && bits(s, 55, 2) == 3);
  desc.max_anisotropy = 3;
  CHECK(agx_sampler(desc, ByteView(s, 8)) == Status::Invalid);
  desc.max_anisotropy = 1;
  desc.max_lod = 0x381;
  CHECK(agx_sampler(desc, ByteView(s, 8)) == Status::Invalid);

  // Border colours, in the stored channel order and widths.
  uint8_t b[16];
  auto word = [&](uint32_t i) { return static_cast<uint32_t>(bits(b, 32 * i, 32)); };
  const uint32_t colour[4] = {f32(1.0f), f32(0.5f), f32(0.0f), f32(0.25f)};
  CHECK(agx_border(*agx_format("R8G8B8A8_UNORM"), colour, ByteView(b, 16)) == Status::Ok);
  CHECK(word(0) == 255 && word(1) == 128 && word(2) == 0 && word(3) == 64);
  CHECK(agx_border(*agx_format("B8G8R8A8_UNORM"), colour, ByteView(b, 16)) == Status::Ok);
  CHECK(word(0) == 0 && word(1) == 128 && word(2) == 255 && word(3) == 64);   // position 0 holds blue
  CHECK(agx_border(*agx_format("R8G8B8A8_SRGB"), colour, ByteView(b, 16)) == Status::Ok);
  CHECK(word(0) == 4095 && word(1) == 2048 && word(3) == 64);                  // colour as 12-bit unorm, alpha 8-bit
  CHECK(agx_border(*agx_format("R5G6B5_UNORM"), colour, ByteView(b, 16)) == Status::Ok);
  CHECK(word(0) == 31 && word(1) == 32 && word(2) == 0 && word(3) == 0);
  const uint32_t negative[4] = {f32(-1.0f), f32(-2.0f), f32(0.5f), f32(1.0f)};
  CHECK(agx_border(*agx_format("R8G8B8A8_SNORM"), negative, ByteView(b, 16)) == Status::Ok);
  CHECK(word(0) == 0x81 && word(1) == 0x81 && word(2) == 64 && word(3) == 127);   // clamped to -1
  CHECK(agx_border(*agx_format("R16G16_FLOAT"), colour, ByteView(b, 16)) == Status::Ok);
  CHECK(word(0) == 0x3c00 && word(1) == 0x3800 && word(2) == 0);
  CHECK(agx_border(*agx_format("R32_FLOAT"), colour, ByteView(b, 16)) == Status::Ok && word(0) == f32(1.0f));
  const uint32_t ints[4] = {0x1ff, 3, 0xffffffff, 7};
  CHECK(agx_border(*agx_format("R8G8B8A8_UINT"), ints, ByteView(b, 16)) == Status::Ok);
  CHECK(word(0) == 0xff && word(1) == 3 && word(2) == 0xff && word(3) == 7);
  CHECK(agx_border(*agx_format("A8_UNORM"), colour, ByteView(b, 16)) == Status::Ok && word(0) == 64);   // position 0 holds alpha
  CHECK(agx_border(*agx_format("RGTC1_UNORM"), colour, ByteView(b, 16)) == Status::Ok && word(0) == 16383);   // BC4: 14-bit
  CHECK(agx_border(*agx_format("ASTC_4x4"), colour, ByteView(b, 16)) == Status::Invalid);   // no rule in the document
  CHECK(agx_border(*agx_format("R8G8B8A8_UNORM"), colour, ByteView(b, 15)) == Status::Invalid);
}

void test_tilebuffer() {
  AgxTilebufferLayout layout;
  const AgxFormatInfo* one[] = {agx_format("R8G8B8A8_UNORM")};
  CHECK(agx_tilebuffer_layout(ArrayView<const AgxFormatInfo* const>(one, 1), 1, &layout) == Status::Ok);
  CHECK(layout.bytes[0] == 4 && layout.offset[0] == 0 && layout.sample_size == 8 && layout.tile_width == 32 && layout.tile_height == 32);
  CHECK(layout.utile_width_px == 32 && layout.utile_height_px == 32 && layout.shared.layout == cs::SharedLayout::k32x32);
  CHECK(layout.shared.bytes_per_threadgroup == 8 * 1024 && layout.shared.sample_stride_in_8_bytes == 1);
  // Sorted by block size, largest first, stable: RGBA8 (block 1, 4 bytes), RGBA16F (block 2, 8 bytes), R32F (block 4, 4 bytes),
  // RGB10A2 (packed, block 4, 4 bytes) -> R32F at 0, RGB10A2 at 4, RGBA16F at 8, RGBA8 at 16; end 20 -> sample size 24.
  const AgxFormatInfo* mixed[] = {agx_format("R8G8B8A8_UNORM"), agx_format("R16G16B16A16_FLOAT"), agx_format("R32_FLOAT"),
                                  agx_format("R10G10B10A2_UNORM"), nullptr};
  CHECK(agx_tilebuffer_layout(ArrayView<const AgxFormatInfo* const>(mixed, 5), 1, &layout) == Status::Ok);
  CHECK(layout.offset[2] == 0 && layout.offset[3] == 4 && layout.offset[1] == 8 && layout.offset[0] == 16 && layout.sample_size == 24);
  CHECK(!layout.present[4] && layout.tile_width == 32 && layout.tile_height == 32);   // 24 x 1024 = 24576 fits 32767
  // 4x MSAA of the same: 24 x 4 x 1024 too big, x 512 too big (49152), -> 16 x 16.
  CHECK(agx_tilebuffer_layout(ArrayView<const AgxFormatInfo* const>(mixed, 5), 4, &layout) == Status::Ok);
  CHECK(layout.tile_width == 16 && layout.tile_height == 16 && layout.utile_width_px == 16 && layout.utile_height_px == 16);
  CHECK(layout.shared.layout == cs::SharedLayout::k16x16 && layout.shared.bytes_per_threadgroup == 24 * 4 * 256);
  // 2x: 24 x 2 x 512 = 24576 -> 32 x 16.
  CHECK(agx_tilebuffer_layout(ArrayView<const AgxFormatInfo* const>(mixed, 5), 2, &layout) == Status::Ok);
  CHECK(layout.tile_width == 32 && layout.tile_height == 16 && layout.utile_width_px == 32 && layout.utile_height_px == 16);
  // Spilling: eight RGBA32F targets (16 bytes each): four fit in 64 bytes, the rest spill.
  const AgxFormatInfo* rgba32 = agx_format("R32G32B32A32_FLOAT");
  const AgxFormatInfo* eight[8] = {rgba32, rgba32, rgba32, rgba32, rgba32, rgba32, rgba32, rgba32};
  CHECK(agx_tilebuffer_layout(ArrayView<const AgxFormatInfo* const>(eight, 8), 1, &layout) == Status::Ok);
  CHECK(!layout.spilled[3] && layout.spilled[4] && layout.spilled[7] && layout.sample_size == 64 && layout.tile_height == 16);
  // With 4x MSAA the budget (align(end, 8) x 256 x 4 <= 32767) allows 24 bytes: one RGBA32F, and a later smaller target still fits.
  const AgxFormatInfo* later[] = {rgba32, rgba32, agx_format("R8_UNORM")};
  CHECK(agx_tilebuffer_layout(ArrayView<const AgxFormatInfo* const>(later, 3), 4, &layout) == Status::Ok);
  CHECK(!layout.spilled[0] && layout.spilled[1] && !layout.spilled[2] && layout.offset[2] == 16 && layout.sample_size == 24);
  // Refusals and write masks.
  const AgxFormatInfo* not_renderable[] = {agx_format("A8_UNORM")};
  CHECK(agx_tilebuffer_layout(ArrayView<const AgxFormatInfo* const>(not_renderable, 1), 1, &layout) == Status::Invalid);
  CHECK(agx_tilebuffer_layout(ArrayView<const AgxFormatInfo* const>(one, 1), 3, &layout) == Status::Invalid);
  CHECK(!agx_render_format_masks(8) && !agx_render_format_masks(12) && !agx_render_format_masks(13) && agx_render_format_masks(4));
  // No targets with MSAA: the sample size is still 8.
  CHECK(agx_tilebuffer_layout(ArrayView<const AgxFormatInfo* const>(), 2, &layout) == Status::Ok && layout.sample_size == 8);
}

void test_zls() {
  AgxImageDesc depth = rgba8(256, 128, 1, 2);
  depth.channels = 0x21;   // Z32 float
  depth.depth_stencil = true;
  depth.renderable = true;
  depth.compressed = true;
  AgxImagePlan dplan;
  CHECK(agx_plan_image(depth, &dplan) == Status::Ok && dplan.page_aligned_layers);
  AgxImageDesc stencil = rgba8(256, 128, 1, 2);
  stencil.channels = 0x00;
  stencil.depth_stencil = true;
  stencil.renderable = true;
  stencil.layout = AgxLayout::Twiddled;
  AgxImagePlan splan;
  CHECK(agx_plan_image(stencil, &splan) == Status::Ok);
  AgxZlsInputs in;
  in.depth = {true, &depth, &dplan, 0x10'0000'0000ull, 0, 1, true, true};
  in.stencil = {true, &stencil, &splan, 0x20'0000'0000ull, 0, 1, false, true};
  in.depth_clear = f32(1.0f);
  in.stencil_clear = 0x80;
  AgxZlsSetup setup;
  CHECK(agx_zls_setup(in, &setup) == Status::Ok);
  uint8_t c[8];
  memcpy(c, &setup.zls_ctrl, 8);
  // Z: load (15), store (19), GPU tiling (0), compressed load/store (2, 6), format 32F (0); S: store (18), twiddled (3, 7), no load.
  CHECK(bits(c, 15, 1) == 1 && bits(c, 19, 1) == 1 && bits(c, 1, 1) == 0 && bits(c, 2, 1) == 1 && bits(c, 6, 1) == 1 && bits(c, 25, 2) == 0);
  CHECK(bits(c, 14, 1) == 0 && bits(c, 18, 1) == 1 && bits(c, 3, 1) == 1 && bits(c, 7, 1) == 1 && bits(c, 4, 1) == 0);
  memcpy(c, &setup.zls_ctrl_partial, 8);
  CHECK(bits(c, 14, 1) == 1 && bits(c, 15, 1) == 1);   // loads forced on
  CHECK(setup.depth.base == 0x10'0000'0000ull + dplan.layer_stride);
  CHECK(setup.depth.stride == (((dplan.layer_stride / 16384 - 1) << 14) | 1));
  CHECK(setup.depth.comp_base == 0x10'0000'0000ull + dplan.metadata_offset + dplan.metadata_layer_stride);
  CHECK(setup.depth.comp_stride == ((dplan.metadata_layer_stride / 128 - 1) << 14));
  CHECK(setup.stencil.comp_base == 0 && setup.stencil.stride == (((splan.layer_stride / 16384 - 1) << 14) | 1));
  CHECK(setup.isp_zls_pixels == (255u | 127u << 15) && setup.isp_bgobjdepth == f32(1.0f) && setup.isp_bgobjvals == 0x380);
  // Z16: format 2; its clear value is unorm16.
  AgxImageDesc z16 = rgba8(64, 64);
  z16.channels = 0x09;
  z16.depth_stencil = true;
  AgxImagePlan zplan;
  CHECK(agx_plan_image(z16, &zplan) == Status::Ok);
  AgxZlsInputs only;
  only.depth = {true, &z16, &zplan, 0x4000, 0, 0, false, true};
  only.depth_clear = 0xffff;
  CHECK(agx_zls_setup(only, &setup) == Status::Ok);
  memcpy(c, &setup.zls_ctrl, 8);
  CHECK(bits(c, 25, 2) == 2 && bits(c, 15, 1) == 0 && setup.depth.stride == 1);
  only.incomplete_area = true;
  CHECK(agx_zls_setup(only, &setup) == Status::Ok);
  memcpy(c, &setup.zls_ctrl, 8);
  CHECK(bits(c, 15, 1) == 1);   // an incomplete render area loads
  only.depth_clear = 0x10000;
  CHECK(agx_zls_setup(only, &setup) == Status::Invalid);
  only.depth_clear = 0;
  // Refusals: linear depth, a colour format, mismatched sizes, layered rendering into non-page-aligned layers.
  AgxImageDesc lin = z16;
  lin.layout = AgxLayout::Linear;
  AgxImagePlan lplan;
  CHECK(agx_plan_image(lin, &lplan) == Status::Ok);
  only.depth = {true, &lin, &lplan, 0x4000, 0, 0, false, true};
  CHECK(agx_zls_setup(only, &setup) == Status::Invalid);
  AgxImageDesc colour = rgba8(64, 64);
  AgxImagePlan cplan;
  CHECK(agx_plan_image(colour, &cplan) == Status::Ok);
  only.depth = {true, &colour, &cplan, 0x4000, 0, 0, false, true};
  CHECK(agx_zls_setup(only, &setup) == Status::Invalid);
  in.stencil.desc = &z16;
  in.stencil.plan = &zplan;
  CHECK(agx_zls_setup(in, &setup) == Status::Invalid);   // stencil must be S8
  AgxImageDesc flat = rgba8(64, 64, 1, 2);
  flat.channels = 0x09;
  flat.depth_stencil = true;
  AgxImagePlan fplan;
  CHECK(agx_plan_image(flat, &fplan) == Status::Ok && !fplan.page_aligned_layers);
  AgxZlsInputs layered;
  layered.layers = 2;
  layered.depth = {true, &flat, &fplan, 0x4000, 0, 0, false, true};
  CHECK(agx_zls_setup(layered, &setup) == Status::Invalid);
  layered.layers = 0;
  CHECK(agx_zls_setup(layered, &setup) == Status::Invalid);
}

}  // namespace

int main() {
  test_formats();
  test_linear();
  test_tiled();
  test_twiddled();
  test_compression();
  test_sparse();
  test_descriptors();
  test_samplers();
  test_tilebuffer();
  test_zls();
  if (g_failed != 0) {
    printf("AgxImageTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxImageTest: all passed\n");
  return 0;
}
