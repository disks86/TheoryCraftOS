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

// Host test of the SM 7.0+ encoder (NvIsaSm70Encoder.hpp): the operand forms of docs/Hardware/Nvidia/ShaderIsa.md 6.5, the ALU, conversion,
// control and memory instructions of ShaderIsa.Sm70Volta.md, per generation (Volta, Turing, Ampere, Hopper, Blackwell A and B). The expected
// words are worked out by hand from the tables (whole instruction words where every field is known, fields otherwise); the control fields
// 125:105 are not part of an encoder's output and stay zero. Every refusal path is tried: wrong generation, bad register numbers, modifiers
// that cannot be encoded, operand kinds a slot does not take, values that do not fit.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaFraming.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Encoder.hpp"
#include "FakeNvIsaDecodeCheck.hpp"

using namespace hardware::nv_isa;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static Generation gen(uint32_t chipset) {
  Generation g;
  CHECK(generation_for_chipset(chipset, &g));
  return g;
}

static const Generation kVolta = gen(0x140);      // SM 7.0, no uniform datapath
static const Generation kTuring = gen(0x162);     // SM 7.5
static const Generation kAmpere = gen(0x172);     // SM 8.6
static const Generation kHopper = gen(0x180);     // SM 9.0
static const Generation kBlackwellA = gen(0x1a0); // SM 10.0
static const Generation kBlackwellB = gen(0x1b0); // SM 12.0

static uint64_t f(const InstructionBits& i, uint32_t lo, uint32_t width) { return i.get(lo, width); }

// Encodes and checks the status; the instruction is cleared first so a failed encode leaves an empty word.
template <typename Op>
static Sm70Status enc(const Generation& g, const Op& op, InstructionBits* out) {
  *out = InstructionBits(128);
  return Sm70Encoder(g).encode(op, out);
}
template <typename Op>
static InstructionBits ok(const Generation& g, const Op& op, int line) {
  InstructionBits out(128);
  const Sm70Status status = Sm70Encoder(g).encode(op, &out);
  if (status != Sm70Status::Ok) {
    printf("FAILED line %d: encode returned %s\n", line, sm70_status_name(status));
    ++g_failed;
  }
  if (out.overlapped()) {
    printf("FAILED line %d: a field was written twice\n", line);
    ++g_failed;
  }
  // Every encoded instruction must decode by the document's tables alone (NvIsaDecoder), with no bit outside them.
  if (status == Sm70Status::Ok && !nvisa_test::decodes_cleanly(g, out, line)) ++g_failed;
  return out;
}
#define OK(g, op) ok(g, op, __LINE__)

static void test_alu_forms() {
  // Form 1, all registers: FFMA R1, R2, R3, R4 (opcode 0x023 | 1 << 9).
  Sm70FFma ffma;
  ffma.dst = Sm70Dst::r(1);
  ffma.src0 = Sm70Src::r(2);
  ffma.src1 = Sm70Src::r(3);
  ffma.src2 = Sm70Src::r(4);
  InstructionBits i = OK(kVolta, ffma);
  CHECK(i.low() == 0x0000000302017223ull && i.high() == 0x4);
  // Modifiers: -|R2| (abs 73, neg 72), -R3 (63), |R4| (74).
  ffma.src0 = Sm70Src::r(2).negated().absolute();
  ffma.src1 = Sm70Src::r(3).negated();
  ffma.src2 = Sm70Src::r(4).absolute();
  i = OK(kVolta, ffma);
  CHECK(f(i, 72, 1) == 1 && f(i, 73, 1) == 1 && f(i, 63, 1) == 1 && f(i, 62, 1) == 0 && f(i, 74, 1) == 1 && f(i, 75, 1) == 0);
  // Form 2: source 2 immediate takes 63:32, source 1 moves to 71:64 with source 2's modifier bits (74, 75).
  ffma.src0 = Sm70Src::r(2);
  ffma.src1 = Sm70Src::r(3).negated();
  ffma.src2 = Sm70Src::immediate(0x3f800000);
  i = OK(kVolta, ffma);
  CHECK(f(i, 9, 3) == 2 && f(i, 32, 32) == 0x3f800000 && f(i, 64, 8) == 3 && f(i, 75, 1) == 1 && f(i, 63, 1) == 0);
  // Form 3: source 2 a constant buffer c[3][0x104]: offset 53:38, index 58:54.
  ffma.src1 = Sm70Src::r(3);
  ffma.src2 = Sm70Src::cbuf(3, 0x104).negated();
  i = OK(kVolta, ffma);
  CHECK(f(i, 9, 3) == 3 && f(i, 38, 16) == 0x104 && f(i, 54, 5) == 3 && f(i, 63, 1) == 1 && f(i, 64, 8) == 3 && f(i, 91, 1) == 0);
  // Form 4 and 5: source 1 immediate or constant buffer, source 2 stays in 71:64.
  ffma.src1 = Sm70Src::immediate(0x40000000);
  ffma.src2 = Sm70Src::r(4);
  i = OK(kVolta, ffma);
  CHECK(f(i, 9, 3) == 4 && f(i, 32, 32) == 0x40000000 && f(i, 64, 8) == 4);
  ffma.src1 = Sm70Src::cbuf(0, 0x160);
  i = OK(kVolta, ffma);
  CHECK(f(i, 9, 3) == 5 && f(i, 38, 16) == 0x160 && f(i, 64, 8) == 4);
  // Forms 6 and 7: a uniform register (bit 91), Turing and later.
  ffma.src1 = Sm70Src::ur(5);
  i = OK(kTuring, ffma);
  CHECK(f(i, 9, 3) == 6 && f(i, 32, 6) == 5 && f(i, 91, 1) == 1 && f(i, 64, 8) == 4);
  ffma.src1 = Sm70Src::r(3);
  ffma.src2 = Sm70Src::ur(62);
  i = OK(kTuring, ffma);
  CHECK(f(i, 9, 3) == 7 && f(i, 32, 6) == 62 && f(i, 64, 8) == 3);
  // From SM 10.0 the uniform register field is 8 bits (UR79 is the last).
  ffma.src2 = Sm70Src::ur(79);
  i = OK(kBlackwellA, ffma);
  CHECK(f(i, 32, 8) == 79);
  // Bindless constant buffer: the handle uniform register in 37:32, bit 91.
  ffma.src2 = Sm70Src::bindless_cbuf(7, 0x20);
  i = OK(kAmpere, ffma);
  CHECK(f(i, 9, 3) == 3 && f(i, 32, 6) == 7 && f(i, 38, 16) == 0x20 && f(i, 91, 1) == 1);

  // Refusals.
  ffma.src2 = Sm70Src::ur(1);
  CHECK(enc(kVolta, ffma, &i) == Sm70Status::WrongGeneration && i.low() == 0);   // no uniform registers on Volta
  ffma.src2 = Sm70Src::ur(63);
  CHECK(enc(kTuring, ffma, &i) == Sm70Status::BadRegister);   // UR63 is URZ below SM 10.0
  ffma.src2 = Sm70Src::bindless_cbuf(70, 0);
  CHECK(enc(kBlackwellA, ffma, &i) == Sm70Status::BadRegister);   // the handle field has 6 bits
  ffma.src1 = Sm70Src::immediate(1);
  ffma.src2 = Sm70Src::cbuf(0, 0);
  CHECK(enc(kVolta, ffma, &i) == Sm70Status::BadOperand);   // two operands for one 32-bit field
  ffma.src1 = Sm70Src::r(1);
  ffma.src2 = Sm70Src::immediate(1).negated();
  CHECK(enc(kVolta, ffma, &i) == Sm70Status::BadModifier);   // a negated immediate is folded by the caller
  ffma.src2 = Sm70Src::cbuf(0, 0x102);
  CHECK(enc(kVolta, ffma, &i) == Sm70Status::OutOfRange);   // constant-buffer words are 4-byte aligned
  ffma.src2 = Sm70Src::cbuf(32, 0);
  CHECK(enc(kVolta, ffma, &i) == Sm70Status::OutOfRange);   // 5-bit index
  ffma.src2 = Sm70Src::r(253);
  CHECK(enc(kVolta, ffma, &i) == Sm70Status::BadRegister);   // R0-R252 (5.1)
  ffma.src2 = Sm70Src::r(4).half(Sm70Swizzle::H1);
  CHECK(enc(kVolta, ffma, &i) == Sm70Status::BadModifier);   // swizzles only on FP16 sources
  ffma.src2 = Sm70Src::unused();
  CHECK(enc(kVolta, ffma, &i) == Sm70Status::BadOperand);   // a required source missing
  ffma.src2 = Sm70Src::r(4);
  ffma.dst = Sm70Dst::r(253);
  CHECK(enc(kVolta, ffma, &i) == Sm70Status::BadRegister);
  ffma.dst = Sm70Dst::discard();
  ffma.guard = Sm70Pred::p(8);
  CHECK(enc(kVolta, ffma, &i) == Sm70Status::BadRegister);
  ffma.guard = Sm70Pred::p(3, true);
  i = OK(kVolta, ffma);
  CHECK(f(i, 12, 3) == 3 && f(i, 15, 1) == 1 && f(i, 16, 8) == 255);   // guard !P3, dst RZ
  Generation maxwell = gen(0x120);
  CHECK(enc(maxwell, ffma, &i) == Sm70Status::WrongGeneration);
  CHECK(!Sm70Encoder(maxwell).valid() && Sm70Encoder(kVolta).valid());
}

