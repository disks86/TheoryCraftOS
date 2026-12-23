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

// Host test of instruction compaction (docs/Hardware/Intel/ExecutionUnitIsa.md 11.13, Compaction and Encoding companions; checklist items
// I1 to I4):
//   - expansion of hand-built compacted words of Gen9, Gen12 and Xe2, checked bit by bit against table rows copied by hand from the
//     Compaction companion and the compacted-word layouts of the Encoding companion, and decoded by the native decoder;
//   - ordinary instructions of every compacting generation (moves, arithmetic with registers and immediates, three sources from Gen8)
//     compact, expand back to their native bits and decode to the instruction they were built from;
//   - the immediate rules of step 5 for every type, the canonicalisations of step 2, the refusals of step 1;
//   - consistency over random words and bit flips: whatever expands compacts again to the same native word;
//   - whole kernels: branch offsets patched to the compacted positions (decoded back and checked against the output offsets), G45 NENOP
//     alignment, final NOP padding, single program flow kept native, the compaction-off variant, bad targets.
#include <initializer_list>
#include <stdio.h>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuCompaction.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuFlow.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuTypes.hpp"

using namespace hardware::intel_eu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

const Generation kCompacting[] = {Generation::G45, Generation::Gen5, Generation::Gen6, Generation::Gen7, Generation::Gen7_5,
                                  Generation::Gen8, Generation::Gen9, Generation::Gen11, Generation::Gen12, Generation::Gen12_5,
                                  Generation::Xe2, Generation::Xe3, Generation::Xe3P};

uint8_t simd(Generation g) { return g >= Generation::Xe2 ? 16 : 8; }

Instruction mov(Operand dst, Operand src, uint8_t exec = 8) {
  Instruction i;
  i.op = Mnemonic::Mov;
  i.exec_size = exec;
  i.dst = dst;
  i.src[0] = src;
  return i;
}
Instruction two(Mnemonic op, Operand dst, Operand a, Operand b, uint8_t exec = 8) {
  Instruction i;
  i.op = op;
  i.exec_size = exec;
  i.dst = dst;
  i.src[0] = a;
  i.src[1] = b;
  return i;
}
Instruction mad(Generation g, uint8_t exec) {
  Instruction i;
  i.op = Mnemonic::Mad;
  i.exec_size = exec;
  i.align16 = g <= Generation::Gen9;
  i.dst = grf_dst(10, 0, Type::F);
  // From Gen12.5 the three-source tables hold <1;1,0> for contiguous sources (and no conversion is made for them).
  const Region r = i.align16 ? Region{4, 4, 1} : g >= Generation::Gen12_5 ? Region{1, 1, 0} : Region{8, 8, 1};
  for (uint32_t s = 0; s < 3; ++s) i.src[s] = grf(static_cast<uint16_t>(12 + 2 * s), 0, Type::F, r);
  return i;
}

uint64_t put(uint64_t value, uint32_t lo) { return value << lo; }

// Compacts and checks the result: bit 29 set, and the expansion decoding to what the native encoding of `expected` decodes to (the
// decoder's normal form, e.g. of Align16 swizzles, rather than the builder's).
bool compacts(const DeviceTraits& d, const Instruction& inst, const Instruction& expected, uint64_t* out = nullptr) {
  uint64_t c = 0;
  const CompactStatus s = compact_instruction(d, inst, c);
  if (s != CompactStatus::Ok) {
    printf("  %s %s: %s\n", generation_info(d.generation).name, mnemonic_name(inst.op), compact_status_name(s));
    return false;
  }
  Word128 back;
  Instruction decoded;
  if ((c & (1u << 29)) == 0 || expand(d, c, back) != ExpandStatus::Ok || decode(d, back, decoded) != DecodeStatus::Ok) return false;
  Word128 want_word;
  Instruction want;
  if (encode(d, expected, want_word) != EncodeStatus::Ok || decode(d, want_word, want) != DecodeStatus::Ok) return false;
  if (!(decoded == want)) {
    printf("  %s %s: decodes differently\n", generation_info(d.generation).name, mnemonic_name(inst.op));
    return false;
  }
  if (out) *out = c;
  return true;
}

// --- Expansion of hand-built words ---------------------------------------------------------------------------------------------------

