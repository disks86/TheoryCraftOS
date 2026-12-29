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

// Fast colour clear and MCS (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11): every row of the single-sampled block table on
// both tilings, Haswell's doubled alignment, the MCS sizes worked out by hand, the multisampled MCS (1 and 4 bytes per pixel, layers,
// all-ones initial value), every refusal (levels, layers, linear, 16- and 24-bit formats, formats without the fast-clear column, not a
// render target), RENDER_SURFACE_STATE DW6 and DW7, the clear colours that can and cannot be fast cleared, the clear and resolve
// rectangles, the blend state, the operations as command streams (3DSTATE_PS fast clear / resolve bit, the pixel shader dispatch, the
// closing render-target flush), all-or-nothing writes, and the resolve bookkeeping.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeIntelGen7CommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7FastClear.hpp"

using namespace hardware::intel_gen7;
using drivertest::FakeIntelGen7CommandStream;
using drivertest::Gen7Command;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;
namespace op = drivertest::gen7op;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr ScratchTarget kScratch{0x00100040, true};
constexpr uint16_t kRgba8 = 199, kRgba16f = 132, kRgba32f = 0, kR16 = 266, kRgba8Uint = 203, kR32f = 216;
constexpr uint32_t kOne = 0x3f800000u, kZero = 0, kHalf = 0x3f000000u;

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

SurfaceDesc color(uint16_t format, uint32_t w, uint32_t h, SurfaceTiling tiling, uint32_t samples = 1) {
  SurfaceDesc d;
  d.kind = SurfaceKind::Color;
  d.format = format;
  d.width = w;
  d.height = h;
  d.render_target = true;
  d.tiling = tiling;
  d.samples = samples;
  d.mcs = samples > 1;
  return d;
}

MemStatus plan(const Gen7Variant& v, const SurfaceDesc& d, McsPlan* out, SurfaceLayout* layout_out = nullptr) {
  SurfaceLayout layout;
  const MemStatus s = plan_surface(v, d, &layout);
  if (s != MemStatus::Ok) {
    printf("plan_surface %d\n", static_cast<int>(s));
    return MemStatus::Invalid;
  }
  if (layout_out) *layout_out = layout;
  return plan_mcs(v, d, layout, out);
}

void test_single_sampled_table() {
  struct Row {
    uint16_t format;
    SurfaceTiling tiling;
    uint32_t bw, bh, aw, ah, sx, sy, rx, ry;
  };
  const Row rows[] = {
      {kRgba8, SurfaceTiling::X, 16, 2, 256, 64, 128, 32, 8, 1},   {kRgba16f, SurfaceTiling::X, 8, 2, 128, 64, 64, 32, 4, 1},
      {kRgba32f, SurfaceTiling::X, 4, 2, 64, 64, 32, 32, 2, 1},    {kRgba8, SurfaceTiling::Y, 8, 4, 128, 128, 64, 64, 4, 2},
      {kRgba16f, SurfaceTiling::Y, 4, 4, 64, 128, 32, 64, 2, 2},   {kRgba32f, SurfaceTiling::Y, 2, 4, 32, 128, 16, 64, 1, 2},
  };
  for (const uint16_t device : {0x0162, 0x0f31, 0x0412}) {
    const Gen7Variant v = variant(device);
    const uint32_t k = v.hsw() ? 2 : 1;
    for (const Row& r : rows) {
      McsPlan p;
      SurfaceLayout layout;
      CHECK(plan(v, color(r.format, 1000, 500, r.tiling), &p, &layout) == MemStatus::Ok);
      CHECK(p.kind == McsKind::FastClear && p.samples == 1 && p.block_width == r.bw && p.block_height == r.bh);
      CHECK(p.align_width == r.aw * k && p.align_height == r.ah * k && p.scale_x == r.sx && p.scale_y == r.sy);
      CHECK(p.resolve_x == r.rx && p.resolve_y == r.ry && p.initial_byte == 0);
      // 1 bit per block, Y-tile geometry.
      const uint32_t bits = (layout.phys_width + r.bw - 1) / r.bw, block_rows = (layout.phys_height + r.bh - 1) / r.bh;
      CHECK(p.pitch == ((bits + 7) / 8 + 127) / 128 * 128 && p.rows == (block_rows + 31) / 32 * 32 && p.size == uint64_t{p.pitch} * p.rows);
    }
  }
  // Worked by hand: 1000 x 500, 32 bpp, Y: 125 bits -> 16 bytes -> one tile (128); 125 rows -> 128.
  McsPlan p;
  CHECK(plan(variant(0x0162), color(kRgba8, 1000, 500, SurfaceTiling::Y), &p) == MemStatus::Ok && p.pitch == 128 && p.rows == 128);
  // 8192 x 64, 32 bpp, X: 512 bits -> 64 bytes -> 128; 32 rows.
  CHECK(plan(variant(0x0162), color(kRgba8, 8192, 64, SurfaceTiling::X), &p) == MemStatus::Ok && p.pitch == 128 && p.rows == 32);
  // 16384 wide, 128 bpp, Y: 8192 bits -> 1024 bytes.
  CHECK(plan(variant(0x0412), color(kRgba32f, 16384, 8, SurfaceTiling::Y), &p) == MemStatus::Ok && p.pitch == 1024 && p.rows == 32);
}

