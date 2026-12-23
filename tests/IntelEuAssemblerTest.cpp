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

// Host test of the kernel builder and assembler (checklist item K1) and of the kernel binary (J2), docs/Hardware/Intel/ExecutionUnitIsa.md
// sections 10 and 18:
//   - a kernel with IF/ELSE/ENDIF, a loop with BREAK, a JMPI to a label, a relocatable constant and the EOT, assembled for Gen7.5, Gen9,
//     Gen11, Tiger Lake, DG2, Lunar Lake and Panther Lake with compaction on and off; the binary is decoded again (compacted words
//     expanded with the unit's tables) and every branch is checked to land on the byte offset the builder reports for its target, the
//     loop's back edge on the SYNC instructions the scoreboard put before its first instruction;
//   - GOTO and JOIN to labels on Gen12 and later, HALT with its target, the relocation found and patched;
//   - the "no native instruction across a 64-byte line" option of Xe2;
//   - every failure path of the builder and of assemble (unbound and twice-bound labels, wrong instruction kinds, a bad halt target, a
//     workaround or control-flow refusal);
//   - the kernel binary: entries on 64-byte boundaries with zero gaps, relocations moved with their kernel, the prefetch padding, the
//     refusals (empty or odd-sized kernel, duplicate id, adding after finish), patch() on a copy.
#include <initializer_list>
#include <stdio.h>
#include <string.h>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuAssembler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuKernelImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuLsc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuSend.hpp"

using namespace hardware::intel_eu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

DeviceTraits device_for(Generation g, Platform p) {
  if (p != Platform::Unknown) return platform_device_traits(p).value_or(DeviceTraits{});
  return default_device_traits(g);
}

uint8_t simd(Generation g) { return g >= Generation::Xe2 ? 16 : 8; }

Instruction alu(Mnemonic op, Operand dst, Operand a, Operand b = Operand{}, uint8_t exec = 8) {
  Instruction i;
  i.op = op;
  i.exec_size = exec;
  i.dst = dst;
  i.src[0] = a;
  i.src[1] = b;
  return i;
}
Instruction flow(Mnemonic op, uint8_t exec, bool predicated = false) {
  Instruction i;
  i.op = op;
  i.exec_size = exec;
  if (predicated) i.pred_control = 1;
  return i;
}

uint16_t eot_register(Generation g) { return g >= Generation::Xe3 ? 240 : 112; }

Instruction eot(const DeviceTraits& d) {
  const Optional<Instruction> e = end_of_thread(d, grf(eot_register(d.generation), 0, Type::UD));
  CHECK(e.has_value());
  return e.value_or(Instruction{});
}

// A load whose result the kernel reads (an unordered instruction on Gen12 and later).
Instruction load(const DeviceTraits& d, uint16_t response) {
  const Generation g = d.generation;
  SendRequest r;
  r.exec_size = simd(g);
  r.payload.src0 = grf(30, 0, Type::UD);
  r.response = grf_dst(response, 0, Type::UD);
  if (has_lsc(g)) {
    LscMessage m;
    m.channels = simd(g);
    r.sfid = enums::kSfidUgm;
    r.desc = lsc_descriptor(g, m).value_or(Descriptor{});
  } else {
    r.sfid = g >= Generation::Gen9 ? enums::kSfidHdc1 : enums::kHswSfidDataportDataCache1;
    r.desc.mlen = 1;
    r.desc.rlen = 1;
    r.desc.function_control = 0x4000;
  }
  const Optional<Instruction> s = build_send(d, r);
  CHECK(s.has_value());
  return s.value_or(Instruction{});
}

struct Decoded {
  uint32_t offset;
  bool compacted;
  Instruction inst;
};

