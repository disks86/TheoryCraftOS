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

// Surface formats (the generated Formats companion table), surface layout (Gen9Skylake.md 11.2) and auxiliary surfaces (11.3). Every
// expected layout, offset, rectangle and encoding was worked out by hand from the document; the tile shapes and the alignment table
// are typed from the document's text, not taken from the generated tables the code uses.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklAux.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacket.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::IntelMemCommands;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

namespace {

ElementLayout el(uint32_t bits, uint32_t bw = 1, uint32_t bh = 1) { return ElementLayout{bits, bw, bh}; }

SurfaceDesc colour(uint32_t w, uint32_t h, uint32_t bits, Tiling t = Tiling::Y, uint32_t levels = 1) {
  SurfaceDesc d;
  d.width = w, d.height = h, d.element = el(bits), d.tiling = t, d.levels = levels;
  return d;
}

void test_formats() {
  CHECK(format::kFormatCount == 241);
  for (uint32_t i = 0; i < format::kFormatCount; ++i) {
    const format::FormatInfo& f = format::kFormats[i];
    if (i) CHECK(format::kFormats[i - 1].value < f.value);
    CHECK(find_format(f.value) == &f);
    CHECK(f.bpb > 0 && f.bpb <= 256 && f.block_width >= 1 && f.block_height >= 1);
  }
  CHECK(find_format(0x7FF) == nullptr && find_format(0x009) == nullptr && find_format(0xFFFFFFFFu) == nullptr);
  const format::FormatInfo* rgba = find_format(format::kR8g8b8a8Unorm);
  CHECK(rgba && format::kR8g8b8a8Unorm == 0x0c7 && rgba->bpb == 32 && strcmp(rgba->name, "R8G8B8A8_UNORM") == 0);
  CHECK(rgba && rgba->channels[format::kR].type == format::ChannelType::Unorm && rgba->channels[format::kA].bits == 8 &&
        rgba->channels[format::kL].type == format::ChannelType::None);
  CHECK(rgba && (rgba->caps & (format::kSample | format::kRenderTarget | format::kCcsE)) == (format::kSample | format::kRenderTarget | format::kCcsE));
  CHECK(rgba && (rgba->caps & format::kShadow) == 0 && !format_is_compressed(*rgba) && !format_is_integer(*rgba));
  const format::FormatInfo* bc1 = find_format(0x186);
  CHECK(bc1 && format_is_compressed(*bc1) && bc1->block_width == 4 && bc1->block_height == 4 && format_bytes_per_block(*bc1) == 8);
  const format::FormatInfo* r1 = find_format(0x181);
  CHECK(r1 && format_bytes_per_block(*r1) == 0);
  const format::FormatInfo* sint = find_format(0x001);
  CHECK(sint && format_is_integer(*sint));
  const format::FormatInfo* r32f = find_format(0x0d8);
  CHECK(r32f && (r32f->caps & format::kShadow) != 0 && !format_is_integer(*r32f));
  const format::FormatInfo* x24 = find_format(0x088);   // R32_FLOAT_X8X24_TYPELESS
  CHECK(x24 && x24->channels[format::kG].type == format::ChannelType::Void && !format_is_integer(*x24));
  const format::FormatInfo* srgb = find_format(format::kB8g8r8a8UnormSrgb);
  CHECK(srgb && format_is_srgb(*srgb));
  const format::FormatInfo* yuv = find_format(0x182);
  CHECK(yuv && format_is_yuv(*yuv) && yuv->bpb == 16);
  // ASTC: the 5x5 pair is not exposed, the others keep their capabilities on every part.
  const format::FormatInfo* a55 = find_format(0x209);
  const format::FormatInfo* a55f = find_format(0x249);
  const format::FormatInfo* a44 = find_format(0x200);
  CHECK(a55 && a55f && a44 && format_is_astc(*a55) && format_caps(*a55, false) == 0 && format_caps(*a55f, true) == 0);
  CHECK(a44 && format_caps(*a44, false) == a44->caps && (a44->caps & format::kSample) != 0 && a44->block_width == 4);
  CHECK(rgba && format_caps(*rgba, true) == rgba->caps);
  const ElementLayout e = element_of(*bc1);
  CHECK(e.bits == 64 && e.block_width == 4 && e.block_height == 4);
}

void test_tile_shapes() {
  // 11.2's shapes in elements (width x height), single-sampled.
  const uint32_t bpe[5] = {1, 2, 4, 8, 16};
  const uint32_t ys[5][2] = {{256, 256}, {256, 128}, {128, 128}, {128, 64}, {64, 64}};
  const uint32_t yf[5][2] = {{64, 64}, {64, 32}, {32, 32}, {32, 16}, {16, 16}};
  for (uint32_t i = 0; i < 5; ++i) {
    TileShape t;
    CHECK(tile_shape(Tiling::Ys, bpe[i], 1, &t) && t.width_elements == ys[i][0] && t.height == ys[i][1] && t.width_bytes * t.height == 65536);
    CHECK(tile_shape(Tiling::Yf, bpe[i], 1, &t) && t.width_elements == yf[i][0] && t.height == yf[i][1] && t.width_bytes * t.height == 4096);
    // Yf ignores the sample count; Ys divides by 2x1, 2x2, 4x2, 4x4.
    CHECK(tile_shape(Tiling::Yf, bpe[i], 8, &t) && t.width_elements == yf[i][0] && t.height == yf[i][1]);
    const uint32_t div[4][3] = {{2, 2, 1}, {4, 2, 2}, {8, 4, 2}, {16, 4, 4}};
    for (const auto& dv : div) {
      CHECK(tile_shape(Tiling::Ys, bpe[i], dv[0], &t) && t.width_elements == ys[i][0] / dv[1] && t.height == ys[i][1] / dv[2]);
      CHECK(t.width_bytes * t.height * dv[0] == 65536);
    }
  }
  TileShape t;
  CHECK(tile_shape(Tiling::X, 4, 1, &t) && t.width_bytes == 512 && t.height == 8 && t.width_elements == 128);
  CHECK(tile_shape(Tiling::Y, 4, 1, &t) && t.width_bytes == 128 && t.height == 32 && t.width_elements == 32);
  CHECK(tile_shape(Tiling::W, 1, 1, &t) && t.width_bytes == 64 && t.height == 64);
  CHECK(tile_shape(Tiling::Linear, 4, 1, &t) && t.width_bytes == 0 && t.height == 1);
  CHECK(!tile_shape(Tiling::Ys, 12, 1, &t) && !tile_shape(Tiling::Yf, 3, 1, &t) && !tile_shape(Tiling::Y, 4, 3, &t));
  CHECK(!tile_shape(Tiling::Y, 4, 1, nullptr));
}

void test_alignment() {
  uint32_t h = 0, v = 0;
  SurfaceDesc d = colour(64, 64, 32);
  CHECK(level_alignment(d, &h, &v) && h == 4 && v == 4);
  d.aux_possible = true;
  CHECK(level_alignment(d, &h, &v) && h == 16 && v == 4);
  d.element = el(64, 4, 4);   // compressed: alignment in blocks
  CHECK(level_alignment(d, &h, &v) && h == 4 && v == 4);
  d = colour(64, 64, 16);
  d.usage = SurfaceUsage::Depth;
  d.depth_16bit = true;
  CHECK(level_alignment(d, &h, &v) && h == 8 && v == 4);
  d.depth_16bit = false;
  d.element = el(32);
  CHECK(level_alignment(d, &h, &v) && h == 4 && v == 4);
  d.usage = SurfaceUsage::Stencil;
  CHECK(level_alignment(d, &h, &v) && h == 8 && v == 8);
  d.usage = SurfaceUsage::HiZ;
  CHECK(level_alignment(d, &h, &v) && h == 2 && v == 2);
  d.usage = SurfaceUsage::Mcs;
  CHECK(level_alignment(d, &h, &v) && h == 16 && v == 4);
  d.usage = SurfaceUsage::Ccs;
  d.element = el(2, 8, 4);
  CHECK(level_alignment(d, &h, &v) && h == 16 && v == 16);   // 128 x 64 main pixels in 8x4 blocks
  d.element = el(2, 3, 4);
  CHECK(!level_alignment(d, &h, &v));
  d = colour(64, 1, 32, Tiling::Linear);
  d.dim = SurfaceDim::D1;
  CHECK(level_alignment(d, &h, &v) && h == 64 && v == 1);
  d = colour(64, 64, 128, Tiling::Ys);
  CHECK(level_alignment(d, &h, &v) && h == 64 && v == 64);
  d.samples = 8;
  CHECK(level_alignment(d, &h, &v) && h == 16 && v == 32);
  CHECK(alignment_code(4) == 1 && alignment_code(8) == 2 && alignment_code(16) == 3 && alignment_code(2) == 0 && alignment_code(64) == 0);
}

void test_layout_2d_mips() {
  SurfaceDesc d = colour(256, 256, 32, Tiling::Y, 9);
  SurfaceLayout L;
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok);
  CHECK(L.halign == 4 && L.valign == 4 && L.halign_code == 1 && L.valign_code == 1);
  const uint32_t x[9] = {0, 0, 128, 128, 128, 128, 128, 128, 128};
  const uint32_t y[9] = {0, 256, 256, 320, 352, 368, 376, 380, 384};
  for (uint32_t i = 0; i < 9; ++i) CHECK(L.level[i].x == x[i] && L.level[i].y == y[i] && L.level[i].width == (256u >> i));
  CHECK(L.slice_width == 256 && L.slice_height == 388 && L.qpitch == 388);
  CHECK(L.row_pitch == 1024 && L.total_rows == 416 && L.size_bytes == 425984 && L.allocation_bytes == 425984 && L.base_alignment == 4096);
  CHECK(L.mip_tail_start == kNoMipTail);
  uint64_t off = 0;
  CHECK(element_offset(d, L, 0, 0, 0, 33, 5, &off) == MemStatus::Ok && off == 4180);
  CHECK(element_offset(d, L, 2, 0, 0, 1, 1, &off) == MemStatus::Ok && off == 278548);
  CHECK(element_offset(d, L, 2, 0, 0, 64, 0, &off) == MemStatus::BadArgument);   // level 2 is 64 wide
  CHECK(element_offset(d, L, 9, 0, 0, 0, 0, &off) == MemStatus::BadArgument);
  CHECK(element_offset(d, L, 0, 1, 0, 0, 0, &off) == MemStatus::BadArgument);
  CHECK(element_offset(d, L, 0, 0, 1, 0, 0, &off) == MemStatus::BadArgument);

