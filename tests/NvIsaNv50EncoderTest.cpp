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

// Host test of the NV50 arithmetic, logic, conversion and move encoder (NvIsaNv50Encoder.cpp). Each word is worked out from the codegen
// tables of docs/Hardware/Nvidia/ShaderIsa.Nv50Tesla.md (Form_MAD / Form_ADD / Form_IMM, setSrcFileBits, the per-operation rows) and checked
// a second time by decoding it with the envydis tables of ShaderIsa.Nv50Envydis.md, which must read every bit.
//
// Worked example, FADD $r1 $r2 $r3 (long): word 0 = 0xb0000000 (FADD) | 1 (long) | 1 << 2 (dst) | 2 << 9 (src0) = 0xb0000405; word 1 =
// 0xf << 7 (condition TR at 42:39) | 3 << 14 (src1 in slot 2 at 52:46, the add form) = 0x0000c780.
#include "FakeNvIsaNv50.hpp"

using namespace fake_nv50;

static constexpr auto V = Nv50ProgramType::Vertex, G = Nv50ProgramType::Geometry, F = Nv50ProgramType::Fragment, C = Nv50ProgramType::Compute;

static Nv50Instr alu(Nv50Op op, Nv50Type type, Nv50Operand d, Nv50Operand a, Nv50Operand b = Nv50Operand::none(),
                     Nv50Operand c = Nv50Operand::none()) {
  Nv50Instr i;
  i.op = op;
  i.dtype = i.stype = type;
  i.dst = d;
  i.src[0] = a;
  i.src[1] = b;
  i.src[2] = c;
  return i;
}

