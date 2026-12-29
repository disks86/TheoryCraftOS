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
// Surface layout (Xe2Xe3.md 11.1): the generated swizzle and mip-tail tables against cells of the document, every swizzle checked to be
// a permutation of its tile, the tiling and alignment tables, the mip-tail start rules, placement, QPitch, the surface-state fields,
// the multisample layouts and the HiZ and MCS surfaces. Expected values are worked out here by hand from the rules of 11.1.
#include <stdio.h>
#include <set>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Surface.hpp"

using namespace hardware::intel_xe2;
namespace su = surface_usage;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

SurfaceDesc color2d(uint32_t w, uint32_t h, uint32_t bpb, uint32_t levels = 1) {
  SurfaceDesc d;
  d.width = w;
  d.height = h;
  d.bpb = bpb;
  d.levels = levels;
  d.usage = su::kRenderTarget | su::kTexture;
  return d;
}

void test_tables() {
  // Extents from the bit lists.
  TileExtent e = tile_extent(Tiling::Tile4, 32, 1, false).value();
  CHECK(e.width_bytes == 128 && e.rows == 32 && e.bytes == 4096 && e.phys_width_bytes == 128);
  e = tile_extent(Tiling::Tile64, 128, 1, false).value();
  CHECK(e.width_bytes == 1024 && e.rows == 64 && e.bytes == 65536);
  e = tile_extent(Tiling::Tile64, 32, 1, false).value();
  CHECK(e.width_bytes == 512 && e.rows == 128);
  e = tile_extent(Tiling::Tile64, 8, 1, false).value();
  CHECK(e.width_bytes == 256 && e.rows == 256);
  e = tile_extent(Tiling::Tile64, 128, 2, false).value();
  CHECK(e.width_bytes == 1024 && e.rows == 32 && e.samples == 2);
  e = tile_extent(Tiling::Tile64, 64, 2, false).value();   // "2 samples, 64 bpp": v5 u8 u7 u6 v4 v3 u5 v2 s0 u4 v1 v0 u3 u2 u1 u0
  CHECK(e.width_bytes == 512 && e.rows == 64 && e.samples == 2);
  e = tile_extent(Tiling::Tile64, 8, 16, false).value();
  CHECK(e.width_bytes == 64 && e.rows == 64 && e.samples == 16);
  e = tile_extent(Tiling::Tile64, 128, 1, true).value();
  CHECK(e.width_bytes == 256 && e.rows == 16 && e.depth == 16);
  e = tile_extent(Tiling::Tile64, 8, 1, true).value();
  CHECK(e.width_bytes == 64 && e.rows == 32 && e.depth == 32);
  e = tile_extent(Tiling::HiZ, 128, 1, false).value();
  CHECK(e.width_bytes == 256 && e.rows == 16 && e.bytes == 4096 && e.phys_width_bytes == 128);
  CHECK(!tile_extent(Tiling::X, 32, 1, false) && !tile_extent(Tiling::Linear, 32, 1, false) && !tile_extent(Tiling::Tile64, 24, 1, false));
  CHECK(!tile_extent(Tiling::Tile64, 32, 3, false) && !tile_swizzle(Tiling::Tile4, 32, 4, false));
  // Tile4: v4 v3 u6 v2 u5 u4 v1 v0 u3 u2 u1 u0.
  const surface_tables::Swizzle& t4 = *tile_swizzle(Tiling::Tile4, 32, 1, false);
  CHECK(tile_offset(t4, 127, 0, 0, 0) == 0x2CF && tile_offset(t4, 0, 31, 0, 0) == 0xD30 && tile_offset(t4, 20, 3, 0, 0) == 116);
  // Tile64 32 bpp single sample: v6 v5 u8 u7 v4 v3 u6 v2 u5 u4 v1 v0 u3 u2 u1 u0 -> u8 is bit 13, v6 bit 15.
  const surface_tables::Swizzle& t64 = *tile_swizzle(Tiling::Tile64, 32, 1, false);
  CHECK(tile_offset(t64, 256, 0, 0, 0) == 1u << 13 && tile_offset(t64, 0, 64, 0, 0) == 1u << 15 && tile_offset(t64, 0, 4, 0, 0) == 1u << 8);
  // 8 samples, 32 bpp: v4 v3 u7 u6 v2 u5 s2 s1 s0 u4 v1 v0 u3 u2 u1 u0 -> s0 is bit 7.
  CHECK(tile_offset(*tile_swizzle(Tiling::Tile64, 32, 8, false), 0, 0, 0, 1) == 1u << 7);
  // 3D 32 bpp: r3 r2 v4 u6 v3 v2 r1 r0 u5 u4 v1 v0 u3 u2 u1 u0 -> r0 bit 8, r3 bit 15.
  CHECK(tile_offset(*tile_swizzle(Tiling::Tile64, 32, 1, true), 0, 0, 9, 0) == ((1u << 8) | (1u << 15)));
  // Every swizzle is a permutation of its tile.
  std::vector<const surface_tables::Swizzle*> all = {&surface_tables::kTile4};
  for (const auto& s : surface_tables::kTile64) all.push_back(&s);
  for (const surface_tables::Swizzle* s : all) {
    uint32_t n[4] = {};
    for (uint32_t i = 0; i < s->bits; ++i) {
      const char c = s->lsb_first[i].coord;
      n[c == 'u' ? 0 : c == 'v' ? 1 : c == 'r' ? 2 : 3] += 1;
    }
    std::vector<bool> seen(1u << s->bits, false);
    bool ok = true;
    for (uint32_t u = 0; u < (1u << n[0]); ++u)
      for (uint32_t v = 0; v < (1u << n[1]); ++v)
        for (uint32_t r = 0; r < (1u << n[2]); ++r)
          for (uint32_t smp = 0; smp < (1u << n[3]); ++smp) {
            const uint32_t o = tile_offset(*s, u, v, r, smp);
            ok = ok && o < seen.size() && !seen[o];
            if (o < seen.size()) seen[o] = true;
          }
    CHECK(ok);
  }
  // Mip-tail cells of the document.
  CHECK(miptail_slot(0, 128, false).value().x == 32 && miptail_slot(0, 8, false).value().x == 128);
  CHECK(miptail_slot(5, 128, false).value().x == 4 && miptail_slot(5, 128, false).value().y == 8);
  CHECK(miptail_slot(6, 8, false).value().y == 48 && miptail_slot(14, 32, false).value().x == 4 && miptail_slot(14, 32, false).value().y == 4);
  CHECK(miptail_slot(8, 64, true).value().x == 6 && miptail_slot(8, 64, true).value().z == 0);
  CHECK(miptail_slot(5, 16, true).value().y == 4 && miptail_slot(5, 16, true).value().z == 8);
  CHECK(miptail_slot(14, 8, true).value().z == 3 && miptail_slot(11, 128, true).value().x == 0);
  CHECK(!miptail_slot(15, 32, false) && !miptail_slot(0, 24, false));
}

