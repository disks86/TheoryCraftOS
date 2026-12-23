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

// Host test of the SM 3.2 - 3.7 conversions and moves (NvIsaSm32Moves.cpp). The expected words are worked out by hand from the F2F, F2I,
// I2F, I2I, Mov, Prmt, Sel, Shfl and PSetP tables of docs/Hardware/Nvidia/ShaderIsa.Sm32Kepler.md: opcode at 63:52 (the ALU forms' operand
// order overriding 63:62), form selector 1:0, guard 20:18 (PT = 7), dst 9:2, src0 17:10, src1 30:23 or 41:23, src2 49:42. Every refusal
// path is tried.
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


static void test_f2f() {
  Sm32F2F op;
  op.dst = Sm70Dst::r(1);
  op.src = Sm70Src::r(2).negated().absolute().half(Sm70Swizzle::H1);
  op.dst_type = Sm50FloatType::F32;
  op.src_type = Sm50FloatType::F16;
  op.rnd = Sm70Rounding::Rm;
  op.ftz = true;
  // F2F.FTZ.RM.F32.F16 R1, -|R2.H1|: register opcode 0xe54, types 11:10 = 2 and 13:12 = 1, rounding 43:42, H1 44, ftz 47, neg 48, abs 52.
  EXPECT_WORD(OK(kGk110, op), op12(0xe54) | kPt | 2 | dst(1) | s1(2) | (2ull << 10) | (1ull << 12) | (1ull << 42) | bit(44) | bit(47) | bit(48) |
                                  bit(52));
  // F2F.F64.F32 R2, c[1][0x10] with integer rounding: constant opcode 0x654, the destination an aligned pair.
  op = Sm32F2F{};
  op.dst = Sm70Dst::r(2);
  op.src = Sm70Src::cbuf(1, 0x10);
  op.dst_type = Sm50FloatType::F64;
  op.integer_rnd = true;
  EXPECT_WORD(OK(kGk208, op), op12(0x654) | kPt | 2 | dst(2) | cb(1, 0x10) | (3ull << 10) | (2ull << 12) | bit(45));
  // An F64 source takes an aligned pair too.
  op.src = Sm70Src::r(4);
  op.src_type = Sm50FloatType::F64;
  op.dst_type = Sm50FloatType::F32;
  op.dst = Sm70Dst::r(3);
  EXPECT_WORD(OK(kGk110, op), op12(0xe54) | kPt | 2 | dst(3) | s1(4) | (2ull << 10) | (3ull << 12) | bit(45));
  op.src = Sm70Src::r(5);
  CHECK(enc(kGk110, op) == Sm32Status::BadRegister);
  // Refusals: misaligned F64 destination, an immediate (no such form), a half of an F32 source, a bad type, the wrong generation.
  op = Sm32F2F{};
  op.dst = Sm70Dst::r(3);
  op.src = Sm70Src::r(2);
  op.dst_type = Sm50FloatType::F64;
  CHECK(enc(kGk110, op) == Sm32Status::BadRegister);
  op.dst = Sm70Dst::r(2);
  op.src = Sm70Src::immediate(0x3f800000);
  CHECK(enc(kGk110, op) == Sm32Status::BadOperand);
  op.src = Sm70Src::r(2).half(Sm70Swizzle::H0);
  CHECK(enc(kGk110, op) == Sm32Status::BadModifier);
  op.src = Sm70Src::r(2);
  op.src_type = static_cast<Sm50FloatType>(0);
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
  op.src_type = Sm50FloatType::F32;
  op.rnd = static_cast<Sm70Rounding>(4);
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
  op.rnd = Sm70Rounding::Rn;
  CHECK(enc(kGm107, op) == Sm32Status::WrongGeneration);
  op.src = Sm70Src::cbuf(1, 2);   // not a multiple of 4
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
}

