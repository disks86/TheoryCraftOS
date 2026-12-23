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

// The QPU encoder, decoder and validator of V3D 4.2 and 7.1 (docs/Hardware/Broadcom/VideoCoreVIandVII.Qpu.md). Golden words are worked by
// hand from the instruction-word tables (the working is beside each); every opcode/selector pair of both tables is decoded and encoded back;
// every restriction of the validator has a program that breaks it; random words and bit flips of valid words never decode to something that
// does not encode back.
#include <stdio.h>
#include <stdint.h>
#include <iterator>
#include <random>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dQpu.hpp"

using namespace hardware::vc6_v3d::qpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t enc(Version v, const Instruction& i) {
  uint64_t w = 0;
  const EncodeError e = encode(v, i, &w);
  if (e != EncodeError::None) printf("  encode: %s\n", encode_error_name(e));
  return e == EncodeError::None ? w : 0;
}

Instruction nop() { return Instruction{}; }

void test_golden() {
  // 4.2 nop: mul nop = opcode 15, mul_b 4, mul_a 0; add nop = 187 with muxes 0; both destinations nop (6, magic).
  // 15 << 58 | mm << 45 | ma << 44 | 6 << 38 | 6 << 32 | 187 << 24 | 4 << 21 = 0x3c003186bb800000
  CHECK(enc(Version::V42, nop()) == 0x3c003186bb800000ull);
  // with thrsw: signal 1 << 53
  Instruction t = nop();
  t.sig = kSigThrsw;
  CHECK(enc(Version::V42, t) == 0x3c203186bb800000ull);
  // 7.1 nop: mul nop = opcode 14 with raddr_d 63; add nop = 187 with raddr_b 0. 14 << 58 | 0x3186 << 32 | 187 << 24 | 63 << 12
  CHECK(enc(Version::V71, nop()) == 0x38003186bb03f000ull);
  // 4.2 fadd rf3, rf1, rf2: op 0 + (pack 0 << 4 | A none 1 << 2 | B none 1) = 5, add_a mux A (6), add_b mux B (7), raddr_a 1, raddr_b 2,
  // waddr_a 3 not magic; mul nop. = 0x3c0021830583e042
  Instruction f = nop();
  f.add.op = AddOp::Fadd;
  f.add.waddr = 3;
  f.add.magic = false;
  f.add.a = Mux::A;
  f.add.b = Mux::B;
  f.raddr[0] = 1;
  f.raddr[1] = 2;
  CHECK(enc(Version::V42, f) == 0x3c0021830583e042ull);
  Instruction back;
  CHECK(decode(Version::V42, 0x3c0021830583e042ull, &back));
  CHECK(back.add.op == AddOp::Fadd && back.add.waddr == 3 && !back.add.magic && back.add.a == Mux::A && back.add.b == Mux::B);
  CHECK(back.raddr[0] == 1 && back.raddr[1] == 2 && back.mul.op == MulOp::Nop);
  // 7.1 fadd rf3, rf1, 1.0 (small immediate 40 in raddr_b, signal 15 small_imm_b): 14 << 58 | 15 << 53 | mm | 6 << 38 | 3 << 32 | 5 << 24 |
  // 63 << 12 | 1 << 6 | 40 = 0x39e021830503f068
  Instruction g = nop();
  g.add.op = AddOp::Fadd;
  g.add.waddr = 3;
  g.add.magic = false;
  g.raddr[0] = 1;
  g.raddr[1] = 40;
  g.sig = kSigSmallImmB;
  CHECK(enc(Version::V71, g) == 0x39e021830503f068ull);
  // Branch: offset 0x12345678, cond a0 (2), bdi relative (1), ub with bdu relative: 2 << 56 | (off >> 3 & 0x1fffff) << 35 | 2 << 32 |
  // (off >> 24) << 24 | 1 << 15 | 1 << 14 | 1 << 12 = 0x0234567a1200d000
  Instruction b;
  b.branch = true;
  b.bcond = BranchCond::A0;
  b.bdi = BranchDest::Relative;
  b.ub = true;
  b.bdu = BranchDest::Relative;
  b.offset = 0x12345678;
  for (const Version v : {Version::V42, Version::V71}) {
    CHECK(enc(v, b) == 0x0234567a1200d000ull);
    Instruction d;
    CHECK(decode(v, 0x0234567a1200d000ull, &d));
    CHECK(d.branch && d.bcond == BranchCond::A0 && d.offset == 0x12345678 && d.ub && d.bdu == BranchDest::Relative && d.bdi == BranchDest::Relative);
  }
  // refusals of the branch
  Instruction bad = b;
  bad.offset = 4;
  uint64_t w = 0;
  CHECK(encode(Version::V42, bad, &w) == EncodeError::BadBranch);
  bad = b;
  bad.bcond = static_cast<BranchCond>(1);
  CHECK(encode(Version::V42, bad, &w) == EncodeError::BadBranch);
  bad = b;
  bad.msfign = static_cast<MsfIgn>(3);
  CHECK(encode(Version::V71, bad, &w) == EncodeError::BadBranch);
  // decoding refuses cond 1 and msfign 3
  CHECK(!decode(Version::V42, (0x0234567a1200d000ull & ~(7ull << 32)) | 1ull << 32, &back));
  CHECK(!decode(Version::V42, 0x0234567a1200d000ull | 3ull << 21, &back));
  // mul opcode 0 that is not a branch is no instruction
  CHECK(!decode(Version::V42, 0x0000000000000000ull, &back));
}

