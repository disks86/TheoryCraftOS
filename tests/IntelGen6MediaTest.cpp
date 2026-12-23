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

// The media pipeline of the Sandy Bridge unit (Gen6SandyBridge.Video.md section 4): the exact dwords of MEDIA_VFE_STATE (every field
// of the 4.2 table, the scoreboard deltas), MEDIA_CURBE_LOAD, MEDIA_INTERFACE_DESCRIPTOR_LOAD, INTERFACE_DESCRIPTOR_DATA, MEDIA_OBJECT
// and MEDIA_STATE_FLUSH, the URB budget per tier, and the 4.1 order (flush first, PIPELINE_SELECT once per context, state before
// objects, no state after objects without a fence, only scoreboard changes after MEDIA_STATE_FLUSH); every refusal writes nothing.
#include "FakeIntelGen6Batch.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Media.hpp"

using namespace hardware::intel_gen6;
using namespace gen6_batch_test;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

namespace {

const TierLimits& gt1() { return tier_limits(Tier::Gt1); }
const TierLimits& gt2() { return tier_limits(Tier::Gt2); }

MediaVfe basic_vfe() {
  MediaVfe v;
  v.max_threads = 24;
  v.urb_entries = 16;
  v.urb_entry_size = 2;
  v.curbe_size = 8;
  return v;
}

void test_vfe() {
  // Every field at a distinct value.
  MediaVfe v;
  v.scratch_base = 0x12400;   // 1 KiB aligned
  v.scratch_kib = 12;
  v.stack_size = 11;
  v.max_threads = 60;
  v.urb_entries = 64;
  v.urb_entry_size = 4;
  v.curbe_size = 100;
  v.reset_gateway_timer = true;
  v.bypass_gateway = true;
  v.fast_preempt = true;
  v.scoreboard.enable = true;
  v.scoreboard.non_stalling = true;
  v.scoreboard.mask = 0xA5;
  const int8_t dx[8] = {-1, 0, 1, -8, 7, 2, -2, 3};
  const int8_t dy[8] = {0, -1, -1, 7, -8, 1, 4, -3};
  for (int i = 0; i < 8; ++i) {
    v.scoreboard.delta_x[i] = dx[i];
    v.scoreboard.delta_y[i] = dy[i];
  }
  Buffer b;
  CHECK(emit_media_vfe_state(b.writer, gt2(), v) == MemStatus::Ok);
  auto nib = [](int8_t x) { return static_cast<uint32_t>(x) & 0xFu; };
  uint32_t d6 = 0, d7 = 0;
  for (int i = 0; i < 4; ++i) d6 |= (nib(dx[i]) | (nib(dy[i]) << 4)) << (8 * i);
  for (int i = 0; i < 4; ++i) d7 |= (nib(dx[4 + i]) | (nib(dy[4 + i]) << 4)) << (8 * i);
  CHECK(d6 == 0x78F1F00Fu);   // (-1,0) (0,-1) (1,-1) (-8,7) by hand
  const std::vector<uint32_t> want = {
      0x70000006u,
      0x12400u | (11u << 4) | 11u,                               // base, stack 11, scratch 12 KiB -> 11
      (59u << 16) | (64u << 8) | (1u << 7) | (1u << 6) | (1u << 5),
      0,
      (4u << 16) | 100u,
      (1u << 31) | (1u << 30) | 0xA5u,
      d6,
      d7,
  };
  CHECK(same(b.written(), want));
  every_short_writer(kMediaVfeDwords, [&](IntelMemCommandWriter& w) { return emit_media_vfe_state(w, gt2(), v); });

  // A plain one: no scratch, the scoreboard off.
  Buffer c;
  CHECK(emit_media_vfe_state(c.writer, gt1(), basic_vfe()) == MemStatus::Ok);
  CHECK(same(c.written(), {0x70000006u, 0, (23u << 16) | (16u << 8), 0, (2u << 16) | 8u, 0, 0, 0}));

  // Refusals: each writes nothing.
  auto refused = [](const TierLimits& limits, const MediaVfe& bad) {
    Buffer r;
    CHECK(emit_media_vfe_state(r.writer, limits, bad) == MemStatus::BadArgument);
    CHECK(r.untouched());
  };
  MediaVfe bad = basic_vfe();
  bad.scratch_kib = 1;
  bad.scratch_base = 0x200;   // not 1 KiB aligned
  refused(gt1(), bad);
  bad = basic_vfe();
  bad.scratch_base = 0x400;   // a base without scratch
  refused(gt1(), bad);
  bad = basic_vfe();
  bad.scratch_kib = 13;
  refused(gt1(), bad);
  bad = basic_vfe();
  bad.stack_size = 12;
  refused(gt1(), bad);
  bad = basic_vfe();
  bad.max_threads = 0;
  refused(gt1(), bad);
  bad = basic_vfe();
  bad.max_threads = 25;   // GT1: 6 EUs x 4 threads
  refused(gt1(), bad);
  bad.max_threads = 60;   // GT2: 12 x 5
  Buffer ok;
  CHECK(emit_media_vfe_state(ok.writer, gt2(), bad) == MemStatus::Ok);
  bad.max_threads = 61;
  refused(gt2(), bad);
  bad = basic_vfe();
  bad.urb_entries = 65;
  refused(gt1(), bad);
  bad = basic_vfe();
  bad.scoreboard.delta_x[3] = 8;
  refused(gt1(), bad);
  bad = basic_vfe();
  bad.scoreboard.delta_y[7] = -9;
  refused(gt1(), bad);

  // The URB budget: entry size * entries + CURBE + 32 <= 1024 (GT1) or 2048 (GT2) registers.
  CHECK(media_urb_registers(gt1()) == 1024 && media_urb_registers(gt2()) == 2048);
  MediaVfe budget = basic_vfe();
  budget.urb_entries = 64;
  budget.urb_entry_size = 15;
  budget.curbe_size = 1024 - 32 - 960;   // exactly full on GT1
  CHECK(media_vfe_valid(gt1(), budget));
  budget.curbe_size += 1;
  CHECK(!media_vfe_valid(gt1(), budget));
  CHECK(media_vfe_valid(gt2(), budget));
  budget.urb_entry_size = 0xFFFF;   // a large product must not wrap into a small one
  CHECK(!media_vfe_valid(gt2(), budget));
  budget.urb_entry_size = 0x10000;
  CHECK(!media_vfe_valid(gt2(), budget));

  // Only the scoreboard differs.
  MediaVfe a = basic_vfe(), s = basic_vfe();
  s.scoreboard.enable = true;
  s.scoreboard.delta_x[0] = -1;
  CHECK(a.same_except_scoreboard(s) && !(a.scoreboard == s.scoreboard));
  s.curbe_size = 4;
  CHECK(!a.same_except_scoreboard(s));
}

void test_loads_and_descriptors() {
  Buffer b;
  CHECK(emit_media_curbe_load(b.writer, 256, 0x1040, 8) == MemStatus::Ok);
  CHECK(emit_media_descriptor_load(b.writer, 3, 0x2020) == MemStatus::Ok);
  CHECK(same(b.written(), {0x70010002u, 0, 256, 0x1040, 0x70020002u, 0, 96, 0x2020}));
  every_short_writer(kMediaCurbeLoadDwords, [](IntelMemCommandWriter& w) { return emit_media_curbe_load(w, 32, 0, 1); });
  every_short_writer(kMediaDescriptorLoadDwords, [](IntelMemCommandWriter& w) { return emit_media_descriptor_load(w, 31, 0); });
  auto refused = [](MemStatus st, const Buffer& r) { CHECK(st == MemStatus::BadArgument && r.untouched()); };
  {
    Buffer r;
    refused(emit_media_curbe_load(r.writer, 0, 0, 8), r);
  }
  {
    Buffer r;
    refused(emit_media_curbe_load(r.writer, 48, 0, 8), r);   // not a multiple of 32
  }
  {
    Buffer r;
    refused(emit_media_curbe_load(r.writer, 288, 0, 8), r);   // more than the allocation of 8 registers
  }
  {
    Buffer r;
    refused(emit_media_curbe_load(r.writer, 32, 0x10, 8), r);   // offset not 32-byte aligned
  }
  {
    Buffer r;
    refused(emit_media_descriptor_load(r.writer, 0, 0), r);
  }
  {
    Buffer r;
    refused(emit_media_descriptor_load(r.writer, 32, 0), r);   // 1024 bytes: above 992
  }
  {
    Buffer r;
    refused(emit_media_descriptor_load(r.writer, 1, 0x30 + 4), r);
  }

  // INTERFACE_DESCRIPTOR_DATA: every field.
  MediaInterfaceDescriptor d;
  d.kernel_offset = 0x1240;
  d.software_exception = d.mask_stack_exception = d.illegal_opcode_exception = true;
  d.alternate_float = d.high_priority = d.single_program_flow = true;
  d.sampler_offset = 0x3E0;
  d.sampler_count = 5;   // group 2: 5 to 8
  d.binding_table_offset = 0x7A0;
  d.binding_table_entries = 31;
  d.curbe_read_length = 4;
  d.curbe_read_offset = 2;
  d.barrier_id = 15;
  const Packet p = media_interface_descriptor(d);
  CHECK(p.ok() && p.size() == 8);
  const uint32_t want[8] = {0x1240, (1u << 7) | (1u << 11) | (1u << 13) | (1u << 16) | (1u << 17) | (1u << 18), 0x3E0u | (2u << 2),
                            0x7A0u | 31u, (4u << 16) | 2u, 15u, 0, 0};
  for (uint32_t i = 0; i < 8; ++i) CHECK(p[i] == want[i]);
  const uint32_t groups[17] = {0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4};
  for (uint32_t n = 0; n <= 16; ++n) {
    MediaInterfaceDescriptor e;
    e.sampler_count = n;
    const Packet q = media_interface_descriptor(e);
    CHECK(q.ok() && ((q[2] >> 2) & 7u) == groups[n]);
  }
  auto spoiled = [](void (*change)(MediaInterfaceDescriptor&)) {
    MediaInterfaceDescriptor e;
    change(e);
    CHECK(!media_interface_descriptor(e).ok());
  };
  spoiled([](MediaInterfaceDescriptor& e) { e.kernel_offset = 0x1220; });   // not 64-byte aligned
  spoiled([](MediaInterfaceDescriptor& e) { e.sampler_offset = 0x10; });
  spoiled([](MediaInterfaceDescriptor& e) { e.binding_table_offset = 0x8; });
  spoiled([](MediaInterfaceDescriptor& e) { e.sampler_count = 17; });
  spoiled([](MediaInterfaceDescriptor& e) { e.binding_table_entries = 32; });
  spoiled([](MediaInterfaceDescriptor& e) { e.barrier_id = 16; });
  spoiled([](MediaInterfaceDescriptor& e) { e.curbe_read_length = 0x10000; });

  // Several descriptors as one array in the state buffer, all or nothing.
  std::vector<uint32_t> space(40, 0);   // 160 bytes
  StateBuffer state(ArrayView<uint32_t>(space.data(), 40));
  CHECK(state.allocate(1, 4).has_value());   // something before: the array starts at the next 32-byte boundary
  MediaInterfaceDescriptor list[3];
  list[0].kernel_offset = 0x40;
  list[1].kernel_offset = 0x80;
  list[2].kernel_offset = 0xC0;
  Optional<uint32_t> at = write_media_descriptors(state, ArrayView<const MediaInterfaceDescriptor>(list, 3));
  CHECK(at.has_value() && *at == 32 && space[8] == 0x40 && space[16] == 0x80 && space[24] == 0xC0);
  const uint32_t used = state.used_bytes();
  list[1].barrier_id = 99;
  CHECK(!write_media_descriptors(state, ArrayView<const MediaInterfaceDescriptor>(list, 3)).has_value());
  CHECK(state.used_bytes() == used);
  list[1].barrier_id = 0;
  // 32 bytes are left: the first descriptor fits, the second does not, and the first is rolled back.
  CHECK(!write_media_descriptors(state, ArrayView<const MediaInterfaceDescriptor>(list, 3)).has_value());
  CHECK(state.used_bytes() == used);
  CHECK(!write_media_descriptors(state, ArrayView<const MediaInterfaceDescriptor>()).has_value());
}

void test_object_and_flush() {
  const uint32_t inline_data[3] = {0x11, 0x22, 0x33};
  MediaObject o;
  o.descriptor = 2;
  o.indirect_length = 64;
  o.indirect_offset = 0x500;
  o.use_scoreboard = true;
  o.scoreboard_x = 0x1FF;
  o.scoreboard_y = 0x123;
  o.scoreboard_mask = 0x81;
  o.inline_data = ArrayView<const uint32_t>(inline_data, 3);
  Buffer b;
  CHECK(emit_media_object(b.writer, o) == MemStatus::Ok);
  CHECK(same(b.written(), {0x71000000u | 7u, 2, 64u | (1u << 21), 0x500, 0x1FFu | (0x123u << 16), 0x81, 0x11, 0x22, 0x33}));
  every_short_writer(9, [&](IntelMemCommandWriter& w) { return emit_media_object(w, o); });
  MediaObject plain;
  Buffer c;
  CHECK(emit_media_object(c.writer, plain) == MemStatus::Ok);
  CHECK(same(c.written(), {0x71000004u, 0, 0, 0, 0, 0}));
  auto refused = [](const MediaObject& bad) {
    Buffer r;
    CHECK(emit_media_object(r.writer, bad) == MemStatus::BadArgument && r.untouched());
  };
  MediaObject bad;
  bad.descriptor = 32;
  refused(bad);
  bad = MediaObject{};
  bad.scoreboard_x = 1;   // a position without the scoreboard
  refused(bad);
  bad = MediaObject{};
  bad.use_scoreboard = true;
  bad.scoreboard_y = 0x200;
  refused(bad);
  bad = MediaObject{};
  bad.indirect_offset = 0x40;   // an offset without indirect data
  refused(bad);
  std::vector<uint32_t> big(kMediaObjectMaxInline + 1, 0);
  bad = MediaObject{};
  bad.inline_data = ArrayView<const uint32_t>(big.data(), static_cast<uint32_t>(big.size()));
  refused(bad);
  bad.inline_data = ArrayView<const uint32_t>(big.data(), kMediaObjectMaxInline);
  Buffer most(256);
  CHECK(emit_media_object(most.writer, bad) == MemStatus::Ok && most.writer.count() == Packet::kMaxDwords);

  Buffer f;
  CHECK(emit_media_state_flush(f.writer) == MemStatus::Ok);
  CHECK(emit_media_state_flush(f.writer, 0x8001, 7) == MemStatus::Ok);
  CHECK(same(f.written(), {0x70040000u, 0, 0x70040000u, 0x8001u | (7u << 16)}));
  every_short_writer(kMediaStateFlushDwords, [](IntelMemCommandWriter& w) { return emit_media_state_flush(w); });
}

BaseAddresses bases() {
  BaseAddresses b;
  b.surface = 0x100000;
  b.dynamic = 0x100000;
  b.indirect = 0x200000;
  b.instruction = 0x300000;
  return b;
}

void test_sequence() {
  MediaPipeline m(gt1());
  Buffer b(512);
  MediaObject o;
  // Nothing before begin().
  CHECK(m.load_vfe(b.writer, basic_vfe()) == MemStatus::NotReady);
  CHECK(m.load_descriptors(b.writer, 1, 0) == MemStatus::NotReady);
  CHECK(m.object(b.writer, o) == MemStatus::NotReady);
  CHECK(m.set_sip(b.writer, 0) == MemStatus::NotReady);
  CHECK(b.untouched());
  // begin(): MI_FLUSH, PIPELINE_SELECT media, STATE_BASE_ADDRESS (with the indirect object base).
  CHECK(m.begin_dwords() == 1 + 1 + kStateBaseAddressDwords);
  CHECK(m.begin(b.writer, bases()) == MemStatus::Ok);
  Decoded d = decode(b.written());
  CHECK(d.ok && d.commands.size() == 3);
  CHECK(d.commands[0].header == 0x02000000u && d.commands[1].header == 0x69040001u && opcode(d.commands[2].header) == 0x6101);
  CHECK(b.written()[2 + 4] == (0x200000u | 1u));   // SBA dword 4: indirect object base with its modify enable
  // The CURBE needs the VFE first; objects need VFE and descriptors.
  CHECK(m.load_curbe(b.writer, 32, 0) == MemStatus::NotReady);
  CHECK(m.object(b.writer, o) == MemStatus::NotReady);
  CHECK(m.set_sip(b.writer, 0x400) == MemStatus::Ok);
  CHECK(m.load_vfe(b.writer, basic_vfe()) == MemStatus::Ok);
  CHECK(m.load_curbe(b.writer, 8 * 32, 0x40) == MemStatus::Ok && m.curbe_loaded());
  CHECK(m.load_curbe(b.writer, 9 * 32, 0x40) == MemStatus::BadArgument);   // above the VFE's allocation
  CHECK(m.object(b.writer, o) == MemStatus::NotReady);
  CHECK(m.load_descriptors(b.writer, 2, 0x80) == MemStatus::Ok && m.descriptors() == 2);
  o.descriptor = 2;
  CHECK(m.object(b.writer, o) == MemStatus::BadArgument);   // only 0 and 1 were loaded
  o.descriptor = 1;
  o.use_scoreboard = true;
  CHECK(m.object(b.writer, o) == MemStatus::BadArgument);   // the VFE has the scoreboard off
  o.use_scoreboard = false;
  const uint32_t before = b.writer.count();
  CHECK(m.object(b.writer, o) == MemStatus::Ok && m.objects_pending());
  CHECK(m.object(b.writer, o) == MemStatus::Ok);   // objects may follow objects
  CHECK(b.writer.count() == before + 12);
  // After objects, no state without a fence.
  const uint32_t mark = b.writer.count();
  CHECK(m.load_vfe(b.writer, basic_vfe()) == MemStatus::NotReady);
  CHECK(m.load_curbe(b.writer, 32, 0) == MemStatus::NotReady);
  CHECK(m.load_descriptors(b.writer, 1, 0) == MemStatus::NotReady);
  CHECK(m.set_sip(b.writer, 0) == MemStatus::NotReady);
  CHECK(b.writer.count() == mark);
  // MEDIA_STATE_FLUSH: descriptors and a scoreboard-only VFE change are allowed, a VFE change beyond the scoreboard is not.
  CHECK(m.state_flush(b.writer) == MemStatus::Ok && !m.objects_pending());
  CHECK(m.load_descriptors(b.writer, 1, 0xA0) == MemStatus::Ok);
  MediaVfe more_threads = basic_vfe();
  more_threads.max_threads = 20;
  CHECK(m.load_vfe(b.writer, more_threads) == MemStatus::NotReady);
  MediaVfe scoreboard = basic_vfe();
  scoreboard.scoreboard.enable = true;
  scoreboard.scoreboard.mask = 1;
  scoreboard.scoreboard.delta_x[0] = -1;
  CHECK(m.load_vfe(b.writer, scoreboard) == MemStatus::Ok && !m.curbe_loaded());
  o.descriptor = 0;
  o.use_scoreboard = true;
  o.scoreboard_mask = 1;
  CHECK(m.object(b.writer, o) == MemStatus::Ok);
  // MI_FLUSH: everything again.
  CHECK(m.flush(b.writer) == MemStatus::Ok);
  CHECK(m.load_vfe(b.writer, more_threads) == MemStatus::Ok);
  d = decode(b.written());
  CHECK(d.ok);
  // A second group in the same context: no second PIPELINE_SELECT.
  Buffer second(64);
  CHECK(m.begin_dwords() == 1 + kStateBaseAddressDwords);
  CHECK(m.begin(second.writer, bases()) == MemStatus::Ok && second.writer.count() == 1 + kStateBaseAddressDwords);
  CHECK(m.descriptors() == 0);   // new bases: descriptors must be loaded again
  CHECK(m.object(second.writer, MediaObject{}) == MemStatus::NotReady);
  // A context change (or a 3D batch in it) selects again.
  m.context_changed();
  CHECK(!m.selected() && m.begin_dwords() == 2 + kStateBaseAddressDwords);
  every_short_writer(2 + kStateBaseAddressDwords, [&](IntelMemCommandWriter& w) {
    MediaPipeline fresh(gt1());
    return fresh.begin(w, bases());
  });
  // Bad bases write nothing.
  BaseAddresses bad = bases();
  bad.indirect = 0x123;
  Buffer r;
  CHECK(m.begin(r.writer, bad) == MemStatus::BadArgument && r.untouched());
  // A refused VFE leaves the earlier state in force.
  MediaPipeline n(gt1());
  Buffer c(256);
  CHECK(n.begin(c.writer, bases()) == MemStatus::Ok && n.load_vfe(c.writer, basic_vfe()) == MemStatus::Ok);
  MediaVfe wrong = basic_vfe();
  wrong.max_threads = 0;
  CHECK(n.load_vfe(c.writer, wrong) == MemStatus::BadArgument);
  CHECK(n.load_curbe(c.writer, 8 * 32, 0) == MemStatus::Ok);
  // new_batch keeps the selection but drops the rest.
  n.new_batch();
  CHECK(n.selected() && n.load_vfe(c.writer, basic_vfe()) == MemStatus::NotReady);
}

}  // namespace

int main() {
  test_vfe();
  test_loads_and_descriptors();
  test_object_and_flush();
  test_sequence();
  if (g_failed) {
    printf("IntelGen6MediaTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen6MediaTest: all passed\n");
  return 0;
}
