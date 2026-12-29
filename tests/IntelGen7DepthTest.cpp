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

// Depth, stencil and HiZ (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11) and the rectangle draw they use: the binding group
// with its three PIPE_CONTROLs and every field spelled out from the Commands companion's bit positions (not the generated layouts),
// null buffers, Haswell's stencil enable, the HiZ layout, the clear value conversion against a floating-point reference, the three HiZ
// operations' state and rectangles, a whole HiZ operation split into commands and checked command by command (the Ivy Bridge
// PIPE_CONTROL before 3DSTATE_VS, the GT2 GS rule, the RECTLIST, the vertex elements, Haswell's PS sample mask), the constant slots of
// both generations, every refused argument, the all-or-nothing writes at every writer size, and the resolve bookkeeping.
#include <math.h>
#include <algorithm>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeIntelGen7CommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Depth.hpp"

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

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

struct Stream {
  std::vector<uint32_t> space = std::vector<uint32_t>(2048);
  IntelMemCommandWriter w{ArrayView<uint32_t>(space.data(), space.size())};
  FakeIntelGen7CommandStream parsed;
  bool parse() { return parsed.parse(space.data(), static_cast<size_t>(w.count())); }
};

uint32_t fbits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

struct Buffers {
  explicit Buffers(const Gen7Variant& v, uint32_t width = 100, uint32_t height = 60, uint32_t layers = 1) {
    SurfaceDesc d;
    d.kind = SurfaceKind::Depth;
    d.depth_format = DepthFormat::D24UnormX8;
    d.width = width;
    d.height = height;
    d.layers = layers;
    if (plan_surface(v, d, &depth_layout) != MemStatus::Ok) printf("depth plan\n");
    SurfaceDesc s = d;
    s.kind = SurfaceKind::Stencil;
    if (plan_surface(v, s, &stencil_layout) != MemStatus::Ok) printf("stencil plan\n");
    view.width = width;
    view.height = height;
    view.depth = layers;
    depth.present = true;
    depth.address = 0x01000000;
    depth.layout = &depth_layout;
    depth.format = DepthFormat::D24UnormX8;
    depth.mocs = 3;
    depth.hiz = true;
    depth.hiz_address = 0x02000000;
    if (plan_hiz(depth_layout, &depth.hiz_layout) != MemStatus::Ok) printf("hiz plan\n");
    depth.hiz_mocs = 5;
    stencil.present = true;
    stencil.address = 0x03000000;
    stencil.layout = &stencil_layout;
    stencil.mocs = 7;
    clear.value = 0x00abcdef;
    clear.valid = true;
  }
  SurfaceLayout depth_layout, stencil_layout;
  DepthView view;
  DepthBuffer depth;
  StencilBuffer stencil;
  DepthClearValue clear;
};

void test_hiz_layout_and_clear_value() {
  const Gen7Variant v = variant(0x0162);
  Buffers b(v);
  CHECK(b.depth_layout.tiling == SurfaceTiling::Y && b.stencil_layout.tiling == SurfaceTiling::W);
  HizLayout h;
  CHECK(plan_hiz(b.depth_layout, &h) == MemStatus::Ok && h.pitch == 128 && h.rows == 32 && h.size == 4096);
  SurfaceLayout big = b.depth_layout;
  big.width_px = 1000;
  big.height_px = 1000;
  CHECK(plan_hiz(big, &h) == MemStatus::Ok && h.pitch == 1024 && h.rows == 512 && h.size == 1024u * 512u);
  big.width_px = 129;
  big.height_px = 65;
  CHECK(plan_hiz(big, &h) == MemStatus::Ok && h.pitch == 256 && h.rows == 64);   // 17 x 4-row blocks -> 34 rows -> 64
  SurfaceLayout x = b.depth_layout;
  x.tiling = SurfaceTiling::X;
  CHECK(plan_hiz(x, &h) == MemStatus::BadArgument);
  x = b.depth_layout;
  x.width_px = 0;
  CHECK(plan_hiz(x, &h) == MemStatus::BadArgument);

  // The clear value in the buffer's format.
  CHECK(depth_clear_value(DepthFormat::D32Float, 0x3f000000u) == 0x3f000000u);
  CHECK(depth_clear_value(DepthFormat::D16Unorm, fbits(1.0f)) == 0xffff && depth_clear_value(DepthFormat::D24UnormX8, fbits(1.0f)) == 0xffffff);
  CHECK(depth_clear_value(DepthFormat::D16Unorm, fbits(0.5f)) == 32768 && depth_clear_value(DepthFormat::D24UnormX8, fbits(0.5f)) == 8388608);
  CHECK(depth_clear_value(DepthFormat::D16Unorm, fbits(0.25f)) == 16384 && depth_clear_value(DepthFormat::D16Unorm, 0) == 0);
  CHECK(depth_clear_value(DepthFormat::D16Unorm, fbits(-0.5f)) == 0 && depth_clear_value(DepthFormat::D16Unorm, fbits(2.0f)) == 0xffff);
  CHECK(depth_clear_value(DepthFormat::D16Unorm, 0x7fc00000u) == 0 && depth_clear_value(DepthFormat::D16Unorm, 0x7f800000u) == 0xffff);
  CHECK(depth_clear_value(DepthFormat::D24UnormX8, 0x00000001u) == 0);   // the smallest denormal
  // Against a double-precision reference over many values (round half away from zero = half up for these).
  uint32_t seed = 12345;
  int mismatches = 0;
  for (int i = 0; i < 200000; ++i) {
    seed = seed * 1664525u + 1013904223u;
    const float f = static_cast<float>(seed >> 8) / 16777216.0f * ((i & 1) ? 1.0f : 0.001f);
    for (const uint32_t n : {16u, 24u}) {
      const double max = static_cast<double>((1u << n) - 1);
      const uint32_t want = static_cast<uint32_t>(llround(static_cast<double>(f) * max));
      const uint32_t got = depth_clear_value(n == 16 ? DepthFormat::D16Unorm : DepthFormat::D24UnormX8, fbits(f));
      if (got != want) ++mismatches;
    }
  }
  CHECK(mismatches == 0);
}