// The binary decoded again: compacted words expanded first.
bool decode_all(const DeviceTraits& d, ArrayView<const uint64_t> q, Decoded* out, uint32_t capacity, uint32_t& count) {
  count = 0;
  uint32_t at = 0;
  while (at / 8 < q.size()) {
    if (count >= capacity) return false;
    Decoded& x = out[count++];
    x.offset = at;
    const uint64_t first = q[at / 8];
    Word128 w;
    if ((first >> 29) & 1u) {
      x.compacted = true;
      if (expand(d, first, w) != ExpandStatus::Ok) return false;
      at += 8;
    } else {
      x.compacted = false;
      if (at / 8 + 1 >= q.size()) return false;
      w.qw[0] = first;
      w.qw[1] = q[at / 8 + 1];
      at += 16;
    }
    const DecodeStatus s = decode(d, w, x.inst);
    if (s != DecodeStatus::Ok) {
      printf("  decode at %u: %s\n", x.offset, decode_status_name(s));
      return false;
    }
  }
  return true;
}

const Decoded* at_offset(const Decoded* list, uint32_t count, uint32_t offset) {
  for (uint32_t i = 0; i < count; ++i)
    if (list[i].offset == offset) return &list[i];
  return nullptr;
}

const Decoded* nth_op(const Decoded* list, uint32_t count, Mnemonic op, uint32_t nth = 0) {
  for (uint32_t i = 0; i < count; ++i)
    if (list[i].inst.op == op && nth-- == 0) return &list[i];
  return nullptr;
}

constexpr uint32_t kRelocationId = 7;