void test_refusals() {
  const Gen7Variant v = variant(0x0162);
  McsPlan p;
  SurfaceDesc d = color(kRgba8, 256, 256, SurfaceTiling::Y);
  d.levels = 2;
  CHECK(plan(v, d, &p) == MemStatus::Unsupported);
  d = color(kRgba8, 256, 256, SurfaceTiling::Y);
  d.layers = 2;
  CHECK(plan(v, d, &p) == MemStatus::Unsupported);
  CHECK(plan(v, color(kRgba8, 256, 256, SurfaceTiling::Linear), &p) == MemStatus::Unsupported);
  CHECK(plan(v, color(kR16, 256, 256, SurfaceTiling::Y), &p) == MemStatus::Unsupported);   // 16 bits per pixel
  d = color(kRgba8, 256, 256, SurfaceTiling::Y);
  d.render_target = false;
  CHECK(plan(v, d, &p) == MemStatus::Unsupported);
  d = color(kRgba8, 256, 256, SurfaceTiling::Y);
  d.dim = SurfaceDim::D3;
  d.depth = 4;
  CHECK(plan(v, d, &p) == MemStatus::Unsupported);
  // A depth surface, a layout of nothing.
  SurfaceLayout empty;
  SurfaceDesc depth;
  depth.kind = SurfaceKind::Depth;
  CHECK(plan_mcs(v, depth, empty, &p) == MemStatus::BadArgument);
  CHECK(plan_mcs(v, color(kRgba8, 4, 4, SurfaceTiling::Y), empty, &p) == MemStatus::BadArgument);
  SurfaceLayout layout;
  SurfaceDesc unknown = color(kRgba8, 64, 64, SurfaceTiling::Y);
  CHECK(plan_surface(v, unknown, &layout) == MemStatus::Ok);
  unknown.format = 0x1ff;
  CHECK(plan_mcs(v, unknown, layout, &p) == MemStatus::BadArgument);
}

void test_multisampled() {
  for (const uint16_t device : {0x0162, 0x0412}) {
    const Gen7Variant v = variant(device);
    McsPlan p;
    SurfaceLayout layout;
    CHECK(plan(v, color(kRgba8, 300, 200, SurfaceTiling::Y, 4), &p, &layout) == MemStatus::Ok);
    CHECK(layout.msaa == MsaaLayout::Array && layout.mcs_bytes_per_pixel == 1);
    CHECK(p.kind == McsKind::Multisample && p.samples == 4 && p.initial_byte == 0xff);
    CHECK(p.pitch == 384 && p.rows == 224 && p.size == 384u * 224u);   // 300 bytes -> 384; 200 rows -> 224
    CHECK(p.align_width == 16 && p.align_height == 4 && p.scale_x == 8 && p.scale_y == 2);   // never doubled
    SurfaceDesc eight = color(kRgba8, 300, 200, SurfaceTiling::Y, 8);
    eight.layers = 3;
    CHECK(plan(v, eight, &p) == MemStatus::Ok && p.pitch == 1280 && p.rows == 608);   // 1200 bytes -> 1280; 3 x 200 -> 608
    CHECK(p.align_width == 4 && p.align_height == 4 && p.scale_x == 2 && p.scale_y == 2);
    ClearRect r;
    CHECK(resolve_rect(p, 300, 200, &r) == MemStatus::BadArgument);   // not resolved in place
    // Without an MCS (UMS): none.
    SurfaceDesc ums = color(kRgba8, 64, 64, SurfaceTiling::Y, 4);
    ums.mcs = false;
    CHECK(plan(v, ums, &p) == MemStatus::Unsupported);
  }
}

