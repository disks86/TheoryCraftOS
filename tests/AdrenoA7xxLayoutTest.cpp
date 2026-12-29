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

// The surface and GMEM layouts of the A7xx 3D device (docs/Hardware/Qualcomm/AdrenoA6xx.md 9.4, 9.5, 11.3, AdrenoA7xx.md 11.4), the generated
// format table (AdrenoA6xx.Formats.md) and the texture and sampler descriptors (AdrenoA6xx.CpAndDescriptors.md): pitches, row and base alignment,
// the linear fallback and tile-all, the TILE6_3 address swizzle against values worked out by hand from 9.4 and as a bijection over whole
// surfaces, the UBWC metadata layout (blocks, pitches, rows, slices, layers, worked by hand and as invariants over many sizes), the bin layout of
// 11.3 (one bin, the 1080p case worked by hand, bins that alignment rounds back, page alignment, no fit), every refusal, and descriptor fields.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <set>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxLayout.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kA730 = 0x07030001, kA750 = 0x43051401, kA702 = 0x07000200;

const ChipConfig& chip(uint32_t id) {
  const Identity identity = identify_chip_id(id);
  if (identity.chip == nullptr) {
    printf("no chip %08x\n", id);
    abort();
  }
  return *identity.chip;
}

SurfaceLayout layout_of(uint32_t w, uint32_t h, uint32_t cpp, bool tiled, uint32_t levels = 1, bool depth = false, bool r8g8 = false) {
  SurfaceInput in;
  in.width = w;
  in.height = h;
  in.bytes_per_pixel = cpp;
  in.tiled = tiled;
  in.levels = levels;
  in.depth_stencil = depth;
  in.r8g8 = r8g8;
  SurfaceLayout out;
  const LayoutStatus s = surface_layout(in, &out);
  if (s != LayoutStatus::Ok) printf("layout %ux%u cpp %u: %s\n", w, h, cpp, layout_status_name(s));
  return out;
}

void test_pitches() {
  // Linear: pitchalign = cpp_shift, A = pitchalign + 6.
  SurfaceLayout l = layout_of(100, 50, 4, false);
  CHECK_EQ(l.pitchalign, 2);
  CHECK_EQ(l.level[0].pitch, 512);   // align(400, 256)
  CHECK_EQ(l.level[0].tile_mode, kTile6Linear);
  CHECK_EQ(l.base_align, 64);
  // Tiled cpp 4: pitchalign 2, rows aligned to 16, last level's rows to 4 (already).
  l = layout_of(100, 50, 4, true);
  CHECK_EQ(l.pitchalign, 2);
  CHECK_EQ(l.level[0].pitch, 512);
  CHECK_EQ(l.level[0].rows, 64);
  CHECK_EQ(l.level[0].size, 512 * 64);
  CHECK_EQ(l.base_align, 4096);
  CHECK_EQ(l.tile_mode(), kTile6_3);
  // Tiled cpp 1: pitchalign 1 (A = 7), rows aligned to 32.
  l = layout_of(100, 50, 1, true);
  CHECK_EQ(l.pitchalign, 1);
  CHECK_EQ(l.level[0].pitch, 128);
  CHECK_EQ(l.level[0].rows, 64);
  // Tiled cpp 2: pitchalign 2; R8G8 aligns like cpp 1.
  l = layout_of(100, 50, 2, true);
  CHECK_EQ(l.pitchalign, 2);
  CHECK_EQ(l.level[0].pitch, 256);
  CHECK_EQ(l.level[0].rows, 64);
  l = layout_of(100, 50, 2, true, 1, false, true);
  CHECK_EQ(l.pitchalign, 1);
  CHECK_EQ(l.level[0].rows, 64);
  // cpp 16: pitchalign 4 (A = 10).
  l = layout_of(10, 10, 16, false);
  CHECK_EQ(l.level[0].pitch, 1024);
}