  // Two levels: width max(w0, w1), height h0 + h1.
  d = colour(64, 32, 32, Tiling::Y, 2);
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.slice_width == 64 && L.slice_height == 48 && L.level[1].y == 32);
}

void test_layout_arrays() {
  SurfaceDesc d = colour(64, 64, 32);
  d.layers = 2;
  d.aux_possible = true;
  SurfaceLayout L;
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok);
  CHECK(L.halign == 16 && L.halign_code == 3 && L.qpitch == 64 && L.array_slices == 2 && L.total_rows == 128 && L.row_pitch == 256);
  CHECK(L.size_bytes == 32768);
  uint64_t off = 0;
  CHECK(element_offset(d, L, 0, 1, 0, 0, 0, &off) == MemStatus::Ok && off == 2 * 2 * 4096);

  // Cube: six faces.
  d = colour(16, 16, 32);
  d.dim = SurfaceDim::Cube;
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.array_slices == 6 && L.qpitch == 16 && L.total_rows == 96 && L.row_pitch == 128 &&
        L.size_bytes == 12288);

  // 3D: depth slices QPitch apart, QPitch aligned to the tile height; level 1 has half the slices.
  d = colour(32, 32, 32, Tiling::Y, 2);
  d.dim = SurfaceDim::D3;
  d.depth = 8;
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok);
  CHECK(L.slice_width == 32 && L.slice_height == 48 && L.qpitch == 64 && L.array_slices == 8 && L.total_rows == 512 && L.size_bytes == 65536);
  CHECK(L.level[1].depth == 4);
  CHECK(element_offset(d, L, 1, 3, 0, 0, 0, &off) == MemStatus::Ok);
  CHECK(element_offset(d, L, 1, 4, 0, 0, 0, &off) == MemStatus::BadArgument);
  // Linear 3D: no tile alignment of QPitch.
  d.tiling = Tiling::Linear;
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.qpitch == 48);

  // Gen9 1D layout.
  d = colour(100, 1, 32, Tiling::Linear, 3);
  d.dim = SurfaceDim::D1;
  d.layers = 2;
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok);
  CHECK(L.level[0].x == 0 && L.level[1].x == 128 && L.level[2].x == 192 && L.level[2].y == 0 && L.slice_width == 256 && L.qpitch == 1);
  CHECK(L.row_pitch == 1024 && L.total_rows == 2 && L.size_bytes == 2048 && L.allocation_bytes == 4096 && L.halign_code == 0);
  CHECK(element_offset(d, L, 1, 1, 0, 3, 0, &off) == MemStatus::Ok && off == 1548);
  // Tiled 1D uses the 2D arrangement.
  d.tiling = Tiling::Y;
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.level[1].x == 0 && L.level[1].y == 4);

  // Compressed: alignment and pitch in blocks.
  d = colour(64, 64, 64);
  d.element = el(64, 4, 4);
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.level[0].width == 16 && L.level[0].height == 16 && L.row_pitch == 128 &&
        L.total_rows == 32 && L.size_bytes == 4096);
}

