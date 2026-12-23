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

// The GP instruction set of the Mali Utgard unit (docs/Hardware/Arm/MaliUtgard.md 11.3, MaliUtgard.ShaderIsa.md): the generated field layout against
// bit positions typed in from the document, encode/decode as exact inverses (every field alone, words across a word boundary, random instructions and
// random words), the empty instruction and the branch target of 11.3 worked out by hand, and check_gp_program on every rule, every truncation and
// every single-bit flip of a valid program.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardGpIsa.hpp"

using namespace hardware::mali_utgard;
using gp_isa::Field;
namespace src = gp_isa::src;
namespace store_src = gp_isa::store_src;
namespace complex_op = gp_isa::complex_op;
namespace mul_op = gp_isa::mul_op;
namespace pass_op = gp_isa::pass_op;
namespace acc_op = gp_isa::acc_op;
namespace load_off = gp_isa::load_off;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t g_seed = 0x9E3779B97F4A7C15ull;
uint32_t next_random() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return static_cast<uint32_t>(g_seed >> 16);
}

void set_bits(uint32_t words[4], uint32_t first, uint32_t width, uint32_t value) {
  for (uint32_t b = 0; b < width; ++b)
    if (value >> b & 1u) words[(first + b) / 32] |= 1u << ((first + b) % 32);
}

// --- The layout: bit positions of ShaderIsa.md, typed in here.

void test_layout() {
  struct Expect {
    Field field;
    uint32_t bit, width;
  };
  const Expect expected[] = {
      {Field::Mul0Src0, 0, 5},       {Field::Mul0Src1, 5, 5},      {Field::Mul1Src0, 10, 5},       {Field::Mul1Src1, 15, 5},
      {Field::Mul0Neg, 20, 1},       {Field::Mul1Neg, 21, 1},      {Field::Acc0Src0, 22, 5},       {Field::Acc0Src1, 27, 5},
      {Field::Acc1Src0, 32, 5},      {Field::Acc1Src1, 37, 5},     {Field::Acc0Src0Neg, 42, 1},    {Field::Acc0Src1Neg, 43, 1},
      {Field::Acc1Src0Neg, 44, 1},   {Field::Acc1Src1Neg, 45, 1},  {Field::LoadAddr, 46, 9},       {Field::LoadOffset, 55, 3},
      {Field::Register0Addr, 58, 4}, {Field::Register0Attribute, 62, 1}, {Field::Register1Addr, 63, 4}, {Field::Store0Temporary, 67, 1},
      {Field::Store1Temporary, 68, 1}, {Field::Branch, 69, 1},     {Field::BranchTargetLo, 70, 1}, {Field::Store0SrcX, 71, 3},
      {Field::Store0SrcY, 74, 3},    {Field::Store1SrcZ, 77, 3},   {Field::Store1SrcW, 80, 3},     {Field::AccOp, 83, 3},
      {Field::ComplexOp, 86, 4},     {Field::Store0Addr, 90, 4},   {Field::Store0Varying, 94, 1},  {Field::Store1Addr, 95, 4},
      {Field::Store1Varying, 99, 1}, {Field::MulOp, 100, 3},       {Field::PassOp, 103, 3},        {Field::ComplexSrc, 106, 5},
      {Field::PassSrc, 111, 5},      {Field::Unknown1, 116, 4},    {Field::BranchTarget, 120, 8},
  };
  CHECK(sizeof(expected) / sizeof(expected[0]) == gp_isa::kFieldCount);
  for (const Expect& e : expected) {
    const gp_isa::FieldLayout layout = gp_isa::kLayout[static_cast<uint32_t>(e.field)];
    CHECK(layout.bit == e.bit && layout.width == e.width);
    // The field alone, at its maximum: exactly its bits.
    GpInstruction i;
    CHECK(i.set(e.field, (1u << e.width) - 1));
    CHECK(!i.set(e.field, 1u << e.width) && i.get(e.field) == (1u << e.width) - 1);   // (too wide: refused, unchanged)
    uint32_t got[4], want[4] = {};
    i.encode(got);
    set_bits(want, e.bit, e.width, (1u << e.width) - 1);
    for (uint32_t w = 0; w < 4; ++w) CHECK(got[w] == want[w]);
    CHECK(GpInstruction::decode(got) == i);
  }
  // register1_addr crosses from word 1 into word 2.
  GpInstruction cross;
  CHECK(cross.set(Field::Register1Addr, 0xB));   // bits 63 (1), 64 (1), 65 (0), 66 (1)
  uint32_t words[4];
  cross.encode(words);
  CHECK(words[0] == 0 && words[1] == 0x80000000u && words[2] == 0x5u && words[3] == 0);
  // The enumerations' values (ShaderIsa.md).
  CHECK(src::kUnused == 21 && src::kIdent == 22 && src::kP1Complex == 22 && src::kP2Pass == 23 && src::kP1AttribW == 31);
  CHECK(load_off::kNone == 7 && store_src::kComplex == 6 && store_src::kNone == 7 && acc_op::kMax == 7 && complex_op::kRcp == 5);
  CHECK(complex_op::kTempLoadAddr2 == 15 && mul_op::kSelect == 4 && pass_op::kClamp == 6);
}

