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

// Host test of the ir3 typed instruction builders (AdrenoIr3Builder) and the disassembler (AdrenoIr3Disasm): golden words worked out by
// hand from the bit tables of docs/Hardware/Qualcomm/Ir3ShaderIsa.md 11.2 and the Encodings companion, their text in the syntax of 11.7,
// and every refusal (generation, feature, quirk of section 16, register, operand, range).
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Builder.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Disasm.hpp"

using namespace hardware::adreno_ir3;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)
#define CHECK_STATUS(expr, expected) do { const BuildStatus s_ = (expr); if (s_ != (expected)) { printf("FAILED line %d: %s = %s, expected %s\n", __LINE__, #expr, build_status_name(s_), build_status_name(expected)); ++g_failed; } } while (0)

namespace {

ChipInfo gpu(uint32_t id) { return identify_gpu_id(id).value(); }
ChipInfo chip(uint64_t id) { return identify_chip(id).value(); }

void check_text(uint8_t gen, uint64_t word, const char* expected, int line) {
  char buffer[160];
  uint32_t length = 0;
  const DisasmStatus s = disassemble(gen, word, ArrayView<char>(buffer, sizeof(buffer)), &length);
  if (s != DisasmStatus::Ok || strcmp(buffer, expected) != 0 || length != strlen(expected)) {
    printf("FAILED line %d: 0x%016llx disassembles as \"%s\", expected \"%s\"\n", line, (unsigned long long)word, buffer, expected);
    ++g_failed;
  }
}
#define CHECK_TEXT(gen, word, text) check_text(gen, word, text, __LINE__)

// --- golden words --------------------------------------------------------------------------------------------------------------------

void test_cat2() {
  const ChipInfo a630 = gpu(630), a530 = gpu(530), a730 = chip(0x07030001);
  uint64_t w = 0;
  Cat2 add;
  add.op = Encoding::AddF;
  add.dst = regid(0, 0);
  add.src1 = Source::gpr(regid(1, 0));
  add.src2 = Source::gpr(regid(2, 1));
  // 010 | OPC 0 | FULL (52) | SRC2 r2.y (9) << 16 | SRC1 r1.x (4).
  CHECK_STATUS(build_cat2(a630, add, &w), BuildStatus::Ok);
  CHECK_EQ(w, 0x4010000000090004ull);
  CHECK_TEXT(6, w, "add.f r0.x, r1.x, r2.y");

  // Half: FULL = 0, DST_CONV = 0 makes the destination half too; (neg) on source 2 (absneg 1 in bits 15:14 of SRC2).
  Cat2 half = add;
  half.half = true;
  half.src2.absneg = kAbsnegNeg;
  CHECK_STATUS(build_cat2(a630, half, &w), BuildStatus::Ok);
  CHECK_EQ(w, 0x4000000040090004ull);
  CHECK_TEXT(6, w, "add.f hr0.x, hr1.x, (neg)hr2.y");

  // (sy)(ss)(jp)(rpt2)(ul)(sat) with (r) sources.
  Cat2 flags = add;
  flags.flags.sy = flags.flags.ss = flags.flags.jp = flags.flags.ul = true;
  flags.flags.repeat = 2;
  flags.saturate = true;
  flags.src1_r = true;
  CHECK_STATUS(build_cat2(a630, flags, &w), BuildStatus::Ok);
  CHECK_EQ(w, 0x4010000000090004ull | (1ull << 60) | (1ull << 59) | (1ull << 44) | (1ull << 45) | (2ull << 40) | (1ull << 42) | (1ull << 43));
  CHECK_TEXT(6, w, "(sy)(ss)(jp)(rpt2)(ul)(sat)add.f r0.x, (r)r1.x, r2.y");

  // Float table: mul.f r0.x, r1.x, (2.0): SRC2 = 3 | 101 << 11.
  Cat2 mul = add;
  mul.op = Encoding::MulF;
  mul.src2 = Source::flut(3, false);
  CHECK_STATUS(build_cat2(a630, mul, &w), BuildStatus::Ok);
  CHECK_EQ(w, 0x4070000028030004ull);
  CHECK_TEXT(6, w, "mul.f r0.x, r1.x, (2.0)");

  // Compare into p0.x with a condition: cmps.f.lt p0.x, r0.x, c1.z.
  Cat2 cmp;
  cmp.op = Encoding::CmpsF;
  cmp.dst = kRegP0;
  cmp.src1 = Source::gpr(0);
  cmp.src2 = Source::constant(regid(1, 2));
  cmp.cond = kCondLt;
  CHECK_STATUS(build_cat2(a630, cmp, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "cmps.f.lt p0.x, r0.x, c1.z");
  cmp.cond = kCondGe;
  CHECK_STATUS(build_cat2(a630, cmp, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "cmps.f.ge p0.x, r0.x, c1.z");

  // Integer immediate and the bitwise (not).
  Cat2 band;
  band.op = Encoding::AndB;
  band.dst = regid(3, 0);
  band.src1 = Source::gpr(regid(1, 0));
  band.src1.absneg = 1;
  band.src2 = Source::immediate(-5);
  CHECK_STATUS(build_cat2(a630, band, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "and.b r3.x, (not)r1.x, -5");

  // (nopN) on A6xx: N = SRC1_R | SRC2_R << 1, REPEAT 0.
  Cat2 nop = add;
  nop.nop = 2;
  CHECK_STATUS(build_cat2(a630, nop, &w), BuildStatus::Ok);
  CHECK_EQ(w, 0x4010000000090004ull | (1ull << 51));
  CHECK_TEXT(6, w, "(nop2)add.f r0.x, r1.x, r2.y");
  CHECK_STATUS(build_cat2(a530, nop, &w), BuildStatus::MissingFeature);
  nop.flags.repeat = 1;
  CHECK_STATUS(build_cat2(a630, nop, &w), BuildStatus::BadOperand);
  nop.flags.repeat = 0;
  nop.nop = 4;
  CHECK_STATUS(build_cat2(a630, nop, &w), BuildStatus::OutOfRange);

  // bary.f (ei)r0.x, 3, r0.x.
  Cat2 bary;
  bary.op = Encoding::BaryF;
  bary.dst = 0;
  bary.src1 = Source::immediate(3);
  bary.src2 = Source::gpr(0);
  bary.ei = true;
  CHECK_STATUS(build_cat2(a630, bary, &w), BuildStatus::Ok);   // inloc is an immediate or a register
  CHECK_TEXT(6, w, "(ei)bary.f r0.x, 3, r0.x");
  bary.src1 = Source::gpr(regid(4, 0));
  CHECK_STATUS(build_cat2(a630, bary, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "(ei)bary.f r0.x, r4.x, r0.x");
  // The dummy fetch writes r63.x, which no other instruction may name.
  bary.dst = kRegNotUsed;
  bary.src1 = Source::immediate(0);
  bary.flags.ss = true;
  CHECK_STATUS(build_cat2(a630, bary, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "(ss)(ei)bary.f r63.x, 0, r0.x");
  Cat2 not_used = add;
  not_used.dst = kRegNotUsed;
  CHECK_STATUS(build_cat2(a630, not_used, &w), BuildStatus::BadRegister);

  // Refusals.
  Cat2 bad = add;
  bad.src2 = Source::immediate(1);
  CHECK_STATUS(build_cat2(a630, bad, &w), BuildStatus::BadOperand);   // integer immediate on a float operation
  bad = add;
  bad.op = Encoding::AddU;
  bad.src2 = Source::flut(2, false);
  CHECK_STATUS(build_cat2(a630, bad, &w), BuildStatus::BadOperand);   // float table on an integer operation
  bad = add;
  bad.dst = kRegP0;
  CHECK_STATUS(build_cat2(a630, bad, &w), BuildStatus::BadOperand);   // p0 only from compares
  bad = cmp;
  bad.dst = kRegP0 + 1;
  CHECK_STATUS(build_cat2(a530, bad, &w), BuildStatus::BadRegister);   // p0.y from A6xx
  CHECK_STATUS(build_cat2(a630, bad, &w), BuildStatus::Ok);
  bad = add;
  bad.op = Encoding::AndB;
  bad.saturate = true;
  CHECK_STATUS(build_cat2(a630, bad, &w), BuildStatus::BadOperand);   // (sat) not defined on bitwise
  bad = add;
  bad.src1.last = true;
  CHECK_STATUS(build_cat2(a630, bad, &w), BuildStatus::MissingFeature);   // (last) is A7xx+
  CHECK_STATUS(build_cat2(a730, bad, &w), BuildStatus::Ok);
  CHECK_TEXT(7, w, "add.f r0.x, (last)r1.x, r2.y");
  bad = add;
  bad.dst = kRegSharedFirst;
  CHECK_STATUS(build_cat2(gpu(320), bad, &w), BuildStatus::BadRegister);   // shared registers from A5xx
  bad = add;
  bad.dst = kRegA0;
  CHECK_STATUS(build_cat2(a630, bad, &w), BuildStatus::BadOperand);
  bad = add;
  bad.op = Encoding::MgenB;
  CHECK_STATUS(build_cat2(gpu(320), bad, &w), BuildStatus::Quirk);   // bit-field mask broken on A3xx
  bad = add;
  bad.op = Encoding::MadF32;
  CHECK_STATUS(build_cat2(a630, bad, &w), BuildStatus::WrongCategory);
  bad = add;
  bad.op = Encoding::MulFMul2;
  CHECK_STATUS(build_cat2(a630, bad, &w), BuildStatus::WrongGeneration);
  bad = add;
  bad.ei = true;
  CHECK_STATUS(build_cat2(a630, bad, &w), BuildStatus::BadOperand);
  bad = add;
  bad.cond = kCondEq;
  CHECK_STATUS(build_cat2(a630, bad, &w), BuildStatus::BadOperand);
  bad = add;
  bad.flags.repeat = 4;
  CHECK_STATUS(build_cat2(a630, bad, &w), BuildStatus::OutOfRange);
}

void test_cat3() {
  const ChipInfo a630 = gpu(630), a530 = gpu(530), a650 = gpu(650), a660 = gpu(660), a750 = chip(0x43051401), a730 = chip(0x07030001),
                 a740 = chip(0x43050a01), a830 = chip(0x44050001);
  uint64_t w = 0;
  Cat3 mad;
  mad.op = Encoding::MadF32;
  mad.dst = 0;
  mad.src1 = Source::gpr(regid(1, 0));
  mad.src2 = regid(2, 0);
  mad.src3 = Source::gpr(regid(3, 0));
  // 011 | OPC 7 << 55 | SRC2 r2.x (8) << 47 | SRC3 r3.x (12) << 16 | SRC1 r1.x (4).
  CHECK_STATUS(build_cat3(a630, mad, &w), BuildStatus::Ok);
  CHECK_EQ(w, 0x63840000000C0004ull);
  CHECK_TEXT(6, w, "mad.f32 r0.x, r1.x, r2.x, r3.x");
  Cat3 neg = mad;
  neg.mod1 = neg.mod3 = true;
  neg.src3 = Source::constant(regid(5, 1));
  CHECK_STATUS(build_cat3(a630, neg, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "mad.f32 r0.x, (neg)r1.x, r2.x, (neg)c5.y");

  // sel.b32 takes no modifiers.
  Cat3 sel = mad;
  sel.op = Encoding::SelB32;
  CHECK_STATUS(build_cat3(a630, sel, &w), BuildStatus::Ok);
  sel.mod1 = true;
  CHECK_STATUS(build_cat3(a630, sel, &w), BuildStatus::BadOperand);

  // cat3_rel_offset_0_quirk (A3xx-A5xx).
  Cat3 rel = mad;
  rel.src3 = Source::relative_gpr(0);
  CHECK_STATUS(build_cat3(a530, rel, &w), BuildStatus::Quirk);
  CHECK_STATUS(build_cat3(a630, rel, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "mad.f32 r0.x, r1.x, r2.x, r<a0.x>");
  rel.src3 = Source::relative_const(-2);
  CHECK_STATUS(build_cat3(a530, rel, &w), BuildStatus::Ok);
  CHECK_TEXT(5, w, "mad.f32 r0.x, r1.x, r2.x, c<a0.x - 2>");

  // dp2acc: A6xx gen3 and A7xx; dp4acc: gen4+, signed x signed from A7xx gen3; unsigned (sat) refused.
  Cat3 dp = mad;
  dp.op = Encoding::Dp2acc;
  CHECK_STATUS(build_cat3(a630, dp, &w), BuildStatus::MissingFeature);
  CHECK_STATUS(build_cat3(a650, dp, &w), BuildStatus::Ok);
  CHECK_STATUS(build_cat3(a830, dp, &w), BuildStatus::WrongGeneration);
  dp.op = Encoding::Dp4acc;
  CHECK_STATUS(build_cat3(a650, dp, &w), BuildStatus::MissingFeature);
  CHECK_STATUS(build_cat3(a660, dp, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "dp4acc r0.x, (unsigned)r1.x, (unsigned)r2.x, r3.x");
  dp.mod1 = dp.mod2 = true;
  CHECK_STATUS(build_cat3(a660, dp, &w), BuildStatus::MissingFeature);
  CHECK_STATUS(build_cat3(a750, dp, &w), BuildStatus::Ok);
  dp.mod1 = dp.mod2 = false;
  dp.saturate = true;
  CHECK_STATUS(build_cat3(a660, dp, &w), BuildStatus::Quirk);
  dp.mod1 = true;
  CHECK_STATUS(build_cat3(a660, dp, &w), BuildStatus::Ok);

  Cat3 bf = mad;
  bf.op = Encoding::Mad32Bf16;
  CHECK_STATUS(build_cat3(a730, bf, &w), BuildStatus::MissingFeature);
  CHECK_STATUS(build_cat3(a740, bf, &w), BuildStatus::Ok);
  CHECK_STATUS(build_cat3(a630, bf, &w), BuildStatus::WrongGeneration);

  // The A8xx cat3 forms: float table and 8-bit immediate.
  Cat3 lut = mad;
  lut.src3 = Source::flut(2, false);
  CHECK_STATUS(build_cat3(a630, lut, &w), BuildStatus::MissingFeature);
  CHECK_STATUS(build_cat3(a830, lut, &w), BuildStatus::Ok);
  CHECK_TEXT(8, w, "mad.f32 r0.x, r1.x, r2.x, (1.0)");
  Cat3 imm = mad;
  imm.op = Encoding::MadU24;
  imm.src3 = Source::immediate(-7);
  CHECK_STATUS(build_cat3(a830, imm, &w), BuildStatus::Ok);
  CHECK_TEXT(8, w, "mad.u24 r0.x, r1.x, r2.x, -7");
  imm.src3 = Source::immediate(200);
  CHECK_STATUS(build_cat3(a830, imm, &w), BuildStatus::OutOfRange);
  lut.op = Encoding::MadU24;
  CHECK_STATUS(build_cat3(a830, lut, &w), BuildStatus::BadOperand);

  // Alternate bitwise forms: FULL at bit 42.
  Cat3 shr = mad;
  shr.op = Encoding::Shrm;
  shr.half = true;
  CHECK_STATUS(build_cat3(a630, shr, &w), BuildStatus::Ok);
  CHECK_EQ(w & (1ull << 42), 0);
  CHECK_TEXT(6, w, "shrm hr0.x, hr1.x, hr2.x, hr3.x");
  shr.half = false;
  CHECK_STATUS(build_cat3(a630, shr, &w), BuildStatus::Ok);
  CHECK_EQ(w & (1ull << 42), 1ull << 42);
  CHECK_STATUS(build_cat3(gpu(420), shr, &w), BuildStatus::WrongGeneration);
  Cat3 halfmad = mad;
  halfmad.half = true;
  CHECK_STATUS(build_cat3(a630, halfmad, &w), BuildStatus::BadOperand);   // size is the opcode's

  // (nopN) in cat3 uses bit 15 for SRC2_R.
  Cat3 nop = mad;
  nop.nop = 3;
  CHECK_STATUS(build_cat3(a630, nop, &w), BuildStatus::Ok);
  CHECK_EQ(w, 0x63840000000C0004ull | (1ull << 43) | (1ull << 15));
  CHECK_TEXT(6, w, "(nop3)mad.f32 r0.x, r1.x, r2.x, r3.x");
  Cat3 badreg = mad;
  badreg.src2 = kRegA0;
  CHECK_STATUS(build_cat3(a630, badreg, &w), BuildStatus::BadRegister);
}

void test_cat0_cat1() {
  const ChipInfo a630 = gpu(630), a530 = gpu(530), a320 = gpu(320), a420 = gpu(420), a730 = chip(0x07030001), a660 = gpu(660),
                 a740 = chip(0x43050a01), a830 = chip(0x44050001);
  uint64_t w = 0;
  Cat0 nop;
  nop.flags.repeat = 2;
  CHECK_STATUS(build_cat0(a630, nop, &w), BuildStatus::Ok);
  CHECK_EQ(w, 0x0000020000000000ull);
  CHECK_TEXT(6, w, "(rpt2)nop");
  Cat0 end;
  end.op = Encoding::End;
  CHECK_STATUS(build_cat0(a630, end, &w), BuildStatus::Ok);
  CHECK_EQ(w, 0x0300000000000000ull);
  CHECK_TEXT(6, w, "end");
  end.flags.repeat = 1;
  CHECK_STATUS(build_cat0(a630, end, &w), BuildStatus::BadOperand);

  Cat0 br;
  br.op = Encoding::Br;
  br.offset = 4;
  CHECK_STATUS(build_cat0(a630, br, &w), BuildStatus::Ok);
  CHECK_EQ(w, 0x0080000000000004ull);
  CHECK_TEXT(6, w, "br p0.x, #4");
  br.comp1 = 1;
  br.inv1 = true;
  CHECK_STATUS(build_cat0(a630, br, &w), BuildStatus::Ok);
  CHECK_EQ(w, 0x00B0000000000004ull);
  CHECK_TEXT(6, w, "br !p0.y, #4");
  CHECK_STATUS(build_cat0(a530, br, &w), BuildStatus::BadRegister);   // one predicate before A6xx
  br.comp1 = 0;
  br.inv1 = false;
  br.offset = -40000;
  CHECK_STATUS(build_cat0(a320, br, &w), BuildStatus::OutOfRange);    // 16-bit offsets on A3xx
  CHECK_STATUS(build_cat0(a420, br, &w), BuildStatus::Ok);            // 20-bit on A4xx
  CHECK_TEXT(4, w, "br p0.x, #-40000");
  br.offset = 600000;
  CHECK_STATUS(build_cat0(a420, br, &w), BuildStatus::OutOfRange);

  Cat0 brao;
  brao.op = Encoding::Brao;
  brao.comp1 = 0;
  brao.comp2 = 3;
  brao.inv2 = true;
  brao.offset = -3;
  CHECK_STATUS(build_cat0(a630, brao, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "brao p0.x, !p0.w, #-3");

  Cat0 kill;
  kill.op = Encoding::Kill;
  kill.offset = 1;
  CHECK_STATUS(build_cat0(a630, kill, &w), BuildStatus::BadOperand);   // kill has no branch offset
  kill.offset = 0;
  CHECK_STATUS(build_cat0(a630, kill, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "kill p0.x");

  Cat0 eq;
  eq.eq = true;
  CHECK_STATUS(build_cat0(a530, eq, &w), BuildStatus::MissingFeature);
  CHECK_STATUS(build_cat0(a630, eq, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "(eq)nop");
  Cat0 eolm;
  eolm.eolm = eolm.eogm = true;
  eolm.flags.sy = true;
  CHECK_STATUS(build_cat0(a630, eolm, &w), BuildStatus::MissingFeature);
  CHECK_STATUS(build_cat0(a730, eolm, &w), BuildStatus::Ok);
  CHECK_TEXT(7, w, "(sy)(eolm)(eogm)nop");
  eolm.op = Encoding::Br;
  CHECK_STATUS(build_cat0(a730, eolm, &w), BuildStatus::BadOperand);   // only the forms without a condition
  Cat0 getlast;
  getlast.op = Encoding::Getlast;
  getlast.cluster = 2;
  getlast.offset = 5;
  CHECK_STATUS(build_cat0(a530, getlast, &w), BuildStatus::WrongGeneration);
  CHECK_STATUS(build_cat0(a630, getlast, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "getlast.w8 #5");
  Cat0 brac;
  brac.op = Encoding::Brac;
  brac.index = 7;
  brac.offset = 2;
  CHECK_STATUS(build_cat0(a630, brac, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "brac.7 #2");
  Cat0 ul;
  ul.flags.ul = true;
  CHECK_STATUS(build_cat0(a630, ul, &w), BuildStatus::BadOperand);

  // mov.f32f32 r1.x, c2.y: 001 | [54:53] = 01 | SRC_TYPE 1 << 50 | DST_TYPE 1 << 46 | DST 4 << 32 | SRC 9.
  Cat1Mov mov;
  mov.dst = regid(1, 0);
  mov.src = Source::constant(regid(2, 1));
  CHECK_STATUS(build_mov(a630, mov, &w), BuildStatus::Ok);
  CHECK_EQ(w, 0x2024400400000009ull);
  CHECK_TEXT(6, w, "mov.f32f32 r1.x, c2.y");
  Cat1Mov cov = mov;
  cov.src = Source::gpr(regid(3, 2));
  cov.dst_type = kTypeS32;
  cov.round = 1;
  cov.saturate = true;
  CHECK_STATUS(build_mov(a630, cov, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "cov.f32s32 (even)(sat)r1.x, r3.z");
  Cat1Mov imm = mov;
  imm.src = Source::immediate(0x3f800000);
  CHECK_STATUS(build_mov(a630, imm, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "mov.f32f32 r1.x, (0x3f800000)");
  imm.src_type = imm.dst_type = kTypeF16;
  imm.src = Source::immediate(0x3c00);
  CHECK_STATUS(build_mov(a630, imm, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "mov.f16f16 hr1.x, h(0x3c00)");
  imm.src_type = imm.dst_type = kTypeS32;
  imm.src = Source::immediate(-12);
  CHECK_STATUS(build_mov(a630, imm, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "mov.s32s32 r1.x, -12");
  imm.src_type = imm.dst_type = kTypeF16;
  imm.src = Source::immediate(0x12345);
  CHECK_STATUS(build_mov(a630, imm, &w), BuildStatus::OutOfRange);
  Cat1Mov rel = mov;
  rel.dst = 4;
  rel.dst_relative = true;
  rel.src = Source::relative_gpr(-3);
  CHECK_STATUS(build_mov(a630, rel, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "mov.f32f32 r<a0.x + 4>, r<a0.x - 3>");
  Cat1Mov flut = mov;
  flut.src = Source::flut(2, false);
  CHECK_STATUS(build_mov(a630, flut, &w), BuildStatus::BadOperand);

  // mova a0.x, hr1.x is mov with DST 0xf4 and both types s16.
  CHECK_STATUS(build_mova(a630, Source::gpr(regid(1, 0)), InstrFlags{}, &w), BuildStatus::Ok);
  CHECK_EQ(w, 0x2000000000000000ull | (4ull << 50) | (4ull << 46) | (0xf4ull << 32) | 4);
  CHECK_TEXT(6, w, "mova a0.x, hr1.x");
  CHECK_STATUS(build_mova1(a420, Source::immediate(3), InstrFlags{}, &w), BuildStatus::BadRegister);   // a1.x from A5xx
  CHECK_STATUS(build_mova1(a530, Source::immediate(3), InstrFlags{}, &w), BuildStatus::Ok);
  CHECK_TEXT(5, w, "mova1 a1.x, 3");
  Cat1Mov to_a0 = mov;
  to_a0.dst = kRegA0;
  CHECK_STATUS(build_mov(a630, to_a0, &w), BuildStatus::BadOperand);

  // has_salu_int_narrowing_quirk (A8xx): GPR -> shared integer narrowing.
  Cat1Mov narrow;
  narrow.dst = kRegSharedFirst;
  narrow.src = Source::gpr(regid(1, 0));
  narrow.src_type = kTypeU32;
  narrow.dst_type = kTypeU16;
  CHECK_STATUS(build_mov(a830, narrow, &w), BuildStatus::Quirk);
  CHECK_STATUS(build_mov(a740, narrow, &w), BuildStatus::Ok);
  narrow.src = Source::constant(0);
  CHECK_STATUS(build_mov(a830, narrow, &w), BuildStatus::Ok);

  // movs: A6xx gen4+, no u8, and on A6xx no half -> half (QCTDD06363318).
  Cat1Movs movs;
  movs.dst = regid(2, 0);
  movs.src = regid(3, 0);
  movs.invocation = 5;
  CHECK_STATUS(build_movs(a630, movs, &w), BuildStatus::MissingFeature);
  CHECK_STATUS(build_movs(a660, movs, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "movs.u32u32 r2.x, r3.x, 5");
  movs.src_type = movs.dst_type = kTypeF16;
  CHECK_STATUS(build_movs(a660, movs, &w), BuildStatus::Quirk);
  CHECK_STATUS(build_movs(a740, movs, &w), BuildStatus::Ok);
  movs.src_type = movs.dst_type = kTypeU8;
  CHECK_STATUS(build_movs(a740, movs, &w), BuildStatus::Quirk);
  movs.src_type = movs.dst_type = kTypeU32;
  movs.from_a0 = true;
  movs.invocation = 0;
  CHECK_STATUS(build_movs(a740, movs, &w), BuildStatus::Ok);
  CHECK_TEXT(7, w, "movs.u32u32 r2.x, r3.x, a0.x");

  CHECK_STATUS(build_mova_r(a740, Source::gpr(regid(48, 0)), 0, 1, false, InstrFlags{}, &w), BuildStatus::MissingFeature);
  CHECK_STATUS(build_mova_r(a830, Source::gpr(regid(12, 0)), 0, 1, true, InstrFlags{}, &w), BuildStatus::Ok);
  CHECK_TEXT(8, w, "mova.r (sat)a0.x, hr12.x, 0, 1");
  CHECK_STATUS(build_mova_r(a830, Source::gpr(regid(12, 0)), 0x200, 1, false, InstrFlags{}, &w), BuildStatus::OutOfRange);

  InstrFlags rpt3;
  rpt3.repeat = 3;
  CHECK_STATUS(build_movmsk(a630, regid(4, 0), rpt3, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "(rpt3)movmsk.w128 r4.x");
  CHECK_STATUS(build_movmsk(a630, regid(47, 2), rpt3, &w), BuildStatus::BadRegister);   // runs past r47.w

  Cat1Multi gat;
  gat.op = Encoding::Gat;
  gat.dst[0] = regid(4, 0);
  gat.src[0] = regid(1, 0);
  gat.src[1] = regid(2, 1);
  gat.src[2] = regid(3, 2);
  gat.src[3] = regid(0, 3);
  CHECK_STATUS(build_cat1_multi(gpu(420), gat, &w), BuildStatus::WrongGeneration);
  CHECK_STATUS(build_cat1_multi(a530, gat, &w), BuildStatus::Ok);
  CHECK_TEXT(5, w, "gat.u32u32 r4.x, r1.x, r2.y, r3.z, r0.w");
  gat.flags.repeat = 1;
  CHECK_STATUS(build_cat1_multi(a530, gat, &w), BuildStatus::BadOperand);
}

void test_cat4_cat5() {
  const ChipInfo a630 = gpu(630), a530 = gpu(530), a660 = gpu(660), a740 = chip(0x43050a01);
  uint64_t w = 0;
  Cat4 rcp;
  rcp.dst = 0;
  rcp.src = Source::gpr(regid(1, 0));
  CHECK_STATUS(build_cat4(a630, rcp, &w), BuildStatus::Ok);
  CHECK_EQ(w, 0x8010000000000004ull);
  CHECK_TEXT(6, w, "rcp r0.x, r1.x");
  rcp.saturate = true;
  CHECK_STATUS(build_cat4(a630, rcp, &w), BuildStatus::Quirk);   // (sat) ignored on cat4 on A6xx
  CHECK_STATUS(build_cat4(a530, rcp, &w), BuildStatus::Ok);
  CHECK_EQ(w, 0x8010000000000004ull | (1ull << 42));
  CHECK_STATUS(build_cat4(a740, rcp, &w), BuildStatus::Ok);
  rcp.saturate = false;
  rcp.src = Source::immediate(1);
  CHECK_STATUS(build_cat4(a630, rcp, &w), BuildStatus::BadOperand);

  // sam (f32)(xyzw)r0.x, r1.x, s#2, t#3.
  Cat5 sam;
  sam.dst = 0;
  sam.src1 = regid(1, 0);
  sam.select.has_samp = sam.select.has_tex = true;
  sam.select.samp = 2;
  sam.select.tex = 3;
  CHECK_STATUS(build_cat5(a630, sam, &w), BuildStatus::Ok);
  CHECK_EQ(w, 0xA0C01F0006400009ull);
  CHECK_TEXT(6, w, "sam (f32)(xyzw)r0.x, r1.x, s#2, t#3");
  Cat5 arr = sam;
  arr.array = arr.is_3d = true;
  arr.flags.sy = true;
  arr.wrmask = 0x3;
  arr.type = kTypeF16;
  arr.full = false;
  CHECK_STATUS(build_cat5(a630, arr, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "(sy)sam.3d.a (f16)(xy)hr0.x, hr1.x, s#2, t#3");
  Cat5 rck = sam;
  rck.rck = true;
  CHECK_STATUS(build_cat5(a630, rck, &w), BuildStatus::BadOperand);   // write mask x only
  rck.wrmask = 1;
  CHECK_STATUS(build_cat5(a530, rck, &w), BuildStatus::MissingFeature);
  CHECK_STATUS(build_cat5(a630, rck, &w), BuildStatus::Ok);
  CHECK_EQ((w >> 44) & 7, 7);
  CHECK_TEXT(6, w, "sam.rck (u32)(x)r0.x, r1.x, s#2, t#3");
  Cat5 type7 = sam;
  type7.type = kCat5TypeRck;
  CHECK_STATUS(build_cat5(a630, type7, &w), BuildStatus::BadOperand);
  // Bindless, immediate descriptor mode on A6xx+ only.
  Cat5 bindless = sam;
  bindless.select.s2en = true;
  bindless.select.mode = DescMode::BindlessImmediate;
  bindless.select.base = 3;
  CHECK_STATUS(build_cat5(a530, bindless, &w), BuildStatus::MissingFeature);
  CHECK_STATUS(build_cat5(a630, bindless, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "sam.bindless.base3 (f32)(xyzw)r0.x, r1.x, s#2, t#3");
  Cat5 nonuni = sam;
  nonuni.select.s2en = true;
  nonuni.select.mode = DescMode::BindlessNonuniform;
  nonuni.select.src3_is_register = true;
  nonuni.select.src3_reg = regid(5, 0);
  CHECK_STATUS(build_cat5(a630, nonuni, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "sam.bindless.nonuniform.base0 (f32)(xyzw)r0.x, r1.x, r5.x");
  // isam.v needs A6xx gen4.
  Cat5 isam = sam;
  isam.op = Encoding::Isam;
  isam.sv = true;
  isam.type = kTypeU32;
  CHECK_STATUS(build_cat5(a630, isam, &w), BuildStatus::MissingFeature);
  CHECK_STATUS(build_cat5(a660, isam, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "isam.v (u32)(xyzw)r0.x, r1.x, s#2, t#3");
  isam.sv = false;
  isam.one_d = true;
  CHECK_STATUS(build_cat5(a630, isam, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "isam.1d (u32)(xyzw)r0.x, r1.x, s#2, t#3");
  Cat5 clp = sam;
  clp.one_d = true;
  CHECK_STATUS(build_cat5(a630, clp, &w), BuildStatus::BadOperand);   // sam has CLP, not 1D
  Cat5 ss = sam;
  ss.flags.ss = true;
  CHECK_STATUS(build_cat5(a630, ss, &w), BuildStatus::BadOperand);    // cat5 has no (ss)
  Cat5 tc = sam;
  tc.op = Encoding::Tcinv;
  CHECK_STATUS(build_cat5(a630, tc, &w), BuildStatus::WrongCategory);
  CHECK_STATUS(build_tcinv(a630, InstrFlags{}, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "tcinv");
  Cat5 noreg = sam;
  noreg.src1 = kRegA0;
  CHECK_STATUS(build_cat5(a630, noreg, &w), BuildStatus::BadRegister);
}

void test_cat6_cat7() {
  const ChipInfo a630 = gpu(630), a530 = gpu(530), a650 = gpu(650), a660 = gpu(660), a730 = chip(0x07030001), a750 = chip(0x43051401),
                 a830 = chip(0x44050001);
  uint64_t w = 0;
  // ldg.u32 r0.x, g[r2.x+4], 1: 110 | TYPE 3 << 49 | SIZE 1 << 24 | bit 23 | SRC1 8 << 14 | OFF 4 << 1 | bit 0.
  CHECK_STATUS(build_ldg(a630, 0, regid(2, 0), 4, kTypeU32, 1, InstrFlags{}, &w), BuildStatus::Ok);
  CHECK_EQ(w, 0xC006000001820009ull);
  CHECK_TEXT(6, w, "ldg.u32 r0.x, g[r2.x+4], 1");
  CHECK_STATUS(build_ldg(a630, 0, regid(2, 0), 4, kTypeU32, 5, InstrFlags{}, &w), BuildStatus::OutOfRange);
  CHECK_STATUS(build_ldg(a630, regid(47, 2), regid(2, 0), 4, kTypeU32, 4, InstrFlags{}, &w), BuildStatus::BadRegister);
  CHECK_STATUS(build_ldg(a630, 0, regid(2, 0), 5000, kTypeU32, 1, InstrFlags{}, &w), BuildStatus::OutOfRange);
  InstrFlags ss;
  ss.ss = true;
  CHECK_STATUS(build_ldg(a630, 0, regid(2, 0), 4, kTypeU32, 1, ss, &w), BuildStatus::BadOperand);   // cat6 has no (ss)

  CHECK_STATUS(build_stg(a630, regid(2, 0), -260, regid(5, 0), kTypeF32, 4, InstrFlags{}, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "stg.f32 g[r2.x-260], r5.x, 4");
  CHECK_STATUS(build_local_load(a630, Encoding::Ldl, regid(1, 0), regid(0, 0), 16, kTypeU32, 2, InstrFlags{}, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "ldl.u32 r1.x, l[r0.x+16], 2");
  CHECK_STATUS(build_local_load(a630, Encoding::Ldp, regid(1, 0), regid(0, 0), 0, kTypeU32, 1, InstrFlags{}, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "ldp.u32 r1.x, p[r0.x], 1");
  CHECK_STATUS(build_local_load(a630, Encoding::Stl, regid(1, 0), regid(0, 0), 0, kTypeU32, 1, InstrFlags{}, &w), BuildStatus::WrongCategory);
  CHECK_STATUS(build_local_store(a630, Encoding::Stl, regid(0, 0), 300, regid(2, 0), kTypeU32, 1, InstrFlags{}, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "stl.u32 l[r0.x+300], r2.x, 1");
  CHECK_STATUS(build_ldlv(a630, regid(3, 0), 8, kTypeF32, 4, InstrFlags{}, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "ldlv.f32 r3.x, l[8], 4");

  Cat6Ldc ldc;
  ldc.dst = regid(4, 0);
  ldc.ubo = 1;
  ldc.offset = 2;
  ldc.components = 4;
  CHECK_STATUS(build_ldc(a530, ldc, &w), BuildStatus::WrongGeneration);
  CHECK_STATUS(build_ldc(a630, ldc, &w), BuildStatus::Ok);
  CHECK(decode(w, 6).encoding == Encoding::LdcA6p);
  ldc.offset_shared = true;
  ldc.offset_immediate = false;
  ldc.offset = kRegSharedFirst;
  CHECK_STATUS(build_ldc(a630, ldc, &w), BuildStatus::MissingFeature);
  CHECK_STATUS(build_ldc(a830, ldc, &w), BuildStatus::Ok);
  ldc.offset = regid(1, 0);
  CHECK_STATUS(build_ldc(a830, ldc, &w), BuildStatus::BadOperand);   // SP set but the register is not shared
  Cat6Ldc ldck;
  ldck.to_constants = true;
  ldck.load_size = 16;
  CHECK_STATUS(build_ldc(a630, ldck, &w), BuildStatus::Ok);
  CHECK(decode(w, 6).encoding == Encoding::LdcK);
  int64_t size = 0;
  CHECK(read_field(Encoding::LdcK, w, Field::LoadSizeMinusOne, &size) && size == 15);

  CHECK_STATUS(build_ldg_k(a630, ConstDst{true, 4}, regid(2, 0), 0, 4, InstrFlags{}, &w), BuildStatus::Ok);
  CHECK(decode(w, 6).encoding == Encoding::LdgK);
  CHECK_STATUS(build_ldg_k(a530, ConstDst{false, 4}, regid(2, 0), 0, 4, InstrFlags{}, &w), BuildStatus::WrongGeneration);
  CHECK_STATUS(build_stc(a530, ConstDst{false, 8}, regid(2, 0), kTypeU32, 4, InstrFlags{}, &w), BuildStatus::WrongGeneration);
  CHECK_STATUS(build_stc(a630, ConstDst{false, 8}, regid(2, 0), kTypeU32, 4, InstrFlags{}, &w), BuildStatus::Ok);
  CHECK(decode(w, 6).encoding == Encoding::Stc);
  CHECK_STATUS(build_stsc(a630, 300, regid(2, 0), kTypeU32, 4, InstrFlags{}, &w), BuildStatus::WrongGeneration);
  CHECK_STATUS(build_stsc(a730, 300, regid(2, 0), kTypeU32, 4, InstrFlags{}, &w), BuildStatus::Ok);
  CHECK(decode(w, 7).encoding == Encoding::Stsc);
  CHECK_STATUS(build_shfl(a630, regid(1, 0), regid(2, 0), 1, true, 1, kTypeU32, InstrFlags{}, &w), BuildStatus::Ok);
  CHECK(decode(w, 6).encoding == Encoding::Shfl);
  CHECK_STATUS(build_shfl(a630, regid(1, 0), regid(2, 0), 1, true, 4, kTypeU32, InstrFlags{}, &w), BuildStatus::OutOfRange);
  CHECK_STATUS(build_get_id(a650, Encoding::Getfiberid, regid(1, 0), InstrFlags{}, &w), BuildStatus::MissingFeature);
  CHECK_STATUS(build_get_id(a660, Encoding::Getfiberid, regid(1, 0), InstrFlags{}, &w), BuildStatus::Ok);
  CHECK_STATUS(build_get_id(a530, Encoding::Getwid, regid(1, 0), InstrFlags{}, &w), BuildStatus::Ok);
  CHECK_STATUS(build_get_id(gpu(420), Encoding::Getwid, regid(1, 0), InstrFlags{}, &w), BuildStatus::WrongGeneration);

  // bar: e002... with R (52) and W (51).
  Cat7 bar;
  bar.r = bar.w = true;
  CHECK_STATUS(build_cat7(a630, bar, &w), BuildStatus::Ok);
  CHECK_EQ(w, 0xE01A000000000000ull);
  CHECK_TEXT(6, w, "bar.r.w");
  Cat7 fence;
  fence.op = Encoding::Fence;
  fence.g = fence.l = true;
  fence.flags.ss = true;
  CHECK_STATUS(build_cat7(a630, fence, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "(ss)fence.g.l");
  Cat7 sleep;
  sleep.op = Encoding::Sleep;
  sleep.long_sleep = true;
  CHECK_STATUS(build_cat7(a630, sleep, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "sleep.l");
  sleep.w = true;
  CHECK_STATUS(build_cat7(a630, sleep, &w), BuildStatus::BadOperand);
  Cat7 cache;
  cache.op = Encoding::Dccln;
  cache.all = true;
  CHECK_STATUS(build_cat7(a630, cache, &w), BuildStatus::Ok);
  CHECK_TEXT(6, w, "dccln.all");
  Cat7 ccinv;
  ccinv.op = Encoding::Ccinv;
  CHECK_STATUS(build_cat7(a630, ccinv, &w), BuildStatus::WrongGeneration);
  CHECK_STATUS(build_cat7(a730, ccinv, &w), BuildStatus::Ok);
  Cat7 lock;
  lock.op = Encoding::Lock;
  lock.flags.ss = lock.flags.sy = lock.flags.jp = true;
  CHECK_STATUS(build_cat7(a730, lock, &w), BuildStatus::Ok);
  CHECK_TEXT(7, w, "(sy)(ss)(jp)lock");

  Alias alias;
  alias.src = Source::constant(regid(4, 1));
  alias.dst = regid(40, 0);
  alias.table_size = 2;
  CHECK_STATUS(build_alias(a630, alias, &w), BuildStatus::WrongGeneration);
  CHECK_STATUS(build_alias(a730, alias, &w), BuildStatus::Ok);
  CHECK_TEXT(7, w, "alias.tex.f32.1 r40.x, c4.y");
  Alias imm16 = alias;
  imm16.size32 = false;
  imm16.bits = true;
  imm16.src = Source::immediate(0x1234);
  CHECK_STATUS(build_alias(a730, imm16, &w), BuildStatus::Ok);
  CHECK_TEXT(7, w, "alias.tex.b16.1 hr40.x, h(0x1234)");
  Alias rt = alias;
  rt.scope = 1;
  rt.dst = (2 << 2) | 1;
  CHECK_STATUS(build_alias(a730, rt, &w), BuildStatus::MissingFeature);
  CHECK_STATUS(build_alias(a750, rt, &w), BuildStatus::Ok);
  CHECK_TEXT(7, w, "alias.rt.f32.1 rt2.y, c4.y");
  rt.table_size = 17;
  CHECK_STATUS(build_alias(a750, rt, &w), BuildStatus::OutOfRange);

  // build_raw: the generic path with register checks.
  const FieldValue atomic[] = {{Field::Src1, regid(2, 0)}, {Field::Src2, regid(3, 0)}, {Field::Dst, regid(4, 0)}, {Field::Type, kTypeU32}};
  CHECK_STATUS(build_raw(a630, Encoding::AtomicGAdd, ArrayView<const FieldValue>(atomic), &w), BuildStatus::Ok);
  CHECK(decode(w, 6).encoding == Encoding::AtomicGAdd);
  const FieldValue bad_atomic[] = {{Field::Src1, regid(2, 0)}, {Field::Src2, 0xe0}, {Field::Dst, regid(4, 0)}};
  CHECK_STATUS(build_raw(a630, Encoding::AtomicGAdd, ArrayView<const FieldValue>(bad_atomic), &w), BuildStatus::BadRegister);
  const FieldValue immediate_src2[] = {{Field::Src1, regid(2, 0)}, {Field::Src2Im, 1}, {Field::Src2, 0xe0}, {Field::Dst, regid(4, 0)}};
  CHECK_STATUS(build_raw(a630, Encoding::AtomicGAdd, ArrayView<const FieldValue>(immediate_src2), &w), BuildStatus::Ok);
  CHECK_STATUS(build_raw(a530, Encoding::AtomicGAdd, ArrayView<const FieldValue>(atomic), &w), BuildStatus::WrongGeneration);
  const FieldValue unknown[] = {{Field::Wrmask, 1}};
  CHECK_STATUS(build_raw(a630, Encoding::AtomicGAdd, ArrayView<const FieldValue>(unknown), &w), BuildStatus::BadOperand);
}

void test_branch_helpers() {
  CHECK(is_branch(Encoding::Br) && is_branch(Encoding::Jump) && is_branch(Encoding::Shps) && is_branch(Encoding::Getone));
  CHECK(!is_branch(Encoding::Kill) && !is_branch(Encoding::End) && !is_branch(Encoding::Nop));
  uint64_t w = 0;
  Cat0 braa;
  braa.op = Encoding::Braa;
  braa.comp1 = 1;
  braa.comp2 = 2;
  CHECK_STATUS(build_cat0(gpu(630), braa, &w), BuildStatus::Ok);
  CHECK_EQ(cat0_condition_components(Encoding::Braa, w), 0x6);
  CHECK_EQ(cat0_condition_components(Encoding::Predt, 0), 0x1);
  CHECK_EQ(cat0_condition_components(Encoding::Jump, 0), 0);
}

void test_disasm_edges() {
  char small[8];
  uint32_t length = 0;
  // A word no encoding matches: cat2 opcode 8 does not exist.
  const uint64_t invalid = 0x4000000000000000ull | (8ull << 53);
  char buffer[256];
  CHECK(disassemble(6, invalid, ArrayView<char>(buffer, sizeof(buffer)), &length) == DisasmStatus::Invalid);
  CHECK(strcmp(buffer, "(invalid 0x4100000000000000)") == 0);
  // Truncation keeps a NUL-terminated prefix.
  CHECK(disassemble(6, 0x4010000000090004ull, ArrayView<char>(small, sizeof(small)), &length) == DisasmStatus::Truncated);
  CHECK(length == 7 && strcmp(small, "add.f r") == 0);
  CHECK(disassemble(6, 0x4010000000090004ull, ArrayView<char>(), &length) == DisasmStatus::Truncated);
  // Every encoding's own pattern disassembles on every generation it exists on without overrunning (the text is not checked).
  for (uint32_t i = 0; i < kEncodingCount; ++i) {
    for (uint8_t gen = kEncodingGenMin[i]; gen <= kEncodingGenMax[i]; ++gen) {
      const DisasmStatus s = disassemble(gen, kEncodingValue[i], ArrayView<char>(buffer, sizeof(buffer)), &length);
      CHECK(s != DisasmStatus::Truncated);
      CHECK(length < sizeof(buffer));
    }
  }
  // Every single-bit flip of a few golden words disassembles (valid or invalid) within the buffer.
  const uint64_t words[] = {0x4010000000090004ull, 0x63840000000C0004ull, 0xA0C01F0006400009ull, 0xC006000001820009ull, 0x2024400400000009ull};
  for (const uint64_t base : words) {
    for (uint32_t bit = 0; bit < 64; ++bit) {
      for (uint8_t gen = 3; gen <= 8; ++gen) {
        const DisasmStatus s = disassemble(gen, base ^ (1ull << bit), ArrayView<char>(buffer, sizeof(buffer)), &length);
        CHECK(s != DisasmStatus::Truncated && buffer[length] == '\0');
      }
    }
  }
}

}  // namespace

int main() {
  test_cat2();
  test_cat3();
  test_cat0_cat1();
  test_cat4_cat5();
  test_cat6_cat7();
  test_branch_helpers();
  test_disasm_edges();
  if (g_failed) {
    printf("AdrenoIr3BuilderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoIr3BuilderTest: all passed\n");
  return 0;
}