void check_binding(const FakeIntelGen7CommandStream& p, const Buffers& b, bool hsw) {
  // Three PIPE_CONTROLs (depth stall; depth cache flush; depth stall), then the four commands in order.
  const auto& c = p.commands;
  CHECK(c.size() >= 7);
  if (c.size() < 7) return;
  const size_t n = c.size();
  CHECK(c[n - 7].opcode == op::kPipeControl && (c[n - 7].dw[1] & (1u << 13)) != 0 && (c[n - 7].dw[1] & 1u) == 0);
  CHECK(c[n - 6].opcode == op::kPipeControl && (c[n - 6].dw[1] & 1u) != 0 && (c[n - 6].dw[1] & (1u << 13)) == 0);
  CHECK(c[n - 5].opcode == op::kPipeControl && (c[n - 5].dw[1] & (1u << 13)) != 0);
  CHECK(c[n - 4].opcode == op::kDepthBuffer && c[n - 4].dw.size() == 7 && c[n - 4].dw[0] == 0x78050005u);
  CHECK(c[n - 3].opcode == op::kHierDepthBuffer && c[n - 3].dw.size() == 3 && c[n - 3].dw[0] == 0x78070001u);
  CHECK(c[n - 2].opcode == op::kStencilBuffer && c[n - 2].dw.size() == 3 && c[n - 2].dw[0] == 0x78060001u);
  CHECK(c[n - 1].opcode == op::kClearParams && c[n - 1].dw.size() == 3 && c[n - 1].dw[0] == 0x78040001u);
  const auto& d = c[n - 4].dw;
  const uint32_t want_dw1 = (b.depth_layout.hw_pitch - 1) | (3u << 18) | ((b.depth.hiz ? 1u : 0u) << 22) |
                            ((b.stencil.present && b.stencil.write ? 1u : 0u) << 27) | ((b.depth.write ? 1u : 0u) << 28) | (1u << 29);
  CHECK(d[1] == want_dw1);
  CHECK(d[2] == b.depth.address);
  CHECK(d[3] == (b.view.lod | ((b.view.width - 1) << 4) | ((b.view.height - 1) << 18)));
  CHECK(d[4] == (b.depth.mocs | (b.view.first_layer << 10) | ((b.view.depth - 1) << 21)));
  CHECK(d[5] == 0 && d[6] == ((b.view.layer_count - 1) << 21));
  const auto& hz = c[n - 3].dw;
  CHECK(hz[1] == ((b.depth.hiz_layout.pitch - 1) | (uint32_t{b.depth.hiz_mocs} << 25)) && hz[2] == b.depth.hiz_address);
  const auto& st = c[n - 2].dw;
  CHECK(st[1] == ((b.stencil_layout.hw_pitch - 1) | (uint32_t{b.stencil.mocs} << 25) | (hsw ? 1u << 31 : 0u)) && st[2] == b.stencil.address);
  CHECK(b.stencil_layout.hw_pitch == 2 * b.stencil_layout.row_pitch);
  CHECK(c[n - 1].dw[1] == b.clear.value && c[n - 1].dw[2] == 1);
}