static void test_float_add() {
  Nv50Instr i = alu(Nv50Op::Add, Nv50Type::F32, R(1), R(2), R(3));
  EXPECT_BOTH(kG84, V, i, 0x0000c780b0000405, "add rn f32 $r1 $r2 $r3", 0xb0030404, "add f32 $r1 $r2 $r3");
  // SUB: source 1 negated (59 long, 22 short); saturate 61 / 8.
  i.op = Nv50Op::Sub;
  i.sat = true;
  EXPECT_BOTH(kG84, V, i, 0x2800c780b0000405, "add sat rn f32 $r1 $r2 neg $r3", 0xb0430504, "add sat f32 $r1 $r2 neg $r3");
  i.op = Nv50Op::Add;
  i.sat = false;
  // c2[0x10]: mode 0x08 in the add form sets bit 24, the buffer at 57:54, the element 4 in slot 2.
  i.src[1] = Nv50Operand::cbuf(2, 0x10);
  EXPECT_LONG(kG84, V, i, 0x00810780b1000405, "add rn f32 $r1 $r2 c2[0x10]");
  // The immediate form: 33:32 = 3, the value at 21:16 and 59:34, no condition field.
  i.src[1] = Nv50Operand::immediate(0x3f800000);
  EXPECT_LONG(kG84, V, i, 0x03f80003b0000405, "add f32 $r1 $r2 0x3f800000");
  // Round to zero: 17:16 = 3 (no short form, which has no rounding field).
  i.src[1] = R(3);
  i.rnd = Nv50Round::Z;
  EXPECT_LONG(kG84, V, i, 0x0000c780b0030405, "add rz f32 $r1 $r2 $r3");
  i.rnd = Nv50Round::N;
  // a[] in a vertex program (mode 0x01 long: bit 53), p[] with $a1 in a geometry program (24:23, 53), s[] in compute (53, size 15:14).
  i.src[0] = Nv50Operand::input(0x8);
  EXPECT_LONG(kG84, V, i, 0x0020c780b0000405, "add rn f32 $r1 a[0x8] $r3");
  i.src[0] = Nv50Operand::input(0x8, 1);
  EXPECT_LONG(kG84, G, i, 0x0020c780b5800405, "add rn f32 $r1 p[$a1+0x8] $r3");
  i.src[0] = Nv50Operand::shared(0x8);
  EXPECT_LONG(kG84, C, i, 0x0020c780b000c405, "add rn f32 $r1 b32 s[0x8] $r3");
  // A guard and a condition-code write take the long form only.
  i.src[0] = R(2);
  i.guard = Nv50Guard::when(Nv50Condition::Ne, 1);
  i.flags_write = true;
  i.flags_reg = 2;
  EXPECT_LONG(kG84, V, i, 0x0000d2e0b0000405, "( lg $c1 ) add rn f32 $c2 $r1 $r2 $r3");

  // Failures.
  Nv50Instr b = alu(Nv50Op::Add, Nv50Type::F32, R(1), R(2), R(3));
  b.src[0] = R(2).absolute();
  CHECK(enc(kG84, V, b) == Nv50Status::BadModifier);
  b.src[0] = R(127);   // not a source
  CHECK(enc(kG84, V, b) == Nv50Status::BadRegister);
  b.src[0] = R(2);
  b.rnd = Nv50Round::M;   // FADD has rn and rz only
  CHECK(enc(kG84, V, b) == Nv50Status::BadModifier);
  b.rnd = Nv50Round::N;
  b.src[1] = Nv50Operand::immediate(1);
  b.guard = Nv50Guard::when(Nv50Condition::Eq, 0);   // the immediate form has no guard
  CHECK(enc(kG84, V, b) == Nv50Status::BadOperand);
  b.guard = Nv50Guard::always();
  b.dst = R(64);   // a 6-bit destination in the immediate form
  CHECK(enc(kG84, V, b) == Nv50Status::BadRegister);
  b.dst = R(1);
  b.src[1] = Nv50Operand::cbuf(16, 0);
  CHECK(enc(kG84, V, b) == Nv50Status::BadRegister);
  b.src[1] = Nv50Operand::cbuf(0, 2);   // not a multiple of 4
  CHECK(enc(kG84, V, b) == Nv50Status::OutOfRange);
  b.src[1] = Nv50Operand::cbuf(0, 128 * 4);   // past the 7-bit element field
  CHECK(enc(kG84, V, b) == Nv50Status::OutOfRange);
  b.src[1] = R(3);
  b.src[0] = Nv50Operand::input(0x8);
  CHECK(enc(kG84, F, b) == Nv50Status::BadOperand);   // a[] is not a source of fragment programs (INTERP reads v[])
  b.src[0] = Nv50Operand::shared(0x8);
  CHECK(enc(kG84, V, b) == Nv50Status::BadOperand);   // s[] is compute only
  b.src[0] = Nv50Operand::input(0x8, 1);
  CHECK(enc(kG84, V, b) == Nv50Status::BadOperand);   // an indexed a[] exists only as p[] in geometry programs
  b.src[0] = Nv50Operand::cbuf(0, 0);
  CHECK(enc(kG84, V, b) == Nv50Status::BadOperand);   // source 0 is never in c[]
  b.src[0] = R(2);
  b.src[2] = R(4);
  CHECK(enc(kG84, V, b) == Nv50Status::BadOperand);   // two sources only
  b.src[2] = Nv50Operand::none();
  b.dtype = Nv50Type::F64;
  CHECK(enc(kG84, V, b) == Nv50Status::WrongGeneration);   // DADD needs GT200
  CHECK(enc(kGf100, V, b) == Nv50Status::WrongGeneration);  // not an NV50 generation at all
}

