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

// Host test of the NV50 load, store, atomic, attribute and texture encoder (NvIsaNv50Memory.cpp): the LOAD, STORE, PFETCH, INTERP, QUADOP,
// ATOM, TEX, TXQ and TEXPREP rows of docs/Hardware/Nvidia/ShaderIsa.Nv50Tesla.md with the LoadStoreSize helpers, each word decoded again with
// the envydis tables (ShaderIsa.Nv50Envydis.md).
//
// Worked example, LD $r1 <- c3[$a1 + 0x40] (b32): word 0 = 0x00000001 | 1 << 2 (dst) | 0x40 / 4 << 9 (the element at 22:9) | 1 << 26 ($a1 at
// 27:26) = 0x14002005; word 1 = 0x20000000 (c[] load) | 0x04000000 (b32, bit 58) | 3 << 14 (47:46, 32-bit) | 3 << 22 (the buffer at 57:54)
// | 0xf << 7 (TR) = 0x24c0c780.
#include "FakeNvIsaNv50.hpp"

using namespace fake_nv50;

static constexpr auto V = Nv50ProgramType::Vertex, G = Nv50ProgramType::Geometry, F = Nv50ProgramType::Fragment, C = Nv50ProgramType::Compute;

static Nv50Instr load(Nv50Type t, Nv50Operand d, Nv50Operand a) {
  Nv50Instr i;
  i.op = Nv50Op::Ld;
  i.dtype = i.stype = t;
  i.dst = d;
  i.src[0] = a;
  return i;
}
static Nv50Instr store(Nv50Type t, Nv50Operand a, Nv50Operand data) {
  Nv50Instr i;
  i.op = Nv50Op::St;
  i.dtype = i.stype = t;
  i.dst = a;
  i.src[0] = data;
  return i;
}

static void test_loads() {
  Nv50Instr i = load(Nv50Type::U32, R(1), Nv50Operand::input(0x10));
  EXPECT_LONG(kG84, V, i, 0x0423c78010000805, "mov b32 $r1 a[0x10]");
  i.src[0] = Nv50Operand::input(0x10, 1);
  EXPECT_LONG(kG84, G, i, 0x0423c78015800805, "mov b32 $r1 p[$a1+0x10]");
  CHECK(enc(kG84, F, i) == Nv50Status::BadOperand);
  i.src[0] = Nv50Operand::cbuf(3, 0x40, 1);
  EXPECT_LONG(kG84, V, i, 0x24c0c78014002005, "ld $r1 b32 c3[$a1+0x40]");
  i.src[0] = Nv50Operand::shared(0x40);
  EXPECT_LONG(kG84, C, i, 0x4400c78010002005, "ld $r1 b32 s[0x40]");
  // G80 reads s[] through the MOV form (envydis [realls]): the size at 15:14, a 5-bit element offset.
  EXPECT_LONG(kG80, C, i, 0x0423c7801000e005, "mov b32 $r1 b32 s[0x40]");
  i.src[0] = Nv50Operand::shared(0x80 * 4);
  CHECK(enc(kG80, C, i) == Nv50Status::OutOfRange);
  i.src[0] = Nv50Operand::shared(0x40);
  CHECK(enc(kG84, V, i) == Nv50Status::BadOperand);   // compute only
  // The locked load writes $c (SM 1.2 and later).
  i.locked = true;
  i.flags_write = true;
  i.flags_reg = 1;
  EXPECT_LONG(kGt200, C, i, 0x4480c7d010002005, "ld lock $c1 $r1 b32 s[0x40]");
  CHECK(enc(kG84, C, i) == Nv50Status::WrongGeneration);
  i.flags_write = false;
  CHECK(enc(kGt200, C, i) == Nv50Status::BadOperand);   // the lock result goes to $c
  i = load(Nv50Type::U32, R(1), Nv50Operand::local(0x40));
  EXPECT_LONG(kG84, V, i, 0x40c00780d0008005, "ld b32 $r1 l[0x40]");
  i.src[0] = Nv50Operand::local(-4);   // a signed 16-bit byte offset
  EXPECT_LONG(kG84, V, i, 0x40c00780d1fff805, "ld b32 $r1 l[0xfffc]");
  i.src[0] = Nv50Operand::local(0x8000);
  CHECK(enc(kG84, V, i) == Nv50Status::OutOfRange);
  i = load(Nv50Type::B128, R(4), Nv50Operand::global(2, 5));
  EXPECT_LONG(kG84, C, i, 0x80a00780d0020a11, "ld b128 $r4q g2[$r5]");
  i.dst = R(5);   // a quad starts at a multiple of 4
  CHECK(enc(kG84, C, i) == Nv50Status::BadRegister);
  i.dst = R(4);
  CHECK(enc(kG84, V, i) == Nv50Status::BadOperand);   // g[] is compute only
  i = load(Nv50Type::U32, R(1), Nv50Operand::input(0x10));
  i.lanes = 0x3;   // a partial a[] load writes the lanes 0 and 1
  EXPECT_LONG(kG84, V, i, 0x0420c78010000805, "( l01 ) mov b32 $r1 a[0x10]");
  i.src[0] = Nv50Operand::cbuf(0, 0);
  CHECK(enc(kG84, V, i) == Nv50Status::BadOperand);   // no lane mask on c[]
}