void test_structured(drivertest::DmaArena& arena) {
  struct Target {
    Generation g;
    Platform p;
  };
  const Target targets[] = {{Generation::Gen7_5, Platform::Unknown}, {Generation::Gen9, Platform::Unknown},
                            {Generation::Gen11, Platform::Unknown},  {Generation::Gen12, Platform::TigerLake},
                            {Generation::Gen12_5, Platform::Dg2},     {Generation::Xe2, Platform::LunarLake},
                            {Generation::Xe3, Platform::PantherLake}};
  for (const Target& t : targets) {
    for (bool compact : {false, true}) {
      const DeviceTraits d = device_for(t.g, t.p);
      const Generation g = d.generation;
      const uint8_t w = simd(g);
      KernelBuilder b(arena, d);
      const Label skip = b.create_label();
      CHECK(skip.valid());
      const Region vec = g >= Generation::Xe2 ? Region{16, 16, 1} : Region{8, 8, 1};
      Instruction cmp = alu(Mnemonic::Cmp, null_operand(Type::UD), grf(2, 0, Type::UD, vec), grf(3, 0, Type::UD, vec), w);
      cmp.cond_modifier = enums::kConditionNe;
      cmp.no_mask = true;
      CHECK(b.emit(cmp));                                                                                    // 0
      CHECK(b.emit(load(d, 20)));                                                                            // 1
      CHECK(b.emit(flow(Mnemonic::If, w, true)));                                                           // 2
      CHECK(b.emit(alu(Mnemonic::Add, grf_dst(11, 0, Type::UD), grf(20, 0, Type::UD, vec), immediate(Type::UD, 1), w)));   // 3
      CHECK(b.emit(flow(Mnemonic::Else, w)));                                                               // 4
      CHECK(b.emit(alu(Mnemonic::Add, grf_dst(12, 0, Type::UD), grf(20, 0, Type::UD, vec), immediate(Type::UD, 2), w)));   // 5
      CHECK(b.emit(flow(Mnemonic::Endif, w)));                                                              // 6
      CHECK(b.emit(flow(Mnemonic::Do, w)));                                                                 // 7
      CHECK(b.emit(alu(Mnemonic::Add, grf_dst(13, 0, Type::UD), grf(20, 0, Type::UD, vec), grf(13, 0, Type::UD, vec), w)));  // 8
      CHECK(b.emit(flow(Mnemonic::Break, w, true)));                                                        // 9
      CHECK(b.emit(flow(Mnemonic::While, w, true)));                                                        // 10
      Instruction jmpi = flow(Mnemonic::Jmpi, 1);
      jmpi.no_mask = true;
      CHECK(b.emit_branch(jmpi, skip));                                                                     // 11
      CHECK(b.emit(alu(Mnemonic::Mov, grf_dst(14, 0, Type::UD), grf(2, 0, Type::UD, vec), Operand{}, w)));  // 12
      CHECK(b.bind(skip));
      CHECK(b.emit_relocatable_constant(grf_dst(15, 0, Type::UD), kRelocationId));                           // 13
      CHECK(b.emit(eot(d)));                                                                                 // 14
      CHECK(b.count() == 15 && b.status() == BuildStatus::Ok);

      AssembleOptions o;
      o.workaround.dispatch_width = w;
      o.workaround.scratch_first = 100;
      o.workaround.scratch_count = 8;
      o.compaction.compact = compact;
      AssembledKernel k(arena);
      const AssembleStatus s = b.assemble(o, k);
      CHECK(s == AssembleStatus::Ok);
      if (s != AssembleStatus::Ok) {
        printf("  %s on %s: %s (wa %s flow %s sb %u cp %s at %u)\n", assemble_status_name(s), generation_info(g).name, assemble_status_name(s),
               workaround_status_name(k.workaround_status), flow_status_name(k.flow_status), unsigned(k.scoreboard_status),
               compact_program_status_name(k.compaction_status), k.failed_index);
        continue;
      }
      CHECK(k.bytes() % 16 == 0 && k.instruction_offsets.count() == 16);
      CHECK(k.instruction_offsets[0] == 0 || t.p == Platform::TigerLake || t.p == Platform::Dg2);
      for (uint32_t i = 0; i + 1 < k.instruction_offsets.count(); ++i) CHECK(k.instruction_offsets[i] <= k.instruction_offsets[i + 1]);

      Decoded list[96];
      uint32_t n = 0;
      CHECK(decode_all(d, k.qwords.view(), list, 96, n));
      if (!compact) {
        for (uint32_t i = 0; i < n; ++i) CHECK(!list[i].compacted);
      }
      // The decoded program is the final one, instruction by instruction (padding NOPs aside).
      uint32_t real = 0;
      for (uint32_t i = 0; i < n; ++i)
        if (i < k.program.count()) {
          CHECK(list[i].inst.op == k.program[i].op);
          ++real;
        }
      CHECK(real == k.program.count());
      // Branch targets.
      const auto target = [&](const Decoded* x, int32_t distance) { return static_cast<uint32_t>(int64_t(x->offset) + distance); };
      const Decoded* jm = nth_op(list, n, Mnemonic::Jmpi);
      CHECK(jm && !jm->compacted && target(jm, jm->inst.jip) == k.instruction_offsets[13]);
      const Decoded* wh = nth_op(list, n, Mnemonic::While);
      CHECK(wh && target(wh, wh->inst.jip) == k.instruction_offsets[8]);
      CHECK(k.instruction_offsets[7] == k.instruction_offsets[8]);   // DO is dropped from Gen6 on
      const Decoded* iff = nth_op(list, n, Mnemonic::If);
      CHECK(iff && target(iff, iff->inst.jip) == k.instruction_offsets[5]);
      const Decoded* els = nth_op(list, n, Mnemonic::Else);
      CHECK(els && target(els, els->inst.jip) == k.instruction_offsets[6]);
      const Decoded* brk = nth_op(list, n, Mnemonic::Break);
      CHECK(brk && target(brk, brk->inst.uip) == k.instruction_offsets[10] && target(brk, brk->inst.jip) == k.instruction_offsets[10]);   // the WHILE (11.6)
      if (needs_else_workaround(g)) {
        const Decoded* nop = at_offset(list, n, k.instruction_offsets[6]);
        CHECK(nop && nop->inst.op == Mnemonic::Nop);
      }
      // The scoreboard: the loop body's first instruction reads the load's response, so on Gen12 and later its wait comes first (on the
      // instruction, or on a SYNC.nop before it that the back edge also runs).
      if (has_software_scoreboard(g)) {
        const Decoded* body = at_offset(list, n, k.instruction_offsets[8]);
        CHECK(body != nullptr);
        bool waits = false;
        for (uint32_t i = 0; body && i < n; ++i) {
          if (list[i].offset < k.instruction_offsets[8] || list[i].offset > k.instruction_offsets[9]) continue;
          if (list[i].inst.swsb != 0) waits = true;
        }
        CHECK(waits);
        if (t.p == Platform::TigerLake) CHECK(body && body->inst.op == Mnemonic::Sync);   // Wa_1407528679: masked waits on SYNC.nop
        const Decoded* e = nth_op(list, n, Mnemonic::Send, 1);
        CHECK(e && e->inst.send.eot);
        if (e && (t.p == Platform::TigerLake || t.p == Platform::Dg2)) {
          const Optional<Swsb> sw = decode_swsb(g, e->inst.swsb, swsb_class(d, e->inst));
          CHECK(sw.has_value() && sw.value().regdist == 1);   // Wa_14013672992
        }
      }
      // The relocation.
      CHECK(k.relocations.count() == 1);
      if (k.relocations.count() == 1) {
        const Relocation r = k.relocations[0];
        CHECK(r.id == kRelocationId && r.offset % 4 == 0 && r.offset >= k.instruction_offsets[13] && r.offset < k.instruction_offsets[14]);
        const uint64_t q = k.qwords[r.offset / 8];
        CHECK(static_cast<uint32_t>(q >> (r.offset % 8 ? 32 : 0)) == kRelocationPlaceholder);
        const Decoded* m = at_offset(list, n, k.instruction_offsets[13]);
        CHECK(m && !m->compacted && m->inst.op == Mnemonic::Mov && m->inst.src[0].imm == kRelocationPlaceholder);
      }
      // With compaction on, something compacted (every generation here compacts).
      if (compact) {
        bool any = false;
        for (uint32_t i = 0; i < n; ++i) any |= list[i].compacted;
        CHECK(any);
      }
    }
  }
}

