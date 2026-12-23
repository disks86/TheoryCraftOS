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

// Pixel formats, image layouts, textures and samplers of docs/Hardware/Arm/MaliBifrost.md sections 9 and 11 (MaliBifrostFormats,
// MaliBifrostImageLayout, MaliBifrostTexture): the pixel format word on v6 and v7 bit for bit, every graphics format's entry (its word decodes back to
// its index, the sizes agree with the graphics interface), the v7 orders and the AFBC split, format capabilities from TEXTURE_FEATURES(0), the vertex
// formats, the u-interleaved order (a bijection that matches the document's bit list), linear / u-interleaved / AFBC / CRC layouts with exact
// numbers, the row-stride alignment rules, the refusals; Texture descriptors and surface arrays in both architectures' orders (cubes, arrays,
// samples, 3D, AFBC flags), and Sampler descriptors with the fixed-point conversions.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostImageLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostTexture.hpp"

using namespace hardware;
using namespace hardware::mali_bifrost;
using graphics::Format;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t field(ConstByteView d, const desc::DescField& f) {
  uint64_t v = 0;
  if (!desc::unpack(d, f, &v)) return ~uint64_t{0};
  return v;
}
uint32_t float_bits(float f) {
  uint32_t u = 0;
  memcpy(&u, &f, 4);
  return u;
}

void test_format_words() {
  const FormatInfo* bgra = find_format(Format::B8G8R8A8Unorm);
  CHECK(bgra != nullptr);
  uint32_t word = 0;
  // v6: swizzle B, G, R, A (2 | 1 << 3 | 0 << 6 | 3 << 9), RGBA8 UNORM (187) at bit 12.
  CHECK(texture_format_word(6, *bgra, &word) && word == (0x60Au | 187u << 12));
  // v7: order BGRA (4).
  CHECK(texture_format_word(7, *bgra, &word) && word == (4u | 187u << 12));
  const FormatInfo* srgb = find_format(Format::R8G8B8A8Srgb);
  CHECK(texture_format_word(7, *srgb, &word) && word == (0u | 187u << 12 | 1u << 20));
  // R8: v6 R001 explicit, v7 RGB1 (missing channels read 0, alpha 1).
  const FormatInfo* r8 = find_format(Format::R8Unorm);
  CHECK(texture_format_word(6, *r8, &word) && word == ((0u | 4u << 3 | 4u << 6 | 5u << 9) | 163u << 12));
  CHECK(texture_format_word(7, *r8, &word) && word == (16u | 163u << 12));
  // A8: v6 R8 with 000R, v7 A8 UNORM with 000A.
  const FormatInfo* a8 = find_format(Format::A8Unorm);
  CHECK(texture_format_word(6, *a8, &word) && word == ((4u | 4u << 3 | 4u << 6 | 0u << 9) | 163u << 12));
  CHECK(texture_format_word(7, *a8, &word) && word == (229u | 26u << 12));
  // Depth: v6 R32F RRRR, v7 Z32 RGBA with the replication in the view.
  const FormatInfo* depth = find_format(Format::D32Float);
  CHECK(texture_format_word(6, *depth, &word) && word == (0u | 167u << 12));
  CHECK(texture_format_word(7, *depth, &word) && word == (0u | 76u << 12));
  CHECK(format_view_swizzle(7, *depth) == (Swizzle{0, 0, 0, 0}) && format_view_swizzle(6, *depth) == kSwizzleIdentity);
  CHECK(!texture_format_word(5, *bgra, &word));
  // CONSTANT 0000.
  CHECK(constant_zero_format_word(6) == (0x924u | 95u << 12) && constant_zero_format_word(7) == (231u | 95u << 12));
  // Every format: its word carries its index, and its pixel size agrees with the graphics interface.
  uint32_t found = 0;
  for (uint32_t f = 1; f < 256; ++f) {
    const FormatInfo* info = find_format(static_cast<Format>(f));
    if (!info) continue;
    ++found;
    CHECK(info->format == static_cast<Format>(f));
    for (uint32_t arch = 6; arch <= 7; ++arch) {
      uint32_t w = 0;
      CHECK(texture_format_word(arch, *info, &w));
      CHECK(((w >> 12) & 0xFF) == (arch == 6 ? info->index_v6 : info->index_v7));
      CHECK(((w >> 20) & 1) == (info->srgb ? 1u : 0u));
    }
    if (info->kind != FormatKind::Compressed) CHECK(info->block_bytes == graphics::bytes_per_pixel(info->format));
    else CHECK(info->block_width == 4 && info->block_height == 4 && (info->block_bytes == 8 || info->block_bytes == 16));
    CHECK(info->components >= 1 && info->components <= 4);
    if (info->blendable) CHECK(info->blend_pu_index != 0 && info->blend_au_index != 0 && tile_buffer_bytes_per_sample(*info) == 4);
  }
  CHECK(found == 65);   // every graphics format but Undefined
  CHECK(find_format(Format::Undefined) == nullptr);
  CHECK(tile_buffer_bytes_per_sample(*find_format(Format::R32G32B32Float)) == 16);
  CHECK(tile_buffer_bytes_per_sample(*find_format(Format::R16G16B16A16Float)) == 8);
  CHECK(tile_buffer_bytes_per_sample(*find_format(Format::R8Uint)) == 1);
  // Blend conversions: RGBA8 TB both ways; RGB565 PU / AU with RGB1 (the v7 fixed-function RGBA override is in the blend descriptor).
  CHECK(blend_memory_format(7, *bgra, false, &word) && word == (0u | 237u << 12));
  const FormatInfo* rgb565 = find_format(Format::B5G6R5Unorm);
  CHECK(blend_memory_format(7, *rgb565, false, &word) && word == (16u | 227u << 12));
  CHECK(blend_memory_format(7, *rgb565, true, &word) && word == (16u | 226u << 12));
  CHECK(blend_memory_format(6, *find_format(Format::B4G4R4A4Unorm), true, &word) && word == (0x688u | 232u << 12));
  // A raw format's conversion is its own word; compressed and depth have none.
  CHECK(blend_memory_format(7, *find_format(Format::R32Float), false, &word) && word == (16u | 167u << 12));
  CHECK(!blend_memory_format(7, *find_format(Format::Bc1Unorm), false, &word) && !blend_memory_format(7, *depth, false, &word));
}