void test_cond_field() {
  uint8_t f = 0;
  CHECK(pack_cond(Cond::None, Cond::None, PushFlag::None, PushFlag::None, UpdateFlag::None, UpdateFlag::None, &f) && f == 0);
  CHECK(pack_cond(Cond::None, Cond::None, PushFlag::C, PushFlag::None, UpdateFlag::None, UpdateFlag::None, &f) && f == 3);        // apf
  CHECK(pack_cond(Cond::None, Cond::None, PushFlag::None, PushFlag::None, UpdateFlag::Norc, UpdateFlag::None, &f) && f == 15);   // auf 12 + 3
  CHECK(pack_cond(Cond::None, Cond::None, PushFlag::None, PushFlag::N, UpdateFlag::None, UpdateFlag::None, &f) && f == 18);      // 16 | mpf
  CHECK(pack_cond(Cond::None, Cond::None, PushFlag::None, PushFlag::None, UpdateFlag::None, UpdateFlag::Andz, &f) && f == 20);   // 16 | 1 + 3
  CHECK(pack_cond(Cond::Ifnb, Cond::None, PushFlag::None, PushFlag::Z, UpdateFlag::None, UpdateFlag::None, &f) && f == (32 | 3 << 2 | 1));
  CHECK(pack_cond(Cond::None, Cond::Ifb, PushFlag::N, PushFlag::None, UpdateFlag::None, UpdateFlag::None, &f) && f == (48 | 1 << 2 | 2));
  CHECK(pack_cond(Cond::Ifa, Cond::Ifna, PushFlag::None, PushFlag::None, UpdateFlag::None, UpdateFlag::None, &f) && f == (64 | 2 << 4 | 0));
  CHECK(pack_cond(Cond::None, Cond::Ifb, PushFlag::None, PushFlag::None, UpdateFlag::Andn, UpdateFlag::None, &f) && f == (64 | 1 << 4 | 8));
  // not encodable together
  CHECK(!pack_cond(Cond::Ifa, Cond::None, PushFlag::None, PushFlag::None, UpdateFlag::Andz, UpdateFlag::None, &f));
  CHECK(!pack_cond(Cond::None, Cond::None, PushFlag::Z, PushFlag::Z, UpdateFlag::None, UpdateFlag::None, &f));
  CHECK(!pack_cond(Cond::Ifa, Cond::Ifa, PushFlag::Z, PushFlag::None, UpdateFlag::None, UpdateFlag::None, &f));
  // every field value but 16 unpacks, and packs back to itself
  for (uint32_t v = 0; v < 128; ++v) {
    Cond ac, mc;
    PushFlag apf, mpf;
    UpdateFlag auf, muf;
    const bool ok = unpack_cond(static_cast<uint8_t>(v), &ac, &mc, &apf, &mpf, &auf, &muf);
    CHECK(ok == (v != 16));
    if (!ok) continue;
    uint8_t again = 0xFF;
    CHECK(pack_cond(ac, mc, apf, mpf, auf, muf, &again));
    // the forms "ac only" (32 | cc << 2) and "mc only" (48 | cc << 2) are their own field values
    CHECK(again == v);
    if (again != v) printf("  cond %u -> %u\n", v, again);
  }
}

