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

// The shader assembler of the R600/R700 unit (R600R700/AmdR600Isa, docs/Hardware/AMD/R600R700.md 11.10 and the Opcodes companion).
// Words are checked bit by bit against the companion's field positions, written out here as numbers: the ALU words of both
// generations (the R7xx OP2 opcode and OMOD move down a bit), the CF words, the layout (CF list, ALU clauses, 4-word aligned fetch
// clauses, ADDR in 2-word units), literals, kcache lines and selects, the constant-read limits of each generation, bank swizzles
// (vector and trans), PV/PS, reductions, slots, the address-register load of each chip and the DST_REL NOP quirk, the fetch
// clause sizes, the stack size, the required exports, and every refusal; then each out-of-memory point and random operands.
#include <stdint.h>
#include <stdio.h>
#include "FakeAmdR600Alloc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Isa.hpp"

using namespace hardware::amd_r600;
using amd_r600_test::FakeAmdR600Alloc;
using hardware::amd_radeon::Family;
using St = AmdR600AsmStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const AmdR600Chip kR600 = AmdR600Chip::for_tests(Family::R600, 0x9400);
const AmdR600Chip kRv610 = AmdR600Chip::for_tests(Family::RV610, 0x94C1);
const AmdR600Chip kRv670 = AmdR600Chip::for_tests(Family::RV670, 0x9501);
const AmdR600Chip kRv770 = AmdR600Chip::for_tests(Family::RV770, 0x9440);

using Src = AmdR600AluSrc;

AmdR600AluInstr op1(AmdR600AluOp op, uint32_t dst, uint32_t chan, Src a) {
  AmdR600AluInstr i;
  i.op = op;
  i.dst_gpr = static_cast<uint8_t>(dst);
  i.dst_chan = static_cast<uint8_t>(chan);
  i.src[0] = a;
  return i;
}
AmdR600AluInstr op2(AmdR600AluOp op, uint32_t dst, uint32_t chan, Src a, Src b) {
  AmdR600AluInstr i = op1(op, dst, chan, a);
  i.src[1] = b;
  return i;
}
AmdR600AluInstr op3(AmdR600AluOp op, uint32_t dst, uint32_t chan, Src a, Src b, Src c) {
  AmdR600AluInstr i = op2(op, dst, chan, a, b);
  i.src[2] = c;
  return i;
}
AmdR600AluInstr mov(uint32_t dst, uint32_t chan, Src a) { return op1(AmdR600AluOp::Mov, dst, chan, a); }

template <uint64_t N>
St group(AmdR600Assembler& a, const AmdR600AluInstr (&g)[N]) {
  return a.alu_group(ArrayView<const AmdR600AluInstr>(g, N));
}
St one(AmdR600Assembler& a, const AmdR600AluInstr& i) { return a.alu_group(ArrayView<const AmdR600AluInstr>(&i, 1)); }

St colour_export(AmdR600Assembler& a, uint32_t gpr) {
  AmdR600Export e;
  e.gpr = static_cast<uint8_t>(gpr);
  return a.export_(e);
}

uint32_t bits(uint32_t word, uint32_t lo, uint32_t width) { return (word >> lo) & ((width >= 32 ? 0 : (1u << width)) - 1u); }

// --- Tables and the word encoder -------------------------------------------------------------------------------------------------
void test_tables() {
  CHECK(kAluOpCount == 137 && kFetchOpCount == 38 && kCfOpCount == 48);
  CHECK(alu_op_info(AmdR600AluOp::Add).opcode == 0 && alu_op_info(AmdR600AluOp::Muladd).opcode == 0x10 &&
        alu_op_info(AmdR600AluOp::Muladd).sources == 3 && alu_op_info(AmdR600AluOp::Dot4).opcode == 0x50);
  CHECK(alu_op_slots(AmdR600AluOp::MovaGprInt, AmdR600Generation::R6xx) == AmdR600Slots::Trans &&
        alu_op_slots(AmdR600AluOp::MovaGprInt, AmdR600Generation::R7xx) == AmdR600Slots::None);
  CHECK(alu_op_slots(AmdR600AluOp::Dot4, AmdR600Generation::R7xx) == AmdR600Slots::Reduction);
  CHECK(alu_op_slots(static_cast<AmdR600AluOp>(200), AmdR600Generation::R6xx) == AmdR600Slots::None);
  uint32_t v = 0;
  CHECK(cf_op_value(AmdR600CfOp::ExportDone, AmdR600Generation::R6xx, &v) && v == 0x28);
  CHECK(!cf_op_value(AmdR600CfOp::WaitAck, AmdR600Generation::R6xx, &v) && cf_op_value(AmdR600CfOp::WaitAck, AmdR600Generation::R7xx, &v) &&
        v == 0x1A);
  CHECK(!cf_op_value(AmdR600CfOp::MemExport, AmdR600Generation::R6xx, &v) && cf_op_value(AmdR600CfOp::MemExport, AmdR600Generation::R7xx, &v) &&
        v == 0x3A);
  CHECK(!cf_op_value(static_cast<AmdR600CfOp>(99), AmdR600Generation::R7xx, &v));
  CHECK(fetch_op_value(AmdR600FetchOp::Vfetch, AmdR600Generation::R6xx, &v) && v == 0);
  CHECK(!fetch_op_value(static_cast<AmdR600FetchOp>(99), AmdR600Generation::R6xx, &v));
  CHECK(asm_status_name(St::BankSwizzle)[0] == 'B');
}