void test_orders() {
  CHECK(*v7_component_order(Swizzle{0, 1, 2, 3}) == 0 && *v7_component_order(Swizzle{2, 1, 0, 5}) == 20);
  CHECK(!v7_component_order(Swizzle{3, 2, 1, 0}));   // ABGR as a swizzle: no order has that meaning here
  AfbcOrderSplit split;
  CHECK(v7_afbc_split(Swizzle{0, 1, 2, 3}, &split) && split.pre_order == 0 && split.post == kSwizzleIdentity);
  CHECK(v7_afbc_split(Swizzle{2, 1, 0, 3}, &split) && split.pre_order == 0 && split.post == (Swizzle{2, 1, 0, 3}));
  CHECK(v7_afbc_split(Swizzle{2, 1, 0, 5}, &split) && split.pre_order == 16 && split.post == (Swizzle{2, 1, 0, 5}));
  CHECK(!v7_afbc_split(Swizzle{0, 0, 1, 3}, &split));
  CHECK(v7_afbc_order_allowed(226) && !v7_afbc_order_allowed(4));
  uint32_t bits = 0;
  CHECK(swizzle_bits(Swizzle{5, 4, 3, 2}, &bits) && bits == (5u | 4u << 3 | 3u << 6 | 2u << 9));
  CHECK(!swizzle_bits(Swizzle{6, 0, 0, 0}, &bits));
  CHECK(compose(Swizzle{2, 1, 0, 3}, Swizzle{0, 4, 4, 5}) == (Swizzle{4, 4, 0, 5}));
}

void test_caps() {
  Properties p;
  CHECK((format_caps(p, Format::Bc1Unorm) & graphics::kFormatNative) == 0 && format_caps(p, Format::Bc1Unorm) == 0);
  p.raw.texture_features[0] = 1u << 7 | 1u << 16;   // BC1 and BC7
  CHECK((format_caps(p, Format::Bc1Srgb) & graphics::kFormatNative) != 0 && (format_caps(p, Format::Bc7Unorm) & graphics::kFormatSampled) != 0);
  CHECK(format_caps(p, Format::Bc3Unorm) == 0);
  const uint32_t rgba = format_caps(p, Format::R8G8B8A8Unorm);
  CHECK((rgba & graphics::kFormatBlendable) && (rgba & graphics::kFormatRenderTarget) && (rgba & graphics::kFormatFiltered) && (rgba & graphics::kFormatStorage));
  const uint32_t uint_caps = format_caps(p, Format::R32G32B32A32Uint);
  CHECK((uint_caps & graphics::kFormatRenderTarget) && !(uint_caps & graphics::kFormatBlendable) && !(uint_caps & graphics::kFormatFiltered));
  CHECK(!(format_caps(p, Format::R32G32B32Float) & graphics::kFormatRenderTarget));
  CHECK(!(format_caps(p, Format::D32Float) & graphics::kFormatStorage) && (format_caps(p, Format::D32Float) & graphics::kFormatRenderTarget));
  CHECK(format_caps(p, Format::Undefined) == 0);
}