static void test_uniform_datapath() {
  // UIADD3 UR1, UR2, 0x10, URZ (opcode 0x090, form 2, bit 91; 6-bit registers, URZ 63).
  Sm70IAdd3 add;
  add.uniform = true;
  add.dst = Sm70Dst::r(1);
  add.src0 = Sm70Src::ur(2);
  add.src1 = Sm70Src::immediate(0x10);
  add.src2 = Sm70Src::zero();
  InstructionBits i = OK(kTuring, add);
  CHECK(f(i, 0, 9) == 0x090 && f(i, 9, 3) == 4 && f(i, 16, 6) == 1 && f(i, 24, 6) == 2 && f(i, 32, 32) == 0x10 && f(i, 64, 6) == 63 &&
        f(i, 91, 1) == 1);
  // The constant false carry inputs (!PT twice) and no overflow outputs.
  CHECK(f(i, 87, 3) == 7 && f(i, 90, 1) == 1 && f(i, 77, 3) == 7 && f(i, 80, 1) == 1 && f(i, 81, 3) == 7 && f(i, 84, 3) == 7);
  // SM 10.0: 8-bit registers and URZ 255.
  i = OK(kBlackwellA, add);
  CHECK(f(i, 16, 8) == 1 && f(i, 24, 8) == 2 && f(i, 64, 8) == 255);
  // Refusals: no uniform datapath on Volta; a GPR or constant buffer in a uniform operation; FP32 uniform only from SM 12.0.
  CHECK(enc(kVolta, add, &i) == Sm70Status::WrongGeneration);
  add.src0 = Sm70Src::r(2);
  CHECK(enc(kTuring, add, &i) == Sm70Status::BadOperand);
  add.src0 = Sm70Src::ur(2);
  add.src1 = Sm70Src::cbuf(0, 0);
  CHECK(enc(kTuring, add, &i) == Sm70Status::BadOperand);
  Sm70FAdd fadd;
  fadd.uniform = true;
  fadd.dst = Sm70Dst::r(4);
  fadd.src0 = Sm70Src::ur(4);
  fadd.src1 = Sm70Src::ur(5);
  CHECK(enc(kAmpere, fadd, &i) == Sm70Status::WrongGeneration);
  i = OK(kBlackwellB, fadd);
  // UFADD: opcode 0x054, src1 = ZERO (URZ in 39:32), src2 = UR5 in 71:64.
  CHECK(f(i, 0, 9) == 0x054 && f(i, 9, 3) == 1 && f(i, 32, 8) == 255 && f(i, 64, 8) == 5 && f(i, 91, 1) == 1);
  // F2FP on the uniform datapath from SM 8.6, with the fixed F16 / F32 sizes.
  Sm70F2FP pack;
  pack.uniform = true;
  pack.dst = Sm70Dst::r(3);
  pack.src0 = Sm70Src::ur(1);
  pack.src1 = Sm70Src::ur(2);
  CHECK(enc(kTuring, pack, &i) == Sm70Status::WrongGeneration);
  i = OK(kAmpere, pack);
  CHECK(f(i, 0, 9) == 0x0ba && f(i, 75, 2) == 1 && f(i, 84, 2) == 2 && f(i, 64, 6) == 63);
  // UMOV: 0xc82 with form 6 (register) or 4 (immediate).
  Sm70Mov mov;
  mov.uniform = true;
  mov.dst = Sm70Dst::r(4);
  mov.src = Sm70Src::immediate(0x400);
  i = OK(kAmpere, mov);
  CHECK(i.low() == 0x0000040000047882ull && i.high() == 0);
  mov.src = Sm70Src::ur(6);
  i = OK(kAmpere, mov);
  CHECK(f(i, 0, 12) == 0xc82 && f(i, 32, 6) == 6 && f(i, 91, 1) == 1);
  mov.src = Sm70Src::r(6);
  CHECK(enc(kAmpere, mov, &i) == Sm70Status::BadOperand);
}

