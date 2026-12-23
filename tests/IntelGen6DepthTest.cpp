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

// Depth, stencil and HiZ of the Sandy Bridge unit (Gen6SandyBridge.md 11.7): the exact dwords of the four buffer commands with their
// flushes (depth + HiZ + stencil, stencil only, none, a level above 0 with the stencil and HiZ addresses moved to it, arrays and 3D),
// the clear value per format, the fast-clear rule, the pairing and size refusals, and the HiZ tracker's resolve decisions.
#include "FakeIntelGen6Batch.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Depth.hpp"

using namespace hardware::intel_gen6;
using namespace gen6_batch_test;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

namespace {

constexpr uint64_t kScratch = 0x20000;
const std::vector<uint32_t> kPreamble = {0x7A000002, 0x00100002, 0, 0, 0x7A000002, 0x00004000, 0x00020004, 0};
const std::vector<uint32_t> kFlushes = {0x7A000002, 0x2000, 0, 0, 0x7A000002, 0x1, 0, 0, 0x7A000002, 0x2000, 0, 0};

SurfaceLayout make(SurfaceUsage usage, uint32_t w, uint32_t h, uint32_t levels = 1, uint32_t layers = 1,
                   DepthFormat f = DepthFormat::D24UnormX8, SurfaceDim dim = SurfaceDim::D2) {
  SurfaceDesc d;
  d.usage = usage;
  d.depth_format = f;
  d.tiling = usage == SurfaceUsage::Depth ? TileMode::Y : (usage == SurfaceUsage::Stencil ? TileMode::W : TileMode::HiZ);
  d.width = w;
  d.height = h;
  d.levels = levels;
  d.layers = layers;
  d.dim = dim;
  SurfaceLayout l;
  CHECK(compute_layout(d, &l) == LayoutError::Ok);
  return l;
}

void test_clear_bits() {
  CHECK(depth_clear_bits(DepthFormat::D32Float, 0.5f) == 0x3F000000u);
  CHECK(depth_clear_bits(DepthFormat::D24UnormX8, 1.0f) == 0xFFFFFFu && depth_clear_bits(DepthFormat::D24UnormX8, 0.5f) == 0x800000u);
  CHECK(depth_clear_bits(DepthFormat::D16Unorm, 1.0f) == 0xFFFFu && depth_clear_bits(DepthFormat::D16Unorm, 0.25f) == 16384u);
  CHECK(depth_clear_bits(DepthFormat::D16Unorm, 2.0f) == 0xFFFFu && depth_clear_bits(DepthFormat::D16Unorm, -1.0f) == 0);
  CHECK(depth_clear_bits(DepthFormat::D24UnormX8, __builtin_nanf("")) == 0);
}

void test_buffers() {
  const SurfaceLayout depth = make(SurfaceUsage::Depth, 256, 128);
  const SurfaceLayout hiz = make(SurfaceUsage::HiZ, 256, 128);
  const SurfaceLayout stencil = make(SurfaceUsage::Stencil, 256, 128);
  DepthBinding b;
  b.depth = &depth;
  b.depth_address = 0x100000;
  b.hiz = &hiz;
  b.hiz_address = 0x200000;
  b.stencil = &stencil;
  b.stencil_address = 0x300000;
  Buffer a;
  CHECK(emit_depth_buffers(a.writer, b, kScratch) == MemStatus::Ok);
  const uint32_t d1 = (depth.row_pitch - 1u) | (3u << 18) | (1u << 21) | (1u << 22) | (1u << 26) | (1u << 27) | (1u << 29);
  const std::vector<uint32_t> want =
      cat(cat(kPreamble, kFlushes), {0x79050005, d1, 0x100000, (255u << 6) | (127u << 19), 0, 0, 0, 0x790E0001, stencil.row_pitch - 1u,
                                     0x300000, 0x790F0001, hiz.row_pitch - 1u, 0x200000, 0x79108000, 0xFFFFFF});
  CHECK(same(a.written(), want) && want.size() == kDepthBuffersDwords);
  every_short_writer(kDepthBuffersDwords, [&](IntelMemCommandWriter& w) { return emit_depth_buffers(w, b, kScratch); });

  // No buffers: a null D32_FLOAT depth buffer, zero stencil and HiZ, no clear value.
  Buffer n;
  CHECK(emit_depth_buffers(n.writer, DepthBinding{}, kScratch) == MemStatus::Ok);
  CHECK(same(n.written(), cat(cat(kPreamble, kFlushes), {0x79050005, (7u << 29) | (1u << 18), 0, 0, 0, 0, 0, 0x790E0001, 0, 0, 0x790F0001,
                                                         0, 0, 0x79100000, 0})));
  // Stencil only: the depth buffer has the size, no address and pitch, D32_FLOAT.
  DepthBinding s;
  s.stencil = &stencil;
  s.stencil_address = 0x300000;
  Buffer c;
  CHECK(emit_depth_buffers(c.writer, s, kScratch) == MemStatus::Ok);
  CHECK(c.space[21] == ((1u << 18) | (1u << 21) | (1u << 22) | (1u << 26) | (1u << 27) | (1u << 29)) && c.space[22] == 0 &&
        c.space[23] == ((255u << 6) | (127u << 19)) && c.space[29] == 0x300000 && c.space[31] == 0 && c.space[33] == 0x79100000u);

  // Level 1 of a 3-level, 4-layer D32 array, layers 1..2: LOD 1, the stencil and HiZ addresses at their level 1.
  const SurfaceLayout d3 = make(SurfaceUsage::Depth, 512, 512, 3, 4, DepthFormat::D32Float);
  const SurfaceLayout h3 = make(SurfaceUsage::HiZ, 512, 512, 3, 4);
  const SurfaceLayout s3 = make(SurfaceUsage::Stencil, 512, 512, 3, 4);
  DepthBinding l;
  l.depth = &d3;
  l.depth_address = 0x1000000;
  l.hiz = &h3;
  l.hiz_address = 0x2000000;
  l.stencil = &s3;
  l.stencil_address = 0x3000000;
  l.level = 1;
  l.base_layer = 1;
  l.layers = 2;
  l.clear_value = 0.5f;
  ImageAddress sa, ha;
  CHECK(image_address(s3, 1, 0, &sa) && image_address(h3, 1, 0, &ha) && sa.offset != 0 && ha.offset != 0);
  Buffer e;
  CHECK(emit_depth_buffers(e.writer, l, kScratch) == MemStatus::Ok);
  CHECK(((e.space[21] >> 18) & 7u) == 1u && e.space[23] == ((1u << 2) | (511u << 6) | (511u << 19)));
  CHECK(e.space[24] == ((1u << 1) | (1u << 10) | (1u << 21)));   // extent 2, minimum element 1, depth 2
  CHECK(e.space[29] == 0x3000000u + sa.offset && e.space[32] == 0x2000000u + ha.offset && e.space[34] == 0x3F000000u);
  // A cube is bound as a 2D array of its six faces (3D depth buffers do not exist: the layout refuses them).
  const SurfaceLayout dc = make(SurfaceUsage::Depth, 64, 64, 1, 1, DepthFormat::D16Unorm, SurfaceDim::Cube);
  const SurfaceLayout hc = make(SurfaceUsage::HiZ, 64, 64, 1, 1, DepthFormat::D16Unorm, SurfaceDim::Cube);
  DepthBinding v;
  v.depth = &dc;
  v.depth_address = 0x100000;
  v.hiz = &hc;
  v.hiz_address = 0x200000;
  v.base_layer = 5;
  Buffer f;
  CHECK(emit_depth_buffers(f.writer, v, kScratch) == MemStatus::Ok && (f.space[21] >> 29) == 1u && (f.space[24] >> 21) == 0u &&
        ((f.space[24] >> 10) & 0x7FFu) == 5u && ((f.space[21] >> 18) & 7u) == 5u);
  v.base_layer = 6;
  Buffer g;
  CHECK(emit_depth_buffers(g.writer, v, kScratch) == MemStatus::BadArgument && g.untouched());
  SurfaceDesc volume;
  volume.usage = SurfaceUsage::Depth;
  volume.dim = SurfaceDim::D3;
  volume.width = volume.height = 64;
  volume.depth = 8;
  SurfaceLayout none;
  CHECK(compute_layout(volume, &none) != LayoutError::Ok);

  // Refusals: depth without HiZ, HiZ of another size, a stencil of another size, the wrong usages, bad ranges, addresses, clear values.
  auto refused = [](const DepthBinding& x) {
    Buffer r;
    return emit_depth_buffers(r.writer, x, kScratch) == MemStatus::BadArgument && r.untouched();
  };
  DepthBinding bad = b;
  bad.hiz = nullptr;
  CHECK(refused(bad));
  const SurfaceLayout small_hiz = make(SurfaceUsage::HiZ, 128, 128);
  bad = b;
  bad.hiz = &small_hiz;
  CHECK(refused(bad));
  const SurfaceLayout small_stencil = make(SurfaceUsage::Stencil, 256, 64);
  bad = b;
  bad.stencil = &small_stencil;
  CHECK(refused(bad));
  bad = b;
  bad.stencil = &depth;
  CHECK(refused(bad));
  bad = s;
  bad.hiz = &hiz;   // HiZ without depth
  CHECK(refused(bad));
  bad = b;
  bad.level = 1;
  CHECK(refused(bad));
  bad = b;
  bad.layers = 0;
  CHECK(refused(bad));
  bad = b;
  bad.depth_address = 0x100800;
  CHECK(refused(bad));
  bad = b;
  bad.hiz_address = 0x200100;
  CHECK(refused(bad));
  bad = b;
  bad.stencil_address = (uint64_t{1} << 32);
  CHECK(refused(bad));
  bad = b;
  bad.clear_value = 1.5f;
  CHECK(refused(bad));
  bad = b;
  bad.clear_value = __builtin_nanf("");
  CHECK(refused(bad));
  Buffer h;
  CHECK(emit_depth_buffers(h.writer, b, kScratch + 2) == MemStatus::BadArgument && h.untouched());
}

void test_fast_clear() {
  const SurfaceLayout d24 = make(SurfaceUsage::Depth, 100, 50, 2);
  CHECK(fast_depth_clear_allowed(d24, 0, 0, 0, 100, 50) && fast_depth_clear_allowed(d24, 1, 0, 0, 50, 25));
  CHECK(!fast_depth_clear_allowed(d24, 0, 0, 0, 99, 50) && !fast_depth_clear_allowed(d24, 0, 1, 0, 100, 50));
  CHECK(!fast_depth_clear_allowed(d24, 2, 0, 0, 25, 12));
  const SurfaceLayout d16 = make(SurfaceUsage::Depth, 64, 64, 3, 1, DepthFormat::D16Unorm);
  CHECK(fast_depth_clear_allowed(d16, 0, 0, 0, 64, 64) && fast_depth_clear_allowed(d16, 2, 0, 0, 16, 16));
  const SurfaceLayout d16b = make(SurfaceUsage::Depth, 100, 64, 1, 1, DepthFormat::D16Unorm);
  CHECK(!fast_depth_clear_allowed(d16b, 0, 0, 0, 100, 64));   // width not a multiple of 16
  const SurfaceLayout stencil = make(SurfaceUsage::Stencil, 64, 64);
  CHECK(!fast_depth_clear_allowed(stencil, 0, 0, 0, 64, 64));
}

void test_tracker() {
  HizTracker t;
  CHECK(!t.init(0, 1) && !t.init(15, 1) && !t.init(1, 0) && !t.init(1, 513));
  CHECK(!t.depth_valid(0, 0));   // not initialised: nothing is valid, nothing is tracked
  CHECK(t.init(3, 512));
  CHECK(t.depth_valid(2, 511) && t.hiz_valid(2, 511) && !t.depth_valid(3, 0) && !t.depth_valid(0, 512));
  CHECK(t.for_sampling(0, 0) == HizTracker::Need::None && t.for_hiz_rendering(0, 0) == HizTracker::Need::None);
  // A fast clear: depth stale until resolved.
  t.depth_cleared(1, 70);
  CHECK(!t.depth_valid(1, 70) && t.hiz_valid(1, 70) && t.depth_valid(1, 69) && t.depth_valid(1, 71) && t.depth_valid(0, 70));
  CHECK(t.for_sampling(1, 70) == HizTracker::Need::DepthResolve && t.for_hiz_rendering(1, 70) == HizTracker::Need::None);
  t.depth_resolved(1, 70);
  CHECK(t.for_sampling(1, 70) == HizTracker::Need::None);
  // Rendering with HiZ over a range of layers crossing a word boundary.
  t.rendered_with_hiz(0, 60, 10);
  for (uint32_t i = 58; i < 72; ++i) CHECK(t.depth_valid(0, i) == (i < 60 || i >= 70));
  // Written without HiZ: HiZ stale, a HiZ resolve before rendering with HiZ again.
  t.written_without_hiz(0, 65, 2);
  CHECK(t.depth_valid(0, 65) && !t.hiz_valid(0, 65) && t.for_hiz_rendering(0, 65) == HizTracker::Need::HizResolve);
  t.hiz_resolved(0, 65, 2);
  CHECK(t.hiz_valid(0, 66) && t.depth_valid(0, 66));
  // Out-of-range marks change nothing.
  t.depth_cleared(0, 511, 2);
  t.depth_cleared(3, 0);
  CHECK(t.depth_valid(0, 511) && t.for_sampling(5, 0) == HizTracker::Need::DepthResolve);   // untracked: no claim of validity
  t.depth_cleared(0, 500, 12);
  CHECK(!t.depth_valid(0, 511));
}

}  // namespace

int main() {
  test_clear_bits();
  test_buffers();
  test_fast_clear();
  test_tracker();
  if (g_failed) {
    printf("IntelGen6DepthTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen6DepthTest: all passed\n");
  return 0;
}
