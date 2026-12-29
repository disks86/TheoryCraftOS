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

// The PVS vertex program encoder (AMD/R300/AmdR300Pvs) against docs/Hardware/AMD/R300.md 11.8: instruction words worked out by hand
// from the field tables, the encoding rules (move, fillers, the read-port limits, the macro multiply-add, mux and power operand
// order), decoding, VAP_CNTL, the code control words and padding, loops in both register forms with their nesting limits, the upload
// sequence, constants and clip planes, every rejection, and whole programs uploaded into the PVS model (tests/FakeAmdR300Pvs.hpp) and
// run on the three vertices of a triangle.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdR300Pvs.hpp"
#include "FakeAmdR300Stream.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Pvs.hpp"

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
constexpr uint16_t kR300 = 0x4144, kRv350 = 0x4150, kR420 = 0x4A48, kRs480 = 0x5954, kRs690 = 0x791E, kRv515 = 0x7140;
constexpr uint16_t kR520 = 0x7100;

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

constexpr uint32_t kZeroSwizzle = 4u << 13 | 4u << 16 | 4u << 19 | 4u << 22;
constexpr uint32_t kXyzw = 0u << 13 | 1u << 16 | 2u << 19 | 3u << 22;

void test_instruction_words() {
  uint32_t w[4];
  // MOV out[0], in[0]: "add" with the filler sources forced to zero.
  CHECK(encode_pvs_instruction(pvs_move(pvs_dest(PvsDestType::Output, 0), pvs_input(0)), w) == PvsStatus::Ok);
  CHECK(w[0] == (3u | 2u << 8 | 0xFu << 20));
  CHECK(w[1] == (1u | kXyzw));
  CHECK(w[2] == (1u | kZeroSwizzle) && w[3] == (1u | kZeroSwizzle));

  // MUL temp[5].xz, -|const[7].yyzw|, temp[31] with saturate, address select 2.
  PvsSource c = pvs_swizzled(pvs_constant(7), PvsSwizzle::Y, PvsSwizzle::Y, PvsSwizzle::Z, PvsSwizzle::W);
  c.negate = 0xF, c.absolute = true, c.address_select = 2;
  PvsSource srcs[2] = {c, pvs_temp(31)};
  PvsInstruction mul = pvs_vector(PvsVectorOp::Mul, pvs_dest(PvsDestType::Temporary, 5, 0x5), ArrayView<const PvsSource>(srcs, 2));
  mul.saturate = true;
  CHECK(encode_pvs_instruction(mul, w) == PvsStatus::Ok);
  CHECK(w[0] == (2u | 5u << 13 | 0x5u << 20 | 1u << 24));
  CHECK(w[1] == (2u | 1u << 3 | 7u << 5 | (1u << 13 | 1u << 16 | 2u << 19 | 3u << 22) | 0xFu << 25 | 2u << 29));
  CHECK(w[2] == (0u | 31u << 5 | kXyzw));
  CHECK(w[3] == (2u | 7u << 5 | kZeroSwizzle));   // filler: the first source's register, not the second's

  // RCP (IEEE) on the math table, saturate is bit 25, predicated with sense; output with X replicated.
  PvsInstruction rcp = pvs_math(PvsMathOp::RcpIeee, pvs_dest(PvsDestType::OutputReplicateX, 3, 0x8),
                                pvs_scalar(pvs_temp(1), PvsSwizzle::W));
  rcp.saturate = true, rcp.predicated = true, rcp.predicate_sense = true;
  CHECK(encode_pvs_instruction(rcp, w) == PvsStatus::Ok);
  CHECK(w[0] == (19u | 1u << 6 | 3u << 8 | 3u << 13 | 0x8u << 20 | 1u << 25 | 1u << 26 | 1u << 27));
  CHECK(w[1] == (0u | 1u << 5 | 3u << 13 | 3u << 16 | 3u << 19 | 3u << 22));

  // Destination address mode and select: bit 1 of the mode in bit 12, bit 0 in bit 31; A0 destination.
  PvsDest a0 = pvs_dest(PvsDestType::Address, 0, 0x1);
  a0.address_mode = 3, a0.address_select = 1;
  PvsSource arl[1] = {pvs_temp(2)};
  CHECK(encode_pvs_instruction(pvs_vector(PvsVectorOp::FltToFix, a0, ArrayView<const PvsSource>(arl, 1)), w) == PvsStatus::Ok);
  CHECK(w[0] == (13u | 1u << 8 | 1u << 12 | 0x1u << 20 | 1u << 29 | 1u << 31));

  // Relative constant addressing.
  PvsSource rel = pvs_constant(10);
  rel.relative = true;
  CHECK(encode_pvs_instruction(pvs_move(pvs_dest(PvsDestType::Temporary, 0), rel), w) == PvsStatus::Ok);
  CHECK(w[1] == (2u | 1u << 4 | 10u << 5 | kXyzw));

  // The padding no-op is all zero.
  CHECK(encode_pvs_instruction(pvs_nop(), w) == PvsStatus::Ok);
  CHECK(w[0] == 0 && w[1] == 0 && w[2] == 0 && w[3] == 0);
}

