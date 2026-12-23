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

// Host test of IntelEu flow control (docs/Hardware/Intel/ExecutionUnitIsa.md 11.6, 11.6.1, 11.6.2, 11.7; checklist items C11/C12 for the
// branch forms, E1 to E4, E5 for JMPI, E6): the Gen4/5 jump and pop counts and the Gen6 jump count at their bit positions, JMPI distances per
// generation, refusals, and the linker's offsets for nested IF/ELSE and loops on every generation, checked against the tables of 11.6.
#include <initializer_list>
#include <stdio.h>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuFlow.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuValidate.hpp"

using namespace hardware::intel_eu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

Instruction branch(Mnemonic op, int32_t jip = 0, int32_t uip = 0, uint8_t exec = 8) {
  Instruction i;
  i.op = op;
  i.exec_size = exec;
  i.jip = jip;
  i.uip = uip;
  return i;
}

// Encodes, decodes and re-encodes: the word is stable and the logical fields come back.
bool round_trip(const DeviceTraits& d, const Instruction& i, Word128& w) {
  if (encode(d, i, w) != EncodeStatus::Ok) return false;
  Instruction back;
  if (decode(d, w, back) != DecodeStatus::Ok) return false;
  Word128 again;
  if (encode(d, back, again) != EncodeStatus::Ok || !(again == w)) return false;
  return back.op == i.op && back.jip == i.jip && back.uip == i.uip && back.pop_count == i.pop_count && back.src[0] == i.src[0];
}

// --- Gen4 and Gen5 (11.6.2) ------------------------------------------------------------------------------------------------------------

void test_gen4_encoding() {
  for (Generation g : {Generation::Gen4, Generation::G45, Generation::Gen5}) {
    const DeviceTraits d = default_device_traits(g);
    const int32_t unit = g == Generation::Gen5 ? 8 : 16;
    Word128 w;
    // IF jumping three instructions: count 3 (Gen4) or 6 (Gen5) in bits 111:96, ip as destination and source 0, an immediate D source 1.
    Instruction i = branch(Mnemonic::If, 48);
    i.thread_control = 2;
    CHECK(round_trip(d, i, w));
    CHECK(w.bits(111, 96) == uint64_t(48 / unit) && w.bits(115, 112) == 0 && w.bits(127, 116) == 0);
    CHECK(w.bits(15, 14) == 2);   // thread control "switch"
    // The ip register in the destination (bits 60:53 hold the register number on Gen4 to Gen7).
    CHECK(w.bits(60, 53) == arf::kIp);
    // ELSE with pop count 1, a backward WHILE, BREAK with three IF blocks to pop.
    Instruction e = branch(Mnemonic::Else, 32);
    e.pop_count = 1;
    CHECK(round_trip(d, e, w) && w.bits(115, 112) == 1 && w.bits(111, 96) == uint64_t(32 / unit));
    Instruction wh = branch(Mnemonic::While, -64);
    CHECK(round_trip(d, wh, w) && w.bits(111, 96) == (uint64_t(-64 / unit) & 0xFFFFu));
    Instruction b = branch(Mnemonic::Break, 160);
    b.pop_count = 3;
    CHECK(round_trip(d, b, w) && w.bits(115, 112) == 3);
    CHECK(round_trip(d, branch(Mnemonic::Iff, 80), w));
    CHECK(round_trip(d, branch(Mnemonic::Continue, -32), w));
    // ENDIF: null operands, count 0, pop count 1.
    Instruction en = branch(Mnemonic::Endif);
    en.pop_count = 1;
    CHECK(round_trip(d, en, w) && w.bits(111, 96) == 0 && w.bits(115, 112) == 1 && w.bits(60, 53) == arf::kNull);
    en.jip = 16;
    CHECK(encode(d, en, w) == EncodeStatus::BadBranchOffset);
    // DO: no counts.
    CHECK(round_trip(d, branch(Mnemonic::Do), w));
    Instruction dp = branch(Mnemonic::Do);
    dp.pop_count = 1;
    CHECK(encode(d, dp, w) == EncodeStatus::BadControl);
    // Units, range and fields that do not exist.
    CHECK(encode(d, branch(Mnemonic::If, 8), w) == (unit == 16 ? EncodeStatus::BadBranchOffset : EncodeStatus::Ok));
    CHECK(encode(d, branch(Mnemonic::If, 32768 * unit), w) == EncodeStatus::BadBranchOffset);
    CHECK(encode(d, branch(Mnemonic::If, -32768 * unit), w) == EncodeStatus::Ok);
    CHECK(encode(d, branch(Mnemonic::If, 16, 32), w) == EncodeStatus::BadBranchOffset);   // no UIP before Gen6
    Instruction bc = branch(Mnemonic::If, 16);
    bc.cond_modifier = 1;
    CHECK(encode(d, bc, w) == EncodeStatus::BadControl);
    Instruction pc = branch(Mnemonic::If, 16);
    pc.pop_count = 16;
    CHECK(encode(d, pc, w) == EncodeStatus::BadControl);
    // A word whose immediate has bits above the pop count, or whose destination is not ip, is not a branch this encoder writes.
    CHECK(encode(d, i, w) == EncodeStatus::Ok);
    Word128 bad = w;
    bad.set_bits(127, 120, 1);
    Instruction x;
    CHECK(decode(d, bad, x) == DecodeStatus::BadField);
    bad = w;
    bad.set_bits(53, 53, 1);
    CHECK(decode(d, bad, x) != DecodeStatus::Ok);
  }
  // Pop counts are a Gen4/5 field.
  Word128 w;
  Instruction e = branch(Mnemonic::Else, 32);
  e.pop_count = 1;
  CHECK(encode(default_device_traits(Generation::Gen6), e, w) == EncodeStatus::BadControl);
}

