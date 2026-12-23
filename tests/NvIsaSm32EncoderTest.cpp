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

// Host test of the SM 3.2 - 3.7 arithmetic encoder (NvIsaSm32Encoder.cpp). The expected words are worked out by hand from the tables of
// docs/Hardware/Nvidia/ShaderIsa.Sm32Kepler.md and the operand forms of ShaderIsa.md 6.3: opcode at 63:52 with the operand order overriding
// 63:62, form selector 1:0, guard 20:18 (PT = 7), dst 9:2, src0 17:10, src1 30:23 or 41:23, src2 49:42. Every refusal path is tried.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm32Encoder.hpp"
#include "FakeNvIsaDecodeCheck.hpp"

using namespace hardware::nv_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static Generation gen(uint32_t chipset) {
  Generation g;
  CHECK(generation_for_chipset(chipset, &g));
  return g;
}

static const Generation kGk110 = gen(0x0f0);   // SM 3.5
static const Generation kGk208 = gen(0x108);   // SM 3.5
static const Generation kGm107 = gen(0x117);   // SM 5.0: not this encoder

template <typename Op>
static Sm32Status enc(const Generation& g, const Op& op) {
  InstructionBits out(64);
  return Sm32Encoder(g).encode(op, &out);
}
template <typename Op>
static uint64_t ok(const Generation& g, const Op& op, int line) {
  InstructionBits out(64);
  const Sm32Status status = Sm32Encoder(g).encode(op, &out);
  if (status != Sm32Status::Ok) {
    printf("FAILED line %d: encode returned %s\n", line, sm70_status_name(status));
    ++g_failed;
  }
  // Every encoded instruction must decode by the document's tables alone (NvIsaDecoder), with no bit outside them.
  if (status == Sm32Status::Ok && !nvisa_test::decodes_cleanly(g, out, line)) ++g_failed;
  return out.low();
}
#define OK(g, op) ok(g, op, __LINE__)
#define EXPECT_WORD(actual, expected)                                                                                              \
  do {                                                                                                                             \
    const uint64_t a_ = (actual), e_ = (expected);                                                                                 \
    if (a_ != e_) {                                                                                                                \
      printf("FAILED line %d: %016llx != %016llx\n", __LINE__, (unsigned long long)a_, (unsigned long long)e_);                   \
      ++g_failed;                                                                                                                  \
    }                                                                                                                              \
  } while (0)

// The fields every instruction here shares.
static constexpr uint64_t op12(uint64_t opcode) { return opcode << 52; }
static constexpr uint64_t order(uint64_t o) { return o << 62; }
static constexpr uint64_t kPt = 7ull << 18;
static constexpr uint64_t dst(uint64_t r) { return r << 2; }
static constexpr uint64_t s0(uint64_t r) { return r << 10; }
static constexpr uint64_t s1(uint64_t r) { return r << 23; }
static constexpr uint64_t s2(uint64_t r) { return r << 42; }
static constexpr uint64_t cb(uint64_t index, uint64_t offset) { return ((offset / 4) << 23) | (index << 37); }
static constexpr uint64_t bit(uint32_t n) { return 1ull << n; }