void test_encoding_rules() {
  uint32_t w[4];
  // Multiply-add: three different temporaries take the macro form; with an input or a repeated temporary the vector form.
  PvsInstruction mad = pvs_mad(pvs_dest(PvsDestType::Temporary, 0), pvs_temp(1), pvs_temp(2), pvs_temp(3));
  CHECK(mad.kind == PvsKind::Macro && mad.opcode == 0);
  CHECK(encode_pvs_instruction(mad, w) == PvsStatus::Ok && w[0] == (0u | 1u << 7 | 0xFu << 20));
  mad = pvs_mad(pvs_dest(PvsDestType::Temporary, 0), pvs_temp(1), pvs_temp(2), pvs_temp(1));
  CHECK(mad.kind == PvsKind::Vector && mad.opcode == 4);
  mad = pvs_mad(pvs_dest(PvsDestType::Temporary, 0), pvs_temp(1), pvs_input(2), pvs_temp(3));
  CHECK(mad.kind == PvsKind::Vector && encode_pvs_instruction(mad, w) == PvsStatus::Ok && (w[0] & 0xFF) == 4);
  // An alternate temporary counts as a temporary.
  PvsSource alt = pvs_temp(2);
  alt.type = PvsSourceType::AltTemporary;
  CHECK(pvs_mad(pvs_dest(PvsDestType::Temporary, 0), pvs_temp(1), alt, pvs_temp(2)).kind == PvsKind::Macro);
  // The vector form with three different temporaries is refused.
  PvsSource three[3] = {pvs_temp(1), pvs_temp(2), pvs_temp(3)};
  CHECK(encode_pvs_instruction(pvs_vector(PvsVectorOp::Mad, pvs_dest(PvsDestType::Temporary, 0), ArrayView<const PvsSource>(three, 3)),
                               w) == PvsStatus::BadInstruction);

  // Read ports: one distinct input, one distinct constant.
  PvsSource two_inputs[2] = {pvs_input(0), pvs_input(1)};
  CHECK(encode_pvs_instruction(pvs_vector(PvsVectorOp::Add, pvs_dest(PvsDestType::Temporary, 0),
                                          ArrayView<const PvsSource>(two_inputs, 2)), w) == PvsStatus::BadInstruction);
  PvsSource same_input[2] = {pvs_input(1), pvs_scalar(pvs_input(1), PvsSwizzle::X)};
  CHECK(encode_pvs_instruction(pvs_vector(PvsVectorOp::Add, pvs_dest(PvsDestType::Temporary, 0),
                                          ArrayView<const PvsSource>(same_input, 2)), w) == PvsStatus::Ok);
  PvsSource two_constants[2] = {pvs_constant(0), pvs_constant(1)};
  CHECK(encode_pvs_instruction(pvs_vector(PvsVectorOp::Mul, pvs_dest(PvsDestType::Temporary, 0),
                                          ArrayView<const PvsSource>(two_constants, 2)), w) == PvsStatus::BadInstruction);
  PvsSource mixed[3] = {pvs_input(3), pvs_constant(4), pvs_temp(9)};
  CHECK(encode_pvs_instruction(pvs_vector(PvsVectorOp::Mad, pvs_dest(PvsDestType::Temporary, 0),
                                          ArrayView<const PvsSource>(mixed, 3)), w) == PvsStatus::Ok);

  // Conditional mux: sources (condition, otherwise, if_less) on opcode 25.
  PvsInstruction sel = pvs_select_less_zero(pvs_dest(PvsDestType::Temporary, 4), pvs_temp(1), pvs_temp(2), pvs_temp(3));
  CHECK(encode_pvs_instruction(sel, w) == PvsStatus::Ok);
  CHECK((w[0] & 0x3F) == 25 && ((w[1] >> 5) & 0xFF) == 1 && ((w[2] >> 5) & 0xFF) == 3 && ((w[3] >> 5) & 0xFF) == 2);

  // Power: base in source 0, zero filler in source 1, exponent in source 2.
  PvsInstruction pw = pvs_power(PvsMathOp::PowFf, pvs_dest(PvsDestType::Temporary, 0), pvs_scalar(pvs_temp(6), PvsSwizzle::X),
                                pvs_scalar(pvs_constant(2), PvsSwizzle::Y));
  CHECK(encode_pvs_instruction(pw, w) == PvsStatus::Ok);
  CHECK(w[0] == (5u | 1u << 6 | 0xFu << 20));
  CHECK(w[2] == (0u | 6u << 5 | kZeroSwizzle) && (w[3] & 3) == 2 && ((w[3] >> 5) & 0xFF) == 2);
}