void test_round_trips() {
  for (uint32_t n = 0; n < 2000; ++n) {
    GpInstruction i;
    for (uint32_t f = 0; f < gp_isa::kFieldCount; ++f) CHECK(i.set(static_cast<Field>(f), next_random() & ((1u << gp_isa::kLayout[f].width) - 1)));
    uint32_t words[4];
    i.encode(words);
    CHECK(GpInstruction::decode(words) == i);
    // Words to fields and back: every one of the 128 bits belongs to a field.
    const uint32_t raw[4] = {next_random() ^ (next_random() << 16), next_random() ^ (next_random() << 16), next_random() ^ (next_random() << 16),
                             next_random() ^ (next_random() << 16)};
    uint32_t again[4];
    GpInstruction::decode(raw).encode(again);
    for (uint32_t w = 0; w < 4; ++w) CHECK(again[w] == raw[w]);
  }
}

// --- 11.3 "Empty units" and "Branch".

void test_empty_and_branch() {
  uint32_t want[4] = {};
  for (const uint32_t bit : {0u, 5u, 10u, 15u, 22u, 27u, 32u, 37u, 106u, 111u}) set_bits(want, bit, 5, 21);
  set_bits(want, 55, 3, 7);                                         // load_offset none
  for (const uint32_t bit : {71u, 74u, 77u, 80u}) set_bits(want, bit, 3, 7);   // store_src none
  set_bits(want, 103, 3, 2);                                        // pass_op pass
  uint32_t got[4];
  GpInstruction::empty().encode(got);
  for (uint32_t w = 0; w < 4; ++w) CHECK(got[w] == want[w]);
  // Branch to 300: low 8 bits 0x2C, bit 8 stored inverted (0), unknown_1 13.
  GpInstruction b = GpInstruction::empty();
  CHECK(b.set_branch(300) && b.branches() && b.branch_target() == 300);
  CHECK(b.get(Field::BranchTarget) == 0x2C && b.get(Field::BranchTargetLo) == 0 && b.get(Field::Unknown1) == 13);
  CHECK(b.set_branch(5) && b.get(Field::BranchTargetLo) == 1 && b.branch_target() == 5);
  CHECK(b.set_branch(511) && b.branch_target() == 511 && b.get(Field::BranchTarget) == 0xFF && b.get(Field::BranchTargetLo) == 0);
  CHECK(!b.set_branch(512) && b.branch_target() == 511);
  for (uint32_t r = 0; r <= static_cast<uint32_t>(GpProgramError::StoreAtBlockEnd); ++r) CHECK(gp_program_error_name(static_cast<GpProgramError>(r))[0] != '?');
}

// --- check_gp_program.

struct Program {
  std::vector<GpInstruction> code;
  std::vector<uint32_t> words() const {
    std::vector<uint32_t> out;
    for (const GpInstruction& i : code) {
      uint32_t w[4];
      i.encode(w);
      out.insert(out.end(), w, w + 4);
    }
    return out;
  }
  GpProgramIssue check() const {
    const std::vector<uint32_t> w = words();
    GpProgramIssue issue;
    const bool ok = check_gp_program(ArrayView<const uint32_t>(w.data(), w.size()), &issue);
    if (ok != (issue.error == GpProgramError::None)) issue.error = GpProgramError::Size;   // (the two must agree; makes a mismatch fail the checks)
    return issue;
  }
};