void test_signals() {
  for (const Version v : {Version::V42, Version::V71}) {
    const uint32_t* table = v == Version::V42 ? kSignals42 : kSignals71;
    for (uint32_t s = 0; s < 32; ++s) {
      // an add nop and mul nop with the signal; signals with an address write rf 5
      Instruction i = nop();
      const uint32_t sigs = table[s];
      if (sigs == kSigReserved) continue;
      i.sig = sigs;
      if (sig_writes_address(sigs)) i.sig_addr = 5;
      // small immediates on 7.1 need an op on their ALU
      if (sigs & (kSigSmallImmA | kSigSmallImmB)) {
        i.add.op = AddOp::Add;
        i.add.waddr = 7;
        i.add.magic = false;
        i.add.a = Mux::A;
        i.add.b = Mux::B;
      }
      if (sigs & (kSigSmallImmC | kSigSmallImmD)) {
        i.mul.op = MulOp::Add;
        i.mul.waddr = 7;
        i.mul.magic = false;
      }
      uint64_t w = 0;
      const EncodeError e = encode(v, i, &w);
      CHECK(e == EncodeError::None);
      CHECK((w >> 53 & 31) == s);
    }
    // reserved values do not decode
    for (uint32_t s = 0; s < 32; ++s) {
      if (table[s] != kSigReserved) continue;
      const uint64_t w = (v == Version::V42 ? 0x3c003186bb800000ull : 0x38003186bb03f000ull) | uint64_t(s) << 53;
      Instruction d;
      CHECK(!decode(v, w, &d));
    }
  }
  // flags with an address-writing signal are refused
  Instruction i = nop();
  i.sig = kSigLdunifrf;
  i.sig_addr = 4;
  i.apf = PushFlag::Z;
  uint64_t w;
  CHECK(encode(Version::V42, i, &w) == EncodeError::BadFlags);
  // a combination no value has
  i = nop();
  i.sig = kSigLdtmu | kSigLdvary;
  CHECK(encode(Version::V42, i, &w) == EncodeError::BadSignal);
  // 7.1 two small immediates, and one on an ALU with no op
  i = nop();
  i.sig = kSigSmallImmA | kSigSmallImmB;
  CHECK(encode(Version::V71, i, &w) == EncodeError::BadSignal || encode(Version::V71, i, &w) == EncodeError::BadImmediate);
  i = nop();
  i.sig = kSigSmallImmC;
  CHECK(encode(Version::V71, i, &w) == EncodeError::BadImmediate);
  i.mul.op = MulOp::Add;
  i.mul.waddr = 1;
  i.mul.magic = false;
  i.raddr[2] = 48;   // beyond the 48 immediates
  CHECK(encode(Version::V71, i, &w) == EncodeError::BadImmediate);
  i.raddr[2] = 47;
  CHECK(encode(Version::V71, i, &w) == EncodeError::None);
  uint8_t index = 0;
  CHECK(small_immediate_index(0x3f800000u, &index) && index == 40);
  CHECK(small_immediate_index(0xfffffff0u, &index) && index == 16);
  CHECK(!small_immediate_index(0x3f800001u, &index));
}