static void test_arithmetic() {
  InstructionBits i;
  // FADD R0, R1, -c[0][0x10]: source 1 not a register goes to source 2 (form 3), RZ in the source 1 slot (71:64).
  Sm70FAdd fadd;
  fadd.dst = Sm70Dst::r(0);
  fadd.src0 = Sm70Src::r(1);
  fadd.src1 = Sm70Src::cbuf(0, 0x10).negated();
  fadd.saturate = true;
  fadd.rnd = Sm70Rounding::Rz;
  fadd.ftz = true;
  i = OK(kVolta, fadd);
  CHECK(f(i, 0, 12) == ((3u << 9) | 0x021) && f(i, 64, 8) == 255 && f(i, 38, 16) == 0x10 && f(i, 63, 1) == 1);
  CHECK(f(i, 77, 1) == 1 && f(i, 78, 2) == 3 && f(i, 80, 1) == 1);
  // A register source 1 stays in 39:32 (form 1, source 2 unused).
  fadd.src1 = Sm70Src::r(2);
  i = OK(kVolta, fadd);
  CHECK(f(i, 9, 3) == 1 && f(i, 32, 8) == 2 && f(i, 64, 8) == 0);
  // FMUL: source 2 is RZ, 86:84 = 4.
  Sm70FMul fmul;
  fmul.dst = Sm70Dst::r(5);
  fmul.src0 = Sm70Src::r(6);
  fmul.src1 = Sm70Src::immediate(0x3f000000);
  i = OK(kVolta, fmul);
  CHECK(f(i, 0, 12) == ((4u << 9) | 0x020) && f(i, 32, 32) == 0x3f000000 && f(i, 64, 8) == 255 && f(i, 84, 3) == 4);
  // FMNMX with the min predicate !P2, NaN and xorsign.
  Sm70FMnMx mnmx;
  mnmx.dst = Sm70Dst::r(1);
  mnmx.src0 = Sm70Src::r(2);
  mnmx.src1 = Sm70Src::r(3);
  mnmx.min = Sm70Pred::p(2, true);
  mnmx.nan = true;
  i = OK(kVolta, mnmx);
  CHECK(f(i, 0, 9) == 0x009 && f(i, 87, 3) == 2 && f(i, 90, 1) == 1 && f(i, 81, 1) == 1 && f(i, 82, 1) == 0 && f(i, 65, 1) == 0);
  // FSETP.GTU.OR P1, PT, R2, 1.0, !P3
  Sm70FSetP setp;
  setp.dst = 1;
  setp.src0 = Sm70Src::r(2);
  setp.src1 = Sm70Src::immediate(0x3f800000);
  setp.cmp = Sm70FloatCmp::UnordGt;
  setp.set_op = Sm70PredSetOp::Or;
  setp.accum = Sm70Pred::p(3, true);
  i = OK(kVolta, setp);
  CHECK(f(i, 0, 9) == 0x00b && f(i, 9, 3) == 4 && f(i, 16, 8) == 0 && f(i, 81, 3) == 1 && f(i, 84, 3) == 7 && f(i, 87, 3) == 3 && f(i, 90, 1) == 1);
  CHECK(f(i, 74, 2) == 1 && f(i, 76, 4) == 0x0c);
  // FSET: the accumulate input is PT.
  Sm70FSet fset;
  fset.dst = Sm70Dst::r(7);
  fset.src0 = Sm70Src::r(1);
  fset.src1 = Sm70Src::r(2);
  fset.cmp = Sm70FloatCmp::IsNan;
  i = OK(kVolta, fset);
  CHECK(f(i, 0, 9) == 0x00a && f(i, 87, 3) == 7 && f(i, 90, 1) == 0 && f(i, 76, 4) == 8);
  // MUFU.RCP R2, R0: 0x0000000000027308 / 0x1000 (op 4 at 79:74).
  Sm70MuFu mufu;
  mufu.dst = Sm70Dst::r(2);
  mufu.src = Sm70Src::r(0);
  i = OK(kVolta, mufu);
  CHECK(i.low() == 0x0000000000027308ull && i.high() == 0x1000);
  // The F16 flag: bit 73 before SM 9.0, bit 72 from; TANH needs SM 7.5.
  mufu.f16 = true;
  mufu.src = Sm70Src::r(0).half(Sm70Swizzle::H1);
  i = OK(kAmpere, mufu);
  CHECK(f(i, 73, 1) == 1 && f(i, 72, 1) == 0 && f(i, 60, 2) == 1);
  i = OK(kHopper, mufu);
  CHECK(f(i, 72, 1) == 1 && f(i, 73, 1) == 0);
  mufu.op = Sm70MuFuOp::Tanh;
  CHECK(enc(kVolta, mufu, &i) == Sm70Status::WrongGeneration);
  i = OK(kTuring, mufu);
  CHECK(f(i, 74, 6) == 9);
  // DADD: source 1 always in the source 2 slot; DSETP's register source 1 stays in 39:32.
  Sm70DAdd dadd;
  dadd.dst = Sm70Dst::r(2);
  dadd.src0 = Sm70Src::r(4);
  dadd.src1 = Sm70Src::r(6).negated();
  dadd.rnd = Sm70Rounding::Rm;
  i = OK(kVolta, dadd);
  CHECK(f(i, 0, 12) == ((1u << 9) | 0x029) && f(i, 32, 8) == 0 && f(i, 64, 8) == 6 && f(i, 75, 1) == 1 && f(i, 78, 2) == 1);
  dadd.src1 = Sm70Src::immediate(0x40000000);   // the high word of 2.0
  i = OK(kVolta, dadd);
  CHECK(f(i, 9, 3) == 2 && f(i, 32, 32) == 0x40000000 && f(i, 64, 8) == 0);
  Sm70DSetP dsetp;
  dsetp.dst = 0;
  dsetp.src0 = Sm70Src::r(2);
  dsetp.src1 = Sm70Src::r(4);
  dsetp.cmp = Sm70FloatCmp::OrdLt;
  i = OK(kVolta, dsetp);
  CHECK(f(i, 0, 12) == ((1u << 9) | 0x02a) && f(i, 32, 8) == 4 && f(i, 81, 3) == 0 && f(i, 76, 4) == 1);
  Sm70DFma dfma;
  dfma.dst = Sm70Dst::r(0);
  dfma.src0 = Sm70Src::r(2);
  dfma.src1 = Sm70Src::r(4);
  dfma.src2 = Sm70Src::r(6);
  i = OK(kVolta, dfma);
  CHECK(f(i, 0, 9) == 0x02b);
  Sm70DMul dmul;
  dmul.dst = Sm70Dst::r(0);
  dmul.src0 = Sm70Src::r(2);
  dmul.src1 = Sm70Src::cbuf(1, 8);
  i = OK(kVolta, dmul);
  CHECK(f(i, 0, 12) == ((5u << 9) | 0x028));

  // FP16x2: swizzles .H1_H1 = 3 on source 0 (75:74), .H0_H0 = 2 on source 1 (61:60), source 2 modifiers at 83/84 and swizzle 82:81.
  Sm70HFma2 hfma;
  hfma.dst = Sm70Dst::r(1);
  hfma.src0 = Sm70Src::r(2).half(Sm70Swizzle::H1);
  hfma.src1 = Sm70Src::r(3).half(Sm70Swizzle::H0).negated();
  hfma.src2 = Sm70Src::r(4).absolute().negated().half(Sm70Swizzle::H1);
  hfma.f32 = true;
  i = OK(kVolta, hfma);
  CHECK(f(i, 0, 9) == 0x031 && f(i, 74, 2) == 3 && f(i, 60, 2) == 2 && f(i, 63, 1) == 1 && f(i, 83, 1) == 1 && f(i, 84, 1) == 1 &&
        f(i, 81, 2) == 3 && f(i, 78, 1) == 1 && f(i, 79, 1) == 0 && f(i, 85, 1) == 0);
  // HADD2 with an immediate source 1: form 2, the (unused) source 1 slot not encoded.
  Sm70HAdd2 hadd;
  hadd.dst = Sm70Dst::r(1);
  hadd.src0 = Sm70Src::r(2);
  hadd.src1 = Sm70Src::immediate(0x3c003c00);
  i = OK(kVolta, hadd);
  CHECK(f(i, 0, 12) == ((2u << 9) | 0x030) && f(i, 32, 32) == 0x3c003c00 && f(i, 64, 8) == 0);
  Sm70HMul2 hmul;
  hmul.dst = Sm70Dst::r(1);
  hmul.src0 = Sm70Src::r(2);
  hmul.src1 = Sm70Src::r(3);
  i = OK(kVolta, hmul);
  CHECK(f(i, 0, 9) == 0x032);
  Sm70HSetP2 hsetp;
  hsetp.dst0 = 1;
  hsetp.dst1 = 2;
  hsetp.src0 = Sm70Src::r(2);
  hsetp.src1 = Sm70Src::cbuf(0, 4);
  hsetp.horizontal = true;
  hsetp.set_op = Sm70PredSetOp::Xor;
  i = OK(kVolta, hsetp);
  CHECK(f(i, 0, 12) == ((3u << 9) | 0x034) && f(i, 81, 3) == 1 && f(i, 84, 3) == 2 && f(i, 71, 1) == 1 && f(i, 69, 2) == 2);
  Sm70HSet2 hset;
  hset.dst = Sm70Dst::r(9);
  hset.src0 = Sm70Src::r(2);
  hset.src1 = Sm70Src::r(3);
  i = OK(kVolta, hset);
  CHECK(f(i, 0, 9) == 0x033 && f(i, 71, 1) == 1 && f(i, 65, 1) == 0);
  Sm70HMnMx2 hmnmx;
  hmnmx.dst = Sm70Dst::r(9);
  hmnmx.src0 = Sm70Src::r(2);
  hmnmx.src1 = Sm70Src::r(3);
  hmnmx.min = Sm70Pred::never();
  i = OK(kVolta, hmnmx);
  CHECK(f(i, 0, 9) == 0x040 && f(i, 87, 3) == 7 && f(i, 90, 1) == 1);

  // Integer: IADD3.X with carries P1 and !P2; IMAD.MOV.U32 R1, RZ, RZ, c[0][0x28] whole word.
  Sm70IAdd3 add;
  add.dst = Sm70Dst::r(3);
  add.src0 = Sm70Src::r(4);
  add.src1 = Sm70Src::r(5).negated();
  add.src2 = Sm70Src::zero();
  add.extended = true;
  add.carry0 = Sm70Pred::p(1);
  add.carry1 = Sm70Pred::p(2, true);
  add.overflow0 = 0;
  i = OK(kVolta, add);
  CHECK(f(i, 0, 12) == ((1u << 9) | 0x010) && f(i, 63, 1) == 1 && f(i, 64, 8) == 255 && f(i, 74, 1) == 1 && f(i, 87, 3) == 1 &&
        f(i, 90, 1) == 0 && f(i, 77, 3) == 2 && f(i, 80, 1) == 1 && f(i, 81, 3) == 0 && f(i, 84, 3) == 7);
  add.src0 = Sm70Src::r(4).absolute();
  CHECK(enc(kVolta, add, &i) == Sm70Status::BadModifier);
  Sm70IMad imad;
  imad.dst = Sm70Dst::r(1);
  imad.src0 = Sm70Src::zero();
  imad.src1 = Sm70Src::zero();
  imad.src2 = Sm70Src::cbuf(0, 0x28);
  i = OK(kVolta, imad);
  CHECK(i.low() == 0x00000a00ff017624ull && i.high() == 0x00000000000e00ffull);
  imad.is_signed = true;
  imad.wide = true;
  i = OK(kVolta, imad);
  CHECK(f(i, 0, 9) == 0x025 && f(i, 73, 1) == 1);
  imad.src0 = Sm70Src::r(2).absolute();   // bit 73 is the signed flag: an abs on source 0 cannot be encoded
  CHECK(enc(kVolta, imad, &i) == Sm70Status::BadModifier);
  // ISETP.GE.U32.AND.EX P0, PT, R1, R2, PT, P1 (low_cmp P1).
  Sm70ISetP isetp;
  isetp.dst = 0;
  isetp.src0 = Sm70Src::r(1);
  isetp.src1 = Sm70Src::r(2);
  isetp.cmp = Sm70IntCmp::Ge;
  isetp.ex = true;
  isetp.low_cmp = Sm70Pred::p(1);
  i = OK(kVolta, isetp);
  CHECK(f(i, 0, 9) == 0x00c && f(i, 72, 1) == 1 && f(i, 73, 1) == 0 && f(i, 76, 3) == 6 && f(i, 68, 3) == 1 && f(i, 71, 1) == 0 &&
        f(i, 81, 3) == 0 && f(i, 84, 3) == 7 && f(i, 87, 3) == 7);
  // IMNMX: the SM 12.x vector form gets the uniform form's extra fields.
  Sm70IMnMx imnmx;
  imnmx.dst = Sm70Dst::r(1);
  imnmx.src0 = Sm70Src::r(2);
  imnmx.src1 = Sm70Src::r(3);
  imnmx.is_signed = true;
  i = OK(kAmpere, imnmx);
  CHECK(f(i, 0, 9) == 0x017 && f(i, 73, 1) == 1 && f(i, 77, 3) == 0 && f(i, 81, 3) == 0);
  i = OK(kBlackwellB, imnmx);
  CHECK(f(i, 77, 3) == 7 && f(i, 80, 1) == 1 && f(i, 81, 3) == 7 && f(i, 84, 3) == 7);
  imnmx.uniform = true;
  imnmx.src0 = Sm70Src::ur(2);
  imnmx.src1 = Sm70Src::ur(3);
  CHECK(enc(kHopper, imnmx, &i) == Sm70Status::WrongGeneration);   // uniform IMNMX from SM 12.0
  i = OK(kBlackwellB, imnmx);
  CHECK(f(i, 0, 9) == 0x085 && f(i, 91, 1) == 1);
  // LEA.HI R1, R2, R3, R4, 0x5 (a_high R4 as the third operand); plain LEA reads RZ there.
  Sm70Lea lea;
  lea.dst = Sm70Dst::r(1);
  lea.a = Sm70Src::r(2);
  lea.b = Sm70Src::r(3);
  lea.a_high = Sm70Src::r(4);
  lea.shift = 5;
  lea.dst_high = true;
  i = OK(kVolta, lea);
  CHECK(f(i, 0, 9) == 0x011 && f(i, 64, 8) == 4 && f(i, 75, 5) == 5 && f(i, 80, 1) == 1 && f(i, 74, 1) == 0);
  lea.dst_high = false;
  lea.extended = true;
  lea.carry = Sm70Pred::p(3);
  i = OK(kVolta, lea);
  CHECK(f(i, 64, 8) == 255 && f(i, 74, 1) == 1 && f(i, 87, 3) == 3);
  lea.shift = 32;
  CHECK(enc(kVolta, lea, &i) == Sm70Status::OutOfRange);
  lea.shift = 1;
  lea.intermediate_mod = true;
  lea.b = Sm70Src::r(3).negated();
  CHECK(enc(kVolta, lea, &i) == Sm70Status::BadModifier);
  // LOP3.LUT R0, R1, R2, R3, 0x96, !PT.
  Sm70Lop3 lop;
  lop.dst = Sm70Dst::r(0);
  lop.src0 = Sm70Src::r(1);
  lop.src1 = Sm70Src::r(2);
  lop.src2 = Sm70Src::r(3);
  lop.lut = 0x96;
  i = OK(kVolta, lop);
  CHECK(i.low() == 0x0000000201007212ull && i.high() == 0x078e9603ull);
  lop.src1 = Sm70Src::r(2).negated();
  CHECK(enc(kVolta, lop, &i) == Sm70Status::BadModifier);
  // PLOP3.LUT P0, P1, P2, P3, !P4, 0xf8, 0x2a.
  Sm70PLop3 plop;
  plop.dst0 = 0;
  plop.dst1 = 1;
  plop.src0 = Sm70Pred::p(2);
  plop.src1 = Sm70Pred::p(3);
  plop.src2 = Sm70Pred::p(4, true);
  plop.lut0 = 0xf8;
  plop.lut1 = 0x2a;
  i = OK(kVolta, plop);
  CHECK(f(i, 0, 12) == 0x81c && f(i, 16, 8) == 0x2a && f(i, 64, 3) == 0 && f(i, 72, 5) == 0x1f && f(i, 68, 3) == 4 && f(i, 71, 1) == 1 &&
        f(i, 77, 3) == 3 && f(i, 87, 3) == 2 && f(i, 81, 3) == 0 && f(i, 84, 3) == 1);
  plop.src2_uniform = true;
  CHECK(enc(kVolta, plop, &i) == Sm70Status::WrongGeneration);
  i = OK(kTuring, plop);
  CHECK(f(i, 67, 1) == 1);
  // SHF.R.U64 R0, R1, 0x3, R2 and the others of E3.
  Sm70Shf shf;
  shf.dst = Sm70Dst::r(0);
  shf.low = Sm70Src::r(1);
  shf.shift = Sm70Src::immediate(3);
  shf.high = Sm70Src::r(2);
  shf.type = Sm70ShfType::U64;
  shf.right = true;
  i = OK(kVolta, shf);
  CHECK(f(i, 0, 12) == ((4u << 9) | 0x019) && f(i, 73, 2) == 1 && f(i, 76, 1) == 1 && f(i, 64, 8) == 2);
  Sm70Flo flo;
  flo.dst = Sm70Dst::r(1);
  flo.src = Sm70Src::r(2).negated();
  flo.return_shift_amount = true;
  i = OK(kVolta, flo);
  CHECK(f(i, 0, 9) == 0x100 && f(i, 63, 1) == 1 && f(i, 74, 1) == 1 && f(i, 81, 3) == 7);
  flo.src = Sm70Src::immediate(5).negated();
  CHECK(enc(kVolta, flo, &i) == Sm70Status::BadModifier);
  Sm70PopC popc;
  popc.dst = Sm70Dst::r(1);
  popc.src = Sm70Src::r(2);
  i = OK(kVolta, popc);
  CHECK(f(i, 0, 9) == 0x109 && f(i, 32, 8) == 2 && f(i, 24, 8) == 0);
  Sm70BRev brev;
  brev.dst = Sm70Dst::r(1);
  brev.src = Sm70Src::r(2);
  CHECK(f(OK(kVolta, brev), 0, 9) == 0x101);
  Sm70BMsk bmsk;
  bmsk.dst = Sm70Dst::r(1);
  bmsk.pos = Sm70Src::r(2);
  bmsk.width = Sm70Src::immediate(8);
  bmsk.wrap = true;
  i = OK(kVolta, bmsk);
  CHECK(f(i, 0, 12) == ((4u << 9) | 0x01b) && f(i, 75, 1) == 1);
  Sm70Sgxt sgxt;
  sgxt.dst = Sm70Dst::r(1);
  sgxt.a = Sm70Src::r(2);
  sgxt.bits = Sm70Src::immediate(8);
  sgxt.is_signed = true;
  i = OK(kVolta, sgxt);
  CHECK(f(i, 0, 9) == 0x01a && f(i, 73, 1) == 1);
  Sm70IAbs iabs;
  iabs.dst = Sm70Dst::r(1);
  iabs.src = Sm70Src::r(2);
  CHECK(f(OK(kVolta, iabs), 0, 9) == 0x013);
  Sm70IDp4 idp;
  idp.dst = Sm70Dst::r(1);
  idp.src0 = Sm70Src::r(2);
  idp.src1 = Sm70Src::r(3);
  idp.src2 = Sm70Src::r(4);
  idp.src1_signed = true;
  i = OK(kVolta, idp);
  CHECK(f(i, 0, 9) == 0x026 && f(i, 73, 1) == 0 && f(i, 74, 1) == 1);
}