void test_vertex_formats() {
  uint32_t word = 0;
  using VF = graphics::VertexFormat;
  CHECK(vertex_format_word(6, static_cast<uint8_t>(VF::Float3), &word) && word == ((0u | 1u << 3 | 2u << 6 | 5u << 9) | 183u << 12));
  CHECK(vertex_format_word(7, static_cast<uint8_t>(VF::Float3), &word) && word == (16u | 183u << 12));
  CHECK(vertex_format_word(7, static_cast<uint8_t>(VF::Float4), &word) && word == (0u | 191u << 12));
  CHECK(vertex_format_word(7, static_cast<uint8_t>(VF::Unorm8x4), &word) && word == (0u | 187u << 12));
  CHECK(vertex_format_word(7, static_cast<uint8_t>(VF::Sint16x2), &word) && word == (16u | 204u << 12));
  CHECK(vertex_format_word(7, static_cast<uint8_t>(VF::Half1), &word) && word == (16u | 199u << 12));
  CHECK(vertex_format_word(7, static_cast<uint8_t>(VF::Bgra8Unorm), &word) && word == (4u | 187u << 12));
  CHECK(vertex_format_word(7, static_cast<uint8_t>(VF::Bgrx8Unorm), &word) && word == (20u | 187u << 12));
  CHECK(vertex_format_word(6, static_cast<uint8_t>(VF::Rg11B10Float), &word) && word == ((0u | 1u << 3 | 2u << 6 | 5u << 9) | 89u << 12));
  CHECK(!vertex_format_word(7, 53, &word) && !vertex_format_word(8, 0, &word));
  for (uint32_t f = 0; f < graphics::kVertexFormatCount; ++f) {
    CHECK(vertex_format_byte_size(static_cast<uint8_t>(f)) == graphics::vertex_format_bytes(static_cast<VF>(f)));
    CHECK(vertex_format_word(6, static_cast<uint8_t>(f), &word) && vertex_format_word(7, static_cast<uint8_t>(f), &word));
  }
}

void test_uinterleaved() {
  // The document's bit list, from bit 7 down: y3, x3^y3, y2, x2^y2, y1, x1^y1, y0, x0^y0.
  CHECK(uinterleaved_index(1, 0) == 1 && uinterleaved_index(0, 1) == 3 && uinterleaved_index(1, 1) == 2 && uinterleaved_index(2, 0) == 4);
  CHECK(uinterleaved_index(15, 15) == 0xAA && uinterleaved_index(0, 15) == 0xFF && uinterleaved_index(15, 0) == 0x55);
  bool seen[256] = {};
  for (uint32_t y = 0; y < 16; ++y)
    for (uint32_t x = 0; x < 16; ++x) {
      const uint32_t i = uinterleaved_index(x, y);
      CHECK(i < 256 && !seen[i]);
      seen[i] = true;
    }
  // Pixel (17, 33) of a 4-byte image with a 2-tile... row stride: tile row 2, column 1.
  CHECK(uinterleaved_offset(17, 33, 8192, 4) == 2 * 8192 + 1 * 1024 + uinterleaved_index(1, 1) * 4);
}

void test_linear_layout() {
  const FormatInfo* rgba = find_format(Format::R8G8B8A8Unorm);
  ImageRequest r;
  r.format = rgba;
  r.width = 100, r.height = 50, r.levels = 3, r.layers = 2;
  ImageLayoutResult l;
  CHECK(compute_image_layout(r, &l) == LayoutError::None);
  // Level 0: 400 bytes -> 448 stride, 448 x 50 = 22400 (64-aligned).
  CHECK(l.levels[0].row_stride == 448 && l.levels[0].surface_stride == 22400 && l.levels[0].offset == 0 && l.levels[0].size == 22400);
  // Level 1: 50 x 25: 200 -> 256, 256 x 25 = 6400; level 2: 25 x 12: 100 -> 128, 1536.
  CHECK(l.levels[1].offset == 22400 && l.levels[1].row_stride == 256 && l.levels[1].size == 6400 && l.levels[1].width == 50 && l.levels[1].height == 25);
  CHECK(l.levels[2].offset == 28800 && l.levels[2].row_stride == 128 && l.levels[2].size == 1536);
  CHECK(l.array_stride == 30336 && l.size == ((2 * 30336 + 4095) & ~4095ull));
  // Multisampled: size = surface x samples.
  ImageRequest ms;
  ms.format = rgba, ms.width = 64, ms.height = 64, ms.samples = 4;
  CHECK(compute_image_layout(ms, &l) == LayoutError::None && l.levels[0].surface_stride == 16384 && l.levels[0].size == 65536);
  // 3D: slices halve per level.
  ImageRequest vol;
  vol.format = rgba, vol.width = 16, vol.height = 16, vol.depth = 8, vol.levels = 2;
  CHECK(compute_image_layout(vol, &l) == LayoutError::None && l.levels[0].size == 1024 * 8 && l.levels[1].depth == 4 && l.levels[1].size == 512 * 4);
  // Imported pitch: kept when aligned and long enough.
  ImageRequest imp;
  imp.format = rgba, imp.width = 100, imp.height = 2, imp.row_stride = 512;
  CHECK(compute_image_layout(imp, &l) == LayoutError::None && l.levels[0].row_stride == 512);
  imp.row_stride = 400 + 16;   // v7 needs 64
  CHECK(compute_image_layout(imp, &l) == LayoutError::BadRowStride);
  imp.arch = 6;   // v6: one channel (1 byte) for RGBA8
  CHECK(compute_image_layout(imp, &l) == LayoutError::None && l.levels[0].row_stride == 416);
  imp.row_stride = 396;   // shorter than a row
  CHECK(compute_image_layout(imp, &l) == LayoutError::BadRowStride);
  imp.row_stride = 512, imp.levels = 2;
  CHECK(compute_image_layout(imp, &l) == LayoutError::BadRowStride);
  // Compressed: 4 x 4 blocks of 8 bytes.
  ImageRequest bc;
  bc.format = find_format(Format::Bc1Unorm), bc.width = 30, bc.height = 30;
  CHECK(compute_image_layout(bc, &l) == LayoutError::None && l.levels[0].row_stride == 64 && l.levels[0].surface_stride == 64 * 8);
  // Refusals.
  ImageRequest bad = r;
  bad.levels = 8;   // 100 x 50 has 7 levels
  CHECK(compute_image_layout(bad, &l) == LayoutError::BadExtent);
  bad = r, bad.width = 0;
  CHECK(compute_image_layout(bad, &l) == LayoutError::BadExtent);
  bad = r, bad.width = 70000;
  CHECK(compute_image_layout(bad, &l) == LayoutError::BadExtent);
  bad = r, bad.samples = 3;
  CHECK(compute_image_layout(bad, &l) == LayoutError::BadExtent);
  bad = r, bad.format = nullptr;
  CHECK(compute_image_layout(bad, &l) == LayoutError::BadFormat);
  bad = r, bad.arch = 5;
  CHECK(compute_image_layout(bad, &l) == LayoutError::BadFormat);
  // Large but legal: 65536 x 65536 RGBA32F x 256 layers stays below 2^48.
  ImageRequest big;
  big.format = find_format(Format::R32G32B32A32Float), big.width = 65536, big.height = 65536, big.layers = 256;
  CHECK(compute_image_layout(big, &l) == LayoutError::None && l.size == uint64_t{65536} * 65536 * 16 * 256);
  big.layers = 65536;
  CHECK(compute_image_layout(big, &l) == LayoutError::TooLarge);
}