static void test_fadd() {
  Sm32FAdd op;
  op.dst = Sm70Dst::r(1);
  op.src0 = Sm70Src::r(2);
  op.src1 = Sm70Src::r(3);
  // FADD R1, R2, R3: register form 0x22c, order 3 (rrr), form selector 2.
  EXPECT_WORD(OK(kGk110, op), op12(0x22c) | order(3) | kPt | dst(1) | s0(2) | s1(3) | 2);
  // FADD.FTZ.SAT.RM R1, -|R2|, -|R3|.
  op.src0.neg = op.src0.abs = op.src1.neg = op.src1.abs = true;
  op.ftz = op.saturate = true;
  op.rnd = Sm70Rounding::Rm;
  EXPECT_WORD(OK(kGk208, op), op12(0x22c) | order(3) | kPt | dst(1) | s0(2) | s1(3) | 2 | (1ull << 42) | bit(47) | bit(48) | bit(49) |
                                  bit(51) | bit(52) | bit(53));
  // FADD R1, R2, 1.0: immediate form 0xc2c, form 1, bits 30:12 of the value at 41:23.
  op = Sm32FAdd{};
  op.dst = Sm70Dst::r(1);
  op.src0 = Sm70Src::r(2);
  op.src1 = Sm70Src::immediate(0x3f800000);
  EXPECT_WORD(OK(kGk110, op), op12(0xc2c) | kPt | dst(1) | s0(2) | s1(0x3f800) | 1);
  // FADD R1, R2, -2.0: the sign of the value at 59.
  op.src1 = Sm70Src::immediate(0xc0000000);
  EXPECT_WORD(OK(kGk110, op), op12(0xc2c) | kPt | dst(1) | s0(2) | s1(0x40000) | bit(59) | 1);
  // FADD.FTZ R1, -R2, c[3][0x10]: order 1 (rcr).
  op.src0.neg = true;
  op.ftz = true;
  op.src1 = Sm70Src::cbuf(3, 0x10);
  EXPECT_WORD(OK(kGk110, op), op12(0x22c) | order(1) | kPt | dst(1) | s0(2) | cb(3, 0x10) | bit(47) | bit(51) | 2);
  // FADD32I R1, R2, -0x3f800001: the 32-bit immediate form 0x400 (form 0), value at 54:23, src1.neg at 56.
  op = Sm32FAdd{};
  op.dst = Sm70Dst::r(1);
  op.src0 = Sm70Src::r(2);
  op.src1 = Sm70Src::immediate(0x3f800001).negated();
  EXPECT_WORD(OK(kGk110, op), op12(0x400) | kPt | dst(1) | s0(2) | (0x3f800001ull << 23) | bit(56));
  // A guard predicate: @!P3.
  op.guard = Sm70Pred::p(3, true);
  EXPECT_WORD(OK(kGk110, op), op12(0x400) | (3ull << 18) | bit(21) | dst(1) | s0(2) | (0x3f800001ull << 23) | bit(56));
  // Refusals: no saturation or rounding in the 32-bit form; swizzles; another generation; two out-of-range registers.
  op.guard = Sm70Pred::always();
  op.saturate = true;
  CHECK(enc(kGk110, op) == Sm32Status::BadModifier);
  op.saturate = false;
  op.rnd = Sm70Rounding::Rz;
  CHECK(enc(kGk110, op) == Sm32Status::BadModifier);
  op.rnd = static_cast<Sm70Rounding>(9);
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
  op.rnd = Sm70Rounding::Rn;
  CHECK(enc(kGm107, op) == Sm32Status::WrongGeneration);
  op.src0 = Sm70Src::r(255);
  CHECK(enc(kGk110, op) == Sm32Status::BadRegister);
  op.src0 = Sm70Src::r(2);
  op.dst = Sm70Dst::r(255);
  CHECK(enc(kGk110, op) == Sm32Status::BadRegister);
  op.dst = Sm70Dst::discard();
  CHECK(OK(kGk110, op) == (op12(0x400) | kPt | dst(255) | s0(2) | (0x3f800001ull << 23) | bit(56)));
  // A constant buffer with an offset that is not a multiple of 4, or a buffer past 31.
  Sm32FAdd c;
  c.dst = Sm70Dst::r(1);
  c.src0 = Sm70Src::r(2);
  c.src1 = Sm70Src::cbuf(1, 6);
  CHECK(enc(kGk110, c) == Sm32Status::OutOfRange);
  c.src1 = Sm70Src::cbuf(32, 0);
  CHECK(enc(kGk110, c) == Sm32Status::OutOfRange);
  c.src1 = Sm70Src::cbuf(31, 0xfffc);
  EXPECT_WORD(OK(kGk110, c), op12(0x22c) | order(1) | kPt | dst(1) | s0(2) | cb(31, 0xfffc) | 2);
  c.src1 = Sm70Src::r(3);
  c.src1.swizzle = Sm70Swizzle::H1;
  CHECK(enc(kGk110, c) == Sm32Status::BadModifier);
  c.src1 = Sm70Src::unused();
  CHECK(enc(kGk110, c) == Sm32Status::BadOperand);
  c.src1 = Sm70Src::ur(3);
  CHECK(enc(kGk110, c) == Sm32Status::BadOperand);
}