void test_tiling_and_alignment() {
  SurfaceDesc c = color2d(256, 256, 32);
  for (Tiling t : {Tiling::Linear, Tiling::X, Tiling::Tile4, Tiling::Tile64}) CHECK(tiling_allowed(c, t));
  CHECK(!tiling_allowed(c, Tiling::HiZ));
  SurfaceDesc ms = c;
  ms.samples = 4;
  CHECK(tiling_allowed(ms, Tiling::Tile64) && !tiling_allowed(ms, Tiling::Tile4) && !tiling_allowed(ms, Tiling::Linear));
  SurfaceDesc depth = c;
  depth.usage = su::kDepth;
  CHECK(tiling_allowed(depth, Tiling::Tile4) && tiling_allowed(depth, Tiling::Tile64) && !tiling_allowed(depth, Tiling::Linear));
  depth.samples = 4;
  CHECK(tiling_allowed(depth, Tiling::Tile4));   // interleaved: not the colour rule
  SurfaceDesc depth3d = color2d(64, 64, 32);
  depth3d.dim = SurfaceDim::D3;
  depth3d.depth = 8;
  depth3d.usage = su::kDepth;
  CHECK(tiling_allowed(depth3d, Tiling::Tile4) && !tiling_allowed(depth3d, Tiling::Tile64));
  SurfaceDesc mcs = color2d(64, 64, 8);
  mcs.usage = su::kMcs;
  CHECK(tiling_allowed(mcs, Tiling::Tile4) && !tiling_allowed(mcs, Tiling::Tile64) && !tiling_allowed(mcs, Tiling::Linear));
  SurfaceDesc display = c;
  display.usage |= su::kDisplay;
  CHECK(!tiling_allowed(display, Tiling::Tile64) && tiling_allowed(display, Tiling::Tile4));
  SurfaceDesc d1 = color2d(256, 1, 32);
  d1.dim = SurfaceDim::D1;
  CHECK(tiling_allowed(d1, Tiling::Linear) && tiling_allowed(d1, Tiling::Tile4) && !tiling_allowed(d1, Tiling::Tile64) && !tiling_allowed(d1, Tiling::X));
  SurfaceDesc yuv = c;
  yuv.yuv = true;
  CHECK(!tiling_allowed(yuv, Tiling::Tile64));
  SurfaceDesc rgb = color2d(64, 64, 24);
  CHECK(!tiling_allowed(rgb, Tiling::Tile64) && tiling_allowed(rgb, Tiling::Tile4));
  SurfaceDesc cpb = c;
  cpb.usage = su::kCpb;
  CHECK(tiling_allowed(cpb, Tiling::Tile4) && tiling_allowed(cpb, Tiling::Tile64) && !tiling_allowed(cpb, Tiling::Linear));
  SurfaceDesc video = c;
  video.usage = su::kVideoDecode;
  CHECK(tiling_allowed(video, Tiling::Tile4) && !tiling_allowed(video, Tiling::Linear));

  // Alignment table.
  auto align = [](const SurfaceDesc& d, Tiling t) { return image_alignment(d, t).value(); };
  CHECK(align(c, Tiling::Tile64).width == 128 && align(c, Tiling::Tile64).height == 128);
  depth.samples = 1;
  CHECK(align(depth, Tiling::Tile4).width == 8 && align(depth, Tiling::Tile4).height == 4);
  SurfaceDesc depth16 = depth;
  depth16.bpb = 16;
  CHECK(align(depth16, Tiling::Tile4).height == 8);
  SurfaceDesc stencil = color2d(64, 64, 8);
  stencil.usage = su::kStencil;
  CHECK(align(stencil, Tiling::Tile4).width == 16 && align(stencil, Tiling::Tile4).height == 8);
  CHECK(align(cpb, Tiling::Tile4).width == 16 && align(cpb, Tiling::Tile4).height == 8);
  CHECK(align(rgb, Tiling::Linear).width == 128 && align(rgb, Tiling::Tile4).width == 16 && align(rgb, Tiling::Tile4).height == 4);
  CHECK(align(c, Tiling::Linear).width == 32 && align(color2d(8, 8, 8), Tiling::Linear).width == 128);
  CHECK(align(c, Tiling::Tile4).width == 8 && align(c, Tiling::Tile4).height == 4);
  CHECK(align(color2d(8, 8, 64), Tiling::Tile4).width == 8 && align(color2d(8, 8, 128), Tiling::Tile4).width == 4);
  SurfaceDesc comp = c;
  comp.compressible = true;
  CHECK(align(comp, Tiling::Tile4).height == 8);   // workaround 22018390030
  SurfaceDesc bc = color2d(64, 64, 128);
  bc.block_width = bc.block_height = 4;
  bc.compressible = true;
  CHECK(align(bc, Tiling::Tile4).height == 4);
  CHECK(align(mcs, Tiling::Tile4).width == 128 && align(mcs, Tiling::Tile4).height == 4);
  CHECK(!image_alignment(c, Tiling::X) && !image_alignment(ms, Tiling::Tile4));
}