void test_binding() {
  for (const uint16_t device : {0x0162, 0x0f31, 0x0412}) {
    const Gen7Variant v = variant(device);
    Buffers b(v, 100, 60, 6);
    b.view.first_layer = 2;
    b.view.layer_count = 3;
    Stream s;
    IntelGen7PipeControl pcs(v, 0x100000);
    CHECK(emit_depth_binding(s.w, pcs, v, b.view, b.depth, b.stencil, b.clear) == MemStatus::Ok);
    CHECK(s.parse() && s.parsed.commands.size() == 7);
    check_binding(s.parsed, b, v.hsw());
  }
  // Absent buffers: null surface type and zero addresses; HiZ off; no stencil enable.
  {
    const Gen7Variant v = variant(0x0412);
    Buffers b(v);
    b.depth.present = false;
    b.depth.hiz = false;
    b.stencil.present = false;
    b.clear.valid = false;
    Stream s;
    IntelGen7PipeControl pcs(v, 0x100000);
    CHECK(emit_depth_binding(s.w, pcs, v, b.view, b.depth, b.stencil, b.clear) == MemStatus::Ok && s.parse());
    const Gen7Command* d = s.parsed.first(op::kDepthBuffer);
    CHECK(d && (d->dw[1] >> 29) == 7 && d->dw[2] == 0 && ((d->dw[1] >> 18) & 7) == 5 && (d->dw[1] & (1u << 22)) == 0);
    const Gen7Command* h = s.parsed.first(op::kHierDepthBuffer);
    const Gen7Command* st = s.parsed.first(op::kStencilBuffer);
    CHECK(h && h->dw[1] == 0 && h->dw[2] == 0 && st && st->dw[1] == 0 && st->dw[2] == 0);
    CHECK(s.parsed.first(op::kClearParams)->dw[2] == 0);
  }
  // Stencil only: the depth command still null, with stencil writes enabled.
  {
    const Gen7Variant v = variant(0x0162);
    Buffers b(v);
    b.depth.present = false;
    b.depth.hiz = false;
    Stream s;
    IntelGen7PipeControl pcs(v, 0x100000);
    CHECK(emit_depth_binding(s.w, pcs, v, b.view, b.depth, b.stencil, b.clear) == MemStatus::Ok && s.parse());
    const Gen7Command* d = s.parsed.first(op::kDepthBuffer);
    CHECK(d && (d->dw[1] >> 29) == 7 && (d->dw[1] & (1u << 27)) != 0 && (d->dw[1] & (1u << 28)) == 0);
    CHECK((s.parsed.first(op::kStencilBuffer)->dw[1] & (1u << 31)) == 0);   // no enable bit before Haswell
  }
  // Cube depth buffers are bound as 2D arrays of their faces.
  {
    const Gen7Variant v = variant(0x0162);
    Buffers b(v, 64, 64, 1);
    b.view.dim = SurfaceDim::Cube;
    b.view.depth = 2;   // two cubes
    b.view.first_layer = 11;
    Stream s;
    IntelGen7PipeControl pcs(v, 0x100000);
    CHECK(emit_depth_binding(s.w, pcs, v, b.view, b.depth, b.stencil, b.clear) == MemStatus::Ok && s.parse());
    const Gen7Command* d = s.parsed.first(op::kDepthBuffer);
    CHECK(d && (d->dw[1] >> 29) == 1 && (d->dw[4] >> 21) == 11 && ((d->dw[4] >> 10) & 0x7ff) == 11);
    b.view.first_layer = 12;
    CHECK(emit_depth_binding(s.w, pcs, v, b.view, b.depth, b.stencil, b.clear) == MemStatus::BadArgument);
  }
  // Refusals.
  {
    const Gen7Variant v = variant(0x0162);
    auto refused = [&](auto change) {
      Buffers b(v);
      change(b);
      Stream s;
      IntelGen7PipeControl pcs(v, 0x100000);
      return emit_depth_binding(s.w, pcs, v, b.view, b.depth, b.stencil, b.clear) == MemStatus::BadArgument && s.w.count() == 0;
    };
    CHECK(refused([](Buffers& b) { b.depth.address += 0x800; }));
    CHECK(refused([](Buffers& b) { b.depth.hiz_address += 64; }));
    CHECK(refused([](Buffers& b) { b.stencil.address += 4; }));
    CHECK(refused([](Buffers& b) { b.depth_layout.tiling = SurfaceTiling::X; }));
    CHECK(refused([](Buffers& b) { b.stencil_layout.tiling = SurfaceTiling::Y; }));
    CHECK(refused([](Buffers& b) { b.depth.present = false; }));                       // HiZ without depth
    CHECK(refused([](Buffers& b) { b.depth.mocs = 16; }));
    CHECK(refused([](Buffers& b) { b.depth.layout = nullptr; }));
    CHECK(refused([](Buffers& b) { b.view.width = 16385; }));
    CHECK(refused([](Buffers& b) { b.view.first_layer = 1; }));                         // one layer
    CHECK(refused([](Buffers& b) { b.view.layer_count = 0; }));
    CHECK(refused([](Buffers& b) { b.view.lod = 16; }));
  }
  // All or nothing at every writer size.
  {
    const Gen7Variant v = variant(0x0162);
    Buffers b(v);
    Stream full;
    IntelGen7PipeControl ref(v, 0x100000);
    CHECK(emit_depth_binding(full.w, ref, v, b.view, b.depth, b.stencil, b.clear) == MemStatus::Ok);
    const uint32_t need = static_cast<uint32_t>(full.w.count());
    for (uint32_t size = 0; size < need; ++size) {
      std::vector<uint32_t> space(size + 1);
      IntelMemCommandWriter w(ArrayView<uint32_t>(space.data(), size));
      IntelGen7PipeControl pcs(v, 0x100000);
      CHECK(emit_depth_binding(w, pcs, v, b.view, b.depth, b.stencil, b.clear) == MemStatus::NoSpace && w.count() == 0);
    }
  }
}