static void test_ffma() {
  Sm32FFma op;
  op.dst = Sm70Dst::r(1);
  op.src0 = Sm70Src::r(2);
  op.src1 = Sm70Src::r(3);
  op.src2 = Sm70Src::cbuf(1, 8);
  // FFMA R1, R2, R3, c[1][8]: order 2 (rrc), source 1 moves to 49:42.
  EXPECT_WORD(OK(kGk110, op), op12(0x0c0) | order(2) | kPt | dst(1) | s0(2) | s2(3) | cb(1, 8) | 2);
  // FFMA R1, -R2, c[1][8], -R4: order 1, product sign 51, addend sign 52.
  op.src0.neg = true;
  op.src1 = Sm70Src::cbuf(1, 8);
  op.src2 = Sm70Src::r(4).negated();
  EXPECT_WORD(OK(kGk110, op), op12(0x0c0) | order(1) | kPt | dst(1) | s0(2) | cb(1, 8) | s2(4) | bit(51) | bit(52) | 2);
  // FFMA.RZ.FTZ R1, R2, 2.0, R4: immediate form 0x940.
  op.src0.neg = false;
  op.src1 = Sm70Src::immediate(0x40000000);
  op.src2 = Sm70Src::r(4);
  op.rnd = Sm70Rounding::Rz;
  op.ftz = true;
  EXPECT_WORD(OK(kGk110, op), op12(0x940) | kPt | dst(1) | s0(2) | s1(0x40000) | s2(4) | (3ull << 54) | bit(56) | 1);
  // A float immediate with low bits set has no 20-bit form (FFMA has no 32-bit immediate form).
  op.src1 = Sm70Src::immediate(0x40000001);
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
  // A constant buffer in both slots, an immediate with a c[] addend, abs.
  op.src1 = Sm70Src::cbuf(0, 0);
  op.src2 = Sm70Src::cbuf(0, 4);
  CHECK(enc(kGk110, op) == Sm32Status::BadOperand);
  op.src1 = Sm70Src::immediate(0x40000000);
  CHECK(enc(kGk110, op) == Sm32Status::BadOperand);
  op.src1 = Sm70Src::r(3);
  op.src2 = Sm70Src::r(4);
  op.src2.abs = true;
  CHECK(enc(kGk110, op) == Sm32Status::BadModifier);
}