// Every opcode/selector pair: what decodes must encode back to the same word (the fields the op does not use aside, which the sweep keeps 0),
// and every op of the version's table is reached.
void test_sweep(Version v) {
  const uint64_t mul_nop = v == Version::V42 ? (15ull << 58 | 4ull << 21) : (14ull << 58 | 63ull << 12);
  const uint64_t add_nop = 187ull << 24;
  std::vector<bool> add_seen(static_cast<size_t>(AddOp::Count)), mul_seen(static_cast<size_t>(MulOp::Count));
  uint32_t decoded = 0;
  for (uint32_t op = 0; op < 256; ++op) {
    for (uint32_t sel = 0; sel < (v == Version::V42 ? 64u : 64u); ++sel) {
      for (uint32_t ma = 0; ma < 2; ++ma) {
        // the add destination: rf 3, or with ma the nop address (a magic address both versions have)
        uint64_t w = mul_nop | 1ull << 45 | 6ull << 38 | uint64_t(ma) << 44 | (ma ? 6ull : 3ull) << 32 | uint64_t(op) << 24;
        if (v == Version::V42) w |= uint64_t(sel >> 3) << 15 | uint64_t(sel & 7) << 12 | 1ull << 6 | 2ull;
        else w |= uint64_t(sel) | 1ull << 6;
        Instruction d;
        if (!decode(v, w, &d)) continue;
        ++decoded;
        add_seen[static_cast<size_t>(d.add.op)] = true;
        uint64_t again = 0;
        const EncodeError e = encode(v, d, &again);
        if (e != EncodeError::None) {
          printf("  add %u sel %u ma %u (%s): %s\n", op, sel, ma, kAddOpNames[static_cast<size_t>(d.add.op)], encode_error_name(e));
          ++g_failed;
          continue;
        }
        Instruction d2;
        CHECK(decode(v, again, &d2) && equivalent(v, d, d2));
      }
    }
  }
  for (uint32_t op = 1; op < 64; ++op) {
    for (uint32_t sel = 0; sel < 64; ++sel) {
      uint64_t w = add_nop | 1ull << 44 | 6ull << 32 | 3ull << 38 | uint64_t(op) << 58;   // the mul result to rf 3
      if (v == Version::V42) w |= uint64_t(sel >> 3) << 21 | uint64_t(sel & 7) << 18 | 1ull << 6 | 2ull;
      else w |= uint64_t(sel) << 12 | 1ull << 18;
      Instruction d;
      if (!decode(v, w, &d)) continue;
      mul_seen[static_cast<size_t>(d.mul.op)] = true;
      uint64_t again = 0;
      const EncodeError e = encode(v, d, &again);
      if (e != EncodeError::None) {
        printf("  mul %u sel %u (%s): %s\n", op, sel, kMulOpNames[static_cast<size_t>(d.mul.op)], encode_error_name(e));
        ++g_failed;
        continue;
      }
      Instruction d2;
      CHECK(decode(v, again, &d2) && equivalent(v, d, d2));
    }
  }
  // every op the version's table lists is reached, except the ones whose slot another op takes (4.2: vdwwt under iid, vpmsetup at mux A 0
  // under flnafirst but reached elsewhere), umul24_rtop0 (shares opcode 3), and the stvpm ops (selected by waddr, which the sweep keeps at 3).
  const std::vector<OpcodeRow> rows = v == Version::V42 ? std::vector<OpcodeRow>(std::begin(kAdd42), std::end(kAdd42))
                                                        : std::vector<OpcodeRow>(std::begin(kAdd71), std::end(kAdd71));
  for (const OpcodeRow& r : rows) {
    const AddOp op = static_cast<AddOp>(r.op);
    if (op == AddOp::Vdwwt || op == AddOp::Stvpmv || op == AddOp::Stvpmd || op == AddOp::Stvpmp) continue;
    if (!add_seen[r.op]) {
      printf("  %s add op %s never decoded\n", v == Version::V42 ? "4.2" : "7.1", kAddOpNames[r.op]);
      ++g_failed;
    }
  }
  const std::vector<OpcodeRow> mrows = v == Version::V42 ? std::vector<OpcodeRow>(std::begin(kMul42), std::end(kMul42))
                                                         : std::vector<OpcodeRow>(std::begin(kMul71), std::end(kMul71));
  for (const OpcodeRow& r : mrows) {
    if (static_cast<MulOp>(r.op) == MulOp::Umul24Rtop0) continue;
    if (!mul_seen[r.op]) {
      printf("  %s mul op %s never decoded\n", v == Version::V42 ? "4.2" : "7.1", kMulOpNames[r.op]);
      ++g_failed;
    }
  }
  CHECK(decoded > 300);
}