static void test_conversions() {
  InstructionBits i;
  // F2F.F16.F32 R1, R2: opcode 0x104, sizes 1 and 2.
  Sm70F2F f2f;
  f2f.dst = Sm70Dst::r(1);
  f2f.src = Sm70Src::r(2);
  f2f.dst_bits = 16;
  i = OK(kVolta, f2f);
  CHECK(f(i, 0, 12) == ((1u << 9) | 0x104) && f(i, 75, 2) == 1 && f(i, 84, 2) == 2);
  f2f.dst_bits = 64;   // the 64-bit form, opcode 0x110
  i = OK(kVolta, f2f);
  CHECK(f(i, 0, 9) == 0x110 && f(i, 75, 2) == 3);
  f2f.dst_bits = 8;
  CHECK(enc(kVolta, f2f, &i) == Sm70Status::OutOfRange);
  f2f.dst_bits = 32;
  f2f.src_bits = 16;
  f2f.src = Sm70Src::r(2).half(Sm70Swizzle::H1);   // .H1 of a scalar F16: swizzle 1
  i = OK(kVolta, f2f);
  CHECK(f(i, 60, 2) == 1);
  // F2I.S64.F32 (0x111), I2F.F64.U32 (0x112), FRND.FLOOR (0x107, rnd RM).
  Sm70F2I f2i;
  f2i.dst = Sm70Dst::r(2);
  f2i.src = Sm70Src::r(4);
  f2i.dst_bits = 64;
  i = OK(kVolta, f2i);
  CHECK(f(i, 0, 9) == 0x111 && f(i, 72, 1) == 1 && f(i, 75, 2) == 3 && f(i, 78, 2) == 3);
  Sm70I2F i2f;
  i2f.dst = Sm70Dst::r(2);
  i2f.src = Sm70Src::r(4);
  i2f.dst_bits = 64;
  i2f.src_signed = false;
  i = OK(kVolta, i2f);
  CHECK(f(i, 0, 9) == 0x112 && f(i, 74, 1) == 0 && f(i, 75, 2) == 3 && f(i, 84, 2) == 2);
  i2f.dst_bits = 32;
  i2f.src = Sm70Src::immediate(0x30000000);   // 61:60 belong to the immediate here
  i = OK(kVolta, i2f);
  CHECK(f(i, 0, 12) == ((4u << 9) | 0x106) && f(i, 32, 32) == 0x30000000);
  i2f.src = Sm70Src::r(1);
  i2f.src_bits = 12;
  CHECK(enc(kVolta, i2f, &i) == Sm70Status::OutOfRange);
  Sm70FRnd frnd;
  frnd.dst = Sm70Dst::r(1);
  frnd.src = Sm70Src::r(1);
  frnd.rnd = Sm70Rounding::Rm;
  i = OK(kVolta, frnd);
  CHECK(f(i, 0, 9) == 0x107 && f(i, 78, 2) == 1);
  frnd.uniform = true;
  frnd.src = Sm70Src::ur(1);
  CHECK(enc(kAmpere, frnd, &i) == Sm70Status::WrongGeneration);
  i = OK(kBlackwellB, frnd);
  CHECK(f(i, 0, 9) == 0x05d && f(i, 91, 1) == 1);
  frnd.src_bits = 64;
  frnd.dst_bits = 64;
  CHECK(enc(kBlackwellB, frnd, &i) == Sm70Status::BadOperand);   // no FP64 on the uniform datapath
  // F2FP.PACK_AB R0, R1, R2 (source 2 RZ).
  Sm70F2FP pack;
  pack.dst = Sm70Dst::r(0);
  pack.src0 = Sm70Src::r(1);
  pack.src1 = Sm70Src::r(2);
  pack.rnd = Sm70Rounding::Rz;
  i = OK(kVolta, pack);
  CHECK(f(i, 0, 9) == 0x03e && f(i, 64, 8) == 255 && f(i, 79, 2) == 3);
  // MOV R1, 0x3f800000 (lanes 0xf), PRMT, SEL.
  Sm70Mov mov;
  mov.dst = Sm70Dst::r(1);
  mov.src = Sm70Src::immediate(0x3f800000);
  i = OK(kVolta, mov);
  CHECK(i.low() == 0x3f80000000017802ull && i.high() == 0xf00);
  Sm70Prmt prmt;
  prmt.dst = Sm70Dst::r(1);
  prmt.src0 = Sm70Src::r(2);
  prmt.sel = Sm70Src::immediate(0x7610);
  prmt.src1 = Sm70Src::r(3);
  prmt.mode = Sm70PrmtMode::Replicate16;
  i = OK(kVolta, prmt);
  CHECK(f(i, 0, 12) == ((4u << 9) | 0x016) && f(i, 32, 32) == 0x7610 && f(i, 64, 8) == 3 && f(i, 72, 3) == 6);
  Sm70Sel sel;
  sel.dst = Sm70Dst::r(1);
  sel.src0 = Sm70Src::r(2);
  sel.src1 = Sm70Src::r(3);
  sel.cond = Sm70Pred::p(5, true);
  i = OK(kVolta, sel);
  CHECK(f(i, 0, 9) == 0x007 && f(i, 87, 3) == 5 && f(i, 90, 1) == 1);
  // SHFL: the four forms.
  Sm70Shfl shfl;
  shfl.dst = Sm70Dst::r(1);
  shfl.src = Sm70Src::r(2);
  shfl.lane = Sm70Src::r(3);
  shfl.c = Sm70Src::r(4);
  shfl.op = Sm70ShflOp::Bfly;
  shfl.in_bounds = 0;
  i = OK(kVolta, shfl);
  CHECK(f(i, 0, 12) == 0x389 && f(i, 32, 8) == 3 && f(i, 64, 8) == 4 && f(i, 58, 2) == 3 && f(i, 81, 3) == 0 && f(i, 24, 8) == 2);
  shfl.c = Sm70Src::immediate(0x1f);
  i = OK(kVolta, shfl);
  CHECK(f(i, 0, 12) == 0x589 && f(i, 32, 8) == 3 && f(i, 40, 13) == 0x1f);
  shfl.lane = Sm70Src::immediate(1);
  i = OK(kVolta, shfl);
  CHECK(f(i, 0, 12) == 0xf89 && f(i, 53, 5) == 1 && f(i, 40, 13) == 0x1f);
  shfl.c = Sm70Src::zero();
  i = OK(kVolta, shfl);
  CHECK(f(i, 0, 12) == 0x989 && f(i, 53, 5) == 1 && f(i, 64, 8) == 255);
  shfl.lane = Sm70Src::immediate(32);
  CHECK(enc(kVolta, shfl, &i) == Sm70Status::OutOfRange);
  shfl.lane = Sm70Src::cbuf(0, 0);
  CHECK(enc(kVolta, shfl, &i) == Sm70Status::BadOperand);
  // R2UR, REDUX, VOTE, MATCH.
  Sm70R2UR r2ur;
  r2ur.dst = Sm70Dst::r(4);
  r2ur.src = Sm70Src::r(5);
  i = OK(kTuring, r2ur);
  CHECK(f(i, 0, 12) == 0x3c2 && f(i, 16, 6) == 4 && f(i, 24, 8) == 5 && f(i, 81, 3) == 7);
  i = OK(kBlackwellA, r2ur);
  CHECK(f(i, 0, 12) == 0x2ca && f(i, 16, 8) == 4);
  CHECK(enc(kVolta, r2ur, &i) == Sm70Status::WrongGeneration);
  Sm70Redux redux;
  redux.dst = Sm70Dst::r(4);
  redux.src = Sm70Src::r(5);
  redux.op = Sm70ReduxOp::Max;
  redux.is_signed = true;
  i = OK(kAmpere, redux);
  CHECK(f(i, 0, 12) == 0x3c4 && f(i, 73, 1) == 1 && f(i, 78, 3) == 5);
  redux.op = Sm70ReduxOp::Sum;
  CHECK(enc(kAmpere, redux, &i) == Sm70Status::BadModifier);
  Sm70Vote vote;
  vote.ballot = Sm70Dst::r(3);
  vote.vote = 1;
  vote.pred = Sm70Pred::p(2, true);
  vote.op = Sm70VoteOp::All;
  i = OK(kVolta, vote);
  CHECK(f(i, 0, 12) == 0x806 && f(i, 16, 8) == 3 && f(i, 72, 2) == 0 && f(i, 81, 3) == 1 && f(i, 87, 3) == 2 && f(i, 90, 1) == 1);
  vote.uniform = true;
  i = OK(kTuring, vote);
  CHECK(f(i, 0, 12) == 0x886 && f(i, 16, 6) == 3);
  Sm70Match match;
  match.mask = Sm70Dst::r(1);
  match.src = Sm70Src::r(2);
  match.u64 = true;
  i = OK(kVolta, match);
  CHECK(f(i, 0, 12) == 0x3a1 && f(i, 73, 1) == 1 && f(i, 79, 1) == 1 && f(i, 81, 3) == 7);
  match.pred = 3;
  CHECK(enc(kVolta, match, &i) == Sm70Status::BadOperand);   // MATCH.ANY writes no predicate
  match.all = true;
  i = OK(kVolta, match);
  CHECK(f(i, 79, 1) == 0 && f(i, 81, 3) == 3);
}