void test_layout_pitch_rules() {
  SurfaceLayout L;
  SurfaceDesc d = colour(10, 4, 96, Tiling::Linear);   // 12-byte elements; level 0 aligned to 12 elements
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.row_pitch == 144 && L.total_rows == 4 && L.size_bytes == 576);
  d.scanout = true;
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.row_pitch == 192);   // multiple of 12 and 64
  d = colour(10, 4, 16, Tiling::Linear);
  d.yuv_render_target = true;
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.row_pitch == 24);
  // The last slice needs only the rows of its levels: a 1-row linear surface is one row, not the 4-row alignment.
  d = colour(16, 1, 32, Tiling::Linear);
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.slice_height == 4 && L.total_rows == 1 && L.size_bytes == 64);
  d = colour(100, 8, 32, Tiling::X);
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.row_pitch == 512 && L.total_rows == 8);
  // Linear allocation carries the overfetch pad.
  d = colour(1024, 1, 32, Tiling::Linear);
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.size_bytes == 4096 && L.allocation_bytes == 8192);
  // The largest pitch: 16384 x 16 bytes = 256 KiB fits; 16x interleaved 64-bit depth does not.
  d = colour(16384, 1, 128);
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.row_pitch == 262144);
  d = colour(16384, 16, 64);
  d.usage = SurfaceUsage::Depth;
  d.samples = 16;
  CHECK(compute_surface_layout(d, &L) == MemStatus::BadArgument);
}

void test_layout_multisample() {
  SurfaceLayout L;
  uint64_t off = 0;
  // Colour: arrayed (MSFMT_MSS).
  SurfaceDesc d = colour(64, 64, 32);
  d.samples = 4;
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && !L.interleaved && !L.samples_in_tile && L.array_slices == 4 && L.size_bytes == 65536);
  CHECK(element_offset(d, L, 0, 0, 2, 0, 0, &off) == MemStatus::Ok && off == 32768);
  CHECK(element_offset(d, L, 0, 1, 0, 0, 0, &off) == MemStatus::BadArgument);   // one layer
  // Depth: interleaved, 2x2 grid at 4x.
  d.usage = SurfaceUsage::Depth;
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.interleaved && L.array_slices == 1 && L.level[0].width == 128 &&
        L.level[0].height == 128 && L.row_pitch == 512 && L.size_bytes == 65536);
  CHECK(element_offset(d, L, 0, 0, 0, 0, 0, &off) == MemStatus::Unsupported);
  const uint32_t grid[5][3] = {{2, 2, 1}, {4, 2, 2}, {8, 4, 2}, {16, 4, 4}};
  for (uint32_t i = 0; i < 4; ++i) {
    d.samples = grid[i][0];
    CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.level[0].width == 64 * grid[i][1] && L.level[0].height == 64 * grid[i][2]);
  }
  // Ys keeps samples inside the tile.
  d = colour(64, 64, 32, Tiling::Ys);
  d.samples = 4;
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.samples_in_tile && L.array_slices == 1 && L.tile_height == 64 && L.row_pitch == 256);
  CHECK(L.size_bytes == 65536);
  CHECK(element_offset(d, L, 0, 0, 3, 0, 0, &off) == MemStatus::Ok && off == 0xC000);
  // Yf stores them as layers.
  d.tiling = Tiling::Yf;
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && !L.samples_in_tile && L.array_slices == 4);
  // Bad sample counts and shapes.
  d.samples = 3;
  CHECK(compute_surface_layout(d, &L) == MemStatus::BadArgument);
  d.samples = 4;
  d.dim = SurfaceDim::Cube;
  CHECK(compute_surface_layout(d, &L) == MemStatus::BadArgument);
}