void test_surface_state_and_color() {
  const Gen7Variant v = variant(0x0162), h = variant(0x0412);
  McsPlan p;
  // 10000 wide, 32 bpp, Y: 1250 bits -> 157 bytes -> two tiles.
  CHECK(plan(v, color(kRgba8, 10000, 100, SurfaceTiling::Y), &p) == MemStatus::Ok && p.pitch == 256);
  uint32_t dw6 = 0;
  CHECK(mcs_surface_dw6(p, 0x00123000, &dw6) == MemStatus::Ok && dw6 == (0x00123000u | (1u << 3) | 1u));
  CHECK(mcs_surface_dw6(p, 0x00123800, &dw6) == MemStatus::BadArgument);
  McsPlan wide = p;
  wide.pitch = 513 * 128;
  CHECK(mcs_surface_dw6(wide, 0x1000, &dw6) == MemStatus::BadArgument);
  wide.pitch = 512 * 128;
  CHECK(mcs_surface_dw6(wide, 0x1000, &dw6) == MemStatus::Ok && ((dw6 >> 3) & 0x1ff) == 511);

  uint32_t bits = 0;
  const uint32_t rb[4] = {kOne, kZero, kOne, kZero};
  CHECK(fast_clear_color(v, kRgba8, rb, &bits) && bits == ((1u << 31) | (1u << 29)));
  const uint32_t white[4] = {kOne, kOne, kOne, kOne};
  CHECK(fast_clear_color(h, kRgba32f, white, &bits) && bits == 0xf0000000u);
  const uint32_t black[4] = {0x80000000u, kZero, kZero, kOne};
  CHECK(fast_clear_color(v, kRgba16f, black, &bits) && bits == (1u << 28));
  const uint32_t half[4] = {kHalf, kZero, kZero, kZero};
  CHECK(!fast_clear_color(v, kRgba8, half, &bits));
  CHECK(!fast_clear_color(v, kRgba8Uint, white, &bits));   // integer format
  CHECK(!fast_clear_color(v, kR16, white, &bits));         // no fast clear for it
  CHECK(!fast_clear_color(v, 0x1ff, white, &bits));
  CHECK(fast_clear_color(v, kR32f, white, &bits));

  uint32_t blend[2];
  color_op_blend_state(blend);
  CHECK(blend[0] == 0 && blend[1] == (1u | 2u | (2u << 2)));
}