void test_hiz_op_state() {
  HizOpState s;
  CHECK(plan_hiz_op(HizOp::DepthClear, 100, 61, 0, 0, &s) == MemStatus::Ok);
  CHECK(s.wm_bits == (1u << 30) && s.x1 == 104 && s.y1 == 64);
  CHECK(s.depth_stencil[0] == 0 && s.depth_stencil[1] == 0 && s.depth_stencil[2] == (1u << 26) && s.color_calc[0] == 0);
  CHECK(plan_hiz_op(HizOp::DepthClear, 8, 4, 0x0f, 0x42, &s) == MemStatus::Ok && s.x1 == 8 && s.y1 == 4);
  // Stencil test on, ALWAYS (0), pass op REPLACE (2) in bits 21:19, buffer write enable; write mask 23:16, test mask 31:24; reference.
  CHECK(s.depth_stencil[0] == ((1u << 31) | (2u << 19) | (1u << 18)));
  CHECK(s.depth_stencil[1] == ((0x0fu << 16) | (0xffu << 24)) && s.color_calc[0] == (0x42u << 24));
  CHECK(plan_hiz_op(HizOp::DepthResolve, 1, 1, 0, 0, &s) == MemStatus::Ok);
  CHECK(s.wm_bits == (1u << 28) && s.depth_stencil[2] == ((1u << 26) | (1u << 27) | (1u << 31)) && s.x1 == 8 && s.y1 == 4);
  CHECK(plan_hiz_op(HizOp::HizResolve, 9, 5, 0, 0, &s) == MemStatus::Ok);
  CHECK(s.wm_bits == (1u << 27) && s.depth_stencil[2] == (1u << 26) && s.x1 == 16 && s.y1 == 8);
  CHECK(plan_hiz_op(HizOp::DepthResolve, 8, 8, 1, 0, &s) == MemStatus::BadArgument);
  CHECK(plan_hiz_op(HizOp::HizResolve, 0, 8, 0, 0, &s) == MemStatus::BadArgument);
  CHECK(plan_hiz_op(HizOp::HizResolve, 8, 16385, 0, 0, &s) == MemStatus::BadArgument);
}

HizOpPlacement placement() {
  HizOpPlacement p;
  p.depth_stencil_state = 0x1000;
  p.color_calc_state = 0x1040;
  p.blend_state = 0x1080;
  p.vertex_address = 0x00400000;
  p.vertex_mocs = 2;
  return p;
}

