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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardGpIsa.hpp"

namespace hardware::mali_utgard {

using gp_isa::Field;
namespace src = gp_isa::src;
namespace store_src = gp_isa::store_src;
namespace complex_op = gp_isa::complex_op;
namespace mul_op = gp_isa::mul_op;
namespace pass_op = gp_isa::pass_op;
namespace acc_op = gp_isa::acc_op;
namespace load_off = gp_isa::load_off;

namespace {

constexpr uint32_t index_of(Field field) { return static_cast<uint32_t>(field); }

// Bit `bit` of the 128-bit instruction, `width` bits wide (at most 9), across a word boundary if need be.
uint32_t extract(const uint32_t words[kGpInstructionWords], uint32_t bit, uint32_t width) {
  const uint32_t word = bit >> 5, shift = bit & 31;
  uint64_t pair = words[word];
  if (word + 1 < kGpInstructionWords) pair |= uint64_t{words[word + 1]} << 32;
  return static_cast<uint32_t>((pair >> shift) & ((1u << width) - 1));
}

void insert(uint32_t words[kGpInstructionWords], uint32_t bit, uint32_t width, uint32_t value) {
  const uint32_t word = bit >> 5, shift = bit & 31;
  const uint64_t mask = uint64_t{(1u << width) - 1} << shift;
  uint64_t pair = words[word];
  if (word + 1 < kGpInstructionWords) pair |= uint64_t{words[word + 1]} << 32;
  pair = (pair & ~mask) | ((uint64_t{value} << shift) & mask);
  words[word] = static_cast<uint32_t>(pair);
  if (word + 1 < kGpInstructionWords) words[word + 1] = static_cast<uint32_t>(pair >> 32);
}

// Valid values of each enumeration (11.3, ShaderIsa.md), as bit sets.
constexpr uint32_t kAccOps = 1u << acc_op::kAdd | 1u << acc_op::kFloor | 1u << acc_op::kSign | 1u << acc_op::kGe | 1u << acc_op::kLt | 1u << acc_op::kMin |
                             1u << acc_op::kMax;
constexpr uint32_t kMulOps = 1u << mul_op::kMul | 1u << mul_op::kComplex1 | 1u << mul_op::kComplex2 | 1u << mul_op::kSelect;
constexpr uint32_t kPassOps = 1u << pass_op::kPass | 1u << pass_op::kPreexp2 | 1u << pass_op::kPostlog2 | 1u << pass_op::kClamp;
constexpr uint32_t kComplexOps = 1u << complex_op::kNop | 1u << complex_op::kExp2 | 1u << complex_op::kLog2 | 1u << complex_op::kRsqrt | 1u << complex_op::kRcp |
                                 1u << complex_op::kPass | 1u << kGpComplexSetBothAddresses | 1u << complex_op::kTempStoreAddr |
                                 1u << complex_op::kTempLoadAddr0 | 1u << complex_op::kTempLoadAddr1 | 1u << complex_op::kTempLoadAddr2;
// Complex ops whose result a later source or a store can take.
constexpr uint32_t kComplexResults = 1u << complex_op::kExp2 | 1u << complex_op::kLog2 | 1u << complex_op::kRsqrt | 1u << complex_op::kRcp | 1u << complex_op::kPass;
constexpr uint32_t kLoadOffsets = 1u << load_off::kLdAddr0 | 1u << load_off::kLdAddr1 | 1u << load_off::kLdAddr2 | 1u << load_off::kNone;
constexpr uint32_t kStoreSources = 0xFFu & ~(1u << store_src::kUnknown);

constexpr Field kSourceFields[] = {Field::Mul0Src0, Field::Mul0Src1, Field::Mul1Src0, Field::Mul1Src1, Field::Acc0Src0, Field::Acc0Src1,
                                   Field::Acc1Src0, Field::Acc1Src1, Field::ComplexSrc, Field::PassSrc};
// Where source 22 is `ident` (11.3): the src1 position of a multiplier or an accumulator.
constexpr bool ident_position(Field field) {
  return field == Field::Mul0Src1 || field == Field::Mul1Src1 || field == Field::Acc0Src1 || field == Field::Acc1Src1;
}
constexpr Field kStoreFields[4] = {Field::Store0SrcX, Field::Store0SrcY, Field::Store1SrcZ, Field::Store1SrcW};

// How far back a source reaches through the pipeline: 0 (none), 1 or 2.
uint32_t reach(Field field, uint32_t source) {
  if (source >= src::kP1Acc0 && source <= src::kP1Pass) return 1;
  if (source >= src::kP1AttribX) return 1;
  if (source >= src::kP2Pass && source <= src::kP2Mul1) return 2;
  if (source == src::kP1Complex && !ident_position(field)) return 1;
  return 0;
}

// Whether the unit a store component selects does something in the instruction.
bool unit_active(const GpInstruction& i, uint32_t store) {
  switch (store) {
    case store_src::kAcc0: return i.get(Field::Acc0Src0) != src::kUnused;
    case store_src::kAcc1: return i.get(Field::Acc1Src0) != src::kUnused;
    case store_src::kMul0: return i.get(Field::Mul0Src0) != src::kUnused;
    case store_src::kMul1: return i.get(Field::Mul1Src0) != src::kUnused;
    case store_src::kPass: return i.get(Field::PassSrc) != src::kUnused;
    case store_src::kComplex: return (kComplexResults >> i.get(Field::ComplexOp) & 1u) != 0 && i.get(Field::ComplexSrc) != src::kUnused;
  }
  return true;
}

bool stores_register(const GpInstruction& i) {
  const bool store0 = (i.get(Field::Store0SrcX) != store_src::kNone || i.get(Field::Store0SrcY) != store_src::kNone) && !i.get(Field::Store0Varying) &&
                      !i.get(Field::Store0Temporary);
  const bool store1 = (i.get(Field::Store1SrcZ) != store_src::kNone || i.get(Field::Store1SrcW) != store_src::kNone) && !i.get(Field::Store1Varying) &&
                      !i.get(Field::Store1Temporary);
  return store0 || store1;
}

GpProgramError check_fields(const GpInstruction& i) {
  for (const Field field : kSourceFields) {
    const uint32_t s = i.get(field);
    if (s >= src::kUnknown0 && s <= src::kUnknown3) [[unlikely]] return GpProgramError::UnknownSource;
  }
  bool ok = (kAccOps >> i.get(Field::AccOp) & 1u) != 0;
  ok &= (kMulOps >> i.get(Field::MulOp) & 1u) != 0;
  ok &= (kPassOps >> i.get(Field::PassOp) & 1u) != 0;
  ok &= (kComplexOps >> i.get(Field::ComplexOp) & 1u) != 0;
  ok &= (kLoadOffsets >> i.get(Field::LoadOffset) & 1u) != 0;
  for (const Field field : kStoreFields) ok &= (kStoreSources >> i.get(field) & 1u) != 0;
  if (!ok) [[unlikely]] return GpProgramError::UnknownOpcode;
  const uint32_t unknown = i.get(Field::Unknown1);
  if (unknown != 0 && unknown != kGpUnknown1TempStore && unknown != kGpUnknown1Branch) [[unlikely]] return GpProgramError::UnknownField;
  return GpProgramError::None;
}

}  // namespace

GpInstruction GpInstruction::empty() {
  GpInstruction i;
  for (const Field field : kSourceFields) i.value_[index_of(field)] = src::kUnused;
  for (const Field field : kStoreFields) i.value_[index_of(field)] = store_src::kNone;
  i.value_[index_of(Field::LoadOffset)] = load_off::kNone;
  i.value_[index_of(Field::PassOp)] = pass_op::kPass;
  i.value_[index_of(Field::ComplexOp)] = complex_op::kNop;
  return i;
}

GpInstruction GpInstruction::decode(const uint32_t words[kGpInstructionWords]) {
  GpInstruction i;
  for (uint32_t f = 0; f < gp_isa::kFieldCount; ++f) i.value_[f] = static_cast<uint16_t>(extract(words, gp_isa::kLayout[f].bit, gp_isa::kLayout[f].width));
  return i;
}

bool GpInstruction::set(Field field, uint32_t value) {
  const uint32_t f = index_of(field);
  if (f >= gp_isa::kFieldCount || value >= (1u << gp_isa::kLayout[f].width)) [[unlikely]] return false;
  value_[f] = static_cast<uint16_t>(value);
  return true;
}

void GpInstruction::encode(uint32_t out[kGpInstructionWords]) const {
  for (uint32_t w = 0; w < kGpInstructionWords; ++w) out[w] = 0;
  for (uint32_t f = 0; f < gp_isa::kFieldCount; ++f) insert(out, gp_isa::kLayout[f].bit, gp_isa::kLayout[f].width, value_[f]);
}

bool GpInstruction::set_branch(uint32_t target) {
  if (target >= kGpMaxInstructions) [[unlikely]] return false;
  value_[index_of(Field::Branch)] = 1;
  value_[index_of(Field::Unknown1)] = kGpUnknown1Branch;
  value_[index_of(Field::BranchTarget)] = static_cast<uint16_t>(target & 0xFF);
  value_[index_of(Field::BranchTargetLo)] = target < 256 ? 1 : 0;
  return true;
}

bool GpInstruction::operator==(const GpInstruction& other) const {
  for (uint32_t f = 0; f < gp_isa::kFieldCount; ++f)
    if (value_[f] != other.value_[f]) return false;
  return true;
}

const char* gp_program_error_name(GpProgramError error) {
  switch (error) {
    case GpProgramError::None: return "none";
    case GpProgramError::Size: return "not 1 to 512 whole instructions";
    case GpProgramError::UnknownSource: return "an unknown source (8-11)";
    case GpProgramError::UnknownOpcode: return "an unknown opcode";
    case GpProgramError::UnknownField: return "an unknown value in unknown_1";
    case GpProgramError::NoPrevious: return "a pipeline source reaching before its block";
    case GpProgramError::NoComplexResult: return "the previous complex result used where there is none";
    case GpProgramError::StoreOfIdleUnit: return "a store of a unit that does nothing";
    case GpProgramError::StoreOfComplex1: return "the complex1 result stored directly";
    case GpProgramError::TemporaryStore: return "a temporary store without its address setup";
    case GpProgramError::BranchTarget: return "a bad branch";
    case GpProgramError::LoadAddressTooSoon: return "a load through an address register set fewer than four instructions before";
    case GpProgramError::StoreAtBlockEnd: return "a register store in the last two instructions of a block";
  }
  return "?";
}

bool check_gp_program(ArrayView<const uint32_t> code, GpProgramIssue* issue) {
  *issue = GpProgramIssue{};
  auto fail = [issue](GpProgramError error, uint32_t index) {
    issue->error = error;
    issue->index = index;
    return false;
  };
  if (code.empty() || code.size() % kGpInstructionWords != 0 || code.size() / kGpInstructionWords > kGpMaxInstructions) [[unlikely]] return fail(GpProgramError::Size, 0);
  const uint32_t count = static_cast<uint32_t>(code.size() / kGpInstructionWords);
  auto at = [&code](uint32_t index) {
    uint32_t words[kGpInstructionWords];
    for (uint32_t w = 0; w < kGpInstructionWords; ++w) words[w] = code[index * kGpInstructionWords + w];
    return GpInstruction::decode(words);
  };
  // Pass 1: every instruction by itself, and where the blocks start (bit set: instruction i starts a block).
  uint32_t block_start[kGpMaxInstructions / 32] = {};
  block_start[0] = 1;
  for (uint32_t i = 0; i < count; ++i) {
    const GpInstruction instruction = at(i);
    const GpProgramError fields = check_fields(instruction);
    if (fields != GpProgramError::None) [[unlikely]] return fail(fields, i);
    if (instruction.branches()) {
      const uint32_t target = instruction.branch_target();
      if (target >= count || instruction.get(Field::Unknown1) != kGpUnknown1Branch) [[unlikely]] return fail(GpProgramError::BranchTarget, i);
      block_start[target >> 5] |= 1u << (target & 31);
      if (i + 1 < count) block_start[(i + 1) >> 5] |= 1u << ((i + 1) & 31);
    }
  }
  auto starts_block = [&block_start](uint32_t i) { return (block_start[i >> 5] >> (i & 31) & 1u) != 0; };
  // Pass 2: the rules between instructions.
  // When each load address register (0-2) was last set in the current block (the instruction index + 1; 0: not in this block).
  uint32_t address_set[3] = {};
  uint32_t previous_complex = complex_op::kNop;
  for (uint32_t i = 0; i < count; ++i) {
    const GpInstruction instruction = at(i);
    const bool first_of_block = starts_block(i);
    const bool second_of_block = !first_of_block && i > 0 && starts_block(i - 1);
    if (first_of_block) address_set[0] = address_set[1] = address_set[2] = 0;
    for (const Field field : kSourceFields) {
      const uint32_t source = instruction.get(field);
      const uint32_t back = reach(field, source);
      if ((back >= 1 && first_of_block) || (back == 2 && second_of_block)) [[unlikely]] return fail(GpProgramError::NoPrevious, i);
      if (source == src::kP1Complex && !ident_position(field) && (kComplexResults >> previous_complex & 1u) == 0) [[unlikely]]
        return fail(GpProgramError::NoComplexResult, i);
    }
    for (const Field field : kStoreFields) {
      const uint32_t store = instruction.get(field);
      if (store == store_src::kNone) continue;
      if (!unit_active(instruction, store)) [[unlikely]] return fail(GpProgramError::StoreOfIdleUnit, i);
      if (store == store_src::kMul0 && instruction.get(Field::MulOp) == mul_op::kComplex1) [[unlikely]] return fail(GpProgramError::StoreOfComplex1, i);
    }
    const uint32_t complex = instruction.get(Field::ComplexOp);
    for (uint32_t s = 0; s < 2; ++s) {
      const Field temporary = s == 0 ? Field::Store0Temporary : Field::Store1Temporary;
      const Field address = s == 0 ? Field::Store0Addr : Field::Store1Addr;
      if (!instruction.get(temporary)) continue;
      const bool address_set_here = complex == complex_op::kTempStoreAddr || complex == kGpComplexSetBothAddresses;
      if (instruction.get(Field::Unknown1) != kGpUnknown1TempStore || instruction.get(address) != 0 || !address_set_here) [[unlikely]]
        return fail(GpProgramError::TemporaryStore, i);
    }
    // A memory load through address register k: at least four instructions after the op that set it (when that op is in this block).
    const uint32_t offset = instruction.get(Field::LoadOffset);
    if (offset >= load_off::kLdAddr0 && offset <= load_off::kLdAddr2) {
      const uint32_t set = address_set[offset - load_off::kLdAddr0];
      if (set != 0 && i - (set - 1) < 4) [[unlikely]] return fail(GpProgramError::LoadAddressTooSoon, i);
    }
    if (complex >= complex_op::kTempLoadAddr0 && complex <= complex_op::kTempLoadAddr2) address_set[complex - complex_op::kTempLoadAddr0] = i + 1;
    if (complex == kGpComplexSetBothAddresses) address_set[0] = i + 1;
    // No register store in the last two instructions of a block.
    const bool last_two = i + 2 >= count || starts_block(i + 1) || starts_block(i + 2) || instruction.branches() || at(i + 1).branches();
    if (last_two && stores_register(instruction)) [[unlikely]] return fail(GpProgramError::StoreAtBlockEnd, i);
    previous_complex = complex;
  }
  return true;
}

}  // namespace hardware::mali_utgard
