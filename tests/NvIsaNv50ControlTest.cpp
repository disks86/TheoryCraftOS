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

// Host test of the NV50 flow-control, output, NOP and EXIT encoder (NvIsaNv50Control.cpp), the target patch and the program writer
// (nv50_patch_target, nv50_emit with nv50_layout), with every word decoded by the envydis tables.
//
// Worked example, BRA 0x100: word 0 = 0x00000003 (flow) | 1 << 28 (bra, envydis [c]) | (0x100 >> 2) << 11 (26:11) = 0x10020003; word 1 =
// 0xf << 7 (TR at 42:39: BRA reads the guard) = 0x00000780.
#include "DmaArena.hpp"
#include "FakeNvIsaNv50.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Layout.hpp"

using namespace fake_nv50;

static constexpr auto V = Nv50ProgramType::Vertex, G = Nv50ProgramType::Geometry, F = Nv50ProgramType::Fragment, C = Nv50ProgramType::Compute;

static Nv50Instr op(Nv50Op o) {
  Nv50Instr i;
  i.op = o;
  return i;
}

static void test_flow() {
  Nv50Instr b = op(Nv50Op::Bra);
  b.target = 0x100;
  Nv50Encoded e = EXPECT_LONG(kG84, V, b, 0x0000078010020003, "bra 0x100");
  CHECK(e.has_target && e.layout.flow);
  b.guard = Nv50Guard::when(Nv50Condition::Eq, 1);
  e = EXPECT_LONG(kG84, V, b, 0x0000110010020003, "( e $c1 ) bra 0x100");
  CHECK(e.layout.predicated);
  b.target = 0x102;
  CHECK(enc(kG84, V, b) == Nv50Status::OutOfRange);
  b.target = 1u << 24;   // 22 bits of 4-byte units
  CHECK(enc(kG84, V, b) == Nv50Status::OutOfRange);
  b.target = 0x100;
  b.join = true;
  CHECK(enc(kG84, V, b) == Nv50Status::BadOperand);

  Nv50Instr c = op(Nv50Op::Call);
  c.target = 0x40;
  c.limit = true;
  EXPECT_LONG(kG84, V, c, 0x0000004020008003, "call lim 0x40");
  c.guard = Nv50Guard::when(Nv50Condition::Eq, 0);   // CALL ignores the guard (IGNPRED)
  CHECK(enc(kG84, V, c) == Nv50Status::BadOperand);
  EXPECT_LONG(kG84, V, op(Nv50Op::Ret), 0x0000078030000003, "ret");
  Nv50Instr j = op(Nv50Op::JoinAt);
  j.target = 0x80;
  EXPECT_LONG(kG84, V, j, 0x00000000a0010003, "joinat 0x80");
  j.op = Nv50Op::PreBreak;
  EXPECT_LONG(kG84, V, j, 0x0000000040010003, "breakaddr 0x80");
  j.limit = true;   // only CALL, PRERET and the indirect BRA have lim
  CHECK(enc(kG84, V, j) == Nv50Status::BadModifier);
  EXPECT_LONG(kG84, V, op(Nv50Op::Break), 0x0000078050000003, "break");
  Nv50Instr r = op(Nv50Op::Ret);
  r.target = 4;   // RET has no target field
  CHECK(enc(kG84, V, r) == Nv50Status::BadOperand);

  EXPECT_LONG(kG84, F, op(Nv50Op::Discard), 0x0000078000000003, "discard");
  CHECK(enc(kG84, V, op(Nv50Op::Discard)) == Nv50Status::BadOperand);
  EXPECT_LONG(kG84, V, op(Nv50Op::Trap), 0x0000000090000003, "trap");
  EXPECT_LONG(kG84, V, op(Nv50Op::Brkpt), 0x00000780b0000003, "brkpt");
  CHECK(enc(kG80, V, op(Nv50Op::Brkpt)) == Nv50Status::WrongGeneration);
  EXPECT_LONG(kG84, F, op(Nv50Op::QuadOn), 0x0000000060000003, "quadon");
  EXPECT_LONG(kG84, F, op(Nv50Op::QuadPop), 0x0000000070000003, "quadpop");

  Nv50Instr p = op(Nv50Op::PreRet);
  p.target = 0x20;
  EXPECT_LONG(kGt215, V, p, 0x00000000d0004003, "preret 0x20");
  CHECK(enc(kGt200, V, p) == Nv50Status::WrongGeneration);   // GT21x only; the backend emulates it elsewhere
  Nv50Instr ib = op(Nv50Op::BraIndirect);
  ib.src[0] = Nv50Operand::cbuf(1, 0x8);
  EXPECT_LONG(kGt215, V, ib, 0x00400000c0001003, "bra c1[0x8]");
  ib.src[0] = Nv50Operand::cbuf(1, 0x8, 1);
  EXPECT_LONG(kGt215, V, ib, 0x00400000c4001003, "bra c1[$a1+0x8]");
  ib.src[0] = R(1);
  CHECK(enc(kGt215, V, ib) == Nv50Status::BadOperand);
  ib.src[0] = Nv50Operand::cbuf(1, 0x6);
  CHECK(enc(kGt215, V, ib) == Nv50Status::OutOfRange);
  CHECK(enc(kG84, V, ib) == Nv50Status::WrongGeneration);
}