// --- Gen6 (11.6.1) ---------------------------------------------------------------------------------------------------------------------

void test_gen6_encoding() {
  const DeviceTraits d = default_device_traits(Generation::Gen6);
  Word128 w;
  // IF: the jump count in 8-byte units in bits 63:48, destination file "immediate" (bits 33:32 = 3) with type W.
  CHECK(round_trip(d, branch(Mnemonic::If, 48), w));
  CHECK(w.bits(63, 48) == 6 && w.bits(33, 32) == 3);
  CHECK(round_trip(d, branch(Mnemonic::Else, -16), w) && w.bits(63, 48) == 0xFFFEu);
  CHECK(round_trip(d, branch(Mnemonic::Endif, 16), w) && w.bits(63, 48) == 2);   // "2: the next instruction"
  CHECK(round_trip(d, branch(Mnemonic::While, -96), w) && w.bits(63, 48) == (uint64_t(-12) & 0xFFFFu));
  CHECK(encode(d, branch(Mnemonic::If, 4), w) == EncodeStatus::BadBranchOffset);
  CHECK(encode(d, branch(Mnemonic::If, 16, 16), w) == EncodeStatus::BadBranchOffset);
  // The embedded comparison: IF with a condition modifier compares its two sources.
  Instruction c = branch(Mnemonic::If, 64);
  c.cond_modifier = enums::kConditionLt;
  c.src[0] = grf(4, 0, Type::F);
  c.src[1] = grf(5, 0, Type::F);
  CHECK(round_trip(d, c, w));
  Instruction back;
  CHECK(decode(d, w, back) == DecodeStatus::Ok && back.cond_modifier == enums::kConditionLt && back.src[1] == c.src[1]);
  Instruction ce = c;
  ce.op = Mnemonic::Else;
  CHECK(encode(d, ce, w) == EncodeStatus::BadControl);
  // BREAK, CONTINUE, HALT: JIP in 111:96 and UIP in 127:112, 8-byte units, as on Gen7.
  CHECK(round_trip(d, branch(Mnemonic::Break, 32, 64), w) && w.bits(111, 96) == 4 && w.bits(127, 112) == 8);
  CHECK(round_trip(d, branch(Mnemonic::Continue, 16, -80), w));
  CHECK(round_trip(d, branch(Mnemonic::Halt, 48, 96), w));
  // A non-compare IF word whose sources are not null is refused.
  CHECK(encode(d, branch(Mnemonic::If, 48), w) == EncodeStatus::Ok);
  Word128 bad = w;
  bad.set_bits(76, 69, 7);   // source 0 register number
  CHECK(decode(d, bad, back) != DecodeStatus::Ok || back.op != Mnemonic::If || back.cond_modifier != 0);
}

// --- JMPI (11.6) -------------------------------------------------------------------------------------------------------------------------