void test_row_alignment() {
  CHECK(row_stride_alignment(7, *find_format(Format::R8Unorm)) == 64);
  CHECK(row_stride_alignment(6, *find_format(Format::R8G8B8A8Unorm)) == 1);
  CHECK(row_stride_alignment(6, *find_format(Format::R32G32B32A32Float)) == 4);
  CHECK(row_stride_alignment(6, *find_format(Format::R32G32B32Float)) == 4);
  CHECK(row_stride_alignment(6, *find_format(Format::R16G16B16A16Float)) == 2);
  CHECK(row_stride_alignment(6, *find_format(Format::B5G6R5Unorm)) == 2);
  CHECK(row_stride_alignment(6, *find_format(Format::R10G10B10A2Unorm)) == 4);
  CHECK(row_stride_alignment(6, *find_format(Format::R11G11B10Float)) == 4);
  CHECK(row_stride_alignment(6, *find_format(Format::Bc1Unorm)) == 8 && row_stride_alignment(6, *find_format(Format::Bc7Unorm)) == 16);
}

void test_tiled_layouts() {
  const FormatInfo* rgba = find_format(Format::R8G8B8A8Unorm);
  ImageRequest r;
  r.format = rgba, r.width = 100, r.height = 50, r.layout = ImageLayout::UInterleaved;
  ImageLayoutResult l;
  CHECK(compute_image_layout(r, &l) == LayoutError::None);
  // 7 x 4 tiles of 1024 bytes.
  CHECK(l.levels[0].row_stride == 7 * 1024 && l.levels[0].surface_stride == 7 * 1024 * 4);
  // AFBC, 1920 x 1080 RGBA8 16 x 16: 120 x 68 superblocks.
  ImageRequest a;
  a.format = rgba, a.width = 1920, a.height = 1080, a.layout = ImageLayout::Afbc;
  CHECK(compute_image_layout(a, &l) == LayoutError::None);
  CHECK(l.levels[0].afbc_superblocks_x == 120 && l.levels[0].afbc_superblocks_y == 68 && l.levels[0].afbc_header_bytes == 130560);
  CHECK(l.levels[0].afbc_body_offset == 130560 && l.levels[0].afbc_slot_bytes == 1024 && l.levels[0].row_stride == 1920);
  CHECK(l.levels[0].surface_stride == 130560 + 8160ull * 1024);
  // Wide blocks: 32 x 8 -> 60 x 135 superblocks; header 129600 -> body at 129664.
  a.afbc.wide = true;
  CHECK(compute_image_layout(a, &l) == LayoutError::None && l.levels[0].afbc_superblocks_x == 60 && l.levels[0].afbc_superblocks_y == 135 &&
        l.levels[0].afbc_body_offset == 129664);
  // Tiled headers (v7): 8 x 8 superblock tiles, 4096 alignment, row stride a row of tiles.
  a.afbc.wide = false, a.afbc.tiled_headers = true;
  CHECK(compute_image_layout(a, &l) == LayoutError::None && l.levels[0].afbc_superblocks_x == 120 && l.levels[0].afbc_superblocks_y == 72 &&
        l.levels[0].row_stride == 120 * 16 * 8 && l.levels[0].afbc_body_offset == ((120ull * 72 * 16 + 4095) & ~4095ull));
  a.arch = 6;
  CHECK(compute_image_layout(a, &l) == LayoutError::BadFormat);
  // A 64-bit format's tiles are 4 x 4 superblocks; but RGBA16F has no AFBC on Bifrost.
  ImageRequest f16 = a;
  f16.arch = 7, f16.format = find_format(Format::R16G16B16A16Float);
  CHECK(compute_image_layout(f16, &l) == LayoutError::BadFormat);
  // AFBC refusals: L/A formats, MSAA, YTR on a two-channel format, an imported pitch.
  ImageRequest ar;
  ar.format = find_format(Format::A8Unorm), ar.width = 64, ar.height = 64, ar.layout = ImageLayout::Afbc;
  CHECK(compute_image_layout(ar, &l) == LayoutError::BadFormat);
  ar.format = rgba, ar.samples = 4;
  CHECK(compute_image_layout(ar, &l) == LayoutError::Unsupported);
  ar.samples = 1, ar.format = find_format(Format::R8G8Unorm), ar.afbc.ytr = true;
  CHECK(compute_image_layout(ar, &l) == LayoutError::BadFormat);
  ar.format = rgba, ar.afbc.ytr = false, ar.row_stride = 4096;
  CHECK(compute_image_layout(ar, &l) == LayoutError::BadRowStride);
  // AFBC mip levels are 128-byte aligned.
  ImageRequest mip;
  mip.format = rgba, mip.width = 40, mip.height = 40, mip.levels = 2, mip.layout = ImageLayout::Afbc;
  CHECK(compute_image_layout(mip, &l) == LayoutError::None && l.levels[1].offset % 128 == 0 && l.levels[1].offset >= l.levels[0].size);
  // CRC after level 0: 64-aligned, a 64-byte header, then 2 x ceil(w/32) x 8 bytes per row.
  ImageRequest c;
  c.format = rgba, c.width = 100, c.height = 50, c.crc = true, c.levels = 2;
  CHECK(compute_image_layout(c, &l) == LayoutError::None);
  CHECK(l.crc.present && l.crc.header_offset == 22400 && l.crc.offset == 22464 && l.crc.tiles_x == 8 && l.crc.tiles_y == 4 && l.crc.row_stride == 64 &&
        l.crc.size == 256);
  CHECK(l.levels[1].offset == 22464 + 256);
  c.layers = 2;
  CHECK(compute_image_layout(c, &l) == LayoutError::Unsupported);
  CrcLayout big = crc_layout(1920, 1080);
  CHECK(big.tiles_x == 120 && big.tiles_y == 68 && big.row_stride == 960 && big.size == 960 * 68);
}

