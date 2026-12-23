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

// Host test of the SM 5.x / 6.x encoder (NvIsaSm50Encoder): the arithmetic, conversion and move instructions of
// docs/Hardware/Nvidia/ShaderIsa.Sm50Maxwell.md on Maxwell and Pascal. Expected words are worked out by hand from the tables (opcode at 63:48,
// guard 19:16, dst 7:0, src0 15:8, B slot 27:20 / 38:20 with the sign at 56, src2 46:39); every refusal path is tried, and a refused encode
// leaves the output untouched.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaFraming.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm50Encoder.hpp"
#include "FakeNvIsaDecodeCheck.hpp"

using namespace hardware::nv_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static Generation gen(uint32_t chipset) {
  Generation g;
  CHECK(generation_for_chipset(chipset, &g));
  return g;
}

static const Generation kGm107 = gen(0x117);   // SM 5.0
static const Generation kGm204 = gen(0x124);   // SM 5.2
static const Generation kGp104 = gen(0x134);   // SM 6.1
static const Generation kGk110 = gen(0x0f0);   // SM 3.5: not this encoder
static const Generation kGv100 = gen(0x140);   // SM 7.0: not this encoder

static uint64_t f(const InstructionBits& i, uint32_t lo, uint32_t width) { return i.get(lo, width); }

template <typename Op>
static Sm50Status enc(const Generation& g, const Op& op, InstructionBits* out) {
  *out = InstructionBits(64);
  return Sm50Encoder(g).encode(op, out);
}
template <typename Op>
static uint64_t ok(const Generation& g, const Op& op, int line) {
  InstructionBits out(64);
  const Sm50Status status = Sm50Encoder(g).encode(op, &out);
  if (status != Sm50Status::Ok) {
    printf("FAILED line %d: encode returned %s\n", line, sm70_status_name(status));
    ++g_failed;
  }
  // Every encoded instruction must decode by the document's tables alone (NvIsaDecoder), with no bit outside them.
  if (status == Sm50Status::Ok && !nvisa_test::decodes_cleanly(g, out, line)) ++g_failed;
  if (out.bits() != 64) {
    printf("FAILED line %d: not a 64-bit instruction\n", line);
    ++g_failed;
  }
  return out.low();
}
#define OK(g, op) ok(g, op, __LINE__)
template <typename Op>
static InstructionBits okb(const Generation& g, const Op& op) {
  InstructionBits out(64);
  CHECK(Sm50Encoder(g).encode(op, &out) == Sm50Status::Ok);
  return out;
}

static const Sm70Dst R1 = Sm70Dst::r(1);
static const Sm70Src R2 = Sm70Src::r(2), R3 = Sm70Src::r(3);

static void test_fadd() {
  Sm50FAdd op;
  op.dst = R1;
  op.src0 = R2;
  op.src1 = R3;
  CHECK(OK(kGm107, op) == 0x5c58000000370201ull);
  CHECK(OK(kGp104, op) == 0x5c58000000370201ull);
  // Every modifier of the register form: RM at 40:39, FTZ 44, SAT 50, src0 neg 48 / abs 46, src1 neg 45 / abs 49.
  op.rnd = Sm70Rounding::Rm;
  op.ftz = op.saturate = true;
  op.src0 = R2.negated().absolute();
  op.src1 = R3.negated().absolute();
  InstructionBits i = okb(kGm107, op);
  CHECK(f(i, 39, 2) == 1 && f(i, 44, 1) == 1 && f(i, 50, 1) == 1 && f(i, 48, 1) == 1 && f(i, 46, 1) == 1 && f(i, 45, 1) == 1 &&
        f(i, 49, 1) == 1 && f(i, 48, 16) == (0x5c58 | 0x4 | 0x1 | 0x2));
  // A float immediate with its low 12 bits zero: the 19-bit form 0x3858, bits 30:12 at 38:20, the sign at 56.
  op = Sm50FAdd{};
  op.dst = R1;
  op.src0 = R2;
  op.src1 = Sm70Src::immediate(0x3f800000);   // 1.0
  CHECK(OK(kGm107, op) == 0x3858003f80070201ull);
  op.src1 = Sm70Src::immediate(0xbf800000);   // -1.0: the sign at 56
  CHECK(OK(kGm107, op) == (0x3858003f80070201ull | (1ull << 56)));
  // Not 20 bits: the 32-bit form 0x0800 (immediate 51:20, FTZ 55, src0 abs 54 / neg 56); no rounding, saturation or source 1 modifiers.
  op.src1 = Sm70Src::immediate(0x3f800001);
  op.ftz = true;
  CHECK(OK(kGm107, op) == 0x0883f80000170201ull);
  op.src0 = R2.negated().absolute();
  CHECK(OK(kGm107, op) == (0x0883f80000170201ull | (1ull << 56) | (1ull << 54)));
  InstructionBits out;
  op.saturate = true;
  CHECK(enc(kGm107, op, &out) == Sm50Status::BadModifier);
  op.saturate = false;
  op.rnd = Sm70Rounding::Rz;
  CHECK(enc(kGm107, op, &out) == Sm50Status::BadModifier);
  op.rnd = Sm70Rounding::Rn;
  op.src1 = op.src1.negated();
  CHECK(enc(kGm107, op, &out) == Sm50Status::BadModifier);
  // A constant buffer: c[3][0x104] = offset / 4 0x41 at 20, buffer 3 at 34; its modifiers at 45 / 49.
  op = Sm50FAdd{};
  op.dst = R1;
  op.src0 = R2;
  op.src1 = Sm70Src::cbuf(3, 0x104);
  CHECK(OK(kGm107, op) == 0x4c58000c04170201ull);
  op.src1 = Sm70Src::cbuf(31, 0xfffc).negated();
  i = okb(kGm107, op);
  CHECK(f(i, 20, 14) == 0x3fff && f(i, 34, 5) == 31 && f(i, 45, 1) == 1);
  op.src1 = Sm70Src::cbuf(3, 0x102);
  CHECK(enc(kGm107, op, &out) == Sm50Status::OutOfRange);
  op.src1 = Sm70Src::cbuf(32, 0x100);
  CHECK(enc(kGm107, op, &out) == Sm50Status::OutOfRange);
  // Operands this generation does not have.
  op.src1 = Sm70Src::ur(1);
  CHECK(enc(kGm107, op, &out) == Sm50Status::BadOperand);
  op.src1 = Sm70Src::bindless_cbuf(1, 0);
  CHECK(enc(kGm107, op, &out) == Sm50Status::BadOperand);
  op.src1 = Sm70Src::unused();
  CHECK(enc(kGm107, op, &out) == Sm50Status::BadOperand);
  op.src1 = R3.half(Sm70Swizzle::H1);
  CHECK(enc(kGm107, op, &out) == Sm50Status::BadModifier);
  op.src1 = Sm70Src::r(255);   // RZ is Zero, not R255
  CHECK(enc(kGm107, op, &out) == Sm50Status::BadRegister);
  op.src1 = Sm70Src::zero();
  CHECK(f(okb(kGm107, op), 20, 8) == 255);
  op.dst = Sm70Dst::discard();
  CHECK(f(okb(kGm107, op), 0, 8) == 255);
  op.dst = Sm70Dst::r(255);
  CHECK(enc(kGm107, op, &out) == Sm50Status::BadRegister);
  op.dst = R1;
  op.src0 = Sm70Src::immediate(1);
  CHECK(enc(kGm107, op, &out) == Sm50Status::BadOperand);
  op.src0 = R2;
  // The guard: @!P3 at 18:16 / 19.
  op.guard = Sm70Pred::p(3, true);
  CHECK(f(okb(kGm107, op), 16, 4) == 0xb);
  op.guard = Sm70Pred::p(8);
  CHECK(enc(kGm107, op, &out) == Sm50Status::BadRegister);
  op.guard = Sm70Pred::always();
  op.rnd = static_cast<Sm70Rounding>(4);
  CHECK(enc(kGm107, op, &out) == Sm50Status::OutOfRange);
  op.rnd = Sm70Rounding::Rn;
  CHECK(enc(kGk110, op, &out) == Sm50Status::WrongGeneration);
  CHECK(enc(kGv100, op, &out) == Sm50Status::WrongGeneration);
}

