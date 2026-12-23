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

// IntelGen7Surface against section 11 ("Surface layout rules"): layouts worked out by hand from the rules (mip chain, array spacing,
// 3D levels, compressed blocks, depth, stencil with its doubled pitch, multisample layouts), the tiling and size rules with each
// rejection, a sweep checking that no two levels or slices overlap and that every level lies inside the surface, and the sample
// positions in their 3DSTATE_MULTISAMPLE form.
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Surface.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kRgba8 = 199, kRgba32F = 0, kBc1 = 390, kYcrcb = 386, kR24X8 = 217;

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

SurfaceDesc color(uint16_t format, uint32_t w, uint32_t h, uint32_t levels = 1, uint32_t layers = 1) {
  SurfaceDesc d;
  d.format = format;
  d.width = w;
  d.height = h;
  d.levels = levels;
  d.layers = layers;
  return d;
}

void test_layouts() {
  const Gen7Variant ivb = variant(0x0162), hsw = variant(0x0412);
  SurfaceLayout l;
  // 256 x 256 RGBA8, 9 levels, sampled: Y, 4 x 2; level 1 under level 0, 2..8 right of level 1.
  CHECK(plan_surface(ivb, color(kRgba8, 256, 256, 9), &l) == MemStatus::Ok);
  CHECK(l.tiling == SurfaceTiling::Y && l.halign == 4 && l.valign == 2 && l.rss_halign == 0 && l.rss_valign == 0);
  CHECK(l.level_x[1] == 0 && l.level_y[1] == 256 && l.level_x[2] == 128 && l.level_y[2] == 256 && l.level_y[3] == 320 &&
        l.level_y[7] == 380 && l.level_y[8] == 382 && l.level_x[8] == 128);
  CHECK(l.width_px == 256 && l.height_px == 384 && l.lod0_spacing && l.qpitch == 384 && l.row_pitch == 1024 && l.size == 393216);
  // A render-target array: Y-tiled render target 4 x 4, ARYSPC_FULL = 60 + 32 + 12 x 4.
  SurfaceDesc rt = color(kRgba8, 100, 60, 2, 4);
  rt.render_target = true;
  CHECK(plan_surface(hsw, rt, &l) == MemStatus::Ok);
  CHECK(l.valign == 4 && l.rss_valign == 1 && !l.lod0_spacing && l.qpitch == 140 && l.height_px == 140 * 3 + 92 && l.width_px == 100);
  CHECK(l.row_pitch == 512 && l.size == 512u * 512u && l.slices == 4);
  // Single level array: ARYSPC_LOD0.
  rt.levels = 1;
  CHECK(plan_surface(hsw, rt, &l) == MemStatus::Ok && l.lod0_spacing && l.qpitch == 60 && l.height_px == 240);
  // Depth D16 array: 8 x 4, always ARYSPC_FULL (the depth buffer implies it), even with one level.
  SurfaceDesc dep;
  dep.kind = SurfaceKind::Depth;
  dep.depth_format = DepthFormat::D16Unorm;
  dep.width = 64;
  dep.height = 64;
  dep.layers = 3;
  CHECK(plan_surface(ivb, dep, &l) == MemStatus::Ok);
  CHECK(l.tiling == SurfaceTiling::Y && l.halign == 8 && l.valign == 4 && l.rss_halign == 1 && !l.lod0_spacing && l.qpitch == 144 &&
        l.height_px == 352 && l.row_pitch == 128 && l.size == 45056);
  dep.depth_format = DepthFormat::D24UnormX8;
  CHECK(plan_surface(ivb, dep, &l) == MemStatus::Ok && l.halign == 4 && l.cpp == 4);
  // Stencil: W, 8 x 8, the W pitch doubled for the hardware.
  SurfaceDesc st;
  st.kind = SurfaceKind::Stencil;
  st.width = 100;
  st.height = 50;
  CHECK(plan_surface(ivb, st, &l) == MemStatus::Ok);
  CHECK(l.tiling == SurfaceTiling::W && l.halign == 8 && l.valign == 8 && l.width_px == 104 && l.height_px == 56 && l.row_pitch == 128 &&
        l.hw_pitch == 256 && l.size == 8192);
  // 4x colour: the array layout (one slice per sample), 4 x 4, with an MCS of 1 byte per pixel.
  SurfaceDesc ms = color(kRgba8, 100, 60);
  ms.samples = 4;
  ms.render_target = true;
  ms.mcs = true;
  CHECK(plan_surface(ivb, ms, &l) == MemStatus::Ok);
  CHECK(l.msaa == MsaaLayout::Array && l.tiling == SurfaceTiling::Y && l.slices == 4 && l.qpitch == 60 && l.height_px == 240 &&
        l.mcs_bytes_per_pixel == 1 && l.phys_width == 100);
  ms.samples = 8;
  CHECK(plan_surface(ivb, ms, &l) == MemStatus::Ok && l.mcs_bytes_per_pixel == 4 && l.slices == 8);
  // 8x depth: interleaved, rounded to even then 4 x 2.
  SurfaceDesc md = dep;
  md.layers = 1;
  md.width = 100;
  md.height = 61;
  md.samples = 8;
  CHECK(plan_surface(ivb, md, &l) == MemStatus::Ok);
  CHECK(l.msaa == MsaaLayout::Interleaved && l.phys_width == 400 && l.phys_height == 124 && l.row_pitch == 1664 && l.size == 1664u * 128u);
  md.samples = 4;
  CHECK(plan_surface(ivb, md, &l) == MemStatus::Ok && l.phys_width == 200 && l.phys_height == 124);
  // A colour array too tall for the array layout is interleaved: 8x, 16384 rows x 64 layers x 8 samples > 4194304.
  SurfaceDesc tall = color(kRgba8, 100, 16384, 1, 64);
  tall.samples = 8;
  CHECK(plan_surface(ivb, tall, &l) == MemStatus::Ok && l.msaa == MsaaLayout::Interleaved && l.slices == 64 && l.phys_width == 400);
  // 3D: level l in rows of 2^l slices.
  SurfaceDesc vol = color(kRgba8, 16, 16, 3);
  vol.dim = SurfaceDim::D3;
  vol.depth = 8;
  CHECK(plan_surface(ivb, vol, &l) == MemStatus::Ok);
  CHECK(l.level_y[0] == 0 && l.level_y[1] == 128 && l.level_y[2] == 144 && l.height_px == 148 && l.width_px == 16 && l.qpitch == 0 &&
        l.size == 128u * 160u);
  // BC1: 4 x 4 blocks of 8 bytes, aligned to the block.
  CHECK(plan_surface(ivb, color(kBc1, 64, 64, 2), &l) == MemStatus::Ok);
  CHECK(l.halign == 4 && l.valign == 4 && l.cpp == 8 && l.block_width == 4 && l.row_pitch == 128 && l.height_px == 96 && l.size == 4096);
  // Cube: six slices per cube, square.
  SurfaceDesc cube = color(kRgba8, 32, 32, 6, 2);
  cube.dim = SurfaceDim::Cube;
  CHECK(plan_surface(ivb, cube, &l) == MemStatus::Ok && l.slices == 12 && !l.lod0_spacing);
  // Display: linear or X; linear rows padded to a cache line.
  SurfaceDesc disp = color(kRgba8, 100, 10);
  disp.display = true;
  CHECK(plan_surface(ivb, disp, &l) == MemStatus::Ok && l.tiling == SurfaceTiling::X && l.row_pitch == 512);
  disp.tiling = SurfaceTiling::Linear;
  CHECK(plan_surface(ivb, disp, &l) == MemStatus::Ok && l.row_pitch == 448 && l.size == 4480);
  // A 1D surface is linear by default.
  SurfaceDesc one = color(kRgba8, 64, 1);
  one.dim = SurfaceDim::D1;
  CHECK(plan_surface(ivb, one, &l) == MemStatus::Ok && l.tiling == SurfaceTiling::Linear);
  // The largest 2D surface of 16-byte pixels: a 256 KiB pitch is the field's limit.
  CHECK(plan_surface(ivb, color(kRgba32F, 16384, 4), &l) == MemStatus::Ok && l.row_pitch == 262144);
}