void test_hand_expansion() {
  {
    // Gen9: MOV, control index 11 = 0x6000 (bits 33:31, 23:12, 10:9, 34, 8: native 22 and 21, execution size 8), datatype index 2 =
    // 0x40041 (bits 63:61, 94:89, 46:35: native 61 destination stride 1, 35 and 41: destination and source 0 are GRFs), subregister 0,
    // source 0 index 28 = 0x468 (bits 88:77: <8;8,1>), destination r10, source 0 r11. Compacted layout: opcode 6:0, control 12:8,
    // datatype 17:13, subregister 22:18, source 0 index 34:30, source 1 index 39:35, destination 47:40, source 0 55:48, source 1 63:56.
    const DeviceTraits d = default_device_traits(Generation::Gen9);
    const uint64_t c = opcode_of(Generation::Gen9, Mnemonic::Mov).value() | put(1, 29) | put(11, 8) | put(2, 13) | put(28, 30) | put(10, 40) |
                       put(11, 48);
    Word128 n;
    CHECK(expand(d, c, n) == ExpandStatus::Ok);
    CHECK(n.bits(23, 21) == 3 && n.bits(60, 53) == 10 && n.bits(76, 69) == 11 && n.bits(88, 77) == 0x468 && n.bits(63, 61) == 1);
    CHECK(n.bits(46, 35) == 0x041 && n.bits(94, 89) == 0 && n.bits(29, 29) == 0 && n.bits(6, 0) == 1);
    Instruction i;
    CHECK(decode(d, n, i) == DecodeStatus::Ok && i == mov(grf_dst(10, 0, Type::UD), grf(11, 0, Type::UD)));
    // Source 1 index 28 and register 13 on a two-source ADD with datatype 18 = 0x5d75d (all F): source 1 bits 120:109 = 0x468.
    const uint64_t a = opcode_of(Generation::Gen9, Mnemonic::Add).value() | put(1, 29) | put(11, 8) | put(18, 13) | put(28, 30) | put(28, 35) |
                       put(10, 40) | put(11, 48) | put(13, 56);
    CHECK(expand(d, a, n) == ExpandStatus::Ok && n.bits(120, 109) == 0x468 && n.bits(108, 101) == 13);
    CHECK(decode(d, n, i) == DecodeStatus::Ok && i == two(Mnemonic::Add, grf_dst(10, 0, Type::F), grf(11, 0, Type::F), grf(13, 0, Type::F)));
    // Condition modifier and debug are direct: compact 27:24 -> native 27:24, compact 7 -> native 30, compact 23 -> native 28.
    CHECK(expand(d, a | put(3, 24) | put(1, 7) | put(1, 23), n) == ExpandStatus::Ok && n.bits(27, 24) == 3 && n.bit(30) && n.bit(28));
    // An immediate: datatype 3 = 0x400c1 (source 0 file immediate), 13 bits from source 1 index (high 5) and register (low 8).
    const uint64_t m = opcode_of(Generation::Gen9, Mnemonic::Mov).value() | put(1, 29) | put(11, 8) | put(3, 13) | put(10, 40) |
                       put(0x1F, 35) | put(0xFE, 56);
    CHECK(expand(d, m, n) == ExpandStatus::Ok && n.dword(3) == 0xFFFFFFFEu && n.bits(42, 41) == 3);
  }
  {
    // Gen12: MOV, control 1 = 0x3 (bits 95:92 ... 18:16: execution size 8), datatype 12 = 0x96844, subregister 0, source 0 index 0 = 0x464
    // (bits 87, 86:84, 83:81, 80, 65:64, 45:44), destination r10, source 0 r11. Layout: control 28:24, datatype 34:30, subregister 39:35,
    // source 0 index 51:48, source 1 index 55:52, destination 23:16, source 0 47:40, source 1 63:56, SWSB 15:8.
    const DeviceTraits d = default_device_traits(Generation::Gen12);
    const uint64_t c = opcode_of(Generation::Gen12, Mnemonic::Mov).value() | put(1, 29) | put(1, 24) | put(12, 30) | put(10, 16) |
                       put(11, 40) | put(0x12, 8);
    Word128 n;
    CHECK(expand(d, c, n) == ExpandStatus::Ok);
    CHECK(n.bits(18, 16) == 3 && n.bits(63, 56) == 10 && n.bits(79, 72) == 11 && n.bits(15, 8) == 0x12 && n.bits(39, 36) == 2 &&
          n.bits(43, 40) == 2 && n.bits(86, 84) == 4 && n.bits(83, 81) == 3);
    Instruction i;
    Instruction want = mov(grf_dst(10, 0, Type::UD), grf(11, 0, Type::UD));
    want.swsb = 0x12;
    CHECK(decode(d, n, i) == DecodeStatus::Ok && i == want);
    // Its immediate form: datatype 2 = 0x2b54 (source 0 immediate, bit 46), the 12 bits as source 1 register (high 8) and index (low 4).
    const uint64_t m = opcode_of(Generation::Gen12, Mnemonic::Mov).value() | put(1, 29) | put(1, 24) | put(2, 30) | put(10, 16) |
                       put(0xAB, 56) | put(0xC, 52);
    CHECK(expand(d, m, n) == ExpandStatus::Ok && n.bit(46) && n.dword(3) == 0xABC00000u);   // F keeps the top 12 bits
  }
  {
    // Xe2: MOV, control 0 = 0x4 (bits 20:18: execution size 16), datatype 3 = 0x6844, source 0 index 0 = 0x100 (<1;1,0>), destination r10,
    // source 0 r11. Layout: control 22:18, datatype 31:30 and 28:26, subregister 51:48, source 0 index 25:23, destination 39:32, source 0
    // 47:40, SWSB 17:8.
    const DeviceTraits d = default_device_traits(Generation::Xe2);
    const uint64_t c = opcode_of(Generation::Xe2, Mnemonic::Mov).value() | put(1, 29) | put(0, 18) | put(3 & 7, 26) | put(3 >> 3, 30) |
                       put(10, 32) | put(11, 40);
    Word128 n;
    CHECK(expand(d, c, n) == ExpandStatus::Ok && n.bits(20, 18) == 4 && n.bits(63, 56) == 10 && n.bits(79, 72) == 11 &&
          n.bits(86, 84) == 1 && n.bits(83, 81) == 0);
    Instruction i;
    CHECK(decode(d, n, i) == DecodeStatus::Ok && i == mov(grf_dst(10, 0, Type::UD), grf(11, 0, Type::UD, Region{1, 1, 0}), 16));
  }
  // Errors.
  const DeviceTraits d9 = default_device_traits(Generation::Gen9);
  Word128 n;
  CHECK(expand(d9, 1, n) == ExpandStatus::NotCompacted);
  CHECK(expand(default_device_traits(Generation::Gen4), put(1, 29) | 1, n) == ExpandStatus::NotSupported);
  CHECK(expand(d9, put(1, 29) | 0x7F, n) == ExpandStatus::UnknownOpcode);
  CHECK(expand(default_device_traits(Generation::Gen7), put(1, 29) | opcode_of(Generation::Gen7, Mnemonic::Mad).value(), n) ==
        ExpandStatus::UnknownOpcode);   // no three-source compaction before Gen8
}