void test_textures() {
  const FormatInfo* rgba = find_format(Format::B8G8R8A8Unorm);
  ImageRequest r;
  r.format = rgba, r.width = 64, r.height = 32, r.levels = 2, r.layers = 12, r.layout = ImageLayout::UInterleaved;
  ImageLayoutResult layout;
  CHECK(compute_image_layout(r, &layout) == LayoutError::None);
  uint8_t descriptor[32];
  uint8_t surfaces[12 * 2 * 16];
  TextureRequest t;
  t.arch = 7, t.format = rgba, t.layout = &layout, t.kind = ImageLayout::UInterleaved, t.base_va = 0x100000;
  t.dimension = desc::common::texture_dimension::kCube, t.level_count = 2, t.layer_count = 12, t.swizzle = Swizzle{0, 1, 2, 5};
  CHECK(texture_surface_count(t) == 24);
  CHECK(write_texture(ByteView(descriptor, 32), ByteView(surfaces, sizeof(surfaces)), 0x200000, t) == TextureError::None);
  ConstByteView d(descriptor, 32);
  namespace tx = desc::common::texture;
  CHECK(field(d, tx::kType) == 2 && field(d, tx::kDimension) == 0 && field(d, tx::kFormat) == (4u | 187u << 12) && field(d, tx::kWidth) == 64 &&
        field(d, tx::kHeight) == 32 && field(d, tx::kTexelOrdering) == 1 && field(d, tx::kLevels) == 2 && field(d, tx::kArraySize) == 12 &&
        field(d, tx::kMaximumLOD) == 256 && field(d, tx::kSurfaces) == 0x200000 && field(d, tx::kSampleCount) == 1 && field(d, tx::kDepth) == 1);
  CHECK(field(d, tx::kSwizzle) == (0u | 1u << 3 | 2u << 6 | 5u << 9));
  namespace sw = desc::common::surface_with_stride;
  auto entry_ptr = [&](uint32_t i) { return field(ConstByteView(surfaces + i * 16, 16), sw::kPointer); };
  // v7: layer-major, then levels.
  CHECK(entry_ptr(0) == 0x100000 && entry_ptr(1) == 0x100000 + layout.levels[1].offset && entry_ptr(2) == 0x100000 + layout.array_stride);
  CHECK(field(ConstByteView(surfaces, 16), sw::kRowStride) == layout.levels[0].row_stride &&
        field(ConstByteView(surfaces, 16), sw::kSurfaceStride) == layout.levels[0].surface_stride);
  // v6: per cube, per level, per face: array size 2 cubes.
  t.arch = 6;
  CHECK(write_texture(ByteView(descriptor, 32), ByteView(surfaces, sizeof(surfaces)), 0x200000, t) == TextureError::None);
  CHECK(field(d, tx::kArraySize) == 2 && field(d, tx::kFormat) == (0x60Au | 187u << 12));
  CHECK(entry_ptr(0) == 0x100000 && entry_ptr(1) == 0x100000 + layout.array_stride && entry_ptr(5) == 0x100000 + 5 * layout.array_stride &&
        entry_ptr(6) == 0x100000 + layout.levels[1].offset && entry_ptr(12) == 0x100000 + 6 * layout.array_stride);
  // A view of the second level of layers 6..11 only.
  t.arch = 7, t.first_level = 1, t.level_count = 1, t.first_layer = 6, t.layer_count = 6;
  CHECK(write_texture(ByteView(descriptor, 32), ByteView(surfaces, sizeof(surfaces)), 0x200000, t) == TextureError::None);
  CHECK(field(d, tx::kWidth) == 32 && field(d, tx::kHeight) == 16 && field(d, tx::kMaximumLOD) == 0 &&
        entry_ptr(0) == 0x100000 + layout.levels[1].offset + 6 * layout.array_stride);
  // Refusals: not a whole cube, a level outside, misalignment, short views.
  TextureRequest bad = t;
  bad.first_layer = 3;
  CHECK(write_texture(ByteView(descriptor, 32), ByteView(surfaces, sizeof(surfaces)), 0x200000, bad) == TextureError::BadRequest);
  bad = t, bad.first_level = 2;
  CHECK(write_texture(ByteView(descriptor, 32), ByteView(surfaces, sizeof(surfaces)), 0x200000, bad) == TextureError::BadRequest);
  bad = t, bad.first_layer = 12;
  CHECK(write_texture(ByteView(descriptor, 32), ByteView(surfaces, sizeof(surfaces)), 0x200000, bad) == TextureError::BadRequest);
  bad = t, bad.base_va = 0x100010;
  CHECK(write_texture(ByteView(descriptor, 32), ByteView(surfaces, sizeof(surfaces)), 0x200000, bad) == TextureError::NotAligned);
  CHECK(write_texture(ByteView(descriptor, 32), ByteView(surfaces, sizeof(surfaces)), 0x200008, t) == TextureError::NotAligned);
  CHECK(write_texture(ByteView(descriptor, 31), ByteView(surfaces, sizeof(surfaces)), 0x200000, t) == TextureError::ShortOutput);
  CHECK(write_texture(ByteView(descriptor, 32), ByteView(surfaces, 16 * 5), 0x200000, t) == TextureError::ShortOutput);
  // Multisampled 2D array on v7: layer, then sample.
  ImageRequest ms;
  ms.format = rgba, ms.width = 16, ms.height = 16, ms.samples = 4, ms.layers = 2;
  CHECK(compute_image_layout(ms, &layout) == LayoutError::None);
  TextureRequest mt;
  mt.arch = 7, mt.format = rgba, mt.layout = &layout, mt.base_va = 0x40000, mt.layer_count = 2, mt.samples = 4;
  CHECK(write_texture(ByteView(descriptor, 32), ByteView(surfaces, sizeof(surfaces)), 0x80000, mt) == TextureError::None);
  CHECK(field(d, tx::kSampleCount) == 4 && field(d, tx::kTexelOrdering) == 2 && entry_ptr(1) == 0x40000 + layout.levels[0].surface_stride &&
        entry_ptr(4) == 0x40000 + layout.array_stride);
  // v6: level, face, sample: one level, so sample order inside each layer as well.
  mt.arch = 6;
  CHECK(write_texture(ByteView(descriptor, 32), ByteView(surfaces, sizeof(surfaces)), 0x80000, mt) == TextureError::None &&
        entry_ptr(1) == 0x40000 + layout.levels[0].surface_stride && entry_ptr(4) == 0x40000 + layout.array_stride);
  // 3D: one entry per level, depth in the descriptor.
  ImageRequest vol;
  vol.format = rgba, vol.width = 8, vol.height = 8, vol.depth = 4, vol.levels = 2;
  CHECK(compute_image_layout(vol, &layout) == LayoutError::None);
  TextureRequest vt;
  vt.arch = 7, vt.format = rgba, vt.layout = &layout, vt.base_va = 0x40000, vt.dimension = desc::common::texture_dimension::k3D, vt.level_count = 2;
  CHECK(texture_surface_count(vt) == 2);
  CHECK(write_texture(ByteView(descriptor, 32), ByteView(surfaces, sizeof(surfaces)), 0x80000, vt) == TextureError::None && field(d, tx::kDepth) == 4 &&
        field(d, tx::kDimension) == 3 && entry_ptr(1) == 0x40000 + layout.levels[1].offset);
  // AFBC v7: BGRA stored as RGBA with the post swizzle; flags in the pointer.
  ImageRequest af;
  af.format = rgba, af.width = 64, af.height = 64, af.layout = ImageLayout::Afbc;
  CHECK(compute_image_layout(af, &layout) == LayoutError::None);
  TextureRequest at;
  at.arch = 7, at.format = rgba, at.layout = &layout, at.kind = ImageLayout::Afbc, at.base_va = 0x40000;
  CHECK(write_texture(ByteView(descriptor, 32), ByteView(surfaces, sizeof(surfaces)), 0x80000, at) == TextureError::None);
  CHECK(field(d, tx::kFormat) == (0u | 187u << 12) && field(d, tx::kSwizzle) == (2u | 1u << 3 | 0u << 6 | 3u << 9) && field(d, tx::kTexelOrdering) == 12);
  CHECK(entry_ptr(0) == (0x40000u | 16u | 32u) && field(ConstByteView(surfaces, 16), sw::kRowStride) == layout.levels[0].row_stride &&
        field(ConstByteView(surfaces, 16), sw::kSurfaceStride) == layout.levels[0].surface_stride);
  CHECK(afbc_surface_flags(6, AfbcMode{true, false, true, true}, 2) == (16u | 4u | 2u | 1u));
  CHECK(afbc_surface_flags(7, AfbcMode{false, true, false, false}, 3) == (16u | 8u));
  // A depth texture on v7 replicates through the view swizzle.
  const FormatInfo* depth = find_format(Format::D32Float);
  ImageRequest dr;
  dr.format = depth, dr.width = 16, dr.height = 16;
  CHECK(compute_image_layout(dr, &layout) == LayoutError::None);
  TextureRequest dt;
  dt.arch = 7, dt.format = depth, dt.layout = &layout, dt.base_va = 0x40000;
  CHECK(write_texture(ByteView(descriptor, 32), ByteView(surfaces, sizeof(surfaces)), 0x80000, dt) == TextureError::None && field(d, tx::kSwizzle) == 0);
}

