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

// Host test of the A5xx surface and LRZ layout (docs/Hardware/Qualcomm/AdrenoA5xx.md 9): pitch and height alignment, tiled and linear levels,
// mip chains, arrays and cubes with 4 KiB layers, 3D slices with the 0xf000 rule, MSAA, LRZ sizes, and every rejected input.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxLayout.hpp"
#include "Utility/StringView.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

SurfaceDesc desc(SurfaceKind kind, uint32_t w, uint32_t h, uint32_t levels, uint32_t cpp, bool tiled) {
  SurfaceDesc d;
  d.kind = kind;
  d.width = w;
  d.height = h;
  d.levels = levels;
  d.cpp = cpp;
  d.tiled = tiled;
  return d;
}

void test_linear_2d() {
  SurfaceLayout l;
  CHECK(compute_layout(desc(SurfaceKind::Texture2D, 100, 50, 1, 4, false), &l) == LayoutError::None);
  CHECK_EQ(l.pitchalign, 2 + 6);
  CHECK_EQ(l.descriptor_pitchalign(), 2);
  CHECK_EQ(l.level[0].pitch, 512);           // align(400, 256)
  CHECK_EQ(l.level[0].height, 64);           // the last (only) linear level: aligned to 32
  CHECK_EQ(l.total_bytes, 512 * 64);
  CHECK(!l.level[0].tiled);
  // A mip chain: only the last level is height-aligned, pitches follow pitch0 >> n.
  CHECK(compute_layout(desc(SurfaceKind::Texture2D, 256, 256, 9, 4, false), &l) == LayoutError::None);
  CHECK_EQ(l.level[0].pitch, 1024);
  CHECK_EQ(l.level[1].pitch, 512);
  CHECK_EQ(l.level[2].pitch, 256);
  CHECK_EQ(l.level[3].pitch, 256);           // align(128, 256)
  CHECK_EQ(l.level[8].pitch, 256);           // align(max(1024 >> 8, 1), 256)
  CHECK_EQ(l.level[1].height, 128);
  CHECK_EQ(l.level[8].height, 32);
  CHECK_EQ(l.level[1].offset, 1024 * 256);
  CHECK_EQ(l.level[2].offset, 1024 * 256 + 512 * 128);
  uint64_t sum = 0;
  for (uint32_t n = 0; n < 9; ++n) sum += l.level[n].bytes;
  CHECK_EQ(l.total_bytes, sum);
}

void test_tiled() {
  SurfaceLayout l;
  // cpp 1 tiled: pitch alignment 128 pixels, height alignment 32.
  CHECK(compute_layout(desc(SurfaceKind::Texture2D, 100, 20, 1, 1, true), &l) == LayoutError::None);
  CHECK_EQ(l.pitchalign, 0 + 7);
  CHECK_EQ(l.level[0].pitch, 128);
  CHECK_EQ(l.level[0].height, 32);
  CHECK(l.level[0].tiled);
  // cpp 4 tiled: 64 pixels, height alignment 16; levels under 16 pixels wide are linear.
  CHECK(compute_layout(desc(SurfaceKind::Texture2D, 64, 64, 4, 4, true), &l) == LayoutError::None);
  CHECK_EQ(l.pitchalign, 8);
  CHECK(l.level[0].tiled && l.level[1].tiled && l.level[2].tiled && !l.level[3].tiled);
  CHECK_EQ(l.level[2].height, 16);   // 16 rows
  CHECK_EQ(l.level[3].height, 8);    // linear level inside a tiled surface: not aligned
  // MSAA multiplies cpp: 2 bytes x 4 samples = 8.
  SurfaceDesc ms = desc(SurfaceKind::Texture2D, 32, 32, 1, 2, true);
  ms.samples = 4;
  CHECK(compute_layout(ms, &l) == LayoutError::None);
  CHECK_EQ(l.cpp, 8);
  CHECK_EQ(l.pitchalign, 3 + 6);
}