void test_encode_alu() {
  const uint32_t sel[3] = {2, 3, 0};
  uint32_t lit[3] = {0, 0, 0};
  AmdR600AluInstr add = op2(AmdR600AluOp::Mul, 1, 1, Src::gpr(2, 0), Src::gpr(3, 3));
  add.src[1].neg = true;
  add.clamp = true;
  add.omod = 1;
  AmdR600AluEncoded e{};
  CHECK(encode_alu(AmdR600Generation::R6xx, add, sel, lit, 0, true, &e));
  CHECK(e.word0 == (2u | 0u << 10 | 3u << 13 | 3u << 23 | 1u << 25 | 1u << 31));
  // WRITE_MASK 4, OMOD 7:6, ALU_INST 17:8, DST_GPR 27:21, DST_CHAN 30:29, CLAMP 31.
  CHECK(e.word1 == (1u << 4 | 1u << 6 | 1u << 8 | 1u << 21 | 1u << 29 | 1u << 31));
  // R7xx: OMOD 6:5, ALU_INST 17:7; INDEX_MODE never written.
  add.index_mode = kIndexArZ;
  CHECK(encode_alu(AmdR600Generation::R7xx, add, sel, lit, 3, false, &e));
  CHECK(e.word0 == (2u | 0u << 10 | 3u << 13 | 3u << 23 | 1u << 25));
  CHECK(e.word1 == (1u << 4 | 1u << 5 | 1u << 7 | 3u << 18 | 1u << 21 | 1u << 29 | 1u << 31));
  CHECK(encode_alu(AmdR600Generation::R6xx, add, sel, lit, 3, false, &e) && bits(e.word0, 26, 3) == kIndexArZ);
  // OP3: SRC2 in word 1, ALU_INST 17:13.
  const uint32_t sel3[3] = {1, 2, 3};
  AmdR600AluInstr mad = op3(AmdR600AluOp::Muladd, 4, 2, Src::gpr(1, 0), Src::gpr(2, 1), Src::gpr(3, 2));
  CHECK(encode_alu(AmdR600Generation::R7xx, mad, sel3, lit, 0, true, &e));
  CHECK(e.word1 == (3u | 2u << 10 | 0x10u << 13 | 4u << 21 | 2u << 29));
  CHECK(!encode_alu(AmdR600Generation::R6xx, op1(static_cast<AmdR600AluOp>(250), 0, 0, Src::gpr(0, 0)), sel, lit, 0, true, &e));
}

// --- A whole program and its layout -----------------------------------------------------------------------------------------------
void test_pixel_program() {
  FakeAmdR600Alloc alloc;
  {
    AmdR600Assembler a(kR600, AmdR600ShaderStage::Pixel, alloc);
    const AmdR600AluInstr g[4] = {mov(0, 0, Src::gpr(1, 0)), mov(0, 1, Src::gpr(1, 1)), mov(0, 2, Src::gpr(1, 2)), mov(0, 3, Src::gpr(1, 3))};
    CHECK(group(a, g) == St::Ok);
    CHECK(colour_export(a, 0) == St::Ok);
    List<uint32_t> out(alloc);
    AmdR600ProgramInfo info;
    CHECK(a.finish(out, &info) == St::Ok);
    CHECK(out.count() == 12 && info.words == 12 && info.cf_count == 2 && info.alu_clauses == 1 && info.fetch_clauses == 0);
    // CF 0: ALU at word 4 = ADDR 2, COUNT 3, CF_INST ALU (8), BARRIER.
    CHECK(out[0] == 2 && out[1] == (3u << 18 | 8u << 26 | 1u << 31));
    // CF 1: EXPORT_DONE (0x28) of colour 0 from R0, swizzle XYZW, END_OF_PROGRAM.
    CHECK(out[2] == 0 && out[3] == (0u | 1u << 3 | 2u << 6 | 3u << 9 | 1u << 21 | 0x28u << 23 | 1u << 31));
    for (uint32_t c = 0; c < 4; ++c) {
      CHECK(out[4 + 2 * c] == (1u | c << 10 | (c == 3 ? 1u << 31 : 0u)));
      CHECK(out[5 + 2 * c] == (1u << 4 | 0x19u << 8 | 0u << 21 | c << 29));
    }
    // NUM_GPRS 2, no stack without flow control in a pixel shader, DX10_CLAMP, R600 UNCACHED_FIRST_INST.
    CHECK(info.num_gprs == 2 && info.stack_size == 0 && info.resources == (2u | 1u << 21 | 1u << 28));
    CHECK(info.pixel_exports == 1 && !info.exports_depth && !info.kills);
  }
  CHECK(alloc.live() == 0);
  {
    // RV770: no UNCACHED_FIRST_INST; an ALU clause last gets a NOP with END_OF_PROGRAM... (pixel shaders need an export).
    AmdR600Assembler a(kRv770, AmdR600ShaderStage::Pixel, alloc);
    CHECK(one(a, mov(2, 0, Src::inline_constant(kSelOne))) == St::Ok);
    AmdR600Export e;
    e.gpr = 2;
    e.array_base = 61;   // depth
    CHECK(a.export_(e) == St::Ok);
    List<uint32_t> out(alloc);
    AmdR600ProgramInfo info;
    CHECK(a.finish(out, &info) == St::Ok && info.resources == (3u | 1u << 21) && info.exports_depth && info.pixel_exports == 0);
    CHECK(bits(out[4], 0, 9) == kSelOne);
  }
  CHECK(alloc.live() == 0);
}

