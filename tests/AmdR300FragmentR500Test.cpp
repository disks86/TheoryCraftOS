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

// The R500 fragment encoder (AMD/R300/AmdR300FragmentR500) against docs/Hardware/AMD/R300.md 11.11: inline constants, the six words
// of ALU, output, texture and flow-control instructions worked out from the field tables, the constructs of the flow-control table
// with their addresses and pop counts, full flow-control mode, the semaphores, the derivative no-op, the closing output instruction,
// the control registers and the upload sequence, constants, every rejection, and programs run in the R500 US model
// (tests/FakeAmdR300Us.hpp), which also checks the semaphore, derivative and last-instruction rules.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdR300Stream.hpp"
#include "FakeAmdR300Us.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300FragmentR500.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdR300Chip chip(uint16_t id) {
  AmdR300Chip c;
  if (!AmdR300Chip::identify(id, BusFacts{}, &c)) CHECK(false);
  return c;
}
constexpr uint16_t kR420 = 0x4A48, kRv515 = 0x7140, kR520 = 0x7100, kRv530 = 0x71C0;

uint32_t fb(float f) { return __builtin_bit_cast(uint32_t, f); }

struct Out {
  DmaArena arena;
  List<uint32_t> list{arena};
  AmdR300CommandWriter writer{list};
  std::vector<uint32_t> words() const {
    std::vector<uint32_t> w;
    for (uint64_t i = 0; i < list.count(); ++i) w.push_back(list[i]);
    return w;
  }
};

void test_inline() {
  uint8_t b = 0;
  bool neg = true;
  CHECK(r500_inline_constant(fb(1.0f), &b, &neg) && b == 0x38 && !neg);
  CHECK(r500_inline_constant(fb(0.5f), &b, &neg) && b == 0x30);
  CHECK(r500_inline_constant(fb(1.5f), &b, &neg) && b == 0x3C);
  CHECK(r500_inline_constant(fb(ldexpf(1.0f, -7)), &b, &neg) && b == 0x00);
  CHECK(r500_inline_constant(fb(256.0f), &b, &neg) && b == 0x78);
  CHECK(r500_inline_constant(fb(480.0f), &b, &neg) && b == 0x7F);
  CHECK(r500_inline_constant(fb(-2.0f), &b, &neg) && b == 0x40 && neg);
  CHECK(!r500_inline_constant(fb(0.0f), &b, &neg) && !r500_inline_constant(0x80000000u, &b, &neg));
  CHECK(!r500_inline_constant(fb(512.0f), &b, &neg) && !r500_inline_constant(fb(ldexpf(1.0f, -8)), &b, &neg));
  CHECK(!r500_inline_constant(fb(1.0625f), &b, &neg) && !r500_inline_constant(fb(0.1f), &b, &neg));
  CHECK(!r500_inline_constant(0x7F800000u, &b, &neg) && !r500_inline_constant(0x7FC00000u, &b, &neg));
  // Every encodable value decodes back to itself.
  for (uint32_t v = 0; v < 128; ++v) {
    const float value = ldexpf(1.0f + (v & 7) / 8.0f, static_cast<int>(v >> 3) - 7);
    CHECK(r500_inline_constant(fb(value), &b, &neg) && b == v && !neg);
  }
}

R5Instruction mov(uint8_t dest, R5Source src, bool output) {
  R5Instruction i;
  i.type = output ? R5Type::Output : R5Type::Alu;
  i.alu.rgb_src[0] = src, i.alu.alpha_src[0] = src;
  i.alu.rgb_arg[0].source = 0;
  for (R5Swizzle& s : i.alu.rgb_arg[1].swizzle) s = R5Swizzle::One;
  for (R5Swizzle& s : i.alu.rgb_arg[2].swizzle) s = R5Swizzle::Zero;
  i.alu.alpha_arg[0].swizzle = R5Swizzle::A, i.alu.alpha_arg[1].swizzle = R5Swizzle::One, i.alu.alpha_arg[2].swizzle = R5Swizzle::Zero;
  i.alu.rgb_dest = dest, i.alu.alpha_dest = dest;
  if (output) {
    i.common.rgb_output = 7, i.common.alpha_output = true;
  } else {
    i.common.rgb_write = 7, i.common.alpha_write = true;
  }
  return i;
}