void test_layout_stencil_and_limits() {
  SurfaceLayout L;
  uint64_t off = 0;
  SurfaceDesc d = colour(64, 64, 8, Tiling::W);
  d.usage = SurfaceUsage::Stencil;
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.halign == 8 && L.valign == 8 && L.row_pitch == 64 && L.size_bytes == 4096);
  CHECK(element_offset(d, L, 0, 0, 0, 0, 0, &off) == MemStatus::Unsupported);
  d.usage = SurfaceUsage::Color;
  CHECK(compute_surface_layout(d, &L) == MemStatus::BadArgument);   // W is for stencil only
  d.usage = SurfaceUsage::Stencil;
  d.tiling = Tiling::Y;
  CHECK(compute_surface_layout(d, &L) == MemStatus::BadArgument);

  d = colour(16385, 1, 32);
  CHECK(compute_surface_layout(d, &L) == MemStatus::BadArgument);
  d = colour(0, 1, 32);
  CHECK(compute_surface_layout(d, &L) == MemStatus::BadArgument);
  d = colour(256, 256, 32, Tiling::Y, 10);   // 9 levels at most
  CHECK(compute_surface_layout(d, &L) == MemStatus::BadArgument);
  d = colour(64, 64, 32);
  d.layers = 2049;
  CHECK(compute_surface_layout(d, &L) == MemStatus::BadArgument);
  d.layers = 342;
  d.dim = SurfaceDim::Cube;
  CHECK(compute_surface_layout(d, &L) == MemStatus::BadArgument);   // 342 * 6 > 2048
  d.layers = 341;
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok);
  d = colour(64, 32, 32);
  d.dim = SurfaceDim::Cube;
  CHECK(compute_surface_layout(d, &L) == MemStatus::BadArgument);
  d = colour(64, 64, 32);
  d.dim = SurfaceDim::D3;
  d.layers = 2;
  CHECK(compute_surface_layout(d, &L) == MemStatus::BadArgument);
  d = colour(64, 2, 32);
  d.dim = SurfaceDim::D1;
  CHECK(compute_surface_layout(d, &L) == MemStatus::BadArgument);
  d = colour(64, 64, 32, Tiling::Yf);
  d.dim = SurfaceDim::D3;
  CHECK(compute_surface_layout(d, &L) == MemStatus::Unsupported);
  d = colour(64, 64, 96, Tiling::Ys);
  CHECK(compute_surface_layout(d, &L) == MemStatus::Unsupported);
  d = colour(64, 64, 128, Tiling::Linear);
  d.usage = SurfaceUsage::HiZ;
  CHECK(compute_surface_layout(d, &L) == MemStatus::BadArgument);
  d = colour(64, 64, 0);
  CHECK(compute_surface_layout(d, &L) == MemStatus::BadArgument);
  CHECK(compute_surface_layout(colour(4, 4, 32), nullptr) == MemStatus::BadArgument);
  // Sub-byte elements lay out but cannot be addressed.
  d = colour(64, 1, 1, Tiling::Linear);
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.row_pitch == 8);
  CHECK(element_offset(d, L, 0, 0, 0, 0, 0, &off) == MemStatus::BadArgument);
}

void test_standard_tiling() {
  SurfaceLayout L;
  uint64_t off = 0;
  // Ys, 16 bytes per element, 64x64 with 7 levels: level 0 is one whole tile, the tail starts at level 1 (slots 0 to 5).
  SurfaceDesc d = colour(64, 64, 128, Tiling::Ys, 7);
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok);
  CHECK(L.mip_tail_start == 1 && L.mip_tail_first_slot == 0 && L.halign == 64 && L.valign == 64 && L.halign_code == 0);
  const uint32_t x[7] = {0, 32, 0, 16, 0, 8, 4};
  const uint32_t y[7] = {0, 64, 96, 64, 80, 64, 72};
  for (uint32_t i = 0; i < 7; ++i) CHECK(L.level[i].x == x[i] && L.level[i].y == y[i] && L.level[i].in_tail == (i >= 1));
  CHECK(L.slice_width == 64 && L.slice_height == 128 && L.qpitch == 128 && L.row_pitch == 1024 && L.size_bytes == 131072);
  CHECK(L.base_alignment == 65536 && L.allocation_bytes == 131072);
  CHECK(element_offset(d, L, 0, 0, 0, 5, 3, &off) == MemStatus::Ok && off == 0x270);

  // Yf, 4 bytes, 32x32 with 6 levels: the tail (slots 4 to 8) from level 1.
  d = colour(32, 32, 32, Tiling::Yf, 6);
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok);
  CHECK(L.mip_tail_start == 1 && L.mip_tail_first_slot == 4);
  const uint32_t fx[6] = {0, 16, 8, 0, 0, 8};
  const uint32_t fy[6] = {0, 32, 48, 56, 48, 40};
  for (uint32_t i = 0; i < 6; ++i) CHECK(L.level[i].x == fx[i] && L.level[i].y == fy[i]);
  CHECK(L.slice_width == 32 && L.slice_height == 64 && L.row_pitch == 128 && L.size_bytes == 8192 && L.base_alignment == 4096);
  CHECK(element_offset(d, L, 0, 0, 0, 9, 6, &off) == MemStatus::Ok && off == 612);

  // A small single level goes into the tail at once.
  d = colour(16, 16, 32, Tiling::Ys);
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.mip_tail_start == 0 && L.level[0].x == 64 && L.level[0].y == 0);
  // Ys multisampled: the tail starts at the slot of the sample count.
  d = colour(16, 16, 32, Tiling::Ys);
  d.samples = 16;
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.mip_tail_first_slot == 4);
  // Levels never overlap and stay inside their tile.
  d = colour(512, 256, 8, Tiling::Ys, 10);
  CHECK(compute_surface_layout(d, &L) == MemStatus::Ok && L.mip_tail_start != kNoMipTail);
  for (uint32_t i = L.mip_tail_start; i < L.levels; ++i)
    for (uint32_t j = i + 1; j < L.levels; ++j) {
      const LevelPlacement& a = L.level[i];
      const LevelPlacement& b = L.level[j];
      CHECK(!(a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height));
    }
}