static void test_fmul_and_others() {
  Sm32FMul mul;
  mul.dst = Sm70Dst::r(5);
  mul.src0 = Sm70Src::r(6).negated();
  mul.src1 = Sm70Src::r(7);
  // FMUL R5, -R6, R7: the product sign (fneg) of the register form.
  InstructionBits probe(64);
  CHECK(Sm32Encoder(kGk110).encode(mul, &probe) == Sm32Status::Ok);
  CHECK(probe.get(52, 12) >> 10 == 3 && probe.get(2, 8) == 5 && probe.get(10, 8) == 6 && probe.get(23, 8) == 7 && probe.get(0, 2) == 2);
  // FMUL32I: no product sign.
  mul.src1 = Sm70Src::immediate(0x3f800001);
  CHECK(enc(kGk110, mul) == Sm32Status::BadModifier);
  mul.src0.neg = false;
  CHECK(enc(kGk110, mul) == Sm32Status::Ok);
  mul.src0.abs = true;
  CHECK(enc(kGk110, mul) == Sm32Status::BadModifier);

  // MUFU.RCP R1, |R2|: 0x840, the source at 17:10 with abs 49, op 26:23.
  Sm32MuFu mufu;
  mufu.dst = Sm70Dst::r(1);
  mufu.src = Sm70Src::r(2);
  mufu.src.abs = true;
  mufu.op = Sm70MuFuOp::Rcp;
  EXPECT_WORD(OK(kGk110, mufu), op12(0x840) | kPt | dst(1) | s0(2) | bit(49) | (4ull << 23) | 2);
  mufu.src.abs = false;
  mufu.src.neg = true;
  mufu.op = Sm70MuFuOp::Rsq64H;
  EXPECT_WORD(OK(kGk110, mufu), op12(0x840) | kPt | dst(1) | s0(2) | bit(51) | (7ull << 23) | 2);
  mufu.op = Sm70MuFuOp::Sqrt;
  CHECK(enc(kGk110, mufu) == Sm32Status::WrongGeneration);
  mufu.op = Sm70MuFuOp::Tanh;
  CHECK(enc(kGk110, mufu) == Sm32Status::WrongGeneration);
  mufu.op = Sm70MuFuOp::Rcp;
  mufu.src = Sm70Src::cbuf(0, 0);
  CHECK(enc(kGk110, mufu) == Sm32Status::BadOperand);

  // RRO.EX2 R1, -c[2][0x20]: the constant-buffer opcode 0x648, op at 42, neg 48.
  Sm32Rro rro;
  rro.dst = Sm70Dst::r(1);
  rro.src = Sm70Src::cbuf(2, 0x20).negated();
  rro.op = Sm50RroOp::Exp2;
  EXPECT_WORD(OK(kGk110, rro), op12(0x648) | kPt | dst(1) | cb(2, 0x20) | bit(42) | bit(48) | 2);
  rro.src = Sm70Src::r(3);
  rro.src.abs = true;
  EXPECT_WORD(OK(kGk110, rro), op12(0xe48) | kPt | dst(1) | s1(3) | bit(42) | bit(52) | 2);
  rro.src = Sm70Src::immediate(0);
  CHECK(enc(kGk110, rro) == Sm32Status::BadOperand);

  // FSWZ R1, R2, R3 with lanes Add, SubLeft, SubRight, MoveLeft, the vertical swap and NDV.
  Sm32FSwz swz;
  swz.dst = Sm70Dst::r(1);
  swz.src0 = Sm70Src::r(2);
  swz.src1 = Sm70Src::r(3);
  swz.ops[0] = Sm50SwzOp::Add;
  swz.ops[1] = Sm50SwzOp::SubLeft;
  swz.ops[2] = Sm50SwzOp::SubRight;
  swz.ops[3] = Sm50SwzOp::MoveLeft;
  swz.shuffle = Sm32SwzShuffle::SwapVertical;
  swz.non_divergent = true;
  CHECK(Sm32Encoder(kGk110).encode(swz, &probe) == Sm32Status::Ok);
  CHECK(probe.get(2, 8) == 1 && probe.get(10, 8) == 2 && probe.get(23, 8) == 3 && probe.get(31, 2) == 0 && probe.get(33, 2) == 1 &&
        probe.get(35, 2) == 2 && probe.get(37, 2) == 3 && probe.get(44, 3) == 5 && probe.get(41, 1) == 1 && probe.get(50, 1) == 0);
  swz.shuffle = static_cast<Sm32SwzShuffle>(6);
  CHECK(enc(kGk110, swz) == Sm32Status::OutOfRange);
  swz.shuffle = Sm32SwzShuffle::Quad0;
  swz.src1.neg = true;
  CHECK(enc(kGk110, swz) == Sm32Status::BadModifier);
}