void test_goto_join_halt(drivertest::DmaArena& arena) {
  for (Platform p : {Platform::TigerLake, Platform::Dg2, Platform::LunarLake}) {
    const DeviceTraits d = platform_device_traits(p).value_or(DeviceTraits{});
    const Generation g = d.generation;
    const uint8_t w = simd(g);
    const Region vec = g >= Generation::Xe2 ? Region{16, 16, 1} : Region{8, 8, 1};
    KernelBuilder b(arena, d);
    const Label join = b.create_label(), end = b.create_label();
    CHECK(b.emit(alu(Mnemonic::Mov, grf_dst(10, 0, Type::UD), grf(2, 0, Type::UD, vec), Operand{}, w)));   // 0
    Instruction go = flow(Mnemonic::Goto, w, true);
    CHECK(b.emit_branch(go, join, end));                                                                 // 1
    CHECK(b.emit(alu(Mnemonic::Add, grf_dst(11, 0, Type::UD), grf(10, 0, Type::UD, vec), immediate(Type::UD, 1), w)));  // 2
    CHECK(b.bind(join));
    CHECK(b.emit_branch(flow(Mnemonic::Join, w), end));                                                  // 3
    CHECK(b.emit(flow(Mnemonic::Halt, w, true)));                                                        // 4
    CHECK(b.emit(alu(Mnemonic::Add, grf_dst(12, 0, Type::UD), grf(10, 0, Type::UD, vec), immediate(Type::UD, 2), w)));  // 5
    CHECK(b.mark_halt_target());
    CHECK(b.emit(flow(Mnemonic::Halt, w)));                                                              // 6
    CHECK(b.bind(end));
    CHECK(b.emit(eot(d)));                                                                               // 7
    AssembleOptions o;
    o.workaround.dispatch_width = w;
    AssembledKernel k(arena);
    const AssembleStatus s = b.assemble(o, k);
    CHECK(s == AssembleStatus::Ok);
    if (s != AssembleStatus::Ok) {
      printf("  goto on %s: %s (flow %s, wa %s, cp %s)\n", platform_name(p), assemble_status_name(s), flow_status_name(k.flow_status),
             workaround_status_name(k.workaround_status), compact_program_status_name(k.compaction_status));
      continue;
    }
    Decoded list[64];
    uint32_t n = 0;
    CHECK(decode_all(d, k.qwords.view(), list, 64, n));
    const auto target = [&](const Decoded* x, int32_t distance) { return static_cast<uint32_t>(int64_t(x->offset) + distance); };
    const Decoded* gt = nth_op(list, n, Mnemonic::Goto);
    CHECK(gt && target(gt, gt->inst.jip) == k.instruction_offsets[3] && target(gt, gt->inst.uip) == k.instruction_offsets[7]);
    const Decoded* jn = nth_op(list, n, Mnemonic::Join);
    CHECK(jn && target(jn, jn->inst.jip) == k.instruction_offsets[7]);
    const Decoded* h = nth_op(list, n, Mnemonic::Halt);
    CHECK(h && target(h, h->inst.uip) == k.instruction_offsets[7]);
  }
}