static void test_ffma_family() {
  Sm50FFma op;
  op.dst = Sm70Dst::r(0);
  op.src0 = Sm70Src::r(1);
  op.src1 = R2;
  op.src2 = R3;
  CHECK(OK(kGm107, op) == 0x5980018000270100ull);
  // Source 2 a constant buffer: 0x5180, c[1][8] at 38:20, source 1 moves to 46:39.
  op.src2 = Sm70Src::cbuf(1, 8);
  CHECK(OK(kGm107, op) == 0x5180010400270100ull);
  // The product's sign (48) is src0.neg ^ src1.neg, the addend's (49) src2.neg; RP 52:51, FTZ 53, DNZ 54, SAT 50.
  op.src2 = R3.negated();
  op.src0 = Sm70Src::r(1).negated();
  op.rnd = Sm70Rounding::Rp;
  op.ftz = op.dnz = op.saturate = true;
  InstructionBits i = okb(kGm107, op);
  CHECK(f(i, 48, 1) == 1 && f(i, 49, 1) == 1 && f(i, 51, 2) == 2 && f(i, 53, 1) == 1 && f(i, 54, 1) == 1 && f(i, 50, 1) == 1);
  op.src1 = R2.negated();
  CHECK(f(okb(kGm107, op), 48, 1) == 0);
  // Source 1 as immediate and constant buffer (source 2 a register).
  op = Sm50FFma{};
  op.dst = Sm70Dst::r(0);
  op.src0 = Sm70Src::r(1);
  op.src1 = Sm70Src::immediate(0x40000000);   // 2.0
  op.src2 = R3;
  i = okb(kGm107, op);
  CHECK(f(i, 48, 16) == 0x3280 && f(i, 20, 19) == 0x40000 && f(i, 39, 8) == 3);
  op.src1 = Sm70Src::immediate(0x40000000).negated();   // folded into the product's sign
  CHECK(f(okb(kGm107, op), 48, 1) == 1);
  op.src1 = Sm70Src::cbuf(2, 0x10);
  CHECK(f(okb(kGm107, op), 48, 16) == 0x4980);
  InstructionBits out;
  op.src1 = Sm70Src::immediate(0x40000001);   // FFMA has no 32-bit immediate form
  CHECK(enc(kGm107, op, &out) == Sm50Status::OutOfRange);
  op.src1 = Sm70Src::cbuf(2, 0x10);
  op.src2 = Sm70Src::cbuf(2, 0x14);
  CHECK(enc(kGm107, op, &out) == Sm50Status::BadOperand);
  op.src1 = R2;
  op.src2 = Sm70Src::immediate(0);
  CHECK(enc(kGm107, op, &out) == Sm50Status::BadOperand);
  op.src2 = R3.absolute();
  CHECK(enc(kGm107, op, &out) == Sm50Status::BadModifier);

  // DFMA: the same forms with 0x5b70 / 0x5370; rounding at 51:50.
  Sm50DFma d;
  d.dst = Sm70Dst::r(0);
  d.src0 = Sm70Src::r(2);
  d.src1 = Sm70Src::r(4);
  d.src2 = Sm70Src::r(6);
  d.rnd = Sm70Rounding::Rz;
  i = okb(kGp104, d);
  CHECK(f(i, 52, 12) == 0x5b7 && f(i, 50, 2) == 3 && f(i, 39, 8) == 6 && f(i, 20, 8) == 4);
  d.src2 = Sm70Src::cbuf(0, 0x20);
  i = okb(kGp104, d);
  CHECK(f(i, 52, 12) == 0x537 && f(i, 39, 8) == 4 && f(i, 20, 14) == 8);
  // IMAD: 0x5a00 / 0x3400 / 0x4a00 / 0x5200; signed at 48 and 53, product negate 51, addend negate 52.
  Sm50IMad m;
  m.dst = R1;
  m.src0 = R2;
  m.src1 = R3;
  m.src2 = Sm70Src::r(4);
  m.is_signed = true;
  i = okb(kGm107, m);
  CHECK(i.low() == (0x5a00000000370201ull | (4ull << 39) | (1ull << 48) | (1ull << 53)));
  m.src0 = R2.negated();
  m.src2 = Sm70Src::r(4).negated();
  m.is_signed = false;
  i = okb(kGm107, m);
  CHECK(f(i, 51, 1) == 1 && f(i, 52, 1) == 1 && f(i, 48, 1) == 0 && f(i, 53, 1) == 0);
  m.src1 = Sm70Src::immediate(0xfffffff0);   // -16 fits 20 bits
  i = okb(kGm107, m);
  CHECK(f(i, 57, 7) == (0x3400u >> 9) && f(i, 51, 2) == 3 && f(i, 20, 19) == 0x7fff0 && f(i, 56, 1) == 1);
  m.src1 = Sm70Src::immediate(0x00100000);
  CHECK(enc(kGm107, m, &out) == Sm50Status::OutOfRange);
}

