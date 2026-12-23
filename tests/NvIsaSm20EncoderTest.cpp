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

// Host test of the SM 2.x / 3.0 arithmetic, conversion and move encoders (NvIsaSm20Encoder.cpp, NvIsaSm20Moves.cpp). The expected words
// are worked out by hand from the tables of docs/Hardware/Nvidia/ShaderIsa.Sm20Fermi.md and the operand forms of ShaderIsa.md 6.2: unit
// 2:0 (Float 0, Double 1, Imm32 2, Int 3, Move 4, Mem 5, Tex 6, Exec 7), opcode 63:58, guard 12:10 (PT = 7) with its invert at 13, dst
// 19:14, src0 25:20, src1 31:26 with its kind at 47:46, src2 54:49. The refusal paths are tried too.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm20Encoder.hpp"
#include "FakeNvIsaDecodeCheck.hpp"

using namespace hardware::nv_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static Generation gen(uint32_t chipset) {
  Generation g;
  CHECK(generation_for_chipset(chipset, &g));
  return g;
}

static const Generation kGf100 = gen(0x0c0);   // SM 2.0
static const Generation kGf119 = gen(0x0d9);   // SM 2.1
static const Generation kGk104 = gen(0x0e4);   // SM 3.0: the Fermi encodings
static const Generation kGk110 = gen(0x0f0);   // SM 3.5: not this encoder