GpInstruction with(GpInstruction i, std::initializer_list<std::pair<Field, uint32_t>> fields) {
  for (const auto& f : fields) CHECK(i.set(f.first, f.second));
  return i;
}

// Attribute 0's x through mul0 into varying 0 (x), then that result through acc0 (a mov: add with src1 ident, negated) into varying 0 (y), then four
// idle instructions.
Program valid_program() {
  Program p;
  p.code.push_back(with(GpInstruction::empty(), {{Field::Register0Attribute, 1}, {Field::Register0Addr, 0}, {Field::Mul0Src0, src::kAttribX},
                                                 {Field::Mul0Src1, src::kIdent}, {Field::MulOp, mul_op::kMul}, {Field::Store0SrcX, store_src::kMul0},
                                                 {Field::Store0Varying, 1}}));
  p.code.push_back(with(GpInstruction::empty(), {{Field::Acc0Src0, src::kP1Mul0}, {Field::Acc0Src1, src::kIdent}, {Field::Acc0Src1Neg, 1},
                                                 {Field::AccOp, acc_op::kAdd}, {Field::Store0SrcY, store_src::kAcc0}, {Field::Store0Varying, 1}}));
  for (uint32_t k = 0; k < 4; ++k) p.code.push_back(GpInstruction::empty());
  return p;
}

void expect(const Program& p, GpProgramError error, uint32_t index, int line) {
  const GpProgramIssue issue = p.check();
  if (issue.error != error || issue.index != index) {
    printf("FAILED line %d: got %s at %u, wanted %s at %u\n", line, gp_program_error_name(issue.error), issue.index, gp_program_error_name(error), index);
    ++g_failed;
  }
}