static void test_float_mul_mad() {
  Nv50Instr i = alu(Nv50Op::Mul, Nv50Type::F32, R(1), R(2), R(3).negated());
  EXPECT_BOTH(kG84, V, i, 0x08000780c0030405, "mul rn f32 $r1 $r2 neg $r3", 0xc0038404, "mul f32 $r1 neg $r2 $r3");
  i.src[1] = Nv50Operand::cbuf(1, 0x20);
  EXPECT_LONG(kG84, V, i, 0x00400780c0880405, "mul rn f32 $r1 $r2 c1[0x20]");
  i.src[1] = Nv50Operand::immediate(0x40000000);
  EXPECT_LONG(kG84, V, i, 0x04000003c0000405, "mul f32 $r1 $r2 0x40000000");
  i.src[1] = R(3);
  i.rnd = Nv50Round::Z;   // "rnd == ROUND_Z ? 0x0000c000 : 0" in word 1
  EXPECT_LONG(kG84, V, i, 0x0000c780c0030405, "mul rz f32 $r1 $r2 $r3");

  Nv50Instr m = alu(Nv50Op::Mad, Nv50Type::F32, R(1), R(2), R(3), R(1));
  EXPECT_BOTH(kG84, V, m, 0x00004780e0030405, "add f32 $r1 ( mul $r2 $r3 ) $r1", 0xe0030404, "add f32 $r1 ( mul $r2 $r3 ) $r1");
  m.src[2] = Nv50Operand::cbuf(0, 4);   // mode 0x20: bit 24
  EXPECT_LONG(kG84, V, m, 0x00004780e1030405, "add f32 $r1 ( mul $r2 $r3 ) c0[0x4]");
  m.src[1] = Nv50Operand::cbuf(0, 4);   // mode 0x08: bit 23
  m.src[2] = R(4).negated();
  EXPECT_LONG(kG84, V, m, 0x08010780e0810405, "add f32 $r1 ( mul $r2 c0[0x4] ) neg $r4");
  m.src[1] = Nv50Operand::immediate(0x3f000000);
  m.src[2] = R(1);
  EXPECT_LONG(kG84, V, m, 0x03f00003e0000405, "add f32 $r1 ( mul $r2 0x3f000000 ) $r1");
  m.src[2] = R(2);   // the immediate form adds the destination
  CHECK(enc(kG84, V, m) == Nv50Status::BadOperand);
  m.src[1] = Nv50Operand::cbuf(0, 4);
  m.src[2] = Nv50Operand::cbuf(0, 8);   // one c[] source
  CHECK(enc(kG84, V, m) == Nv50Status::BadOperand);
  m.src[2] = R(5);
  m.rnd = Nv50Round::Z;
  CHECK(enc(kG84, V, m) == Nv50Status::BadModifier);
  // Destination 64 is too wide for the short form: long only.
  Nv50Instr wide = alu(Nv50Op::Mad, Nv50Type::F32, R(64), R(2), R(3), R(64));
  EXPECT_LONG(kG84, V, wide, 0x00100780e0030501, "add f32 $r64 ( mul $r2 $r3 ) $r64");
}

static void test_double() {
  Nv50Instr i = alu(Nv50Op::Add, Nv50Type::F64, R(2), R(4), R(6));
  i.rnd = Nv50Round::P;
  EXPECT_LONG(kGt200, V, i, 0x60018780e0020809, "add rp f64 $r2d $r4d $r6d");
  i.op = Nv50Op::Mul;
  EXPECT_LONG(kGt200, V, i, 0x80040780e0060809, "mul rp f64 $r2d $r4d $r6d");
  i.op = Nv50Op::Mad;
  i.src[2] = R(8);
  EXPECT_LONG(kGt200, V, i, 0x40820780e0060809, "fma rp f64 $r2d $r4d $r6d $r8d");
  Nv50Instr n = alu(Nv50Op::Mul, Nv50Type::F64, R(2), R(4).negated(), R(6));
  CHECK(enc(kGt200, V, n) == Nv50Status::BadModifier);   // codegen's bit 59 is not read by envydis (open gap)
  n.op = Nv50Op::Mad;
  n.src[2] = R(8);
  EXPECT_LONG(kGt200, V, n, 0x44020780e0060809, "fma rn f64 $r2d neg $r4d $r6d $r8d");
  i.src[2] = R(9);   // an odd pair
  CHECK(enc(kGt200, V, i) == Nv50Status::BadRegister);
  i.src[2] = Nv50Operand::cbuf(0, 0);   // 64-bit operands are registers
  CHECK(enc(kGt200, V, i) == Nv50Status::BadOperand);
  i.src[2] = R(8);
  CHECK(enc(kGt215, V, i) == Nv50Status::WrongGeneration);   // FP64 is GT200 only
  i.rnd = Nv50Round::ZI;
  CHECK(enc(kGt200, V, i) == Nv50Status::BadModifier);
}