static void test_stores() {
  Nv50Instr s = store(Nv50Type::U32, Nv50Operand::global(2, 5), R(1));
  EXPECT_LONG(kG84, C, s, 0xa0c00780d0020a05, "st b32 g2[$r5] $r1");
  s.dst = Nv50Operand::local(0x20);
  EXPECT_LONG(kG84, V, s, 0x60c00780d0004005, "st b32 l[0x20] $r1");
  s.dst = Nv50Operand::shared(0x20);
  EXPECT_LONG(kG84, C, s, 0xe420478000001001, "st b32 s[0x20] $r1");
  s.locked = true;   // .UNLOCK, bit 55
  EXPECT_LONG(kGt200, C, s, 0xe4a0478000001001, "st unlock b32 s[0x20] $r1");
  CHECK(enc(kG84, C, s) == Nv50Status::WrongGeneration);
  s.locked = false;
  s.dst = Nv50Operand::output(0x20);
  EXPECT_LONG(kG84, V, s, 0x80c0478000001001, "st b32 o[0x20] $r1");
  CHECK(enc(kG84, F, s) == Nv50Status::BadOperand);
  s.dst = Nv50Operand::shared(0x21);
  CHECK(enc(kG84, C, s) == Nv50Status::OutOfRange);
  s.dst = Nv50Operand::local(0x20);
  s.src[0] = R(127);
  CHECK(enc(kG84, V, s) == Nv50Status::BadRegister);
  s.src[0] = R(1);
  s.flags_write = true;
  CHECK(enc(kG84, V, s) == Nv50Status::BadOperand);
}

static void test_attributes() {
  Nv50Instr p;
  p.op = Nv50Op::PFetch;
  p.dst = R(1);
  p.prim = 3;   // codegen's MOV from a[]: the vertex pointer of primitive vertex 3
  EXPECT_LONG(kG84, G, p, 0x0423c78010000605, "mov b32 $r1 a[0xc]");
  CHECK(enc(kG84, V, p) == Nv50Status::BadOperand);
  p.prim = 128;
  CHECK(enc(kG84, G, p) == Nv50Status::BadOperand);

  Nv50Instr i;
  i.op = Nv50Op::Interp;
  i.dtype = Nv50Type::F32;
  i.dst = R(1);
  i.src[0] = Nv50Operand::input(0x10);
  EXPECT_BOTH(kG84, F, i, 0x0000078080040005, "interp $r1 v[0x10]", 0x80040004, "interp $r1 v[0x10]");
  i.interp = Nv50InterpMode::Perspective;
  i.src[1] = R(3);
  i.centroid = true;
  EXPECT_BOTH(kG84, F, i, 0x0003078080040605, "interp $r1 cent v[0x10] $r3", 0x83040604, "interp $r1 cent v[0x10] $r3");
  i.interp = Nv50InterpMode::Flat;
  i.src[1] = Nv50Operand::none();
  CHECK(enc(kG84, F, i) == Nv50Status::BadOperand);   // flat has no centroid
  i.centroid = false;
  EXPECT_BOTH(kG84, F, i, 0x0004078080040005, "interp $r1 flat v[0x10]", 0x80040104, "interp $r1 flat v[0x10]");
  i.src[0] = Nv50Operand::input(0x200);   // srcAddr8: at most 0x1fc, or 0x3fc
  CHECK(enc(kG84, F, i) == Nv50Status::OutOfRange);
  i.src[0] = Nv50Operand::input(0x10);
  CHECK(enc(kG84, V, i) == Nv50Status::BadOperand);

  Nv50Instr q;
  q.op = Nv50Op::QuadOp;
  q.dtype = Nv50Type::F32;
  q.dst = R(1);
  q.src[0] = R(2);
  q.src[1] = R(3);
  q.quad_ops = 0x99;   // lanes 0-3: sub, subr, sub, subr
  q.quad_lane = 4;     // dx
  EXPECT_LONG(kG84, F, q, 0x8980c780c0140405, "quadop f32 sub subr sub subr $r1 dx $r2 $r3");
  q.quad_lane = 6;
  CHECK(enc(kG84, F, q) == Nv50Status::BadOperand);
}