void test_program_rules() {
  const Program valid = valid_program();
  expect(valid, GpProgramError::None, 0, __LINE__);
  // Size.
  expect(Program{}, GpProgramError::Size, 0, __LINE__);
  Program huge;
  huge.code.assign(kGpMaxInstructions + 1, GpInstruction::empty());
  expect(huge, GpProgramError::Size, 0, __LINE__);
  huge.code.resize(kGpMaxInstructions);
  expect(huge, GpProgramError::None, 0, __LINE__);
  // Unknown sources, opcodes and fields.
  Program p = valid;
  p.code[1] = with(p.code[1], {{Field::Acc0Src0, src::kUnknown2}});
  expect(p, GpProgramError::UnknownSource, 1, __LINE__);
  const std::pair<Field, uint32_t> opcodes[] = {{Field::AccOp, 3},      {Field::MulOp, 2},         {Field::MulOp, 7},     {Field::PassOp, 0},
                                                {Field::PassOp, 3},     {Field::ComplexOp, 1},     {Field::ComplexOp, 11}, {Field::Store1SrcW, 5},
                                                {Field::LoadOffset, 0}, {Field::LoadOffset, 4}};
  for (const auto& op : opcodes) {
    p = valid;
    p.code[2] = with(p.code[2], {op});
    expect(p, GpProgramError::UnknownOpcode, 2, __LINE__);
  }
  p = valid;
  p.code[2] = with(p.code[2], {{Field::Unknown1, 5}});
  expect(p, GpProgramError::UnknownField, 2, __LINE__);
  // Complex op 10 (the wiki's) is known.
  p = valid;
  p.code[2] = with(p.code[2], {{Field::ComplexOp, kGpComplexSetBothAddresses}, {Field::ComplexSrc, src::kRegisterX}});
  expect(p, GpProgramError::None, 0, __LINE__);
  // Pipeline sources reaching before the program.
  p = valid;
  p.code[0] = with(p.code[0], {{Field::PassSrc, src::kP1Acc0}});
  expect(p, GpProgramError::NoPrevious, 0, __LINE__);
  p = valid;
  p.code[1] = with(p.code[1], {{Field::PassSrc, src::kP2Mul0}});
  expect(p, GpProgramError::NoPrevious, 1, __LINE__);
  p = valid;
  p.code[0] = with(p.code[0], {{Field::Mul1Src0, src::kP1AttribZ}});
  expect(p, GpProgramError::NoPrevious, 0, __LINE__);
  p = valid;
  p.code[2] = with(p.code[2], {{Field::PassSrc, src::kP2Acc0}});   // (two back from 2 is instruction 0: fine)
  expect(p, GpProgramError::None, 0, __LINE__);
  // ... or before a block: instruction 3 is a branch target (from 2, conditional on the pass unit), 3 and 4 start blocks.
  p = valid;
  GpInstruction branch = with(p.code[2], {{Field::PassSrc, src::kP1Acc0}});
  CHECK(branch.set_branch(4));
  p.code[2] = branch;
  p.code[4] = with(p.code[4], {{Field::PassSrc, src::kP1Pass}});
  expect(p, GpProgramError::NoPrevious, 4, __LINE__);
  p.code[4] = with(GpInstruction::empty(), {});
  p.code[5] = with(p.code[5], {{Field::PassSrc, src::kP2Pass}});   // two back from 5 is 3, across the start at 4
  expect(p, GpProgramError::NoPrevious, 5, __LINE__);
  p.code[5] = with(GpInstruction::empty(), {});
  p.code[3] = with(p.code[3], {{Field::PassSrc, src::kP1Pass}});   // 3 follows the branch: a block start
  expect(p, GpProgramError::NoPrevious, 3, __LINE__);
  // Branch targets.
  p = valid;
  CHECK(p.code[2].set_branch(6));
  expect(p, GpProgramError::BranchTarget, 2, __LINE__);
  p = valid;
  CHECK(p.code[2].set_branch(1));
  CHECK(p.code[2].set(Field::Unknown1, 0));
  expect(p, GpProgramError::BranchTarget, 2, __LINE__);
  // Source 22 outside the ident positions is the previous complex result: there must be one.
  p = valid;
  p.code[2] = with(p.code[2], {{Field::Mul0Src0, src::kP1Complex}, {Field::Mul0Src1, src::kIdent}});
  expect(p, GpProgramError::NoComplexResult, 2, __LINE__);
  p.code[1] = with(p.code[1], {{Field::ComplexOp, complex_op::kRcp}, {Field::ComplexSrc, src::kP1Mul0}});
  expect(p, GpProgramError::None, 0, __LINE__);
  // (in an ident position it is the constant: no complex result needed)
  p = valid;
  p.code[2] = with(p.code[2], {{Field::Mul0Src0, src::kRegisterX}, {Field::Mul0Src1, src::kIdent}});
  expect(p, GpProgramError::None, 0, __LINE__);
  // Stores of idle units and of complex1.
  p = valid;
  p.code[1] = with(p.code[1], {{Field::Store1SrcZ, store_src::kAcc1}, {Field::Store1Varying, 1}});
  expect(p, GpProgramError::StoreOfIdleUnit, 1, __LINE__);
  p = valid;
  p.code[1] = with(p.code[1], {{Field::Store1SrcZ, store_src::kComplex}, {Field::Store1Varying, 1}});
  expect(p, GpProgramError::StoreOfIdleUnit, 1, __LINE__);
  p = valid;
  p.code[0] = with(p.code[0], {{Field::MulOp, mul_op::kComplex1}});
  expect(p, GpProgramError::StoreOfComplex1, 0, __LINE__);
  // Temporary stores: unknown_1 12, address 0, complex op 12 in the same instruction.
  p = valid;
  p.code[1] = with(p.code[1], {{Field::Store0Varying, 0}, {Field::Store0Temporary, 1}});
  expect(p, GpProgramError::TemporaryStore, 1, __LINE__);
  p.code[1] = with(p.code[1], {{Field::Unknown1, kGpUnknown1TempStore}, {Field::ComplexOp, complex_op::kTempStoreAddr}, {Field::ComplexSrc, src::kRegisterX}});
  expect(p, GpProgramError::None, 0, __LINE__);
  p.code[1] = with(p.code[1], {{Field::Store0Addr, 3}});
  expect(p, GpProgramError::TemporaryStore, 1, __LINE__);
  // A load through address register 0 four instructions after complex op 13 set it; three is too soon.
  Program loads;
  loads.code.push_back(with(GpInstruction::empty(), {{Field::ComplexOp, complex_op::kTempLoadAddr0}, {Field::ComplexSrc, src::kRegisterX}}));
  for (uint32_t k = 0; k < 6; ++k) loads.code.push_back(GpInstruction::empty());
  loads.code[3] = with(loads.code[3], {{Field::LoadOffset, load_off::kLdAddr0}, {Field::LoadAddr, 4}});
  expect(loads, GpProgramError::LoadAddressTooSoon, 3, __LINE__);
  loads.code[3] = GpInstruction::empty();
  loads.code[4] = with(loads.code[4], {{Field::LoadOffset, load_off::kLdAddr0}, {Field::LoadAddr, 4}});
  expect(loads, GpProgramError::None, 0, __LINE__);
  // (another register is not affected)
  loads.code[2] = with(loads.code[2], {{Field::LoadOffset, load_off::kLdAddr1}});
  expect(loads, GpProgramError::None, 0, __LINE__);
  // Complex op 10 sets load address register 0 too.
  loads.code[0] = with(loads.code[0], {{Field::ComplexOp, kGpComplexSetBothAddresses}});
  loads.code[4] = GpInstruction::empty();
  loads.code[1] = with(loads.code[1], {{Field::LoadOffset, load_off::kLdAddr0}});
  expect(loads, GpProgramError::LoadAddressTooSoon, 1, __LINE__);
  // Register stores: not in the last two instructions of a block.
  p = valid;
  p.code[5] = with(p.code[5], {{Field::PassSrc, src::kRegisterX}, {Field::Store1SrcZ, store_src::kPass}, {Field::Store1Addr, 3}});
  expect(p, GpProgramError::StoreAtBlockEnd, 5, __LINE__);
  p = valid;
  p.code[4] = with(p.code[4], {{Field::PassSrc, src::kRegisterX}, {Field::Store1SrcZ, store_src::kPass}, {Field::Store1Addr, 3}});
  expect(p, GpProgramError::StoreAtBlockEnd, 4, __LINE__);
  p = valid;
  p.code[3] = with(p.code[3], {{Field::PassSrc, src::kRegisterX}, {Field::Store1SrcZ, store_src::kPass}, {Field::Store1Addr, 3}});
  expect(p, GpProgramError::None, 0, __LINE__);
  CHECK(p.code[4].set_branch(0));   // (now 3 is the second-to-last of the block that the branch at 4 ends)
  expect(p, GpProgramError::StoreAtBlockEnd, 3, __LINE__);
  // A varying store at the end is fine (valid_program's own stores sit in 0 and 1 of a six-instruction block).
}