// --- Ordinary instructions ------------------------------------------------------------------------------------------------------------

void test_round_trips() {
  for (Generation g : kCompacting) {
    const DeviceTraits d = default_device_traits(g);
    const uint8_t w = simd(g);
    const Region r = g >= Generation::Gen12_5 ? Region{1, 1, 0} : Region{8, 8, 1};   // what canonicalisation gives from Gen12.5
    // Register forms compact from Gen7 (and G45 to Gen6 for the move).
    const Instruction m = mov(grf_dst(10, 0, Type::UD), grf(11, 0, Type::UD), w);
    Instruction mc = m;
    mc.src[0].region = r;
    CHECK(compacts(d, m, mc));
    if (g >= Generation::Gen7) {
      // Xe3P source 1 is <1;1,0> or scalar only (11.2.2).
      const Region s1 = g == Generation::Xe3P ? Region{1, 1, 0} : Region{8, 8, 1};
      const Instruction a = two(Mnemonic::Add, grf_dst(10, 0, Type::F), grf(12, 0, Type::F), grf(14, 0, Type::F, s1), w);
      Instruction ac = a;
      ac.src[0].region = r;
      ac.src[1].region = g >= Generation::Gen12_5 ? Region{1, 1, 0} : s1;
      CHECK(compacts(d, a, ac));
      const Instruction mu = two(Mnemonic::Mul, grf_dst(20, 0, Type::F), grf(21, 0, Type::F), grf(22, 0, Type::F, s1), w);
      Instruction muc = mu;
      muc.src[0].region = r;
      muc.src[1].region = ac.src[1].region;
      CHECK(compacts(d, mu, muc));
    }
    // Immediates (none on G45 and Gen5): a move of a small D (scalar on Gen6, whose table has that row; SIMD8 from Gen7), 1.0 from Gen12
    // (scalar from Xe2), and from Gen12 an ADD with one.
    const Instruction im = g >= Generation::Gen12 ? mov(grf_dst(10, 0, Type::F), immediate(Type::F, 0x3F800000u), g >= Generation::Xe2 ? 1 : 8)
                                                  : mov(grf_dst(10, 0, Type::D), immediate(Type::D, 4), g == Generation::Gen6 ? 1 : 8);
    const Instruction imc = canonicalize_for_compaction(g, im);
    uint64_t c = 0;
    if (g <= Generation::Gen5) {
      CHECK(compact_instruction(d, im, c) == CompactStatus::Refused);
    } else {
      CHECK(compacts(d, im, imc));
    }
    if (g >= Generation::Gen12) {
      const Instruction ai = two(Mnemonic::Add, grf_dst(10, 0, Type::D), grf(12, 0, Type::D), immediate(Type::D, 0xFFFFFFFFu), w);
      Instruction aic = ai;
      aic.src[0].region = r;
      if (g < Generation::Xe2) CHECK(compacts(d, ai, aic));   // the Xe2 tables keep no D row with a source 1 immediate
      const Instruction big = two(Mnemonic::Add, grf_dst(10, 0, Type::D), grf(12, 0, Type::D), immediate(Type::D, 0x12345), w);
      CHECK(compact_instruction(d, big, c) != CompactStatus::Ok);
    }
    // Three sources from Gen8 (not Gen11, whose Align1 form the Align16 tables do not cover).
    if (g >= Generation::Gen8 && g != Generation::Gen11) {
      const Instruction t = mad(g, g >= Generation::Xe2 ? 16 : 8);
      CHECK(compacts(d, t, t));
    }
    // Registers above what the three-source 7-bit fields hold stay native on Gen8 and Gen9.
    if (g == Generation::Gen8 || g == Generation::Gen9) {
      Instruction t = mad(g, 8);
      t.dst.nr = 120;
      t.src[0].nr = 126;
      CHECK(compact_instruction(d, t, c) == CompactStatus::NotExact || compact_instruction(d, t, c) == CompactStatus::NoTableEntry ||
            compact_instruction(d, t, c) == CompactStatus::Ok);
      if (compact_instruction(d, t, c) == CompactStatus::Ok) CHECK(compacts(d, t, t));
    }
  }
}