static void test_atomics() {
  Nv50Instr a;
  a.op = Nv50Op::Atom;
  a.dtype = a.stype = Nv50Type::U32;
  a.dst = R(1);
  a.src[0] = Nv50Operand::global(1, 2);
  a.src[1] = R(3);
  EXPECT_LONG(kG84, C, a, 0xe0c00780d0830405, "ld add u32 $r1 g1[$r2] $r3");
  CHECK(enc(kG80, C, a) == Nv50Status::WrongGeneration);
  a.dst = Nv50Operand::none();   // RED
  EXPECT_LONG(kG84, C, a, 0xc0c00780d001040d, "red add u32 g1[$r2] $r3");
  a.atom = Nv50AtomOp::Cas;
  a.dst = R(1);
  a.src[2] = R(4);
  EXPECT_LONG(kG84, C, a, 0xe0c10788d0830405, "cas b32 $r1 g1[$r2] $r3 $r4");
  a.src[2] = Nv50Operand::none();
  CHECK(enc(kG84, C, a) == Nv50Status::BadOperand);   // CAS needs both values
  a.atom = Nv50AtomOp::Inc;
  a.dtype = a.stype = Nv50Type::S32;
  CHECK(enc(kG84, C, a) == Nv50Status::BadOperand);   // inc is u32 only
  a.atom = Nv50AtomOp::Add;
  a.dtype = a.stype = Nv50Type::U64;
  a.dst = R(2);
  a.src[1] = R(4);
  CHECK(enc(kG84, C, a) == Nv50Status::WrongGeneration);   // 64-bit atomics: SM 1.2
  EXPECT_LONG(kGt200, C, a, 0xe0800780d0840409, "ld add u64 $r2d g1[$r2] $r4d");
  a.src[0] = Nv50Operand::global(1, 127);
  CHECK(enc(kGt200, C, a) == Nv50Status::BadRegister);
}

static void test_texture() {
  Nv50Instr t;
  t.op = Nv50Op::Tex;
  t.dst = R(0);
  t.texture = 3;
  t.sampler = 2;
  t.coordinates = 2;
  t.tex_mask = 0x9;   // x and w to $r0, $r1
  EXPECT_LONG(kG84, F, t, 0x00008780f2440601, "texauto all {$r0 $r1} $t3 $s2 {$r0 $r1} 0x0 0x0 0x0");
  t.tex_op = Nv50TexOp::Txl;
  t.coordinates = 3;
  t.tex_mask = 0xf;
  t.use_offsets = true;
  t.offsets[0] = -1;
  t.offsets[1] = 2;
  EXPECT_LONG(kG84, F, t, 0x4f20c780f6840601, "texlod all {$r0 $r1 $r2 $r3} $t3 $s2 {$r0 $r1 $r2} -0x1 0x2 0x0");
  t.offsets[2] = 8;
  CHECK(enc(kG84, F, t) == Nv50Status::OutOfRange);
  t.offsets[2] = 0;
  t.cube = true;   // no offsets on a cube map
  CHECK(enc(kG84, F, t) == Nv50Status::BadOperand);
  t.cube = false;
  t.use_offsets = false;
  t.tex_op = Nv50TexOp::Txg;
  CHECK(enc(kG84, F, t) == Nv50Status::WrongGeneration);   // gather: GT21x
  t.dst = R(125);   // four registers from 125 reach 128
  t.tex_op = Nv50TexOp::Tex;
  CHECK(enc(kG84, F, t) == Nv50Status::BadRegister);
  t.dst = R(0);
  t.sampler = 32;
  CHECK(enc(kG84, F, t) == Nv50Status::BadOperand);

  Nv50Instr q;
  q.op = Nv50Op::Txq;
  q.dst = R(0);
  q.texture = 1;
  EXPECT_LONG(kG84, F, q, 0x6000c780f6000201, "texsize all {$r0 $r1 $r2 $r3} $t1 $s0 $r0");
  Nv50Instr p;
  p.op = Nv50Op::TexPrep;
  p.dst = R(0);
  p.cube = true;
  EXPECT_LONG(kGt215, F, p, 0x6001c780fec00001, "texprep cube all {$r0 $r1 $r2 $r3} $t0 $s0 {$r0 $r1 $r2 $r3}");
  CHECK(enc(kGt200, F, p) == Nv50Status::WrongGeneration);
  p.cube = false;
  CHECK(enc(kGt215, F, p) == Nv50Status::BadOperand);
}

int main() {
  test_loads();
  test_stores();
  test_attributes();
  test_atomics();
  test_texture();
  return finish("NvIsaNv50MemoryTest");
}