void test_rules() {
  const Gen7Variant ivb = variant(0x0162);
  SurfaceLayout l;
  // YUV: valign 2 only: not multisampled, not a Y-tiled render target (Auto gives X).
  SurfaceDesc yuv = color(kYcrcb, 64, 64);
  yuv.render_target = true;
  CHECK(plan_surface(ivb, yuv, &l) == MemStatus::Ok && l.tiling == SurfaceTiling::X && l.valign == 2);
  yuv.tiling = SurfaceTiling::Y;
  CHECK(plan_surface(ivb, yuv, &l) == MemStatus::BadArgument);
  yuv.tiling = SurfaceTiling::Auto;
  yuv.samples = 4;   // the Formats companion gives no YUV format multisampling (Unsupported before the valign rule)
  CHECK(plan_surface(ivb, yuv, &l) == MemStatus::Unsupported);
  // Formats that cannot be multisampled on the chip, or rendered to.
  SurfaceDesc r24 = color(kR24X8, 64, 64);
  r24.samples = 4;
  CHECK(plan_surface(ivb, r24, &l) == MemStatus::Unsupported);
  SurfaceDesc bcrt = color(kBc1, 64, 64);
  bcrt.render_target = true;
  CHECK(plan_surface(ivb, bcrt, &l) == MemStatus::Unsupported);
  CHECK(plan_surface(ivb, color(1000, 64, 64), &l) == MemStatus::BadArgument);
  // Tiling constraints.
  SurfaceDesc dep;
  dep.kind = SurfaceKind::Depth;
  dep.width = dep.height = 32;
  dep.tiling = SurfaceTiling::X;
  CHECK(plan_surface(ivb, dep, &l) == MemStatus::BadArgument);
  SurfaceDesc st;
  st.kind = SurfaceKind::Stencil;
  st.width = st.height = 32;
  st.tiling = SurfaceTiling::Y;
  CHECK(plan_surface(ivb, st, &l) == MemStatus::BadArgument);
  SurfaceDesc ms = color(kRgba8, 32, 32);
  ms.samples = 4;
  ms.tiling = SurfaceTiling::Linear;
  CHECK(plan_surface(ivb, ms, &l) == MemStatus::BadArgument);
  SurfaceDesc disp = color(kRgba8, 32, 32);
  disp.display = true;
  disp.tiling = SurfaceTiling::Y;
  CHECK(plan_surface(ivb, disp, &l) == MemStatus::BadArgument);
  SurfaceDesc w = color(kRgba8, 32, 32);
  w.tiling = SurfaceTiling::W;
  CHECK(plan_surface(ivb, w, &l) == MemStatus::BadArgument);
  // Multisampling: 1, 4, 8 only; one level; 2D; MCS only for the array layout.
  ms.tiling = SurfaceTiling::Auto;
  ms.samples = 2;
  CHECK(plan_surface(ivb, ms, &l) == MemStatus::BadArgument);
  ms.samples = 4;
  ms.levels = 2;
  CHECK(plan_surface(ivb, ms, &l) == MemStatus::BadArgument);
  SurfaceDesc mcs1 = color(kRgba8, 32, 32);
  mcs1.mcs = true;
  CHECK(plan_surface(ivb, mcs1, &l) == MemStatus::BadArgument);
  SurfaceDesc mdep = dep;
  mdep.tiling = SurfaceTiling::Auto;
  mdep.samples = 4;
  mdep.mcs = true;
  CHECK(plan_surface(ivb, mdep, &l) == MemStatus::BadArgument);
  // Sizes.
  CHECK(plan_surface(ivb, color(kRgba8, 16385, 1), &l) == MemStatus::BadArgument);
  CHECK(plan_surface(ivb, color(kRgba8, 0, 1), &l) == MemStatus::BadArgument);
  CHECK(plan_surface(ivb, color(kRgba8, 256, 256, 10), &l) == MemStatus::BadArgument);
  CHECK(plan_surface(ivb, color(kRgba8, 256, 256, 1, 2049), &l) == MemStatus::BadArgument);
  SurfaceDesc cube = color(kRgba8, 32, 16);
  cube.dim = SurfaceDim::Cube;
  CHECK(plan_surface(ivb, cube, &l) == MemStatus::BadArgument);
  SurfaceDesc d1 = color(kRgba8, 32, 2);
  d1.dim = SurfaceDim::D1;
  CHECK(plan_surface(ivb, d1, &l) == MemStatus::BadArgument);
  // More than 4 GiB: 16384 x 16384 x 16 bytes x 2048 layers.
  CHECK(plan_surface(ivb, color(kRgba32F, 16384, 16384, 1, 2048), &l) == MemStatus::BadArgument);
}