void test_words() {
  uint32_t w[6];
  // ALU: every field at a distinct value.
  R5Instruction i;
  i.type = R5Type::Output;
  i.common.tex_wait = true, i.common.rgb_predicate = 5, i.common.rgb_predicate_invert = true, i.common.write_inactive = true;
  i.common.nop = true, i.common.alu_wait = true, i.common.rgb_write = 3, i.common.alpha_write = true, i.common.rgb_output = 4;
  i.common.alpha_output = true, i.common.rgb_clamp = true, i.common.alpha_clamp = true, i.common.alu_result_alpha = true;
  i.common.alpha_predicate_invert = true, i.common.alu_result_op = R5AluResultOp::NotEqual, i.common.alpha_predicate = 2;
  i.common.status_write = 9;
  i.alu.rgb_src[0] = r5_temp(127), i.alu.rgb_src[1] = r5_const(255), i.alu.rgb_src[2] = r5_inline(0x38);
  i.alu.rgb_src[1].relative = true;
  i.alu.alpha_src[0] = r5_const(3), i.alu.alpha_src[2] = r5_temp(4);
  i.alu.rgb_presub = UsPresub::Src1MinusSrc0, i.alu.alpha_presub = UsPresub::OneMinusSrc0;
  i.alu.rgb_arg[0] = R5RgbArg{2, {R5Swizzle::A, R5Swizzle::Half, R5Swizzle::One}, UsArgMod::Negate};
  i.alu.rgb_arg[1] = R5RgbArg{3, {R5Swizzle::B, R5Swizzle::G, R5Swizzle::R}, UsArgMod::NegativeAbsolute};
  i.alu.rgb_arg[2] = R5RgbArg{1, {R5Swizzle::Zero, R5Swizzle::R, R5Swizzle::A}, UsArgMod::Absolute};
  i.alu.alpha_arg[0] = R5AlphaArg{0, R5Swizzle::B, UsArgMod::Absolute};
  i.alu.alpha_arg[1] = R5AlphaArg{3, R5Swizzle::One, UsArgMod::Negate};
  i.alu.alpha_arg[2] = R5AlphaArg{2, R5Swizzle::Half, UsArgMod::NegativeAbsolute};
  i.alu.rgb_op = R5RgbOp::Max, i.alu.alpha_op = R5AlphaOp::Cos;
  i.alu.rgb_dest = 100, i.alu.rgb_dest_relative = true, i.alu.alpha_dest = 77;
  i.alu.rgb_omod = UsOmod::Disable, i.alu.alpha_omod = UsOmod::Div4;
  i.alu.rgb_target = 2, i.alu.alpha_target = 3, i.alu.alpha_depth = true, i.alu.write_alu_result = true;
  CHECK(encode_r5_instruction(i, w) == FragmentStatus::Ok);
  CHECK(w[0] == (1u | 1u << 2 | 5u << 3 | 1u << 6 | 1u << 7 | 1u << 9 | 1u << 10 | 3u << 11 | 1u << 14 | 4u << 15 | 1u << 18 |
                 1u << 19 | 1u << 20 | 1u << 21 | 1u << 22 | 3u << 23 | 2u << 25 | 9u << 28));
  CHECK(w[1] == (127u | (255u | 1u << 8 | 1u << 9) << 10 | (0x80u | 0x38u) << 20 | 1u << 30));
  CHECK(w[2] == ((3u | 1u << 8) | 0x80u << 10 | 4u << 20 | 3u << 30));
  CHECK(w[3] == ((2u | 3u << 2 | 5u << 5 | 6u << 8 | 1u << 11) | (3u | 2u << 2 | 1u << 5 | 0u << 8 | 3u << 11) << 13 | 7u << 26 |
                 2u << 29 | 1u << 31));
  CHECK(w[4] == (13u | 77u << 4 | (0u | 2u << 2 | 2u << 5) << 12 | (3u | 6u << 2 | 1u << 5) << 19 | 5u << 26 | 3u << 29 | 1u << 31));
  CHECK(w[5] == (5u | 100u << 4 | 1u << 11 | (1u | 4u << 2 | 0u << 5 | 3u << 8 | 2u << 11) << 12 | (2u | 5u << 2 | 3u << 5) << 25));

  // Texture.
  R5Instruction t;
  t.type = R5Type::Texture;
  t.common.rgb_write = 5, t.common.alpha_write = true, t.common.tex_wait = true;
  t.tex.unit = 13, t.tex.op = R5TexOp::Derivatives, t.tex.acquire_semaphore = true, t.tex.ignore_uncovered = true;
  t.tex.unnormalized = true, t.tex.source = 120, t.tex.source_relative = true;
  const uint8_t sw[4] = {3, 2, 1, 0}, dsw[4] = {1, 1, 2, 3};
  for (int k = 0; k < 4; ++k) t.tex.source_swizzle[k] = sw[k], t.tex.dest_swizzle[k] = dsw[k], t.tex.dx_swizzle[k] = sw[k];
  t.tex.dest = 66, t.tex.dest_relative = true, t.tex.dx = 5, t.tex.dy = 6;
  CHECK(encode_r5_instruction(t, w) == FragmentStatus::Ok);
  CHECK(w[0] == (3u | 1u << 2 | 5u << 11 | 1u << 14));
  CHECK(w[1] == (13u << 16 | 6u << 22 | 1u << 25 | 1u << 26 | 1u << 27));
  CHECK(w[2] == (120u | 1u << 7 | 0x1Bu << 8 | 66u << 16 | 1u << 23 | 0xE5u << 24));
  CHECK(w[3] == (5u | 0x1Bu << 8 | 6u << 16 | 0xE4u << 24) && w[4] == 0 && w[5] == 0);

  // Flow control words.
  R5FlowWords f;
  f.op = 5, f.else_jump = true, f.jump_any = true, f.address_stack = 2, f.jump_function = 0xA5, f.pop_count = 31, f.counter_stay = 1;
  f.counter_jump = 2, f.ignore_uncovered = true, f.bool_const = 0xCC, f.int_const = 17, f.jump_address = 511, f.global_jump = true;
  CHECK(encode_r5_flow(R5Common{}, f, w) == FragmentStatus::Ok);
  CHECK(w[0] == (2u | 1u << 10) && w[1] == 0 && w[4] == 0 && w[5] == 0);
  CHECK(w[2] == (5u | 1u << 4 | 1u << 5 | 2u << 6 | 0xA5u << 8 | 31u << 16 | 1u << 24 | 2u << 26 | 1u << 28));
  CHECK(w[3] == (0xCCu | 17u << 8 | 511u << 16 | 1u << 31));
  R5FlowWords bad = f;
  bad.jump_address = 512;
  CHECK(encode_r5_flow(R5Common{}, bad, w) == FragmentStatus::BadInstruction);
  bad = f, bad.pop_count = 32;
  CHECK(encode_r5_flow(R5Common{}, bad, w) == FragmentStatus::BadInstruction);
  bad = f, bad.counter_jump = 3;
  CHECK(encode_r5_flow(R5Common{}, bad, w) == FragmentStatus::BadInstruction);
  bad = f, bad.int_const = 32;
  CHECK(encode_r5_flow(R5Common{}, bad, w) == FragmentStatus::BadInstruction);
  bad = f, bad.address_stack = 3;
  CHECK(encode_r5_flow(R5Common{}, bad, w) == FragmentStatus::BadInstruction);
}