void test_swizzles() {
  // X: row-major 512-byte rows; Y: 16-byte columns of 32 rows.
  CHECK(tile_x_offset(8, 1) == 520 && tile_x_offset(511, 7) == 4095);
  CHECK(tile_y_offset(0, 1) == 16 && tile_y_offset(16, 0) == 512 && tile_y_offset(127, 31) == 4095 && tile_y_offset(20, 3) == 512 + 48 + 4);
  // Every in-tile position maps to a distinct offset (one tile is a permutation).
  static uint8_t seen[65536];
  const uint32_t bpe[5] = {1, 2, 4, 8, 16};
  const uint32_t samples[5] = {1, 2, 4, 8, 16};
  for (uint32_t s = 0; s < 5; ++s)
    for (uint32_t b = 0; b < 5; ++b) {
      TileShape t;
      CHECK(tile_shape(Tiling::Ys, bpe[b], samples[s], &t));
      memset(seen, 0, sizeof(seen));
      uint32_t dup = 0;
      for (uint32_t smp = 0; smp < samples[s]; ++smp)
        for (uint32_t y = 0; y < t.height; ++y)
          for (uint32_t x = 0; x < t.width_bytes; ++x) {
            const uint32_t o = tile_ys_offset(bpe[b], samples[s], x, y, smp);
            if (o >= 65536 || seen[o]) {
              ++dup;
            } else {
              seen[o] = 1;
            }
          }
      CHECK(dup == 0);
    }
  for (uint32_t b = 0; b < 5; ++b) {
    TileShape t;
    CHECK(tile_shape(Tiling::Yf, bpe[b], 1, &t));
    memset(seen, 0, 4096);
    uint32_t dup = 0;
    for (uint32_t y = 0; y < t.height; ++y)
      for (uint32_t x = 0; x < t.width_bytes; ++x) {
        const uint32_t o = tile_yf_offset(bpe[b], x, y);
        if (o >= 4096 || seen[o]) {
          ++dup;
        } else {
          seen[o] = 1;
        }
      }
    CHECK(dup == 0);
    // A Yf tile is the low 12 bits of the single-sampled Ys tile.
    CHECK(tile_yf_offset(bpe[b], 5, 3) == (tile_ys_offset(bpe[b], 1, 5, 3, 0) & 0xFFF));
  }
  // 1 byte, 1x: bits 15..4 = x7 y7 x6 y6 x5 y5 x4 y4 y3 y2 y1 y0.
  CHECK(tile_ys_offset(1, 1, 0x10, 0, 0) == 1u << 9);
  CHECK(tile_ys_offset(1, 1, 0, 0x10, 0) == 1u << 8);
  CHECK(tile_ys_offset(1, 1, 0, 0x80, 0) == 1u << 14);
  CHECK(tile_ys_offset(1, 1, 0x80, 0, 0) == 1u << 15);
  CHECK(tile_ys_offset(16, 16, 0, 0, 15) == 0xF000);
}