void test_miptail() {
  // 128 bpp 1024 x 1024, 11 levels: tile 64 x 64 elements, slot 0 at x 32: level 5 (32 x 32) is the first to fit.
  SurfaceDesc d = color2d(1024, 1024, 128, 11);
  CHECK(choose_miptail_start(d, Tiling::Tile64) == 5);
  // 32 bpp 256 x 256, 9 levels: tile 128 x 128, slot 0 at x 64: level 2 (64 x 64).
  d = color2d(256, 256, 32, 9);
  CHECK(choose_miptail_start(d, Tiling::Tile64) == 2);
  d.min_miptail_start = 4;
  CHECK(choose_miptail_start(d, Tiling::Tile64) == 4);
  // Rule 4: with 11 tail levels at most (compressible), 8192 x 2, 14 levels: the first start is 3, and level 3 (1024 x 1) does not fit
  // until level 7 (64 x 1).
  d = color2d(8192, 2, 32, 14);
  d.compressible = true;
  CHECK(choose_miptail_start(d, Tiling::Tile64) == 7);
  // Rule 4 binding: 16 bpp (tile 256 x 128 elements, slot 0 at x 128) 128 x 16384, 15 levels, compressible: max 11, first 4; level 4
  // is 8 x 1024 (too tall), level 7 is 1 x 128 -> fits at 7. Without compression (15 tail levels): also 7.
  d = color2d(128, 16384, 16, 15);
  d.compressible = true;
  CHECK(choose_miptail_start(d, Tiling::Tile64) == 7);
  // A one-level surface that fits: start 0. One that does not: no tail.
  CHECK(choose_miptail_start(color2d(16, 16, 32), Tiling::Tile64) == 0);
  CHECK(choose_miptail_start(color2d(1000, 600, 32), Tiling::Tile64) == 1);
  // Rule 1: no tail for other tilings, multisampling, planar YUV, software detiling.
  CHECK(choose_miptail_start(color2d(256, 256, 32, 9), Tiling::Tile4) == 9);
  SurfaceDesc p = color2d(256, 256, 32, 9);
  p.planar_yuv = true;
  CHECK(choose_miptail_start(p, Tiling::Tile64) == 9);
  p.planar_yuv = false;
  p.software_detile = true;
  CHECK(choose_miptail_start(p, Tiling::Tile64) == 9);
  SurfaceDesc ms = color2d(16, 16, 32);
  ms.samples = 4;
  CHECK(choose_miptail_start(ms, Tiling::Tile64) == 1);
  // 3D: 32 bpp tile 32 x 32 x 16 elements, slot 0 at x 16: 64 x 64 x 64, 7 levels -> level 2 (16 x 16 x 16).
  SurfaceDesc v = color2d(64, 64, 32, 7);
  v.dim = SurfaceDim::D3;
  v.depth = 64;
  CHECK(choose_miptail_start(v, Tiling::Tile64) == 2);
}