void test_hiz_op() {
  for (const uint16_t device : {0x0162, 0x0152, 0x0f31, 0x0412}) {
    const Gen7Variant v = variant(device);
    Buffers b(v, 100, 60, 4);
    b.view.first_layer = 3;
    b.view.layer_count = 4;   // the operation binds one layer only
    b.view.first_layer = 2;
    HizOpState state;
    CHECK(plan_hiz_op(HizOp::DepthClear, 100, 60, 0xff, 9, &state) == MemStatus::Ok);
    HizOpPlacement p = placement();
    p.gs_was_enabled = true;
    Stream s;
    IntelGen7PipeControl pcs(v, 0x100000);
    CHECK(emit_hiz_op(s.w, pcs, v, kScratch, 1, b.view, b.depth, b.stencil, b.clear, state, p) == MemStatus::Ok);
    CHECK(s.parse());
    const auto& P = s.parsed;
    // The binding for the one layer, HiZ on, stencil written by the clear.
    const Gen7Command* d = P.first(op::kDepthBuffer);
    CHECK(d && (d->dw[1] & (1u << 22)) != 0 && (d->dw[1] & (1u << 27)) != 0 && (d->dw[1] & (1u << 28)) != 0);
    CHECK(d && ((d->dw[4] >> 10) & 0x7ff) == 2 && d->dw[6] == 0);
    // Order: binding, then the stages, then the draw, then the closing flush.
    CHECK(P.index(op::kClearParams) < P.index(op::kVs) && P.index(op::kVs) < P.index(op::kPrimitive));
    // After the draw only PIPE_CONTROLs: the depth-cache flush and the depth stall (split into two on Ivy Bridge and Bay Trail).
    uint32_t after = 0;
    for (size_t i = static_cast<size_t>(P.index(op::kPrimitive)) + 1; i < P.commands.size(); ++i) {
      CHECK(P.commands[i].opcode == op::kPipeControl);
      after |= P.commands[i].dw[1];
    }
    CHECK((after & 1u) != 0 && (after & (1u << 13)) != 0 && P.commands.back().opcode == op::kPipeControl);
    // Before 3DSTATE_VS: on Ivy Bridge the depth-stall write-immediate PIPE_CONTROL; on GT2 also the CS stall for the GS change.
    const int vs = P.index(op::kVs);
    const Gen7Command& before = P.commands[static_cast<size_t>(vs - 1)];
    if (v.ivb()) {
      CHECK(before.opcode == op::kPipeControl && (before.dw[1] & (1u << 13)) != 0 && ((before.dw[1] >> 14) & 3) == 1);
      CHECK(before.dw[2] == kScratch.address);
      const Gen7Command& stall = P.commands[static_cast<size_t>(vs - 2)];
      if (v.tier == 2) CHECK(stall.opcode == op::kPipeControl && (stall.dw[1] & (1u << 20)) != 0);
    } else {
      CHECK(before.opcode == op::kClearParams);
    }
    // Every stage off: VS, HS, TE, DS, GS, STREAMOUT all zero but the header.
    for (const uint32_t stage : {op::kVs, op::kHs, op::kTe, op::kDs, op::kGs, op::kStreamout}) {
      const Gen7Command* c = P.first(stage);
      CHECK(c != nullptr);
      if (!c) continue;
      for (size_t i = 1; i < c->dw.size(); ++i) CHECK(c->dw[i] == 0);
    }
    const Gen7Command* clip = P.first(op::kClip);
    CHECK(clip && clip->dw[1] == 0 && clip->dw[2] == (1u << 9) && clip->dw[3] == 0);
    const Gen7Command* sf = P.first(op::kSf);
    CHECK(sf && sf->dw[1] == (3u << 12) && sf->dw[2] == (1u << 29));   // D24 depth format, viewport off, solid; cull none, MSAA off
    const Gen7Command* sbe = P.first(op::kSbe);
    CHECK(sbe && sbe->dw.size() == 14 && sbe->dw[1] == ((1u << 4) | (1u << 11)));
    const Gen7Command* wm = P.first(op::kWm);
    CHECK(wm && wm->dw[1] == (1u << 30) && wm->dw[2] == (1u << 31));   // depth clear, no thread dispatch, per-pixel dispatch mode
    const Gen7Command* ps = P.first(op::kPs);
    CHECK(ps != nullptr);
    if (ps) {
      const uint32_t threads = resources(v).max_ps_threads - 1u;
      const uint32_t want = (1u << 1) | (v.hsw() ? (threads << 23) | (1u << 12) : (threads << 24));
      CHECK(ps->dw[1] == 0 && ps->dw[2] == 0 && ps->dw[4] == want && ps->dw[5] == 0);
    }
    CHECK(P.first(op::kBindingTablePs) == nullptr && P.first(op::kConstantPs) == nullptr);
    const Gen7Command* ms = P.first(op::kMultisample);
    CHECK(ms && ms->dw[1] == 0 && ms->dw[2] == 0x88);   // one sample at (0.5, 0.5)
    const Gen7Command* mask = P.first(op::kSampleMask);
    CHECK(mask && mask->dw[1] == 1);
    CHECK(P.first(op::kDepthStencilPointers)->dw[1] == (0x1000u | 1u) && P.first(op::kCcPointers)->dw[1] == (0x1040u | 1u) &&
          P.first(op::kBlendPointers)->dw[1] == (0x1080u | 1u));
    const Gen7Command* rect = P.first(op::kDrawingRectangle);
    CHECK(rect && rect->dw[1] == 0 && rect->dw[2] == (103u | (59u << 16)) && rect->dw[3] == 0);
    const Gen7Command* vb = P.first(op::kVertexBuffers);
    CHECK(vb && vb->dw.size() == 5 && vb->dw[1] == (12u | (1u << 14) | (2u << 16)) && vb->dw[2] == 0x00400000 && vb->dw[3] == 0x00400000 + 35 &&
          vb->dw[4] == 0);
    const Gen7Command* ve = P.first(op::kVertexElements);
    CHECK(ve && ve->dw.size() == 5);
    if (ve && ve->dw.size() == 5) {
      CHECK(ve->dw[1] == (1u << 25) && ve->dw[2] == ((2u << 28) | (2u << 24) | (2u << 20) | (2u << 16)));
      CHECK(ve->dw[3] == ((1u << 25) | (64u << 16)) && ve->dw[4] == ((1u << 28) | (1u << 24) | (1u << 20) | (3u << 16)));
    }
    const Gen7Command* prim = P.first(op::kPrimitive);
    CHECK(prim && prim->dw == std::vector<uint32_t>({0x7b000005u, 15, 3, 0, 1, 0, 0}));
  }
  // Without HiZ, without a stencil buffer for a stencil clear, multisampled.
  {
    const Gen7Variant v = variant(0x0412);
    Buffers b(v);
    HizOpState state;
    CHECK(plan_hiz_op(HizOp::DepthResolve, 100, 60, 0, 0, &state) == MemStatus::Ok);
    Stream s;
    IntelGen7PipeControl pcs(v, 0x100000);
    b.depth.hiz = false;
    CHECK(emit_hiz_op(s.w, pcs, v, kScratch, 1, b.view, b.depth, b.stencil, b.clear, state, placement()) == MemStatus::BadArgument);
    b.depth.hiz = true;
    HizOpState sc;
    CHECK(plan_hiz_op(HizOp::DepthClear, 100, 60, 1, 1, &sc) == MemStatus::Ok);
    b.stencil.present = false;
    CHECK(emit_hiz_op(s.w, pcs, v, kScratch, 1, b.view, b.depth, b.stencil, b.clear, sc, placement()) == MemStatus::BadArgument);
    CHECK(s.w.count() == 0);
    // 4x: MSAA rasterization on in SF and WM, sample mask 0xf, the 4x positions.
    b.stencil.present = true;
    CHECK(emit_hiz_op(s.w, pcs, v, kScratch, 4, b.view, b.depth, b.stencil, b.clear, state, placement()) == MemStatus::Ok && s.parse());
    CHECK(((s.parsed.first(op::kSf)->dw[2] >> 8) & 3) == 3 && (s.parsed.first(op::kWm)->dw[1] & 3) == 3);
    CHECK(s.parsed.first(op::kSampleMask)->dw[1] == 0xf && ((s.parsed.first(op::kMultisample)->dw[1] >> 1) & 7) == 2);
    uint32_t lo = 0, hi = 0;
    CHECK(sample_position_words(4, &lo, &hi) == MemStatus::Ok && s.parsed.first(op::kMultisample)->dw[2] == lo);
    // The depth-resolve state: NEVER with depth test on (the caller wrote it; the draw points at it).
    CHECK((s.parsed.first(op::kWm)->dw[1] & (1u << 28)) != 0 && (s.parsed.first(op::kStencilBuffer)->dw[1] >> 31) == 1);
    CHECK((s.parsed.first(op::kDepthBuffer)->dw[1] & (1u << 27)) == 0);   // stencil not written by a resolve
  }
  // All or nothing at every writer size.
  {
    const Gen7Variant v = variant(0x0162);
    Buffers b(v);
    HizOpState state;
    CHECK(plan_hiz_op(HizOp::HizResolve, 100, 60, 0, 0, &state) == MemStatus::Ok);
    Stream full;
    IntelGen7PipeControl ref(v, 0x100000);
    CHECK(emit_hiz_op(full.w, ref, v, kScratch, 1, b.view, b.depth, b.stencil, b.clear, state, placement()) == MemStatus::Ok);
    const uint32_t need = static_cast<uint32_t>(full.w.count());
    CHECK(need <= kHizOpMaxDwords);
    for (uint32_t size = 0; size < need; ++size) {
      std::vector<uint32_t> space(size + 1);
      IntelMemCommandWriter w(ArrayView<uint32_t>(space.data(), size));
      IntelGen7PipeControl pcs(v, 0x100000);
      CHECK(emit_hiz_op(w, pcs, v, kScratch, 1, b.view, b.depth, b.stencil, b.clear, state, placement()) == MemStatus::NoSpace &&
            w.count() == 0);
      // The counter is unchanged: the same full emission afterwards gives the same stream.
      Stream again;
      CHECK(emit_hiz_op(again.w, pcs, v, kScratch, 1, b.view, b.depth, b.stencil, b.clear, state, placement()) == MemStatus::Ok &&
            again.w.count() == need && std::equal(again.space.begin(), again.space.begin() + need, full.space.begin()));
    }
  }
}