void test_samplers() {
  CHECK(ulod_from_float_bits(float_bits(0.0f)) == 0 && ulod_from_float_bits(float_bits(1.5f)) == 384 && ulod_from_float_bits(float_bits(1000.0f)) == 8191);
  CHECK(ulod_from_float_bits(float_bits(-2.0f)) == 0 && ulod_from_float_bits(0x7FC00000u) == 0 && ulod_from_float_bits(0x7F800000u) == 8191);
  CHECK(ulod_from_float_bits(float_bits(0.001f)) == 0 && ulod_from_float_bits(float_bits(31.99f)) == 8189);
  CHECK(slod_from_float_bits(float_bits(-1.0f)) == 0xFF00 && slod_from_float_bits(float_bits(2.25f)) == 576 &&
        slod_from_float_bits(float_bits(-500.0f)) == 0x8000 && slod_from_float_bits(float_bits(500.0f)) == 0x7FFF);
  for (float f = -130.0f; f < 130.0f; f += 0.37f) {
    const int32_t expect_s = static_cast<int32_t>(f * 256.0f);
    const int32_t clamped = expect_s < -32768 ? -32768 : expect_s > 32767 ? 32767 : expect_s;
    CHECK(slod_from_float_bits(float_bits(f)) == (static_cast<uint32_t>(clamped) & 0xFFFF));
    const int32_t expect_u = f <= 0 ? 0 : static_cast<int32_t>(f * 256.0f) > 8191 ? 8191 : static_cast<int32_t>(f * 256.0f);
    CHECK(ulod_from_float_bits(float_bits(f)) == static_cast<uint32_t>(expect_u));
  }
  CHECK(sampler_compare_function(true, 1) == 4 && sampler_compare_function(true, 3) == 6 && sampler_compare_function(true, 2) == 2 &&
        sampler_compare_function(true, 6) == 3 && sampler_compare_function(false, 1) == 0 && sampler_compare_function(true, 7) == 7);
  uint8_t s[32];
  SamplerState st;
  st.min_linear = true, st.mag_linear = true, st.mip = SamplerMip::Linear, st.wrap_s = SamplerWrap::ClampToBorder, st.wrap_t = SamplerWrap::MirrorRepeat;
  st.wrap_r = SamplerWrap::MirrorOnce, st.compare = true, st.compare_op = 1, st.lod_bias_bits = float_bits(-0.5f), st.min_lod_bits = float_bits(1.0f);
  st.max_lod_bits = float_bits(4.0f), st.max_anisotropy = 8, st.border[3] = float_bits(1.0f);
  CHECK(write_sampler(ByteView(s, 32), st, true));
  ConstByteView d(s, 32);
  namespace sm = desc::common::sampler;
  CHECK(field(d, sm::kType) == 1 && field(d, sm::kWrapModeS) == 11 && field(d, sm::kWrapModeT) == 12 && field(d, sm::kWrapModeR) == 13);
  CHECK(field(d, sm::kRoundToNearestEven) == 1 && field(d, sm::kMinifyNearest) == 0 && field(d, sm::kMagnifyNearest) == 0 && field(d, sm::kMipmapMode) == 3);
  CHECK(field(d, sm::kMinimumLOD) == 256 && field(d, sm::kMaximumLOD) == 1024 && field(d, sm::kLODBias) == 0xFF80 && field(d, sm::kCompareFunction) == 4);
  CHECK(field(d, sm::kMaximumAnisotropy) == 8 && field(d, sm::kLODAlgorithm) == 3 && field(d, sm::kBorderColorA) == float_bits(1.0f));
  CHECK(field(d, sm::kSeamlessCubeMap) == 1 && field(d, sm::kNormalizedCoordinates) == 1 && field(d, sm::kClampIntegerArrayIndices) == 1);
  // Nearest: round-to-nearest-even cleared; mip None.
  SamplerState nearest;
  CHECK(write_sampler(ByteView(s, 32), nearest, false) && field(d, sm::kRoundToNearestEven) == 0 && field(d, sm::kMinifyNearest) == 1 &&
        field(d, sm::kMipmapMode) == 1 && field(d, sm::kLODAlgorithm) == 0 && field(d, sm::kMaximumAnisotropy) == 1 && field(d, sm::kWrapModeS) == 8);
  // Refusals.
  SamplerState aniso;
  aniso.max_anisotropy = 4;
  CHECK(!write_sampler(ByteView(s, 32), aniso, false));
  aniso.max_anisotropy = 17;
  CHECK(!write_sampler(ByteView(s, 32), aniso, true));
  aniso.max_anisotropy = 0;
  CHECK(!write_sampler(ByteView(s, 32), aniso, true));
  CHECK(!write_sampler(ByteView(s, 31), nearest, true));
  // ASTC pointer tags.
  CHECK(*astc_2d_surface_tag(4, 4) == 0 && *astc_2d_surface_tag(8, 5) == (1u << 3 | 4u) && *astc_2d_surface_tag(12, 10) == (6u << 3 | 7u));
  CHECK(!astc_2d_surface_tag(7, 4) && !astc_2d_surface_tag(4, 3));
  CHECK(*astc_3d_surface_tag(3, 4, 5) == (1u << 4 | 0u << 2 | 3u) && *astc_3d_surface_tag(6, 6, 6) == (2u << 4 | 2u << 2 | 2u) && !astc_3d_surface_tag(8, 4, 4));
  uint32_t colour[4] = {1, 2, 3, 4}, out[4] = {};
  preswizzle_border(Swizzle{2, 1, 0, 3}, colour, out);
  CHECK(out[0] == 3 && out[1] == 2 && out[2] == 1 && out[3] == 4);
}