void test_layout_tile4() {
  SurfaceDesc d = color2d(256, 256, 32, 9);
  SurfaceLayout l;
  CHECK(calc_layout(d, Tiling::Tile4, &l) == LayoutStatus::Ok);
  CHECK(l.alignment.width == 8 && l.alignment.height == 4 && l.miptail_start == 9 && l.miptail_field == kNoMipTail);
  CHECK(l.slice_width == 256 && l.slice_height == 388);   // max(256 + 128, 256 + 64 + 32 + 16 + 8 + 4 + 4 + 4)
  CHECK(l.array_pitch_rows == 388 && l.qpitch_field == 97 && l.slices == 1);
  CHECK(l.row_pitch == 1024 && l.total_rows == 388 && l.size == 8ull * 13 * 4096);
  CHECK(l.halign_code == 1 && l.valign_code == 1);   // 32 bytes, 4 rows
  CHECK(level_offset(d, l, 0).value().x == 0 && level_offset(d, l, 1).value().y == 256 && level_offset(d, l, 1).value().x == 0);
  CHECK(level_offset(d, l, 2).value().x == 128 && level_offset(d, l, 2).value().y == 256);
  CHECK(level_offset(d, l, 3).value().x == 128 && level_offset(d, l, 3).value().y == 320);
  CHECK(level_offset(d, l, 8).value().y == 384 && !level_offset(d, l, 9));
  CHECK(element_offset(d, l, 0, 0, 0, 0, 5, 3).value() == 116);
  // Level 1, element (0, 0) at row 256: tile row 8, 8 tiles per row.
  CHECK(element_offset(d, l, 1, 0, 0, 0, 0, 0).value() == 8ull * 8 * 4096);
  CHECK(!element_offset(d, l, 1, 0, 0, 0, 128, 0) && !element_offset(d, l, 0, 1, 0, 0, 0, 0));
  // An array of 3: QPitch 388 rows.
  d.array_layers = 3;
  CHECK(calc_layout(d, Tiling::Tile4, &l) == LayoutStatus::Ok && l.slices == 3 && l.total_rows == 3 * 388);
  CHECK(element_offset(d, l, 0, 2, 0, 0, 0, 0).value() == (2ull * 388 / 32) * 8 * 4096 + tile_offset(*tile_swizzle(Tiling::Tile4, 32, 1, false), 0, (2 * 388) % 32, 0, 0));
  // Compressible: 8-row alignment.
  d.compressible = true;
  CHECK(calc_layout(d, Tiling::Tile4, &l) == LayoutStatus::Ok && l.valign_code == 2 && l.alignment.height == 8);
  // One level, one slice: 128 bytes by 4 rows whatever the alignment.
  CHECK(calc_layout(color2d(100, 100, 32), Tiling::Tile4, &l) == LayoutStatus::Ok && l.halign_code == 3 && l.valign_code == 1);
  // 3D Tile4: every depth slice is an array slice, the pitch rounded up to the tile height.
  SurfaceDesc v = color2d(64, 64, 32, 3);
  v.dim = SurfaceDim::D3;
  v.depth = 8;
  CHECK(calc_layout(v, Tiling::Tile4, &l) == LayoutStatus::Ok);
  CHECK(l.slice_height == 96 && l.array_pitch_rows == 96 && l.slices == 8 && l.qpitch_field == 24);
  CHECK(element_offset(v, l, 0, 0, 5, 0, 0, 0).value() == (5ull * 96 / 32) * (256 / 128) * 4096);
  CHECK(!element_offset(v, l, 1, 0, 4, 0, 0, 0));   // level 1 has 4 slices
  // 24 bpp: linear alignment 128 x 4 in elements, field in elements.
  CHECK(calc_layout(color2d(64, 64, 24, 2), Tiling::Linear, &l) == LayoutStatus::Ok && l.halign_code == 3 && l.row_pitch == 128 * 3);
  CHECK(calc_layout(color2d(64, 64, 24, 2), Tiling::Tile4, &l) == LayoutStatus::Ok && l.halign_code == 0);
}