void test_jmpi() {
  struct Row {
    Generation g;
    int32_t jip;
    uint64_t stored;   // the value the field holds
    uint32_t hi, lo;
  };
  // A jump 48 bytes ahead of the JMPI: 32 bytes past the next instruction (two Gen4 instructions, four Gen5/Gen6 units, 32 bytes on Gen7 to
  // Gen11), 48 bytes from the JMPI on Gen12 and later.
  const Row rows[] = {
      {Generation::Gen4, 48, 2, 111, 96},    {Generation::G45, 48, 2, 111, 96},     {Generation::Gen5, 48, 4, 111, 96},
      {Generation::Gen6, 48, 4, 127, 96},    {Generation::Gen7, 48, 32, 127, 96},   {Generation::Gen7_5, 48, 32, 127, 96},
      {Generation::Gen8, 48, 32, 127, 96},   {Generation::Gen9, 48, 32, 127, 96},   {Generation::Gen11, 48, 32, 127, 96},
      {Generation::Gen12, 48, 48, 127, 96},  {Generation::Gen12_5, 48, 48, 127, 96}, {Generation::Xe2, 48, 48, 127, 96},
      {Generation::Xe3, 48, 48, 127, 96},    {Generation::Xe3P, 48, 48, 127, 96},
  };
  for (const Row& r : rows) {
    const DeviceTraits d = default_device_traits(r.g);
    Instruction j = branch(Mnemonic::Jmpi, r.jip, 0, 1);
    j.no_mask = true;
    j.pred_control = enums::kPredicateNormal;
    Word128 w;
    CHECK(round_trip(d, j, w));
    CHECK(w.bits(r.hi, r.lo) == r.stored);
    // Backwards: a loop back to the JMPI itself.
    Instruction back = branch(Mnemonic::Jmpi, -32, 0, 1);
    CHECK(round_trip(d, back, w));
    if (r.g <= Generation::Gen5) CHECK(w.bits(127, 112) == 0);   // the 16-bit count only
    // Misaligned or impossible targets.
    CHECK(encode(d, branch(Mnemonic::Jmpi, 4, 0, 1), w) == EncodeStatus::BadBranchOffset);
    if (r.g <= Generation::G45) CHECK(encode(d, branch(Mnemonic::Jmpi, 24, 0, 1), w) == EncodeStatus::BadBranchOffset);
    CHECK(encode(d, branch(Mnemonic::Jmpi, 48, 16, 1), w) == EncodeStatus::BadBranchOffset);
    // The register form: Gen7 and later, a GRF of type D.
    Instruction reg = branch(Mnemonic::Jmpi, 0, 0, 1);
    reg.src[0] = grf(20, 4, Type::D, kScalarRegion);
    if (r.g >= Generation::Gen7) {
      CHECK(round_trip(d, reg, w));
      reg.src[0].type = Type::UD;
      CHECK(encode(d, reg, w) == EncodeStatus::BadOperand);
      reg.src[0].type = Type::D;
      reg.src[0].negate = true;
      CHECK(encode(d, reg, w) == EncodeStatus::BadOperand);
      reg.src[0].negate = false;
      reg.jip = 16;
      CHECK(encode(d, reg, w) == EncodeStatus::BadBranchOffset);
    } else {
      CHECK(encode(d, reg, w) == EncodeStatus::BadOperand);
    }
    Instruction cm = branch(Mnemonic::Jmpi, 48, 0, 1);
    cm.cond_modifier = 1;
    CHECK(encode(d, cm, w) == EncodeStatus::BadControl);
  }
  // Gen4/5: only 16 bits of count (32767 units).
  Word128 w;
  CHECK(encode(default_device_traits(Generation::Gen4), branch(Mnemonic::Jmpi, 16 + 32768 * 16, 0, 1), w) == EncodeStatus::BadBranchOffset);
  CHECK(encode(default_device_traits(Generation::Gen4), branch(Mnemonic::Jmpi, 16 + 32767 * 16, 0, 1), w) == EncodeStatus::Ok);
}

// --- CALL, CALLA, RET, BRD, BRC (11.6) ---------------------------------------------------------------------------------------------