// --- Immediates -----------------------------------------------------------------------------------------------------------------------

void test_immediates() {
  for (Generation g : {Generation::Gen6, Generation::Gen9, Generation::Gen11}) {
    CHECK(compact_immediate(g, Type::UD, 0).value() == 0);
    CHECK(compact_immediate(g, Type::UD, 0xFFF).value() == 0xFFF);
    CHECK(!compact_immediate(g, Type::UD, 0x1000).has_value());          // bit 12 set but the upper 20 bits clear
    CHECK(compact_immediate(g, Type::D, 0xFFFFF000u).value() == 0x1000);
    CHECK(compact_immediate(g, Type::F, 0xFFFFFFFFu).value() == 0x1FFF);
    CHECK(!compact_immediate(g, Type::F, 0x3F800000u).has_value());
    CHECK(!compact_immediate(g, Type::DF, 0).has_value());
    CHECK(expand_immediate(g, Type::UW, 0x1000).value() == 0xFFFFF000u);
    CHECK(expand_immediate(g, Type::UW, 0x0FFF).value() == 0xFFFu);
    CHECK(!expand_immediate(g, Type::UD, 0x2000).has_value());
  }
  for (Generation g : {Generation::Gen12, Generation::Gen12_5, Generation::Xe2, Generation::Xe3P}) {
    CHECK(compact_immediate(g, Type::F, 0x3F800000u).value() == 0x3F8);   // 1.0
    CHECK(compact_immediate(g, Type::F, 0xBF800000u).value() == 0xBF8);   // -1.0
    CHECK(!compact_immediate(g, Type::F, 0x3F800001u).has_value());
    CHECK(compact_immediate(g, Type::HF, 0x3C003C00u).value() == 0x3C0);
    CHECK(!compact_immediate(g, Type::HF, 0x3C013C01u).has_value());
    CHECK(!compact_immediate(g, Type::HF, 0x3C004000u).has_value());
    CHECK(compact_immediate(g, Type::UD, 0xFFFu).value() == 0xFFF && !compact_immediate(g, Type::UD, 0x1000u).has_value());
    CHECK(compact_immediate(g, Type::UV, 0x123u).value() == 0x123 && compact_immediate(g, Type::V, 0xFFFu).value() == 0xFFF);
    CHECK(compact_immediate(g, Type::VF, 0x38u).value() == 0x38 && !compact_immediate(g, Type::VF, 0x3800u).has_value());
    CHECK(compact_immediate(g, Type::UW, 0x00050005u).value() == 5 && !compact_immediate(g, Type::UW, 0x00050006u).has_value());
    CHECK(!compact_immediate(g, Type::UW, 0x10001000u).has_value());
    CHECK(compact_immediate(g, Type::D, 0xFFFFFFFFu).value() == 0xFFF && compact_immediate(g, Type::D, 0x7FFu).value() == 0x7FF);
    CHECK(!compact_immediate(g, Type::D, 0x800u).has_value() && compact_immediate(g, Type::D, 0xFFFFF800u).value() == 0x800);
    CHECK(compact_immediate(g, Type::W, 0xFFFFFFFFu).value() == 0xFFF && !compact_immediate(g, Type::W, 0xFFFF0001u).has_value());
    CHECK(compact_immediate(g, Type::W, 0xF800F800u).value() == 0x800);
    for (Type t : {Type::B, Type::UB, Type::Q, Type::UQ, Type::DF}) CHECK(!compact_immediate(g, t, 0).has_value());
    CHECK(expand_immediate(g, Type::HF, 0x3C0).value() == 0x3C003C00u && expand_immediate(g, Type::W, 0x800).value() == 0xF800F800u);
    CHECK(!expand_immediate(g, Type::D, 0x1000).has_value());
    // Every 12-bit pattern of every type that compacts goes back to itself.
    for (Type t : {Type::F, Type::HF, Type::UD, Type::D, Type::UW, Type::W, Type::V, Type::UV, Type::VF}) {
      for (uint32_t c = 0; c < 0x1000; ++c) {
        const Optional<uint32_t> v = expand_immediate(g, t, c);
        CHECK(v.has_value() && compact_immediate(g, t, v.value()).value() == c);
      }
    }
  }
  CHECK(!compact_immediate(Generation::Gen4, Type::UD, 0).has_value());
}

// --- Canonicalisation -----------------------------------------------------------------------------------------------------------------