static void test_float_misc() {
  InstructionBits out;
  // FMUL: register form, then the 32-bit immediate form 0x1e00 (FTZ 53, DNZ 54, SAT 55) which has no product sign.
  Sm50FMul mul;
  mul.dst = R1;
  mul.src0 = R2.negated();
  mul.src1 = R3;
  mul.rnd = Sm70Rounding::Rz;
  InstructionBits i = okb(kGm107, mul);
  CHECK(f(i, 48, 1) == 1 && f(i, 39, 2) == 3 && f(i, 41, 3) == 0 && (f(i, 48, 16) & ~1u) == 0x5c68);
  mul.src0 = R2;
  mul.rnd = Sm70Rounding::Rn;
  mul.src1 = Sm70Src::immediate(0x3f800001);
  mul.saturate = mul.ftz = true;
  i = okb(kGm107, mul);
  CHECK(f(i, 20, 32) == 0x3f800001 && f(i, 53, 1) == 1 && f(i, 55, 1) == 1 && f(i, 54, 1) == 0 && f(i, 56, 8) == 0x1e);
  mul.src1 = Sm70Src::immediate(0x3f800001).negated();
  CHECK(enc(kGm107, mul, &out) == Sm50Status::BadModifier);
  mul.src1 = R3.absolute();
  CHECK(enc(kGm107, mul, &out) == Sm50Status::BadModifier);

  Sm50FMnMx mn;
  mn.dst = R1;
  mn.src0 = R2;
  mn.src1 = R3;
  CHECK(OK(kGm107, mn) == 0x5c60038000370201ull);
  mn.min = Sm70Pred::never();
  mn.ftz = true;
  i = okb(kGm107, mn);
  CHECK(f(i, 42, 1) == 1 && f(i, 39, 3) == 7 && f(i, 44, 1) == 1);

  Sm50Rro rro;
  rro.dst = R1;
  rro.src = R3.negated();
  rro.op = Sm50RroOp::Exp2;
  i = okb(kGm107, rro);
  CHECK(f(i, 48, 16) == 0x5c90 && f(i, 39, 1) == 1 && f(i, 45, 1) == 1 && f(i, 8, 8) == 0);
  rro.op = static_cast<Sm50RroOp>(2);
  CHECK(enc(kGm107, rro, &out) == Sm50Status::OutOfRange);

  Sm50MuFu mufu;
  mufu.dst = R1;
  mufu.src = R2.negated().absolute();
  CHECK(OK(kGm107, mufu) == 0x5081400000470201ull);
  mufu.src = R2;
  mufu.op = Sm70MuFuOp::Sqrt;
  CHECK(enc(kGm107, mufu, &out) == Sm50Status::WrongGeneration);   // from SM 5.2
  CHECK(f(okb(kGm204, mufu), 20, 4) == 8);
  mufu.op = Sm70MuFuOp::Tanh;
  CHECK(enc(kGp104, mufu, &out) == Sm50Status::WrongGeneration);
  mufu.op = Sm70MuFuOp::Rsq64H;
  CHECK(f(okb(kGp104, mufu), 20, 4) == 7);
  mufu.src = Sm70Src::cbuf(0, 0);
  CHECK(enc(kGp104, mufu, &out) == Sm50Status::BadOperand);

  // FSET: BF result (52), cmp 51:48, the accumulate predicate 41:39; src1 neg is at 53 in the register form and at 6 in the constant form.
  Sm50FSet set;
  set.dst = R1;
  set.src0 = R2.negated().absolute();
  set.src1 = R3.negated().absolute();
  set.cmp = Sm70FloatCmp::UnordNe;
  set.ftz = true;
  i = okb(kGm107, set);
  CHECK(f(i, 52, 1) == 1 && f(i, 48, 4) == 0xd && f(i, 53, 1) == 1 && f(i, 44, 1) == 1 && f(i, 54, 1) == 1 && f(i, 43, 1) == 1 &&
        f(i, 55, 1) == 1 && f(i, 39, 3) == 7 && f(i, 59, 5) == (0x5800u >> 11));
  set.src1 = Sm70Src::cbuf(1, 4).absolute();
  i = okb(kGm107, set);
  CHECK(f(i, 44, 1) == 1 && f(i, 53, 1) == 0 && f(i, 59, 5) == (0x4800u >> 11) && f(i, 0, 8) == 1);
  set.src1 = Sm70Src::cbuf(1, 4).negated();   // its negate bit (6) lies inside the destination
  CHECK(enc(kGm107, set, &out) == Sm50Status::BadModifier);
  set.cmp = static_cast<Sm70FloatCmp>(0);
  CHECK(enc(kGm107, set, &out) == Sm50Status::OutOfRange);

  Sm50FSetP setp;
  setp.dst = 1;
  setp.src0 = R2;
  setp.src1 = R3;
  setp.cmp = Sm70FloatCmp::OrdLt;
  CHECK(OK(kGm107, setp) == 0x5bb103800037020full);
  setp.src0 = R2.negated().absolute();
  setp.src1 = R3.negated().absolute();
  setp.set_op = Sm70PredSetOp::Xor;
  setp.accum = Sm70Pred::p(2, true);
  setp.ftz = true;
  i = okb(kGm107, setp);
  CHECK(f(i, 7, 1) == 1 && f(i, 43, 1) == 1 && f(i, 6, 1) == 1 && f(i, 44, 1) == 1 && f(i, 45, 2) == 2 && f(i, 39, 4) == 0xa &&
        f(i, 47, 1) == 1);
  setp.dst = 8;
  CHECK(enc(kGm107, setp, &out) == Sm50Status::BadRegister);
  setp.dst = 1;
  setp.set_op = static_cast<Sm70PredSetOp>(3);
  CHECK(enc(kGm107, setp, &out) == Sm50Status::OutOfRange);

  Sm50FSwzAdd swz;
  swz.dst = R1;
  swz.src0 = R2;
  swz.src1 = R3;
  swz.ops[0] = Sm50SwzOp::SubLeft;
  swz.ops[3] = Sm50SwzOp::MoveLeft;
  swz.non_divergent = true;
  swz.rnd = Sm70Rounding::Rm;
  i = okb(kGm107, swz);
  CHECK(f(i, 48, 16) == 0x50f8 && f(i, 28, 2) == 1 && f(i, 30, 2) == 0 && f(i, 34, 2) == 3 && f(i, 38, 1) == 1 && f(i, 39, 2) == 1);
  swz.src1 = Sm70Src::immediate(0);
  CHECK(enc(kGm107, swz, &out) == Sm50Status::BadOperand);
  swz.src1 = R3.negated();
  CHECK(enc(kGm107, swz, &out) == Sm50Status::BadModifier);
}