static void test_f2i_i2f_i2i() {
  Sm32F2I f2i;
  f2i.dst = Sm70Dst::r(1);
  f2i.src = Sm70Src::r(2);
  // F2I.S32.F32.TRUNC R1, R2: opcode 0xe58, dst size 2, src size 2, signed 14, RZ rounding 3 at 43:42.
  EXPECT_WORD(OK(kGk110, f2i), op12(0xe58) | kPt | 2 | dst(1) | s1(2) | (2ull << 10) | (2ull << 12) | bit(14) | (3ull << 42));
  // F2I.U64 R4, -|c[0][8]|.FTZ.
  f2i.dst = Sm70Dst::r(4);
  f2i.dst_type = Sm50IntType::U64;
  f2i.src = Sm70Src::cbuf(0, 8).negated().absolute();
  f2i.ftz = true;
  f2i.rnd = Sm70Rounding::Rp;
  EXPECT_WORD(OK(kGk110, f2i), op12(0x658) | kPt | 2 | dst(4) | cb(0, 8) | (3ull << 10) | (2ull << 12) | (2ull << 42) | bit(47) | bit(48) | bit(52));
  f2i.dst = Sm70Dst::r(5);
  CHECK(enc(kGk110, f2i) == Sm32Status::BadRegister);
  f2i.dst = Sm70Dst::r(4);
  f2i.dst_type = static_cast<Sm50IntType>(8);
  CHECK(enc(kGk110, f2i) == Sm32Status::OutOfRange);

  Sm32I2F i2f;
  i2f.dst = Sm70Dst::r(1);
  i2f.src = Sm70Src::r(2).negated();
  i2f.src_type = Sm50IntType::S16;
  i2f.rnd = Sm70Rounding::Rz;
  // I2F.F32.S16.RZ R1, -R2: opcode 0xe5c, dst size 2, src size 1, signed 15, rounding 3, neg 48.
  EXPECT_WORD(OK(kGk110, i2f), op12(0xe5c) | kPt | 2 | dst(1) | s1(2) | (2ull << 10) | (1ull << 12) | bit(15) | (3ull << 42) | bit(48));
  // I2F.F64.U32 R2, c[3][0x40].
  i2f.src = Sm70Src::cbuf(3, 0x40);
  i2f.src_type = Sm50IntType::U32;
  i2f.dst = Sm70Dst::r(2);
  i2f.dst_type = Sm50FloatType::F64;
  i2f.rnd = Sm70Rounding::Rn;
  EXPECT_WORD(OK(kGk110, i2f), op12(0x65c) | kPt | 2 | dst(2) | cb(3, 0x40) | (3ull << 10) | (2ull << 12));
  i2f.src = Sm70Src::r(2).absolute();   // an integer source has no abs
  CHECK(enc(kGk110, i2f) == Sm32Status::BadModifier);
  i2f.src = Sm70Src::r(2).half(Sm70Swizzle::H1);
  CHECK(enc(kGk110, i2f) == Sm32Status::BadModifier);

  Sm32I2I i2i;
  i2i.dst = Sm70Dst::r(1);
  i2i.src = Sm70Src::r(2);
  i2i.src_type = Sm50IntType::U8;
  i2i.neg = i2i.abs = i2i.saturate = true;
  // I2I.S32.U8.SAT R1, -|R2|: opcode 0xe60, dst size 2 signed 14, src size 0, neg 48, abs 52, saturate 53.
  EXPECT_WORD(OK(kGk110, i2i), op12(0xe60) | kPt | 2 | dst(1) | s1(2) | (2ull << 10) | bit(14) | bit(48) | bit(52) | bit(53));
  i2i.src = Sm70Src::cbuf(2, 4);
  i2i.neg = i2i.abs = i2i.saturate = false;
  i2i.src_type = Sm50IntType::S64;
  i2i.dst_type = Sm50IntType::U16;
  EXPECT_WORD(OK(kGk110, i2i), op12(0x660) | kPt | 2 | dst(1) | cb(2, 4) | (1ull << 10) | (3ull << 12) | bit(15));
  i2i.src = Sm70Src::r(2).negated();   // the operation's negate, not the source's
  CHECK(enc(kGk110, i2i) == Sm32Status::BadModifier);
}

static void test_mov() {
  Sm32Mov op;
  op.dst = Sm70Dst::r(1);
  op.src = Sm70Src::r(2);
  // MOV R1, R2: opcode 0xe4c, lanes 45:42.
  EXPECT_WORD(OK(kGk110, op), op12(0xe4c) | kPt | 2 | dst(1) | s1(2) | (0xfull << 42));
  op.src = Sm70Src::cbuf(4, 0x20);
  op.quad_lanes = 0x5;
  EXPECT_WORD(OK(kGk110, op), op12(0x64c) | kPt | 2 | dst(1) | cb(4, 0x20) | (0x5ull << 42));
  // MOV32I R1, 0x3f800000: opcode 0x747, the value at 54:23 replacing the low opcode bits 54:52 (here 001), lanes at 17:14.
  op.src = Sm70Src::immediate(0x3f800000);
  op.quad_lanes = 0xf;
  EXPECT_WORD(OK(kGk110, op), op12(0x741) | kPt | 2 | dst(1) | (uint64_t{0x3f800000} << 23) | (0xfull << 14));
  op.src = Sm70Src::immediate(0xffffffffu);
  EXPECT_WORD(OK(kGk110, op), op12(0x747) | kPt | 2 | dst(1) | (uint64_t{0xffffffff} << 23) | (0xfull << 14));
  op.src = Sm70Src::immediate(1).negated();
  CHECK(enc(kGk110, op) == Sm32Status::BadModifier);
  op.src = Sm70Src::r(2);
  op.quad_lanes = 0x10;
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
  op.quad_lanes = 0xf;
  op.src = Sm70Src::ur(2);
  CHECK(enc(kGk110, op) == Sm32Status::BadOperand);
  op.src = Sm70Src::r(255);
  CHECK(enc(kGk110, op) == Sm32Status::BadRegister);
}