void test_canonical() {
  const Instruction a = two(Mnemonic::Add, grf_dst(10, 0, Type::F), grf(12, 0, Type::F), grf(14, 0, Type::F, Region{4, 4, 1}), 16);
  const Instruction c125 = canonicalize_for_compaction(Generation::Gen12_5, a);
  CHECK(c125.src[0].region == (Region{1, 1, 0}) && c125.src[1].region == (Region{1, 1, 0}));
  const Instruction cx3p = canonicalize_for_compaction(Generation::Xe3P, a);
  CHECK(cx3p.src[0].region == (Region{1, 1, 0}) && cx3p.src[1].region == (Region{4, 4, 1}));
  CHECK(canonicalize_for_compaction(Generation::Gen12, a) == a);
  Instruction stride2 = a;
  stride2.src[0].region = Region{16, 8, 2};
  CHECK(canonicalize_for_compaction(Generation::Xe2, stride2).src[0].region == (Region{16, 8, 2}));

  const Instruction z = mov(grf_dst(10, 0, Type::F), immediate(Type::F, 0));
  CHECK(canonicalize_for_compaction(Generation::Gen9, z).src[0].type == Type::VF);
  CHECK(canonicalize_for_compaction(Generation::Gen12, z) == z);
  Instruction one = z;
  one.src[0].imm = 0x3F800000u;
  CHECK(canonicalize_for_compaction(Generation::Gen9, one) == one);
  Instruction strided = z;
  strided.dst.hstride = 2;
  CHECK(canonicalize_for_compaction(Generation::Gen9, strided) == strided);
  const Instruction dd = mov(grf_dst(10, 0, Type::D), immediate(Type::D, 7));
  const Instruction ddc = canonicalize_for_compaction(Generation::Gen8, dd);
  CHECK(ddc.dst.type == Type::UD && ddc.src[0].type == Type::UD);
  Instruction cond = dd;
  cond.cond_modifier = 1;
  CHECK(canonicalize_for_compaction(Generation::Gen8, cond) == cond);
  Instruction sat = dd;
  sat.saturate = true;
  CHECK(canonicalize_for_compaction(Generation::Gen8, sat) == sat);
  // The VF form compacts on Gen8 to Gen11 and decodes as the VF move of the same value.
  for (Generation g : {Generation::Gen8, Generation::Gen9, Generation::Gen11}) {
    const DeviceTraits d = default_device_traits(g);
    CHECK(compacts(d, z, canonicalize_for_compaction(g, z)));
  }
}

// --- Refusals -------------------------------------------------------------------------------------------------------------------------

void test_refusals() {
  uint64_t c;
  Word128 w;
  const DeviceTraits d4 = default_device_traits(Generation::Gen4);
  CHECK(compact(d4, w, c) == CompactStatus::NotSupported);
  CHECK(compact_instruction(d4, mov(grf_dst(1, 0, Type::UD), grf(2, 0, Type::UD)), c) == CompactStatus::NotSupported);
  for (Generation g : kCompacting) {
    const DeviceTraits d = default_device_traits(g);
    Word128 nop;
    nop.set_bits(6, 0, opcode_of(g, Mnemonic::Nop).value());
    CHECK(compact(d, nop, c) == CompactStatus::Refused);
    Word128 compacted = nop;
    compacted.set_bits(29, 29, 1);
    CHECK(compact(d, compacted, c) == CompactStatus::AlreadyCompacted);
    // A SEND with EOT: bit 127 before Gen12, bit 34 from Gen12.
    Word128 send;
    send.set_bits(6, 0, opcode_of(g, Mnemonic::Send).value());
    send.set_bits(g >= Generation::Gen12 ? 34 : 127, g >= Generation::Gen12 ? 34 : 127, 1);
    CHECK(compact(d, send, c) == CompactStatus::Refused);
  }
  // SENDG on Xe3P.
  const Optional<uint8_t> sendg = opcode_of(Generation::Xe3P, Mnemonic::Sendg);
  if (sendg.has_value()) {
    Word128 s;
    s.set_bits(6, 0, sendg.value());
    CHECK(compact(default_device_traits(Generation::Xe3P), s, c) == CompactStatus::Refused);
  }
  // Three sources on Gen6 and Gen7.
  for (Generation g : {Generation::Gen6, Generation::Gen7, Generation::Gen7_5}) {
    Word128 t;
    t.set_bits(6, 0, opcode_of(g, Mnemonic::Mad).value());
    CHECK(compact(default_device_traits(g), t, c) == CompactStatus::Refused);
  }
  // Gen8 mixed-precision bits 36:35 of a three-source instruction.
  {
    const DeviceTraits d = default_device_traits(Generation::Gen8);
    Word128 t;
    CHECK(encode(d, mad(Generation::Gen8, 8), t) == EncodeStatus::Ok);
    CHECK(compact(d, t, c) == CompactStatus::Ok);
    t.set_bits(36, 35, 1);
    CHECK(compact(d, t, c) == CompactStatus::Refused);
  }
  // Gen12 and later three sources with an immediate.
  for (Generation g : {Generation::Gen12, Generation::Xe2}) {
    Instruction t = mad(g, simd(g));
    t.src[0] = immediate(Type::HF, 0x3C00);
    t.dst.type = t.src[1].type = t.src[2].type = Type::HF;
    DeviceTraits d = default_device_traits(g);
    Word128 n;
    if (encode(d, t, n) == EncodeStatus::Ok) CHECK(compact(d, n, c) == CompactStatus::Refused);
  }
  // G45 and Gen5: JMPI and other writes of ip stay native, immediates are refused.
  for (Generation g : {Generation::G45, Generation::Gen5}) {
    const DeviceTraits d = default_device_traits(g);
    Instruction j;
    j.op = Mnemonic::Jmpi;
    j.exec_size = 1;
    j.jip = 32;
    Word128 n;
    if (encode(d, j, n) == EncodeStatus::Ok) CHECK(compact(d, n, c) == CompactStatus::Refused);
    Instruction add_ip = two(Mnemonic::Add, arf_reg(arf::kIp, 0, Type::UD), arf_reg(arf::kIp, 0, Type::UD, Region{4, 4, 1}),
                             grf(2, 0, Type::UD, Region{0, 1, 0}), 1);
    add_ip.dst.hstride = 1;
    add_ip.no_mask = true;
    if (encode(d, add_ip, n) == EncodeStatus::Ok) CHECK(compact(d, n, c) == CompactStatus::Refused);
  }
  // A 64-bit immediate.
  {
    DeviceTraits d = default_device_traits(Generation::Gen9);
    d.float64 = true;
    Word128 n;
    if (encode(d, mov(grf_dst(10, 0, Type::DF), immediate(Type::DF, 0), 4), n) == EncodeStatus::Ok) CHECK(compact(d, n, c) == CompactStatus::Refused);
  }
  CHECK(compact_status_name(CompactStatus::NotExact)[0] != '?' && expand_status_name(ExpandStatus::BadIndex)[0] != '?');
}