static void test_double() {
  InstructionBits out;
  Sm50DAdd add;
  add.dst = Sm70Dst::r(4);
  add.src0 = Sm70Src::r(2).absolute();
  add.src1 = Sm70Src::immediate(0x3ff00000);   // 1.0: its high word
  InstructionBits i = okb(kGm107, add);
  CHECK(f(i, 48, 16) == 0x3870 && f(i, 20, 19) == 0x3ff00 && f(i, 46, 1) == 1);
  add.src1 = Sm70Src::immediate(0x3ff00001);
  CHECK(enc(kGm107, add, &out) == Sm50Status::OutOfRange);   // no 32-bit form for doubles

  Sm50DMul mul;
  mul.dst = Sm70Dst::r(4);
  mul.src0 = Sm70Src::r(2).negated();
  mul.src1 = Sm70Src::cbuf(0, 8);
  i = okb(kGm107, mul);
  CHECK(f(i, 48, 1) == 1 && (f(i, 48, 16) & ~1u) == 0x4c80);
  mul.src1 = Sm70Src::cbuf(0, 8).absolute();
  CHECK(enc(kGm107, mul, &out) == Sm50Status::BadModifier);

  Sm50DMnMx mn;
  mn.dst = Sm70Dst::r(4);
  mn.src0 = Sm70Src::r(2);
  mn.src1 = Sm70Src::r(6).negated();
  mn.min = Sm70Pred::p(1);
  i = okb(kGm107, mn);
  CHECK(f(i, 48, 16) == 0x5c50 && f(i, 45, 1) == 1 && f(i, 39, 3) == 1);

  Sm50DSetP setp;
  setp.dst = 2;
  setp.src0 = Sm70Src::r(2).absolute();
  setp.src1 = Sm70Src::cbuf(1, 0x10).negated();
  setp.cmp = Sm70FloatCmp::IsNan;
  i = okb(kGm107, setp);
  CHECK(f(i, 48, 4) == 8 && f(i, 52, 12) == (0x4b80u >> 4) && f(i, 3, 3) == 2 && f(i, 0, 3) == 7 && f(i, 7, 1) == 1 && f(i, 6, 1) == 1 &&
        f(i, 20, 14) == 4 && f(i, 34, 5) == 1);
}