void test_subroutines() {
  for (uint32_t gi = 0; gi < kGenerationCount; ++gi) {
    const Generation g = static_cast<Generation>(gi);
    if (encoding_family(g) == EncodingFamily::Legacy && g < Generation::Gen6) continue;
    const DeviceTraits d = default_device_traits(g);
    Word128 w;
    Instruction call = branch(Mnemonic::Call, 64, 0, 1);
    call.dst = grf_dst(10, 0, Type::UD);
    if (g == Generation::Gen6) {
      CHECK(encode(d, call, w) == EncodeStatus::NotSupportedYet);   // no operand form or unit for Gen6 in the document
      continue;
    }
    // CALL: the target in bytes in bits 127:96 on every generation (source 1 before Gen12, source 0 from Gen12).
    CHECK(round_trip(d, call, w) && w.bits(127, 96) == 64);
    Instruction back;
    CHECK(decode(d, w, back) == DecodeStatus::Ok && back.dst == call.dst);
    Instruction cb = branch(Mnemonic::Call, -48, 0, 1);
    cb.dst = grf_dst(10, 0, Type::D);
    CHECK(round_trip(d, cb, w) && w.bits(127, 96) == (uint64_t(-48) & 0xFFFFFFFFu));
    Instruction creg = call;
    creg.jip = 0;
    creg.src[0] = grf(30, 8, Type::D, kScalarRegion);
    CHECK(round_trip(d, creg, w));
    creg.jip = 16;
    CHECK(encode(d, creg, w) == EncodeStatus::BadBranchOffset);
    creg.jip = 0;
    creg.src[0].type = Type::UD;
    CHECK(encode(d, creg, w) == EncodeStatus::BadOperand);
    Instruction nodst = branch(Mnemonic::Call, 64, 0, 1);
    CHECK(encode(d, nodst, w) == EncodeStatus::BadOperand);
    Instruction cu = call;
    cu.uip = 16;
    CHECK(encode(d, cu, w) == EncodeStatus::BadBranchOffset);
    cu = call;
    cu.jip = 4;
    CHECK(encode(d, cu, w) == EncodeStatus::BadBranchOffset);
    cu = call;
    cu.cond_modifier = 1;
    CHECK(encode(d, cu, w) == EncodeStatus::BadControl);
    // CALLA: an absolute target, never negative, no register form.
    if (opcode_of(g, Mnemonic::Calla).has_value()) {
      Instruction ca = call;
      ca.op = Mnemonic::Calla;
      ca.jip = 0x1000;
      CHECK(round_trip(d, ca, w) && w.bits(127, 96) == 0x1000);
      ca.jip = -16;
      CHECK(encode(d, ca, w) == EncodeStatus::BadBranchOffset);
      ca.jip = 0;
      ca.src[0] = grf(30, 0, Type::D, kScalarRegion);
      CHECK(encode(d, ca, w) == EncodeStatus::BadOperand);
    }
    // RET: the return register in source 0, nothing else.
    Instruction ret = branch(Mnemonic::Ret, 0, 0, 1);
    ret.src[0] = grf(10, 0, Type::UD, kScalarRegion);
    CHECK(round_trip(d, ret, w));
    CHECK(decode(d, w, back) == DecodeStatus::Ok && back.dst == Operand{});
    ret.jip = 16;
    CHECK(encode(d, ret, w) == EncodeStatus::BadBranchOffset);
    ret.jip = 0;
    ret.src[0] = Operand{};
    CHECK(encode(d, ret, w) == EncodeStatus::BadOperand);
    ret.src[0] = grf(10, 0, Type::F, kScalarRegion);
    CHECK(encode(d, ret, w) == EncodeStatus::BadOperand);
    // BRD and BRC: 8-byte units in a W immediate before Gen8 (BRC's UIP in the upper half), bytes in a D immediate from Gen8 (UIP in 95:64).
    if (!opcode_of(g, Mnemonic::Brd).has_value()) continue;
    const bool w16 = g < Generation::Gen8;
    const Instruction brd = branch(Mnemonic::Brd, 64, 0, 1);
    CHECK(round_trip(d, brd, w));
    if (w16) CHECK(w.bits(111, 96) == 8 && w.bits(127, 112) == 8);
    else CHECK(w.bits(127, 96) == 64);
    if (w16) {
      Word128 bad = w;
      bad.set_bits(127, 112, 9);
      CHECK(decode(d, bad, back) == DecodeStatus::BadField);
    }
    const Instruction brc = branch(Mnemonic::Brc, 64, 128, 1);
    CHECK(round_trip(d, brc, w));
    if (w16) CHECK(w.bits(111, 96) == 8 && w.bits(127, 112) == 16);
    else CHECK(w.bits(127, 96) == 64 && w.bits(95, 64) == 128);
    CHECK(encode(d, branch(Mnemonic::Brd, 64, 16, 1), w) == EncodeStatus::BadBranchOffset);
    CHECK(encode(d, branch(Mnemonic::Brc, 64, 4, 1), w) == EncodeStatus::BadBranchOffset);
    if (w16) CHECK(encode(d, branch(Mnemonic::Brd, 8 * 32768, 0, 1), w) == EncodeStatus::BadBranchOffset);
    Instruction breg = branch(Mnemonic::Brd, 0, 0, 1);
    breg.src[0] = grf(40, 0, w16 ? Type::W : Type::D, kScalarRegion);
    CHECK(round_trip(d, breg, w));
    breg.op = Mnemonic::Brc;
    CHECK(round_trip(d, breg, w));
    breg.uip = 16;
    CHECK(encode(d, breg, w) == EncodeStatus::BadBranchOffset);
    breg.uip = 0;
    breg.src[0].type = w16 ? Type::D : Type::W;
    CHECK(encode(d, breg, w) == EncodeStatus::BadOperand);
  }
}

// --- Linking (E1 to E4) ------------------------------------------------------------------------------------------------------------------