// --- Random words -----------------------------------------------------------------------------------------------------------------------

uint64_t g_seed = 0x243F6A8885A308D3ull;
uint64_t next_random() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return g_seed;
}

// Whatever expands compacts again to a word that expands to the same native bits (or is a refused kind).
void check_consistent(const DeviceTraits& d, uint64_t word, uint32_t& expanded) {
  Word128 n;
  if (expand(d, word, n) != ExpandStatus::Ok) return;
  ++expanded;
  uint64_t again;
  const CompactStatus s = compact(d, n, again);
  if (!(s == CompactStatus::Ok || s == CompactStatus::Refused)) printf("  %s %016llx: %s\n", generation_info(d.generation).name, (unsigned long long)word, compact_status_name(s));
  CHECK(s == CompactStatus::Ok || s == CompactStatus::Refused);
  if (s != CompactStatus::Ok) return;
  Word128 n2;
  CHECK(expand(d, again, n2) == ExpandStatus::Ok && n2 == n);
}

void test_random() {
  for (Generation g : kCompacting) {
    DeviceTraits d = default_device_traits(g);
    uint32_t expanded = 0;
    for (uint32_t i = 0; i < 20000; ++i) check_consistent(d, next_random() | (uint64_t(1) << 29), expanded);
    CHECK(expanded > 1000);
    // Bit flips of a real compacted instruction.
    uint64_t c;
    if (compact_instruction(d, mov(grf_dst(10, 0, Type::UD), grf(11, 0, Type::UD), simd(g)), c) == CompactStatus::Ok) {
      for (uint32_t b = 0; b < 64; ++b) check_consistent(d, c ^ (uint64_t(1) << b), expanded);
    }
    if (g == Generation::Gen8) {
      d.cherryview_three_source_compaction = true;   // Cherryview's longer three-source keys
      for (uint32_t i = 0; i < 2000; ++i) check_consistent(d, next_random() | (uint64_t(1) << 29), expanded);
      uint64_t t;
      CHECK(compact_instruction(d, mad(Generation::Gen8, 8), t) == CompactStatus::Ok);
    }
  }
}

// --- Whole kernels ----------------------------------------------------------------------------------------------------------------------

Instruction br(Mnemonic op, bool predicated = false) {
  Instruction i;
  i.op = op;
  i.exec_size = 8;
  if (predicated) i.pred_control = enums::kPredicateNormal;
  return i;
}
Instruction filler(Generation g, uint16_t r) {
  return mov(grf_dst(r, 0, Type::UD), grf(static_cast<uint16_t>(r + 1), 0, Type::UD), 8 * (g >= Generation::Xe2 ? 2 : 1));
}

// The instruction at a byte offset of the output, expanded and decoded.
bool instruction_at(const DeviceTraits& d, const CompactedProgram& p, uint32_t offset, Instruction& out) {
  const uint32_t q = offset / kCompactedBytes;
  if ((offset % kCompactedBytes) != 0 || q >= p.qwords.count()) return false;
  Word128 w;
  w.qw[0] = p.qwords[q];
  if (w.compacted()) {
    if (expand(d, p.qwords[q], w) != ExpandStatus::Ok) return false;
  } else {
    if (q + 1 >= p.qwords.count()) return false;
    w.qw[1] = p.qwords[q + 1];
  }
  return decode(d, w, out) == DecodeStatus::Ok;
}