void test_rect_draw_rules() {
  const Gen7Variant v = variant(0x0162), h = variant(0x0412);
  RectDraw base;
  base.x1 = 16;
  base.y1 = 16;
  base.vertex_address = 0x1000;
  auto status = [](const Gen7Variant& var, const RectDraw& d) {
    std::vector<uint32_t> space(512);
    IntelMemCommandWriter w(ArrayView<uint32_t>(space.data(), space.size()));
    IntelGen7PipeControl pcs(var, 0x100000);
    const MemStatus s = emit_rect_draw(w, pcs, var, kScratch, d);
    if (s != MemStatus::Ok && w.count() != 0) return MemStatus::Invalid;   // a refusal wrote something
    return s;
  };
  CHECK(status(v, base) == MemStatus::Ok);
  RectDraw d = base;
  d.x0 = 16;
  CHECK(status(v, d) == MemStatus::BadArgument);
  d = base;
  d.x1 = 16385;
  CHECK(status(v, d) == MemStatus::BadArgument);
  d = base;
  d.samples = 2;
  CHECK(status(v, d) == MemStatus::BadArgument);
  d = base;
  d.depth_stencil_state = 0x20;
  CHECK(status(v, d) == MemStatus::BadArgument);
  d = base;
  d.vertex_address = 2;
  CHECK(status(v, d) == MemStatus::BadArgument);
  d = base;
  d.wm_bits = kWmDepthBufferClear | kWmHizResolve;
  CHECK(status(v, d) == MemStatus::BadArgument);
  d = base;
  d.wm_bits = 1;   // not an operation bit
  CHECK(status(v, d) == MemStatus::BadArgument);
  d = base;
  d.ps_bits = kPsFastClear;   // a colour operation without a pixel shader
  CHECK(status(v, d) == MemStatus::BadArgument);
  d = base;
  d.ps_kernel = 0x40;
  d.wm_bits = kWmHizResolve;   // a HiZ operation with a pixel shader
  CHECK(status(v, d) == MemStatus::BadArgument);
  d = base;
  d.ps_kernel = 0x40;
  d.ps_bits = kPsFastClear | kPsResolve;
  CHECK(status(v, d) == MemStatus::BadArgument);
  d = base;
  d.ps_kernel = 0x41;
  CHECK(status(v, d) == MemStatus::BadArgument);
  d = base;
  d.ps_constants = {0x2000, 1};   // constants without a kernel
  CHECK(status(v, d) == MemStatus::BadArgument);
  d = base;
  d.ps_kernel = 0x40;
  d.ps_binding_table = 0x10;
  CHECK(status(v, d) == MemStatus::BadArgument);
  d.ps_binding_table = 0x20;
  d.ps_constants = {0x2010, 1};
  CHECK(status(v, d) == MemStatus::BadArgument);
  d.ps_constants = {0x2000, 1};
  CHECK(status(v, d) == MemStatus::Ok && status(h, d) == MemStatus::Ok);
  // A kernel: thread dispatch on, the binding table pointer, the constants in slot 0 (Ivy Bridge) or 3 (Haswell).
  for (const Gen7Variant* var : {&v, &h}) {
    Stream s;
    IntelGen7PipeControl pcs(*var, 0x100000);
    d.ps_bits = kPsResolve;
    d.ps_grf_start = 3;
    d.ps_binding_entries = 1;
    CHECK(emit_rect_draw(s.w, pcs, *var, kScratch, d) == MemStatus::Ok && s.parse());
    CHECK((s.parsed.first(op::kWm)->dw[1] & (1u << 29)) != 0);
    const Gen7Command* ps = s.parsed.first(op::kPs);
    CHECK(ps && ps->dw[1] == 0x40 && ps->dw[2] == (1u << 18) && (ps->dw[4] & ((1u << 6) | (1u << 11))) == ((1u << 6) | (1u << 11)) &&
          ps->dw[5] == (3u << 16));
    CHECK(s.parsed.first(op::kBindingTablePs)->dw[1] == 0x20);
    const Gen7Command* c = s.parsed.first(op::kConstantPs);
    CHECK(c && c->dw.size() == 7);
    if (c && c->dw.size() == 7) {
      if (var->hsw()) CHECK(c->dw[2] == (1u << 16) && c->dw[1] == 0 && c->dw[6] == 0x2000 && c->dw[3] == 0);
      else CHECK(c->dw[1] == 1 && c->dw[3] == 0x2000 && c->dw[6] == 0);
    }
  }
}