void test_field_limits() {
  uint32_t w[4];
  auto bad = [&](PvsInstruction i) { return encode_pvs_instruction(i, w) == PvsStatus::BadInstruction; };
  PvsInstruction base = pvs_move(pvs_dest(PvsDestType::Temporary, 0), pvs_temp(1));
  CHECK(encode_pvs_instruction(base, w) == PvsStatus::Ok);
  PvsInstruction i = base;
  i.opcode = 29;
  CHECK(bad(i));
  i = base, i.kind = PvsKind::Math, i.opcode = 29;
  CHECK(bad(i));
  i = base, i.kind = PvsKind::Macro, i.opcode = 2;
  CHECK(bad(i));
  i = base, i.dest.type = static_cast<PvsDestType>(6);
  CHECK(bad(i));
  i = base, i.dest.type = PvsDestType::Output, i.dest.index = 128;
  CHECK(bad(i));
  i = base, i.dest.index = 32;          // 32 temporaries
  CHECK(bad(i));
  i = base, i.dest.write_mask = 0x10;
  CHECK(bad(i));
  i = base, i.dest.address_mode = 4;
  CHECK(bad(i));
  i = base, i.dest.address_select = 4;
  CHECK(bad(i));
  i = base, i.src[0].index = 32;
  CHECK(bad(i));
  i = base, i.src[0] = pvs_constant(256);
  CHECK(bad(i));
  i = base, i.src[0].swizzle[2] = static_cast<PvsSwizzle>(6);
  CHECK(bad(i));
  i = base, i.src[0].negate = 0x10;
  CHECK(bad(i));
  i = base, i.src[0].address_select = 4;
  CHECK(bad(i));
  i = base, i.src_count = 4;
  CHECK(bad(i));
  i = base, i.src[0].type = static_cast<PvsSourceType>(4);
  CHECK(bad(i));
  // The highest legal values pass.
  i = base, i.dest.type = PvsDestType::Output, i.dest.index = 127, i.src[0] = pvs_constant(255);
  CHECK(encode_pvs_instruction(i, w) == PvsStatus::Ok);
}

void test_decode() {
  PvsInstruction in = pvs_mad(pvs_dest(PvsDestType::Output, 9, 0x7), pvs_input(3), pvs_constant(200), pvs_temp(17));
  in.src[1].negate = 0x5, in.src[1].relative = true, in.src[1].address_select = 3;
  in.src[2].swizzle[3] = PvsSwizzle::One;
  in.saturate = true;
  uint32_t w[4];
  CHECK(encode_pvs_instruction(in, w) == PvsStatus::Ok);
  PvsInstruction out;
  CHECK(decode_pvs_instruction(w, &out));
  CHECK(out.kind == PvsKind::Vector && out.opcode == 4 && out.dest.type == PvsDestType::Output && out.dest.index == 9);
  CHECK(out.dest.write_mask == 0x7 && out.saturate);
  CHECK(out.src[1].type == PvsSourceType::Constant && out.src[1].index == 200 && out.src[1].negate == 0x5 && out.src[1].relative);
  CHECK(out.src[1].address_select == 3 && out.src[2].swizzle[3] == PvsSwizzle::One && out.src[2].index == 17);
  uint32_t again[4];
  CHECK(encode_pvs_instruction(out, again) == PvsStatus::Ok);
  CHECK(again[0] == w[0] && again[1] == w[1] && again[2] == w[2] && again[3] == w[3]);
  // Bad words: both table bits, an opcode past its table, a destination type above 5, a swizzle of 6 or 7.
  uint32_t bad[4] = {1u << 6 | 1u << 7, 0, 0, 0};
  CHECK(!decode_pvs_instruction(bad, &out));
  bad[0] = 29;
  CHECK(!decode_pvs_instruction(bad, &out));
  bad[0] = 2u | 1u << 7;
  CHECK(!decode_pvs_instruction(bad, &out));
  bad[0] = 3u | 6u << 8;
  CHECK(!decode_pvs_instruction(bad, &out));
  bad[0] = 3, bad[2] = 6u << 16;
  CHECK(!decode_pvs_instruction(bad, &out));
  // Every single-bit flip of a valid instruction either decodes to an instruction that re-encodes to the flipped words, or is
  // refused.
  for (uint32_t word = 0; word < 4; ++word) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      uint32_t f[4] = {w[0], w[1], w[2], w[3]};
      f[word] ^= 1u << bit;
      PvsInstruction d;
      if (!decode_pvs_instruction(f, &d)) continue;
      uint32_t r[4];
      if (encode_pvs_instruction(d, r) != PvsStatus::Ok) continue;   // e.g. a second input read port: refused at encode time
      // Bit 2 of a source word and the unused bits are not fields: they are dropped.
      // The saturate bit that does not belong to the decoded kind (24 for math, 25 otherwise) is dropped too, and bit 28 (the upper
      // dual-math opcode bit, 11.8; dual instructions are not used).
      const uint32_t keep0 = ~(3u << 24 | 1u << 28), keeps = ~(1u << 2 | 1u << 31);
      CHECK((r[0] & keep0) == (f[0] & keep0));
      for (uint32_t k = 1; k < 4; ++k) CHECK(r[k] == (f[k] & keeps));
    }
  }
}