void test_literals() {
  FakeAmdR600Alloc alloc;
  AmdR600Assembler a(kRv670, AmdR600ShaderStage::Pixel, alloc);
  const AmdR600AluInstr g[3] = {op2(AmdR600AluOp::Add, 0, 0, Src::gpr(1, 0), Src::lit(0x3F800000)),
                                op2(AmdR600AluOp::Mul, 0, 1, Src::gpr(1, 1), Src::lit(0x40000000)), mov(0, 2, Src::lit(0x3F800000))};
  CHECK(group(a, g) == St::Ok);
  CHECK(colour_export(a, 0) == St::Ok);
  List<uint32_t> out(alloc);
  AmdR600ProgramInfo info;
  CHECK(a.finish(out, &info) == St::Ok);
  // 3 instructions + 2 literal words = COUNT 4 - 1.
  CHECK(bits(out[1], 18, 7) == 3 && out.count() == 4 + 8);
  CHECK(bits(out[4], 13, 9) == kSelLiteral && bits(out[4], 23, 2) == 0);
  CHECK(bits(out[6], 13, 9) == kSelLiteral && bits(out[6], 23, 2) == 1);
  CHECK(bits(out[8], 0, 9) == kSelLiteral && bits(out[8], 10, 2) == 0 && (out[8] >> 31) == 1);
  CHECK(out[10] == 0x3F800000 && out[11] == 0x40000000);
  // Five distinct literals.
  AmdR600Assembler b(kRv670, AmdR600ShaderStage::Pixel, alloc);
  const AmdR600AluInstr five[5] = {mov(0, 0, Src::lit(1)), mov(0, 1, Src::lit(2)), mov(0, 2, Src::lit(3)), mov(0, 3, Src::lit(4)),
                                   mov(1, 0, Src::lit(5))};
  CHECK(group(b, five) == St::TooManyLiterals && b.status() == St::TooManyLiterals);
  CHECK(colour_export(b, 0) == St::TooManyLiterals);   // the first error sticks
}

void test_bank_swizzle() {
  FakeAmdR600Alloc alloc;
  {
    AmdR600Assembler a(kRv770, AmdR600ShaderStage::Pixel, alloc);
    const AmdR600AluInstr g[2] = {op3(AmdR600AluOp::Muladd, 0, 0, Src::gpr(1, 0), Src::gpr(2, 0), Src::gpr(3, 0)),
                                  op3(AmdR600AluOp::Muladd, 0, 1, Src::gpr(2, 0), Src::gpr(3, 0), Src::gpr(1, 0))};
    CHECK(group(a, g) == St::Ok);
    CHECK(colour_export(a, 0) == St::Ok);
    List<uint32_t> out(alloc);
    CHECK(a.finish(out, nullptr) == St::Ok);
    CHECK(bits(out[5], 18, 3) == 0 && bits(out[7], 18, 3) == 2);   // VEC_012, then VEC_120
  }
  {
    // Six different registers on channel X in three cycles.
    AmdR600Assembler a(kRv770, AmdR600ShaderStage::Pixel, alloc);
    const AmdR600AluInstr g[2] = {op3(AmdR600AluOp::Muladd, 0, 0, Src::gpr(1, 0), Src::gpr(2, 0), Src::gpr(3, 0)),
                                  op3(AmdR600AluOp::Muladd, 0, 1, Src::gpr(4, 0), Src::gpr(5, 0), Src::gpr(6, 0))};
    CHECK(group(a, g) == St::BankSwizzle);
  }
  {
    // Trans: constants take the first cycles; a GPR in src2 behind two constants needs SCL_122.
    AmdR600Assembler a(kR600, AmdR600ShaderStage::Pixel, alloc);
    const AmdR600AluInstr g[5] = {mov(0, 0, Src::gpr(1, 0)), mov(0, 1, Src::gpr(1, 1)), mov(0, 2, Src::gpr(1, 2)), mov(0, 3, Src::gpr(1, 3)),
                                  op3(AmdR600AluOp::Muladd, 2, 0, Src::constant(0, 0, 0), Src::lit(7), Src::gpr(1, 1))};
    CHECK(group(a, g) == St::Ok);
    CHECK(colour_export(a, 0) == St::Ok);
    List<uint32_t> out(alloc);
    CHECK(a.finish(out, nullptr) == St::Ok);
    CHECK(bits(out[13], 18, 3) == 1);
  }
  {
    // Three constants in the trans slot.
    AmdR600Assembler a(kR600, AmdR600ShaderStage::Pixel, alloc);
    const AmdR600AluInstr g[5] = {mov(0, 0, Src::gpr(1, 0)), mov(0, 1, Src::gpr(1, 1)), mov(0, 2, Src::gpr(1, 2)), mov(0, 3, Src::gpr(1, 3)),
                                  op3(AmdR600AluOp::Muladd, 2, 0, Src::constant(0, 0, 0), Src::lit(7), Src::inline_constant(kSelHalf))};
    CHECK(group(a, g) == St::BankSwizzle);
  }
  CHECK(alloc.live() == 0);
}