void test_native_within_line(drivertest::DmaArena& arena) {
  const DeviceTraits d = platform_device_traits(Platform::LunarLake).value_or(DeviceTraits{});
  for (bool rule : {false, true}) {
    KernelBuilder b(arena, d);
    CHECK(b.emit(alu(Mnemonic::Mov, grf_dst(10, 0, Type::UD), grf(2, 0, Type::UD, {16, 16, 1}), Operand{}, 16)));
    for (uint32_t i = 0; i < 4; ++i) CHECK(b.emit_relocatable_constant(grf_dst(static_cast<uint16_t>(20 + i), 0, Type::UD), i));
    CHECK(b.emit(alu(Mnemonic::Mov, grf_dst(11, 0, Type::UD), grf(3, 0, Type::UD, {16, 16, 1}), Operand{}, 16)));
    CHECK(b.emit(eot(d)));
    AssembleOptions o;
    o.workaround.dispatch_width = 16;
    o.compaction.native_within_line = rule;
    AssembledKernel k(arena);
    CHECK(b.assemble(o, k) == AssembleStatus::Ok);
    Decoded list[32];
    uint32_t n = 0;
    CHECK(decode_all(d, k.qwords.view(), list, 32, n));
    bool straddles = false;
    for (uint32_t i = 0; i < n; ++i) straddles |= !list[i].compacted && (list[i].offset % 64) == 56;
    CHECK(straddles == !rule);
    CHECK(k.relocations.count() == 4);
    for (const Relocation& r : k.relocations.view()) CHECK(static_cast<uint32_t>(k.qwords[r.offset / 8] >> (r.offset % 8 ? 32 : 0)) == kRelocationPlaceholder);
  }
}