void test_aux_surfaces() {
  SurfaceDesc depth = colour(64, 64, 32);
  depth.usage = SurfaceUsage::Depth;
  SurfaceDesc a;
  SurfaceLayout L;
  CHECK(aux_surface_desc(AuxKind::HiZ, depth, &a) == MemStatus::Ok && a.usage == SurfaceUsage::HiZ && a.tiling == Tiling::Y && a.samples == 1);
  CHECK(compute_surface_layout(a, &L) == MemStatus::Ok && L.level[0].width == 8 && L.level[0].height == 16 && L.halign == 2 && L.row_pitch == 128 &&
        L.size_bytes == 4096);
  depth.samples = 4;
  CHECK(aux_surface_desc(AuxKind::HiZ, depth, &a) == MemStatus::Ok && a.samples == 1);
  CHECK(aux_surface_desc(AuxKind::HiZ, colour(64, 64, 32), &a) == MemStatus::BadArgument);

  SurfaceDesc ms = colour(64, 64, 32);
  const uint32_t mcs_bits[4][2] = {{2, 8}, {4, 8}, {8, 32}, {16, 64}};
  for (const auto& m : mcs_bits) {
    ms.samples = m[0];
    CHECK(aux_surface_desc(AuxKind::Mcs, ms, &a) == MemStatus::Ok && a.element.bits == m[1] && mcs_element_bits(m[0]) == m[1]);
  }
  ms.samples = 8;
  CHECK(aux_surface_desc(AuxKind::Mcs, ms, &a) == MemStatus::Ok && compute_surface_layout(a, &L) == MemStatus::Ok && L.halign == 16 &&
        L.valign == 4 && L.row_pitch == 256 && L.size_bytes == 16384);
  ms.samples = 1;
  CHECK(aux_surface_desc(AuxKind::Mcs, ms, &a) == MemStatus::BadArgument);

  SurfaceDesc main = colour(256, 256, 32);
  CHECK(aux_surface_desc(AuxKind::CcsD, main, &a) == MemStatus::Ok && a.element.bits == 2 && a.element.block_width == 8 && a.element.block_height == 4);
  CHECK(compute_surface_layout(a, &L) == MemStatus::Ok && L.level[0].width == 32 && L.level[0].height == 64 && L.halign == 16 && L.valign == 16 &&
        L.row_pitch == 128 && L.qpitch == 64 && L.size_bytes == 8192);
  main = colour(200, 100, 32);
  main.layers = 2;
  CHECK(aux_surface_desc(AuxKind::CcsE, main, &a) == MemStatus::Ok && compute_surface_layout(a, &L) == MemStatus::Ok);
  CHECK(L.slice_height == 32 && L.qpitch == 64 && L.total_rows == 96);   // QPitch aligned to 256 main rows = 64 CCS rows
  uint32_t bw = 0, bh = 0;
  CHECK(ccs_block(64, &bw, &bh) && bw == 4 && bh == 4 && ccs_block(128, &bw, &bh) && bw == 2 && bh == 4 && !ccs_block(24, &bw, &bh));
  CHECK(aux_surface_desc(AuxKind::CcsD, colour(64, 64, 24), &a) == MemStatus::BadArgument);
  CHECK(aux_surface_desc(AuxKind::CcsD, colour(64, 64, 32, Tiling::X), &a) == MemStatus::BadArgument);
  main = colour(64, 64, 32);
  main.samples = 2;
  CHECK(aux_surface_desc(AuxKind::CcsD, main, &a) == MemStatus::BadArgument);
  CHECK(aux_surface_desc(AuxKind::None, main, &a) == MemStatus::BadArgument);
  CHECK(aux_mode_value(AuxKind::CcsE) == 5 && aux_mode_value(AuxKind::CcsD) == 1 && aux_mode_value(AuxKind::Mcs) == 1 &&
        aux_mode_value(AuxKind::HiZ) == 3 && aux_mode_value(AuxKind::None) == 0);

  // CCS_E: the format column, one sample, Y tiling.
  const format::FormatInfo* rgba = find_format(format::kR8g8b8a8Unorm);
  const format::FormatInfo* rgb10 = find_format(0x0c2);
  main = colour(64, 64, 32);
  CHECK(compute_surface_layout(main, &L) == MemStatus::Ok);
  CHECK(rgba && ccs_e_allowed(*rgba, main, L));
  CHECK(rgb10 && !ccs_e_allowed(*rgb10, main, L));
  main.tiling = Tiling::X;
  CHECK(rgba && !ccs_e_allowed(*rgba, main, L));
}

void test_mcs_encoding() {
  CHECK(mcs_clear_value(2) == 0x3 && mcs_clear_value(4) == 0xFF && mcs_clear_value(8) == 0xFFFFFFFFu && mcs_clear_value(16) == ~uint64_t{0});
  CHECK(mcs_clear_value(1) == 0);
  CHECK(mcs_identity_value(2) == 0x2 && mcs_identity_value(4) == 0xE4 && mcs_identity_value(8) == 0xFAC688 &&
        mcs_identity_value(16) == 0xFEDCBA9876543210ull);
  McsSample k;
  uint32_t p = 99;
  const uint32_t counts[4] = {2, 4, 8, 16};
  for (uint32_t samples : counts) {
    for (uint32_t i = 0; i < samples; ++i) {
      CHECK(mcs_decode(samples, mcs_identity_value(samples), i, &k, &p) == MemStatus::Ok && k == McsSample::Plane && p == i);
      CHECK(mcs_decode(samples, 0, i, &k, &p) == MemStatus::Ok && k == McsSample::Plane && p == 0);
      CHECK(mcs_decode(samples, mcs_clear_value(samples), i, &k, &p) == MemStatus::Ok && k == McsSample::Clear);
    }
    CHECK(mcs_decode(samples, 0, samples, &k, &p) == MemStatus::BadArgument);
  }
  // Partly clear (4x): samples 0 and 2 clear, sample 1 in plane 0, sample 3 in plane 1.
  const uint64_t partly = 3 | 1u << 2 | 3u << 4 | 2u << 6;
  CHECK(mcs_decode(4, partly, 0, &k, &p) == MemStatus::Ok && k == McsSample::Clear);
  CHECK(mcs_decode(4, partly, 1, &k, &p) == MemStatus::Ok && k == McsSample::Plane && p == 0);
  CHECK(mcs_decode(4, partly, 2, &k, &p) == MemStatus::Ok && k == McsSample::Clear);
  CHECK(mcs_decode(4, partly, 3, &k, &p) == MemStatus::Ok && k == McsSample::Plane && p == 1);
  CHECK(mcs_decode(4, 0x03, 1, &k, &p) == MemStatus::Invalid);
  CHECK(mcs_decode(8, 0x01000000u, 0, &k, &p) == MemStatus::Invalid);   // bits 31:24 must be zero
  CHECK(mcs_decode(2, 0x4, 0, &k, &p) == MemStatus::Invalid);           // bits 7:2 reserved
  CHECK(mcs_decode(3, 0, 0, &k, &p) == MemStatus::BadArgument);
  CHECK(mcs_decode(4, 0, 0, nullptr, &p) == MemStatus::BadArgument);
  // Every single-bit flip of the 8x identity value either decodes to planes below 8 or is refused.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    const uint64_t v = mcs_identity_value(8) ^ (uint64_t{1} << bit);
    for (uint32_t i = 0; i < 8; ++i) {
      const MemStatus st = mcs_decode(8, v, i, &k, &p);
      CHECK(st == MemStatus::Invalid || (st == MemStatus::Ok && (k == McsSample::Clear || p < 8)));
    }
  }
  CHECK(ccs_value_allowed(kCcsResolved, false) && ccs_value_allowed(kCcsClear, false) && !ccs_value_allowed(kCcsCompressed, false));
  CHECK(ccs_value_allowed(kCcsCompressed, true) && !ccs_value_allowed(kCcsInvalid, true) && !ccs_value_allowed(4, true));
  CHECK(kCcsFillResolved == 0 && kCcsFillClear == 0xFF);
}