void test_rejections() {
  uint32_t w[6];
  const R5Instruction base = mov(1, r5_temp(2), false);
  CHECK(encode_r5_instruction(base, w) == FragmentStatus::Ok);
  auto bad = [&](R5Instruction i) { return encode_r5_instruction(i, w) == FragmentStatus::BadInstruction; };
  R5Instruction i = base;
  i.alu.rgb_op = static_cast<R5RgbOp>(6);
  CHECK(bad(i));
  i = base, i.alu.rgb_op = static_cast<R5RgbOp>(13);
  CHECK(bad(i));
  i = base, i.alu.alpha_op = static_cast<R5AlphaOp>(4);
  CHECK(bad(i));
  i = base, i.alu.rgb_dest = 128;
  CHECK(bad(i));
  i = base, i.alu.rgb_src[0] = r5_temp(128);
  CHECK(bad(i));
  i = base, i.alu.rgb_src[0] = r5_inline(0x80);
  CHECK(bad(i));
  i = base, i.alu.rgb_src[0] = r5_inline(0x38), i.alu.rgb_src[0].relative = true;
  CHECK(bad(i));
  // An inline constant cannot take the absolute-value modifiers; negate is fine.
  i = base, i.alu.rgb_src[0] = r5_inline(0x38), i.alu.rgb_arg[0].mod = UsArgMod::Absolute;
  CHECK(bad(i));
  i.alu.rgb_arg[0].mod = UsArgMod::Negate;
  CHECK(!bad(i));
  i = base, i.alu.alpha_src[0] = r5_inline(0x38), i.alu.alpha_arg[0].mod = UsArgMod::NegativeAbsolute;
  CHECK(bad(i));
  i = base, i.alu.rgb_arg[0].swizzle[1] = static_cast<R5Swizzle>(7);
  CHECK(bad(i));
  i = base, i.alu.alpha_arg[2].source = 4;
  CHECK(bad(i));
  // "Disable" only with MIN, MAX, CMP, CND.
  i = base, i.alu.rgb_omod = UsOmod::Disable;
  CHECK(bad(i));
  i.alu.rgb_op = R5RgbOp::Cmp;
  CHECK(!bad(i));
  i = base, i.alu.alpha_omod = UsOmod::Disable;
  CHECK(bad(i));
  i.alu.alpha_op = R5AlphaOp::Min;
  CHECK(!bad(i));
  i = base, i.alu.alpha_op = R5AlphaOp::Dp;
  CHECK(bad(i));
  i.alu.rgb_op = R5RgbOp::Dp4;
  CHECK(!bad(i));
  i = base, i.common.rgb_predicate = 6;
  CHECK(bad(i));
  i = base, i.common.rgb_write = 8;
  CHECK(bad(i));
  i = base, i.alu.rgb_target = 4;
  CHECK(bad(i));
  R5Instruction t;
  t.type = R5Type::Texture;
  t.tex.unit = 16;
  CHECK(bad(t));
  t.tex.unit = 0, t.tex.op = static_cast<R5TexOp>(7);
  CHECK(bad(t));
  t.tex.op = R5TexOp::Sample, t.tex.dest_swizzle[2] = 4;
  CHECK(bad(t));
  t.tex.dest_swizzle[2] = 2, t.tex.dx = 128;
  CHECK(bad(t));
}