void test_failures(drivertest::DmaArena& arena) {
  const DeviceTraits d = default_device_traits(Generation::Gen9);
  {
    KernelBuilder b(arena, d);
    const Label l = b.create_label();
    CHECK(b.emit_branch(flow(Mnemonic::Jmpi, 1), l));
    CHECK(b.emit(eot(d)));
    AssembledKernel k(arena);
    CHECK(b.assemble(AssembleOptions{}, k) == AssembleStatus::UnboundLabel && k.failed_index == 0);
  }
  {
    KernelBuilder b(arena, d);
    const Label l = b.create_label();
    CHECK(b.bind(l));
    CHECK(!b.bind(l) && b.status() == BuildStatus::BadLabel);
    CHECK(!b.emit(eot(d)));   // the first error sticks
    AssembledKernel k(arena);
    CHECK(b.assemble(AssembleOptions{}, k) == AssembleStatus::BuildFailed);
  }
  {
    KernelBuilder b(arena, d);
    CHECK(!b.bind(Label{}) && b.status() == BuildStatus::BadLabel);
  }
  {
    KernelBuilder b(arena, d);
    CHECK(!b.emit(flow(Mnemonic::Goto, 8)) && b.status() == BuildStatus::NotALabelBranch);
  }
  {
    KernelBuilder b(arena, d);
    const Label l = b.create_label();
    CHECK(!b.emit_branch(alu(Mnemonic::Mov, grf_dst(1, 0, Type::UD), grf(2, 0, Type::UD)), l) && b.status() == BuildStatus::NotALabelBranch);
  }
  {
    KernelBuilder b(arena, d);
    const Label l = b.create_label();
    CHECK(!b.emit_branch(flow(Mnemonic::Goto, 8), l) && b.status() == BuildStatus::BadLabel);   // GOTO needs both labels
  }
  {
    KernelBuilder b(arena, d);
    CHECK(!b.emit_relocatable_constant(grf_dst(1, 0, Type::F), 1) && b.status() == BuildStatus::BadOperand);
  }
  {
    KernelBuilder b(arena, d);
    CHECK(b.mark_halt_target());
    CHECK(!b.emit(alu(Mnemonic::Mov, grf_dst(1, 0, Type::UD), grf(2, 0, Type::UD))) && b.status() == BuildStatus::BadHaltTarget);
  }
  {
    KernelBuilder b(arena, d);
    CHECK(b.mark_halt_target());
    AssembledKernel k(arena);
    CHECK(b.assemble(AssembleOptions{}, k) == AssembleStatus::BuildFailed);   // a pending halt target
  }
  {
    // A register-form JMPI may be emitted without a label.
    KernelBuilder b(arena, d);
    Instruction j = flow(Mnemonic::Jmpi, 1);
    j.src[0] = grf(5, 0, Type::D, kScalarRegion);
    CHECK(b.emit(j) && b.status() == BuildStatus::Ok);
  }
  {
    KernelBuilder b(arena, d);
    Instruction e = eot(d);
    e.src[0].nr = 20;
    CHECK(b.emit(e));
    AssembledKernel k(arena);
    CHECK(b.assemble(AssembleOptions{}, k) == AssembleStatus::Workaround && k.workaround_status == WorkaroundStatus::EotPayloadRange);
    AssembleOptions off;
    off.workarounds = false;
    CHECK(b.assemble(off, k) == AssembleStatus::Ok);
  }
  {
    KernelBuilder b(arena, d);
    CHECK(b.emit(flow(Mnemonic::Endif, 8)));
    CHECK(b.emit(eot(d)));
    AssembledKernel k(arena);
    CHECK(b.assemble(AssembleOptions{}, k) == AssembleStatus::Flow && k.flow_status == FlowStatus::Unbalanced);
  }
  for (uint32_t s = 0; s <= static_cast<uint32_t>(AssembleStatus::OutOfMemory); ++s)
    CHECK(assemble_status_name(static_cast<AssembleStatus>(s))[0] != '?');
  for (uint32_t s = 0; s <= static_cast<uint32_t>(BuildStatus::OutOfMemory); ++s) CHECK(build_status_name(static_cast<BuildStatus>(s))[0] != '?');
}