Instruction add() {
  Instruction i;
  i.op = Mnemonic::Add;
  i.dst = grf_dst(10, 0, Type::F);
  i.src[0] = grf(11, 0, Type::F);
  i.src[1] = grf(12, 0, Type::F);
  return i;
}
Instruction pred(Mnemonic op) {
  Instruction i = branch(op);
  i.pred_control = enums::kPredicateNormal;
  return i;
}

struct Linked {
  drivertest::DmaArena& arena;
  List<Instruction> out;
  List<uint32_t> index;
  FlowStatus status = FlowStatus::Ok;
  explicit Linked(drivertest::DmaArena& a) : arena(a), out(a), index(a) {}
  void go(const DeviceTraits& d, ArrayView<const Instruction> code, const FlowOptions& o = {}) {
    status = link_control_flow(d, code, arena, out, index, o);
    if (status != FlowStatus::Ok) return;
    // Everything linked encodes on its generation.
    for (const Instruction& i : out.view()) {
      Word128 w;
      const EncodeStatus e = encode(d, i, w);
      CHECK(e == EncodeStatus::Ok);
      if (e != EncodeStatus::Ok) printf("  %s %s: %s\n", generation_info(d.generation).name, mnemonic_name(i.op), encode_status_name(e));
    }
  }
  // The output position an instruction's byte offset points to.
  uint32_t target(uint32_t at, int32_t bytes) const { return static_cast<uint32_t>(int32_t(at) + bytes / 16); }
};

// 0 IF, 1 add, 2 ELSE, 3 add, 4 ENDIF, 5 add
const Instruction kIfElse[] = {pred(Mnemonic::If), add(), branch(Mnemonic::Else), add(), branch(Mnemonic::Endif), add()};
// 0 DO, 1 add, 2 IF, 3 BREAK, 4 ENDIF, 5 CONTINUE, 6 WHILE, 7 add
const Instruction kLoop[] = {branch(Mnemonic::Do), add(), pred(Mnemonic::If), pred(Mnemonic::Break), branch(Mnemonic::Endif),
                             pred(Mnemonic::Continue), pred(Mnemonic::While), add()};

void test_link_modern(drivertest::DmaArena& arena) {
  // Gen11, Gen12 and later: no workaround; IF JIP after the ELSE, UIP the ENDIF; ELSE JIP = UIP = ENDIF; ENDIF JIP the next instruction.
  for (Generation g : {Generation::Gen7, Generation::Gen11, Generation::Gen12, Generation::Xe2}) {
    const DeviceTraits d = default_device_traits(g);
    Linked l(arena);
    l.go(d, ArrayView<const Instruction>(kIfElse, 6));
    CHECK(l.status == FlowStatus::Ok && l.out.count() == 6);
    if (l.status != FlowStatus::Ok) continue;
    CHECK(l.out[0].jip == 3 * 16 && l.out[0].uip == 4 * 16);
    CHECK(l.out[2].jip == 2 * 16 && l.out[2].uip == 2 * 16 && !l.out[2].branch_control);
    CHECK(l.out[4].jip == 16 && l.out[4].uip == 0);
    // The loop: DO is dropped; WHILE goes back to the first body instruction; BREAK JIP the ENDIF of its IF (the innermost block end) and
    // UIP the WHILE; CONTINUE JIP and UIP the WHILE; the ENDIF jumps to the WHILE that ends the enclosing loop.
    Linked m(arena);
    m.go(d, ArrayView<const Instruction>(kLoop, 8));
    CHECK(m.status == FlowStatus::Ok && m.out.count() == 7);
    if (m.status != FlowStatus::Ok) continue;
    CHECK(m.index[0] == 0 && m.index[1] == 0 && m.index[6] == 5);
    CHECK(m.out[0].op == Mnemonic::Add && m.out[5].op == Mnemonic::While);
    CHECK(m.target(5, m.out[5].jip) == 0);                                   // WHILE -> the add after DO
    CHECK(m.out[1].op == Mnemonic::If && m.target(1, m.out[1].jip) == 3 && m.target(1, m.out[1].uip) == 3);
    CHECK(m.target(2, m.out[2].jip) == 3 && m.target(2, m.out[2].uip) == 5);  // BREAK
    CHECK(m.target(3, m.out[3].jip) == 5);                                    // ENDIF -> WHILE
    CHECK(m.target(4, m.out[4].jip) == 5 && m.target(4, m.out[4].uip) == 5);  // CONTINUE
  }
}