void test_modifiers() {
  uint64_t w = 0;
  // fmul with pack H, A unpack L, B unpack abs: opcode (2 + 1) << 4 | 2 << 2 | 0 = 56
  Instruction m = nop();
  m.mul.op = MulOp::Fmul;
  m.mul.waddr = 9;
  m.mul.magic = false;
  m.mul.a = Mux::A;
  m.mul.b = Mux::B;
  m.mul.pack = Pack::H;
  m.mul.a_unpack = Unpack::L;
  m.mul.b_unpack = Unpack::Abs;
  m.raddr[0] = 3;
  m.raddr[1] = 4;
  CHECK(encode(Version::V42, m, &w) == EncodeError::None && (w >> 58) == 56);
  // 4.2 fround with the A unpack L: the alias opcode 249 (245 with bits 3:2 = 2), output pack L in mux B (0 + 1)
  Instruction r = nop();
  r.add.op = AddOp::Fround;
  r.add.waddr = 5;
  r.add.magic = false;
  r.add.a = Mux::A;
  r.add.a_unpack = Unpack::L;
  r.add.pack = Pack::L;
  r.raddr[0] = 7;
  CHECK(encode(Version::V42, r, &w) == EncodeError::None && (w >> 24 & 255) == 249 && (w >> 15 & 7) == 1);
  Instruction d;
  CHECK(decode(Version::V42, w, &d) && d.add.op == AddOp::Fround && d.add.a_unpack == Unpack::L && d.add.pack == Pack::L);
  // abs cannot be encoded for the 4.2 one-operand float ops (it would be vfmax)
  r.add.a_unpack = Unpack::Abs;
  CHECK(encode(Version::V42, r, &w) == EncodeError::BadModifier);
  // 7.1 fround: selector = base 0 + abs 0 * 4 + pack L = 1
  r.add.a_unpack = Unpack::Abs;
  CHECK(encode(Version::V71, r, &w) == EncodeError::None && (w >> 24 & 255) == 245 && (w & 63) == 1);
  // 7.1 add fmov with unpack sat (4) and pack L: selector 4 << 2 | 1 = 17 (row 16-18)
  Instruction f = nop();
  f.add.op = AddOp::Fmov;
  f.add.waddr = 5;
  f.add.magic = false;
  f.add.a_unpack = Unpack::Sat;
  f.add.pack = Pack::L;
  CHECK(encode(Version::V71, f, &w) == EncodeError::None && (w >> 24 & 255) == 249 && (w & 63) == 17);
  CHECK(decode(Version::V71, w, &d) && d.add.op == AddOp::Fmov && d.add.a_unpack == Unpack::Sat && d.add.pack == Pack::L);
  // 4.2 has no fmov on the add ALU
  CHECK(encode(Version::V42, f, &w) == EncodeError::BadOp);
  // 4.2 mul fmov with pack H: opcode 15, mux B = unpack none (1)
  Instruction mf = nop();
  mf.mul.op = MulOp::Fmov;
  mf.mul.waddr = 2;
  mf.mul.magic = false;
  mf.mul.a = Mux::A;
  mf.mul.pack = Pack::H;
  CHECK(encode(Version::V42, mf, &w) == EncodeError::None && (w >> 58) == 15 && (w >> 21 & 7) == 1);
  CHECK(decode(Version::V42, w, &d) && d.mul.op == MulOp::Fmov && d.mul.pack == Pack::H && d.mul.a_unpack == Unpack::None);
  // with pack L: opcode 14, mux B = 4 | 1
  mf.mul.pack = Pack::L;
  CHECK(encode(Version::V42, mf, &w) == EncodeError::None && (w >> 58) == 14 && (w >> 21 & 7) == 5);
  // fmax / fmin by operand order: fmax of A and B is encoded with the operands swapped so that A's key is the larger
  Instruction x = nop();
  x.add.op = AddOp::Fmax;
  x.add.waddr = 1;
  x.add.magic = false;
  x.add.a = Mux::A;
  x.add.b = Mux::B;
  x.raddr[0] = 2;
  x.raddr[1] = 3;
  CHECK(encode(Version::V42, x, &w) == EncodeError::None);
  CHECK(decode(Version::V42, w, &d) && d.add.op == AddOp::Fmax && d.add.a == Mux::B && d.add.b == Mux::A);
  x.add.op = AddOp::Fmin;
  CHECK(encode(Version::V42, x, &w) == EncodeError::None && decode(Version::V42, w, &d) && d.add.op == AddOp::Fmin && d.add.a == Mux::A);
  // faddnf of the same operand twice cannot be encoded
  x.add.op = AddOp::Faddnf;
  x.add.b = Mux::A;
  CHECK(encode(Version::V42, x, &w) == EncodeError::BadModifier);
  // 7.1 keys include the small-immediate bit: fmax(rf2, imm 1.0)
  Instruction y = nop();
  y.add.op = AddOp::Fmax;
  y.add.waddr = 1;
  y.add.magic = false;
  y.raddr[0] = 2;
  y.raddr[1] = 40;
  y.sig = kSigSmallImmB;
  CHECK(encode(Version::V71, y, &w) == EncodeError::None);
  CHECK(decode(Version::V71, w, &d) && d.add.op == AddOp::Fmax && (d.sig & kSigSmallImmA) && d.raddr[0] == 40 && d.raddr[1] == 2);
  // ldvpmv_out on 4.2 sets ma; 7.1 lists only the _in variants
  Instruction l = nop();
  l.add.op = AddOp::LdvpmvOut;
  l.add.waddr = 4;
  l.add.magic = false;
  l.add.a = Mux::A;
  CHECK(encode(Version::V42, l, &w) == EncodeError::None && (w >> 44 & 1) == 1);
  CHECK(decode(Version::V42, w, &d) && d.add.op == AddOp::LdvpmvOut);
  CHECK(encode(Version::V71, l, &w) == EncodeError::BadOp);
  // stvpmd: waddr_a 1
  Instruction s = nop();
  s.add.op = AddOp::Stvpmd;
  s.add.a = Mux::A;
  s.add.b = Mux::B;
  CHECK(encode(Version::V42, s, &w) == EncodeError::None && (w >> 32 & 63) == 1 && (w >> 24 & 255) == 248);
  CHECK(encode(Version::V71, s, &w) == EncodeError::None && (w >> 32 & 63) == 1 && (w >> 24 & 255) == 190);
  // umul24_rtop0 has no encoding of its own
  Instruction u = nop();
  u.mul.op = MulOp::Umul24Rtop0;
  CHECK(encode(Version::V42, u, &w) == EncodeError::BadOp);
  // reserved magic destinations
  Instruction mg = nop();
  mg.mul.op = MulOp::Mov;
  mg.mul.waddr = 10;
  CHECK(encode(Version::V42, mg, &w) == EncodeError::BadAddress);
  mg.mul.waddr = kWaddrRecip;
  CHECK(encode(Version::V42, mg, &w) == EncodeError::None);
  CHECK(encode(Version::V71, mg, &w) == EncodeError::BadAddress);   // the 7.1 SFU are ops, 19-24 reserved
  mg.mul.waddr = kWaddrR0;
  CHECK(encode(Version::V71, mg, &w) == EncodeError::BadAddress);
  CHECK(magic_reserved(Version::V42, 55) == false && magic_reserved(Version::V71, 55));
}