void test_layout_tile64() {
  SurfaceLayout l;
  SurfaceDesc d = color2d(1000, 600, 32);
  CHECK(calc_layout(d, Tiling::Tile64, &l) == LayoutStatus::Ok);
  CHECK(l.slice_width == 1024 && l.slice_height == 640 && l.row_pitch == 4096 && l.size == 8ull * 5 * 65536);
  CHECK(l.halign_code == 3 && l.valign_code == 1 && l.miptail_field == kNoMipTail);
  // Mip tail: 256 x 256, 9 levels, tail from level 2.
  d = color2d(256, 256, 32, 9);
  CHECK(calc_layout(d, Tiling::Tile64, &l) == LayoutStatus::Ok && l.miptail_start == 2 && l.miptail_field == 2);
  CHECK(l.slice_width == 256 && l.slice_height == 384);
  const LevelOffset o5 = level_offset(d, l, 5).value();   // level 2's place (128, 256) + slot 3 (0, 32)
  CHECK(o5.x == 128 && o5.y == 288);
  const LevelOffset o2 = level_offset(d, l, 2).value();   // slot 0: (64, 0)
  CHECK(o2.x == 192 && o2.y == 256);
  // Distinct levels of the tail never share an element.
  std::set<uint64_t> used;
  bool unique = true;
  for (uint32_t level = 2; level < 9; ++level) {
    const uint32_t size = 256 >> level;
    for (uint32_t y = 0; y < size; ++y)
      for (uint32_t x = 0; x < size; ++x) unique = unique && used.insert(element_offset(d, l, level, 0, 0, 0, x, y).value()).second;
  }
  CHECK(unique);
  // Multisampled colour: samples in the swizzle, one slice per layer.
  SurfaceDesc ms = color2d(300, 200, 32);
  ms.samples = 4;
  ms.array_layers = 2;
  CHECK(calc_layout(ms, Tiling::Tile64, &l) == LayoutStatus::Ok && l.msaa == MsaaLayout::Array && l.tile.samples == 4 && l.slices == 2);
  CHECK(l.alignment.width == 64 && l.alignment.height == 64 && l.row_pitch == 5 * 256);   // tile 256 bytes x 64 rows x 4 samples
  CHECK(element_offset(ms, l, 0, 0, 0, 1, 0, 0).value() == 1u << 8);   // 4 samples 32 bpp: s0 is bit 8
  std::set<uint64_t> seen;
  bool distinct = true;
  for (uint32_t s = 0; s < 4; ++s)
    for (uint32_t y = 0; y < 70; y += 7)
      for (uint32_t x = 0; x < 300; x += 13) distinct = distinct && seen.insert(element_offset(ms, l, 0, 1, 0, s, x, y).value()).second;
  CHECK(distinct);
  // 3D Tile64: depth in the swizzle; 64 deep with a 16-deep tile -> 4 slices.
  SurfaceDesc v = color2d(64, 64, 32);
  v.dim = SurfaceDim::D3;
  v.depth = 64;
  CHECK(calc_layout(v, Tiling::Tile64, &l) == LayoutStatus::Ok);
  CHECK(l.alignment.depth == 16 && l.slices == 4 && l.array_pitch_rows == 64 && l.row_pitch == 2 * 128);
  CHECK(element_offset(v, l, 0, 0, 3, 0, 0, 0).value() == ((1u << 8) | (1u << 9)));   // r0 bit 8, r1 bit 9
  CHECK(element_offset(v, l, 0, 0, 16, 0, 0, 0).value() == 2ull * 2 * 65536);         // slice 1: 64 rows = 2 tile rows of 2 tiles
}