void test_levels() {
  // 64 x 64 cpp 4 with 7 levels: levels of width 16 or more are tiled, narrower ones linear; pitches of every level aligned to 2^A.
  SurfaceLayout l = layout_of(64, 64, 4, true, 7);
  CHECK_EQ(l.levels, 7);
  CHECK_EQ(l.level[0].pitch, 256);
  CHECK_EQ(l.level[1].pitch, 256);   // align(128, 256)
  CHECK_EQ(l.level[2].width, 16);
  CHECK_EQ(l.level[2].tile_mode, kTile6_3);
  CHECK_EQ(l.level[3].width, 8);
  CHECK_EQ(l.level[3].tile_mode, kTile6Linear);
  CHECK(!l.tile_all);
  for (uint32_t i = 1; i < 7; ++i) CHECK(l.level[i].offset == l.level[i - 1].offset + l.level[i - 1].size);
  CHECK_EQ(l.size, l.level[6].offset + l.level[6].size);
  // The last level's rows are aligned to 4.
  CHECK_EQ(l.level[6].rows % 4, 0);
  // Depth: tile all, every level tiled even when narrow.
  l = layout_of(64, 64, 4, false, 7, true);
  CHECK(l.tile_all);
  for (uint32_t i = 0; i < 7; ++i) CHECK_EQ(l.level[i].tile_mode, kTile6_3);
  // A colour image narrower than 16 is linear throughout; a depth one stays tiled.
  CHECK_EQ(layout_of(8, 8, 4, true).tile_mode(), kTile6Linear);
  CHECK_EQ(layout_of(8, 8, 4, true, 1, true).tile_mode(), kTile6_3);
}

void test_refusals() {
  SurfaceInput in;
  SurfaceLayout out;
  in.width = 0;
  in.height = 4;
  in.bytes_per_pixel = 4;
  CHECK(surface_layout(in, &out) == LayoutStatus::BadArgument);
  in.width = 4;
  in.bytes_per_pixel = 0;
  CHECK(surface_layout(in, &out) == LayoutStatus::BadArgument);
  in.bytes_per_pixel = 4;
  in.samples = 3;
  CHECK(surface_layout(in, &out) == LayoutStatus::BadArgument);
  in.samples = 1;
  in.levels = 4;   // 4 x 4 has 3 levels
  CHECK(surface_layout(in, &out) == LayoutStatus::BadArgument);
  in.levels = 0;
  CHECK(surface_layout(in, &out) == LayoutStatus::BadArgument);
  in.levels = 1;
  in.width = 0x4001;
  CHECK(surface_layout(in, &out) == LayoutStatus::TooLarge);
  in.width = 4;
  CHECK(surface_layout(in, &out) == LayoutStatus::Ok);
  uint32_t w = 0, h = 0;
  CHECK(tile_block(4, false, &w, &h) && w == 16 && h == 4);
  CHECK(tile_block(1, false, &w, &h) && w == 32 && h == 8);
  CHECK(tile_block(2, true, &w, &h) && w == 16 && h == 8);
  CHECK(tile_block(2, false, &w, &h) && w == 32 && h == 4);
  CHECK(tile_block(16, false, &w, &h) && w == 4 && h == 4);
  CHECK(tile_block(64, false, &w, &h) && w == 2 && h == 2);
  CHECK(!tile_block(3, false, &w, &h));
  CHECK(!tile_block(128, false, &w, &h));
}