static void test_bar_out_nop() {
  Nv50Instr b = op(Nv50Op::Bar);
  b.barrier = 1;
  EXPECT_LONG(kG84, C, b, 0x0000400086200003, "bar inc wait 0x1 all");
  b.thread_count = 64;
  EXPECT_LONG(kG84, C, b, 0x0000000086208003, "bar inc wait 0x1 0x40");
  b.wait = false;
  b.arrive = false;
  EXPECT_LONG(kG84, C, b, 0x0000000080208003, "bar 0x1 0x40");
  b.thread_count = 0x1000;
  CHECK(enc(kG84, C, b) == Nv50Status::OutOfRange);
  b.thread_count = 0;
  b.barrier = 16;
  CHECK(enc(kG84, C, b) == Nv50Status::OutOfRange);
  b.barrier = 0;
  CHECK(enc(kG84, F, b) == Nv50Status::BadOperand);

  EXPECT_LONG(kG84, G, op(Nv50Op::Emit), 0xc0000780f0000201, "emit");
  EXPECT_LONG(kG84, G, op(Nv50Op::Restart), 0xc0000780f0000401, "restart");
  CHECK(enc(kG84, V, op(Nv50Op::Emit)) == Nv50Status::BadOperand);
  // Codegen's NOP: condition field 0 (envydis prints "never"); it has no effect either way.
  EXPECT_LONG(kG84, V, op(Nv50Op::Nop), 0xe0000000f0000001, "( never ) nop");
  Nv50Encoded x = EXPECT_LONG(kG84, V, op(Nv50Op::Exit), 0xe0000781f0000001, "exit nop");
  CHECK(x.layout.exit);
  Nv50Instr ge = op(Nv50Op::Exit);
  ge.guard = Nv50Guard::when(Nv50Condition::Ne, 0);
  EXPECT_LONG(kG84, V, ge, 0xe0000281f0000001, "exit ( lg $c0 ) nop");
}

static void test_patch() {
  uint64_t w = 0x0000078010020003;
  CHECK(nv50_patch_target(w, 0x40000 * 4 + 8));   // units 0x40002: 0x0002 at 26:11, 0x4 at 51:46
  CHECK(w == 0x0001078010001003);
  expect_text(kG84, V, w, 8, "bra 0x100008", __LINE__);
  uint64_t long_alu = 0x0000c780b0000405;
  CHECK(!nv50_patch_target(long_alu, 0x40));   // not a flow instruction
  CHECK(long_alu == 0x0000c780b0000405);
  CHECK(!nv50_patch_target(w, 2));
  CHECK(!nv50_patch_target(w, 1u << 24));
}

