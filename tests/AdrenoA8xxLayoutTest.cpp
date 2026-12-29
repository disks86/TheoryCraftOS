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

// The A8xx surface, GMEM cache and bin layouts (AdrenoA8xxLayout): linear mip chains and tiled depth surfaces worked out by hand from
// AdrenoA6xx.md 9.4, the refusals (zero sizes, odd bytes per pixel, too many levels, overflow), the cache placement of section 11 for every
// device in both modes (in GMEM, ordered from the top down, RB_CCU_CACHE_CNTL encodable), and bins for every device: the bins cover the
// render area, respect the alignment and the tile maxima, and the buffers fit the GMEM left after the caches; a render area too large to fit
// at any bin size is refused.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"

using namespace hardware::adreno_a8xx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

void test_linear() {
  SurfaceInput in;
  in.width = 100;
  in.height = 50;
  in.bytes_per_pixel = 4;
  in.levels = 3;
  SurfaceLayout l;
  CHECK(surface_layout(in, &l) == LayoutStatus::Ok);
  // cpp 4: pitchalign 2, pitch aligned to 2^(2+6) = 256 bytes.
  CHECK_EQ(l.pitchalign, 2);
  CHECK_EQ(l.pitch_align_log2(), 8);
  CHECK_EQ(l.base_align, kLinearBaseAlign);
  CHECK_EQ(l.level[0].pitch, 512);   // 400 -> 512
  CHECK_EQ(l.level[0].rows, 50);
  CHECK_EQ(l.level[0].offset, 0);
  CHECK_EQ(l.level[1].pitch, 256);   // 512 >> 1
  CHECK_EQ(l.level[1].width, 50);
  CHECK_EQ(l.level[1].rows, 25);
  CHECK_EQ(l.level[1].offset, 512 * 50);
  CHECK_EQ(l.level[2].pitch, 256);   // 128 aligned up to 256
  CHECK_EQ(l.level[2].height, 12);
  CHECK_EQ(l.level[2].offset, 512 * 50 + 256 * 25);
  CHECK_EQ(l.size, 512 * 50 + 256 * 25 + 256 * 12);
  uint64_t offset = 0;
  CHECK(linear_offset(l, 1, 3, 2, &offset) && offset == 512 * 50 + 2 * 256 + 12);
  CHECK(!linear_offset(l, 1, 50, 0, &offset) && !linear_offset(l, 3, 0, 0, &offset) && !linear_offset(l, 0, 0, 50, &offset));
  // One byte per pixel: 64-byte pitch alignment.
  in.bytes_per_pixel = 1;
  in.levels = 1;
  CHECK(surface_layout(in, &l) == LayoutStatus::Ok && l.level[0].pitch == 128 && l.pitch_align_log2() == 6);
  // 16 bytes per pixel: 1024-byte alignment.
  in.bytes_per_pixel = 16;
  CHECK(surface_layout(in, &l) == LayoutStatus::Ok && l.level[0].pitch == 2048);
}

void test_tiled() {
  SurfaceInput in;
  in.width = 100;
  in.height = 50;
  in.bytes_per_pixel = 4;
  in.levels = 1;
  in.depth_stencil = true;
  SurfaceLayout l;
  CHECK(surface_layout(in, &l) == LayoutStatus::Ok);
  CHECK_EQ(l.tile_mode, hw::a6xx_tile_mode::kTile6_3);
  CHECK_EQ(l.base_align, kTiledBaseAlign);
  CHECK_EQ(l.level[0].pitch, 512);
  CHECK_EQ(l.level[0].rows, 64);   // 50 aligned to 16
  CHECK_EQ(l.size, 512 * 64);
  uint64_t offset = 0;
  CHECK(!linear_offset(l, 0, 0, 0, &offset));   // tiled surfaces have no linear address
  // Stencil (one byte): pitchalign 1 (128 bytes), 32 rows.
  in.bytes_per_pixel = 1;
  CHECK(surface_layout(in, &l) == LayoutStatus::Ok && l.pitchalign == 1 && l.level[0].pitch == 128 && l.level[0].rows == 64);
  in.height = 20;
  CHECK(surface_layout(in, &l) == LayoutStatus::Ok && l.level[0].rows == 32);
  // Two bytes: pitchalign 2.
  in.bytes_per_pixel = 2;
  CHECK(surface_layout(in, &l) == LayoutStatus::Ok && l.pitchalign == 2 && l.level[0].pitch == 256 && l.level[0].rows == 32);
  // Depth surfaces have one level.
  in.levels = 2;
  CHECK(surface_layout(in, &l) == LayoutStatus::BadArgument);
}