static void test_integer() {
  Nv50Instr i = alu(Nv50Op::Add, Nv50Type::U32, R(1), R(2), R(3));
  EXPECT_BOTH(kG84, V, i, 0x0400c78020000405, "add b32 $r1 $r2 $r3", 0x20038404, "add b32 $r1 $r2 $r3");
  i.op = Nv50Op::Sub;
  EXPECT_BOTH(kG84, V, i, 0x0400c78020400405, "sub b32 $r1 $r2 $r3", 0x20438404, "sub b32 $r1 $r2 $r3");
  i.op = Nv50Op::Add;
  i.carry_in = true;   // 22 and 28, the carry from $c0 (condition TR)
  EXPECT_LONG(kG84, V, i, 0x0400c78030400405, "addc b32 $r1 $r2 $r3 $c0");
  i.carry_in = false;
  i.src[1] = Nv50Operand::immediate(5);
  EXPECT_LONG(kG84, V, i, 0x0000000320058405, "add b32 $r1 $r2 0x5");
  // 16-bit: the registers are halves (2r + h).
  Nv50Instr h = alu(Nv50Op::Add, Nv50Type::U16, R(1), R(2), R(5));
  EXPECT_BOTH(kG84, V, h, 0x0001478020000405, "add b16 $r0h $r1l $r2h", 0x20050404, "add b16 $r0h $r1l $r2h");
  Nv50Instr bad = alu(Nv50Op::Add, Nv50Type::U32, R(1), R(2).negated(), R(3).negated());
  CHECK(enc(kG84, V, bad) == Nv50Status::BadModifier);   // add, sub and subr only
  bad = alu(Nv50Op::Add, Nv50Type::U32, R(1), R(2), R(3));
  bad.sat = true;
  CHECK(enc(kG84, V, bad) == Nv50Status::BadOperand);
  bad.sat = false;
  bad.carry_in = true;
  bad.guard = Nv50Guard::when(Nv50Condition::Eq, 0);   // the carry reads the guard's field
  CHECK(enc(kG84, V, bad) == Nv50Status::BadOperand);

  Nv50Instr m = alu(Nv50Op::Mul, Nv50Type::U32, R(1), R(2), R(3));
  m.stype = Nv50Type::S16;
  EXPECT_BOTH(kG84, V, m, 0x0000c78040030405, "mul $r1 s16 $r1l s16 $r1h", 0x40038504, "mul $r1 s16 $r1l s16 $r1h");
  m.stype = Nv50Type::U32;   // 16 x 16 only
  CHECK(enc(kG84, V, m) == Nv50Status::BadOperand);

  Nv50Instr mad = alu(Nv50Op::Mad, Nv50Type::U32, R(1), R(2), R(3), R(1));
  mad.stype = Nv50Type::S16;
  EXPECT_BOTH(kG84, V, mad, 0x2000478060030405, "add $r1 ( mul s16 $r1l $r1h ) $r1", 0x60030504, "add $r1 ( mul s16 $r1l $r1h ) $r1");
  mad.stype = Nv50Type::U16;
  mad.sat = true;   // saturation is signed only
  CHECK(enc(kG84, V, mad) == Nv50Status::BadModifier);

  Nv50Instr sad = alu(Nv50Op::Sad, Nv50Type::U32, R(1), R(2), R(3), R(1));
  EXPECT_BOTH(kG84, V, sad, 0x0400478050030405, "sad $r1 u32 $r2 $r3 $r1", 0x50038404, "sad $r1 u32 $r2 $r3 $r1");
  sad.stype = Nv50Type::F32;
  CHECK(enc(kG84, V, sad) == Nv50Status::BadOperand);
}