void test_image(drivertest::DmaArena& arena) {
  const DeviceTraits d = default_device_traits(Generation::Gen9);
  AssembledKernel k8(arena), k16(arena);
  for (uint8_t w : {uint8_t(8), uint8_t(16)}) {
    KernelBuilder b(arena, d);
    CHECK(b.emit(alu(Mnemonic::Mov, grf_dst(10, 0, Type::UD), grf(2, 0, Type::UD), Operand{}, w)));
    CHECK(b.emit_relocatable_constant(grf_dst(11, 0, Type::UD), 3));
    CHECK(b.emit(eot(d)));
    AssembleOptions o;
    o.workaround.dispatch_width = w;
    CHECK(b.assemble(o, w == 8 ? k8 : k16) == AssembleStatus::Ok);
  }
  KernelImage image(arena);
  CHECK(image.add(8, k8) == KernelImageStatus::Ok);
  CHECK(image.add(16, k16) == KernelImageStatus::Ok);
  CHECK(image.add(16, k16) == KernelImageStatus::DuplicateEntry);
  const uint64_t one[1] = {0};
  CHECK(image.add(32, ArrayView<const uint64_t>(one, 1), ArrayView<const Relocation>()) == KernelImageStatus::BadKernel);
  CHECK(image.add(32, ArrayView<const uint64_t>(), ArrayView<const Relocation>()) == KernelImageStatus::BadKernel);
  const uint64_t two[2] = {0, 0};
  const Relocation outside{1, 16};
  CHECK(image.add(32, ArrayView<const uint64_t>(two, 2), ArrayView<const Relocation>(&outside, 1)) == KernelImageStatus::BadKernel);
  CHECK(image.entries().size() == 2);
  const Optional<KernelEntry> e8 = image.entry(8), e16 = image.entry(16);
  CHECK(e8.has_value() && e16.has_value() && !image.entry(32).has_value());
  if (!e8.has_value() || !e16.has_value()) return;
  CHECK(e8.value().offset == 0 && e8.value().bytes == k8.bytes());
  CHECK(e16.value().offset % kKernelStartAlignment == 0 && e16.value().offset >= k8.bytes() && e16.value().offset < k8.bytes() + 64);
  CHECK(image.code_bytes() == e16.value().offset + k16.bytes());
  const ConstByteView bytes = image.bytes();
  // The kernels' bytes, and zeros between them.
  for (uint32_t i = 0; i < k8.bytes(); ++i) CHECK(bytes[i] == static_cast<uint8_t>(k8.qwords[i / 8] >> (8 * (i % 8))));
  for (uint32_t i = k8.bytes(); i < e16.value().offset; ++i) CHECK(bytes[i] == 0);
  for (uint32_t i = 0; i < k16.bytes(); ++i)
    CHECK(bytes[e16.value().offset + i] == static_cast<uint8_t>(k16.qwords[i / 8] >> (8 * (i % 8))));
  // Relocations moved with their kernel.
  CHECK(image.relocations().size() == 2);
  CHECK(image.relocations()[0].offset == k8.relocations[0].offset && image.relocations()[1].offset == e16.value().offset + k16.relocations[0].offset);
  CHECK(image.finish() == KernelImageStatus::Ok && image.finished());
  CHECK(image.bytes().size() % 64 == 0 && image.bytes().size() >= uint64_t(image.code_bytes()) + kInstructionPrefetchBytes);
  CHECK(image.bytes().size() < uint64_t(image.code_bytes()) + kInstructionPrefetchBytes + 64);
  for (uint64_t i = image.code_bytes(); i < image.bytes().size(); ++i) CHECK(image.bytes()[i] == 0);
  CHECK(image.finish() == KernelImageStatus::Finished);
  CHECK(image.add(32, k8) == KernelImageStatus::Finished);
  // Patching a copy.
  static uint8_t copy[8192];
  CHECK(image.bytes().size() <= sizeof(copy));
  memcpy(copy, image.bytes().data(), image.bytes().size());
  CHECK(image.patch(ByteView(copy, image.bytes().size()), 3, 0xCAFEF00Du) == 2);
  for (const Relocation& r : image.relocations()) {
    uint32_t v;
    memcpy(&v, copy + r.offset, 4);
    CHECK(v == 0xCAFEF00Du);
  }
  CHECK(image.patch(ByteView(copy, image.bytes().size()), 4, 1) == 0);
  CHECK(image.patch(ByteView(copy, 16), 3, 1) == 0);
  for (uint32_t s = 0; s <= static_cast<uint32_t>(KernelImageStatus::OutOfMemory); ++s)
    CHECK(kernel_image_status_name(static_cast<KernelImageStatus>(s))[0] != '?');
}

}  // namespace

int main() {
  drivertest::DmaArena arena;
  test_structured(arena);
  test_goto_join_halt(arena);
  test_native_within_line(arena);
  test_failures(arena);
  test_image(arena);
  if (g_failed) {
    printf("IntelEuAssemblerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuAssemblerTest: all passed\n");
  return 0;
}