void test_rects() {
  AuxRect r;
  CHECK(ccs_fast_clear_rect(32, AuxRect{0, 0, 100, 50}, &r) == MemStatus::Ok && r.x0 == 0 && r.y0 == 0 && r.x1 == 2 && r.y1 == 2);
  CHECK(ccs_fast_clear_rect(32, AuxRect{130, 70, 200, 140}, &r) == MemStatus::Ok && r.x0 == 2 && r.y0 == 2 && r.x1 == 4 && r.y1 == 6);
  CHECK(ccs_fast_clear_rect(64, AuxRect{0, 0, 100, 50}, &r) == MemStatus::Ok && r.x1 == 4 && r.y1 == 2);
  CHECK(ccs_fast_clear_rect(128, AuxRect{0, 0, 100, 50}, &r) == MemStatus::Ok && r.x1 == 8 && r.y1 == 2);
  CHECK(ccs_resolve_rect(32, AuxRect{10, 10, 100, 50}, &r) == MemStatus::Ok && r.x0 == 0 && r.y0 == 0 && r.x1 == 2 && r.y1 == 1);
  CHECK(ccs_resolve_rect(64, AuxRect{0, 0, 33, 65}, &r) == MemStatus::Ok && r.x1 == 2 && r.y1 == 2);   // 32 x 64
  CHECK(mcs_fast_clear_rect(4, AuxRect{0, 0, 100, 50}, &r) == MemStatus::Ok && r.x1 == 14 && r.y1 == 26);
  CHECK(mcs_fast_clear_rect(2, AuxRect{20, 3, 100, 50}, &r) == MemStatus::Ok && r.x0 == 2 && r.y0 == 0 && r.x1 == 14);
  CHECK(mcs_fast_clear_rect(8, AuxRect{0, 0, 100, 50}, &r) == MemStatus::Ok && r.x1 == 50 && r.y1 == 26);
  CHECK(mcs_fast_clear_rect(16, AuxRect{0, 0, 100, 51}, &r) == MemStatus::Ok && r.x1 == 100 && r.y1 == 26);
  CHECK(ccs_fast_clear_rect(24, AuxRect{0, 0, 1, 1}, &r) == MemStatus::BadArgument);
  CHECK(ccs_fast_clear_rect(32, AuxRect{5, 0, 5, 1}, &r) == MemStatus::BadArgument);
  CHECK(ccs_resolve_rect(32, AuxRect{0, 0, 16385, 1}, &r) == MemStatus::BadArgument);
  CHECK(mcs_fast_clear_rect(1, AuxRect{0, 0, 1, 1}, &r) == MemStatus::BadArgument);
  CHECK(mcs_fast_clear_rect(4, AuxRect{0, 0, 1, 1}, nullptr) == MemStatus::BadArgument);
}