void test_constant_reads_and_kcache() {
  FakeAmdR600Alloc alloc;
  {
    AmdR600Assembler a(kR600, AmdR600ShaderStage::Pixel, alloc);
    const AmdR600AluInstr g[5] = {mov(0, 0, Src::constant(0, 0, 0)), mov(0, 1, Src::constant(0, 0, 1)), mov(0, 2, Src::constant(0, 1, 0)),
                                  mov(0, 3, Src::constant(0, 1, 1)), mov(1, 0, Src::constant(0, 2, 0))};
    CHECK(group(a, g) == St::ConstantReads);   // five (constant, channel) pairs on R6xx
  }
  {
    AmdR600Assembler a(kR600, AmdR600ShaderStage::Pixel, alloc);
    const AmdR600AluInstr g[5] = {mov(0, 0, Src::constant(0, 0, 0)), mov(0, 1, Src::constant(0, 0, 1)), mov(0, 2, Src::constant(0, 1, 0)),
                                  mov(0, 3, Src::constant(0, 1, 1)), mov(1, 0, Src::constant(0, 1, 1))};
    CHECK(group(a, g) == St::Ok);
  }
  {
    // R7xx: at most two (constant, channel pair) reads.
    AmdR600Assembler a(kRv770, AmdR600ShaderStage::Pixel, alloc);
    const AmdR600AluInstr ok[4] = {mov(0, 0, Src::constant(0, 0, 0)), mov(0, 1, Src::constant(0, 0, 1)), mov(0, 2, Src::constant(0, 0, 2)),
                                   mov(0, 3, Src::constant(0, 0, 3))};
    CHECK(group(a, ok) == St::Ok);
    const AmdR600AluInstr bad[3] = {mov(0, 0, Src::constant(0, 0, 0)), mov(0, 1, Src::constant(0, 0, 2)), mov(0, 2, Src::constant(0, 1, 0))};
    CHECK(group(a, bad) == St::ConstantReads);
  }
  {
    AmdR600Assembler a(kRv770, AmdR600ShaderStage::Pixel, alloc);
    CHECK(one(a, mov(0, 0, Src::constant(0, 5, 0))) == St::Ok);    // bank 0 line 0 -> set 0
    CHECK(one(a, mov(0, 1, Src::constant(1, 40, 1))) == St::Ok);   // bank 1 line 2 -> set 1
    CHECK(one(a, mov(0, 2, Src::constant(0, 20, 2))) == St::Ok);   // bank 0 line 1 -> set 0 grows to two lines
    CHECK(one(a, mov(0, 3, Src::constant(2, 0, 3))) == St::Ok);    // a third bank: the clause splits
    CHECK(colour_export(a, 0) == St::Ok);
    List<uint32_t> out(alloc);
    AmdR600ProgramInfo info;
    CHECK(a.finish(out, &info) == St::Ok && info.alu_clauses == 2 && info.cf_count == 3);
    // Clause 1: KCACHE_BANK0 0, BANK1 1, MODE0 2 (two lines), MODE1 1, ADDR0 0, ADDR1 2, COUNT 3 - 1.
    CHECK(bits(out[0], 22, 4) == 0 && bits(out[0], 26, 4) == 1 && bits(out[0], 30, 2) == 2);
    CHECK(bits(out[1], 0, 2) == 1 && bits(out[1], 2, 8) == 0 && bits(out[1], 10, 8) == 2 && bits(out[1], 18, 7) == 2);
    const uint32_t first = bits(out[0], 0, 22) * 2;
    CHECK(bits(out[first], 0, 9) == 128 + 5 && bits(out[first + 2], 0, 9) == 160 + 8 && bits(out[first + 4], 0, 9) == 128 + 20);
    // Clause 2: bank 2 line 0 in set 0.
    CHECK(bits(out[2], 22, 4) == 2 && bits(out[2], 30, 2) == 1 && bits(out[3], 0, 2) == 0 && bits(out[3], 18, 7) == 0);
    CHECK(bits(out[bits(out[2], 0, 22) * 2], 0, 9) == 128);
  }
  {
    // Three lines in one group cannot be held (R6xx, whose four constant reads allow three different constants).
    AmdR600Assembler a(kR600, AmdR600ShaderStage::Pixel, alloc);
    const AmdR600AluInstr g[3] = {mov(0, 0, Src::constant(0, 0, 0)), mov(0, 1, Src::constant(1, 0, 1)), mov(0, 2, Src::constant(2, 0, 0))};
    CHECK(group(a, g) == St::KcacheLines);
  }
  CHECK(alloc.live() == 0);
}

void test_previous_results_slots_reductions() {
  FakeAmdR600Alloc alloc;
  {
    AmdR600Assembler a(kRv770, AmdR600ShaderStage::Pixel, alloc);
    CHECK(one(a, mov(0, 0, Src::pv(0))) == St::PreviousResult);   // PV at the start of a clause
  }
  {
    AmdR600Assembler a(kRv770, AmdR600ShaderStage::Pixel, alloc);
    CHECK(one(a, mov(1, 0, Src::gpr(2, 0))) == St::Ok);
    CHECK(one(a, mov(1, 1, Src::pv(0))) == St::Ok);
    CHECK(one(a, mov(1, 2, Src::ps())) == St::PreviousResult);   // the previous group had no trans instruction
  }
  {
    AmdR600Assembler a(kRv770, AmdR600ShaderStage::Pixel, alloc);
    const AmdR600AluInstr g[2] = {mov(1, 0, Src::gpr(2, 0)), op1(AmdR600AluOp::RecipIeee, 1, 1, Src::gpr(2, 1))};
    CHECK(group(a, g) == St::Ok);
    const AmdR600AluInstr h[2] = {op2(AmdR600AluOp::Add, 3, 0, Src::pv(0), Src::ps()), mov(3, 1, Src::pv(1))};
    CHECK(group(a, h) == St::PreviousResult);   // slot Y was not written (RECIP went to trans)
  }
  {
    AmdR600Assembler a(kRv770, AmdR600ShaderStage::Pixel, alloc);
    AmdR600AluInstr dot[4];
    for (uint32_t c = 0; c < 4; ++c) dot[c] = op2(AmdR600AluOp::Dot4, 1, c, Src::gpr(2, c), Src::gpr(3, c));
    CHECK(group(a, dot) == St::Ok);
    const AmdR600AluInstr three[3] = {dot[0], dot[1], dot[2]};
    CHECK(group(a, three) == St::BadSlot);
  }
  {
    AmdR600Assembler a(kRv770, AmdR600ShaderStage::Pixel, alloc);
    const AmdR600AluInstr g[3] = {mov(1, 0, Src::gpr(2, 0)), mov(2, 0, Src::gpr(2, 0)), mov(3, 0, Src::gpr(2, 0))};
    CHECK(group(a, g) == St::SlotTaken);   // X, then trans, then nothing
  }
  {
    AmdR600Assembler a(kRv770, AmdR600ShaderStage::Pixel, alloc);
    const AmdR600AluInstr g[2] = {op1(AmdR600AluOp::RecipIeee, 1, 0, Src::gpr(2, 0)), op1(AmdR600AluOp::RecipIeee, 1, 1, Src::gpr(2, 1))};
    CHECK(group(a, g) == St::SlotTaken);
  }
  {
    AmdR600Assembler a(kRv770, AmdR600ShaderStage::Pixel, alloc);
    CHECK(one(a, op1(AmdR600AluOp::MovaInt, 0, 0, Src::gpr(1, 0))) == St::BadSlot);   // AR only through load_address_register()
    AmdR600Assembler b(kRv770, AmdR600ShaderStage::Pixel, alloc);
    AmdR600AluInstr abs3 = op3(AmdR600AluOp::Muladd, 0, 0, Src::gpr(1, 0), Src::gpr(1, 1), Src::gpr(1, 2));
    abs3.src[0].abs = true;
    CHECK(one(b, abs3) == St::BadOperand);
    AmdR600Assembler c(kRv770, AmdR600ShaderStage::Pixel, alloc);
    CHECK(one(c, mov(128, 0, Src::gpr(1, 0))) == St::BadOperand);
    AmdR600Assembler d(kRv770, AmdR600ShaderStage::Pixel, alloc);
    CHECK(one(d, mov(0, 0, Src::constant(16, 0, 0))) == St::BadOperand);
    AmdR600Assembler e(kRv770, AmdR600ShaderStage::Pixel, alloc);
    CHECK(e.alu_group(ArrayView<const AmdR600AluInstr>()) == St::BadSlot);
  }
  CHECK(alloc.live() == 0);
}