// No two levels of a 2D chain overlap, all lie inside the surface, and slices do not overlap.
void test_sweep() {
  const Gen7Variant hsw = variant(0x0412);
  uint32_t checked = 0;
  for (uint32_t w = 1; w <= 300; w += 37)
    for (uint32_t h = 1; h <= 300; h += 41)
      for (uint32_t layers : {1u, 3u}) {
        uint32_t largest = w > h ? w : h;
        const uint32_t levels = 32u - uint32_t(__builtin_clz(largest));
        for (uint32_t kind = 0; kind < 3; ++kind) {
          SurfaceDesc d = color(kRgba8, w, h, levels, layers);
          if (kind == 1) {
            d.kind = SurfaceKind::Depth;
            d.depth_format = DepthFormat::D16Unorm;
          } else if (kind == 2) {
            d.render_target = true;
          }
          SurfaceLayout l;
          CHECK(plan_surface(hsw, d, &l) == MemStatus::Ok);
          uint32_t chain_bottom = 0;
          for (uint32_t a = 0; a < levels; ++a) {
            const uint32_t aw = ((w >> a ? w >> a : 1) + l.halign - 1) / l.halign * l.halign;
            const uint32_t ah = ((h >> a ? h >> a : 1) + l.valign - 1) / l.valign * l.valign;
            CHECK(l.level_x[a] + aw <= l.width_px);
            if (l.level_y[a] + ah > chain_bottom) chain_bottom = l.level_y[a] + ah;
            for (uint32_t b = a + 1; b < levels; ++b) {
              const uint32_t bw = ((w >> b ? w >> b : 1) + l.halign - 1) / l.halign * l.halign;
              const uint32_t bh = ((h >> b ? h >> b : 1) + l.valign - 1) / l.valign * l.valign;
              const bool apart = l.level_x[a] + aw <= l.level_x[b] || l.level_x[b] + bw <= l.level_x[a] ||
                                 l.level_y[a] + ah <= l.level_y[b] || l.level_y[b] + bh <= l.level_y[a];
              CHECK(apart);
            }
          }
          // Each slice's chain fits below the next slice.
          if (layers > 1) CHECK(chain_bottom <= l.qpitch);
          CHECK(uint64_t(l.qpitch) * (layers - 1) + chain_bottom <= l.height_px);
          CHECK(uint64_t(l.row_pitch) * l.height_px <= l.size && l.size % 4096 == 0);
          ++checked;
        }
      }
  CHECK(checked > 100);
}