static void test_control() {
  InstructionBits i;
  // EXIT: 0x000000000000794d / 0x03800000; NOP 0x7918.
  i = OK(kVolta, Sm70Exit{});
  CHECK(i.low() == 0x000000000000794dull && i.high() == 0x0000000003800000ull);
  i = OK(kVolta, Sm70Nop{});
  CHECK(i.low() == 0x7918 && i.high() == 0);
  // BRA to itself: offset -4 words in 81:34 (48 bits): 0xfffffff000007947 / 0x0383ffff.
  i = OK(kVolta, Sm70Bra{});
  CHECK(set_branch_offset(i, kVolta, BranchKind::Bra, 0x80, 0x80));
  CHECK(i.low() == 0xfffffff000007947ull && i.high() == 0x000000000383ffffull);
  // A uniform-predicate branch: 0x547, the condition in 26:24/27, bits 32 and 91.
  Sm70Bra ubra;
  ubra.uniform_cond = true;
  ubra.cond = Sm70Pred::p(1, true);
  i = OK(kTuring, ubra);
  CHECK(f(i, 0, 12) == 0x547 && f(i, 24, 3) == 1 && f(i, 27, 1) == 1 && f(i, 32, 1) == 1 && f(i, 87, 3) == 7 && f(i, 91, 1) == 1);
  CHECK(enc(kVolta, ubra, &i) == Sm70Status::WrongGeneration);
  // BSSY B1 and BSYNC B1; the barrier register limit (B0-B15).
  Sm70BSsy bssy;
  bssy.barrier = 1;
  i = OK(kVolta, bssy);
  CHECK(f(i, 0, 12) == 0x945 && f(i, 16, 4) == 1 && f(i, 87, 3) == 7);
  CHECK(set_branch_offset(i, kVolta, BranchKind::Bssy, 0x100, 0x140));
  CHECK(f(i, 34, 30) == 12);   // (0x140 - 0x110) / 4
  bssy.barrier = 16;
  CHECK(enc(kVolta, bssy, &i) == Sm70Status::BadRegister);
  Sm70BSync bsync;
  bsync.barrier = 15;
  i = OK(kVolta, bsync);
  CHECK(f(i, 0, 12) == 0x941 && f(i, 16, 4) == 15);
  Sm70Break brk;
  brk.barrier = 2;
  brk.cond = Sm70Pred::p(0);
  i = OK(kVolta, brk);
  CHECK(f(i, 0, 12) == 0x942 && f(i, 16, 4) == 2 && f(i, 87, 3) == 0);
  Sm70BClear bclear;
  bclear.barrier = 3;
  i = OK(kVolta, bclear);
  CHECK(f(i, 0, 12) == 0x355 && f(i, 16, 8) == 255 && f(i, 24, 4) == 3 && f(i, 84, 1) == 1);
  Sm70BMov bmov;
  bmov.to_barrier = true;
  bmov.barrier = 4;
  bmov.src = Sm70Src::r(9);
  i = OK(kVolta, bmov);
  CHECK(f(i, 0, 12) == 0x356 && f(i, 24, 4) == 4 && f(i, 32, 8) == 9);
  bmov.to_barrier = false;
  bmov.dst = Sm70Dst::r(9);
  bmov.clear = true;
  i = OK(kVolta, bmov);
  CHECK(f(i, 0, 12) == 0x355 && f(i, 16, 8) == 9 && f(i, 24, 4) == 4 && f(i, 84, 1) == 1);
  Sm70WarpSync ws;
  ws.mask = Sm70Src::immediate(0xffffffff);
  i = OK(kVolta, ws);
  CHECK(f(i, 0, 12) == ((4u << 9) | 0x148) && f(i, 32, 32) == 0xffffffff && f(i, 87, 3) == 7);
  i = OK(kVolta, Sm70Kill{});
  CHECK(f(i, 0, 12) == 0x95b && f(i, 87, 3) == 7);
  // BAR.SYNC 0 is NAK's 0xb1d; a barrier id in a register is form 1, a thread count form 4; BAR.RED.OR with its predicate.
  i = OK(kVolta, Sm70Bar{});
  CHECK(i.low() == 0x7b1d && f(i, 77, 2) == 0 && f(i, 87, 3) == 7);
  Sm70Bar bar;
  bar.id = Sm70Src::r(3);
  i = OK(kVolta, bar);
  CHECK(f(i, 0, 12) == ((1u << 9) | 0x11d) && f(i, 32, 8) == 3);
  bar.id = Sm70Src::immediate(5);
  bar.count = Sm70Src::r(6);
  bar.op = Sm70BarOp::Arrive;
  i = OK(kVolta, bar);
  CHECK(f(i, 0, 12) == ((4u << 9) | 0x11d) && f(i, 32, 8) == 6 && f(i, 54, 4) == 5 && f(i, 77, 2) == 1);
  bar.count = Sm70Src::unused();
  bar.op = Sm70BarOp::RedOr;
  bar.red_pred = Sm70Pred::p(2, true);
  i = OK(kVolta, bar);
  CHECK(f(i, 77, 2) == 2 && f(i, 74, 2) == 2 && f(i, 87, 3) == 2 && f(i, 90, 1) == 1);
  bar.id = Sm70Src::immediate(16);
  CHECK(enc(kVolta, bar, &i) == Sm70Status::OutOfRange);
  bar.id = Sm70Src::r(1);
  bar.count = Sm70Src::r(2);
  CHECK(enc(kVolta, bar, &i) == Sm70Status::BadOperand);
  // OUT.EMIT R1, R2, R3 and OUT.FINAL.
  Sm70Out o;
  o.dst = Sm70Dst::r(1);
  o.handle = Sm70Src::r(2);
  o.stream = Sm70Src::r(3);
  o.type = Sm70OutType::EmitThenCut;
  i = OK(kVolta, o);
  CHECK(f(i, 0, 12) == ((1u << 9) | 0x124) && f(i, 16, 8) == 1 && f(i, 24, 8) == 2 && f(i, 32, 8) == 3 && f(i, 78, 2) == 3);
  o.final = true;
  i = OK(kVolta, o);
  CHECK(f(i, 16, 8) == 255 && f(i, 32, 8) == 255 && f(i, 78, 2) == 0);
  // NANOSLEEP 0x100: the control bits 111:106 are left to the scheduler.
  Sm70Nanosleep sleep;
  sleep.time = Sm70Src::immediate(0x100);
  i = OK(kVolta, sleep);
  CHECK(f(i, 0, 12) == ((4u << 9) | 0x15d) && f(i, 32, 32) == 0x100 && f(i, 87, 3) == 7 && f(i, 105, 21) == 0);
  // CS2R R2, SR_CLOCKLO (0x50) as a pair; S2R R0, SR_TID.X (0x21): 0x7919 / 0x2100.
  Sm70CS2R cs2r;
  cs2r.dst = Sm70Dst::r(2);
  cs2r.index = 0x50;
  cs2r.pair = true;
  i = OK(kVolta, cs2r);
  CHECK(f(i, 0, 12) == 0x805 && f(i, 72, 8) == 0x50 && f(i, 80, 1) == 1);
  Sm70S2R s2r;
  s2r.dst = Sm70Dst::r(0);
  s2r.index = 0x21;
  i = OK(kVolta, s2r);
  CHECK(i.low() == 0x7919 && i.high() == 0x2100);
  s2r.uniform = true;
  s2r.dst = Sm70Dst::r(5);
  i = OK(kTuring, s2r);
  CHECK(f(i, 0, 12) == 0x9c3 && f(i, 16, 6) == 5);
  // The control fields go on top without disturbing the instruction.
  i = OK(kVolta, Sm70Exit{});
  ControlFields control;
  control.stall = 5;
  control.yield = true;
  control.wait_mask = 0x3f;
  CHECK(volta_set_control(i, kVolta, control));
  CHECK(f(i, 0, 12) == 0x94d && f(i, 105, 4) == 5 && f(i, 116, 6) == 0x3f);
}

