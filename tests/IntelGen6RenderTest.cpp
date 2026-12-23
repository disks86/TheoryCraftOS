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

// The render batch of the Sandy Bridge unit (Gen6SandyBridge.md 11.1 to 11.3, 11.5, 11.10): packet assembly and its refusals, the
// state buffer's alignment and limits, the command buffer's reserve, the exact dwords of STATE_BASE_ADDRESS, its bracketing and the
// batch set-up, stale-state tracking, URB allocation and the GS-off flush, the query commands and result arithmetic; every emitter
// writes nothing when its writer is short or an argument is bad.
#include <string.h>
#include "FakeIntelGen6Batch.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Render.hpp"

using namespace hardware::intel_gen6;
using namespace gen6_batch_test;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

namespace {

constexpr uint64_t kScratch = 0x20000;
const std::vector<uint32_t> kPreamble = {0x7A000002, 0x00100002, 0, 0, 0x7A000002, 0x00004000, 0x00020004, 0};

void test_numbers() {
  CHECK(half_bits(0.0f) == 0x0000 && half_bits(-0.0f) == 0x8000);
  CHECK(half_bits(1.0f) == 0x3C00 && half_bits(-2.0f) == 0xC000 && half_bits(0.5f) == 0x3800);
  CHECK(half_bits(65504.0f) == 0x7BFF && half_bits(65520.0f) == 0x7C00 && half_bits(1e9f) == 0x7C00);   // rounds up to infinity
  CHECK(half_bits(__builtin_inff()) == 0x7C00 && (half_bits(__builtin_nanf("")) & 0x7E00) == 0x7E00);
  CHECK(half_bits(5.9604645e-8f) == 0x0001);          // the smallest subnormal
  CHECK(half_bits(6.1035156e-5f) == 0x0400);          // the smallest normal
  CHECK(half_bits(1e-9f) == 0x0000);
  CHECK(half_bits(1.0009765625f) == 0x3C01);          // exact
  CHECK(half_bits(1.00048828125f) == 0x3C00);         // halfway, ties to even (down)
  CHECK(half_bits(1.00146484375f) == 0x3C02);         // halfway, ties to even (up)
  CHECK(half_bits(0.333333f) == 0x3555);
  CHECK(round_clamped(2.5f, 0, 10) == 3 && round_clamped(-2.5f, -10, 10) == -3 && round_clamped(2.49f, 0, 10) == 2);
  CHECK(round_clamped(99.0f, 0, 10) == 10 && round_clamped(-5.0f, 0, 10) == 0 && round_clamped(__builtin_nanf(""), 1, 10) == 1);
  CHECK(round_clamped(16777215.0f, 0, 16777215.0f) == 16777215 && round_clamped(4194304.5f, 0, 1e9f) == 4194305);
  CHECK(round_clamped(255.9f, 0, 255.875f) == 255 && round_clamped(-255.9f, -255.875f, 0) == -255);   // the result stays in range
  CHECK(float_bits(1.0f) == 0x3F800000u);
}

void test_packet() {
  namespace u = cmd::x3dstate_urb;
  Packet p = Packet::command(u::kHeader, u::kDwords);
  CHECK(p.ok() && p.size() == 3 && p[0] == 0x78050001u);
  CHECK(p.set(u::kVsNumberOfUrbEntries, 0xFFFF) && p.ok());
  Packet q = Packet::command(u::kHeader, u::kDwords);
  CHECK(!q.set(u::kGsUrbEntryAllocationSize, 8) && !q.ok());          // 3 bits
  Packet r = Packet::command(u::kHeader, u::kDwords);
  CHECK(r.set(u::kVsUrbEntryAllocationSize, 1) && !r.set(u::kVsUrbEntryAllocationSize, 2) && !r.ok());   // a field set twice
  Packet s = Packet::command(cmd::x3dstate_cc_state_pointers::kHeader, 4);
  CHECK(!s.set_offset(cmd::x3dstate_cc_state_pointers::kPointerToBlendState, 0x20) && !s.ok());   // BLEND_STATE: 64-byte aligned
  Packet t = Packet::command(cmd::x3dstate_cc_state_pointers::kHeader, 4);
  CHECK(t.set_offset(cmd::x3dstate_cc_state_pointers::kPointerToBlendState, 0x40) && t[1] == 0x40);
  CHECK(!t.set_offset(cmd::x3dstate_cc_state_pointers::kPointerToBlendState, uint64_t{1} << 32, 1));
  Packet v = Packet::command(cmd::x3dprimitive::kHeader, 6);
  CHECK(v.set_signed(cmd::x3dprimitive::kBaseVertexLocation, -1) && v[5] == 0xFFFFFFFFu);
  Packet sf = Packet::command(cmd::x3dstate_sf::kHeader, 20);
  CHECK(!sf.set_signed(cmd::Field{1, 0, 4}, 8) && !sf.ok());          // a 4-bit signed field holds -8..7
  CHECK(!Packet::command(0x78000000, 300).ok() && !Packet::command(0x78000000, 1, 2).ok() && !Packet::structure(0).ok());
  CHECK(!Packet::structure(2).set(cmd::Field{2, 0, 1}, 1));            // outside the packet
  Packet f = Packet::structure(1);
  CHECK(!f.set_float(cmd::Field{0, 4, 16}, 1.0f));                     // floats are whole dwords
  // A spoiled packet emits nothing.
  Buffer b(16);
  CHECK(q.emit(b.writer) == MemStatus::BadArgument && b.untouched());
  CHECK(p.emit(b.writer) == MemStatus::Ok && b.writer.count() == 3);
  Buffer small(2);
  CHECK(p.emit(small.writer) == MemStatus::NoSpace && small.untouched());
}

void test_state_buffer() {
  std::vector<uint32_t> space(64, 0xDEADBEEFu);
  StateBuffer s(ArrayView<uint32_t>(space.data(), space.size()));
  CHECK(s.capacity_bytes() == 256);
  Optional<uint32_t> a = s.allocate(3, 4);
  CHECK(a && *a == 0 && s.used_bytes() == 12);
  Optional<uint32_t> b = s.allocate(6, 32);
  CHECK(b && *b == 32 && s.used_bytes() == 56);
  for (uint32_t i = 0; i < 14; ++i) CHECK(space[i] == 0);              // allocations and the padding between them are zeroed
  CHECK(space[14] == 0xDEADBEEFu);
  Optional<uint32_t> c = s.allocate(2, 64);
  CHECK(c && *c == 64);
  CHECK(!s.allocate(1, 3) && !s.allocate(0, 4) && !s.allocate(1, 8192));
  const uint32_t mark = s.mark();
  CHECK(!s.allocate(64, 4) && s.used_bytes() == mark);                  // does not fit: nothing taken
  CHECK(s.allocate(46, 4) && s.used_bytes() == 256 && !s.allocate(1, 4));
  s.rollback(mark);
  CHECK(s.used_bytes() == 72);
  CHECK(s.at(64, 2).size() == 2 && s.at(66, 1).size() == 0 && s.at(252, 2).size() == 0);
  Packet p = Packet::structure(2);
  p.set_dword(0, 7);
  p.set_dword(1, 9);
  Optional<uint32_t> w = s.write(p, 32);
  CHECK(w && *w == 96 && space[24] == 7 && space[25] == 9);
  Packet bad = Packet::structure(2);
  bad.spoil();
  CHECK(!s.write(bad, 32));
  s.reset();
  CHECK(s.used_bytes() == 0);
  // At most 64 KiB of the space is used (offsets must fit the 16-bit-aligned pointer fields of 11.1's buffer).
  std::vector<uint32_t> big(40000);
  StateBuffer large(ArrayView<uint32_t>(big.data(), big.size()));
  CHECK(large.capacity_bytes() == kStateBufferMaxBytes);
}

void test_render_batch() {
  std::vector<uint32_t> space(8, kFill);
  RenderBatch batch(ArrayView<uint32_t>(space.data(), space.size()));
  CHECK(batch.commands().capacity() == 4);                              // 16 bytes kept for the end
  CHECK(batch.commands().emit(0x11111111u));
  CHECK(batch.finished().empty());
  CHECK(batch.end() == MemStatus::Ok && batch.ended());
  CHECK(batch.finished().size() == 2 && space[1] == mi::kBatchBufferEnd);   // 1 + END: even, no pad
  std::vector<uint32_t> space2(8, kFill);
  RenderBatch odd(ArrayView<uint32_t>(space2.data(), space2.size()));
  CHECK(odd.commands().emit(1u) && odd.commands().emit(2u));
  CHECK(odd.end() == MemStatus::Ok && odd.finished().size() == 4 && space2[2] == mi::kBatchBufferEnd && space2[3] == mi::kNoop);
  std::vector<uint32_t> space3(8, kFill);
  RenderBatch full(ArrayView<uint32_t>(space3.data(), space3.size()));
  for (int i = 0; i < 4; ++i) CHECK(full.commands().emit(0u));
  CHECK(!full.commands().emit(0u));                                     // the reserve is not the commands'
  CHECK(full.end() == MemStatus::NoSpace && full.finished().empty());   // an incomplete batch must not run
  std::vector<uint32_t> tiny(4);
  RenderBatch none(ArrayView<uint32_t>(tiny.data(), tiny.size()));
  CHECK(none.end() == MemStatus::NotReady);
  // Exactly full: 4 dwords then END + NOOP in the reserve.
  std::vector<uint32_t> space4(8, kFill);
  RenderBatch exact(ArrayView<uint32_t>(space4.data(), space4.size()));
  for (int i = 0; i < 4; ++i) CHECK(exact.commands().emit(0u));
  CHECK(exact.end() == MemStatus::Ok && exact.finished().size() == 6);
}

const BaseAddresses kBases{0, 0x10000, 0x10000, 0, 0x200000};
const std::vector<uint32_t> kSba = {0x61010008, 0x00000001, 0x00010001, 0x00010001, 0x00000001,
                                    0x00200001, 0x00000001, 0xFFFFF001, 0x00000001, 0x00000001};

void test_state_base_address() {
  Buffer b;
  CHECK(emit_state_base_address(b.writer, kBases) == MemStatus::Ok && same(b.written(), kSba));
  BaseAddresses bad = kBases;
  bad.surface = 0x10800;
  Buffer c;
  CHECK(emit_state_base_address(c.writer, bad) == MemStatus::BadArgument && c.untouched());
  bad = kBases;
  bad.instruction = uint64_t{1} << 32;
  CHECK(!base_addresses_valid(bad));
  // 11.3: end-of-pipe sync, STATE_BASE_ADDRESS, invalidates.
  const std::vector<uint32_t> bracketed =
      cat(cat(cat(kPreamble, {0x7A000002, 0x00105001, 0x00020004, 0}), kSba), {0x7A000002, 0x00000C0C, 0, 0});
  Buffer d;
  CHECK(emit_state_base_address_bracketed(d.writer, kBases, kScratch) == MemStatus::Ok && same(d.written(), bracketed));
  CHECK(bracketed.size() == kBracketedBaseAddressDwords);
  every_short_writer(kBracketedBaseAddressDwords,
                     [](IntelMemCommandWriter& w) { return emit_state_base_address_bracketed(w, kBases, kScratch); });
  Buffer e;
  CHECK(emit_state_base_address_bracketed(e.writer, kBases, kScratch + 4) == MemStatus::BadArgument && e.untouched());
  // 11.2: flush, invalidate, PIPELINE_SELECT 3D, STATE_SIP 0, AA line parameters and stipple offset zero, the bracketed SBA.
  const std::vector<uint32_t> setup = cat(cat(cat(kPreamble, {0x7A000002, 0x00101001, 0, 0, 0x7A000002, 0x00000C0C, 0, 0, 0x69040000,
                                                              0x61020000, 0, 0x790A0001, 0, 0, 0x79060000, 0}),
                                              {}),
                                          bracketed);
  Buffer f;
  CHECK(emit_batch_setup(f.writer, kBases, kScratch) == MemStatus::Ok && same(f.written(), setup));
  CHECK(setup.size() == kBatchSetupDwords);
  every_short_writer(kBatchSetupDwords, [](IntelMemCommandWriter& w) { return emit_batch_setup(w, kBases, kScratch); });
  // The set-up decodes into whole commands.
  const Decoded dec = decode(setup);
  CHECK(dec.ok && dec.commands.size() == 13);
}

void test_dirty() {
  DrawDirty d;
  CHECK(d.bits() == kItemAll);
  d.emitted(kItemAll);
  CHECK(d.bits() == 0);
  d.after_base_address();
  CHECK(d.stale(kItemCcState) && d.stale(kItemBindingTables) && d.stale(kItemSamplers) && d.stale(kItemViewports) &&
        d.stale(kItemScissor) && !d.stale(kItemUrb) && !d.stale(kItemVs));
  d.emitted(kItemAll);
  d.changed(kItemUrb | 0x80000000u);
  CHECK(d.bits() == kItemUrb);
  d.after_3d_blit();
  CHECK(d.bits() == kItemAll);
  d.emitted(kItemAll);
  d.start_batch();
  CHECK(d.bits() == kItemAll);
}

void test_urb() {
  const TierLimits& gt1 = tier_limits(Tier::Gt1);
  const TierLimits& gt2 = tier_limits(Tier::Gt2);
  UrbConfig c;
  CHECK(compute_urb(gt1, UrbRequest{2, 1, false}, &c) == MemStatus::Ok && c.vs_entries == 128 && c.gs_entries == 0 && c.vs_size == 2);
  CHECK(compute_urb(gt2, UrbRequest{1, 1, false}, &c) == MemStatus::Ok && c.vs_entries == 256);          // 512 clamped
  CHECK(compute_urb(gt1, UrbRequest{2, 3, true}, &c) == MemStatus::Ok && c.vs_entries == 64 && c.gs_entries == 40 && c.gs_size == 3);
  CHECK(compute_urb(gt1, UrbRequest{5, 5, true}, &c) == MemStatus::Ok && c.vs_entries == 24 && c.gs_entries == 24);   // 25 -> 24
  CHECK(compute_urb(gt2, UrbRequest{3, 5, true}, &c) == MemStatus::Ok && c.vs_entries == 84 && c.gs_entries == 48);   // 85, 51
  CHECK(compute_urb(gt1, UrbRequest{0, 1, false}, &c) == MemStatus::BadArgument);
  CHECK(compute_urb(gt1, UrbRequest{6, 1, false}, &c) == MemStatus::BadArgument);
  CHECK(compute_urb(gt1, UrbRequest{1, 6, true}, &c) == MemStatus::BadArgument);
  CHECK(compute_urb(gt1, UrbRequest{1, 9, false}, &c) == MemStatus::Ok);   // the GS size does not matter without a GS

  UrbState s;
  UrbConfig with_gs, without_gs;
  CHECK(compute_urb(gt1, UrbRequest{2, 3, true}, &with_gs) == MemStatus::Ok);
  CHECK(compute_urb(gt1, UrbRequest{2, 1, false}, &without_gs) == MemStatus::Ok);
  CHECK(s.needs_emit(without_gs) && s.dwords(without_gs) == 3);
  Buffer a;
  CHECK(s.emit(a.writer, with_gs, kScratch) == MemStatus::Ok && same(a.written(), {0x78050001, 0x00010040, 0x00002802}));
  CHECK(!s.needs_emit(with_gs) && s.needs_emit(without_gs));
  CHECK(s.dwords(without_gs) == 3 + UrbState::kFlushDwords);
  // GS on to GS off: 3DSTATE_URB, then the end-of-pipe sync and the invalidates (11.5 step 5).
  const std::vector<uint32_t> off = cat(cat({0x78050001, 0x00010080, 0x00000000}, kPreamble),
                                        {0x7A000002, 0x00105021, 0x00020004, 0, 0x7A000002, 0x00000C18, 0, 0});
  {
    UrbState copy = s;
    every_short_writer(3 + UrbState::kFlushDwords, [&](IntelMemCommandWriter& w) {
      UrbState t = copy;
      const MemStatus st = t.emit(w, without_gs, kScratch);
      if (st != MemStatus::Ok) CHECK(t.last() == with_gs);   // a failed emit keeps the old allocation
      return st;
    });
  }
  Buffer b;
  CHECK(s.emit(b.writer, without_gs, kScratch) == MemStatus::Ok && same(b.written(), off));
  CHECK(!s.needs_emit(without_gs));
  // GS off to GS on, or off to off with another size: no flush.
  Buffer c2;
  CHECK(s.emit(c2.writer, with_gs, kScratch) == MemStatus::Ok && c2.writer.count() == 3);
  UrbState fresh;
  Buffer d;
  CHECK(fresh.emit(d.writer, without_gs, kScratch + 4) == MemStatus::Ok && d.writer.count() == 3);   // no flush: scratch unused
  UrbState gs_state;
  CHECK(gs_state.emit(d.writer, with_gs, kScratch) == MemStatus::Ok);
  Buffer e;
  CHECK(gs_state.emit(e.writer, without_gs, kScratch + 4) == MemStatus::BadArgument && e.untouched());
  // Hand-made allocations against the rules of step 3.
  UrbConfig bad = without_gs;
  bad.vs_entries = 20;
  CHECK(fresh.emit(e.writer, bad, kScratch) == MemStatus::BadArgument);
  bad.vs_entries = 130;
  CHECK(fresh.emit(e.writer, bad, kScratch) == MemStatus::BadArgument);
  bad = without_gs;
  bad.vs_size = 6;
  CHECK(fresh.emit(e.writer, bad, kScratch) == MemStatus::BadArgument && e.untouched());
  fresh.reset();
  CHECK(!fresh.emitted() && fresh.needs_emit(without_gs));
}

void test_queries() {
  Buffer a;
  CHECK(emit_depth_count(a.writer, 0x30008, kScratch) == MemStatus::Ok &&
        same(a.written(), cat(kPreamble, {0x7A000002, 0x0000A000, 0x0003000C, 0})));
  every_short_writer(kDepthCountDwords, [](IntelMemCommandWriter& w) { return emit_depth_count(w, 0x30008, kScratch); });
  Buffer b;
  CHECK(emit_depth_count(b.writer, 0x30004, kScratch) == MemStatus::BadArgument && b.untouched());
  CHECK(emit_timestamp(b.writer, 0x30010) == MemStatus::Ok && same(b.written(), {0x7A000002, 0x0000C000, 0x00030014, 0}));
  Buffer c;
  CHECK(emit_timestamp(c.writer, uint64_t{1} << 32) == MemStatus::BadArgument && c.untouched());
  Buffer d;
  CHECK(emit_counter_snapshot(d.writer, Counter::ClInvocations, 0x40000) == MemStatus::Ok &&
        same(d.written(), {0x7A000002, 0x00100002, 0, 0, 0x12400001, 0x2338, 0x40000, 0x12400001, 0x233C, 0x40004}));
  every_short_writer(kCounterSnapshotDwords, [](IntelMemCommandWriter& w) { return emit_counter_snapshot(w, Counter::PsDepth, 0x40000); });
  const Counter several[3] = {Counter::SoPrimitivesWritten, Counter::SoPrimitiveStorageNeeded, Counter::IaVertices};
  Buffer e;
  CHECK(emit_counter_snapshots(e.writer, ArrayView<const Counter>(several), 0x40000) == MemStatus::Ok && e.writer.count() == 4 + 18);
  CHECK(e.space[5] == 0x2288 && e.space[8] == 0x228C && e.space[11] == 0x2280 && e.space[17] == 0x2310 && e.space[21] == 0x40014);
  Buffer f;
  CHECK(emit_counter_snapshot(f.writer, static_cast<Counter>(11), 0x40000) == MemStatus::BadArgument && f.untouched());
  CHECK(emit_counter_snapshots(f.writer, ArrayView<const Counter>(), 0x40000) == MemStatus::BadArgument);
  CHECK(emit_counter_snapshot(f.writer, Counter::IaVertices, uint64_t{1} << 32) == MemStatus::BadArgument && f.untouched());
  // Every 11.10 counter register.
  const uint32_t regs[kCounterCount] = {0x2310, 0x2318, 0x2320, 0x2328, 0x2330, 0x2338, 0x2340, 0x2348, 0x2350, 0x2288, 0x2280};
  for (uint32_t i = 0; i < kCounterCount; ++i) CHECK(counter_register(static_cast<Counter>(i)) == regs[i]);
  // Results.
  CHECK(counter_delta(100, 350) == 250 && counter_delta(~uint64_t{0}, 4) == 5);
  CHECK(timestamp_ticks(0xFFFFFFFF0ull, 0x10ull) == 0x20ull);                // wraps at 36 bits
  CHECK(timestamp_delta_ns(0, 125) == 10000);                                 // 80 ns per tick
  CHECK(timestamp_ns(0xF000000000000001ull) == 80);                           // only 36 bits count
}

}  // namespace

int main() {
  test_numbers();
  test_packet();
  test_state_buffer();
  test_render_batch();
  test_state_base_address();
  test_dirty();
  test_urb();
  test_queries();
  if (g_failed) {
    printf("IntelGen6RenderTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen6RenderTest: all passed\n");
  return 0;
}