void test_swizzle() {
  // cpp 4, 64 x 32: block 16 x 4, pitch 256, stride = 256 / (4 * 16 * 4) = 1.
  const SurfaceLayout l = layout_of(64, 32, 4, true);
  const TileSwizzle four{false, 0, 0};
  uint64_t o = 0;
  // Inside a block: bit 0 x0, bit 1 y0, bit 2 x1, bit 3 y1, bits 4-5 x2, x3.
  CHECK(pixel_offset(l, four, 0, 1, 0, &o) && o == 1 * 4);
  CHECK(pixel_offset(l, four, 0, 0, 1, &o) && o == 2 * 4);
  CHECK(pixel_offset(l, four, 0, 2, 0, &o) && o == 4 * 4);
  CHECK(pixel_offset(l, four, 0, 0, 2, &o) && o == 8 * 4);
  CHECK(pixel_offset(l, four, 0, 4, 0, &o) && o == 16 * 4);
  CHECK(pixel_offset(l, four, 0, 15, 3, &o) && o == 63 * 4);
  // Blocks: x term of bx 1 is 0b111, y term of by 1 is 0b110, bx 2 gives 0b010 ^ 0b1000.
  CHECK(pixel_offset(l, four, 0, 16, 0, &o) && o == 7 * 256);
  CHECK(pixel_offset(l, four, 0, 0, 4, &o) && o == 6 * 256);
  CHECK(pixel_offset(l, four, 0, 16, 4, &o) && o == (7 ^ 6) * 256);
  CHECK(pixel_offset(l, four, 0, 32, 0, &o) && o == 10 * 256);
  CHECK(pixel_offset(l, four, 0, 0, 8, &o) && o == 3 * 256);    // by 2: ((by >> 1) & 1) * 0b011
  // by 4 is the next row of macrotiles: stride * 4096.
  CHECK(pixel_offset(l, four, 0, 0, 16, &o) && o == 4096);
  // 8-channel: bx 4 adds (bx & 0b110) = 4 to 16.
  const SurfaceLayout wide = layout_of(256, 16, 4, true);
  CHECK(pixel_offset(wide, four, 0, 64, 0, &o) && o == 16 * 256);
  const TileSwizzle eight{true, 0, 0};
  CHECK(pixel_offset(wide, eight, 0, 64, 0, &o) && o == 20 * 256);
  // Outside the surface or level.
  CHECK(!pixel_offset(l, four, 0, 64, 0, &o));
  CHECK(!pixel_offset(l, four, 0, 0, 32, &o));
  CHECK(!pixel_offset(l, four, 1, 0, 0, &o));
  // Linear: y * pitch + x * cpp.
  const SurfaceLayout lin = layout_of(100, 10, 4, false);
  CHECK(pixel_offset(lin, four, 0, 3, 2, &o) && o == 2 * 512 + 12);
}

// Every pixel of a tiled surface lands on a distinct cpp-aligned offset inside the level.
void check_bijection(uint32_t w, uint32_t h, uint32_t cpp, const TileSwizzle& swizzle, bool r8g8 = false) {
  const SurfaceLayout l = layout_of(w, h, cpp, true, 1, false, r8g8);
  std::set<uint64_t> seen;
  bool ok = true;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      uint64_t o = 0;
      if (!pixel_offset(l, swizzle, 0, x, y, &o) || o % cpp != 0 || o + cpp > l.level[0].size || !seen.insert(o).second) ok = false;
    }
  if (!ok) printf("bijection %ux%u cpp %u eight %d hbb %u levels %u\n", w, h, cpp, swizzle.eight_channel, swizzle.highest_bank_bit, swizzle.levels);
  CHECK(ok);
}

void test_bijection() {
  for (uint32_t cpp : {1u, 2u, 4u, 8u, 16u}) {
    check_bijection(256, 64, cpp, {false, 0, 0});
    check_bijection(256, 64, cpp, {true, 0, 0});
    check_bijection(1024, 64, cpp, {false, 16, 7});
    check_bijection(1024, 64, cpp, {true, 15, 7});
  }
  check_bijection(96, 40, 4, {false, 0, 0});
  check_bijection(128, 32, 2, {false, 14, 7}, true);
}

UbwcInput ubwc_in(uint32_t w, uint32_t h, uint32_t bpp, uint32_t levels = 1, uint32_t layers = 1) {
  UbwcInput in;
  in.surface.width = w;
  in.surface.height = h;
  in.surface.bytes_per_pixel = bpp;
  in.surface.levels = levels;
  in.layers = layers;
  return in;
}