static void test_min_max_set() {
  Nv50Instr i = alu(Nv50Op::Min, Nv50Type::S32, R(1), R(2), R(3));
  EXPECT_LONG(kG84, V, i, 0xac00078030030405, "min s32 $r1 $r2 $r3");
  i = alu(Nv50Op::Max, Nv50Type::F32, R(1), R(2).absolute(), R(3));
  EXPECT_LONG(kG84, V, i, 0x80100780b0030405, "max f32 $r1 abs $r2 $r3");
  i = alu(Nv50Op::Max, Nv50Type::S16, R(1), R(2), R(3));   // the sign from envydis [lm2us16] (59)
  EXPECT_LONG(kG84, V, i, 0x8800078030030405, "max s16 $r0h $r1l $r1h");
  i.src[0] = R(2).negated();
  CHECK(enc(kG84, V, i) == Nv50Status::BadModifier);   // no integer negate

  Nv50Instr s = alu(Nv50Op::Set, Nv50Type::F32, R(1), R(2), R(3).negated());
  s.dtype = Nv50Type::U32;
  s.cond = Nv50Condition::Ltu;   // unordered kept for a float compare
  EXPECT_LONG(kG84, V, s, 0x68024780b0030405, "set $r1 lu f32 $r2 neg $r3");
  s.stype = Nv50Type::S32;
  s.cond = Nv50Condition::Ge;
  s.src[1] = R(3);
  EXPECT_LONG(kG84, V, s, 0x6c01878030030405, "set $r1 ge s32 $r2 $r3");
  s.cond = Nv50Condition::O;   // a flag test is not a comparison
  CHECK(enc(kG84, V, s) == Nv50Status::OutOfRange);
}

static void test_cvt_sfu() {
  Nv50Instr c = alu(Nv50Op::Cvt, Nv50Type::S32, R(1), R(2));
  c.stype = Nv50Type::F32;
  c.rnd = Nv50Round::Z;
  EXPECT_LONG(kG84, V, c, 0x8c064780a0000405, "cvt rzi s32 $r1 f32 $r2");
  c.rnd = Nv50Round::ZI;   // rounding to an integral value is float-to-float only
  CHECK(enc(kG84, V, c) == Nv50Status::BadModifier);
  c.rnd = Nv50Round::N;
  c.sat = true;   // no saturation on an integer destination
  CHECK(enc(kG84, V, c) == Nv50Status::BadModifier);
  c = alu(Nv50Op::Cvt, Nv50Type::F32, R(1), R(2).negated());
  c.rnd = Nv50Round::MI;
  c.sat = true;
  EXPECT_LONG(kG84, V, c, 0xec0a4780a0000405, "cvt neg sat rmi f32 $r1 f32 $r2");
  c = alu(Nv50Op::Cvt, Nv50Type::F32, R(1), R(2));
  c.stype = Nv50Type::U8;
  c.source_full_register = true;   // bit 46: the low byte of $r2, not of a half
  EXPECT_LONG(kG84, V, c, 0x4400c780a0000405, "cvt rn f32 $r1 u8 $r2");
  c.stype = Nv50Type::U32;
  CHECK(enc(kG84, V, c) == Nv50Status::BadOperand);   // bit 46 is for byte sources
  c.source_full_register = false;
  c.stype = Nv50Type::F64;
  CHECK(enc(kG84, V, c) == Nv50Status::WrongGeneration);
  c.stype = Nv50Type::B128;
  CHECK(enc(kGt200, V, c) == Nv50Status::BadOperand);   // no such row

  Nv50Instr p = alu(Nv50Op::PreEx2, Nv50Type::F32, R(1), R(2));
  EXPECT_LONG(kG84, V, p, 0xc0004780b0000405, "preex2 f32 $r1 $r2");
  Nv50Instr f = alu(Nv50Op::Sfn, Nv50Type::F32, R(1), R(2));
  EXPECT_BOTH(kG84, V, f, 0x0000078090000405, "rcp f32 $r1 $r2", 0x90000404, "rcp f32 $r1 $r2");
  f.sfn = Nv50Sfn::Ex2;
  f.sat = true;
  EXPECT_LONG(kG84, V, f, 0xc800078090000405, "ex2 f32 sat $r1 $r2");
  f.sfn = Nv50Sfn::Sin;
  CHECK(enc(kG84, V, f) == Nv50Status::BadModifier);   // sin takes no saturate
  f.sat = false;
  f.src[0] = R(2).negated();
  CHECK(enc(kG84, V, f) == Nv50Status::BadModifier);   // nor a negate
}