static void test_memory() {
  InstructionBits i;
  // LDG.E.64 R2, [R4.64+0x10] on Turing: 0x981, addr 64-bit at 90, URZ in 37:32, mem type B64 (5), weak CTA (scope 0, order 1).
  Sm70Ld ld;
  ld.dst = Sm70Dst::r(2);
  ld.access.type = Sm70MemType::B64;
  ld.address.addr = Sm70Src::r(4);
  ld.address.addr_64 = true;
  ld.address.offset = 0x10;
  i = OK(kTuring, ld);
  CHECK(f(i, 0, 12) == 0x981 && f(i, 16, 8) == 2 && f(i, 24, 8) == 4 && f(i, 32, 6) == 63 && f(i, 40, 24) == 0x10 && f(i, 90, 1) == 1 &&
        f(i, 91, 1) == 1 && f(i, 73, 3) == 5 && f(i, 77, 2) == 0 && f(i, 79, 2) == 1 && f(i, 84, 3) == 1 && f(i, 64, 3) == 0 &&
        f(i, 81, 3) == 7);
  // Volta: no uniform address, opcode 0x381, 64-bit flag at 72.
  i = OK(kVolta, ld);
  CHECK(f(i, 0, 12) == 0x381 && f(i, 72, 1) == 1 && f(i, 91, 1) == 0 && f(i, 90, 1) == 0);
  // Ampere: the combined order, strong GPU = 0x7; a negative offset; load predicate !P2 stored as 7 - 2.
  ld.access.order = Sm70MemOrder::Strong;
  ld.access.scope = Sm70MemScope::Gpu;
  ld.address.offset = -8;
  ld.pred = Sm70Pred::p(2, true);
  i = OK(kAmpere, ld);
  CHECK(f(i, 77, 4) == 7 && f(i, 40, 24) == 0xfffff8 && f(i, 64, 3) == 5 && f(i, 67, 1) == 1);
  ld.access.order = Sm70MemOrder::Constant;
  CHECK(f(OK(kAmpere, ld), 77, 4) == 4);
  CHECK(f(OK(kTuring, ld), 77, 2) == 3 && f(OK(kTuring, ld), 79, 2) == 0);   // constant: system scope, order 0
  ld.address.offset = 0x800000;
  CHECK(enc(kAmpere, ld, &i) == Sm70Status::OutOfRange);   // 24-bit signed offset
  ld.address.offset = 0;
  CHECK(enc(kVolta, ld, &i) == Sm70Status::BadOperand);    // a load predicate needs the SM 7.3 form
  ld.pred = Sm70Pred::always();
  // Shared and local.
  ld.access.space = Sm70MemSpace::Shared;
  ld.access.stride = Sm70Stride::X8;
  CHECK(enc(kTuring, ld, &i) == Sm70Status::BadOperand);   // 64-bit shared address
  ld.address.addr_64 = false;
  i = OK(kTuring, ld);
  CHECK(f(i, 0, 12) == 0x984 && f(i, 78, 2) == 2 && f(i, 87, 1) == 0 && f(i, 73, 3) == 5);
  ld.access.space = Sm70MemSpace::Local;
  i = OK(kTuring, ld);
  CHECK(f(i, 0, 12) == 0x983 && f(i, 84, 3) == 1);
  ld.address.uniform = Sm70Src::ur(3);
  CHECK(enc(kVolta, ld, &i) == Sm70Status::BadOperand);   // no uniform address before SM 7.3
  // STG [R2.64], R5 on Ampere with a uniform address UR4 (69:64, 64-bit at 72).
  Sm70St st;
  st.address.addr = Sm70Src::r(2);
  st.address.addr_64 = true;
  st.address.uniform = Sm70Src::ur(4);
  st.address.uniform_64 = true;
  st.data = Sm70Src::r(5);
  i = OK(kAmpere, st);
  CHECK(f(i, 0, 12) == 0x986 && f(i, 24, 8) == 2 && f(i, 32, 8) == 5 && f(i, 64, 6) == 4 && f(i, 72, 1) == 1 && f(i, 73, 3) == 4 &&
        f(i, 84, 3) == 1 && f(i, 90, 1) == 1 && f(i, 91, 1) == 1);
  st.access.space = Sm70MemSpace::Shared;
  st.address.addr_64 = false;
  st.address.uniform_64 = false;
  i = OK(kAmpere, st);
  CHECK(f(i, 0, 12) == 0x988);
  st.address.uniform = Sm70Src::zero();
  i = OK(kVolta, st);
  CHECK(f(i, 0, 12) == 0x388 && f(i, 91, 1) == 0);
  st.access.space = Sm70MemSpace::Local;
  CHECK(f(OK(kVolta, st), 0, 12) == 0x387 && f(OK(kAmpere, st), 0, 12) == 0x987);
  st.data = Sm70Src::unused();
  CHECK(enc(kAmpere, st, &i) == Sm70Status::BadOperand);

  // Atomics.
  Sm70Atom atom;
  atom.dst = Sm70Dst::r(1);
  atom.address.addr = Sm70Src::r(2);
  atom.address.addr_64 = true;
  atom.data = Sm70Src::r(4);
  atom.op = Sm70AtomOp::Exch;
  atom.type = Sm70AtomType::U64;
  i = OK(kTuring, atom);   // 0x9a8: 64-bit address flag at 70 below SM 10.0, op 90:87, type 75:73
  CHECK(f(i, 0, 12) == 0x9a8 && f(i, 70, 1) == 1 && f(i, 87, 4) == 8 && f(i, 73, 3) == 2 && f(i, 91, 1) == 1 && f(i, 32, 8) == 4 &&
        f(i, 64, 6) == 63 && f(i, 77, 2) == 2 && f(i, 79, 2) == 2);
  i = OK(kVolta, atom);
  CHECK(f(i, 0, 12) == 0x3a8 && f(i, 72, 1) == 1 && f(i, 91, 1) == 0);
  i = OK(kBlackwellA, atom);   // SM 10.0: 64-bit flag at 63, offset 62:40, 4-bit type
  CHECK(f(i, 0, 12) == 0x9a8 && f(i, 63, 1) == 1 && f(i, 73, 4) == 2 && f(i, 64, 8) == 255);
  // SM 9.0 float atomics: opcode 0x9a3, F32 type 9, float MIN = 2.
  atom.type = Sm70AtomType::F32;
  atom.op = Sm70AtomOp::Min;
  i = OK(kHopper, atom);
  CHECK(f(i, 0, 12) == 0x9a3 && f(i, 87, 4) == 2 && f(i, 73, 4) == 9);
  atom.op = Sm70AtomOp::Xor;
  CHECK(enc(kHopper, atom, &i) == Sm70Status::BadOperand);
  atom.op = Sm70AtomOp::Add;
  i = OK(kAmpere, atom);
  CHECK(f(i, 0, 12) == 0x9a8 && f(i, 73, 3) == 3);
  // RED (no result): 0x98e / 0x9a6, op 89:87.
  atom.dst = Sm70Dst::discard();
  i = OK(kHopper, atom);
  CHECK(f(i, 0, 12) == 0x9a6 && f(i, 87, 3) == 0 && f(i, 16, 8) == 255);
  atom.type = Sm70AtomType::U32;
  atom.op = Sm70AtomOp::Or;
  i = OK(kTuring, atom);
  CHECK(f(i, 0, 12) == 0x98e && f(i, 87, 3) == 6 && f(i, 90, 1) == 1 && f(i, 91, 1) == 1);
  atom.op = Sm70AtomOp::Exch;
  CHECK(enc(kTuring, atom, &i) == Sm70Status::OutOfRange);   // RED.EXCH does not fit the 3-bit field
  // CAS: 0x3a9, compare value 39:32, new value 71:64.
  atom.dst = Sm70Dst::r(1);
  atom.op = Sm70AtomOp::CmpExch;
  atom.cmp = Sm70Src::r(6);
  i = OK(kAmpere, atom);
  CHECK(f(i, 0, 12) == 0x3a9 && f(i, 32, 8) == 6 && f(i, 64, 8) == 4 && f(i, 72, 1) == 1 && f(i, 91, 1) == 0);
  atom.address.uniform = Sm70Src::ur(2);
  CHECK(enc(kAmpere, atom, &i) == Sm70Status::BadOperand);
  atom.address.uniform = Sm70Src::zero();
  atom.cmp = Sm70Src::unused();
  CHECK(enc(kAmpere, atom, &i) == Sm70Status::BadOperand);
  // Shared atomics: ATOMS.CAS 0x38d, ATOMS.ADD 0x98c / 0x38c; no shared float atomics from SM 9.0.
  atom.cmp = Sm70Src::r(6);
  atom.space = Sm70MemSpace::Shared;
  atom.address.addr_64 = false;
  i = OK(kAmpere, atom);
  CHECK(f(i, 0, 12) == 0x38d && f(i, 32, 8) == 6 && f(i, 64, 8) == 4);
  atom.op = Sm70AtomOp::Add;
  atom.stride = Sm70Stride::X4;
  i = OK(kAmpere, atom);
  CHECK(f(i, 0, 12) == 0x98c && f(i, 87, 4) == 0 && f(i, 78, 2) == 1 && f(i, 91, 1) == 1);
  CHECK(f(OK(kVolta, atom), 0, 12) == 0x38c);
  atom.type = Sm70AtomType::F32;
  CHECK(enc(kHopper, atom, &i) == Sm70Status::BadOperand);
  atom.space = Sm70MemSpace::Local;
  CHECK(enc(kAmpere, atom, &i) == Sm70Status::BadOperand);

  // LDC R1, c[0x0][0x37c]: 0x0000df00ff017b82 / 0x800; ULDC.64 UR4, c[0x0][0x118]: 0x0000460000047ab9 / 0xa00.
  Sm70Ldc ldc;
  ldc.dst = Sm70Dst::r(1);
  ldc.cb = Sm70Src::cbuf(0, 0x37c);
  i = OK(kAmpere, ldc);
  CHECK(i.low() == 0x0000df00ff017b82ull && i.high() == 0x800);
  Sm70Ldc uldc;
  uldc.uniform = true;
  uldc.dst = Sm70Dst::r(4);
  uldc.cb = Sm70Src::cbuf(0, 0x118);
  uldc.type = Sm70MemType::B64;
  i = OK(kAmpere, uldc);
  CHECK(i.low() == 0x0000460000047ab9ull && i.high() == 0xa00);
  uldc.offset = Sm70Src::ur(1);
  CHECK(enc(kAmpere, uldc, &i) == Sm70Status::BadOperand);   // no register offset before SM 10.0
  i = OK(kBlackwellA, uldc);   // 0x7ac, bit 91, the offset UGPR at 31:24, the 17-bit offset at 53:37
  CHECK(f(i, 0, 12) == 0x7ac && f(i, 91, 1) == 1 && f(i, 24, 8) == 1 && f(i, 37, 17) == 0x118 && f(i, 16, 8) == 4);
  // Bindless: 0x582 with the handle in 29:24 and the offset GPR in 71:64.
  ldc.cb = Sm70Src::bindless_cbuf(5, 0x40);
  ldc.offset = Sm70Src::r(7);
  i = OK(kAmpere, ldc);
  CHECK(f(i, 0, 12) == 0x582 && f(i, 24, 6) == 5 && f(i, 64, 8) == 7 && f(i, 91, 1) == 1 && f(i, 38, 16) == 0x40);
  CHECK(enc(kVolta, ldc, &i) == Sm70Status::WrongGeneration);
  ldc.cb = Sm70Src::r(1);
  CHECK(enc(kAmpere, ldc, &i) == Sm70Status::BadOperand);
  ldc.cb = Sm70Src::cbuf(0, 0);
  ldc.mode = Sm70LdcMode::IndexedSegmented;
  i = OK(kBlackwellB, ldc);
  CHECK(f(i, 0, 12) == 0xb82 && f(i, 78, 2) == 2 && f(i, 24, 8) == 7);
  // LDCG (uniform), CCTL, MEMBAR.
  Sm70Ldcg ldcg;
  ldcg.dst = Sm70Dst::r(2);
  ldcg.addr = Sm70Src::ur(4);
  ldcg.offset = -4;
  i = OK(kAmpere, ldcg);
  CHECK(f(i, 0, 12) == 0x8b8 && f(i, 38, 32) == 0xfffffffc && f(i, 91, 1) == 1 && f(i, 87, 3) == 7);
  CHECK(f(OK(kBlackwellA, ldcg), 0, 12) == 0x9ac);
  ldcg.offset = int64_t{1} << 32;
  CHECK(enc(kAmpere, ldcg, &i) == Sm70Status::OutOfRange);
  Sm70Cctl cctl;
  cctl.op = Sm70CctlOp::IvAll;
  cctl.addr = Sm70Src::r(2);
  cctl.offset = 0x100;
  i = OK(kVolta, cctl);
  CHECK(f(i, 0, 12) == 0x98f && f(i, 24, 8) == 2 && f(i, 32, 32) == 0x100 && f(i, 87, 4) == 4);
  Sm70MemBar membar;
  membar.scope = Sm70MemScope::System;
  i = OK(kVolta, membar);
  CHECK(f(i, 0, 12) == 0x992 && f(i, 76, 3) == 3);

  // Attributes and interpolation.
  Sm70ALd ald;
  ald.dst = Sm70Dst::r(4);
  ald.addr = 0x80;
  ald.comps = 4;
  ald.output = true;
  i = OK(kVolta, ald);
  CHECK(f(i, 0, 12) == 0x321 && f(i, 40, 10) == 0x80 && f(i, 74, 2) == 3 && f(i, 79, 1) == 1 && f(i, 24, 8) == 255 && f(i, 32, 8) == 255);
  ald.comps = 5;
  CHECK(enc(kVolta, ald, &i) == Sm70Status::OutOfRange);
  ald.comps = 1;
  ald.addr = 0x400;
  CHECK(enc(kVolta, ald, &i) == Sm70Status::OutOfRange);
  Sm70ASt ast;
  ast.data = Sm70Src::r(4);
  ast.addr = 0x70;
  ast.comps = 2;
  i = OK(kVolta, ast);
  CHECK(f(i, 0, 12) == 0x322 && f(i, 32, 8) == 4 && f(i, 64, 8) == 255 && f(i, 74, 2) == 1);
  Sm70AL2P al2p;
  al2p.dst = Sm70Dst::r(1);
  al2p.addr = 0x90;
  CHECK(f(OK(kVolta, al2p), 0, 12) == 0x920);
  Sm70Ipa ipa;
  ipa.dst = Sm70Dst::r(0);
  ipa.addr = 0x84;
  ipa.loc = Sm70IpaLoc::Centroid;
  ipa.freq = Sm70IpaFreq::Constant;
  i = OK(kVolta, ipa);
  CHECK(f(i, 0, 12) == 0x326 && f(i, 64, 8) == 0x21 && f(i, 76, 2) == 1 && f(i, 78, 2) == 1 && f(i, 32, 8) == 255 && f(i, 81, 3) == 7);
  ipa.addr = 0x86;
  CHECK(enc(kVolta, ipa, &i) == Sm70Status::OutOfRange);
  ipa.addr = 0x84;
  ipa.offset = Sm70Src::r(3);
  CHECK(enc(kVolta, ipa, &i) == Sm70Status::BadOperand);
  ipa.loc = Sm70IpaLoc::Offset;
  CHECK(f(OK(kVolta, ipa), 32, 8) == 3);
  Sm70Isberd isberd;
  isberd.dst = Sm70Dst::r(1);
  isberd.imm_offset = 0x1234;
  isberd.access = Sm70IsbeAccess::Primitive;
  i = OK(kVolta, isberd);
  CHECK(f(i, 0, 12) == 0x923 && f(i, 40, 16) == 0x1234 && f(i, 76, 2) == 2 && f(i, 74, 2) == 2);
  Sm70Isbewr isbewr;
  isbewr.data = Sm70Src::r(2);
  isbewr.access = Sm70IsbeAccess::Patch;
  CHECK(enc(kVolta, isbewr, &i) == Sm70Status::BadOperand);
  isbewr.access = Sm70IsbeAccess::Attribute;
  i = OK(kVolta, isbewr);
  CHECK(f(i, 0, 12) == 0x927 && f(i, 76, 2) == 3);
  Sm70LdTram tram;
  tram.dst = Sm70Dst::r(1);
  tram.addr = 0x100;
  tram.use_c = true;
  i = OK(kTuring, tram);
  CHECK(f(i, 0, 12) == 0x3ad && f(i, 24, 6) == 63 && f(i, 64, 8) == 0x40 && f(i, 72, 1) == 1 && f(i, 91, 1) == 1);
  CHECK(enc(kVolta, tram, &i) == Sm70Status::WrongGeneration);
  Sm70PixLd pixld;
  pixld.dst = Sm70Dst::r(1);
  pixld.val = Sm70PixVal::MyIndex;
  i = OK(kVolta, pixld);
  CHECK(f(i, 0, 12) == 0x925 && f(i, 78, 3) == 3 && f(i, 81, 3) == 7);
}