void test_constants_and_floats() {
  const Gen7Variant v = variant(0x0162), h = variant(0x0412);
  uint32_t body[6];
  const ConstantRange two[] = {{0x1000, 4}, {0x2000, 8}};
  CHECK(encode_constants(v, ArrayView<const ConstantRange>(two), 1, body) == MemStatus::Ok);
  CHECK(body[0] == (4u | (8u << 16)) && body[1] == 0 && body[2] == (0x1000u | 1u) && body[3] == 0x2000 && body[4] == 0 && body[5] == 0);
  CHECK(encode_constants(h, ArrayView<const ConstantRange>(two), 1, body) == MemStatus::Ok);
  CHECK(body[0] == 0 && body[1] == (4u | (8u << 16)) && body[2] == 1u && body[4] == 0x1000 && body[5] == 0x2000);
  const ConstantRange four[] = {{0x1000, 16}, {0x2000, 16}, {0x3000, 16}, {0x4000, 16}};
  CHECK(encode_constants(h, ArrayView<const ConstantRange>(four), 0, body) == MemStatus::Ok && body[2] == 0x1000 && body[5] == 0x4000);
  const ConstantRange over[] = {{0x1000, 32}, {0x2000, 33}};
  CHECK(encode_constants(v, ArrayView<const ConstantRange>(over), 0, body) == MemStatus::BadArgument);
  const ConstantRange five[] = {{0x1000, 1}, {0x2000, 1}, {0x3000, 1}, {0x4000, 1}, {0x5000, 1}};
  CHECK(encode_constants(v, ArrayView<const ConstantRange>(five), 0, body) == MemStatus::BadArgument);
  const ConstantRange bad[] = {{0x1010, 1}};
  CHECK(encode_constants(v, ArrayView<const ConstantRange>(bad), 0, body) == MemStatus::BadArgument);
  const ConstantRange empty[] = {{0x1000, 0}};
  CHECK(encode_constants(v, ArrayView<const ConstantRange>(empty), 0, body) == MemStatus::BadArgument);
  CHECK(encode_constants(v, ArrayView<const ConstantRange>(two), 32, body) == MemStatus::BadArgument);
  CHECK(encode_constants(v, ArrayView<const ConstantRange>(), 0, body) == MemStatus::Ok && body[0] == 0 && body[2] == 0);

  // Whole numbers as float bits; vertex buffer allocation; the vertex order.
  for (uint32_t x = 0; x <= (1u << 24); x += (x < 4096 ? 1u : 4099u)) CHECK(float_bits_of(x) == fbits(static_cast<float>(x)));
  CHECK(float_bits_of(1u << 24) == fbits(16777216.0f) && float_bits_of(0xffffffffu) == fbits(4294967040.0f));
  CHECK(rect_vertex_allocation(v) == 40 && rect_vertex_allocation(h) == 36 && rect_vertex_allocation(variant(0x0f31)) == 36);
  uint32_t vtx[kRectVertexDwords];
  rect_vertices(1, 2, 3, 4, 0x3f800000u, vtx);
  CHECK(vtx[0] == fbits(3) && vtx[1] == fbits(4) && vtx[2] == 0x3f800000u && vtx[3] == fbits(1) && vtx[4] == fbits(4) &&
        vtx[6] == fbits(1) && vtx[7] == fbits(2) && vtx[8] == 0x3f800000u);
}