void test_address_register() {
  FakeAmdR600Alloc alloc;
  AmdR600AluInstr rel = mov(1, 0, Src::gpr(4, 0));
  rel.src[0].rel = true;
  {
    AmdR600Assembler a(kR600, AmdR600ShaderStage::Pixel, alloc);
    CHECK(one(a, rel) == St::NoAddressRegister);
  }
  {
    // R600: MOVA_GPR_INT (trans, loop index mode) and USES_WATERFALL; a relative write is followed by a NOP group.
    AmdR600Assembler a(kR600, AmdR600ShaderStage::Pixel, alloc);
    CHECK(a.load_address_register(7, 2) == St::Ok);
    CHECK(one(a, rel) == St::Ok);
    AmdR600AluInstr wrel = mov(8, 1, Src::gpr(2, 0));
    wrel.dst_rel = true;
    CHECK(one(a, wrel) == St::Ok);
    CHECK(colour_export(a, 0) == St::Ok);
    List<uint32_t> out(alloc);
    CHECK(a.finish(out, nullptr) == St::Ok);
    CHECK(bits(out[1], 25, 1) == 1 && bits(out[1], 18, 7) == 3);   // 3 groups + the NOP
    CHECK(bits(out[5], 8, 10) == 0x60 && bits(out[4], 26, 3) == kIndexLoop && bits(out[4], 0, 9) == 7 && bits(out[4], 10, 2) == 2);
    CHECK(bits(out[11], 8, 10) == alu_op_info(AmdR600AluOp::AluNop).opcode && (out[10] >> 31) == 1);
  }
  {
    // RV670: MOVA_INT, no waterfall, no NOP.
    AmdR600Assembler a(kRv670, AmdR600ShaderStage::Pixel, alloc);
    CHECK(a.load_address_register(7, 0) == St::Ok);
    AmdR600AluInstr wrel = mov(8, 1, Src::gpr(2, 0));
    wrel.dst_rel = true;
    CHECK(one(a, wrel) == St::Ok);
    CHECK(colour_export(a, 0) == St::Ok);
    List<uint32_t> out(alloc);
    CHECK(a.finish(out, nullptr) == St::Ok);
    CHECK(bits(out[1], 25, 1) == 0 && bits(out[1], 18, 7) == 1);
    CHECK(bits(out[5], 8, 10) == 0x18);
  }
  {
    // RV770: MOVA_INT and the NOP; only AR.x.
    AmdR600Assembler a(kRv770, AmdR600ShaderStage::Pixel, alloc);
    CHECK(a.load_address_register(7, 0) == St::Ok);
    AmdR600AluInstr wrel = mov(8, 1, Src::gpr(2, 0));
    wrel.dst_rel = true;
    CHECK(one(a, wrel) == St::Ok);
    CHECK(colour_export(a, 0) == St::Ok);
    List<uint32_t> out(alloc);
    CHECK(a.finish(out, nullptr) == St::Ok);
    CHECK(bits(out[1], 18, 7) == 2 && bits(out[5], 7, 11) == 0x18);
    AmdR600Assembler b(kRv770, AmdR600ShaderStage::Pixel, alloc);
    CHECK(b.load_address_register(7, 0) == St::Ok);
    AmdR600AluInstr y = rel;
    y.index_mode = kIndexArY;
    CHECK(one(b, y) == St::NotOnThisChip);
  }
  {
    // AR is per clause: a split reloads it from the same register.
    AmdR600Assembler a(kRv770, AmdR600ShaderStage::Pixel, alloc);
    CHECK(a.load_address_register(9, 1) == St::Ok);
    for (uint32_t i = 0; i < 127; ++i) CHECK(one(a, mov(1, i & 3, Src::gpr(2, 0))) == St::Ok);
    CHECK(one(a, rel) == St::Ok);
    CHECK(colour_export(a, 0) == St::Ok);
    List<uint32_t> out(alloc);
    AmdR600ProgramInfo info;
    CHECK(a.finish(out, &info) == St::Ok && info.alu_clauses == 2);
    const uint32_t second = bits(out[2], 0, 22) * 2;
    CHECK(bits(out[3], 18, 7) == 1 && bits(out[second + 1], 7, 11) == 0x18 && bits(out[second], 0, 9) == 9);
  }
  CHECK(alloc.live() == 0);
}