std::vector<uint64_t> program(Version v, std::vector<Instruction> body) {
  std::vector<uint64_t> words;
  Instruction t = nop();
  t.sig = kSigThrsw;
  body.push_back(t);
  body.push_back(nop());
  body.push_back(nop());
  for (const Instruction& i : body) words.push_back(enc(v, i));
  return words;
}

ValidateError check(Version v, const std::vector<uint64_t>& p, ProgramStage stage = ProgramStage::Fragment, bool z = false) {
  ValidateOptions o;
  o.stage = stage;
  o.fragment_writes_z = z;
  return validate(v, ArrayView<const uint64_t>(p.data(), p.size()), o).error;
}

Instruction mov_to(uint8_t waddr, bool magic, uint8_t from = 1) {
  Instruction i = nop();
  i.mul.op = MulOp::Mov;
  i.mul.waddr = waddr;
  i.mul.magic = magic;
  i.mul.a = Mux::A;
  i.raddr[0] = from;
  i.raddr[2] = from;
  return i;
}

void test_validator() {
  for (const Version v : {Version::V42, Version::V71}) {
    CHECK(check(v, program(v, {nop(), nop()})) == ValidateError::None);
    // 1: a thrsw in a branch delay slot
    Instruction br;
    br.branch = true;
    Instruction t = nop();
    t.sig = kSigThrsw;
    CHECK(check(v, program(v, {br, nop(), t, nop()})) == ValidateError::BranchDelay);
    // 2: an SFU write in a thrsw delay slot
    Instruction sfu = v == Version::V42 ? mov_to(kWaddrRecip, true) : nop();
    if (v == Version::V71) {
      sfu.add.op = AddOp::Recip;
      sfu.add.waddr = 9;
      sfu.add.magic = false;
      sfu.raddr[0] = 1;
    }
    CHECK(check(v, program(v, {t, sfu, nop()})) == ValidateError::ThrswDelay);
    // ... and ldvary (4.2 both slots; 7.1 the second only)
    Instruction lv = nop();
    lv.sig = kSigLdvary;
    lv.sig_addr = 9;
    // (with the double thrsw at the end, which a program with two switches needs)
    CHECK(check(v, program(v, {t, lv, nop(), nop(), t})) == (v == Version::V42 ? ValidateError::ThrswDelay : ValidateError::None));
    CHECK(check(v, program(v, {t, nop(), lv, nop()})) == ValidateError::ThrswDelay);
    // 3: a register write after the thread end (4.2: any; 7.1: rf2 / rf3)
    std::vector<uint64_t> p = program(v, {nop()});
    p[p.size() - 1] = enc(v, mov_to(9, false));
    CHECK(check(v, p) == (v == Version::V42 ? ValidateError::ThreadEndWrite : ValidateError::None));
    p[p.size() - 1] = enc(v, mov_to(2, false));
    CHECK(check(v, p) == ValidateError::ThreadEndWrite);
    if (v == Version::V71) {
      p = program(v, {nop()});
      Instruction te = mov_to(9, false);
      te.sig = kSigThrsw;
      p[p.size() - 3] = enc(v, te);
      CHECK(check(v, p) == ValidateError::ThreadEndWrite);
    }
    // 4: an SFU, then another SFU (or an r4 read on 4.2) at once
    CHECK(check(v, program(v, {sfu, sfu})) == ValidateError::SfuHazard);
    if (v == Version::V42) {
      Instruction r4 = mov_to(9, false);
      r4.mul.a = Mux::R4;
      CHECK(check(v, program(v, {sfu, r4})) == ValidateError::SfuHazard);
      CHECK(check(v, program(v, {sfu, nop(), r4})) == ValidateError::None);
    } else {
      Instruction rd = mov_to(10, false, 9);
      CHECK(check(v, program(v, {sfu, rd})) == ValidateError::SfuHazard);
      CHECK(check(v, program(v, {sfu, nop(), rd})) == ValidateError::None);
    }
    // 5: ldunif right after ldvary
    Instruction lu = nop();
    lu.sig = kSigLdunif;
    CHECK(check(v, program(v, {lv, lu})) == ValidateError::LdvaryLdunif);
    CHECK(check(v, program(v, {lv, nop(), lu})) == ValidateError::None);
    // 6: a TLB write and a TMU write in one instruction
    Instruction two = mov_to(kWaddrTlb, true);
    two.add.op = AddOp::Or;
    two.add.waddr = kWaddrTmud;
    two.add.magic = true;
    two.add.a = Mux::A;
    two.add.b = Mux::A;
    CHECK(check(v, program(v, {two})) == ValidateError::TooManyUnits);
    // 7: setmsf after the first TLB Z write
    Instruction setmsf = nop();
    setmsf.add.op = AddOp::Setmsf;
    setmsf.add.a = Mux::A;
    setmsf.raddr[0] = 1;
    const Instruction tlb = mov_to(kWaddrTlb, true);
    CHECK(check(v, program(v, {tlb, setmsf}), ProgramStage::Fragment, true) == ValidateError::MsfAfterZ);
    CHECK(check(v, program(v, {tlb, setmsf}), ProgramStage::Fragment, false) == ValidateError::None);
    CHECK(check(v, program(v, {setmsf, tlb}), ProgramStage::Fragment, true) == ValidateError::None);
    // 9: multop, thrsw, umul24
    Instruction mo = nop();
    mo.mul.op = MulOp::Multop;
    mo.mul.a = Mux::A;
    mo.mul.b = Mux::A;
    Instruction um = mov_to(9, false);
    um.mul.op = MulOp::Umul24;
    um.mul.b = Mux::A;
    CHECK(check(v, program(v, {mo, t, nop(), nop(), um, nop(), t, nop(), nop(), t})) != ValidateError::None);
    CHECK(check(v, program(v, {mo, um})) == ValidateError::None);
    // 12: no thread end
    std::vector<uint64_t> none = {enc(v, nop()), enc(v, nop()), enc(v, nop())};
    CHECK(check(v, none) == ValidateError::NoThreadEnd);
    // more than one switch without the double thrsw at the end
    CHECK(check(v, program(v, {t, nop(), nop()})) == ValidateError::NoThreadEnd);
    Instruction tt = t;
    std::vector<uint64_t> dbl = program(v, {t, nop(), nop(), tt});
    CHECK(check(v, dbl) == ValidateError::None);
    // reserved magic
    std::vector<uint64_t> bad = program(v, {nop()});
    bad[0] = (v == Version::V42 ? 0x3c003186bb800000ull : 0x38003186bb03f000ull);
    bad[0] = (bad[0] & ~(63ull << 38)) | 10ull << 38;   // mul nop writing magic 10: still a nop (no result), so fine
    CHECK(check(v, bad) == ValidateError::None);
    // an undecodable word
    bad[0] = 0;
    CHECK(check(v, bad) == ValidateError::Undecodable);
    // 8 (7.1): two small immediates
    if (v == Version::V71) {
      std::vector<uint64_t> si = program(v, {nop()});
      si[0] = 0x39e021830503f068ull | 1ull << 18;
      CHECK(check(v, si) == ValidateError::None);
    }
  }
  // 10: tmuwt last (4.2)
  Instruction tmuwt = nop();
  tmuwt.add.op = AddOp::Tmuwt;
  tmuwt.add.waddr = kWaddrNop;
  std::vector<uint64_t> p = program(Version::V42, {nop()});
  p[p.size() - 1] = enc(Version::V42, tmuwt);
  CHECK(check(Version::V42, p) == ValidateError::TmuwtLast);
  // 11: a vertex shader's VPM writes without vpmwt (4.2)
  Instruction st = nop();
  st.add.op = AddOp::Stvpmv;
  st.add.a = Mux::B;
  st.add.b = Mux::A;
  st.sig = kSigSmallImmB;
  st.raddr[0] = 3;
  st.raddr[1] = 0;
  Instruction wt = nop();
  wt.add.op = AddOp::Vpmwt;
  CHECK(check(Version::V42, program(Version::V42, {st}), ProgramStage::Vertex) == ValidateError::NoVpmwt);
  CHECK(check(Version::V42, program(Version::V42, {st, wt}), ProgramStage::Vertex) == ValidateError::None);
  CHECK(check(Version::V42, program(Version::V42, {st}), ProgramStage::Fragment) == ValidateError::None);
  CHECK(check(Version::V71, program(Version::V71, {st}), ProgramStage::Vertex) == ValidateError::None);
  // too short
  std::vector<uint64_t> tiny = {0x3c203186bb800000ull};
  CHECK(check(Version::V42, tiny) == ValidateError::NoThreadEnd);
}