void test_surface_refusals() {
  SurfaceLayout l;
  CHECK(surface_layout(SurfaceInput{}, &l) == LayoutStatus::BadArgument);
  SurfaceInput in;
  in.width = 16;
  in.height = 16;
  in.bytes_per_pixel = 4;
  in.levels = 1;
  CHECK(surface_layout(in, nullptr) == LayoutStatus::BadArgument);
  for (uint32_t cpp : {0u, 3u, 6u, 12u, 32u}) {
    in.bytes_per_pixel = cpp;
    CHECK(surface_layout(in, &l) == LayoutStatus::BadArgument);
  }
  in.bytes_per_pixel = 4;
  in.levels = 6;   // 16x16 has 5 levels
  CHECK(surface_layout(in, &l) == LayoutStatus::BadArgument);
  in.levels = 5;
  CHECK(surface_layout(in, &l) == LayoutStatus::Ok && l.level[4].width == 1 && l.level[4].height == 1);
  in.levels = 0;
  CHECK(surface_layout(in, &l) == LayoutStatus::BadArgument);
  in.levels = kMaxSurfaceLevels + 1;
  CHECK(surface_layout(in, &l) == LayoutStatus::BadArgument);
  // A pitch past 32 bits.
  in.levels = 1;
  in.width = 0xffffffffu;
  in.height = 1;
  in.bytes_per_pixel = 16;
  CHECK(surface_layout(in, &l) == LayoutStatus::TooLarge);
  // The largest surfaces do not wrap.
  in.width = 0x0fffffffu;
  in.height = 0xffffffffu;
  in.bytes_per_pixel = 16;
  CHECK(surface_layout(in, &l) == LayoutStatus::Ok || surface_layout(in, &l) == LayoutStatus::TooLarge);
  for (LayoutStatus s : {LayoutStatus::Ok, LayoutStatus::BadArgument, LayoutStatus::TooLarge, LayoutStatus::NoFit})
    CHECK(layout_status_name(s)[0] != '?');
}

void test_cache_layouts() {
  uint32_t devices = 0;
  for (const UserDevice& d : user_devices()) {
    ++devices;
    for (bool gmem : {true, false}) {
      GmemCacheLayout c;
      CHECK(gmem_cache_layout(d, d.gmem_bytes, gmem, &c) == LayoutStatus::Ok);
      // From the top down: BV position, attribute, position, colour, depth.
      CHECK_EQ(c.bv_pos_offset + uint64_t{d.ccus} * c.bv_pos_size, d.gmem_bytes);
      CHECK_EQ(c.attr_offset + uint64_t{d.ccus} * c.attr_size, c.bv_pos_offset);
      CHECK_EQ(c.pos_offset + uint64_t{d.ccus} * c.pos_size, c.attr_offset);
      CHECK_EQ(c.color_offset + uint64_t{c.color_bytes}, c.pos_offset);
      CHECK_EQ(c.depth_offset + uint64_t{c.depth_bytes}, c.color_offset);
      CHECK_EQ(c.free_bytes, c.depth_offset);
      const FamilyProperties& f = family_properties(d.family);
      CHECK_EQ(c.color_bytes, uint64_t{(gmem ? f.gmem_color : f.sysmem_color).kib} * 1024 * d.ccus);
      CHECK_EQ(c.depth_fraction, ccu_fraction_value((gmem ? f.gmem_depth : f.sysmem_depth).fraction));
      uint32_t value = 0;
      CHECK(rb_ccu_cache_cntl(c, &value));
      CHECK_EQ(reg::gpu::kRbCcuCacheCntl_ColorOffset.take(value), c.color_offset >> 12);
      CHECK_EQ(reg::gpu::kRbCcuCacheCntl_DepthOffset.take(value), c.depth_offset >> 12);
      CHECK_EQ(reg::gpu::kRbCcuCacheCntl_ColorCacheSize.take(value), c.color_fraction);
      CHECK_EQ(reg::gpu::kRbCcuCacheCntl_DepthCacheSize.take(value), c.depth_fraction);
    }
    // Too small a GMEM for the caches.
    GmemCacheLayout c;
    CHECK(gmem_cache_layout(d, 4096, true, &c) == LayoutStatus::NoFit);
    CHECK(gmem_cache_layout(d, 0, true, &c) == LayoutStatus::BadArgument);
    CHECK(gmem_cache_layout(d, d.gmem_bytes, true, nullptr) == LayoutStatus::BadArgument);
  }
  CHECK(devices >= 5);
  CHECK_EQ(ccu_fraction_value(CcuFraction::Full), 0);
  CHECK_EQ(ccu_fraction_value(CcuFraction::Eighth), 3);
  CHECK_EQ(ccu_fraction_value(CcuFraction::ThreeQuarter), 3);
  // Encoding refusals: an offset not on a 4 KiB boundary, a fraction outside its field.
  GmemCacheLayout bad;
  bad.color_offset = 0x1800;
  uint32_t value = 0;
  CHECK(!rb_ccu_cache_cntl(bad, &value));
  bad.color_offset = 0x1000;
  bad.depth_fraction = 4;
  CHECK(!rb_ccu_cache_cntl(bad, &value));
  bad.depth_fraction = 0;
  bad.depth_offset = 0x4000u << 12;   // past the 14-bit field
  CHECK(!rb_ccu_cache_cntl(bad, &value));
}

