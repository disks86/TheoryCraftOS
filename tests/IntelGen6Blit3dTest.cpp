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

// 3D-pipeline blits and HiZ operations of the Sandy Bridge unit (Gen6SandyBridge.md 11.7, 11.11): the W-tile/Y-tile and 4x sample
// coordinate transforms as bijections over whole tiles, the command order and contents of a rectangle draw (vertex data in the state
// buffer, the vertex buffer pointing at it, the RECTLIST, every item stale afterwards), its all-or-nothing failure, and the three HiZ
// operations with their flushes, WM bits, DEPTH_STENCIL_STATE and tracker updates.
#include <set>
#include "FakeIntelGen6Batch.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Blit3d.hpp"

using namespace hardware::intel_gen6;
using namespace gen6_batch_test;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

namespace {

constexpr uint64_t kScratch = 0x20000;
const TierLimits& gt1() { return tier_limits(Tier::Gt1); }

struct State {
  explicit State(uint32_t dwords = 4096) : space(dwords, 0xCCCCCCCCu), buffer(ArrayView<uint32_t>(space.data(), space.size())) {}
  std::vector<uint32_t> space;
  StateBuffer buffer;
};

std::vector<uint32_t> opcodes_without_pipe_controls(const Decoded& d) {
  std::vector<uint32_t> out;
  for (const Command& c : d.commands)
    if (opcode(c.header) != 0x7A00) out.push_back(opcode(c.header));
  return out;
}
uint32_t pipe_controls(const Decoded& d) {
  uint32_t n = 0;
  for (const Command& c : d.commands) n += opcode(c.header) == 0x7A00;
  return n;
}

void test_transforms() {
  // A Y tile is 128 x 32 bytes, a W tile 64 x 64: the view maps one onto the other, every byte once.
  std::set<uint32_t> seen;
  for (uint32_t y = 0; y < 32; ++y)
    for (uint32_t x = 0; x < 128; ++x) {
      const Coord w = y_view_to_w(Coord{x, y});
      CHECK(w.x < 64 && w.y < 64);
      seen.insert(w.y * 64 + w.x);
      CHECK(w_to_y_view(w) == (Coord{x, y}));
    }
  CHECK(seen.size() == 64 * 64);
  // The transform repeats per tile.
  CHECK(y_view_to_w(Coord{128 + 5, 32 + 3}) == (Coord{64 + y_view_to_w(Coord{5, 3}).x, 64 + y_view_to_w(Coord{5, 3}).y}));
  CHECK(y_view_to_w(Coord{0, 0}) == (Coord{0, 0}) && y_view_to_w(Coord{1, 0}) == (Coord{1, 0}) && y_view_to_w(Coord{0, 1}) == (Coord{4, 0}));
  CHECK(y_view_to_w(Coord{2, 0}) == (Coord{0, 1}) && y_view_to_w(Coord{8, 0}) == (Coord{0, 2}) && y_view_to_w(Coord{4, 0}) == (Coord{2, 0}));
  // 4x interleaved: each 2 x 2 block of pixels becomes a 4 x 4 block of samples.
  std::set<uint32_t> samples;
  for (uint32_t y = 0; y < 8; ++y)
    for (uint32_t x = 0; x < 8; ++x)
      for (uint32_t s = 0; s < 4; ++s) {
        const Coord q = msaa_encode(Coord{x, y}, s);
        CHECK(q.x < 16 && q.y < 16);
        samples.insert(q.y * 16 + q.x);
        const MsaaSample back = msaa_decode(q);
        CHECK(back.pixel == (Coord{x, y}) && back.sample == s);
      }
  CHECK(samples.size() == 256);
  CHECK(msaa_encode(Coord{1, 1}, 3) == (Coord{3, 3}) && msaa_encode(Coord{2, 0}, 1) == (Coord{6, 0}));
  CHECK(stencil_y_view_size(Coord{64, 64}) == (Coord{128, 32}) && stencil_y_view_size(Coord{10, 7}) == (Coord{20, 4}));
}

RectDraw basic_draw(const RectAttribute* attrs, uint32_t count) {
  RectDraw d;
  d.width = 640;
  d.height = 480;
  d.x0 = 10;
  d.y0 = 20;
  d.x1 = 110;
  d.y1 = 70;
  d.z = 0.5f;
  d.attributes = ArrayView<const RectAttribute>(attrs, count);
  d.state_address = 0x800000;
  d.cc = CcPointers{0x40, 0x80, 0xC0, false, false, false};
  d.ps_binding_table = 0x100;
  d.ps_samplers = 0x200;
  d.wm.simd16 = PsKernel{true, 0x1000, 2};
  d.wm.writable_render_target = true;
  d.wm.binding_table_entries = 2;
  return d;
}

void test_rect_draw() {
  RectAttribute uv;
  const float values[3][4] = {{1, 1, 0, 1}, {0, 1, 0, 1}, {0, 0, 0, 1}};
  for (uint32_t v = 0; v < 3; ++v)
    for (uint32_t c = 0; c < 4; ++c) uv.value[v][c] = values[v][c];
  const RectDraw d = basic_draw(&uv, 1);
  State s;
  UrbState urb;
  DrawDirty dirty;
  dirty.emitted(kItemAll);
  Buffer b(2048);
  CHECK(emit_rect_draw(b.writer, s.buffer, urb, dirty, gt1(), d, kScratch) == MemStatus::Ok);
  CHECK(dirty.bits() == kItemAll && urb.emitted());
  const Decoded dec = decode(b.written());
  CHECK(dec.ok);
  const std::vector<uint32_t> order = {0x780D, 0x7805, 0x780E, 0x7801, 0x7802, 0x790D, 0x7818, 0x7812, 0x7815, 0x7810, 0x7816, 0x7811,
                                       0x7813, 0x7817, 0x7814, 0x780F, 0x7905, 0x790E, 0x790F, 0x7910, 0x7900, 0x7808, 0x7809, 0x7B00};
  CHECK(same(opcodes_without_pipe_controls(dec), order));
  CHECK(pipe_controls(dec) == 2 + 3 + 5);   // preamble, VS (preamble + 1), depth buffers (preamble + 3)
  // The vertex data: (x1, y1), (x0, y1), (x0, y0), each position z 1 then the attribute.
  CHECK(s.space[0] == float_bits(110) && s.space[1] == float_bits(70) && s.space[2] == float_bits(0.5f) && s.space[3] == float_bits(1));
  CHECK(s.space[8] == float_bits(10) && s.space[9] == float_bits(70) && s.space[16] == float_bits(10) && s.space[17] == float_bits(20));
  CHECK(s.space[4] == float_bits(1) && s.space[12] == float_bits(0) && s.space[13] == float_bits(1) && s.space[21] == float_bits(0));
  // The vertex buffer reads it from the state buffer's GPU address; the elements are the header, the position and the attribute.
  const Command vb = dec.commands[static_cast<size_t>(find(dec, 0x7808))];
  const std::vector<uint32_t> w = b.written();
  CHECK(vb.length == 5 && w[vb.offset + 1] == 32u && w[vb.offset + 2] == 0x800000u && w[vb.offset + 3] == 0x800000u + 95u);
  const Command ve = dec.commands[static_cast<size_t>(find(dec, 0x7809))];
  CHECK(ve.length == 7 && w[ve.offset + 2] == 0x22220000u && w[ve.offset + 4] == 0x11110000u && w[ve.offset + 5] == ((1u << 25) | 16u));
  const Command prim = dec.commands[static_cast<size_t>(find(dec, 0x7B00))];
  CHECK(w[prim.offset] == (0x7B000004u | (15u << 10)) && w[prim.offset + 1] == 3 && w[prim.offset + 3] == 1);
  // The CC pointers all marked changed; the PS binding table and samplers; the drawing rectangle and scissor of the area.
  const Command cc = dec.commands[static_cast<size_t>(find(dec, 0x780E))];
  CHECK(w[cc.offset + 1] == 0x41 && w[cc.offset + 2] == 0x81 && w[cc.offset + 3] == 0xC1);
  const Command bt = dec.commands[static_cast<size_t>(find(dec, 0x7801))];
  CHECK(w[bt.offset] == 0x78011302u && w[bt.offset + 1] == 0 && w[bt.offset + 2] == 0 && w[bt.offset + 3] == 0x100);
  const Command dr = dec.commands[static_cast<size_t>(find(dec, 0x7900))];
  CHECK(w[dr.offset + 2] == (639u | (479u << 16)));
  // The SF stage passes the attribute through without the viewport transform; the clip stage is off; VS and GS off.
  const Command clip = dec.commands[static_cast<size_t>(find(dec, 0x7812))];
  CHECK(w[clip.offset + 1] == 0 && w[clip.offset + 2] == 0 && w[clip.offset + 3] == 0);
  const Command vs = dec.commands[static_cast<size_t>(find(dec, 0x7810))];
  CHECK(w[vs.offset + 5] == 0);
  const Command sf = dec.commands[static_cast<size_t>(find(dec, 0x7813))];
  CHECK(((w[sf.offset + 1] >> 22) & 0x3Fu) == 1u && (w[sf.offset + 2] & 2u) == 0);
  // The URB entry of header + position + one attribute: one 128-byte row.
  const Command u = dec.commands[static_cast<size_t>(find(dec, 0x7805))];
  CHECK(((w[u.offset + 1] >> 16) & 0xFFu) == 0 && (w[u.offset + 1] & 0xFFFFu) == 256u);
  // A second draw emits every item again (3DSTATE_URB included), still without the GS-off flush.
  Buffer b2(2048);
  CHECK(emit_rect_draw(b2.writer, s.buffer, urb, dirty, gt1(), d, kScratch) == MemStatus::Ok);
  CHECK(pipe_controls(decode(b2.written())) == 10);

  // With a depth binding the real buffers are bound.
  SurfaceDesc dd;
  dd.usage = SurfaceUsage::Depth;
  dd.width = 640;
  dd.height = 480;
  SurfaceLayout depth, hiz;
  CHECK(compute_layout(dd, &depth) == LayoutError::Ok);
  dd.usage = SurfaceUsage::HiZ;
  dd.tiling = TileMode::HiZ;
  CHECK(compute_layout(dd, &hiz) == LayoutError::Ok);
  DepthBinding binding;
  binding.depth = &depth;
  binding.depth_address = 0x1000000;
  binding.hiz = &hiz;
  binding.hiz_address = 0x2000000;
  RectDraw with_depth = d;
  with_depth.depth = &binding;
  Buffer b3(2048);
  CHECK(emit_rect_draw(b3.writer, s.buffer, urb, dirty, gt1(), with_depth, kScratch) == MemStatus::Ok);
  const Decoded d3 = decode(b3.written());
  const std::vector<uint32_t> w3 = b3.written();
  CHECK(w3[d3.commands[static_cast<size_t>(find(d3, 0x7905))].offset + 2] == 0x1000000u);

  // No attributes: two elements; fourteen: sixteen.
  State s0;
  UrbState u0;
  Buffer b4(2048);
  CHECK(emit_rect_draw(b4.writer, s0.buffer, u0, dirty, gt1(), basic_draw(nullptr, 0), kScratch) == MemStatus::Ok);
  const Decoded d4 = decode(b4.written());
  CHECK(d4.commands[static_cast<size_t>(find(d4, 0x7809))].length == 5);
  RectAttribute many[kMaxRectAttributes + 1] = {};
  State s14;
  UrbState u14;
  Buffer b5(2048);
  CHECK(emit_rect_draw(b5.writer, s14.buffer, u14, dirty, gt1(), basic_draw(many, kMaxRectAttributes), kScratch) == MemStatus::Ok);
  const Decoded d5 = decode(b5.written());
  CHECK(d5.ok && d5.commands[static_cast<size_t>(find(d5, 0x7809))].length == 33);
  Buffer b6(2048);
  CHECK(emit_rect_draw(b6.writer, s14.buffer, u14, dirty, gt1(), basic_draw(many, kMaxRectAttributes + 1), kScratch) ==
            MemStatus::BadArgument &&
        b6.untouched());

  // All or nothing: a short writer, a full state buffer, bad arguments leave the writer, the state buffer and the URB state as they were.
  const uint32_t need = static_cast<uint32_t>(b.written().size());
  for (uint32_t size : {0u, 1u, need / 2, need - 1}) {
    State st;
    UrbState fresh;
    DrawDirty dd2;
    dd2.emitted(kItemAll);
    Buffer shortw(size);
    CHECK(emit_rect_draw(shortw.writer, st.buffer, fresh, dd2, gt1(), d, kScratch) == MemStatus::NoSpace);
    CHECK(shortw.untouched() && st.buffer.used_bytes() == 0 && !fresh.emitted() && dd2.bits() == 0);
  }
  State tiny(40);
  UrbState fresh;
  Buffer room(2048);
  CHECK(emit_rect_draw(room.writer, tiny.buffer, fresh, dirty, gt1(), d, kScratch) == MemStatus::NoSpace && room.untouched() &&
        tiny.buffer.used_bytes() == 0);
  auto refused = [&](const RectDraw& x, uint64_t scratch = kScratch) {
    State st;
    UrbState us;
    Buffer r(2048);
    return emit_rect_draw(r.writer, st.buffer, us, dirty, gt1(), x, scratch) == MemStatus::BadArgument && r.untouched() &&
           st.buffer.used_bytes() == 0;
  };
  RectDraw bad = d;
  bad.width = 0;
  CHECK(refused(bad));
  bad = d;
  bad.height = 8193;
  CHECK(refused(bad));
  bad = d;
  bad.x1 = __builtin_inff();
  CHECK(refused(bad));
  bad = d;
  bad.state_address = 0x800100;
  CHECK(refused(bad));
  bad = d;
  bad.samples = 2;
  CHECK(refused(bad));
  RectAttribute nan = uv;
  nan.value[1][2] = __builtin_nanf("");
  CHECK(refused(basic_draw(&nan, 1)));
  bad = d;
  bad.wm.simd16.offset = 0x1008;   // the kernel is 64-byte aligned
  CHECK(refused(bad));
  CHECK(refused(d, kScratch + 4));
}

void test_hiz_operations() {
  SurfaceDesc dd;
  dd.usage = SurfaceUsage::Depth;
  dd.depth_format = DepthFormat::D24UnormX8;
  dd.width = 256;
  dd.height = 128;
  dd.levels = 2;
  dd.layers = 2;
  SurfaceLayout depth, hiz;
  CHECK(compute_layout(dd, &depth) == LayoutError::Ok);
  dd.usage = SurfaceUsage::HiZ;
  dd.tiling = TileMode::HiZ;
  CHECK(compute_layout(dd, &hiz) == LayoutError::Ok);
  HizRequest r;
  r.binding.depth = &depth;
  r.binding.depth_address = 0x1000000;
  r.binding.hiz = &hiz;
  r.binding.hiz_address = 0x2000000;
  r.binding.level = 1;
  r.binding.base_layer = 1;
  r.binding.clear_value = 0.0f;
  r.state_address = 0x800000;
  HizTracker t;
  CHECK(t.init(2, 2));

  struct Case {
    HizOperation op;
    uint32_t wm_bit;
    uint32_t ds_dword2;
  };
  const Case cases[3] = {{HizOperation::DepthClear, 1u << 30, 0x04000000u},
                         {HizOperation::DepthResolve, 1u << 28, 0x8C000000u},
                         {HizOperation::HizResolve, 1u << 27, 0x04000000u}};
  for (const Case& c : cases) {
    State s;
    UrbState urb;
    DrawDirty dirty;
    dirty.emitted(kItemAll);
    r.operation = c.op;
    Buffer b(2048);
    CHECK(emit_hiz_operation(b.writer, s.buffer, urb, dirty, gt1(), r, kScratch, &t) == MemStatus::Ok);
    CHECK(dirty.bits() == kItemAll);
    const std::vector<uint32_t> w = b.written();
    const Decoded d = decode(w);
    CHECK(d.ok);
    // Before: preamble then render-target + depth flush with CS stall; after: preamble, depth stall, then depth flush + CS stall.
    CHECK(w[0] == 0x7A000002u && w[8] == 0x7A000002u && w[9] == (0x1000u | 0x1u | 0x100000u));
    const size_t n = w.size();
    CHECK(w[n - 4] == 0x7A000002u && w[n - 3] == (0x1u | 0x100000u) && w[n - 8] == 0x7A000002u && w[n - 7] == 0x2000u);
    // The WM: no kernel, the operation's bit, threads non-zero.
    const Command wm = d.commands[static_cast<size_t>(find(d, 0x7814))];
    CHECK(w[wm.offset + 1] == 0 && (w[wm.offset + 4] & 0x58000000u) == c.wm_bit && (w[wm.offset + 5] >> 25) != 0);
    // DEPTH_STENCIL_STATE of the operation.
    const Command cc = d.commands[static_cast<size_t>(find(d, 0x780E))];
    const uint32_t ds = (w[cc.offset + 2] & ~63u) / 4u;
    CHECK(s.space[ds + 2] == c.ds_dword2 && s.space[ds] == 0);
    // The whole level: 128 x 64, at LOD 1, layer 1; the clear value valid.
    const Command dr = d.commands[static_cast<size_t>(find(d, 0x7900))];
    CHECK(w[dr.offset + 2] == (127u | (63u << 16)));
    const Command db = d.commands[static_cast<size_t>(find(d, 0x7905))];
    CHECK(((w[db.offset + 3] >> 2) & 0xFu) == 1u && ((w[db.offset + 4] >> 10) & 0x7FFu) == 1u);
    const Command clear = d.commands[static_cast<size_t>(find(d, 0x7910))];
    CHECK(w[clear.offset] == 0x79108000u && w[clear.offset + 1] == 0);
    // The vertices cover the level.
    const Command vb = d.commands[static_cast<size_t>(find(d, 0x7808))];
    const uint32_t v = static_cast<uint32_t>(w[vb.offset + 2] - 0x800000u) / 4u;
    CHECK(s.space[v] == float_bits(128) && s.space[v + 1] == float_bits(64) && s.space[v + 4] == float_bits(0) &&
          s.space[v + 5] == float_bits(64));
    if (c.op == HizOperation::DepthClear) CHECK(!t.depth_valid(1, 1) && t.hiz_valid(1, 1) && t.depth_valid(1, 0));
    else CHECK(t.depth_valid(1, 1) && t.hiz_valid(1, 1));
  }
  // All or nothing, the tracker unchanged on failure.
  r.operation = HizOperation::DepthClear;
  {
    State s;
    UrbState urb;
    DrawDirty dirty;
    Buffer full(2048);
    CHECK(emit_hiz_operation(full.writer, s.buffer, urb, dirty, gt1(), r, kScratch, &t) == MemStatus::Ok);
    const uint32_t need = full.writer.count();
    t.depth_resolved(1, 1);
    for (uint32_t size : {0u, 8u, need / 2, need - 1}) {
      State st;
      UrbState u2;
      Buffer shortw(size);
      CHECK(emit_hiz_operation(shortw.writer, st.buffer, u2, dirty, gt1(), r, kScratch, &t) == MemStatus::NoSpace);
      CHECK(shortw.untouched() && st.buffer.used_bytes() == 0 && !u2.emitted() && t.depth_valid(1, 1));
    }
  }
  auto refused = [&](const HizRequest& x) {
    State st;
    UrbState us;
    DrawDirty dirty;
    Buffer b(2048);
    return emit_hiz_operation(b.writer, st.buffer, us, dirty, gt1(), x, kScratch, &t) == MemStatus::BadArgument && b.untouched() &&
           st.buffer.used_bytes() == 0;
  };
  HizRequest bad = r;
  bad.binding.hiz = nullptr;
  CHECK(refused(bad));
  bad = r;
  bad.binding.depth = nullptr;
  bad.binding.hiz = nullptr;
  CHECK(refused(bad));
  bad = r;
  bad.operation = HizOperation::None;
  CHECK(refused(bad));
  bad = r;
  bad.binding.layers = 2;
  CHECK(refused(bad));
  bad = r;
  bad.binding.level = 2;
  CHECK(refused(bad));
  // D16 levels whose width is not a multiple of 16 cannot be fast cleared (but can be resolved).
  SurfaceDesc d16;
  d16.usage = SurfaceUsage::Depth;
  d16.depth_format = DepthFormat::D16Unorm;
  d16.width = 100;
  d16.height = 64;
  SurfaceLayout depth16, hiz16;
  CHECK(compute_layout(d16, &depth16) == LayoutError::Ok);
  d16.usage = SurfaceUsage::HiZ;
  d16.tiling = TileMode::HiZ;
  CHECK(compute_layout(d16, &hiz16) == LayoutError::Ok);
  HizRequest r16;
  r16.binding.depth = &depth16;
  r16.binding.depth_address = 0x1000000;
  r16.binding.hiz = &hiz16;
  r16.binding.hiz_address = 0x2000000;
  r16.state_address = 0x800000;
  CHECK(refused(r16));
  r16.operation = HizOperation::DepthResolve;
  State st;
  UrbState us;
  DrawDirty dirty;
  Buffer ok(2048);
  CHECK(emit_hiz_operation(ok.writer, st.buffer, us, dirty, gt1(), r16, kScratch) == MemStatus::Ok);
}

}  // namespace

int main() {
  test_transforms();
  test_rect_draw();
  test_hiz_operations();
  if (g_failed) {
    printf("IntelGen6Blit3dTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen6Blit3dTest: all passed\n");
  return 0;
}