void test_fetch_clauses() {
  FakeAmdR600Alloc alloc;
  const AmdR600Chip* const chips[2] = {&kR600, &kRv770};
  for (const AmdR600Chip* chip : chips) {
    AmdR600Assembler a(*chip, AmdR600ShaderStage::Fetch, alloc);
    for (uint32_t i = 0; i < 9; ++i) {
      AmdR600VtxInstr v;
      v.buffer_id = static_cast<uint8_t>(160 + i);
      v.dst_gpr = static_cast<uint8_t>(i + 1);
      v.mega_fetch_count = 15;
      v.data_format = 0x23;
      v.offset = static_cast<uint16_t>(i * 4);
      CHECK(a.vertex_fetch(v) == St::Ok);
    }
    List<uint32_t> out(alloc);
    AmdR600ProgramInfo info;
    CHECK(a.finish(out, &info) == St::Ok);
    if (chip->r7xx()) {
      // One clause of 9: COUNT 0 + COUNT_3 1; then RET.  CF words 4 -> clause at word 4 (ADDR 2).
      CHECK(info.fetch_clauses == 1 && info.cf_count == 2 && out[0] == 2 && bits(out[1], 10, 3) == 0 && bits(out[1], 19, 1) == 1 &&
            bits(out[1], 23, 7) == 2);
      CHECK(bits(out[3], 23, 7) == 0x14 && bits(out[3], 21, 1) == 0);
      CHECK(out.count() == 4 + 36 && bits(out[4], 8, 8) == 160 && bits(out[4], 26, 6) == 15 && bits(out[5], 0, 7) == 1 &&
            bits(out[5], 22, 6) == 0x23 && bits(out[6], 0, 16) == 0 && bits(out[6], 19, 1) == 1);
    } else {
      // Two clauses (8 + 1); CF words 6 -> first clause at word 8 (4-word aligned, ADDR 4).
      CHECK(info.fetch_clauses == 2 && info.cf_count == 3 && out[0] == 4 && bits(out[1], 10, 3) == 7 && out[2] == 4 + 16 &&
            bits(out[3], 10, 3) == 0);
      CHECK(out.count() == 8 + 36);
    }
    CHECK(info.num_gprs == 10 && info.stack_size == 0);
  }
  {
    // A texture fetch reading a register an earlier one of the clause writes starts a new clause.
    AmdR600Assembler a(kRv770, AmdR600ShaderStage::Pixel, alloc);
    AmdR600TexInstr t;
    t.src_gpr = 0;
    t.dst_gpr = 1;
    CHECK(a.texture(t) == St::Ok);
    t.src_gpr = 2;
    t.dst_gpr = 3;
    CHECK(a.texture(t) == St::Ok);
    t.src_gpr = 1;
    t.dst_gpr = 4;
    t.resource_id = 3;
    t.sampler_id = 2;
    t.offset[0] = -1;
    CHECK(a.texture(t) == St::Ok);
    CHECK(colour_export(a, 4) == St::Ok);
    List<uint32_t> out(alloc);
    AmdR600ProgramInfo info;
    CHECK(a.finish(out, &info) == St::Ok && info.fetch_clauses == 2);
    CHECK(bits(out[1], 10, 3) == 1 && bits(out[3], 10, 3) == 0 && bits(out[1], 23, 7) == 1);
    const uint32_t w = out[2] * 2;
    CHECK(bits(out[w], 8, 8) == 3 && bits(out[w], 16, 7) == 1 && bits(out[w + 1], 0, 7) == 4 && bits(out[w + 2], 0, 5) == 0x1F &&
          bits(out[w + 2], 15, 5) == 2 && bits(out[w + 1], 28, 1) == 1);
  }
  {
    AmdR600Assembler a(kRv770, AmdR600ShaderStage::Pixel, alloc);
    AmdR600TexInstr t;
    t.op = AmdR600FetchOp::Vfetch;
    CHECK(a.texture(t) == St::BadOperand);
    AmdR600Assembler b(kRv770, AmdR600ShaderStage::Pixel, alloc);
    AmdR600VtxInstr v;
    v.num_format = 3;
    CHECK(b.vertex_fetch(v) == St::BadOperand);
    AmdR600Assembler c(kRv770, AmdR600ShaderStage::Pixel, alloc);
    AmdR600TexInstr t2;
    t2.offset[1] = 16;
    CHECK(c.texture(t2) == St::BadOperand);
  }
  CHECK(alloc.live() == 0);
}