static void test_integer() {
  InstructionBits out;
  // IADD: the 32-bit immediate form 0x1c00 (immediate 51:20, carry out 52), the 19-bit form for values that sign-extend from 20 bits.
  Sm50IAdd2 add;
  add.dst = R1;
  add.src0 = R2;
  add.src1 = Sm70Src::immediate(0x12345678);
  CHECK(OK(kGm107, add) == 0x1c01234567870201ull);
  add.carry_out = true;
  CHECK(OK(kGm107, add) == (0x1c01234567870201ull | (1ull << 52)));
  add.carry_out = false;
  add.src1 = Sm70Src::immediate(0xfffffffb);   // -5
  CHECK(OK(kGm107, add) == 0x3910007fffb70201ull);
  add.src1 = Sm70Src::immediate(0x0007ffff);   // the largest positive 20-bit value
  CHECK(f(okb(kGm107, add), 48, 16) == 0x3810);
  add.src1 = Sm70Src::immediate(0x00080000);   // 2^19: needs 21 bits as a signed value
  CHECK(f(okb(kGm107, add), 56, 8) == 0x1c);
  add.src1 = R3.negated();
  add.src0 = R2.negated();
  InstructionBits i = okb(kGm107, add);
  CHECK(f(i, 48, 1) == 1 && f(i, 49, 1) == 1 && f(i, 43, 1) == 0);
  add.src1 = Sm70Src::immediate(0x12345678).negated();
  CHECK(enc(kGm107, add, &out) == Sm50Status::BadModifier);
  add.src1 = R3.absolute();
  CHECK(enc(kGm107, add, &out) == Sm50Status::BadModifier);
  // IADD.X: bitwise not, bit 43 (bit 53 in the 32-bit form).
  add.extended = true;
  add.carry_out = true;
  add.src0 = R2;
  add.src1 = R3;
  i = okb(kGm107, add);
  CHECK(f(i, 43, 1) == 1 && f(i, 47, 1) == 1 && f(i, 48, 16) == 0x5c10);
  add.src1 = Sm70Src::immediate(0x80000000);
  add.src0 = R2.negated();
  i = okb(kGm107, add);
  CHECK(f(i, 53, 1) == 1 && f(i, 52, 1) == 1 && f(i, 56, 1) == 1 && f(i, 20, 32) == 0x80000000);

  // IMUL32I: opcode 0x1fc0, and its signedness bits (54, 55) override the opcode's.
  Sm50IMul mul;
  mul.dst = R1;
  mul.src0 = R2;
  mul.src1 = Sm70Src::immediate(0x00100000);
  mul.src0_signed = true;
  CHECK(OK(kGm107, mul) == 0x1f40010000070201ull);
  mul.src1 = R3;
  mul.high = true;
  mul.src1_signed = true;
  i = okb(kGm107, mul);
  CHECK(f(i, 48, 16) == 0x5c38 && f(i, 39, 3) == 7);
  mul.src1 = R3.negated();
  CHECK(enc(kGm107, mul, &out) == Sm50Status::BadModifier);

  Sm50IMnMx mn;
  mn.dst = R1;
  mn.src0 = R2;
  mn.src1 = Sm70Src::cbuf(0, 4);
  mn.is_signed = true;
  i = okb(kGm107, mn);
  CHECK(f(i, 48, 16) == 0x4c21 && f(i, 39, 3) == 7 && f(i, 47, 1) == 0);

  Sm50ISetP isetp;
  isetp.dst = 0;
  isetp.src0 = Sm70Src::r(4);
  isetp.src1 = Sm70Src::immediate(0x10);
  isetp.cmp = Sm70IntCmp::Ge;
  CHECK(OK(kGm107, isetp) == 0x366c038001070407ull);
  isetp.is_signed = true;
  isetp.ex = true;
  isetp.set_op = Sm70PredSetOp::Or;
  i = okb(kGm107, isetp);
  CHECK(f(i, 48, 1) == 1 && f(i, 43, 1) == 1 && f(i, 45, 2) == 1);
  isetp.cmp = static_cast<Sm70IntCmp>(8);
  CHECK(enc(kGm107, isetp, &out) == Sm50Status::OutOfRange);

  // LOP: the register form (op 42:41, not bits 39 / 40, the unused predicate 7 at 50:48) and LOP32I (op 54:53, nots 55 / 56).
  Sm50Lop2 lop;
  lop.dst = R1;
  lop.src0 = R2;
  lop.src1 = R3.negated();
  lop.op = Sm50LogicOp::Xor;
  CHECK(OK(kGm107, lop) == 0x5c47050000370201ull);
  lop.src0 = R2.negated();
  lop.src1 = Sm70Src::immediate(0xff00ff00);
  lop.op = Sm50LogicOp::And;
  CHECK(OK(kGm107, lop) == 0x048ff00ff0070201ull);
  lop.src1 = Sm70Src::immediate(0xff00ff00).negated();
  lop.op = Sm50LogicOp::Or;
  i = okb(kGm107, lop);
  CHECK(f(i, 56, 1) == 1 && f(i, 53, 2) == 1);
  lop.op = Sm50LogicOp::PassB;
  CHECK(enc(kGm107, lop, &out) == Sm50Status::BadOperand);   // not encodable in LOP32I
  lop.src1 = Sm70Src::immediate(0x5).negated();               // the 19-bit form has no not for its immediate
  CHECK(enc(kGm107, lop, &out) == Sm50Status::BadModifier);
  lop.src1 = Sm70Src::immediate(0x5);
  i = okb(kGm107, lop);
  CHECK(f(i, 41, 2) == 3 && f(i, 39, 1) == 1 && (f(i, 48, 16) & ~7u) == 0x3840);

  Sm50PopC popc;
  popc.dst = R1;
  popc.src = Sm70Src::immediate(0x7).negated();
  i = okb(kGm107, popc);
  CHECK(f(i, 48, 16) == 0x3808 && f(i, 40, 1) == 1 && f(i, 20, 19) == 7);
  popc.src = Sm70Src::cbuf(0, 0).negated();
  CHECK(f(okb(kGm107, popc), 40, 1) == 1);
  popc.src = R3.absolute();
  CHECK(enc(kGm107, popc, &out) == Sm50Status::BadModifier);

  Sm50Flo flo;
  flo.dst = R1;
  flo.src = R3.negated();
  flo.is_signed = true;
  flo.return_shift_amount = true;
  i = okb(kGm107, flo);
  CHECK(f(i, 48, 16) == 0x5c31 && f(i, 40, 1) == 1 && f(i, 41, 1) == 1);

  Sm50Bfe bfe;
  bfe.dst = R1;
  bfe.base = R2;
  bfe.range = Sm70Src::immediate(0x0808);
  bfe.is_signed = bfe.reverse = true;
  i = okb(kGm107, bfe);
  CHECK(f(i, 48, 16) == 0x3801 && f(i, 40, 1) == 1 && f(i, 20, 19) == 0x808);
  bfe.range = Sm70Src::immediate(0x10000);
  CHECK(enc(kGm107, bfe, &out) == Sm50Status::OutOfRange);

  // SHF.R.U64 R1, R2, 5, R3: 0x38f8, type 2 at 38:37, high at 46:39.
  Sm50Shf shf;
  shf.dst = R1;
  shf.low = R2;
  shf.high = R3;
  shf.shift = Sm70Src::immediate(5);
  shf.type = Sm70ShfType::U64;
  shf.right = true;
  CHECK(OK(kGm107, shf) == 0x38f801c000570201ull);
  shf.right = false;
  shf.shift = Sm70Src::r(4);
  shf.type = Sm70ShfType::I64;
  shf.wrap = true;
  shf.dst_high = true;
  i = okb(kGm107, shf);
  CHECK(f(i, 48, 16) == 0x5bfc /* 0x5bf8 with wrap (50); dst_high only counts to the right */ && f(i, 37, 2) == 3);
  shf.wrap = false;
  shf.right = true;
  i = okb(kGm107, shf);
  CHECK(f(i, 48, 1) == 1 && (f(i, 48, 16) & ~1u) == 0x5cf8);
  shf.shift = Sm70Src::cbuf(0, 0);
  CHECK(enc(kGm107, shf, &out) == Sm50Status::BadOperand);   // no constant-buffer form

  Sm50Shl shl;
  shl.dst = R1;
  shl.src = R2;
  shl.shift = Sm70Src::immediate(31);
  shl.wrap = true;
  i = okb(kGm107, shl);
  CHECK(f(i, 48, 16) == 0x3848 && f(i, 39, 1) == 1 && f(i, 20, 19) == 31);
  Sm50Shr shr;
  shr.dst = R1;
  shr.src = R2;
  shr.shift = Sm70Src::cbuf(2, 0x40);
  shr.is_signed = true;
  i = okb(kGm107, shr);
  CHECK(f(i, 48, 16) == 0x4c29 && f(i, 20, 14) == 0x10 && f(i, 34, 5) == 2);
  shr.src = R2.negated();
  CHECK(enc(kGm107, shr, &out) == Sm50Status::BadModifier);
}