// Every conversion row (71 dType / sType pairs; U8 and S8 from F16 are refused, see the gaps), each with every rounding mode it takes: each encode decodes as a CVT with no unread bit.
static void test_cvt_matrix() {
  uint32_t pairs = 0, encodes = 0;
  for (uint32_t d = 1; d <= static_cast<uint32_t>(Nv50Type::B128); ++d) {
    for (uint32_t s = 1; s <= static_cast<uint32_t>(Nv50Type::B128); ++s) {
      bool any = false;
      for (uint32_t r = 0; r <= static_cast<uint32_t>(Nv50Round::ZI); ++r) {
        Nv50Instr c = alu(Nv50Op::Cvt, static_cast<Nv50Type>(d), R(2), R(4));
        c.stype = static_cast<Nv50Type>(s);
        c.rnd = static_cast<Nv50Round>(r);
        Nv50Encoded e;
        const Nv50Status st = Nv50Encoder(kGt200, V).encode(c, &e);
        if (st != Nv50Status::Ok) {
          CHECK(st == Nv50Status::BadOperand || st == Nv50Status::BadModifier);
          continue;
        }
        any = true;
        ++encodes;
        const uint32_t w[2] = {static_cast<uint32_t>(e.long_word), static_cast<uint32_t>(e.long_word >> 32)};
        Nv50Decoded dec;
        const bool good = nv50_decode(ArrayView<const uint32_t>(w, 2), kGt200, V, &dec) == Nv50DecodeStatus::Ok && dec.unused_bits == 0 &&
                          dec.text.view().starts_with("cvt");
        if (!good) printf("FAILED: cvt %u <- %u rounding %u: %016llx\n", d, s, r, static_cast<unsigned long long>(e.long_word));
        CHECK(good);
      }
      pairs += any;
    }
  }
  CHECK(pairs == 69);
  CHECK(encodes > 71);
}

static void test_logic_shift_address() {
  Nv50Instr a = alu(Nv50Op::And, Nv50Type::U32, R(1), R(2), R(3).inverted());
  EXPECT_LONG(kG84, V, a, 0x04020780d0030405, "and b32 $r1 $r2 not $r3");
  a.op = Nv50Op::Xor;
  a.src[1] = Nv50Operand::immediate(0xff);
  EXPECT_LONG(kG84, V, a, 0x0000000fd03f8405, "xor b32 $r1 $r2 0xff");
  a.op = Nv50Op::Not;
  a.src[1] = Nv50Operand::none();   // MOV2 with source 0 in slots 0 and 1, slot 1 inverted
  EXPECT_LONG(kG84, V, a, 0x0402c780d0020405, "mov2 b32 $r1 $r2 not $r2");
  a.dtype = a.stype = Nv50Type::U16;
  a.op = Nv50Op::And;
  a.src[1] = Nv50Operand::immediate(1);   // the immediate form is b32 only
  CHECK(enc(kG84, V, a) == Nv50Status::BadOperand);

  Nv50Instr s = alu(Nv50Op::Shr, Nv50Type::S32, R(1), R(2), Nv50Operand::immediate(4));
  EXPECT_LONG(kG84, V, s, 0xec10078030040405, "shr s32 $r1 $r2 0x4");
  s.op = Nv50Op::Shl;
  s.src[1] = R(3);
  EXPECT_LONG(kG84, V, s, 0xc400078030030405, "shl b32 $r1 $r2 $r3");
  s.src[1] = Nv50Operand::immediate(128);
  CHECK(enc(kG84, V, s) == Nv50Status::OutOfRange);

  Nv50Instr r;
  r.op = Nv50Op::Arl;
  r.dst = Nv50Operand::address(1);
  r.src[0] = R(2);
  r.shift = 2;
  EXPECT_LONG(kG84, V, r, 0xc000078000020405, "shl $a1 $r2 0x2");
  r.shift = 16;
  CHECK(enc(kG84, V, r) == Nv50Status::OutOfRange);
  r.shift = 0;
  r.dst = Nv50Operand::address(5);
  CHECK(enc(kG84, V, r) == Nv50Status::BadRegister);
  Nv50Instr d;
  d.op = Nv50Op::AAdd;
  d.dst = Nv50Operand::address(2);
  d.src[0] = Nv50Operand::address(1);
  d.aadd_offset = 0x10;
  EXPECT_LONG(kG84, V, d, 0x20000780d4002009, "add $a2 $a1 0x10");
  d.aadd_offset = 0x10000;
  CHECK(enc(kG84, V, d) == Nv50Status::OutOfRange);
}