void test_flow_and_stack() {
  FakeAmdR600Alloc alloc;
  auto flow = [](AmdR600Assembler& a, AmdR600CfOp op, uint32_t* index = nullptr) {
    AmdR600CfFlow f;
    f.op = op;
    return a.flow(f, index);
  };
  {
    // R600 (64-wide, E = 4): a loop and a push: (1 * 4) + 1 + 2 = 7 elements = 2 entries.
    AmdR600Assembler a(kR600, AmdR600ShaderStage::Pixel, alloc);
    uint32_t loop = 0, push = 0;
    CHECK(flow(a, AmdR600CfOp::LoopStartDx10, &loop) == St::Ok);
    CHECK(flow(a, AmdR600CfOp::Push, &push) == St::Ok);
    CHECK(one(a, mov(1, 0, Src::gpr(2, 0))) == St::Ok);
    const uint32_t pop_at = a.next_cf_index();
    CHECK(flow(a, AmdR600CfOp::Pop) == St::Ok);
    uint32_t end = 0;
    CHECK(flow(a, AmdR600CfOp::LoopEnd, &end) == St::Ok);
    CHECK(a.set_target(push, pop_at) == St::Ok && a.set_target(loop, end + 1) == St::Ok && a.set_target(end, loop + 1) == St::Ok);
    CHECK(a.set_target(2, 0) == St::BadTarget);   // the ALU clause takes no target
  }
  {
    AmdR600Assembler a(kR600, AmdR600ShaderStage::Pixel, alloc);
    uint32_t loop = 0, push = 0, end = 0;
    CHECK(flow(a, AmdR600CfOp::LoopStartDx10, &loop) == St::Ok);
    CHECK(flow(a, AmdR600CfOp::Push, &push) == St::Ok);
    CHECK(one(a, mov(1, 0, Src::gpr(2, 0))) == St::Ok);
    CHECK(flow(a, AmdR600CfOp::Pop) == St::Ok);
    CHECK(flow(a, AmdR600CfOp::LoopEnd, &end) == St::Ok);
    CHECK(a.set_target(push, 3) == St::Ok && a.set_target(loop, end + 1) == St::Ok && a.set_target(end, loop + 1) == St::Ok);
    CHECK(colour_export(a, 1) == St::Ok);
    List<uint32_t> out(alloc);
    AmdR600ProgramInfo info;
    CHECK(a.finish(out, &info) == St::Ok && info.stack_size == 2);
    CHECK(out[0] == 5 && bits(out[1], 23, 7) == 0x06 && bits(out[3], 23, 7) == 0x0B && out[2] == 3 && out[8] == 1);
  }
  {
    // RV610 (32-wide, E = 8): (1 * 8) + 1 + 2 = 11 elements = 3 entries.
    AmdR600Assembler a(kRv610, AmdR600ShaderStage::Pixel, alloc);
    CHECK(flow(a, AmdR600CfOp::LoopStartDx10) == St::Ok);
    CHECK(a.begin_alu_clause(AmdR600AluClauseKind::PushBefore) == St::Ok);
    CHECK(one(a, op2(AmdR600AluOp::PredSetgt, 1, 0, Src::gpr(2, 0), Src::inline_constant(kSelZero))) == St::Ok);
    CHECK(a.begin_alu_clause(AmdR600AluClauseKind::PopAfter) == St::Ok);
    CHECK(one(a, mov(1, 0, Src::gpr(2, 0))) == St::Ok);
    CHECK(flow(a, AmdR600CfOp::LoopEnd) == St::Ok);
    CHECK(colour_export(a, 1) == St::Ok);
    List<uint32_t> out(alloc);
    AmdR600ProgramInfo info;
    CHECK(a.finish(out, &info) == St::Ok && info.stack_size == 3);
    CHECK(bits(out[3], 26, 4) == 0x9 && bits(out[5], 26, 4) == 0xA);
  }
  {
    AmdR600Assembler a(kR600, AmdR600ShaderStage::Pixel, alloc);
    CHECK(flow(a, AmdR600CfOp::Pop) == St::StackUnbalanced);
    AmdR600Assembler b(kR600, AmdR600ShaderStage::Pixel, alloc);
    CHECK(flow(b, AmdR600CfOp::Push) == St::Ok && colour_export(b, 0) == St::Ok);
    List<uint32_t> out(alloc);
    CHECK(b.finish(out, nullptr) == St::StackUnbalanced);
    AmdR600Assembler c(kR600, AmdR600ShaderStage::Pixel, alloc);
    CHECK(flow(c, AmdR600CfOp::LoopEnd) == St::StackUnbalanced);
    AmdR600Assembler d(kR600, AmdR600ShaderStage::Pixel, alloc);
    CHECK(flow(d, AmdR600CfOp::WaitAck) == St::NotOnThisChip);
    AmdR600Assembler e(kR600, AmdR600ShaderStage::Pixel, alloc);
    CHECK(flow(e, AmdR600CfOp::Alu) == St::BadOperand);
    AmdR600Assembler f(kR600, AmdR600ShaderStage::Pixel, alloc);
    uint32_t jump = 0;
    CHECK(flow(f, AmdR600CfOp::Jump, &jump) == St::Ok && f.set_target(jump, 50) == St::Ok && colour_export(f, 0) == St::Ok);
    CHECK(f.finish(out, nullptr) == St::BadTarget && out.count() == 0);
  }
  {
    // Without flow control a vertex shader gets a stack of 1; it needs a position and a parameter export.
    AmdR600Assembler a(kRv770, AmdR600ShaderStage::Vertex, alloc);
    AmdR600Export pos;
    pos.type = AmdR600ExportType::Position;
    pos.array_base = 60;
    CHECK(a.export_(pos) == St::Ok);
    List<uint32_t> out(alloc);
    CHECK(a.finish(out, nullptr) == St::MissingExport);
    AmdR600Assembler b(kRv770, AmdR600ShaderStage::Vertex, alloc);
    AmdR600Export param;
    param.type = AmdR600ExportType::Parameter;
    param.gpr = 1;
    param.burst = 2;
    CHECK(b.export_(pos) == St::Ok && b.export_(param) == St::Ok);
    AmdR600ProgramInfo info;
    CHECK(b.finish(out, &info) == St::Ok && info.stack_size == 1 && info.num_gprs == 3 && info.cf_count == 2);
    CHECK(bits(out[1], 23, 7) == 0x28 && bits(out[1], 21, 1) == 0 && bits(out[3], 23, 7) == 0x28 && bits(out[3], 21, 1) == 1 &&
          bits(out[3], 17, 4) == 1 && bits(out[2], 13, 2) == 2 && bits(out[0], 13, 2) == 1 && bits(out[0], 0, 13) == 60);
    AmdR600Assembler c(kRv770, AmdR600ShaderStage::Pixel, alloc);
    CHECK(c.finish(out, nullptr) == St::MissingExport);
  }
  {
    // Stream-out write (MEM_STREAM0) and the R7xx-only MEM_EXPORT.
    AmdR600Assembler a(kR600, AmdR600ShaderStage::Vertex, alloc);
    AmdR600MemExport m;
    m.gpr = 3;
    m.array_size = 0xFFF;
    m.comp_mask = 0x7;
    m.burst = 1;
    CHECK(a.mem_export(m) == St::Ok);
    m.op = AmdR600CfOp::MemExport;
    CHECK(a.mem_export(m) == St::NotOnThisChip);
    AmdR600Assembler b(kRv770, AmdR600ShaderStage::Geometry, alloc);
    m.op = AmdR600CfOp::MemStream1;
    CHECK(b.mem_export(m) == St::Ok);
    List<uint32_t> out(alloc);
    CHECK(b.finish(out, nullptr) == St::Ok);
    CHECK(bits(out[0], 15, 7) == 3 && bits(out[1], 0, 12) == 0xFFF && bits(out[1], 12, 4) == 7 && bits(out[1], 23, 7) == 0x21 &&
          bits(out[1], 21, 1) == 1);
    m.comp_mask = 0x10;
    AmdR600Assembler c(kRv770, AmdR600ShaderStage::Geometry, alloc);
    CHECK(c.mem_export(m) == St::BadOperand);
  }
  CHECK(alloc.live() == 0);
}