void test_vap_cntl() {
  uint32_t v = 0;
  const AmdR300Chip r300 = chip(kR300);
  CHECK(pvs_vap_cntl(r300, 2, 2, 4, false, &v));
  CHECK(v == (10u | 5u << 4 | static_cast<uint32_t>(r300.capabilities().vertex_fpus) << 8 | 12u << 18));
  CHECK(pvs_vap_cntl(r300, 16, 8, 32, true, &v));   // 72/16 = 4 slots, 72/32 = 2 controllers
  CHECK((v & 0xF) == 4 && ((v >> 4) & 0xF) == 2 && (v & (1u << 22)) != 0 && (v & (1u << 23)) == 0);
  CHECK(pvs_vap_cntl(r300, 1, 12, 0, false, &v));   // 72/12 = 6; temporaries counted as one
  CHECK((v & 0xF) == 6 && ((v >> 4) & 0xF) == 5);
  CHECK(!pvs_vap_cntl(r300, 73, 1, 1, false, &v));
  const AmdR300Chip r520 = chip(kR520);
  CHECK(pvs_vap_cntl(r520, 16, 16, 32, false, &v));   // 128/16 = 8, 128/32 = 4, TCL state optimisation
  CHECK((v & 0xF) == 8 && ((v >> 4) & 0xF) == 4 && ((v >> 8) & 0xF) == r520.capabilities().vertex_fpus && (v & (1u << 23)) != 0);
}

PvsInstruction mov_out(uint16_t out, uint16_t in) { return pvs_move(pvs_dest(PvsDestType::Output, out), pvs_input(in)); }

void test_program() {
  DmaArena arena;
  PvsProgram p(arena);
  const AmdR300Chip r300 = chip(kR300);
  PvsInstruction two[2] = {mov_out(1, 1), mov_out(0, 0)};
  PvsProgramDesc d;
  d.instructions = ArrayView<const PvsInstruction>(two, 2);
  d.inputs = 2, d.outputs = 2;
  CHECK(build_pvs_program(r300, d, &p) == PvsStatus::Ok);
  CHECK(p.instruction_count == 4 && p.code.count() == 16);
  for (uint32_t k = 8; k < 16; ++k) CHECK(p.code[k] == 0);
  CHECK(p.code_cntl0 == (0u | 1u << 10 | 3u << 20));
  CHECK(p.code_cntl1 == 1);
  CHECK(p.flow_opc == 0 && p.loop_count == 0);

  // Position written first, then an instruction without input reads at the end: CODE_CNTL_1 is the last input read.
  PvsSource c0[2] = {pvs_temp(0), pvs_constant(0)};
  PvsInstruction five[5] = {mov_out(0, 0), pvs_move(pvs_dest(PvsDestType::Temporary, 0), pvs_input(1)),
                            pvs_vector(PvsVectorOp::Mul, pvs_dest(PvsDestType::Temporary, 0), ArrayView<const PvsSource>(c0, 2)),
                            pvs_move(pvs_dest(PvsDestType::Output, 1), pvs_temp(0)), pvs_nop()};
  d.instructions = ArrayView<const PvsInstruction>(five, 5);
  CHECK(build_pvs_program(r300, d, &p) == PvsStatus::Ok);
  CHECK(p.instruction_count == 5 && p.code_cntl0 == (0u << 10 | 4u << 20) && p.code_cntl1 == 1);

  // A position write with an empty mask does not count; no position at all is refused.
  PvsInstruction no_pos[1] = {mov_out(1, 0)};
  d.instructions = ArrayView<const PvsInstruction>(no_pos, 1);
  CHECK(build_pvs_program(r300, d, &p) == PvsStatus::BadProgram);
  no_pos[0] = pvs_move(pvs_dest(PvsDestType::Output, 0, 0), pvs_input(0));
  CHECK(build_pvs_program(r300, d, &p) == PvsStatus::BadProgram);
  d.instructions = ArrayView<const PvsInstruction>();
  CHECK(build_pvs_program(r300, d, &p) == PvsStatus::BadProgram);
  // A bad instruction is reported as such, with its index irrelevant.
  PvsInstruction bad[2] = {mov_out(0, 0), mov_out(0, 0)};
  bad[1].opcode = 40;
  d.instructions = ArrayView<const PvsInstruction>(bad, 2);
  CHECK(build_pvs_program(r300, d, &p) == PvsStatus::BadInstruction);

  // Size limits: 256 instructions on R300/R400, 1024 on R500.
  std::vector<PvsInstruction> many(257, mov_out(0, 0));
  d.instructions = ArrayView<const PvsInstruction>(many.data(), 257);
  CHECK(build_pvs_program(r300, d, &p) == PvsStatus::BadProgram);
  d.instructions = ArrayView<const PvsInstruction>(many.data(), 256);
  CHECK(build_pvs_program(chip(kR420), d, &p) == PvsStatus::Ok && p.code_cntl0 == (255u << 10 | 255u << 20));
  many.resize(1025, mov_out(0, 0));
  d.instructions = ArrayView<const PvsInstruction>(many.data(), 1024);
  CHECK(build_pvs_program(chip(kRv515), d, &p) == PvsStatus::Ok && p.code_cntl0 == (1023u << 10 | 1023u << 20));
  d.instructions = ArrayView<const PvsInstruction>(many.data(), 1025);
  CHECK(build_pvs_program(chip(kRv515), d, &p) == PvsStatus::BadProgram);

  // The integrated chips have no PVS.
  d.instructions = ArrayView<const PvsInstruction>(two, 2);
  CHECK(build_pvs_program(chip(kRs480), d, &p) == PvsStatus::NoVertexEngine);
  CHECK(build_pvs_program(chip(kRs690), d, &p) == PvsStatus::NoVertexEngine);
  // A count that leaves no vertex slot.
  d.inputs = 100;
  CHECK(build_pvs_program(r300, d, &p) == PvsStatus::BadProgram);
}