void test_multisample_depth_and_aux() {
  SurfaceLayout l;
  SurfaceDesc z = color2d(100, 50, 32);
  z.usage = su::kDepth;
  z.samples = 4;
  CHECK(msaa_layout(z) == MsaaLayout::Interleaved && interleaved_grid(8).width == 4 && interleaved_grid(8).height == 2);
  CHECK(interleaved_grid(16).height == 4 && interleaved_grid(2).height == 1 && interleaved_grid(1).width == 1);
  CHECK(calc_layout(z, Tiling::Tile4, &l) == LayoutStatus::Ok);
  CHECK(l.slice_width == 200 && l.slice_height == 100 && l.slices == 1 && l.tile.samples == 1);
  CHECK(element_offset(z, l, 0, 0, 0, 0, 199, 99).has_value() && !element_offset(z, l, 0, 0, 0, 1, 0, 0));
  // Compressible depth: the array pitch is a multiple of 8 rows.
  SurfaceDesc za = color2d(64, 50, 32);
  za.usage = su::kDepth;
  za.array_layers = 2;
  za.compressible = true;
  CHECK(calc_layout(za, Tiling::Tile4, &l) == LayoutStatus::Ok && l.array_pitch_rows == 56 && l.qpitch_field == 14);
  za.compressible = false;
  CHECK(calc_layout(za, Tiling::Tile4, &l) == LayoutStatus::Ok && l.array_pitch_rows == 52);

  // HiZ of a 1920 x 1080 depth surface: 240 x 135 blocks, aligned 2 x 2 -> 240 x 136; 15 tiles across of 128 bytes.
  SurfaceDesc depth = color2d(1920, 1080, 32);
  depth.usage = su::kDepth;
  depth.samples = 4;
  const SurfaceDesc h = hiz_desc(depth).value();
  CHECK(h.samples == 1 && h.bpb == 128 && h.block_width == 8 && h.width == 1920);
  CHECK(calc_layout(h, Tiling::HiZ, &l) == LayoutStatus::Ok);
  CHECK(l.slice_width == 240 && l.slice_height == 136 && l.row_pitch == 15 * 128 && l.size == 15ull * 9 * 4096);
  const HizCommandFields f = hiz_command_fields(l).value();
  CHECK(f.pitch_minus_1 == 1919 && f.tiled_mode == 3 && f.qpitch == 34);
  CHECK(calc_layout(h, Tiling::Tile4, &l) == LayoutStatus::TilingNotAllowed);
  SurfaceDesc s = depth;
  s.usage = su::kStencil;
  CHECK(!hiz_desc(s) && !hiz_desc(color2d(8, 8, 32)));
  SurfaceLayout not_hiz;
  CHECK(!hiz_command_fields(not_hiz));

  // MCS: 8 samples -> 32 bits per pixel; Tile4 at 128 bytes x 4 rows.
  CHECK(mcs_bits_per_pixel(2) == 8 && mcs_bits_per_pixel(4) == 8 && mcs_bits_per_pixel(8) == 32 && mcs_bits_per_pixel(16) == 64 &&
        mcs_bits_per_pixel(1) == 0);
  SurfaceDesc ms = color2d(300, 201, 32);
  ms.samples = 8;
  SurfaceLayout ml;
  CHECK(calc_layout(ms, Tiling::Tile64, &ml) == LayoutStatus::Ok);
  const SurfaceDesc m = mcs_desc(ms, ml).value();
  CHECK(m.bpb == 32 && m.samples == 1 && m.width == 300 && m.height == 224 && m.usage == su::kMcs);   // 201 rounded to the 32-row tile (8 samples, 32 bpp)
  CHECK(calc_layout(m, Tiling::Tile4, &l) == LayoutStatus::Ok && l.alignment.width == 32 && l.alignment.height == 4);
  CHECK(!mcs_desc(color2d(8, 8, 32), ml) && !mcs_desc(z, ml));
}