// Every truncation of the output views is refused without writing past them (ASan watches the heap copies).
void test_truncation() {
  const FormatInfo* rgba = find_format(Format::R8G8B8A8Unorm);
  ImageRequest r;
  r.format = rgba, r.width = 32, r.height = 32, r.layers = 2;
  ImageLayoutResult layout;
  CHECK(compute_image_layout(r, &layout) == LayoutError::None);
  TextureRequest t;
  t.arch = 7, t.format = rgba, t.layout = &layout, t.base_va = 0x1000, t.dimension = desc::common::texture_dimension::k2D, t.layer_count = 2;
  for (uint32_t n = 0; n < 32; ++n) {
    std::vector<uint8_t> descriptor(n);
    uint8_t surfaces[32];
    CHECK(write_texture(ByteView(descriptor.data(), n), ByteView(surfaces, 32), 0x2000, t) == TextureError::ShortOutput);
  }
  for (uint32_t n = 0; n < 32; ++n) {
    uint8_t descriptor[32];
    std::vector<uint8_t> surfaces(n);
    CHECK(write_texture(ByteView(descriptor, 32), ByteView(surfaces.data(), n), 0x2000, t) == TextureError::ShortOutput);
  }
}

}  // namespace

int main() {
  test_format_words();
  test_orders();
  test_caps();
  test_vertex_formats();
  test_uinterleaved();
  test_linear_layout();
  test_row_alignment();
  test_tiled_layouts();
  test_textures();
  test_samplers();
  test_truncation();
  if (g_failed) {
    printf("MaliBifrostFormatsTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("MaliBifrostFormatsTest: all passed\n");
  return 0;
}