void test_clause_size() {
  FakeAmdR600Alloc alloc;
  {
  AmdR600Assembler a(kRv770, AmdR600ShaderStage::Pixel, alloc);
  CHECK(a.begin_alu_clause(AmdR600AluClauseKind::PushBefore) == St::Ok);
  CHECK(one(a, op2(AmdR600AluOp::PredSetgt, 1, 0, Src::gpr(2, 0), Src::inline_constant(kSelZero))) == St::Ok);
  CHECK(a.begin_alu_clause(AmdR600AluClauseKind::PopAfter) == St::Ok);
  for (uint32_t i = 0; i < 129; ++i) CHECK(one(a, mov(1, i & 3, Src::gpr(2, 0))) == St::Ok);
  CHECK(colour_export(a, 1) == St::Ok);
  List<uint32_t> out(alloc);
  AmdR600ProgramInfo info;
  CHECK(a.finish(out, &info) == St::Ok && info.alu_clauses == 3);
  // The pop moves to the part that ends the clause: ALU (128 slots), ALU_POP_AFTER (1 slot).
  CHECK(bits(out[3], 26, 4) == 0x8 && bits(out[3], 18, 7) == 127 && bits(out[5], 26, 4) == 0xA && bits(out[5], 18, 7) == 0);
  }
  CHECK(alloc.live() == 0);
}

// Every allocation of a full program fails in turn: the result is Ok or OutOfMemory, never anything else, and nothing leaks.
void test_out_of_memory() {
  FakeAmdR600Alloc alloc;
  bool reached_ok = false;
  for (int64_t n = 0; n < 200 && !reached_ok; ++n) {
    alloc.fail_after(n);
    St result = St::Ok;
    {
      AmdR600Assembler a(kR600, AmdR600ShaderStage::Pixel, alloc);
      AmdR600CfFlow push;
      push.op = AmdR600CfOp::Push;
      (void)a.flow(push);
      AmdR600TexInstr t;
      t.dst_gpr = 1;
      (void)a.texture(t);
      for (uint32_t i = 0; i < 20; ++i) (void)one(a, op2(AmdR600AluOp::Add, 1, i & 3, Src::gpr(1, i & 3), Src::lit(i)));
      AmdR600CfFlow pop;
      pop.op = AmdR600CfOp::Pop;
      (void)a.flow(pop);
      (void)colour_export(a, 1);
      List<uint32_t> out(alloc);
      result = a.finish(out, nullptr);
      CHECK(result == St::Ok || result == St::OutOfMemory);
      if (result == St::Ok) CHECK(out.count() > 0);
    }
    CHECK(alloc.live() == 0);
    reached_ok = result == St::Ok && alloc.failures() == 0;
  }
  alloc.fail_after(-1);
  CHECK(reached_ok);
}

// Random operands: every group is accepted or refused with a status, and the sanitizers see nothing.
void test_random_operands() {
  FakeAmdR600Alloc alloc;
  uint64_t state = 0x9E3779B97F4A7C15ull;
  auto next = [&state]() {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return static_cast<uint32_t>(state);
  };
  uint32_t accepted = 0;
  for (uint32_t round = 0; round < 300; ++round) {
    const AmdR600Chip& chip = (round & 1) ? kRv770 : kR600;
    AmdR600Assembler a(chip, AmdR600ShaderStage::Pixel, alloc);
    for (uint32_t g = 0; g < 8; ++g) {
      AmdR600AluInstr instrs[5];
      const uint32_t n = 1 + next() % 5;
      for (uint32_t i = 0; i < n; ++i) {
        AmdR600AluInstr& in = instrs[i];
        in.op = static_cast<AmdR600AluOp>(next() % (kAluOpCount + 3));
        in.dst_gpr = static_cast<uint8_t>(next() % 130);
        in.dst_chan = static_cast<uint8_t>(next() % 4);
        in.dst_rel = (next() % 16) == 0;
        in.omod = static_cast<uint8_t>(next() % 4);
        in.index_mode = static_cast<uint8_t>(next() % 6);
        for (Src& s : in.src) {
          s.kind = static_cast<AmdR600SrcKind>(next() % 8);
          s.index = static_cast<uint16_t>(next() % 300);
          s.bank = static_cast<uint8_t>(next() % 17);
          s.chan = static_cast<uint8_t>(next() % 5);
          s.rel = (next() % 16) == 0;
          s.literal = next();
          if (s.kind == AmdR600SrcKind::Inline) s.index = static_cast<uint16_t>(kSelZero + next() % 6);
        }
      }
      const St s = a.alu_group(ArrayView<const AmdR600AluInstr>(instrs, n));
      accepted += s == St::Ok;
      if (s != St::Ok) break;
    }
    (void)colour_export(a, 0);
    List<uint32_t> out(alloc);
    (void)a.finish(out, nullptr);
  }
  CHECK(alloc.live() == 0);
  printf("random groups accepted: %u\n", accepted);
}

}  // namespace

int main() {
  test_tables();
  test_encode_alu();
  test_pixel_program();
  test_literals();
  test_bank_swizzle();
  test_constant_reads_and_kcache();
  test_previous_results_slots_reductions();
  test_address_register();
  test_fetch_clauses();
  test_flow_and_stack();
  test_clause_size();
  test_out_of_memory();
  test_random_operands();
  if (g_failed) {
    printf("AmdR600IsaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600IsaTest: all passed\n");
  return 0;
}