void test_clear_color_and_flushes() {
  const IntelSklIdentity skl = [] {
    IntelSklIdentity id;
    (void)identify(0x1912, 0x9, &id);
    return id;
  }();
  const IntelMemCommands commands(skl.mem_device());
  uint32_t state[16] = {};
  const uint32_t rgba[4] = {0x3F800000u, 0, 0x3F000000u, 0x3F800000u};
  CHECK(write_clear_color(ArrayView<uint32_t>(state), rgba) == MemStatus::Ok);
  CHECK(state[11] == 0 && state[12] == rgba[0] && state[13] == 0 && state[14] == rgba[2] && state[15] == rgba[3]);
  CHECK(write_depth_clear_value(ArrayView<uint32_t>(state), 0x3F000000u) == MemStatus::Ok && state[12] == 0x3F000000u && state[13] == 0);
  CHECK(write_clear_color(ArrayView<uint32_t>(state, 15), rgba) == MemStatus::BadArgument);
  CHECK(write_depth_clear_value(ArrayView<uint32_t>(state, 12), 0) == MemStatus::BadArgument);

  uint32_t buf[32] = {};
  {
    IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
    CHECK(emit_clear_color_update(commands, w, 0x10040, rgba, true) == MemStatus::Ok && w.count() == 18);
    CHECK(buf[0] == 0x7A000004u && buf[1] == (0x4000u | 1u << 24) && buf[2] == 0x10070 && buf[3] == 0 && buf[4] == rgba[0] && buf[5] == rgba[1]);
    CHECK(buf[6] == 0x7A000004u && buf[8] == 0x10078 && buf[10] == rgba[2] && buf[11] == rgba[3]);
    CHECK(buf[12] == 0x7A000004u && buf[13] == 0x84u);
  }
  {
    IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
    CHECK(emit_clear_color_update(commands, w, 0x10040, rgba, false) == MemStatus::Ok && buf[1] == 0x4000u);
  }
  {
    IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
    CHECK(emit_depth_clear_update(commands, w, 0x2000, 0x3F800000u, true) == MemStatus::Ok && w.count() == 10);
    CHECK(buf[0] == (0x10000002u | 0x400000u) && buf[1] == 0x2030 && buf[2] == 0 && buf[3] == 0x3F800000u);
    CHECK(buf[4] == 0x7A000004u && buf[5] == 0x84u);
  }
  {
    IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
    CHECK(emit_clear_color_update(commands, w, 0x10020, rgba, true) == MemStatus::BadArgument && w.count() == 0);
    CHECK(emit_depth_clear_update(commands, w, 0x10004, 0, true) == MemStatus::BadArgument && w.count() == 0);
  }
  for (uint32_t size = 0; size < 18; ++size) {
    IntelMemCommandWriter w{ArrayView<uint32_t>(buf, size)};
    CHECK(emit_clear_color_update(commands, w, 0x10040, rgba, true) == MemStatus::NoSpace);
  }
  {
    IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
    CHECK(emit_aux_op_begin(commands, w) == MemStatus::Ok && buf[1] == (1u << 12 | 1u << 20));
    CHECK(emit_aux_op_end(commands, w) == MemStatus::Ok && buf[7] == (1u << 12 | 1u << 20 | 1u << 10));
    CHECK(emit_redescribe_flush(commands, w) == MemStatus::Ok && buf[13] == (1u << 12 | 1u << 20 | 1u << 10));
  }
  {
    IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
    CHECK(emit_hiz_op(commands, w, HizOp::DepthClear, AuxRect{0, 0, 64, 32}, 4, 0x8000, true) == MemStatus::Ok && w.count() == 16);
    CHECK(buf[0] == 0x78520003u && buf[1] == (1u << 30 | 2u << 13) && buf[2] == 0 && buf[3] == (32u << 16 | 64u) && buf[4] == 0xF);
    CHECK(buf[5] == 0x7A000004u && buf[6] == (0x4000u | 1u << 24) && buf[7] == 0x8000);
    CHECK(buf[11] == 0x78520003u && buf[12] == 0 && buf[13] == 0 && buf[14] == 0 && buf[15] == 0);
    IntelSklCommandWalker walker(ArrayView<const uint32_t>(buf, 16), packet::kRender);
    WalkedCommand c;
    uint32_t n = 0;
    while (walker.next(&c)) ++n;
    CHECK(n == 3 && walker.error() == WalkError::None);
  }
  {
    IntelMemCommandWriter w{ArrayView<uint32_t>(buf)};
    CHECK(emit_hiz_op(commands, w, HizOp::HizResolve, AuxRect{8, 8, 16, 16}, 1, 0x8000, true) == MemStatus::Ok);
    CHECK(buf[1] == (1u << 27) && buf[2] == (8u << 16 | 8u) && buf[4] == 1);
    IntelMemCommandWriter w2{ArrayView<uint32_t>(buf)};
    CHECK(emit_hiz_op(commands, w2, HizOp::DepthResolve, AuxRect{0, 0, 16, 16}, 16, 0x8000, true) == MemStatus::Ok);
    CHECK(buf[1] == (1u << 28 | 4u << 13) && buf[4] == 0xFFFF);
    IntelMemCommandWriter w3{ArrayView<uint32_t>(buf)};
    CHECK(emit_hiz_op(commands, w3, HizOp::DepthClear, AuxRect{0, 0, 16, 16}, 3, 0x8000, true) == MemStatus::BadArgument);
    CHECK(emit_hiz_op(commands, w3, HizOp::DepthClear, AuxRect{0, 0, 16, 16}, 1, 0x8004, true) == MemStatus::BadArgument);
    CHECK(emit_hiz_op(commands, w3, HizOp::DepthClear, AuxRect{0, 0, 0, 16}, 1, 0x8000, true) == MemStatus::BadArgument);
    CHECK(w3.count() == 0);
  }
  CHECK(hiz_sampling_allowed(1, true) && !hiz_sampling_allowed(4, true) && !hiz_sampling_allowed(1, false));
  CHECK(hiz_allowed(1) && !hiz_allowed(2));
}

void put16(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}
uint32_t get16(const uint8_t* p) { return uint32_t{p[0]} | uint32_t{p[1]} << 8; }

void test_astc_fix() {
  uint8_t blocks[50] = {};
  // Block 0: LDR void extent with two denormal components.
  put16(blocks + 0, 0x0DFC);   // bits 8:0 = 0x1FC, bit 9 clear, reserved bits 11:10 set
  put16(blocks + 8, 0x0001);
  put16(blocks + 10, 0x83FF);
  put16(blocks + 12, 0x0400);
  put16(blocks + 14, 0x0000);
  // Block 1: HDR void extent: untouched.
  put16(blocks + 16, 0x0FFC);
  put16(blocks + 24, 0x0001);
  // Block 2: an ordinary block: untouched.
  put16(blocks + 32, 0x0042);
  put16(blocks + 40, 0x0001);
  uint8_t copy[50];
  memcpy(copy, blocks, sizeof(blocks));
  CHECK(astc_fix_void_extent_denormals(ArrayView<uint8_t>(blocks), false) == 0 && memcmp(copy, blocks, sizeof(blocks)) == 0);
  CHECK(astc_fix_void_extent_denormals(ArrayView<uint8_t>(blocks), true) == 1);
  CHECK(get16(blocks + 8) == 0 && get16(blocks + 10) == 0x8000 && get16(blocks + 12) == 0x0400 && get16(blocks + 14) == 0);
  CHECK(get16(blocks + 24) == 1 && get16(blocks + 40) == 1 && get16(blocks + 0) == 0x0DFC);
  CHECK(astc_fix_void_extent_denormals(ArrayView<uint8_t>(blocks), true) == 0);   // already fixed
  CHECK(astc_fix_void_extent_denormals(ArrayView<uint8_t>(blocks, 15), true) == 0);   // no whole block
}

}  // namespace

int main() {
  test_formats();
  test_tile_shapes();
  test_alignment();
  test_layout_2d_mips();
  test_layout_arrays();
  test_layout_pitch_rules();
  test_layout_multisample();
  test_layout_stencil_and_limits();
  test_standard_tiling();
  test_swizzles();
  test_aux_surfaces();
  test_mcs_encoding();
  test_rects();
  test_clear_color_and_flushes();
  test_astc_fix();
  if (g_failed) {
    printf("IntelSklSurfaceTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelSklSurfaceTest: all passed\n");
  return 0;
}