void test_truncation_and_flips() {
  const std::vector<uint32_t> words = valid_program().words();
  GpProgramIssue issue;
  for (size_t length = 0; length < words.size(); ++length) {
    const bool ok = check_gp_program(ArrayView<const uint32_t>(words.data(), length), &issue);
    // A prefix that ends inside an instruction is refused (Size); every whole-instruction prefix is a valid program (its stores are varyings, which
    // may sit at the end).
    if (length % 4 != 0 || length == 0) CHECK(!ok && issue.error == GpProgramError::Size);
    else CHECK(ok);
  }
  uint32_t refused = 0;
  for (size_t bit = 0; bit < words.size() * 32; ++bit) {
    std::vector<uint32_t> flipped = words;
    flipped[bit / 32] ^= 1u << (bit % 32);
    const bool ok = check_gp_program(ArrayView<const uint32_t>(flipped.data(), flipped.size()), &issue);
    CHECK(ok == (issue.error == GpProgramError::None));
    CHECK(issue.index < 6);
    refused += !ok;
    // Whatever is accepted decodes and encodes back to the same words.
    for (size_t at = 0; ok && at < flipped.size(); at += 4) {
      uint32_t again[4];
      GpInstruction::decode(&flipped[at]).encode(again);
      for (uint32_t w = 0; w < 4; ++w) CHECK(again[w] == flipped[at + w]);
    }
  }
  CHECK(refused > 100);   // most flips break an opcode, a source, a unit's idle encoding or a store
}

}  // namespace

int main() {
  test_layout();
  test_round_trips();
  test_empty_and_branch();
  test_program_rules();
  test_truncation_and_flips();
  if (g_failed) {
    printf("MaliUtgardGpIsaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliUtgardGpIsaTest: all passed\n");
  return 0;
}