static void test_prmt_sel() {
  Sm32Prmt prmt;
  prmt.dst = Sm70Dst::r(1);
  prmt.src0 = Sm70Src::r(2);
  prmt.sel = Sm70Src::r(3);
  prmt.src1 = Sm70Src::r(4);
  prmt.mode = Sm50PrmtMode::Forward4Extract;
  // PRMT.F4E R1, R2, R3, R4: register form 0x1e0 order 3, sel at 30:23, src1 at 49:42, mode 53:51.
  EXPECT_WORD(OK(kGk110, prmt), op12(0x1e0) | order(3) | kPt | 2 | dst(1) | s0(2) | s1(3) | s2(4) | (1ull << 51));
  // PRMT R1, R2, 0x3210, R4: immediate form 0xb60, form 1.
  prmt.sel = Sm70Src::immediate(0x3210);
  prmt.mode = Sm50PrmtMode::Index;
  EXPECT_WORD(OK(kGk110, prmt), op12(0xb60) | kPt | 1 | dst(1) | s0(2) | s1(0x3210) | s2(4));
  // PRMT R1, R2, R3, c[1][8]: order 2 (reg / reg / c[]) with sel moved to 49:42.
  prmt.sel = Sm70Src::r(3);
  prmt.src1 = Sm70Src::cbuf(1, 8);
  EXPECT_WORD(OK(kGk110, prmt), op12(0x1e0) | order(2) | kPt | 2 | dst(1) | s0(2) | cb(1, 8) | s2(3));
  prmt.sel = Sm70Src::immediate(1);   // no reg / imm / c[] form
  CHECK(enc(kGk110, prmt) == Sm32Status::BadOperand);
  prmt.src1 = Sm70Src::r(4).negated();
  CHECK(enc(kGk110, prmt) == Sm32Status::BadModifier);
  prmt.src1 = Sm70Src::r(4);
  prmt.mode = static_cast<Sm50PrmtMode>(7);
  CHECK(enc(kGk110, prmt) == Sm32Status::OutOfRange);
  prmt.mode = Sm50PrmtMode::Index;
  prmt.sel = Sm70Src::immediate(0x100000);   // does not sign-extend from 20 bits
  CHECK(enc(kGk110, prmt) == Sm32Status::OutOfRange);

  Sm32Sel sel;
  sel.dst = Sm70Dst::r(1);
  sel.src0 = Sm70Src::r(2);
  sel.src1 = Sm70Src::r(3);
  sel.cond = Sm70Pred::p(1, true);
  // SEL R1, R2, R3, !P1: register form 0x250 order 3, cond 44:42 and 45.
  EXPECT_WORD(OK(kGk110, sel), op12(0x250) | order(3) | kPt | 2 | dst(1) | s0(2) | s1(3) | (1ull << 42) | bit(45));
  sel.src1 = Sm70Src::immediate(0xffffffffu);   // -1: 19 low bits at 41:23, the sign at 59
  sel.cond = Sm70Pred::p(0);
  EXPECT_WORD(OK(kGk110, sel), op12(0xc50) | kPt | 1 | dst(1) | s0(2) | (0x7ffffull << 23) | bit(59));
  sel.src1 = Sm70Src::cbuf(2, 0xc);
  EXPECT_WORD(OK(kGk110, sel), op12(0x250) | order(1) | kPt | 2 | dst(1) | s0(2) | cb(2, 0xc));
  sel.src1 = Sm70Src::immediate(0xfffff);   // 0x000fffff does not fit a signed 20-bit immediate
  CHECK(enc(kGk110, sel) == Sm32Status::OutOfRange);
  sel.src1 = Sm70Src::cbuf(2, 0xc);
  sel.cond = Sm70Pred::p(8);
  CHECK(enc(kGk110, sel) == Sm32Status::BadRegister);
  sel.cond = Sm70Pred::p(0);
  sel.src0 = Sm70Src::immediate(1);   // source 0 is always a register
  CHECK(enc(kGk110, sel) == Sm32Status::BadOperand);
}