static void test_compares() {
  // ISETP.LT.AND P2, PT, R1, R2, PT (signed): 0x1b0 with order 3; the comparison 54:52 lies inside the opcode field.
  Sm32ISetP isetp;
  isetp.dst = 2;
  isetp.src0 = Sm70Src::r(1);
  isetp.src1 = Sm70Src::r(2);
  isetp.cmp = Sm70IntCmp::Lt;
  isetp.is_signed = true;
  EXPECT_WORD(OK(kGk110, isetp), op12(0x1b0) | order(3) | kPt | (7ull << 2) | (2ull << 5) | s0(1) | s1(2) | (7ull << 42) | bit(51) |
                                     (1ull << 52) | 2);
  // ISETP.NE.OR.EX P0, PT, R1, 5, !P1 (unsigned): immediate form 0xb30.
  isetp.dst = 0;
  isetp.src1 = Sm70Src::immediate(5);
  isetp.cmp = Sm70IntCmp::Ne;
  isetp.is_signed = false;
  isetp.set_op = Sm70PredSetOp::Or;
  isetp.accum = Sm70Pred::p(1, true);
  isetp.ex = true;
  EXPECT_WORD(OK(kGk110, isetp), (op12(0xb30) & ~(7ull << 52)) | (5ull << 52) | kPt | (7ull << 2) | s0(1) | s1(5) | (1ull << 42) | bit(45) |
                                     bit(46) | (1ull << 48) | 1);
  // A negative integer immediate: 20-bit two's complement, bit 19 at 59.
  isetp.src1 = Sm70Src::immediate(0xffffffff);
  InstructionBits b(64);
  CHECK(Sm32Encoder(kGk110).encode(isetp, &b) == Sm32Status::Ok && b.get(23, 19) == 0x7ffff && b.get(59, 1) == 1);
  isetp.src1 = Sm70Src::immediate(0x80000);   // does not sign-extend from 20 bits, and ISETP has no 32-bit form
  CHECK(enc(kGk110, isetp) == Sm32Status::OutOfRange);
  isetp.src1 = Sm70Src::r(2);
  isetp.cmp = static_cast<Sm70IntCmp>(8);
  CHECK(enc(kGk110, isetp) == Sm32Status::OutOfRange);
  isetp.cmp = Sm70IntCmp::Eq;
  isetp.set_op = static_cast<Sm70PredSetOp>(3);
  CHECK(enc(kGk110, isetp) == Sm32Status::OutOfRange);
  isetp.set_op = Sm70PredSetOp::And;
  isetp.dst = 8;
  CHECK(enc(kGk110, isetp) == Sm32Status::BadRegister);
  isetp.dst = 0;
  isetp.src1.neg = true;
  CHECK(enc(kGk110, isetp) == Sm32Status::BadModifier);

  // FSETP.GE.AND P1, PT, |R4|, -R5, PT.
  Sm32FSetP fsetp;
  fsetp.dst = 1;
  fsetp.src0 = Sm70Src::r(4);
  fsetp.src0.abs = true;
  fsetp.src1 = Sm70Src::r(5).negated();
  fsetp.cmp = Sm70FloatCmp::OrdGe;
  CHECK(Sm32Encoder(kGk110).encode(fsetp, &b) == Sm32Status::Ok);
  CHECK(b.get(5, 3) == 1 && b.get(2, 3) == 7 && b.get(9, 1) == 1 && b.get(8, 1) == 1 && b.get(51, 4) == uint32_t(Sm70FloatCmp::OrdGe) &&
        b.get(10, 8) == 4 && b.get(23, 8) == 5);
  fsetp.cmp = static_cast<Sm70FloatCmp>(0);
  CHECK(enc(kGk110, fsetp) == Sm32Status::OutOfRange);

  // FSET writes the 1.0 / 0.0 result (bit 55).
  Sm32FSet fset;
  fset.dst = Sm70Dst::r(3);
  fset.src0 = Sm70Src::r(4);
  fset.src1 = Sm70Src::r(5);
  CHECK(Sm32Encoder(kGk110).encode(fset, &b) == Sm32Status::Ok && b.get(55, 1) == 1 && b.get(42, 3) == 7);

  // DSETP and DMNMX go through the same operand forms.
  Sm32DSetP dsetp;
  dsetp.dst = 3;
  dsetp.src0 = Sm70Src::r(4);
  dsetp.src1 = Sm70Src::cbuf(0, 0x40);
  CHECK(Sm32Encoder(kGk110).encode(dsetp, &b) == Sm32Status::Ok && b.get(62, 2) == 1 && b.get(23, 14) == 0x10);
  Sm32DMnMx dmnmx;
  dmnmx.dst = Sm70Dst::r(2);
  dmnmx.src0 = Sm70Src::r(4);
  dmnmx.src1 = Sm70Src::r(6);
  dmnmx.min = Sm70Pred::p(0);
  CHECK(Sm32Encoder(kGk110).encode(dmnmx, &b) == Sm32Status::Ok && b.get(42, 3) == 0);
}