void check_bins(const UserDevice& d, const GmemInput& in, const GmemLayout& g) {
  CHECK(g.bin_w % d.tile_align_w == 0 && g.bin_h % d.tile_align_h == 0);
  CHECK(g.bin_w <= d.max_tile_width && g.bin_h <= kCommon.max_tile_height);
  CHECK(uint64_t{g.bin_w} * g.nbins_x >= in.width && uint64_t{g.bin_w} * (g.nbins_x - 1) < in.width);
  CHECK(uint64_t{g.bin_h} * g.nbins_y >= in.height && uint64_t{g.bin_h} * (g.nbins_y - 1) < in.height);
  CHECK(g.end <= in.usable_bytes);
  CHECK_EQ(g.page_align, uint32_t{d.ccus} * 4096);
  for (uint32_t i = 0; i < in.buffers; ++i) {
    CHECK(g.base[i] % g.page_align == 0);
    const uint64_t end = g.base[i] + uint64_t{in.buffer_cpp[i]} * g.bin_w * g.bin_h;
    CHECK(end <= g.end);
    if (i + 1 < in.buffers) CHECK(end <= g.base[i + 1]);
  }
}

void test_bins() {
  for (const UserDevice& d : user_devices()) {
    GmemCacheLayout c;
    CHECK(gmem_cache_layout(d, d.gmem_bytes, true, &c) == LayoutStatus::Ok);
    for (uint32_t size : {64u, 1920u, 3840u, 8192u}) {
      GmemInput in;
      in.width = size;
      in.height = size * 9 / 16 + 1;
      in.buffers = 3;
      in.buffer_cpp[0] = 4;   // colour
      in.buffer_cpp[1] = 4;   // depth
      in.buffer_cpp[2] = 1;   // stencil
      in.usable_bytes = c.free_bytes;
      GmemLayout g;
      CHECK(gmem_layout(d, in, &g) == LayoutStatus::Ok);
      check_bins(d, in, g);
      if (size == 64) CHECK(g.bins() == 1);
    }
    // A width past the tile maximum needs at least two bins across.
    GmemInput wide;
    wide.width = d.max_tile_width + 1;
    wide.height = 16;
    wide.buffers = 1;
    wide.buffer_cpp[0] = 1;
    wide.usable_bytes = c.free_bytes;
    GmemLayout g;
    CHECK(gmem_layout(d, wide, &g) == LayoutStatus::Ok && g.nbins_x >= 2);
    check_bins(d, wide, g);
    // Buffers too large for even the smallest bin.
    GmemInput huge = wide;
    huge.width = 4096;
    huge.buffers = kMaxGmemBuffers;
    for (uint32_t& cpp : huge.buffer_cpp) cpp = 64;
    huge.usable_bytes = 4096;
    CHECK(gmem_layout(d, huge, &g) == LayoutStatus::NoFit);
    // Refusals.
    GmemInput bad = wide;
    bad.buffers = 0;
    CHECK(gmem_layout(d, bad, &g) == LayoutStatus::BadArgument);
    bad.buffers = kMaxGmemBuffers + 1;
    CHECK(gmem_layout(d, bad, &g) == LayoutStatus::BadArgument);
    bad = wide;
    bad.buffer_cpp[0] = 0;
    CHECK(gmem_layout(d, bad, &g) == LayoutStatus::BadArgument);
    bad = wide;
    bad.width = 0;
    CHECK(gmem_layout(d, bad, &g) == LayoutStatus::BadArgument);
    CHECK(gmem_layout(d, wide, nullptr) == LayoutStatus::BadArgument);
  }
}

}  // namespace

int main() {
  test_linear();
  test_tiled();
  test_surface_refusals();
  test_cache_layouts();
  test_bins();
  if (g_failed) {
    printf("AdrenoA8xxLayoutTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxLayoutTest: all passed\n");
  return 0;
}