static void test_moves() {
  Nv50Instr m;
  m.op = Nv50Op::Mov;
  m.dst = R(1);
  m.src[0] = R(2);
  EXPECT_BOTH(kG84, V, m, 0x0403c78010000405, "mov b32 $r1 $r2", 0x10008404, "mov b32 $r1 $r2");
  m.src[0] = Nv50Operand::immediate(0x12345678);
  EXPECT_LONG(kG84, V, m, 0x0123456710388005, "mov b32 $r1 0x12345678");
  m.src[0] = Nv50Operand::flags(1);
  EXPECT_LONG(kG84, V, m, 0x2000178000000005, "mov $r1 $c1");
  m.src[0] = Nv50Operand::address(3);
  EXPECT_LONG(kG84, V, m, 0x400007800c000005, "mov $r1 $a3");
  m.src[0] = R(2);
  m.dst = Nv50Operand::flags(2);
  EXPECT_LONG(kG84, V, m, 0xa00007e000000401, "mov $c2 $r2");
  m.dst = Nv50Operand::output(0x10);   // o[] through bit 35
  EXPECT_LONG(kG84, V, m, 0x0403c78810000411, "mov b32 o[0x10] $r2");
  CHECK(enc(kG84, F, m) == Nv50Status::BadOperand);   // fragment outputs are registers
  m.dst = R(1);
  m.lanes = 0;
  CHECK(enc(kG84, V, m) == Nv50Status::OutOfRange);
  m.lanes = 0xf;
  m.src[0] = Nv50Operand::flags(4);
  CHECK(enc(kG84, V, m) == Nv50Status::BadOperand);

  Nv50Instr sv;
  sv.op = Nv50Op::RdSv;
  sv.dst = R(1);
  sv.sreg = 1;
  EXPECT_LONG(kG84, V, sv, 0x6000478000000005, "mov $r1 $sr1");
  sv.sreg = 16;
  CHECK(enc(kG84, V, sv) == Nv50Status::OutOfRange);

  Nv50Instr v;
  v.op = Nv50Op::Vote;
  v.dst = Nv50Operand::flags(1);
  v.vote_all = true;
  v.guard = Nv50Guard::when(Nv50Condition::Ne, 0);
  EXPECT_LONG(kGt200, V, v, 0x600002d010000401, "( lg $c0 ) vote all $c1");
  CHECK(enc(kG84, V, v) == Nv50Status::WrongGeneration);   // SM 1.2 and later
}

int main() {
  test_float_add();
  test_float_mul_mad();
  test_double();
  test_integer();
  test_min_max_set();
  test_cvt_sfu();
  test_cvt_matrix();
  test_logic_shift_address();
  test_moves();
  return finish("NvIsaNv50EncoderTest");
}