void check_program(const DeviceTraits& d, ArrayView<const Instruction> linked, const CompactedProgram& p, bool expect_compaction) {
  const uint32_t n = static_cast<uint32_t>(linked.size());
  CHECK(p.bytes() % kNativeBytes == 0 && p.offsets.count() == n);
  uint32_t compacted = 0;
  // End of the program: after the last instruction.
  const uint32_t end = n ? p.offsets[n - 1] + (p.compacted[n - 1] ? kCompactedBytes : kNativeBytes) : 0;
  for (uint32_t i = 0; i < n; ++i) {
    compacted += p.compacted[i];
    Instruction got;
    CHECK(instruction_at(d, p, p.offsets[i], got));
    CHECK(got.op == linked[i].op);
    if (d.generation == Generation::G45 && !p.compacted[i]) CHECK(p.offsets[i] % kNativeBytes == 0);
    auto where = [&](int32_t bytes) -> int64_t {
      const int64_t t = int64_t(i) + bytes / 16;
      return t == int64_t(n) ? int64_t(end) : int64_t(p.offsets[static_cast<uint32_t>(t)]);
    };
    if (linked[i].jip != 0) CHECK(int64_t(got.jip) == where(linked[i].jip) - int64_t(p.offsets[i]));
    if (linked[i].uip != 0) CHECK(int64_t(got.uip) == where(linked[i].uip) - int64_t(p.offsets[i]));
  }
  if (expect_compaction) CHECK(compacted > n / 2);
  // Padding: G45 NENOPs plus a final NOP, accounted for.
  const uint32_t native = n - compacted;
  CHECK(p.bytes() == compacted * kCompactedBytes + native * kNativeBytes + p.padding_instructions * kCompactedBytes);
}

void test_programs(drivertest::DmaArena& arena) {
  for (Generation g : kCompacting) {
    const DeviceTraits d = default_device_traits(g);
    // if (f0) { a; b } else { c } ; do { d; if (f0) break; e } while (f0); end
    List<Instruction> code(arena);
    const Instruction seq[] = {filler(g, 10), br(Mnemonic::If, true), filler(g, 12), filler(g, 14), br(Mnemonic::Else), filler(g, 16),
                               br(Mnemonic::Endif), br(Mnemonic::Do), filler(g, 18), br(Mnemonic::If, true), br(Mnemonic::Break),
                               br(Mnemonic::Endif), filler(g, 20), br(Mnemonic::While, true), filler(g, 22), filler(g, 24), filler(g, 26)};
    for (const Instruction& i : seq) CHECK(code.push_back(i));
    List<Instruction> linked(arena);
    List<uint32_t> index(arena);
    const FlowStatus fs = link_control_flow(d, code.view(), arena, linked, index);
    CHECK(fs == FlowStatus::Ok);
    if (fs != FlowStatus::Ok) continue;
    CompactedProgram p(arena);
    const CompactProgramStatus s = compact_program(d, linked.view(), p);
    CHECK(s == CompactProgramStatus::Ok);
    if (s != CompactProgramStatus::Ok) {
      printf("  %s: %s at %u\n", generation_info(g).name, compact_program_status_name(s), p.failed_index);
      continue;
    }
    check_program(d, linked.view(), p, g >= Generation::Gen7);
    // Compaction off: every instruction native, offsets 16 apart.
    CompactedProgram off(arena);
    CompactProgramOptions o;
    o.compact = false;
    CHECK(compact_program(d, linked.view(), off, o) == CompactProgramStatus::Ok);
    CHECK(off.bytes() == 16 * linked.count() && off.padding_instructions == 0);
    for (uint32_t i = 0; i < linked.count(); ++i) CHECK(off.offsets[i] == 16 * i && !off.compacted[i]);
    check_program(d, linked.view(), off, false);
  }
  // An odd number of compacted instructions is padded with a compacted NOP.
  {
    const DeviceTraits d = default_device_traits(Generation::Gen9);
    const Instruction one[] = {filler(Generation::Gen9, 10)};
    CompactedProgram p(arena);
    CHECK(compact_program(d, ArrayView<const Instruction>(one), p) == CompactProgramStatus::Ok);
    CHECK(p.bytes() == 16 && p.padding_instructions == 1 && p.compacted[0] == 1);
    CHECK(p.qwords[1] == (opcode_of(Generation::Gen9, Mnemonic::Nop).value() | (uint64_t(1) << 29)));
  }
  // G45: a native instruction after one compacted one starts on a 16-byte boundary behind a NENOP.
  {
    const DeviceTraits d = default_device_traits(Generation::G45);
    Instruction j;
    j.op = Mnemonic::Jmpi;
    j.exec_size = 1;
    j.jip = 32;   // to the third instruction
    j.src[0] = grf(2, 0, Type::D, Region{0, 1, 0});
    j.src[0].file = RegFile::Immediate;
    const Instruction prog[] = {filler(Generation::G45, 10), filler(Generation::G45, 12), filler(Generation::G45, 14)};
    CompactedProgram p(arena);
    CHECK(compact_program(d, ArrayView<const Instruction>(prog), p) == CompactProgramStatus::Ok);
    check_program(d, ArrayView<const Instruction>(prog), p, true);
    const Instruction mixed[] = {filler(Generation::G45, 10), two(Mnemonic::Add, grf_dst(3, 0, Type::D), grf(4, 0, Type::D), immediate(Type::D, 9)),
                                 filler(Generation::G45, 14)};
    CompactedProgram q(arena);
    CHECK(compact_program(d, ArrayView<const Instruction>(mixed), q) == CompactProgramStatus::Ok);
    CHECK(q.compacted[0] == 1 && q.compacted[1] == 0 && q.offsets[1] == 16 && q.padding_instructions >= 1);
    CHECK(q.qwords[1] == (uint64_t(125) | (uint64_t(1) << 29)));   // the NENOP
    check_program(d, ArrayView<const Instruction>(mixed), q, false);
  }
  // Gen5 single program flow (ip arithmetic): nothing is compacted.
  {
    const DeviceTraits d = default_device_traits(Generation::Gen5);
    List<Instruction> code(arena);
    const Instruction seq[] = {filler(Generation::Gen5, 10), br(Mnemonic::If, true), filler(Generation::Gen5, 12), br(Mnemonic::Endif),
                               filler(Generation::Gen5, 14)};
    for (const Instruction& i : seq) CHECK(code.push_back(i));
    List<Instruction> linked(arena);
    List<uint32_t> index(arena);
    FlowOptions fo;
    fo.single_program_flow = true;
    CHECK(link_control_flow(d, code.view(), arena, linked, index, fo) == FlowStatus::Ok);
    CompactedProgram p(arena);
    CHECK(compact_program(d, linked.view(), p) == CompactProgramStatus::Ok);
    for (uint32_t i = 0; i < linked.count(); ++i) CHECK(!p.compacted[i]);
  }
  // Offsets that do not point at an instruction.
  {
    const DeviceTraits d = default_device_traits(Generation::Gen9);
    Instruction bad[] = {br(Mnemonic::Endif), filler(Generation::Gen9, 10)};
    bad[0].jip = 8;
    CompactedProgram p(arena);
    CHECK(compact_program(d, ArrayView<const Instruction>(bad), p) == CompactProgramStatus::BadBranchTarget && p.failed_index == 0);
    bad[0].jip = 48;   // past the end
    CHECK(compact_program(d, ArrayView<const Instruction>(bad), p) == CompactProgramStatus::BadBranchTarget);
    bad[0].jip = 32;   // the end itself
    CHECK(compact_program(d, ArrayView<const Instruction>(bad), p) == CompactProgramStatus::Ok);
    Instruction broken[] = {mov(grf_dst(10, 0, Type::UD), grf(11, 0, Type::UD), 3)};   // execution size 3 does not encode
    CHECK(compact_program(d, ArrayView<const Instruction>(broken), p) == CompactProgramStatus::EncodeFailed);
  }
}