void test_loops() {
  DmaArena arena;
  PvsProgram p(arena);
  std::vector<PvsInstruction> code(12, pvs_move(pvs_dest(PvsDestType::Temporary, 0), pvs_temp(0)));
  code[0] = mov_out(0, 0);
  PvsProgramDesc d;
  d.instructions = ArrayView<const PvsInstruction>(code.data(), code.size());
  PvsLoop one[1] = {{3, 6}};
  d.loops = ArrayView<const PvsLoop>(one, 1);
  CHECK(build_pvs_program(chip(kR300), d, &p) == PvsStatus::Ok);
  CHECK(p.flow_opc == 2 && p.loop_count == 1);
  CHECK(p.flow_addrs[0] == (2u | 255u << 8 | 6u << 16 | 3u << 24));
  CHECK(p.loop_index[0] == 0x100);
  // R500: the pair form and a count of 128.
  CHECK(build_pvs_program(chip(kRv515), d, &p) == PvsStatus::Ok);
  CHECK(p.flow_addrs_lw[0] == (2u | 128u << 16) && p.flow_addrs_uw[0] == (6u | 3u << 16));

  // Two disjoint loops use slots 0 and 1.
  PvsLoop pair[2] = {{2, 3}, {5, 7}};
  d.loops = ArrayView<const PvsLoop>(pair, 2);
  CHECK(build_pvs_program(chip(kR300), d, &p) == PvsStatus::Ok && p.flow_opc == (2u | 2u << 2));
  // Nesting: refused on R300/R400 (depth 1), allowed on R500.
  PvsLoop nested[2] = {{2, 9}, {5, 7}};
  d.loops = ArrayView<const PvsLoop>(nested, 2);
  CHECK(build_pvs_program(chip(kR420), d, &p) == PvsStatus::BadLoop);
  CHECK(build_pvs_program(chip(kR520), d, &p) == PvsStatus::Ok);
  // Overlapping (neither nested nor disjoint), identical, empty, outside the program, at instruction 0.
  PvsLoop overlap[2] = {{2, 6}, {5, 8}};
  d.loops = ArrayView<const PvsLoop>(overlap, 2);
  CHECK(build_pvs_program(chip(kR520), d, &p) == PvsStatus::BadLoop);
  PvsLoop same[2] = {{2, 6}, {2, 6}};
  d.loops = ArrayView<const PvsLoop>(same, 2);
  CHECK(build_pvs_program(chip(kR520), d, &p) == PvsStatus::BadLoop);
  PvsLoop wrong[1] = {{5, 4}};
  d.loops = ArrayView<const PvsLoop>(wrong, 1);
  CHECK(build_pvs_program(chip(kR520), d, &p) == PvsStatus::BadLoop);
  wrong[0] = {3, 12};
  CHECK(build_pvs_program(chip(kR520), d, &p) == PvsStatus::BadLoop);
  wrong[0] = {0, 3};
  CHECK(build_pvs_program(chip(kR520), d, &p) == PvsStatus::BadLoop);

  // R500 nests 8 deep, not 9.
  std::vector<PvsInstruction> deep(40, pvs_move(pvs_dest(PvsDestType::Temporary, 0), pvs_temp(0)));
  deep[0] = mov_out(0, 0);
  d.instructions = ArrayView<const PvsInstruction>(deep.data(), deep.size());
  std::vector<PvsLoop> chain;
  for (uint16_t k = 0; k < 9; ++k) chain.push_back({static_cast<uint16_t>(2 + 2 * k), static_cast<uint16_t>(38 - k)});
  d.loops = ArrayView<const PvsLoop>(chain.data(), 8);
  CHECK(build_pvs_program(chip(kR520), d, &p) == PvsStatus::Ok);
  d.loops = ArrayView<const PvsLoop>(chain.data(), 9);
  CHECK(build_pvs_program(chip(kR520), d, &p) == PvsStatus::BadLoop);
  // At most 16 loops.
  std::vector<PvsLoop> sixteen;
  for (uint16_t k = 0; k < 17; ++k) sixteen.push_back({static_cast<uint16_t>(1 + 2 * k), static_cast<uint16_t>(1 + 2 * k)});
  d.loops = ArrayView<const PvsLoop>(sixteen.data(), 16);
  CHECK(build_pvs_program(chip(kR300), d, &p) == PvsStatus::Ok && p.flow_opc == 0xAAAAAAAAu);
  d.loops = ArrayView<const PvsLoop>(sixteen.data(), 17);
  CHECK(build_pvs_program(chip(kR300), d, &p) == PvsStatus::BadLoop);
}