R5Instruction flow(R5Flow f) {
  R5Instruction i;
  i.type = R5Type::FlowControl;
  i.flow = f;
  return i;
}
R5Instruction condition(uint8_t temp) {
  // ALU result = temp.r != 0 (written to no register).
  R5Instruction i = mov(0, r5_temp(temp), false);
  i.common.rgb_write = 0, i.common.alpha_write = false;
  i.alu.write_alu_result = true, i.common.alu_result_op = R5AluResultOp::NotEqual;
  return i;
}
R5Instruction sample(uint8_t unit, uint8_t src, uint8_t dst) {
  R5Instruction t;
  t.type = R5Type::Texture;
  t.common.rgb_write = 7, t.common.alpha_write = true;
  t.tex.unit = unit, t.tex.source = src, t.tex.dest = dst, t.tex.acquire_semaphore = false;
  return t;
}

void test_program_rules() {
  DmaArena arena;
  R5Program p(arena);
  R5ProgramDesc d;
  // Not an R500 chip.
  R5Instruction single[1] = {mov(0, r5_temp(0), true)};
  d.instructions = ArrayView<const R5Instruction>(single, 1);
  CHECK(build_r5_program(chip(kR420), d, &p) == FragmentStatus::BadProgram);
  CHECK(build_r5_program(chip(kRv515), d, &p) == FragmentStatus::Ok);
  CHECK(p.instruction_count == 1 && p.code_addr == 0 && p.code_range == 0 && p.pixsize == 1 && p.fc_ctrl == 0 && p.config == 0);
  CHECK((p.code[0] & (1u << 2)) != 0);   // the last instruction waits
  d.legacy_zero_rule = true;
  CHECK(build_r5_program(chip(kRv515), d, &p) == FragmentStatus::Ok && p.config == 2);
  d.legacy_zero_rule = false;

  // A program not ending in an output instruction gets one with no write masks.
  R5Instruction two[2] = {sample(1, 0, 5), mov(9, r5_temp(5), false)};
  d.instructions = ArrayView<const R5Instruction>(two, 2);
  CHECK(build_r5_program(chip(kR520), d, &p) == FragmentStatus::Ok);
  CHECK(p.instruction_count == 3 && p.code_addr == (2u << 16) && p.code_range == (2u << 16) && p.pixsize == 9);
  CHECK((p.code[12] & 3) == 1 && (p.code[12] & 0x7F800) == 0 && (p.code[12] & (1u << 2)) != 0);
  CHECK(p.code[13] == (0x80u | 0x80u << 10 | 0x80u << 20));
  // Semaphores: the texture acquires, the MOV that reads r5 waits.
  CHECK((p.code[1] & (1u << 25)) != 0 && (p.code[6] & (1u << 2)) != 0 && (p.code[0] & (1u << 2)) == 0);
  // Without automatic semaphores the caller's bits stay (and the last instruction still waits).
  d.auto_semaphores = false;
  CHECK(build_r5_program(chip(kR520), d, &p) == FragmentStatus::Ok);
  CHECK((p.code[1] & (1u << 25)) == 0 && (p.code[6] & (1u << 2)) == 0 && (p.code[12] & (1u << 2)) != 0);
  d.auto_semaphores = true;

  // Derivative: the instruction before gets the no-op bit, unless it is a texture instruction.
  R5Instruction deriv = mov(3, r5_temp(1), false);
  deriv.alu.rgb_op = R5RgbOp::Mdh;
  R5Instruction three[3] = {mov(1, r5_temp(0), false), deriv, mov(0, r5_temp(3), true)};
  d.instructions = ArrayView<const R5Instruction>(three, 3);
  CHECK(build_r5_program(chip(kRv530), d, &p) == FragmentStatus::Ok);
  CHECK((p.code[0] & (1u << 9)) != 0 && (p.code[6] & (1u << 9)) == 0);
  R5Instruction after_tex[3] = {sample(0, 0, 1), deriv, mov(0, r5_temp(3), true)};
  after_tex[1].alu.rgb_op = R5RgbOp::Mad, after_tex[1].alu.alpha_op = R5AlphaOp::Mdv;
  d.instructions = ArrayView<const R5Instruction>(after_tex, 3);
  CHECK(build_r5_program(chip(kRv530), d, &p) == FragmentStatus::Ok && (p.code[0] & (1u << 9)) == 0);

  // Too many instructions: 512 fit, 513 do not, and 512 without a closing output need a 513th.
  std::vector<R5Instruction> many(512, mov(0, r5_temp(0), true));
  d.instructions = ArrayView<const R5Instruction>(many.data(), 512);
  CHECK(build_r5_program(chip(kR520), d, &p) == FragmentStatus::Ok && p.code_addr == (511u << 16));
  many[511] = mov(0, r5_temp(0), false);
  CHECK(build_r5_program(chip(kR520), d, &p) == FragmentStatus::BadProgram);
  many.push_back(mov(0, r5_temp(0), true));
  d.instructions = ArrayView<const R5Instruction>(many.data(), 513);
  CHECK(build_r5_program(chip(kR520), d, &p) == FragmentStatus::BadProgram);
  d.instructions = ArrayView<const R5Instruction>();
  CHECK(build_r5_program(chip(kR520), d, &p) == FragmentStatus::BadProgram);
}