void test_ubwc() {
  uint32_t w = 0, h = 0;
  // The blocks of 9.4.
  CHECK(ubwc_block(1, 1, false, &w, &h) && w == 16 && h == 4);
  CHECK(ubwc_block(2, 1, false, &w, &h) && w == 16 && h == 4);
  CHECK(ubwc_block(4, 1, false, &w, &h) && w == 16 && h == 4);
  CHECK(ubwc_block(8, 1, false, &w, &h) && w == 8 && h == 4);
  CHECK(ubwc_block(16, 1, false, &w, &h) && w == 4 && h == 4);
  CHECK(ubwc_block(32, 1, false, &w, &h) && w == 4 && h == 2);
  CHECK(ubwc_block(2, 1, true, &w, &h) && w == 16 && h == 8);
  CHECK(ubwc_block(2, 2, false, &w, &h) && w == 8 && h == 4);
  CHECK(ubwc_block(1, 4, false, &w, &h) && w == 4 && h == 4);
  CHECK(ubwc_block(2, 8, false, &w, &h) && w == 4 && h == 2);
  CHECK(!ubwc_block(64, 1, false, &w, &h));
  CHECK(!ubwc_block(3, 1, false, &w, &h));
  CHECK(!ubwc_block(4, 2, false, &w, &h));   // 9.4 gives no multisampled block above 2 bytes per sample
  CHECK(!ubwc_block(2, 3, false, &w, &h));
  CHECK(!ubwc_block(4, 1, true, &w, &h));

  // 100 x 50, 4 bytes, one level (worked by hand): 7 blocks across -> pitch 64, 13 rows -> 16, 1 KiB -> one 4 KiB slice; the pixels after it,
  // tiled (pitch 512, 64 rows).
  UbwcLayout u;
  CHECK(ubwc_layout(ubwc_in(100, 50, 4), &u) == LayoutStatus::Ok);
  CHECK_EQ(u.block_w, 16);
  CHECK_EQ(u.block_h, 4);
  CHECK_EQ(u.level[0].meta_pitch, 64);
  CHECK_EQ(u.level[0].meta_rows, 16);
  CHECK_EQ(u.level[0].meta_size, 4096);
  CHECK_EQ(u.meta_layer_size, 4096);
  CHECK_EQ(u.meta_size, 4096);
  CHECK_EQ(u.pixels.level[0].pitch, 512);
  CHECK_EQ(u.pixels.level[0].rows, 64);
  CHECK_EQ(u.pixels.tile_mode(), kTile6_3);
  CHECK_EQ(u.size, 4096 + 512 * 64);
  // 1920 x 1080: 120 blocks -> 128, 270 rows -> 272, 34816 bytes -> 36864.
  CHECK(ubwc_layout(ubwc_in(1920, 1080, 4), &u) == LayoutStatus::Ok);
  CHECK_EQ(u.level[0].meta_pitch, 128);
  CHECK_EQ(u.level[0].meta_rows, 272);
  CHECK_EQ(u.level[0].meta_size, 36864);
  // Mip levels: 100 x 50 rounds to 128 x 64, rows align to 64; three levels of one 4 KiB slice each; three layers' metadata before the pixels.
  CHECK(ubwc_layout(ubwc_in(100, 50, 4, 3, 3), &u) == LayoutStatus::Ok);
  for (uint32_t i = 0; i < 3; ++i) {
    CHECK_EQ(u.level[i].meta_pitch, 64);
    CHECK_EQ(u.level[i].meta_rows, 64);
    CHECK_EQ(u.level[i].meta_offset, i * 4096u);
    CHECK_EQ(u.level[i].meta_size, 4096);
  }
  CHECK_EQ(u.meta_layer_size, 3 * 4096);
  CHECK_EQ(u.meta_size, 9 * 4096);
  CHECK_EQ(u.size, 9 * 4096 + 3 * u.pixels.size);
  // Every level of a UBWC surface is tiled, the narrow ones too.
  CHECK(ubwc_layout(ubwc_in(64, 64, 4, 7), &u) == LayoutStatus::Ok);
  for (uint32_t i = 0; i < 7; ++i) CHECK_EQ(u.pixels.level[i].tile_mode, kTile6_3);
  CHECK(u.pixels.tile_all);
  // 8 bytes: 8 x 4 blocks. 300 x 20 -> 38 blocks -> 64, 5 rows -> 16.
  CHECK(ubwc_layout(ubwc_in(300, 20, 8), &u) == LayoutStatus::Ok);
  CHECK_EQ(u.block_w, 8);
  CHECK_EQ(u.level[0].meta_pitch, 64);
  CHECK_EQ(u.level[0].meta_rows, 16);

  // Not compressible.
  CHECK(ubwc_layout(ubwc_in(8, 64, 4), &u) == LayoutStatus::NoUbwc);      // narrower than 16
  CHECK(ubwc_layout(ubwc_in(64, 64, 64), &u) == LayoutStatus::NoUbwc);    // no block for 64 bytes
  CHECK(ubwc_layout(ubwc_in(64, 64, 3), &u) == LayoutStatus::NoUbwc);     // not a power of two
  UbwcInput volume = ubwc_in(64, 64, 4, 2, 4);
  volume.volume = true;
  CHECK(ubwc_layout(volume, &u) == LayoutStatus::NoUbwc);
  volume.surface.levels = 1;
  CHECK(ubwc_layout(volume, &u) == LayoutStatus::Ok);
  UbwcInput msaa = ubwc_in(64, 64, 4);
  msaa.surface.samples = 2;
  CHECK(ubwc_layout(msaa, &u) == LayoutStatus::NoUbwc);
  msaa.surface.bytes_per_pixel = 2;
  CHECK(ubwc_layout(msaa, &u) == LayoutStatus::Ok);
  CHECK_EQ(u.block_w, 8);
  // Refused.
  CHECK(ubwc_layout(ubwc_in(64, 64, 4, 1, 0), &u) == LayoutStatus::BadArgument);
  CHECK(ubwc_layout(ubwc_in(64, 64, 4, 1, kMaxUbwcLayers + 1), &u) == LayoutStatus::BadArgument);
  CHECK(ubwc_layout(ubwc_in(0, 64, 4), &u) == LayoutStatus::BadArgument);
  CHECK(ubwc_layout(ubwc_in(64, 64, 4, 8), &u) == LayoutStatus::BadArgument);   // 64 x 64 has 7 levels
  CHECK(ubwc_layout(ubwc_in(0x4001, 64, 4), &u) == LayoutStatus::TooLarge);

  // Invariants over many sizes: metadata slices 4 KiB aligned and back to back, each holding a byte per block, the totals consistent.
  bool ok = true;
  for (uint32_t bpp : {1u, 2u, 4u, 8u, 16u, 32u})
    for (uint32_t width = 16; width < 700; width += 37)
      for (uint32_t height = 1; height < 300; height += 29)
        for (uint32_t levels : {1u, 3u}) {
          const uint32_t largest = width > height ? width : height;
          if (levels > 32 - static_cast<uint32_t>(__builtin_clz(largest))) continue;
          if (ubwc_layout(ubwc_in(width, height, bpp, levels, 2), &u) != LayoutStatus::Ok) {
            ok = false;
            continue;
          }
          uint64_t next = 0;
          for (uint32_t i = 0; i < levels; ++i) {
            const UbwcLevel& lv = u.level[i];
            ok &= lv.meta_offset == next && lv.meta_offset % 4096 == 0 && lv.meta_size % 4096 == 0 && lv.meta_pitch % 64 == 0;
            ok &= uint64_t{lv.meta_pitch} * u.block_w >= u.pixels.level[i].width && uint64_t{lv.meta_rows} * u.block_h >= u.pixels.level[i].height;
            ok &= lv.meta_size >= uint64_t{lv.meta_pitch} * lv.meta_rows;
            next += lv.meta_size;
          }
          ok &= u.meta_layer_size == next && u.meta_size == 2 * next && u.size == u.meta_size + 2 * u.pixels.size;
        }
  CHECK(ok);
}