void test_upload() {
  DmaArena arena;
  PvsProgram p(arena);
  PvsInstruction two[2] = {mov_out(0, 0), mov_out(1, 1)};
  PvsProgramDesc d;
  d.instructions = ArrayView<const PvsInstruction>(two, 2);
  d.inputs = 2, d.outputs = 2;
  const AmdR300Chip r300 = chip(kRv350);
  CHECK(build_pvs_program(r300, d, &p) == PvsStatus::Ok);
  Out o;
  append_pvs_program(o.writer, r300, p);
  CHECK(o.writer.ok());
  const R300Stream s = R300Stream::parse(o.words());
  CHECK(s.ok);
  // flush, CNTL_0, CNTL_1, index 0, 16 code words, VAP_CNTL, OPC = 0.
  CHECK(s.items.size() == 4 + 16 + 2);
  CHECK(s.items[0].reg == 0x2284 && s.items[0].value == 0);
  CHECK(s.items[1].reg == 0x22D0 && s.items[1].value == p.code_cntl0);
  CHECK(s.items[2].reg == 0x22D8 && s.items[2].value == p.code_cntl1);
  CHECK(s.items[3].reg == 0x2200 && s.items[3].value == 0);
  for (uint32_t k = 0; k < 16; ++k) CHECK(s.items[4 + k].reg == 0x2208 && s.items[4 + k].value == p.code[k]);
  CHECK(s.items[20].reg == 0x2080 && s.items[20].value == p.vap_cntl);
  CHECK(s.items[21].reg == 0x22DC && s.items[21].value == 0);
  // The code goes in one one-register packet.
  CHECK(o.list[8] == packet::type0_one_reg(0x2208, 16));

  // With loops: the 16 address registers (R300) or 16 pairs (R500), then the 16 loop-index registers.
  std::vector<PvsInstruction> code(8, mov_out(0, 0));
  d.instructions = ArrayView<const PvsInstruction>(code.data(), code.size());
  PvsLoop loop[1] = {{2, 4}};
  d.loops = ArrayView<const PvsLoop>(loop, 1);
  CHECK(build_pvs_program(r300, d, &p) == PvsStatus::Ok);
  Out l;
  append_pvs_program(l.writer, r300, p);
  const R300Stream ls = R300Stream::parse(l.words());
  const size_t base = 4 + 32 + 1;
  CHECK(ls.ok && ls.items.size() == base + 1 + 16 + 16);
  CHECK(ls.items[base].reg == 0x22DC && ls.items[base].value == 2);
  CHECK(ls.items[base + 1].reg == 0x2230 && ls.items[base + 1].value == p.flow_addrs[0]);
  CHECK(ls.items[base + 16].reg == 0x226C && ls.items[base + 16].value == 0);
  CHECK(ls.items[base + 17].reg == 0x2290 && ls.items[base + 17].value == 0x100 && ls.items[base + 32].reg == 0x22CC);

  const AmdR300Chip r520 = chip(kR520);
  CHECK(build_pvs_program(r520, d, &p) == PvsStatus::Ok);
  Out r;
  append_pvs_program(r.writer, r520, p);
  const R300Stream rs = R300Stream::parse(r.words());
  CHECK(rs.ok && rs.items.size() == base + 1 + 32 + 16);
  CHECK(rs.items[base + 1].reg == 0x2500 && rs.items[base + 1].value == p.flow_addrs_lw[0]);
  CHECK(rs.items[base + 2].reg == 0x2504 && rs.items[base + 2].value == p.flow_addrs_uw[0]);
  CHECK(rs.items[base + 32].reg == 0x257C);
  CHECK(rs.items[base + 33].reg == 0x2290);

  // An empty program fails the writer.
  PvsProgram empty(arena);
  Out e;
  append_pvs_program(e.writer, r300, empty);
  CHECK(!e.writer.ok());
}