// Random words and bit flips of valid ones: anything that decodes encodes back to an equivalent instruction.
void test_fuzz() {
  std::mt19937_64 rng(0x5eed);
  for (const Version v : {Version::V42, Version::V71}) {
    uint32_t decodable = 0;
    for (uint32_t k = 0; k < 200000; ++k) {
      uint64_t w = rng();
      if (k & 1) {
        // a valid instruction with one or two bits flipped
        static const uint64_t seeds[] = {0x3c003186bb800000ull, 0x3c0021830583e042ull, 0x38003186bb03f000ull, 0x39e021830503f068ull,
                                         0x0234567a1200d000ull};
        w = seeds[rng() % 5] ^ (1ull << (rng() % 64));
        if (k & 2) w ^= 1ull << (rng() % 64);
      }
      Instruction d;
      if (!decode(v, w, &d)) continue;
      ++decodable;
      uint64_t again = 0;
      const EncodeError e = encode(v, d, &again);
      CHECK(e == EncodeError::None);
      if (e != EncodeError::None) {
        printf("  %016llx: %s\n", (unsigned long long)w, encode_error_name(e));
        continue;
      }
      Instruction d2;
      CHECK(decode(v, again, &d2) && equivalent(v, d, d2));
    }
    CHECK(decodable > 1000);
  }
}

}  // namespace

int main() {
  test_golden();
  test_cond_field();
  test_signals();
  test_sweep(Version::V42);
  test_sweep(Version::V71);
  test_modifiers();
  test_validator();
  test_fuzz();
  if (g_failed != 0) {
    printf("Vc6V3dQpuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc6V3dQpuTest: all passed\n");
  return 0;
}