static void test_integer() {
  // IADD32I R4, R5, 0x12345678: 0x400 with form selector 1.
  Sm32IAdd2 add;
  add.dst = Sm70Dst::r(4);
  add.src0 = Sm70Src::r(5);
  add.src1 = Sm70Src::immediate(0x12345678);
  EXPECT_WORD(OK(kGk110, add), op12(0x400) | kPt | dst(4) | s0(5) | (0x12345678ull << 23) | 1);
  // IADD32I.X.CC: the X form's carry bits.
  add.extended = true;
  add.carry_out = true;
  InstructionBits x(64);
  CHECK(Sm32Encoder(kGk110).encode(add, &x) == Sm32Status::Ok && x.get(55, 1) == 1 && x.get(56, 1) == 1 && x.get(0, 2) == 1);
  add.src1.neg = true;
  CHECK(enc(kGk110, add) == Sm32Status::BadModifier);
  // IADD R4, -R5, R6: register form 0x208, src0.neg 52.
  add = Sm32IAdd2{};
  add.dst = Sm70Dst::r(4);
  add.src0 = Sm70Src::r(5).negated();
  add.src1 = Sm70Src::r(6);
  EXPECT_WORD(OK(kGk110, add), op12(0x208) | order(3) | kPt | dst(4) | s0(5) | s1(6) | bit(52) | 2);
  add.extended = true;
  add.carry_out = true;
  EXPECT_WORD(OK(kGk110, add), op12(0x208) | order(3) | kPt | dst(4) | s0(5) | s1(6) | bit(52) | bit(50) | bit(46) | 2);
  add.src0.abs = true;
  CHECK(enc(kGk110, add) == Sm32Status::BadModifier);

  // LOP.XOR R1, R2, ~R3: 0x220 order 3, op 45:44, src1.not 43.
  Sm32Lop2 lop;
  lop.dst = Sm70Dst::r(1);
  lop.src0 = Sm70Src::r(2);
  lop.src1 = Sm70Src::r(3).negated();
  lop.op = Sm50LogicOp::Xor;
  EXPECT_WORD(OK(kGk110, lop), op12(0x220) | order(3) | kPt | dst(1) | s0(2) | s1(3) | bit(43) | (2ull << 44) | 2);
  // LOP32I.OR R1, ~R2, 0xdeadbeef: 0x200 form 0, op 57:56, src0.not 58.
  lop.src0.neg = true;
  lop.src1 = Sm70Src::immediate(0xdeadbeef);
  lop.op = Sm50LogicOp::Or;
  EXPECT_WORD(OK(kGk110, lop), op12(0x200) | kPt | dst(1) | s0(2) | (0xdeadbeefull << 23) | (1ull << 56) | bit(58));
  lop.op = Sm50LogicOp::PassB;
  CHECK(enc(kGk110, lop) == Sm32Status::BadOperand);
  lop.op = static_cast<Sm50LogicOp>(4);
  CHECK(enc(kGk110, lop) == Sm32Status::OutOfRange);

  // POPC R1, R2: the mask source is ~RZ.
  Sm32PopC popc;
  popc.dst = Sm70Dst::r(1);
  popc.src = Sm70Src::r(2);
  EXPECT_WORD(OK(kGk110, popc), op12(0x204) | order(3) | kPt | dst(1) | s0(255) | s1(2) | bit(42) | 2);

  // SHL.W R1, R2, 3 and SHR.U32 / SHR.S32.
  Sm32Shl shl;
  shl.dst = Sm70Dst::r(1);
  shl.src = Sm70Src::r(2);
  shl.shift = Sm70Src::immediate(3);
  shl.wrap = true;
  EXPECT_WORD(OK(kGk110, shl), op12(0xc24) | kPt | dst(1) | s0(2) | s1(3) | bit(42) | 1);
  Sm32Shr shr;
  shr.dst = Sm70Dst::r(1);
  shr.src = Sm70Src::r(2);
  shr.shift = Sm70Src::r(3);
  shr.is_signed = true;
  CHECK(enc(kGk110, shr) == Sm32Status::Ok);

  // SHF.R.W.U64 R1, R2, 5, R3: 0xc7c (right, immediate), type 41:40 = 2, high at 49:42.
  Sm32Shf shf;
  shf.dst = Sm70Dst::r(1);
  shf.low = Sm70Src::r(2);
  shf.high = Sm70Src::r(3);
  shf.shift = Sm70Src::immediate(5);
  shf.type = Sm70ShfType::U64;
  shf.right = true;
  shf.wrap = true;
  EXPECT_WORD(OK(kGk110, shf), op12(0xc7c) | kPt | dst(1) | s0(2) | s1(5) | (2ull << 40) | s2(3) | bit(53) | 1);
  // SHF.L R1, R2, R4, R3: 0x1fc order 3.
  shf.right = false;
  shf.wrap = false;
  shf.type = Sm70ShfType::U32;
  shf.shift = Sm70Src::r(4);
  EXPECT_WORD(OK(kGk110, shf), op12(0x1fc) | order(3) | kPt | dst(1) | s0(2) | s1(4) | s2(3) | 2);
  shf.shift = Sm70Src::cbuf(0, 0);
  CHECK(enc(kGk110, shf) == Sm32Status::BadOperand);
  shf.shift = Sm70Src::immediate(1u << 17);
  CHECK(enc(kGk110, shf) == Sm32Status::OutOfRange);
  shf.shift = Sm70Src::r(4);
  shf.high = Sm70Src::cbuf(0, 0);
  CHECK(enc(kGk110, shf) == Sm32Status::Ok);   // reg / reg / c[]: the shift moves to 49:42

  // IMAD, IMUL, IMNMX, BFE, FLO through their tables.
  Sm32IMad mad;
  mad.dst = Sm70Dst::r(1);
  mad.src0 = Sm70Src::r(2);
  mad.src1 = Sm70Src::r(3);
  mad.src2 = Sm70Src::r(4).negated();
  mad.is_signed = true;
  InstructionBits b(64);
  CHECK(Sm32Encoder(kGk110).encode(mad, &b) == Sm32Status::Ok && b.get(56, 1) == 1 && b.get(51, 1) == 1 && b.get(54, 1) == 1 &&
        b.get(42, 8) == 4);
  Sm32IMul mul;
  mul.dst = Sm70Dst::r(1);
  mul.src0 = Sm70Src::r(2);
  mul.src1 = Sm70Src::immediate(0x12345678);
  mul.high = true;
  CHECK(enc(kGk110, mul) == Sm32Status::Ok);
  mul.src1 = Sm70Src::immediate(7);
  CHECK(enc(kGk110, mul) == Sm32Status::Ok);
  Sm32IMnMx mnmx;
  mnmx.dst = Sm70Dst::r(1);
  mnmx.src0 = Sm70Src::r(2);
  mnmx.src1 = Sm70Src::r(3);
  mnmx.is_signed = true;
  CHECK(Sm32Encoder(kGk110).encode(mnmx, &b) == Sm32Status::Ok && b.get(51, 1) == 1);
  Sm32Bfe bfe;
  bfe.dst = Sm70Dst::r(1);
  bfe.base = Sm70Src::r(2);
  bfe.range = Sm70Src::immediate(0x0808);
  CHECK(Sm32Encoder(kGk110).encode(bfe, &b) == Sm32Status::Ok && b.get(23, 19) == 0x808);
  Sm32Flo flo;
  flo.dst = Sm70Dst::r(1);
  flo.src = Sm70Src::r(2);
  CHECK(enc(kGk110, flo) == Sm32Status::Ok);
  flo.src.abs = true;
  CHECK(enc(kGk110, flo) == Sm32Status::BadModifier);
}

static void test_untouched_on_failure() {
  InstructionBits out(64);
  CHECK(out.set(0, 64, 0x0123456789abcdefull));
  Sm32FAdd op;
  op.dst = Sm70Dst::r(1);
  op.src0 = Sm70Src::r(2);
  op.src1 = Sm70Src::cbuf(1, 3);
  CHECK(Sm32Encoder(kGk110).encode(op, &out) == Sm32Status::OutOfRange);
  CHECK(out.low() == 0x0123456789abcdefull);
}

int main() {
  test_fadd();
  test_ffma();
  test_fmul_and_others();
  test_compares();
  test_integer();
  test_untouched_on_failure();
  if (g_failed != 0) {
    printf("NvIsaSm32EncoderTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("NvIsaSm32EncoderTest: all passed\n");
  return 0;
}