void test_link_workaround(drivertest::DmaArena& arena) {
  // Gen8 and Gen9: a NOP before the ENDIF, the ELSE's JIP on it with branch control, UIP on the ENDIF (Wa_220160235).
  for (Generation g : {Generation::Gen8, Generation::Gen9}) {
    const DeviceTraits d = default_device_traits(g);
    Linked l(arena);
    l.go(d, ArrayView<const Instruction>(kIfElse, 6));
    CHECK(l.status == FlowStatus::Ok && l.out.count() == 7);
    if (l.status != FlowStatus::Ok) continue;
    CHECK(l.out[4].op == Mnemonic::Nop && l.out[5].op == Mnemonic::Endif);
    CHECK(l.index[4] == 4 && l.index[5] == 6);
    CHECK(l.out[2].branch_control && l.target(2, l.out[2].jip) == 4 && l.target(2, l.out[2].uip) == 5);
    CHECK(l.target(0, l.out[0].jip) == 3 && l.target(0, l.out[0].uip) == 5);
    // An IF without ELSE gets no NOP.
    const Instruction plain[] = {pred(Mnemonic::If), add(), branch(Mnemonic::Endif)};
    Linked p(arena);
    p.go(d, ArrayView<const Instruction>(plain, 3));
    CHECK(p.status == FlowStatus::Ok && p.out.count() == 3 && p.target(0, p.out[0].jip) == 2);
  }
  CHECK(needs_else_workaround(Generation::Gen8) && needs_else_workaround(Generation::Gen9) && !needs_else_workaround(Generation::Gen11) &&
        !needs_else_workaround(Generation::Gen7_5));
}

void test_link_gen6(drivertest::DmaArena& arena) {
  const DeviceTraits d = default_device_traits(Generation::Gen6);
  Linked l(arena);
  l.go(d, ArrayView<const Instruction>(kIfElse, 6));
  CHECK(l.status == FlowStatus::Ok && l.out.count() == 6);
  if (l.status == FlowStatus::Ok) {
    // IF to after the ELSE; ELSE to the ENDIF; ENDIF count 2 (16 bytes); no UIP on these.
    CHECK(l.out[0].jip == 48 && l.out[0].uip == 0 && l.out[2].jip == 32 && l.out[4].jip == 16);
  }
  Linked m(arena);
  m.go(d, ArrayView<const Instruction>(kLoop, 8));
  CHECK(m.status == FlowStatus::Ok && m.out.count() == 7);
  if (m.status == FlowStatus::Ok) {
    CHECK(m.target(5, m.out[5].jip) == 0);
    CHECK(m.target(2, m.out[2].jip) == 3 && m.target(2, m.out[2].uip) == 5);   // BREAK keeps JIP and UIP
    CHECK(m.out[3].jip == 16);                                                  // ENDIF: next instruction
  }
}

void test_link_gen4(drivertest::DmaArena& arena) {
  for (Generation g : {Generation::Gen4, Generation::Gen5}) {
    const DeviceTraits d = default_device_traits(g);
    Linked l(arena);
    l.go(d, ArrayView<const Instruction>(kIfElse, 6));
    CHECK(l.status == FlowStatus::Ok && l.out.count() == 6);
    if (l.status != FlowStatus::Ok) continue;
    // IF (with ELSE): else - if = 2; ELSE: endif - else + 1 = 3, pop 1; ENDIF: 0, pop 1; all three with thread control "switch".
    CHECK(l.out[0].op == Mnemonic::If && l.out[0].jip == 2 * 16 && l.out[0].pop_count == 0 && l.out[0].thread_control == 2);
    CHECK(l.out[2].jip == 3 * 16 && l.out[2].pop_count == 1 && l.out[2].thread_control == 2);
    CHECK(l.out[4].jip == 0 && l.out[4].pop_count == 1 && l.out[4].thread_control == 2);
    // IF without ELSE becomes IFF with endif - if + 1.
    const Instruction plain[] = {pred(Mnemonic::If), add(), add(), branch(Mnemonic::Endif)};
    Linked p(arena);
    p.go(d, ArrayView<const Instruction>(plain, 4));
    CHECK(p.status == FlowStatus::Ok && p.out[0].op == Mnemonic::Iff && p.out[0].jip == 4 * 16);
    // The loop: DO kept; WHILE do - while + 1 = -5; BREAK while - break + 1 = 4 with one IF to pop; CONTINUE while - continue = 1, pop 0.
    Linked m(arena);
    m.go(d, ArrayView<const Instruction>(kLoop, 8));
    CHECK(m.status == FlowStatus::Ok && m.out.count() == 8);
    if (m.status != FlowStatus::Ok) continue;
    CHECK(m.out[0].op == Mnemonic::Do);
    CHECK(m.out[6].jip == -5 * 16 && m.out[6].pop_count == 0);
    CHECK(m.out[3].jip == 4 * 16 && m.out[3].pop_count == 1);
    CHECK(m.out[5].jip == 1 * 16 && m.out[5].pop_count == 0);
    CHECK(m.out[2].op == Mnemonic::Iff);
  }
}

