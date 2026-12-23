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

// The GP (vertex shader) instruction set of Mali Utgard (docs/Hardware/Arm/MaliUtgard.md 11.3, MaliUtgard.ShaderIsa.md): one 128-bit instruction per
// cycle, a program of at most 512. The instruction is its 39 fields (layout generated into MaliUtgardGpIsaFields.hpp); encode and decode are exact
// inverses, and check_gp_program() applies the rules of 11.3 that can be seen in the code alone, which the device or a compiler runs before a program
// reaches the hardware.
//
//   GpInstruction i = GpInstruction::empty();             // every unit idle as 11.3 says (sources 21, store_src 7, load_offset 7, pass 2/21)
//   i.set(Field::Mul0Src0, src::kAttribX); i.set(Field::Mul0Src1, src::kIdent); i.set(Field::MulOp, mul_op::kMul);   // mov through mul0
//   i.set(Field::Store0SrcX, store_src::kMul0); i.set(Field::Store0Varying, 1);
//   uint32_t words[4]; i.encode(words);
//   GpProgramIssue issue; if (!check_gp_program(code, &issue)) ...                  // issue.index, issue.error
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardGpIsaFields.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_utgard {

inline constexpr uint32_t kGpInstructionWords = 4;
inline constexpr uint32_t kGpMaxInstructions = 512;
// unknown_1 (bits 116-119): Mesa writes 12 with a temporary store and 13 with a branch (ShaderIsa.md).
inline constexpr uint32_t kGpUnknown1TempStore = 12, kGpUnknown1Branch = 13;
// Complex op 10: sets the temporary-store address register and the first load address register at once (11.3, from the limadriver wiki).
inline constexpr uint32_t kGpComplexSetBothAddresses = 10;

class GpInstruction {
 public:
  using Field = gp_isa::Field;
  // All fields 0.
  GpInstruction() = default;
  // Every unit idle (11.3 "Empty units"): sources 21, store_src 7, load_offset 7, pass_op 2 with pass_src 21, complex_src 21, the rest 0.
  static GpInstruction empty();
  static GpInstruction decode(const uint32_t words[kGpInstructionWords]);

  uint32_t get(Field field) const { return value_[static_cast<uint32_t>(field)]; }
  // False (nothing changed) when `value` does not fit the field.
  [[nodiscard]] bool set(Field field, uint32_t value);
  void encode(uint32_t out[kGpInstructionWords]) const;

  // 11.3 "Branch": branch = 1, unknown_1 = 13, the 9-bit absolute target (low 8 bits in branch_target, bit 8 inverted in branch_target_lo). False
  // for a target of 512 or more.
  [[nodiscard]] bool set_branch(uint32_t target);
  bool branches() const { return get(Field::Branch) != 0; }
  uint32_t branch_target() const { return (get(Field::BranchTargetLo) ? 0u : 256u) | get(Field::BranchTarget); }

  bool operator==(const GpInstruction& other) const;

 private:
  uint16_t value_[gp_isa::kFieldCount] = {};
};

enum class GpProgramError : uint8_t {
  None,
  Size,               // not a whole number of instructions, empty, or more than 512
  UnknownSource,      // a source of 8-11 (unknown in every source)
  UnknownOpcode,      // acc_op 3, mul_op 2/5-7, pass_op 0/1/3/7, complex_op not in 11.3, store_src 5, load_offset 0 or 4-6
  UnknownField,       // unknown_1 not 0, 12 or 13
  NoPrevious,         // a pipeline source (16-20, 22 outside the ident positions, 28-31: one back; 23-27: two back) reaching before the program or the block
  NoComplexResult,    // source 22 outside the ident positions, but the previous instruction's complex unit produced nothing
  StoreOfIdleUnit,    // a store component selects a unit that does nothing in that instruction
  StoreOfComplex1,    // the complex1 result stored directly (it takes two cycles: move it first)
  TemporaryStore,     // a temporary store without unknown_1 = 12, address 0 and complex op 12 (or 10) in the same instruction
  BranchTarget,       // a branch to an instruction past the end, or without unknown_1 = 13
  LoadAddressTooSoon, // a memory load through an address register set fewer than four instructions before
  StoreAtBlockEnd,    // a register store in the last two instructions of a block (the program's end, or a branch)
};
const char* gp_program_error_name(GpProgramError error);

struct GpProgramIssue {
  GpProgramError error = GpProgramError::None;
  uint32_t index = 0;   // the instruction
};

// The rules of 11.3 that the code shows on its own. Blocks start at instruction 0, at every branch target and after every branch; pipeline sources do
// not reach back across the start of a block (the instruction before it in the array is not the one that ran before it on every path), and the
// four-instruction rule of the load address registers is checked inside a block. False with the first problem in `issue`.
[[nodiscard]] bool check_gp_program(ArrayView<const uint32_t> code, GpProgramIssue* issue);

}  // namespace hardware::mali_utgard