// Single-bit corruption of an operand never makes an encoder write outside its fields: every refusal leaves the output untouched.
static void test_refusal_leaves_output() {
  InstructionBits i(128);
  CHECK(i.set(0, 64, 0x1234));
  Sm70FAdd fadd;
  fadd.dst = Sm70Dst::r(1);
  fadd.src0 = Sm70Src::r(2);
  fadd.src1 = Sm70Src::r(254);
  CHECK(Sm70Encoder(kVolta).encode(fadd, &i) == Sm70Status::BadRegister);
  CHECK(i.low() == 0x1234 && i.high() == 0);
  for (uint32_t bit = 0; bit < 8; ++bit) {
    fadd.src1 = Sm70Src::r(static_cast<uint8_t>(1u << bit));
    InstructionBits out(128);
    const Sm70Status status = Sm70Encoder(kVolta).encode(fadd, &out);
    CHECK((status == Sm70Status::Ok) == ((1u << bit) < 253));
    if (status == Sm70Status::Ok) CHECK(f(out, 32, 8) == (1u << bit) && f(out, 105, 23) == 0);
  }
}

int main() {
  test_alu_forms();
  test_uniform_datapath();
  test_arithmetic();
  test_conversions();
  test_control();
  test_memory();
  test_refusal_leaves_output();
  if (g_failed) {
    printf("NvIsaSm70EncoderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvIsaSm70EncoderTest: all passed\n");
  return 0;
}