void test_rectangles() {
  McsPlan p;
  ClearRect r;
  CHECK(plan(variant(0x0162), color(kRgba8, 1000, 500, SurfaceTiling::Y), &p) == MemStatus::Ok);
  CHECK(fast_clear_rect(p, 10, 10, 300, 200, &r) == MemStatus::Ok && r.x0 == 0 && r.y0 == 0 && r.x1 == 6 && r.y1 == 4);
  CHECK(fast_clear_rect(p, 130, 129, 1000, 500, &r) == MemStatus::Ok && r.x0 == 2 && r.y0 == 2 && r.x1 == 16 && r.y1 == 8);
  CHECK(resolve_rect(p, 1000, 500, &r) == MemStatus::Ok && r.x0 == 0 && r.y0 == 0 && r.x1 == 250 && r.y1 == 250);
  CHECK(resolve_rect(p, 1001, 501, &r) == MemStatus::Ok && r.x1 == 251 && r.y1 == 251);
  CHECK(plan(variant(0x0412), color(kRgba8, 1000, 500, SurfaceTiling::Y), &p) == MemStatus::Ok);
  CHECK(fast_clear_rect(p, 10, 10, 300, 200, &r) == MemStatus::Ok && r.x1 == 8 && r.y1 == 4);   // 512 x 256
  CHECK(plan(variant(0x0162), color(kRgba8, 1000, 500, SurfaceTiling::X), &p) == MemStatus::Ok);
  CHECK(fast_clear_rect(p, 0, 0, 1000, 500, &r) == MemStatus::Ok && r.x1 == 8 && r.y1 == 16);   // 1024 / 128, 512 / 32
  CHECK(resolve_rect(p, 1000, 500, &r) == MemStatus::Ok && r.x1 == 125 && r.y1 == 500);
  CHECK(plan(variant(0x0162), color(kRgba8, 64, 64, SurfaceTiling::Y, 4), &p) == MemStatus::Ok);
  CHECK(fast_clear_rect(p, 5, 3, 33, 9, &r) == MemStatus::Ok && r.x0 == 0 && r.y0 == 0 && r.x1 == 6 && r.y1 == 6);
  CHECK(plan(variant(0x0162), color(kRgba8, 64, 64, SurfaceTiling::Y, 8), &p) == MemStatus::Ok);
  CHECK(fast_clear_rect(p, 5, 3, 33, 9, &r) == MemStatus::Ok && r.x0 == 2 && r.y0 == 0 && r.x1 == 18 && r.y1 == 6);
  CHECK(fast_clear_rect(p, 5, 5, 5, 9, &r) == MemStatus::BadArgument && fast_clear_rect(p, 0, 9, 4, 9, &r) == MemStatus::BadArgument);
  CHECK(fast_clear_rect(p, 0, 0, UINT32_MAX, 4, &r) == MemStatus::BadArgument);
  McsPlan none;
  CHECK(fast_clear_rect(none, 0, 0, 4, 4, &r) == MemStatus::BadArgument && resolve_rect(none, 4, 4, &r) == MemStatus::BadArgument);
}

ColorOpPlacement placement() {
  ColorOpPlacement p;
  p.depth_stencil_state = 0x2000;
  p.color_calc_state = 0x2040;
  p.blend_state = 0x2080;
  p.vertex_address = 0x00500000;
  p.ps_kernel = 0x1000;
  p.ps_binding_table = 0x400;
  p.ps_grf_start = 2;
  p.ps_constants = {0x3000, 1};
  return p;
}