// Nested IF/ELSE of every small shape, with bodies that mix MOVs, which compact, and ADDs with an immediate, which stay native on G45
// and Gen5 and compact or not by the tables later. On G45, where branches
// count 16-byte units, making one branch's targets native moves the instructions another branch of the same round has already been
// measured against; such a branch must be measured again in the next round, not refused as too far.
void test_program_layouts(drivertest::DmaArena& arena) {
  for (Generation g : kCompacting) {
    const DeviceTraits d = default_device_traits(g);
    uint32_t failures = 0;
    for (uint32_t shape = 0; shape < 256 && failures < 3; ++shape) {
      const uint32_t len[4] = {shape & 3u, (shape >> 2) & 3u, (shape >> 4) & 3u, (shape >> 6) & 3u};
      List<Instruction> code(arena);
      uint16_t r = 10;
      auto body = [&](uint32_t count) {
        for (uint32_t k = 0; k < count; ++k, r = static_cast<uint16_t>(r + 2)) {
          const bool native = ((k + r) & 1u) != 0;
          CHECK(code.push_back(native ? two(Mnemonic::Add, grf_dst(r, 0, Type::D), grf(static_cast<uint16_t>(r + 1), 0, Type::D),
                                            immediate(Type::D, 9))
                                      : filler(g, r)));
        }
      };
      // a; if { b; if { c } else { d } } else { c } ; d
      body(len[0]);
      CHECK(code.push_back(br(Mnemonic::If, true)));
      body(len[1]);
      CHECK(code.push_back(br(Mnemonic::If, true)));
      body(len[2]);
      CHECK(code.push_back(br(Mnemonic::Else)));
      body(len[3]);
      CHECK(code.push_back(br(Mnemonic::Endif)));
      CHECK(code.push_back(br(Mnemonic::Else)));
      body(len[2]);
      CHECK(code.push_back(br(Mnemonic::Endif)));
      body(len[3]);
      List<Instruction> linked(arena);
      List<uint32_t> index(arena);
      if (link_control_flow(d, code.view(), arena, linked, index) != FlowStatus::Ok) {
        CHECK(false);
        ++failures;
        continue;
      }
      CompactedProgram p(arena);
      const CompactProgramStatus s = compact_program(d, linked.view(), p);
      if (s != CompactProgramStatus::Ok) {
        printf("  %s shape %u: %s at %u\n", generation_info(g).name, shape, compact_program_status_name(s), p.failed_index);
        CHECK(false);
        ++failures;
        continue;
      }
      check_program(d, linked.view(), p, false);
    }
  }
}

}  // namespace

int main() {
  drivertest::DmaArena arena;
  test_hand_expansion();
  test_round_trips();
  test_immediates();
  test_canonical();
  test_refusals();
  test_random();
  test_programs(arena);
  test_program_layouts(arena);
  if (g_failed) {
    printf("IntelEuCompactionTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuCompactionTest: all passed\n");
  return 0;
}