// A program: FADD (short), BRA, MOV (long: guarded), EXIT; the layout folds the EXIT into the MOV and pairs short forms.
static void test_program() {
  Nv50Instr add;
  add.op = Nv50Op::Add;
  add.dtype = add.stype = Nv50Type::F32;
  add.dst = R(1);
  add.src[0] = R(2);
  add.src[1] = R(3);
  Nv50Instr bra = op(Nv50Op::Bra);
  bra.target = 0;
  Nv50Instr mov;
  mov.op = Nv50Op::Mov;
  mov.dst = R(1);
  mov.src[0] = R(2);
  mov.guard = Nv50Guard::when(Nv50Condition::Eq, 0);
  Nv50Instr mov2 = mov;
  mov2.guard = Nv50Guard::always();
  const Nv50Instr program[] = {add, mov2, bra, mov, op(Nv50Op::Exit)};
  Nv50Encoded encoded[5];
  Nv50LayoutInstr layout[5];
  for (uint32_t k = 0; k < 5; ++k) {
    CHECK(Nv50Encoder(kG84, V).encode(program[k], &encoded[k]) == Nv50Status::Ok);
    layout[k] = encoded[k].layout;
  }
  SchedBlock block;
  block.first = 0;
  block.count = 5;
  drivertest::DmaArena arena{1ull << 20};
  List<Nv50Placed> placed(arena);
  List<uint32_t> offsets(arena);
  CHECK(nv50_layout(ArrayView<const Nv50LayoutInstr>(layout, 5), ArrayView<const SchedBlock>(&block, 1), placed, offsets) == Nv50LayoutError::None);
  List<uint32_t> words(arena);
  CHECK(nv50_emit(ArrayView<const Nv50Encoded>(encoded, 5), placed.view(), words));
  CHECK(words.count() * 4 == nv50_code_size(placed.view()));
  uint32_t at = 0;
  bool unused = true;
  CHECK(nv50_validate(words.view(), kG84, V, &at, &unused) == Nv50DecodeStatus::Ok && !unused && at == words.count() * 4);
  // The last instruction carries the exit (folded or appended).
  bool exits = false;
  for (const Nv50Placed& p : placed.view()) exits = p.exit_bit;
  CHECK(exits);

  // A short form asked of an instruction that has none, or an exit bit on the immediate form, is refused and leaves no words.
  Nv50Placed bad;
  bad.instruction = 2;   // BRA: long only
  bad.offset = 0;
  bad.long_form = false;
  CHECK(!nv50_emit(ArrayView<const Nv50Encoded>(encoded, 5), ArrayView<const Nv50Placed>(&bad, 1), words) && words.count() == 0);
  Nv50Instr imm = add;
  imm.src[1] = Nv50Operand::immediate(1);
  Nv50Encoded ie;
  CHECK(Nv50Encoder(kG84, V).encode(imm, &ie) == Nv50Status::Ok);
  Nv50Placed ex;
  ex.instruction = 0;
  ex.exit_bit = true;
  CHECK(!nv50_emit(ArrayView<const Nv50Encoded>(&ie, 1), ArrayView<const Nv50Placed>(&ex, 1), words));
  ex.instruction = 7;   // past the program
  ex.exit_bit = false;
  CHECK(!nv50_emit(ArrayView<const Nv50Encoded>(&ie, 1), ArrayView<const Nv50Placed>(&ex, 1), words));
  ex.instruction = 0;
  ex.offset = 8;   // offsets must follow each other
  CHECK(!nv50_emit(ArrayView<const Nv50Encoded>(&ie, 1), ArrayView<const Nv50Placed>(&ex, 1), words));
}

int main() {
  test_flow();
  test_bar_out_nop();
  test_patch();
  test_program();
  return finish("NvIsaNv50ControlTest");
}