void test_formats() {
  Optional<FormatCodes> f = find_format(StringView("B8G8R8A8_UNORM"));
  CHECK(f.has_value() && f->color == kFmt8888Unorm && f->texture == kFmt8888Unorm && f->swap == kSwapWxyz);
  f = find_format(StringView("R8G8B8A8_UNORM"));
  CHECK(f.has_value() && f->color == kFmt8888Unorm && f->vertex == kFmt8888Unorm && f->swap == kSwapWzyx);
  f = find_format(StringView("Z32_FLOAT"));
  CHECK(f.has_value() && f->color == kFmt32Float && f->vertex == kFmtNone);
  f = find_format(StringView("S8_UINT"));
  CHECK(f.has_value() && f->color == kFmt8Uint);
  CHECK(!find_format(StringView("NOT_A_FORMAT")).has_value());
  CHECK(!find_format(StringView("")).has_value());
}

void test_gmem() {
  const ChipConfig& a730 = chip(kA730);
  uint32_t usable = 0;
  CHECK(gmem_usable_bytes(a730, &usable));
  CcuLayout ccu;
  CHECK(ccu_layout(a730, true, &ccu));
  CHECK_EQ(usable, ccu.free_bytes);
  CHECK(usable < a730.gmem_bytes);
  CHECK(!gmem_usable_bytes(chip(kA702), &usable));

  // One bin: 256 x 256, colour and depth of 4 bytes.
  GmemInput in;
  in.width = 256;
  in.height = 256;
  in.buffers = 2;
  in.buffer_cpp[0] = 4;
  in.buffer_cpp[1] = 4;
  CHECK(gmem_usable_bytes(a730, &in.usable_bytes));
  GmemLayout g;
  CHECK(gmem_layout(a730, in, &g) == LayoutStatus::Ok);
  CHECK_EQ(g.bins(), 1);
  CHECK_EQ(g.bin_w, 256);
  CHECK_EQ(g.bin_h, 256);
  CHECK_EQ(g.page_align, a730.ccus * 4096u);
  CHECK_EQ(g.base[0], 0);
  CHECK_EQ(g.base[1], 256 * 256 * 4);
  CHECK_EQ(g.end, 2 * 256 * 256 * 4);

  // 1920 x 1080 (worked by hand from 11.3 with the A730's 64 x 32 alignment, 1024 maxima and 2 MiB - 32 KiB usable): 2 x 2 bins of 960 x 544
  // do not fit, 2 x 3 neither, 3 x 3 of 640 x 384 does, and neither neighbour (2 x 4, 4 x 2) fits.
  in.width = 1920;
  in.height = 1080;
  CHECK(gmem_layout(a730, in, &g) == LayoutStatus::Ok);
  CHECK_EQ(g.nbins_x, 3);
  CHECK_EQ(g.nbins_y, 3);
  CHECK_EQ(g.bin_w, 640);
  CHECK_EQ(g.bin_h, 384);
  CHECK_EQ(g.base[1], 640 * 384 * 4);
  CHECK(g.end <= in.usable_bytes);
  // Page alignment: a 1-byte stencil buffer after an odd-sized colour.
  in.width = 100;
  in.height = 100;
  in.buffers = 3;
  in.buffer_cpp[2] = 1;
  CHECK(gmem_layout(a730, in, &g) == LayoutStatus::Ok);
  for (uint32_t i = 0; i < 3; ++i) CHECK_EQ(g.base[i] % g.page_align, 0);
  CHECK(g.base[1] >= g.bin_w * g.bin_h * 4);
  CHECK(g.base[2] >= g.base[1] + g.bin_w * g.bin_h * 4);
  CHECK_EQ(g.bin_w % a730.tile_align_w, 0);
  CHECK_EQ(g.bin_h % a730.tile_align_h, 0);
  // The A750 (attribute buffer carve-out) also lays out.
  in.usable_bytes = 0;
  CHECK(gmem_usable_bytes(chip(kA750), &in.usable_bytes));
  CHECK(gmem_layout(chip(kA750), in, &g) == LayoutStatus::Ok);
  // A bin count that alignment rounds back to the same bins (100 rows in 3 bins of the 32-row unit are 2 bins of 64) must not stop the
  // search: 64 x 100 with room for one 64 x 32 bin ends at 1 x 4 bins.
  {
    GmemInput one;
    one.width = 64;
    one.height = 100;
    one.buffers = 1;
    one.buffer_cpp[0] = 4;
    one.usable_bytes = 64 * 32 * 4;
    GmemLayout s;
    CHECK(gmem_layout(a730, one, &s) == LayoutStatus::Ok);
    CHECK_EQ(s.nbins_x, 1);
    CHECK_EQ(s.nbins_y, 4);
    CHECK_EQ(s.bin_h, 32);
  }
  // No fit: almost no usable GMEM (the search runs both dimensions down to one alignment unit and stops).
  in.usable_bytes = 4096;
  CHECK(gmem_layout(a730, in, &g) == LayoutStatus::NoFit);
  // Refusals.
  in.usable_bytes = usable;
  in.buffers = 0;
  CHECK(gmem_layout(a730, in, &g) == LayoutStatus::BadArgument);
  in.buffers = kMaxGmemBuffers + 1;
  CHECK(gmem_layout(a730, in, &g) == LayoutStatus::BadArgument);
  in.buffers = 1;
  in.width = 0;
  CHECK(gmem_layout(a730, in, &g) == LayoutStatus::BadArgument);
}