void test_link_spf(drivertest::DmaArena& arena) {
  // Single program flow (Gen4/5): IF a predicated, inverted ADD ip; ELSE an unconditional one; ENDIF and DO vanish; WHILE an ADD back.
  const DeviceTraits d = default_device_traits(Generation::Gen5);
  FlowOptions o;
  o.single_program_flow = true;
  Linked l(arena);
  l.go(d, ArrayView<const Instruction>(kIfElse, 6), o);
  CHECK(l.status == FlowStatus::Ok && l.out.count() == 5);
  if (l.status == FlowStatus::Ok) {
    const Instruction& i0 = l.out[0];
    CHECK(i0.op == Mnemonic::Add && i0.dst.nr == arf::kIp && i0.pred_control == enums::kPredicateNormal && i0.pred_inv);
    CHECK(i0.src[1].file == RegFile::Immediate && i0.src[1].imm == 3 * 16);   // lands after the ELSE
    const Instruction& i2 = l.out[2];
    CHECK(i2.op == Mnemonic::Add && i2.pred_control == 0 && i2.src[1].imm == 2 * 16);   // past the (vanished) ENDIF
  }
  const Instruction loop[] = {branch(Mnemonic::Do), add(), add(), pred(Mnemonic::While), add()};
  Linked m(arena);
  m.go(d, ArrayView<const Instruction>(loop, 5), o);
  CHECK(m.status == FlowStatus::Ok && m.out.count() == 4);
  if (m.status == FlowStatus::Ok) CHECK(m.out[2].op == Mnemonic::Add && static_cast<int32_t>(m.out[2].src[1].imm) == -2 * 16 && !m.out[2].pred_inv);
  Linked b(arena);
  b.go(d, ArrayView<const Instruction>(kLoop, 8), o);
  CHECK(b.status == FlowStatus::NotInSpf);
  b.go(default_device_traits(Generation::Gen6), ArrayView<const Instruction>(kIfElse, 6), o);
  CHECK(b.status == FlowStatus::NotInSpf);
}

void test_link_halt(drivertest::DmaArena& arena) {
  // 0 IF, 1 HALT, 2 ENDIF, 3 HALT, 4 HALT (the target), 5 add. HALT inside a block: JIP the block end; outside: JIP = UIP; all UIPs after
  // the target, which jumps one instruction ahead with both.
  const Instruction code[] = {pred(Mnemonic::If), pred(Mnemonic::Halt), branch(Mnemonic::Endif), pred(Mnemonic::Halt), branch(Mnemonic::Halt), add()};
  for (Generation g : {Generation::Gen6, Generation::Gen9, Generation::Xe2}) {
    FlowOptions o;
    o.halt_target = 4;
    Linked l(arena);
    l.go(default_device_traits(g), ArrayView<const Instruction>(code, 6), o);
    CHECK(l.status == FlowStatus::Ok);
    if (l.status != FlowStatus::Ok) continue;
    CHECK(l.target(1, l.out[1].jip) == 2 && l.target(1, l.out[1].uip) == 5);
    CHECK(l.target(3, l.out[3].jip) == 5 && l.target(3, l.out[3].uip) == 5);
    CHECK(l.out[4].jip == 16 && l.out[4].uip == 16);
  }
  Linked l(arena);
  l.go(default_device_traits(Generation::Gen9), ArrayView<const Instruction>(code, 6));
  CHECK(l.status == FlowStatus::BadHaltTarget);
  FlowOptions o;
  o.halt_target = 5;
  l.go(default_device_traits(Generation::Gen9), ArrayView<const Instruction>(code, 6), o);
  CHECK(l.status == FlowStatus::BadHaltTarget);
  o.halt_target = 4;
  l.go(default_device_traits(Generation::Gen5), ArrayView<const Instruction>(code, 6), o);
  CHECK(l.status == FlowStatus::BadHaltTarget);
}