void test_operations() {
  for (const uint16_t device : {0x0162, 0x0f31, 0x0412}) {
    const Gen7Variant v = variant(device);
    McsPlan p;
    CHECK(plan(v, color(kRgba8, 1000, 500, SurfaceTiling::Y), &p) == MemStatus::Ok);
    ClearRect r;
    CHECK(fast_clear_rect(p, 0, 0, 1000, 500, &r) == MemStatus::Ok);
    for (const bool resolve : {false, true}) {
      if (resolve) CHECK(resolve_rect(p, 1000, 500, &r) == MemStatus::Ok);
      std::vector<uint32_t> space(1024);
      IntelMemCommandWriter w(ArrayView<uint32_t>(space.data(), space.size()));
      IntelGen7PipeControl pcs(v, 0x100000);
      const MemStatus s = resolve ? emit_resolve(w, pcs, v, kScratch, p, r, placement()) : emit_fast_clear(w, pcs, v, kScratch, p, r, placement());
      CHECK(s == MemStatus::Ok);
      FakeIntelGen7CommandStream P;
      CHECK(P.parse(space.data(), static_cast<size_t>(w.count())));
      const Gen7Command* ps = P.first(op::kPs);
      CHECK(ps && ps->dw[1] == 0x1000 && (ps->dw[4] & (1u << 8)) == (resolve ? 0u : (1u << 8)) &&
            (ps->dw[4] & (1u << 6)) == (resolve ? (1u << 6) : 0u) && (ps->dw[4] & (1u << 11)) != 0 && ps->dw[5] == (2u << 16));
      const Gen7Command* wm = P.first(op::kWm);
      CHECK(wm && wm->dw[1] == (1u << 29));   // the shader runs; no HiZ operation; MSAA off
      CHECK(P.first(op::kBindingTablePs)->dw[1] == 0x400);
      const Gen7Command* rect = P.first(op::kDrawingRectangle);
      CHECK(rect && rect->dw[2] == ((r.x1 - 1) | ((r.y1 - 1) << 16)));
      // The closing flush: render target flush with CS stall, the last command.
      const Gen7Command& last = P.commands.back();
      CHECK(last.opcode == op::kPipeControl && (last.dw[1] & (1u << 12)) != 0 && (last.dw[1] & (1u << 20)) != 0);
      CHECK(P.index(op::kPrimitive) == static_cast<int>(P.commands.size()) - 2);
      // All or nothing.
      const uint32_t need = static_cast<uint32_t>(w.count());
      CHECK(need <= kColorOpMaxDwords);
      for (uint32_t size = 0; size < need; size += 7) {
        std::vector<uint32_t> small(size + 1);
        IntelMemCommandWriter sw(ArrayView<uint32_t>(small.data(), size));
        IntelGen7PipeControl pc2(v, 0x100000);
        const MemStatus t = resolve ? emit_resolve(sw, pc2, v, kScratch, p, r, placement()) : emit_fast_clear(sw, pc2, v, kScratch, p, r, placement());
        CHECK(t == MemStatus::NoSpace && sw.count() == 0);
      }
    }
  }
  // Multisampled: fast clear with the 4x settings; resolve refused; no shader refused.
  {
    const Gen7Variant v = variant(0x0412);
    McsPlan p;
    CHECK(plan(v, color(kRgba8, 64, 64, SurfaceTiling::Y, 4), &p) == MemStatus::Ok);
    ClearRect r;
    CHECK(fast_clear_rect(p, 0, 0, 64, 64, &r) == MemStatus::Ok && r.x1 == 8 && r.y1 == 32);
    std::vector<uint32_t> space(1024);
    IntelMemCommandWriter w(ArrayView<uint32_t>(space.data(), space.size()));
    IntelGen7PipeControl pcs(v, 0x100000);
    CHECK(emit_resolve(w, pcs, v, kScratch, p, r, placement()) == MemStatus::BadArgument);
    ColorOpPlacement none = placement();
    none.ps_kernel = 0;
    CHECK(emit_fast_clear(w, pcs, v, kScratch, p, r, none) == MemStatus::BadArgument && w.count() == 0);
    CHECK(emit_fast_clear(w, pcs, v, kScratch, p, r, placement()) == MemStatus::Ok);
    FakeIntelGen7CommandStream P;
    CHECK(P.parse(space.data(), static_cast<size_t>(w.count())));
    CHECK(P.first(op::kSampleMask)->dw[1] == 0xf && (P.first(op::kWm)->dw[1] & 3) == 3 && (P.first(op::kPs)->dw[4] & (1u << 8)) != 0);
  }
}

void test_state() {
  IntelGen7FastClearState s;
  using Use = IntelGen7FastClearState::Use;
  CHECK(!s.needs_resolve(Use::Sample) && !s.has_clear_blocks());
  s.fast_cleared(0xa0000000u);
  CHECK(s.has_clear_blocks() && s.color() == 0xa0000000u);
  CHECK(s.needs_resolve(Use::Sample) && s.needs_resolve(Use::Scanout) && s.needs_resolve(Use::CpuRead) && s.needs_resolve(Use::RenderWithoutMcs));
  CHECK(!s.needs_resolve(Use::RenderWithMcs, 0xa0000000u) && s.needs_resolve(Use::RenderWithMcs, 0xf0000000u));
  s.resolved();
  CHECK(!s.needs_resolve(Use::Sample) && !s.needs_resolve(Use::RenderWithMcs, 0xf0000000u));
}

}  // namespace

int main() {
  test_single_sampled_table();
  test_refusals();
  test_multisampled();
  test_surface_state_and_color();
  test_rectangles();
  test_operations();
  test_state();
  if (g_failed != 0) {
    printf("IntelGen7FastClearTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7FastClearTest: all passed\n");
  return 0;
}