void test_hiz_state() {
  IntelGen7HizState s;
  CHECK(s.reset(0, 1) == MemStatus::BadArgument && s.reset(16, 1) == MemStatus::BadArgument && s.reset(1, 2049) == MemStatus::BadArgument);
  CHECK(s.reset(3, 6) == MemStatus::Ok);
  HizOp opv = HizOp::DepthClear;
  // New: HiZ is stale, nothing to resolve into the depth buffer.
  CHECK(s.needs(0, 0, IntelGen7HizState::Use::RenderWithHiz, &opv) && opv == HizOp::HizResolve);
  CHECK(!s.needs(0, 0, IntelGen7HizState::Use::Sample, &opv));
  s.rendered_with_hiz(1, 2);   // (a depth clear or a draw with HiZ)
  CHECK(!s.needs(1, 2, IntelGen7HizState::Use::RenderWithHiz, &opv));
  CHECK(s.needs(1, 2, IntelGen7HizState::Use::Sample, &opv) && opv == HizOp::DepthResolve);
  CHECK(s.needs(1, 2, IntelGen7HizState::Use::CpuAccess, &opv) && s.needs(1, 2, IntelGen7HizState::Use::RenderWithoutHiz, &opv));
  CHECK(!s.needs(1, 3, IntelGen7HizState::Use::Sample, &opv) && !s.needs(2, 2, IntelGen7HizState::Use::Sample, &opv));
  s.resolved_depth(1, 2);
  CHECK(!s.needs(1, 2, IntelGen7HizState::Use::Sample, &opv) && !s.needs(1, 2, IntelGen7HizState::Use::RenderWithHiz, &opv));
  s.written_without_hiz(1, 2);
  CHECK(s.needs(1, 2, IntelGen7HizState::Use::RenderWithHiz, &opv) && opv == HizOp::HizResolve);
  s.resolved_hiz(1, 2);
  CHECK(!s.needs(1, 2, IntelGen7HizState::Use::RenderWithHiz, &opv));
  // Out of range: ignored, never "needed".
  s.rendered_with_hiz(3, 0);
  s.rendered_with_hiz(0, 6);
  CHECK(!s.needs(3, 0, IntelGen7HizState::Use::Sample, &opv) && !s.needs(0, 6, IntelGen7HizState::Use::RenderWithHiz, &opv));
  // The largest record.
  CHECK(s.reset(kMaxSurfaceLevels, IntelGen7HizState::kMaxSlices) == MemStatus::Ok);
  s.rendered_with_hiz(kMaxSurfaceLevels - 1, IntelGen7HizState::kMaxSlices - 1);
  CHECK(s.needs(kMaxSurfaceLevels - 1, IntelGen7HizState::kMaxSlices - 1, IntelGen7HizState::Use::Sample, &opv));
}

}  // namespace

int main() {
  test_hiz_layout_and_clear_value();
  test_binding();
  test_hiz_op_state();
  test_hiz_op();
  test_rect_draw_rules();
  test_constants_and_floats();
  test_hiz_state();
  if (g_failed != 0) {
    printf("IntelGen7DepthTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7DepthTest: all passed\n");
  return 0;
}