void test_link_refusals(drivertest::DmaArena& arena) {
  const DeviceTraits d = default_device_traits(Generation::Gen12);
  Linked l(arena);
  const Instruction lone_else[] = {branch(Mnemonic::Else)};
  l.go(d, ArrayView<const Instruction>(lone_else, 1));
  CHECK(l.status == FlowStatus::Unbalanced);
  const Instruction two_else[] = {pred(Mnemonic::If), branch(Mnemonic::Else), branch(Mnemonic::Else), branch(Mnemonic::Endif)};
  l.go(d, ArrayView<const Instruction>(two_else, 4));
  CHECK(l.status == FlowStatus::Unbalanced);
  const Instruction open_if[] = {pred(Mnemonic::If), add()};
  l.go(d, ArrayView<const Instruction>(open_if, 2));
  CHECK(l.status == FlowStatus::Unbalanced);
  const Instruction crossed[] = {branch(Mnemonic::Do), pred(Mnemonic::If), pred(Mnemonic::While), branch(Mnemonic::Endif)};
  l.go(d, ArrayView<const Instruction>(crossed, 4));
  CHECK(l.status == FlowStatus::Unbalanced);
  const Instruction stray_break[] = {pred(Mnemonic::If), pred(Mnemonic::Break), branch(Mnemonic::Endif)};
  l.go(d, ArrayView<const Instruction>(stray_break, 3));
  CHECK(l.status == FlowStatus::Unbalanced);
  const Instruction jmpi[] = {branch(Mnemonic::Jmpi, 32, 0, 1)};
  l.go(d, ArrayView<const Instruction>(jmpi, 1));
  CHECK(l.status == FlowStatus::Unstructured);
  // An empty program and one without flow control pass through.
  l.go(d, ArrayView<const Instruction>());
  CHECK(l.status == FlowStatus::Ok && l.out.count() == 0);
  // Gen4 BREAK with more than 15 IF blocks to pop.
  Instruction deep[40];
  uint32_t n = 0;
  deep[n++] = branch(Mnemonic::Do);
  for (uint32_t k = 0; k < 16; ++k) deep[n++] = pred(Mnemonic::If);
  deep[n++] = pred(Mnemonic::Break);
  for (uint32_t k = 0; k < 16; ++k) deep[n++] = branch(Mnemonic::Endif);
  deep[n++] = pred(Mnemonic::While);
  l.go(default_device_traits(Generation::Gen4), ArrayView<const Instruction>(deep, n));
  CHECK(l.status == FlowStatus::OffsetTooFar);
  l.go(default_device_traits(Generation::Gen7), ArrayView<const Instruction>(deep, n));
  CHECK(l.status == FlowStatus::Ok);
  for (uint32_t i = 0; i < 7; ++i) CHECK(flow_status_name(static_cast<FlowStatus>(i))[0] != '?');
}

// --- 11.7 -------------------------------------------------------------------------------------------------------------------------------

void test_live_channels() {
  for (uint32_t gi = 0; gi < kGenerationCount; ++gi) {
    const Generation g = static_cast<Generation>(gi);
    const DeviceTraits d = default_device_traits(g);
    for (uint8_t width : {8, 16, 32}) {
      const Optional<LiveChannelSequence> s = live_channel_mask(d, 0, 0, width);
      CHECK(s.has_value());
      if (!s.has_value()) continue;
      const LiveChannelSequence& q = s.value();
      CHECK(q.clear.no_mask && q.clear.exec_size == 1 && q.clear.dst.nr == arf::kFlag0 && q.clear.src[0].imm == 0);
      CHECK(!q.compare.no_mask && q.compare.cond_modifier == enums::kConditionZe && q.compare.exec_size == width);
      CHECK(q.compare.src[0] == q.compare.src[1] && q.compare.src[0].nr == 0);
      Word128 w;
      CHECK(encode(d, q.clear, w) == EncodeStatus::Ok);
      const EncodeStatus e = encode(d, q.compare, w);
      CHECK(e == EncodeStatus::Ok);
      if (e != EncodeStatus::Ok) printf("  %s SIMD%u: %s\n", generation_info(g).name, unsigned(width), encode_status_name(e));
      CHECK(validate(d, q.clear).ok() && validate(d, q.compare).ok());
    }
    CHECK(!live_channel_mask(d, static_cast<uint8_t>(flag_register_count(g)), 0, 8).has_value());
    CHECK(!live_channel_mask(d, 0, 1, 32).has_value());
    CHECK(!live_channel_mask(d, 0, 0, 4).has_value());
    const Optional<LiveChannelSequence> hi = live_channel_mask(d, 0, 1, 16);
    CHECK(hi.has_value() && hi.value().clear.dst.subnr == 2 && hi.value().compare.flag_subnr == 1);
  }
}

}  // namespace

int main() {
  drivertest::DmaArena arena;
  test_gen4_encoding();
  test_gen6_encoding();
  test_jmpi();
  test_subroutines();
  test_link_modern(arena);
  test_link_workaround(arena);
  test_link_gen6(arena);
  test_link_gen4(arena);
  test_link_spf(arena);
  test_link_halt(arena);
  test_link_refusals(arena);
  test_live_channels();
  if (g_failed) {
    printf("IntelEuFlowTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuFlowTest: all passed\n");
  return 0;
}