void test_flow_constructs() {
  DmaArena arena;
  R5Program p(arena);
  R5ProgramDesc d;
  // 0 cond, 1 IF, 2 mov, 3 ELSE, 4 mov, 5 ENDIF, 6 out
  std::vector<R5Instruction> code = {condition(1), flow(R5Flow::If), mov(2, r5_const(0), false), flow(R5Flow::Else),
                                     mov(2, r5_const(1), false), flow(R5Flow::EndIf), mov(0, r5_temp(2), true)};
  d.instructions = ArrayView<const R5Instruction>(code.data(), code.size());
  CHECK(build_r5_program(chip(kRv515), d, &p) == FragmentStatus::Ok);
  CHECK(p.fc_ctrl == 0 && !p.uses_loops && p.branch_depth == 1);
  auto w2 = [&](uint32_t i) { return p.code[i * 6 + 2]; };
  auto w3 = [&](uint32_t i) { return p.code[i * 6 + 3]; };
  CHECK(p.code[6] == (2u | 1u << 10));
  CHECK(w2(1) == (0u | 0x0Fu << 8 | 2u << 24 | 2u << 26 | 1u << 28) && w3(1) == (4u << 16));
  CHECK(w2(3) == (0u | 1u << 4 | 1u << 16 | 1u << 26) && w3(3) == (6u << 16));
  CHECK(w2(5) == (0u | 1u << 5 | 1u << 16 | 1u << 24) && w3(5) == (6u << 16));
  // IF without ELSE: jump past ENDIF, nothing when jumping.
  std::vector<R5Instruction> no_else = {condition(1), flow(R5Flow::If), mov(2, r5_const(0), false), flow(R5Flow::EndIf),
                                        mov(0, r5_temp(2), true)};
  d.instructions = ArrayView<const R5Instruction>(no_else.data(), no_else.size());
  CHECK(build_r5_program(chip(kRv515), d, &p) == FragmentStatus::Ok);
  CHECK(w2(1) == (0u | 0x0Fu << 8 | 2u << 24 | 1u << 28) && w3(1) == (4u << 16));

  // 0 LOOP, 1 cond, 2 IF, 3 BREAK, 4 ENDIF, 5 cond, 6 IF, 7 CONTINUE, 8 ENDIF, 9 mov, 10 END LOOP, 11 out
  std::vector<R5Instruction> loop = {flow(R5Flow::Loop), condition(1), flow(R5Flow::If), flow(R5Flow::Break), flow(R5Flow::EndIf),
                                     condition(2), flow(R5Flow::If), flow(R5Flow::Continue), flow(R5Flow::EndIf),
                                     mov(3, r5_temp(3), false), flow(R5Flow::EndLoop), mov(0, r5_temp(3), true)};
  d.instructions = ArrayView<const R5Instruction>(loop.data(), loop.size());
  CHECK(build_r5_program(chip(kR520), d, &p) == FragmentStatus::Ok);
  CHECK(p.fc_ctrl == (1u << 31) && p.uses_loops);
  CHECK(w2(0) == (1u | 0x00u << 8 | 1u << 28) && w3(0) == (10u << 16));
  CHECK(w2(3) == (5u | 0xFFu << 8 | 1u << 16 | 1u << 26 | 1u << 28) && w3(3) == (11u << 16));
  CHECK(w2(7) == (7u | 0xFFu << 8 | 1u << 16 | 1u << 26 | 1u << 28) && w3(7) == (10u << 16));
  CHECK(w2(10) == (2u | 0xFFu << 8 | 1u << 5 | 1u << 28) && w3(10) == (1u << 16));
  // A BREAK straight in the loop body pops nothing.
  std::vector<R5Instruction> direct = {flow(R5Flow::Loop), flow(R5Flow::Break), flow(R5Flow::EndLoop), mov(0, r5_temp(0), true)};
  d.instructions = ArrayView<const R5Instruction>(direct.data(), direct.size());
  CHECK(build_r5_program(chip(kR520), d, &p) == FragmentStatus::Ok && ((w2(1) >> 16) & 31) == 0 && w3(1) == (3u << 16));

  // Nesting of 4 IFs needs full mode; 3 does not.
  auto nest = [&](uint32_t n) {
    std::vector<R5Instruction> c;
    for (uint32_t k = 0; k < n; ++k) c.push_back(condition(1)), c.push_back(flow(R5Flow::If));
    for (uint32_t k = 0; k < n; ++k) c.push_back(flow(R5Flow::EndIf));
    c.push_back(mov(0, r5_temp(0), true));
    return c;
  };
  std::vector<R5Instruction> n3 = nest(3), n4 = nest(4), n32 = nest(32), n33 = nest(33);
  d.instructions = ArrayView<const R5Instruction>(n3.data(), n3.size());
  CHECK(build_r5_program(chip(kR520), d, &p) == FragmentStatus::Ok && p.fc_ctrl == 0 && p.branch_depth == 3);
  d.instructions = ArrayView<const R5Instruction>(n4.data(), n4.size());
  CHECK(build_r5_program(chip(kR520), d, &p) == FragmentStatus::Ok && p.fc_ctrl == (1u << 31));
  d.instructions = ArrayView<const R5Instruction>(n32.data(), n32.size());
  CHECK(build_r5_program(chip(kR520), d, &p) == FragmentStatus::Ok);
  d.instructions = ArrayView<const R5Instruction>(n33.data(), n33.size());
  CHECK(build_r5_program(chip(kR520), d, &p) == FragmentStatus::BadProgram);

  // Malformed structures.
  auto refused = [&](std::vector<R5Instruction> c) {
    d.instructions = ArrayView<const R5Instruction>(c.data(), c.size());
    return build_r5_program(chip(kR520), d, &p) == FragmentStatus::BadProgram;
  };
  CHECK(refused({flow(R5Flow::If), flow(R5Flow::EndIf), mov(0, r5_temp(0), true)}));                       // no condition
  CHECK(refused({mov(1, r5_temp(0), false), flow(R5Flow::If), flow(R5Flow::EndIf), mov(0, r5_temp(0), true)}));   // no ALU result
  CHECK(refused({condition(1), flow(R5Flow::If), mov(0, r5_temp(0), true)}));                              // unclosed
  CHECK(refused({flow(R5Flow::EndIf), mov(0, r5_temp(0), true)}));
  CHECK(refused({flow(R5Flow::Else), mov(0, r5_temp(0), true)}));
  CHECK(refused({condition(1), flow(R5Flow::If), flow(R5Flow::Else), flow(R5Flow::Else), flow(R5Flow::EndIf),
                 mov(0, r5_temp(0), true)}));
  CHECK(refused({flow(R5Flow::Break), mov(0, r5_temp(0), true)}));
  CHECK(refused({flow(R5Flow::Loop), condition(1), flow(R5Flow::If), flow(R5Flow::EndLoop), flow(R5Flow::EndIf),
                 mov(0, r5_temp(0), true)}));
  CHECK(refused({flow(R5Flow::Loop), flow(R5Flow::EndIf), mov(0, r5_temp(0), true)}));
  R5Instruction weird = flow(R5Flow::If);
  weird.flow = static_cast<R5Flow>(9);
  std::vector<R5Instruction> w = {weird, mov(0, r5_temp(0), true)};
  d.instructions = ArrayView<const R5Instruction>(w.data(), w.size());
  CHECK(build_r5_program(chip(kR520), d, &p) == FragmentStatus::BadInstruction);
}