static void test_conversions_moves() {
  InstructionBits out;
  Sm50I2F i2f;
  i2f.dst = R1;
  i2f.src = R2.negated();
  CHECK(OK(kGm107, i2f) == 0x5cb8200000272a01ull);
  i2f.src_type = Sm50IntType::U16;
  i2f.dst_type = Sm50FloatType::F64;
  i2f.src = R2;
  InstructionBits i = okb(kGm107, i2f);
  CHECK(f(i, 8, 2) == 3 && f(i, 10, 2) == 1 && f(i, 13, 1) == 0);
  i2f.src = R2.absolute();
  CHECK(enc(kGm107, i2f, &out) == Sm50Status::BadModifier);
  i2f.src = R2;
  i2f.dst_type = static_cast<Sm50FloatType>(0);
  CHECK(enc(kGm107, i2f, &out) == Sm50Status::OutOfRange);

  Sm50F2I f2i;
  f2i.dst = R1;
  f2i.src = R2.half(Sm70Swizzle::H1);
  f2i.src_type = Sm50FloatType::F16;
  CHECK(OK(kGm107, f2i) == 0x5cb0038000271601ull);
  f2i.src_type = Sm50FloatType::F32;
  CHECK(enc(kGm107, f2i, &out) == Sm50Status::BadModifier);   // only an F16 source has halves
  f2i.src = Sm70Src::immediate(0x3f800000);
  f2i.dst_type = Sm50IntType::U64;
  i = okb(kGm107, f2i);
  CHECK(f(i, 48, 16) == 0x38b0 && f(i, 20, 19) == 0x3f800 && f(i, 8, 2) == 3 && f(i, 12, 1) == 0);

  Sm50F2F f2f;
  f2f.dst = R1;
  f2f.src = Sm70Src::cbuf(0, 4).negated().absolute();
  f2f.dst_type = Sm50FloatType::F16;
  f2f.src_type = Sm50FloatType::F64;
  f2f.integer_rnd = true;
  f2f.rnd = Sm70Rounding::Rp;
  f2f.ftz = true;
  i = okb(kGm107, f2f);
  CHECK(f(i, 48, 16) == 0x4caa /* 0x4ca8 with abs (49) */ && f(i, 45, 1) == 1 && f(i, 49, 1) == 1 && f(i, 8, 2) == 1 && f(i, 10, 2) == 3 && f(i, 42, 1) == 1 &&
        f(i, 39, 2) == 2 && f(i, 44, 1) == 1);
  f2f.src = Sm70Src::immediate(0x3f800000);   // the table gives F2F a signed 20-bit immediate: 1.0f does not sign-extend
  CHECK(enc(kGm107, f2f, &out) == Sm50Status::OutOfRange);
  f2f.src = R2.half(Sm70Swizzle::H1);
  f2f.src_type = Sm50FloatType::F16;
  CHECK(f(okb(kGm107, f2f), 41, 1) == 1);

  Sm50I2I i2i;
  i2i.dst = R1;
  i2i.src = R2;
  i2i.src_type = Sm50IntType::S8;
  i2i.dst_type = Sm50IntType::U32;
  i2i.neg = i2i.abs = i2i.saturate = true;
  i = okb(kGm107, i2i);
  CHECK(f(i, 48, 16) == 0x5ce6 /* 0x5ce0 with abs (49) and saturate (50) */ && f(i, 45, 1) == 1 && f(i, 8, 2) == 2 &&
        f(i, 10, 2) == 0 && f(i, 12, 1) == 0 && f(i, 13, 1) == 1);
  i2i.src = R2.negated();
  CHECK(enc(kGm107, i2i, &out) == Sm50Status::BadModifier);

  Sm50Mov mov;
  mov.dst = R1;
  mov.src = Sm70Src::immediate(0x12345678);
  CHECK(OK(kGm107, mov) == 0x010123456787f001ull);
  mov.src = Sm70Src::immediate(1);   // every immediate takes the 32-bit form
  CHECK(f(okb(kGm107, mov), 48, 16) == 0x0100);
  mov.src = R2;
  CHECK(OK(kGm107, mov) == 0x5c98078000270001ull);
  mov.src = Sm70Src::cbuf(4, 0x20);
  mov.quad_lanes = 0x3;
  i = okb(kGm107, mov);
  CHECK(f(i, 48, 16) == 0x4c98 && f(i, 39, 4) == 3 && f(i, 34, 5) == 4);
  mov.quad_lanes = 0x10;
  CHECK(enc(kGm107, mov, &out) == Sm50Status::OutOfRange);

  Sm50Prmt prmt;
  prmt.dst = R1;
  prmt.src0 = R2;
  prmt.src1 = R3;
  prmt.sel = Sm70Src::immediate(0x3210);
  prmt.mode = Sm50PrmtMode::Replicate16;
  i = okb(kGm107, prmt);
  CHECK(f(i, 48, 16) == 0x36c6 && f(i, 39, 8) == 3 && f(i, 20, 19) == 0x3210);
  prmt.mode = static_cast<Sm50PrmtMode>(7);
  CHECK(enc(kGm107, prmt, &out) == Sm50Status::OutOfRange);

  Sm50Sel sel;
  sel.dst = R1;
  sel.src0 = R2;
  sel.src1 = R3;
  sel.cond = Sm70Pred::p(2, true);
  i = okb(kGm107, sel);
  CHECK(f(i, 48, 16) == 0x5ca0 && f(i, 39, 4) == 0xa);

  Sm50Shfl shfl;
  shfl.dst = R1;
  shfl.src = R2;
  shfl.lane = Sm70Src::immediate(1);
  shfl.c = Sm70Src::immediate(0x1f);
  shfl.op = Sm50ShflOp::Bfly;
  CHECK(OK(kGm107, shfl) == 0xef17007cf0170201ull);
  shfl.lane = R3;
  shfl.c = Sm70Src::r(4);
  shfl.in_bounds = 1;
  i = okb(kGm107, shfl);
  CHECK(f(i, 28, 2) == 0 && f(i, 20, 8) == 3 && f(i, 39, 8) == 4 && f(i, 48, 3) == 1);
  shfl.lane = Sm70Src::immediate(32);
  CHECK(enc(kGm107, shfl, &out) == Sm50Status::OutOfRange);
  shfl.lane = R3;
  shfl.c = Sm70Src::immediate(0x2000);
  CHECK(enc(kGm107, shfl, &out) == Sm50Status::OutOfRange);
  shfl.c = Sm70Src::cbuf(0, 0);
  CHECK(enc(kGm107, shfl, &out) == Sm50Status::BadOperand);

  Sm50PSetP psetp;
  psetp.dst0 = 1;
  psetp.dst1 = 2;
  psetp.src0 = Sm70Pred::p(3);
  psetp.src1 = Sm70Pred::p(4, true);
  psetp.src2 = Sm70Pred::p(5);
  psetp.op1 = Sm70PredSetOp::Or;
  CHECK(OK(kGm107, psetp) == 0x509022818007300aull);
  psetp.src2 = Sm70Pred::p(9);
  CHECK(enc(kGm107, psetp, &out) == Sm50Status::BadRegister);
}