void test_constants() {
  const uint32_t values[8] = {fb(1), fb(2), fb(3), fb(4), fb(5), fb(6), fb(7), fb(8)};
  Out o;
  CHECK(append_pvs_constants(o.writer, chip(kR300), 10, ArrayView<const uint32_t>(values, 8)) == PvsStatus::Ok);
  R300Stream s = R300Stream::parse(o.words());
  CHECK(s.ok && s.items.size() == 2 + 8);
  CHECK(s.items[0].reg == 0x22D4 && s.items[0].value == 11u << 16);
  CHECK(s.items[1].reg == 0x2200 && s.items[1].value == 512 + 10);
  CHECK(s.items[2].reg == 0x2208 && s.items[2].value == fb(1) && s.items[9].value == fb(8));
  Out r;
  CHECK(append_pvs_constants(r.writer, chip(kRv515), 0, ArrayView<const uint32_t>(values, 4)) == PvsStatus::Ok);
  s = R300Stream::parse(r.words());
  CHECK(s.items[0].value == 0 && s.items[1].value == 1024);
  // The last constant, and past it.
  Out b;
  CHECK(append_pvs_constants(b.writer, chip(kR300), 255, ArrayView<const uint32_t>(values, 4)) == PvsStatus::Ok);
  CHECK(append_pvs_constants(b.writer, chip(kR300), 255, ArrayView<const uint32_t>(values, 8)) == PvsStatus::BadConstants);
  CHECK(append_pvs_constants(b.writer, chip(kR300), 256, ArrayView<const uint32_t>(values, 4)) == PvsStatus::BadConstants);
  CHECK(append_pvs_constants(b.writer, chip(kR300), 0, ArrayView<const uint32_t>(values, 3)) == PvsStatus::BadConstants);
  CHECK(append_pvs_constants(b.writer, chip(kR300), 0, ArrayView<const uint32_t>()) == PvsStatus::BadConstants);
  CHECK(append_pvs_constants(b.writer, chip(kRs690), 0, ArrayView<const uint32_t>(values, 4)) == PvsStatus::NoVertexEngine);

  // Clip planes: 6 vectors at 1024 (R300/R400) or 1536 (R500).
  Out c;
  CHECK(append_pvs_clip_planes(c.writer, chip(kR420), 4, ArrayView<const uint32_t>(values, 8)) == PvsStatus::Ok);
  s = R300Stream::parse(c.words());
  CHECK(s.ok && s.items.size() == 9 && s.items[0].reg == 0x2200 && s.items[0].value == 1028);
  Out c5;
  CHECK(append_pvs_clip_planes(c5.writer, chip(kR520), 0, ArrayView<const uint32_t>(values, 4)) == PvsStatus::Ok);
  s = R300Stream::parse(c5.words());
  CHECK(s.items[0].value == 1536);
  CHECK(append_pvs_clip_planes(c5.writer, chip(kR520), 5, ArrayView<const uint32_t>(values, 8)) == PvsStatus::BadConstants);
  CHECK(append_pvs_clip_planes(c5.writer, chip(kR520), 6, ArrayView<const uint32_t>(values, 4)) == PvsStatus::BadConstants);
  CHECK(append_pvs_clip_planes(c5.writer, chip(kRs480), 0, ArrayView<const uint32_t>(values, 4)) == PvsStatus::NoVertexEngine);
}