void test_upload() {
  DmaArena arena;
  R5Program p(arena);
  R5ProgramDesc d;
  std::vector<R5Instruction> code = {flow(R5Flow::Loop), flow(R5Flow::Break), flow(R5Flow::EndLoop), mov(0, r5_temp(4), true)};
  code[3].alu.alpha_depth = true;
  d.instructions = ArrayView<const R5Instruction>(code.data(), code.size());
  CHECK(build_r5_program(chip(kRv515), d, &p) == FragmentStatus::Ok);
  CHECK(p.writes_depth && p.fg_depth_src == 1 && p.w_fmt == 1 && p.pixsize == 4);
  Out o;
  append_r5_program(o.writer, p);
  CHECK(o.writer.ok());
  const R300Stream s = R300Stream::parse(o.words());
  CHECK(s.ok);
  std::vector<uint32_t> regs;
  for (const R300StreamItem& i : s.items)
    if (regs.empty() || i.reg != 0x4254 || regs.back() != 0x4254) regs.push_back(i.reg);
  CHECK((regs == std::vector<uint32_t>{0x4600, 0x4604, 0x4624, 0x4C00, 0x4634, 0x4638, 0x4630, 0x4250, 0x4254, 0x46B4, 0x4BD8}));
  CHECK(s.items[3].value == 255 && s.items[7].value == 0 && s.items.size() == 8 + 24 + 2);
  // Without loops, no integer constant.
  std::vector<R5Instruction> plain = {mov(0, r5_temp(1), true)};
  d.instructions = ArrayView<const R5Instruction>(plain.data(), 1);
  CHECK(build_r5_program(chip(kRv515), d, &p) == FragmentStatus::Ok);
  Out q;
  append_r5_program(q.writer, p);
  const R300Stream qs = R300Stream::parse(q.words());
  CHECK(qs.ok && qs.items[3].reg == 0x4634);
  R5Program empty(arena);
  Out e;
  append_r5_program(e.writer, empty);
  CHECK(!e.writer.ok());

  // Constants: one index write (bit 16, optional clamp bit 17), then the floats.
  const uint32_t v[8] = {fb(1), fb(2), fb(3), fb(4), fb(5), fb(6), fb(7), fb(8)};
  Out c;
  CHECK(append_r5_constants(c.writer, 254, ArrayView<const uint32_t>(v, 8), true) == FragmentStatus::Ok);
  const R300Stream cs = R300Stream::parse(c.words());
  CHECK(cs.ok && cs.items.size() == 9 && cs.items[0].reg == 0x4250 && cs.items[0].value == (254u | 1u << 16 | 1u << 17));
  CHECK(cs.items[1].reg == 0x4254 && cs.items[1].value == fb(1) && cs.items[8].value == fb(8));
  CHECK(append_r5_constants(c.writer, 255, ArrayView<const uint32_t>(v, 8)) == FragmentStatus::BadConstants);
  CHECK(append_r5_constants(c.writer, 256, ArrayView<const uint32_t>(v, 4)) == FragmentStatus::BadConstants);
  CHECK(append_r5_constants(c.writer, 0, ArrayView<const uint32_t>(v, 6)) == FragmentStatus::BadConstants);
}