static void test_control() {
  InstructionBits out;
  Sm50Branch bra;
  bra.offset = 0x18;
  CHECK(OK(kGm107, bra) == 0xe24000000187000full);
  bra.offset = -8;
  CHECK(OK(kGm107, bra) == 0xe2400fffff87000full);
  // The same field as set_branch_offset (6.4: target - (branch + 8) at 43:20): a branch at 0x28 to 0x20.
  bra.offset = 0;
  InstructionBits i = okb(kGm107, bra);
  CHECK(set_branch_offset(i, kGm107, BranchKind::Bra, 0x28, 0x20));
  bra.offset = -0x10;
  CHECK(i.low() == OK(kGm107, bra));
  bra.offset = 4;
  CHECK(enc(kGm107, bra, &out) == Sm50Status::OutOfRange);
  bra.offset = 0x800000;
  CHECK(enc(kGm107, bra, &out) == Sm50Status::OutOfRange);
  bra.offset = -0x800000;
  CHECK(f(okb(kGm107, bra), 20, 24) == 0x800000);
  bra.guard = Sm70Pred::p(0, true);
  bra.offset = 8;
  CHECK(f(okb(kGm107, bra), 16, 4) == 8);
  // SSY, PBK and PCNT: their opcodes, and no predicate.
  bra.op = Sm50BranchOp::Ssy;
  CHECK(enc(kGm107, bra, &out) == Sm50Status::BadOperand);
  bra.guard = Sm70Pred::always();
  CHECK(OK(kGm107, bra) == 0xe29000000087000full);
  bra.op = Sm50BranchOp::PBk;
  CHECK(f(okb(kGm107, bra), 48, 16) == 0xe2a0);
  bra.op = Sm50BranchOp::PCnt;
  CHECK(f(okb(kGm107, bra), 48, 16) == 0xe2b0);
  bra.op = static_cast<Sm50BranchOp>(4);
  CHECK(enc(kGm107, bra, &out) == Sm50Status::OutOfRange);

  Sm50Flow flow;
  CHECK(OK(kGm107, flow) == 0xe30000000007000full);
  flow.op = Sm50FlowOp::Kill;
  flow.guard = Sm70Pred::p(1);
  CHECK(OK(kGp104, flow) == 0xe33000000001000full);
  flow.guard = Sm70Pred::always();
  flow.op = Sm50FlowOp::Sync;
  CHECK(OK(kGm107, flow) == 0xf0f800000007000full);
  flow.op = Sm50FlowOp::Brk;
  CHECK(OK(kGm107, flow) == 0xe34000000007000full);
  flow.op = Sm50FlowOp::Cont;
  CHECK(OK(kGm107, flow) == 0xe35000000007000full);
  flow.op = static_cast<Sm50FlowOp>(5);
  CHECK(enc(kGm107, flow, &out) == Sm50Status::OutOfRange);
  CHECK(OK(kGm107, Sm50Nop{}) == 0x50b0000000070f00ull);

  // BAR.SYNC 0 as NAK writes it; the codegen forms.
  Sm50Bar bar;
  CHECK(OK(kGm107, bar) == 0xf0a803800007ff00ull);
  bar.op = Sm50BarOp::Arrive;
  bar.id = Sm70Src::immediate(3);
  bar.count = Sm70Src::r(4);
  CHECK(OK(kGm107, bar) == 0xf0a80b8100470300ull);
  bar.op = Sm50BarOp::RedPopc;
  bar.pred = Sm70Pred::p(1, true);
  bar.id = Sm70Src::r(5);
  bar.count = Sm70Src::immediate(64);
  CHECK(OK(kGm107, bar) == 0xf0a8148204070500ull);
  bar.op = Sm50BarOp::RedOr;
  CHECK(f(okb(kGm107, bar), 32, 7) == 0x12);
  bar.op = Sm50BarOp::RedAnd;
  CHECK(f(okb(kGm107, bar), 32, 7) == 0x0a);
  bar.count = Sm70Src::immediate(0x1000);
  CHECK(enc(kGm107, bar, &out) == Sm50Status::OutOfRange);
  bar.count = Sm70Src::cbuf(0, 0);
  CHECK(enc(kGm107, bar, &out) == Sm50Status::BadOperand);
  bar.count = Sm70Src::unused();
  bar.id = Sm70Src::immediate(16);
  CHECK(enc(kGm107, bar, &out) == Sm50Status::OutOfRange);
  bar.id = Sm70Src::r(5).negated();
  CHECK(enc(kGm107, bar, &out) == Sm50Status::BadModifier);
  bar.id = Sm70Src::unused();
  bar.op = Sm50BarOp::Sync;
  CHECK(enc(kGm107, bar, &out) == Sm50Status::BadOperand);   // a predicate on a plain sync
  bar.pred = Sm70Pred::always();
  bar.count = Sm70Src::immediate(32);   // BAR.SYNC 0, 32: the codegen form, id 0 as an immediate
  i = okb(kGm107, bar);
  CHECK(f(i, 32, 8) == 0x80 && f(i, 43, 1) == 1 && f(i, 20, 12) == 32 && f(i, 44, 1) == 1 && f(i, 39, 3) == 7);
  bar.op = static_cast<Sm50BarOp>(5);
  CHECK(enc(kGm107, bar, &out) == Sm50Status::OutOfRange);

  Sm50Vote vote;
  vote.ballot = R1;
  vote.vote = 2;
  vote.pred = Sm70Pred::p(3, true);
  vote.op = Sm50VoteOp::Any;
  CHECK(OK(kGm107, vote) == 0x50d9458000070001ull);
  vote.ballot = Sm70Dst::discard();
  vote.vote = kSm70True;
  i = okb(kGm107, vote);
  CHECK(f(i, 0, 8) == 255 && f(i, 45, 3) == 7);
  vote.op = static_cast<Sm50VoteOp>(3);
  CHECK(enc(kGm107, vote, &out) == Sm50Status::OutOfRange);
  CHECK(enc(kGk110, Sm50Nop{}, &out) == Sm50Status::WrongGeneration);
}

// A refused encode leaves the caller's instruction as it was.
static void test_refusal_leaves_output() {
  InstructionBits i(64);
  CHECK(i.set(0, 64, 0x1234));
  Sm50FAdd op;
  op.src0 = R2;
  op.src1 = Sm70Src::cbuf(0, 2);
  CHECK(Sm50Encoder(kGm107).encode(op, &i) == Sm50Status::OutOfRange);
  CHECK(i.low() == 0x1234);
  CHECK(Sm50Encoder(kGv100).encode(op, &i) == Sm50Status::WrongGeneration);
  CHECK(i.low() == 0x1234);
}

int main() {
  test_fadd();
  test_ffma_family();
  test_float_misc();
  test_double();
  test_integer();
  test_conversions_moves();
  test_control();
  test_refusal_leaves_output();
  if (g_failed) {
    printf("NvIsaSm50EncoderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvIsaSm50EncoderTest: all passed\n");
  return 0;
}