template <typename Op>
static Sm20Status enc(const Generation& g, const Op& op) {
  InstructionBits out(64);
  return Sm20Encoder(g).encode(op, &out);
}
template <typename Op>
static uint64_t ok(const Generation& g, const Op& op, int line) {
  InstructionBits out(64);
  const Sm20Status status = Sm20Encoder(g).encode(op, &out);
  if (status != Sm20Status::Ok) {
    printf("FAILED line %d: encode returned %s\n", line, sm70_status_name(status));
    ++g_failed;
  }
  // Every encoded instruction must decode by the document's tables alone (NvIsaDecoder), with no bit outside them.
  if (status == Sm20Status::Ok && !nvisa_test::decodes_cleanly(g, out, line)) ++g_failed;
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
enum : uint64_t { kFloat = 0, kDouble = 1, kImm32 = 2, kInt = 3, kMove = 4, kMem = 5 };
static constexpr uint64_t op(uint64_t unit, uint64_t opcode) { return unit | (opcode << 58); }
static constexpr uint64_t kPt = 7ull << 10;
static constexpr uint64_t dst(uint64_t r) { return r << 14; }
static constexpr uint64_t s0(uint64_t r) { return r << 20; }
static constexpr uint64_t s1(uint64_t r) { return r << 26; }
static constexpr uint64_t s2(uint64_t r) { return r << 49; }
static constexpr uint64_t kind(uint64_t k) { return k << 46; }
static constexpr uint64_t cb(uint64_t index, uint64_t offset) { return (offset << 26) | (index << 42) | kind(1); }
static constexpr uint64_t bit(uint32_t n) { return 1ull << n; }

static void test_generation() {
  Sm20FAdd a;
  a.dst = Sm70Dst::r(1);
  a.src0 = Sm70Src::r(2);
  a.src1 = Sm70Src::r(3);
  CHECK(enc(kGk110, a) == Sm20Status::WrongGeneration);
  CHECK(enc(gen(0x117), a) == Sm20Status::WrongGeneration);
  CHECK(enc(kGf100, a) == Sm20Status::Ok && enc(kGf119, a) == Sm20Status::Ok && enc(kGk104, a) == Sm20Status::Ok);
  // R63 is RZ on these generations: R0-R62 only.
  a.dst = Sm70Dst::r(63);
  CHECK(enc(kGf100, a) == Sm20Status::BadRegister);
  a.dst = Sm70Dst::r(1);
  a.guard = Sm70Pred::p(8);
  CHECK(enc(kGf100, a) == Sm20Status::BadRegister);
  // Nothing reaches the caller's instruction when the encoding fails.
  InstructionBits out(64);
  CHECK(Sm20Encoder(kGk110).encode(a, &out) != Sm20Status::Ok && out.low() == 0);
}

static void test_fadd() {
  Sm20FAdd a;
  a.dst = Sm70Dst::r(1);
  a.src0 = Sm70Src::r(2);
  a.src1 = Sm70Src::r(3);
  EXPECT_WORD(OK(kGf100, a), op(kFloat, 0x14) | kPt | dst(1) | s0(2) | s1(3));
  // Guard !P1, negated src0, abs src1, saturation and RZ rounding.
  a.guard = Sm70Pred::p(1, true);
  a.src0 = Sm70Src::r(2).negated();
  a.src1 = Sm70Src::r(3).absolute();
  a.saturate = true;
  a.rnd = Sm70Rounding::Rz;
  a.ftz = true;
  EXPECT_WORD(OK(kGf100, a), op(kFloat, 0x14) | (1ull << 10) | bit(13) | dst(1) | s0(2) | s1(3) | bit(9) | bit(6) | bit(49) | (3ull << 55) | bit(5));
  // A 20-bit float immediate keeps bits 31:12 (1.0f = 0x3f800000) with its sign at 45.
  Sm20FAdd b;
  b.dst = Sm70Dst::r(1);
  b.src0 = Sm70Src::r(2);
  b.src1 = Sm70Src::immediate(0xbf800000);   // -1.0f
  EXPECT_WORD(OK(kGf100, b), op(kFloat, 0x14) | kPt | dst(1) | s0(2) | kind(3) | (0x3f800ull << 26) | bit(45));
  // A constant-buffer word: offset at 41:26, index at 45:42.
  b.src1 = Sm70Src::cbuf(3, 0x10);
  EXPECT_WORD(OK(kGf100, b), op(kFloat, 0x14) | kPt | dst(1) | s0(2) | cb(3, 0x10));
  b.src1 = Sm70Src::cbuf(3, 0x11);   // not a word
  CHECK(enc(kGf100, b) == Sm20Status::OutOfRange);
  b.src1 = Sm70Src::cbuf(16, 0);   // 16 buffers on Fermi
  CHECK(enc(kGf100, b) == Sm20Status::OutOfRange);
  // A value the 20-bit form cannot hold takes the 32-bit form: unit Imm32, opcode 0xa, the value at 57:26.
  b.src1 = Sm70Src::immediate(0x3f800001);
  EXPECT_WORD(OK(kGf100, b), op(kImm32, 0xa) | kPt | dst(1) | s0(2) | (0x3f800001ull << 26));
}

static void test_ffma() {
  Sm20FFma f;
  f.dst = Sm70Dst::r(0);
  f.src0 = Sm70Src::r(1);
  f.src1 = Sm70Src::r(2);
  f.src2 = Sm70Src::r(3).negated();
  EXPECT_WORD(OK(kGf100, f), op(kFloat, 0xc) | kPt | dst(0) | s0(1) | s1(2) | s2(3) | bit(8));
  // The product sign is neg0 ^ neg1 (bit 9).
  f.src0 = Sm70Src::r(1).negated();
  f.src2 = Sm70Src::r(3);
  EXPECT_WORD(OK(kGf100, f), op(kFloat, 0xc) | kPt | dst(0) | s0(1) | s1(2) | s2(3) | bit(9));
  f.src1 = Sm70Src::r(2).negated();
  EXPECT_WORD(OK(kGf100, f), op(kFloat, 0xc) | kPt | dst(0) | s0(1) | s1(2) | s2(3));
  // A constant-buffer src2: kind 2, the constant in the source-1 slot, src1 moved to 54:49.
  f.src0 = Sm70Src::r(1);
  f.src1 = Sm70Src::r(2);
  f.src2 = Sm70Src::cbuf(1, 8);
  EXPECT_WORD(OK(kGf100, f), op(kFloat, 0xc) | kPt | dst(0) | s0(1) | (8ull << 26) | (1ull << 42) | kind(2) | s2(2));
  // Two constant-buffer sources cannot be encoded; an immediate with a c[] src2 neither.
  f.src1 = Sm70Src::cbuf(0, 0);
  CHECK(enc(kGf100, f) == Sm20Status::BadOperand);
  f.src1 = Sm70Src::immediate(0x3f800000);
  CHECK(enc(kGf100, f) == Sm20Status::BadOperand);
  // The 32-bit immediate form: src2 must be the destination.
  Sm20FFma l;
  l.dst = Sm70Dst::r(4);
  l.src0 = Sm70Src::r(1);
  l.src1 = Sm70Src::immediate(0x3f800001);
  l.src2 = Sm70Src::r(4);
  EXPECT_WORD(OK(kGf100, l), op(kImm32, 0x8) | kPt | dst(4) | s0(1) | (0x3f800001ull << 26));
  l.src2 = Sm70Src::r(5);
  CHECK(enc(kGf100, l) != Sm20Status::Ok);
}

static void test_mufu() {
  Sm20MuFu m;
  m.dst = Sm70Dst::r(1);
  m.src = Sm70Src::r(2).absolute();
  m.op = Sm70MuFuOp::Rsq;
  EXPECT_WORD(OK(kGf100, m), op(kFloat, 0x32) | kPt | dst(1) | s0(2) | bit(6) | (5ull << 26));
  m.op = Sm70MuFuOp::Sqrt;   // not on SM 2.x / 3.0
  CHECK(enc(kGf100, m) == Sm20Status::WrongGeneration);
  m.op = Sm70MuFuOp::Rcp;
  m.src = Sm70Src::immediate(0x3f800000);   // register source only
  CHECK(enc(kGf100, m) != Sm20Status::Ok);
}

static void test_fsetp() {
  Sm20FSetP s;
  s.dst = 1;
  s.src0 = Sm70Src::r(2);
  s.src1 = Sm70Src::r(3).negated();
  s.cmp = Sm70FloatCmp::OrdLt;
  s.set_op = Sm70PredSetOp::Or;
  s.ftz = true;
  // FSETP: no register destination, the predicate at 19:17, the unused second one PT at 16:14, the accumulator PT at 51:49, the
  // comparison at 58:55 (over the opcode's lowest bit) and ftz at 59.
  EXPECT_WORD(OK(kGf100, s), op(kFloat, 0x8) | kPt | (7ull << 14) | (1ull << 17) | s0(2) | s1(3) | bit(8) | (7ull << 49) | (1ull << 53) |
                                 (1ull << 55) | bit(59));
  s.dst = 8;
  CHECK(enc(kGf100, s) == Sm20Status::BadRegister);
}

static void test_dadd() {
  Sm20DAdd d;
  d.dst = Sm70Dst::r(2);
  d.src0 = Sm70Src::r(4);
  d.src1 = Sm70Src::r(6).negated();
  EXPECT_WORD(OK(kGf100, d), op(kDouble, 0x12) | kPt | dst(2) | s0(4) | s1(6) | bit(8));
  d.src0 = Sm70Src::r(5);   // a pair starts at an even register
  CHECK(enc(kGf100, d) == Sm20Status::BadRegister);
}

static void test_iadd() {
  Sm20IAdd2 a;
  a.dst = Sm70Dst::r(1);
  a.src0 = Sm70Src::r(2);
  a.src1 = Sm70Src::r(3);
  a.carry_out = true;
  EXPECT_WORD(OK(kGf100, a), op(kInt, 0x12) | kPt | dst(1) | s0(2) | s1(3) | bit(48));
  // A 20-bit integer immediate: sign-extended from bit 19, the sign at 45.
  a.carry_out = false;
  a.src1 = Sm70Src::immediate(0xfffffffe);
  EXPECT_WORD(OK(kGf100, a), op(kInt, 0x12) | kPt | dst(1) | s0(2) | kind(3) | (0x7fffeull << 26) | bit(45));
  // The 32-bit form: opcode 0x2, the carry-out at 58 (the opcode's lowest bit).
  a.src1 = Sm70Src::immediate(0x12345678);
  a.carry_out = true;
  EXPECT_WORD(OK(kGf100, a), op(kImm32, 0x3) | kPt | dst(1) | s0(2) | (0x12345678ull << 26));
  // IADD.X: the carry-in at 6.
  a.src1 = Sm70Src::r(3);
  a.carry_out = false;
  a.extended = true;
  EXPECT_WORD(OK(kGf100, a), op(kInt, 0x12) | kPt | dst(1) | s0(2) | s1(3) | bit(6));
}

static void test_isetp() {
  Sm20ISetP s;
  s.dst = 1;
  s.src0 = Sm70Src::r(2);
  s.src1 = Sm70Src::r(3);
  s.cmp = Sm70IntCmp::Lt;
  s.is_signed = true;
  EXPECT_WORD(OK(kGf100, s), op(kInt, 0x6) | kPt | bit(5) | (7ull << 14) | (1ull << 17) | s0(2) | s1(3) | (7ull << 49) | (1ull << 55));
  s.accum = Sm70Pred::p(2, true);
  s.set_op = Sm70PredSetOp::Xor;
  s.cmp = Sm70IntCmp::True;
  s.is_signed = false;
  EXPECT_WORD(OK(kGf100, s), op(kInt, 0x6) | kPt | (7ull << 14) | (1ull << 17) | s0(2) | s1(3) | (2ull << 49) | bit(52) | (2ull << 53) |
                                 (7ull << 55));
}

static void test_logic_and_shifts() {
  Sm20Lop2 l;
  l.dst = Sm70Dst::r(1);
  l.src0 = Sm70Src::r(2);
  l.src1 = Sm70Src::r(3).negated();   // bitwise not
  l.op = Sm50LogicOp::Xor;
  EXPECT_WORD(OK(kGf100, l), op(kInt, 0x1a) | kPt | dst(1) | s0(2) | s1(3) | (2ull << 6) | bit(8));
  l.src1 = Sm70Src::immediate(0xff00ff00);
  EXPECT_WORD(OK(kGf100, l), op(kImm32, 0xe) | kPt | dst(1) | s0(2) | (0xff00ff00ull << 26) | (2ull << 6));
  Sm20Shl s;
  s.dst = Sm70Dst::r(1);
  s.src = Sm70Src::r(2);
  s.shift = Sm70Src::immediate(4);
  EXPECT_WORD(OK(kGf100, s), op(kInt, 0x18) | kPt | dst(1) | s0(2) | kind(3) | (4ull << 26));
  s.shift = Sm70Src::immediate(0x00100000);   // does not fit 20 bits and SHL has no 32-bit form
  CHECK(enc(kGf100, s) == Sm20Status::OutOfRange);
}

static void test_mov() {
  Sm20Mov m;
  m.dst = Sm70Dst::r(1);
  m.src = Sm70Src::r(2);
  // Form B: the source in the source-1 slot, 25:20 left zero; all four quad lanes at 8:5.
  EXPECT_WORD(OK(kGf100, m), op(kMove, 0xa) | kPt | dst(1) | s1(2) | (0xfull << 5));
  m.src = Sm70Src::immediate(5);
  EXPECT_WORD(OK(kGf100, m), op(kMove, 0xa) | kPt | dst(1) | kind(3) | (5ull << 26) | (0xfull << 5));
  m.src = Sm70Src::immediate(0x12345678);
  EXPECT_WORD(OK(kGf100, m), op(kImm32, 0x6) | kPt | dst(1) | (0x12345678ull << 26) | (0xfull << 5));
  m.src = Sm70Src::cbuf(0, 0x20);
  m.quad_lanes = 0x3;
  EXPECT_WORD(OK(kGk104, m), op(kMove, 0xa) | kPt | dst(1) | cb(0, 0x20) | (0x3ull << 5));
  m.quad_lanes = 0x10;
  CHECK(enc(kGf100, m) == Sm20Status::OutOfRange);
  m.quad_lanes = 0xf;
  m.src = Sm70Src::r(2).negated();
  CHECK(enc(kGf100, m) == Sm20Status::BadModifier);
}

static void test_conversions() {
  Sm20F2I f;
  f.dst = Sm70Dst::r(1);
  f.src = Sm70Src::r(2);
  f.dst_type = Sm50IntType::S32;
  f.src_type = Sm50FloatType::F32;
  f.rnd = Sm70Rounding::Rz;
  EXPECT_WORD(OK(kGf100, f), op(kMove, 0x5) | kPt | dst(1) | s1(2) | bit(7) | (2ull << 20) | (2ull << 23) | (3ull << 49));
  f.dst_type = Sm50IntType::U64;   // a pair: R1 is odd
  CHECK(enc(kGf100, f) == Sm20Status::BadRegister);
  // An F16 source takes its upper half by bit 56.
  f.dst_type = Sm50IntType::U16;
  f.src_type = Sm50FloatType::F16;
  f.src = Sm70Src::r(2).half(Sm70Swizzle::H1).negated();
  f.rnd = Sm70Rounding::Rn;
  EXPECT_WORD(OK(kGf100, f), op(kMove, 0x5) | kPt | dst(1) | s1(2) | bit(8) | (1ull << 20) | (1ull << 23) | bit(56));
  f.src_type = Sm50FloatType::F32;   // only an F16 source has halves
  CHECK(enc(kGf100, f) == Sm20Status::BadModifier);

  Sm20I2F i;
  i.dst = Sm70Dst::r(1);
  i.src = Sm70Src::r(3);
  i.src_type = Sm50IntType::U32;
  EXPECT_WORD(OK(kGf100, i), op(kMove, 0x6) | kPt | dst(1) | s1(3) | (2ull << 20) | (2ull << 23));
  i.src_type = Sm50IntType::S16;
  i.dst_type = Sm50FloatType::F64;
  i.dst = Sm70Dst::r(4);
  EXPECT_WORD(OK(kGf100, i), op(kMove, 0x6) | kPt | dst(4) | s1(3) | bit(9) | (3ull << 20) | (1ull << 23));
  i.src = Sm70Src::r(3).negated();   // I2F has no negate on SM 2.x
  CHECK(enc(kGf100, i) == Sm20Status::BadModifier);

  Sm20F2F c;
  c.dst = Sm70Dst::r(2);
  c.src = Sm70Src::r(1).absolute();
  c.dst_type = Sm50FloatType::F64;
  c.src_type = Sm50FloatType::F32;
  EXPECT_WORD(OK(kGf100, c), op(kMove, 0x4) | kPt | dst(2) | s1(1) | bit(6) | (3ull << 20) | (2ull << 23));
  c.dst = Sm70Dst::r(3);
  CHECK(enc(kGf100, c) == Sm20Status::BadRegister);
  c.dst = Sm70Dst::r(2);
  c.rnd = static_cast<Sm70Rounding>(4);
  CHECK(enc(kGf100, c) == Sm20Status::OutOfRange);

  Sm20I2I n;
  n.dst = Sm70Dst::r(1);
  n.src = Sm70Src::r(2);
  n.dst_type = Sm50IntType::U8;
  n.src_type = Sm50IntType::S32;
  n.saturate = true;
  n.neg = true;
  EXPECT_WORD(OK(kGf100, n), op(kMove, 0x7) | kPt | dst(1) | s1(2) | bit(5) | bit(8) | bit(9) | (0ull << 20) | (2ull << 23));
  n.src = Sm70Src::r(2).negated();   // the operation's negate, not the source's
  CHECK(enc(kGf100, n) == Sm20Status::BadModifier);
}

static void test_sel_psetp_shfl() {
  Sm20Sel s;
  s.dst = Sm70Dst::r(1);
  s.src0 = Sm70Src::r(2);
  s.src1 = Sm70Src::r(3);
  s.cond = Sm70Pred::p(2, true);
  EXPECT_WORD(OK(kGf100, s), op(kMove, 0x8) | kPt | dst(1) | s0(2) | s1(3) | (2ull << 49) | bit(52));

  Sm20PSetP p;
  p.dst0 = 1;
  p.src0 = Sm70Pred::p(2);
  p.src1 = Sm70Pred::p(3, true);
  p.op0 = Sm70PredSetOp::Or;
  EXPECT_WORD(OK(kGf100, p), op(kMove, 0x3) | kPt | (7ull << 14) | (1ull << 17) | (2ull << 20) | (3ull << 26) | bit(29) | (1ull << 30) |
                                 (7ull << 49));
  p.op1 = static_cast<Sm70PredSetOp>(3);
  CHECK(enc(kGf100, p) == Sm20Status::OutOfRange);

  Sm20Shfl f;
  f.dst = Sm70Dst::r(1);
  f.src = Sm70Src::r(2);
  f.lane = Sm70Src::immediate(1);
  f.c = Sm70Src::immediate(0x1f);
  f.op = Sm50ShflOp::Bfly;
  // The in-bounds predicate PT is split: 3 at 9:8, 1 at 58 (the opcode 0x22 becomes 0x23).
  EXPECT_WORD(OK(kGk104, f), op(kMem, 0x23) | kPt | (3ull << 8) | dst(1) | s0(2) | (1ull << 26) | bit(5) | (0x1full << 42) | bit(6) |
                                 (3ull << 55));
  f.in_bounds = 2;
  f.lane = Sm70Src::r(3);
  f.c = Sm70Src::r(4);
  EXPECT_WORD(OK(kGk104, f), op(kMem, 0x22) | kPt | (2ull << 8) | dst(1) | s0(2) | s1(3) | s2(4) | (3ull << 55));
  f.lane = Sm70Src::immediate(32);
  CHECK(enc(kGk104, f) == Sm20Status::OutOfRange);
}

int main() {
  test_generation();
  test_fadd();
  test_ffma();
  test_mufu();
  test_fsetp();
  test_dadd();
  test_iadd();
  test_isetp();
  test_logic_and_shifts();
  test_mov();
  test_conversions();
  test_sel_psetp_shfl();
  if (g_failed != 0) {
    printf("NvIsaSm20EncoderTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("NvIsaSm20EncoderTest: all passed\n");
  return 0;
}