static void test_shfl_psetp() {
  Sm32Shfl op;
  op.dst = Sm70Dst::r(1);
  op.src = Sm70Src::r(2);
  op.lane = Sm70Src::immediate(5);
  op.c = Sm70Src::immediate(0x1f);
  op.op = Sm50ShflOp::Bfly;
  op.in_bounds = 2;
  // SHFL.BFLY P2, R1, R2, 5, 0x1f: opcode 0x788, in_bounds 53:51, op 34:33, lane 27:23 with 31, c 49:37 with 32.
  EXPECT_WORD(OK(kGk110, op), op12(0x788) | kPt | 2 | dst(1) | (2ull << 51) | s0(2) | (3ull << 33) | (5ull << 23) | bit(31) | (0x1full << 37) |
                                  bit(32));
  op.lane = Sm70Src::r(3);
  op.c = Sm70Src::r(4);
  op.in_bounds = kSm70True;
  op.op = Sm50ShflOp::Idx;
  EXPECT_WORD(OK(kGk110, op), op12(0x788) | kPt | 2 | dst(1) | (7ull << 51) | s0(2) | s1(3) | s2(4));
  op.lane = Sm70Src::immediate(32);
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
  op.lane = Sm70Src::r(3);
  op.c = Sm70Src::immediate(0x2000);
  CHECK(enc(kGk110, op) == Sm32Status::OutOfRange);
  op.c = Sm70Src::r(4).negated();
  CHECK(enc(kGk110, op) == Sm32Status::BadModifier);
  op.c = Sm70Src::r(4);
  op.in_bounds = 8;
  CHECK(enc(kGk110, op) == Sm32Status::BadRegister);

  Sm32PSetP p;
  p.dst0 = 1;
  p.dst1 = 2;
  p.src0 = Sm70Pred::p(3);
  p.src1 = Sm70Pred::p(4, true);
  p.src2 = Sm70Pred::p(5);
  p.op0 = Sm70PredSetOp::And;
  p.op1 = Sm70PredSetOp::Or;
  // PSETP.AND.OR P1, P2, P3, !P4, P5: opcode 0x848, dst0 7:5, dst1 4:2, sources 16:14 / 34:32 / 44:42 with their inverts, ops 28:27 and 49:48.
  EXPECT_WORD(OK(kGk110, p), op12(0x848) | kPt | 2 | (1ull << 5) | (2ull << 2) | (3ull << 14) | (4ull << 32) | bit(35) | (5ull << 42) | (1ull << 48));
  p.op0 = Sm70PredSetOp::Xor;
  EXPECT_WORD(OK(kGk110, p), op12(0x848) | kPt | 2 | (1ull << 5) | (2ull << 2) | (3ull << 14) | (4ull << 32) | bit(35) | (5ull << 42) | (1ull << 48) |
                                 (2ull << 27));
  p.op1 = static_cast<Sm70PredSetOp>(3);
  CHECK(enc(kGk110, p) == Sm32Status::OutOfRange);
  p.op1 = Sm70PredSetOp::And;
  p.dst1 = 9;
  CHECK(enc(kGk110, p) == Sm32Status::BadRegister);
}

static void test_guard_and_untouched() {
  Sm32Mov op;
  op.guard = Sm70Pred::p(3, true);
  op.dst = Sm70Dst::r(1);
  op.src = Sm70Src::r(2);
  EXPECT_WORD(OK(kGk110, op), op12(0xe4c) | (3ull << 18) | bit(21) | 2 | dst(1) | s1(2) | (0xfull << 42));
  InstructionBits out(64);
  CHECK(out.set(0, 64, 0x0123456789abcdefull));
  op.quad_lanes = 0x10;
  CHECK(Sm32Encoder(kGk110).encode(op, &out) == Sm32Status::OutOfRange);
  CHECK(out.low() == 0x0123456789abcdefull);
}

int main() {
  test_f2f();
  test_f2i_i2f_i2i();
  test_mov();
  test_prmt_sel();
  test_shfl_psetp();
  test_guard_and_untouched();
  if (g_failed != 0) {
    printf("NvIsaSm32MovesTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("NvIsaSm32MovesTest: all passed\n");
  return 0;
}