// A transform program uploaded into the PVS model and run on the vertices of a triangle: position = MVP x in[0] (four DP4 against
// the constant rows), colour = in[1] x const[4] + const[5] (MAD with a constant and an input), and a saturated RCP into a temporary.
void test_triangle_on_model(uint16_t id) {
  DmaArena arena;
  const AmdR300Chip c = chip(id);
  PvsProgram p(arena);
  std::vector<PvsInstruction> code;
  for (uint16_t row = 0; row < 4; ++row) {
    PvsSource s[2] = {pvs_input(0), pvs_constant(row)};
    code.push_back(pvs_vector(PvsVectorOp::Dot4, pvs_dest(PvsDestType::Temporary, 1, static_cast<uint8_t>(1u << row)),
                              ArrayView<const PvsSource>(s, 2)));
  }
  code.push_back(pvs_move(pvs_dest(PvsDestType::Output, 0), pvs_temp(1)));
  code.push_back(pvs_mad(pvs_dest(PvsDestType::Temporary, 2), pvs_input(1), pvs_constant(4), pvs_temp(3)));
  code.push_back(pvs_mad(pvs_dest(PvsDestType::Temporary, 2), pvs_temp(2), pvs_scalar(pvs_constant(5), PvsSwizzle::One),
                         pvs_constant(5)));
  code.push_back(pvs_move(pvs_dest(PvsDestType::Output, 1), pvs_temp(2)));
  // A macro MAD of three temporaries: out[2] = t1 * t2 + t1.
  code.push_back(pvs_mad(pvs_dest(PvsDestType::Temporary, 4), pvs_temp(1), pvs_temp(2), pvs_temp(5)));
  code.push_back(pvs_move(pvs_dest(PvsDestType::Output, 2), pvs_temp(4)));
  // out[3] = (t1.x < 0 ? 1 : 0) via the mux, with constant 0/1 swizzles.
  code.push_back(pvs_select_less_zero(pvs_dest(PvsDestType::Output, 3), pvs_scalar(pvs_temp(1), PvsSwizzle::X),
                                      pvs_scalar(pvs_temp(1), PvsSwizzle::One), pvs_scalar(pvs_temp(1), PvsSwizzle::Zero)));
  PvsProgramDesc d;
  d.instructions = ArrayView<const PvsInstruction>(code.data(), code.size());
  d.inputs = 2, d.outputs = 4, d.temporaries = 6;
  CHECK(build_pvs_program(c, d, &p) == PvsStatus::Ok);
  CHECK(((p.code_cntl0 >> 10) & 0x3FF) == 4 && p.code_cntl1 == 5);

  const float mvp[4][4] = {{2, 0, 0, -1}, {0, 2, 0, -1}, {0, 0, 1, 0}, {0, 0, 0, 1}};
  std::vector<uint32_t> constants;
  for (auto& row : mvp)
    for (float v : row) constants.push_back(fb(v));
  for (float v : {0.5f, 0.25f, 2.0f, 1.0f}) constants.push_back(fb(v));   // const[4]
  for (float v : {0.1f, 0.2f, 0.3f, 0.4f}) constants.push_back(fb(v));    // const[5]

  Out o;
  append_pvs_program(o.writer, c, p);
  CHECK(append_pvs_constants(o.writer, c, 0, ArrayView<const uint32_t>(constants.data(), constants.size())) == PvsStatus::Ok);
  CHECK(o.writer.ok());
  R300PvsModel model(c.r500_group());
  model.apply(R300Stream::parse(o.words()));
  CHECK(model.ok && model.flushed && model.vap_cntl == p.vap_cntl);

  const float positions[3][4] = {{0, 0, 0.5f, 1}, {1, 0, 0.5f, 1}, {0, 1, 0.25f, 1}};
  const float colors[3][4] = {{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 0.5f}};
  for (int v = 0; v < 3; ++v) {
    std::vector<R300PvsModel::Vec> in(16);
    for (int k = 0; k < 4; ++k) in[0].v[k] = positions[v][k], in[1].v[k] = colors[v][k];
    const std::vector<R300PvsModel::Vec> out = model.run(in, 4);
    CHECK(model.ok);
    float t1[4];
    for (int r = 0; r < 4; ++r) {
      t1[r] = 0;
      for (int k = 0; k < 4; ++k) t1[r] += mvp[r][k] * positions[v][k];
      CHECK(fabsf(out[0].v[r] - t1[r]) < 1e-6f);
    }
    const float c4[4] = {0.5f, 0.25f, 2.0f, 1.0f}, c5[4] = {0.1f, 0.2f, 0.3f, 0.4f};
    for (int k = 0; k < 4; ++k) {
      const float t2 = colors[v][k] * c4[k] + c5[k];   // temp 3 is zero
      CHECK(fabsf(out[1].v[k] - t2) < 1e-6f);
      CHECK(fabsf(out[2].v[k] - t1[k] * t2) < 1e-6f);   // temp 5 is zero
      CHECK(out[3].v[k] == (t1[0] < 0 ? 1.0f : 0.0f));
    }
  }
}

}  // namespace

int main() {
  test_instruction_words();
  test_encoding_rules();
  test_field_limits();
  test_decode();
  test_vap_cntl();
  test_program();
  test_loops();
  test_upload();
  test_constants();
  test_triangle_on_model(kR300);
  test_triangle_on_model(kR420);
  test_triangle_on_model(kRv515);
  test_triangle_on_model(kR520);
  if (g_failed) {
    printf("AmdR300PvsTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdR300PvsTest: all passed\n");
  return 0;
}