void test_refusals() {
  SurfaceLayout l;
  SurfaceDesc d = color2d(64, 64, 32);
  d.samples = 3;
  CHECK(calc_layout(d, Tiling::Tile64, &l) == LayoutStatus::BadDesc);
  d = color2d(64, 64, 32, 8);   // 7 levels at most
  CHECK(calc_layout(d, Tiling::Tile4, &l) == LayoutStatus::BadDesc);
  d = color2d(64, 64, 32, 2);
  d.samples = 4;
  CHECK(calc_layout(d, Tiling::Tile64, &l) == LayoutStatus::BadDesc);   // multisampled with levels
  d = color2d(64, 64, 12);
  CHECK(calc_layout(d, Tiling::Tile4, &l) == LayoutStatus::BadDesc);
  d = color2d(0, 64, 32);
  CHECK(calc_layout(d, Tiling::Tile4, &l) == LayoutStatus::BadDesc);
  d = color2d(64, 64, 32);
  d.dim = SurfaceDim::D3;
  d.depth = 4;
  d.array_layers = 2;
  CHECK(calc_layout(d, Tiling::Tile4, &l) == LayoutStatus::BadDesc);
  d = color2d(64, 64, 32);
  d.samples = 4;
  CHECK(calc_layout(d, Tiling::Tile4, &l) == LayoutStatus::TilingNotAllowed);
  CHECK(calc_layout(color2d(64, 64, 32), Tiling::X, &l) == LayoutStatus::NoAlignment);
  // QPitch that does not fit 15 bits with more than one slice: 16-sample depth, 65536 rows high (x 4).
  SurfaceDesc z = color2d(64, 65536, 32);
  z.usage = su::kDepth;
  z.samples = 16;
  z.array_layers = 2;
  CHECK(calc_layout(z, Tiling::Tile4, &l) == LayoutStatus::FieldOverflow);
  z.array_layers = 1;
  CHECK(calc_layout(z, Tiling::Tile4, &l) == LayoutStatus::Ok && l.qpitch_field == 0);
  CHECK(layout_status_name(LayoutStatus::FieldOverflow)[0] != 0 && layout_status_name(static_cast<LayoutStatus>(42))[0] == 'u');
  // Bit flips of a valid description never crash and give a consistent answer.
  const SurfaceDesc base = color2d(256, 128, 32, 4);
  for (uint32_t bit = 0; bit < 32; ++bit) {
    SurfaceDesc f = base;
    f.width ^= 1u << bit;
    const LayoutStatus st = calc_layout(f, Tiling::Tile4, &l);
    CHECK(st == LayoutStatus::Ok || st == LayoutStatus::BadDesc);
    if (st == LayoutStatus::Ok) CHECK(l.size >= uint64_t{l.row_pitch} * l.slice_height);
    f = base;
    f.levels ^= 1u << bit;
    (void)calc_layout(f, Tiling::Tile64, &l);
    f = base;
    f.bpb ^= 1u << bit;
    (void)calc_layout(f, Tiling::Tile64, &l);
  }
}

}  // namespace

int main() {
  test_tables();
  test_tiling_and_alignment();
  test_miptail();
  test_layout_tile4();
  test_layout_tile64();
  test_multisample_depth_and_aux();
  test_refusals();
  if (g_failed != 0) {
    printf("IntelXe2SurfaceTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2SurfaceTest: all checks passed\n");
  return 0;
}