void test_samples() {
  uint32_t lo = 0, hi = 0;
  CHECK(sample_position_words(1, &lo, &hi) == MemStatus::Ok && lo == 0x88 && hi == 0);
  CHECK(sample_position_words(4, &lo, &hi) == MemStatus::Ok && lo == 0xAE2AE662u && hi == 0);
  CHECK(sample_position_words(8, &lo, &hi) == MemStatus::Ok && lo == 0x53D97B95u && hi == 0xF1BF173Du);
  CHECK(sample_position_words(2, &lo, &hi) == MemStatus::BadArgument);
  CHECK(sample_positions(4).size() == 4 && sample_positions(4)[1].x16 == 14 && sample_positions(16).size() == 0);
  // The positions of each count are distinct and inside the pixel.
  for (uint32_t n : {1u, 4u, 8u}) {
    const ArrayView<const SamplePosition> p = sample_positions(n);
    for (uint32_t i = 0; i < p.size(); ++i) {
      CHECK(p[i].x16 < 16 && p[i].y16 < 16);
      for (uint32_t j = i + 1; j < p.size(); ++j) CHECK(p[i].x16 != p[j].x16 || p[i].y16 != p[j].y16);
    }
  }
}

}  // namespace

int main() {
  test_layouts();
  test_rules();
  test_sweep();
  test_samples();
  if (g_failed != 0) {
    printf("IntelGen7SurfaceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7SurfaceTest: all passed\n");
  return 0;
}