void test_array_cube_3d() {
  SurfaceLayout l;
  SurfaceDesc a = desc(SurfaceKind::Array, 30, 30, 1, 4, false);
  a.layers = 3;
  CHECK(compute_layout(a, &l) == LayoutError::None);
  CHECK_EQ(l.level[0].pitch, 256);
  CHECK_EQ(l.layer_bytes, 8192);     // 256 * 32 = 8192, already 4 KiB-aligned
  CHECK_EQ(l.total_bytes, 3 * 8192);
  SurfaceDesc small = desc(SurfaceKind::Array, 4, 4, 1, 4, false);
  small.layers = 2;
  CHECK(compute_layout(small, &l) == LayoutError::None);
  CHECK_EQ(l.layer_bytes, 8192);     // align(16, 256) * 32 rows
  SurfaceDesc cube = desc(SurfaceKind::Cube, 16, 16, 1, 4, false);
  cube.layers = 6;
  CHECK(compute_layout(cube, &l) == LayoutError::None);
  CHECK_EQ(l.layers, 6);
  cube.layers = 7;
  CHECK(compute_layout(cube, &l) == LayoutError::BadKind);
  // 3D: slices aligned to 4 KiB, from level 2 the previous slice size unless that was over 0xf000.
  SurfaceDesc v = desc(SurfaceKind::Texture3D, 64, 64, 3, 4, false);
  v.depth = 8;
  CHECK(compute_layout(v, &l) == LayoutError::None);
  CHECK_EQ(l.level[0].slice_bytes, 0x4000);    // 256 * 64
  CHECK_EQ(l.level[1].slice_bytes, 0x2000);    // 256 * 32 (pitch align 256)
  CHECK_EQ(l.level[2].slice_bytes, 0x2000);    // previous (0x2000 <= 0xf000)
  CHECK_EQ(l.level[0].bytes, 0x4000 * 8);
  CHECK_EQ(l.level[2].depth, 2);
  SurfaceDesc big = desc(SurfaceKind::Texture3D, 1024, 1024, 3, 4, false);
  big.depth = 4;
  CHECK(compute_layout(big, &l) == LayoutError::None);
  CHECK_EQ(l.level[1].slice_bytes, 2048ull * 512);
  CHECK_EQ(l.level[2].slice_bytes, 1024ull * 256);   // recomputed: previous was over 0xf000
}

void test_rejected() {
  SurfaceLayout l;
  l.levels = 77;
  CHECK(compute_layout(desc(SurfaceKind::Texture2D, 0, 4, 1, 4, false), &l) == LayoutError::BadExtent);
  CHECK(compute_layout(desc(SurfaceKind::Texture2D, 16385, 4, 1, 4, false), &l) == LayoutError::BadExtent);
  CHECK(compute_layout(desc(SurfaceKind::Texture2D, 4, 4, 0, 4, false), &l) == LayoutError::BadLevels);
  CHECK(compute_layout(desc(SurfaceKind::Texture2D, 4, 4, 4, 4, false), &l) == LayoutError::BadLevels);   // 4x4 has 3 levels
  CHECK(compute_layout(desc(SurfaceKind::Texture2D, 16384, 16384, 15, 4, false), &l) == LayoutError::None);
  CHECK(compute_layout(desc(SurfaceKind::Texture2D, 4, 4, 1, 3, false), &l) == LayoutError::BadFormat);
  CHECK(compute_layout(desc(SurfaceKind::Texture2D, 4, 4, 1, 0, false), &l) == LayoutError::BadFormat);
  CHECK(compute_layout(desc(SurfaceKind::Texture2D, 4, 4, 1, 32, false), &l) == LayoutError::BadFormat);
  SurfaceDesc s = desc(SurfaceKind::Texture2D, 4, 4, 1, 4, false);
  s.samples = 3;
  CHECK(compute_layout(s, &l) == LayoutError::BadFormat);
  SurfaceDesc a = desc(SurfaceKind::Array, 4, 4, 1, 4, false);
  a.layers = 0;
  CHECK(compute_layout(a, &l) == LayoutError::BadExtent);
  a.layers = kMaxSurfaceLayers + 1;
  CHECK(compute_layout(a, &l) == LayoutError::BadExtent);
  SurfaceDesc v = desc(SurfaceKind::Texture3D, 4, 4, 1, 4, false);
  v.depth = 0;
  CHECK(compute_layout(v, &l) == LayoutError::BadExtent);
  v.depth = 2;
  v.samples = 2;
  CHECK(compute_layout(v, &l) == LayoutError::BadKind);
  CHECK(StringView(layout_error_name(LayoutError::BadKind)).size() > 0);
}

void test_lrz() {
  LrzLayout z;
  CHECK(compute_lrz(1920, 1080, 1, &z));
  CHECK_EQ(z.pitch, 256);            // align(240, 64)
  CHECK_EQ(z.height, 135);
  CHECK_EQ(z.bytes, 256ull * 135 * 2 + 0x1000);
  CHECK_EQ(z.data_offset, 0x1000);
  CHECK(compute_lrz(1920, 1080, 2, &z));
  CHECK(z.pitch == 256 && z.height == 270);
  CHECK(compute_lrz(1920, 1080, 4, &z));
  CHECK(z.pitch == 512 && z.height == 270);
  CHECK(compute_lrz(1, 1, 1, &z));
  CHECK(z.pitch == 64 && z.height == 1);
  CHECK(!compute_lrz(0, 1, 1, &z));
  CHECK(!compute_lrz(16385, 1, 1, &z));
  CHECK(!compute_lrz(8, 8, 8, &z));
  CHECK(lrz_wanted(DepthFormat::Z16) && lrz_wanted(DepthFormat::Z24S8) && !lrz_wanted(DepthFormat::Z32F));
  CHECK_EQ(depth_cpp(DepthFormat::Z16), 2);
}

}  // namespace

int main() {
  test_linear_2d();
  test_tiled();
  test_array_cube_3d();
  test_rejected();
  test_lrz();
  if (g_failed) {
    printf("AdrenoA5xxLayoutTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxLayoutTest: all passed\n");
  return 0;
}