void test_descriptors() {
  const SurfaceLayout l = layout_of(64, 32, 4, true);
  TextureDescriptorInput t;
  t.format = kFmt8888Unorm;
  t.swap = kSwapWxyz;
  t.base = 0x100000;
  uint32_t d[kTextureDescriptorDwords];
  CHECK(texture_descriptor(l, t, d));
  // dw0: TILE_MODE 3, SWIZ X Y Z W, MIPLVLS 0, SAMPLES 0, FMT, SWAP WZYX (tiled).
  CHECK_EQ(d[0], 3u | 0u << 4 | 1u << 7 | 2u << 10 | 3u << 13 | uint32_t{kFmt8888Unorm} << 22 | 0u << 30);
  CHECK_EQ(d[1], 64u | 32u << 15);
  CHECK_EQ(d[2], l.pitchalign | l.level[0].pitch << 7 | 1u << 29);
  CHECK_EQ(d[4], 0x100000);
  CHECK_EQ(d[5], 1u << 17);
  // Linear keeps the swap; sRGB bit 2.
  const SurfaceLayout lin = layout_of(64, 32, 4, false);
  t.srgb = true;
  CHECK(texture_descriptor(lin, t, d));
  CHECK_EQ(d[0] & 3u, 0);
  CHECK_EQ(d[0] >> 30, kSwapWxyz);
  CHECK_EQ((d[0] >> 2) & 1u, 1);
  // Refusals: unaligned or too high base, swizzle code, depth.
  t.base = 0x100010;
  CHECK(!texture_descriptor(l, t, d));
  t.base = uint64_t{1} << 49;
  CHECK(!texture_descriptor(l, t, d));
  t.base = 0x100000;
  t.swizzle[2] = 6;
  CHECK(!texture_descriptor(l, t, d));
  t.swizzle[2] = 2;
  t.depth = 1u << 13;
  CHECK(!texture_descriptor(l, t, d));

  SamplerDescriptorInput s;
  s.mag = hw::kTexLinear;
  s.min = hw::kTexLinear;
  s.mip_linear = true;
  s.wrap_s = hw::kTexClampToEdge;
  s.wrap_t = hw::kTexMirrorRepeat;
  s.wrap_r = hw::kTexRepeat;
  s.lod_bias = -256;   // -1.0
  s.max_lod = 15 * 256;
  uint32_t sd[kSamplerDescriptorDwords];
  CHECK(sampler_descriptor(s, sd));
  CHECK_EQ(sd[0], 1u | 1u << 1 | 1u << 3 | 1u << 5 | 2u << 8 | 0u << 11 | (uint32_t(-256) & 0x1fffu) << 19);
  CHECK_EQ(sd[1], 1u << 6 | (15u * 256) << 8);
  CHECK_EQ(sd[2], 1u << 4);
  CHECK_EQ(sd[3], 0);
  s.mag = 4;
  CHECK(!sampler_descriptor(s, sd));
  s.mag = 1;
  s.wrap_s = 5;
  CHECK(!sampler_descriptor(s, sd));
  s.wrap_s = 0;
  s.lod_bias = 4096 * 2;
  CHECK(!sampler_descriptor(s, sd));
  s.lod_bias = 0;
  s.max_lod = 4096;
  CHECK(!sampler_descriptor(s, sd));
}

}  // namespace

int main() {
  test_pitches();
  test_levels();
  test_refusals();
  test_swizzle();
  test_bijection();
  test_ubwc();
  test_formats();
  test_gmem();
  test_descriptors();
  if (g_failed) {
    printf("AdrenoA7xxLayoutTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxLayoutTest: all passed\n");
  return 0;
}