bool near(float a, float b) { return fabsf(a - b) < 1e-4f; }

void test_model_runs(uint16_t id) {
  DmaArena arena;
  const AmdR300Chip c = chip(id);
  R5Program p(arena);
  const auto sampler = [](uint32_t unit, const R300UsVec& coord, uint32_t) {
    R300UsVec r;
    r.v[0] = coord.v[0], r.v[1] = coord.v[1], r.v[2] = static_cast<float>(unit) * 0.25f, r.v[3] = 0.75f;
    return r;
  };
  auto run = [&](std::vector<R5Instruction> code, std::vector<R300UsVec> in, const std::vector<uint32_t>& constants) {
    R5ProgramDesc d;
    d.instructions = ArrayView<const R5Instruction>(code.data(), code.size());
    CHECK(build_r5_program(c, d, &p) == FragmentStatus::Ok);
    Out o;
    append_r5_program(o.writer, p);
    if (!constants.empty())
      CHECK(append_r5_constants(o.writer, 0, ArrayView<const uint32_t>(constants.data(), constants.size())) == FragmentStatus::Ok);
    CHECK(o.writer.ok());
    R500UsModel model;
    model.apply(R300Stream::parse(o.words()));
    R500UsModel::Result r = model.run(in, sampler);
    if (!model.ok) printf("  model: %s\n", model.why);
    CHECK(model.ok);
    return r;
  };
  std::vector<R300UsVec> in(4);
  in[0].v[0] = 0.25f, in[0].v[1] = 0.5f, in[0].v[2] = 0.75f, in[0].v[3] = 1.0f;
  in[1].v[0] = 0.5f, in[1].v[1] = 0.125f, in[1].v[2] = 0.0f, in[1].v[3] = 1.0f;

  // Pass-through: the trivial program of the triangle test.
  R500UsModel::Result r = run({mov(0, r5_temp(0), true)}, in, {});
  for (int k = 0; k < 4; ++k) CHECK(near(r.color[0].v[k], in[0].v[k]));

  // Texture x colour + inline 0.5: the semaphore wait lands on the MAD (the model fails a read before it).
  R5Instruction mad;
  mad.type = R5Type::Output;
  mad.alu.rgb_src[0] = r5_temp(2), mad.alu.rgb_src[1] = r5_temp(0), mad.alu.rgb_src[2] = r5_inline(0x30);
  mad.alu.alpha_src[0] = r5_temp(2), mad.alu.alpha_src[1] = r5_temp(0), mad.alu.alpha_src[2] = r5_inline(0x30);
  mad.alu.rgb_arg[0].source = 0, mad.alu.rgb_arg[1].source = 1, mad.alu.rgb_arg[2].source = 2;
  mad.alu.alpha_arg[0].source = 0, mad.alu.alpha_arg[1].source = 1, mad.alu.alpha_arg[2].source = 2;
  mad.alu.rgb_arg[2].mod = UsArgMod::Negate;   // - 0.5
  mad.common.rgb_output = 7, mad.common.alpha_output = true;
  r = run({sample(2, 1, 2), mad}, in, {});
  CHECK(near(r.color[0].v[0], 0.5f * 0.25f - 0.5f) && near(r.color[0].v[1], 0.125f * 0.5f - 0.5f));
  CHECK(near(r.color[0].v[2], 0.5f * 0.75f - 0.5f) && near(r.color[0].v[3], 0.75f + 0.5f));

  // IF / ELSE on r1.z != 0 (false: the ELSE side writes const 1).
  std::vector<R5Instruction> branch = {condition(1), flow(R5Flow::If), mov(2, r5_const(0), false), flow(R5Flow::Else),
                                       mov(2, r5_const(1), false), flow(R5Flow::EndIf), mov(0, r5_temp(2), true)};
  branch[0].alu.rgb_arg[0].swizzle[0] = R5Swizzle::B;   // the ALU result looks at red of the result: r1.z
  const std::vector<uint32_t> k = {fb(1), fb(1), fb(1), fb(1), fb(0.25f), fb(0.25f), fb(0.25f), fb(0.25f)};
  r = run(branch, in, k);
  CHECK(near(r.color[0].v[0], 0.25f));
  in[1].v[2] = 3.0f;
  r = run(branch, in, k);
  CHECK(near(r.color[0].v[0], 1.0f));

  // LOOP: r3 += 1 until r3 >= 5 (BREAK inside an IF), so the result is 5.
  R5Instruction inc;
  inc.type = R5Type::Alu;
  inc.alu.rgb_src[0] = r5_temp(3), inc.alu.alpha_src[0] = r5_temp(3), inc.alu.rgb_src[1] = r5_inline(0x38);
  inc.alu.alpha_src[1] = r5_inline(0x38);
  inc.alu.rgb_arg[0].source = 0;
  for (R5Swizzle& s : inc.alu.rgb_arg[1].swizzle) s = R5Swizzle::One;
  inc.alu.rgb_arg[2].source = 1;
  inc.alu.alpha_arg[0].source = 0, inc.alu.alpha_arg[1].swizzle = R5Swizzle::One, inc.alu.alpha_arg[2].source = 1;
  inc.alu.rgb_dest = 3, inc.alu.alpha_dest = 3, inc.common.rgb_write = 7, inc.common.alpha_write = true;
  R5Instruction test = condition(3);   // ALU result: r3.r - 5 >= 0
  test.alu.rgb_src[1] = r5_inline(0x4A);   // 5.0 = 1.25 x 2^2: e = 9, m = 2
  test.alu.rgb_arg[2].source = 1, test.alu.rgb_arg[2].mod = UsArgMod::Negate;
  for (R5Swizzle& s : test.alu.rgb_arg[2].swizzle) s = R5Swizzle::R;
  // "IF" jumps when the ALU result is false: result true (r3 - 5 >= 0) runs the BREAK.
  test.common.alu_result_op = R5AluResultOp::GreaterEqual;
  std::vector<R5Instruction> loop = {flow(R5Flow::Loop), inc, test, flow(R5Flow::If), flow(R5Flow::Break), flow(R5Flow::EndIf),
                                     flow(R5Flow::EndLoop), mov(0, r5_temp(3), true)};
  in[3] = R300UsVec{};
  r = run(loop, in, {});
  CHECK(near(r.color[0].v[0], 5.0f) && near(r.color[0].v[3], 5.0f));
}

}  // namespace

int main() {
  test_inline();
  test_words();
  test_rejections();
  test_program_rules();
  test_flow_constructs();
  test_upload();
  test_model_runs(kRv515);
  test_model_runs(kR520);
  test_model_runs(kRv530);
  if (g_failed) {
    printf("AmdR300FragmentR500Test: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdR300FragmentR500Test: all passed\n");
  return 0;
}
