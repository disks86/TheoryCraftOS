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

// The PP (fragment shader) instruction set of Mali Utgard (docs/Hardware/Arm/MaliUtgard.md 11.4, MaliUtgard.ShaderIsa.md): variable-length
// instructions of a 32-bit control word followed by the fields its `fields` bits name, packed bit-contiguously in slot order and padded to a whole
// word. The layouts of the control word and of every form of every field are generated into MaliUtgardPpIsaFields.hpp; a PpInstruction holds the
// bits of each present slot, so that the forms of one slot (VaryingImm/VaryingReg, TempWrite/FbRead, CombineScalar/CombineVector, Branch/Discard)
// are views of the same bits as in the document's unions. encode() computes `count` and `fields`; decode() and encode() are exact inverses.
//
//   PpInstruction mov;                                                          // $0 = $1 through the vec4 multiplier
//   bool ok = mov.set(pp_isa::Vec4Mul::Field::Op, pp_isa::vec4_mul_op::kMov);   // marks the slot present
//   ok &= mov.set(pp_isa::Vec4Mul::Field::Arg0Source, 1) && mov.set(pp_isa::Vec4Mul::Field::Arg0Swizzle, 0xE4) && mov.set(pp_isa::Vec4Mul::Field::Mask, 0xF);
//   PpInstruction program[] = {mov};
//   ok &= link_pp_program(program, {});                                          // next_count, prefetch, stop, branch offsets
//   ok &= encode_pp_program(program, out);  PpProgramIssue issue; ok &= check_pp_program(out, &issue);
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPpIsaFields.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_utgard {

// A slot holds at most 73 bits (the branch field).
inline constexpr uint32_t kPpSlotWords = 3;
// The longest instruction: every field present (557 bits) after the control word.
inline constexpr uint32_t kPpMaxInstructionWords = 1 + (pp_isa::kAllSlotBits + 31) / 32;
static_assert(kPpMaxInstructionWords < 32, "count is a 5-bit field");
// Sampler unknown_2: bit 42 ("reset texture summation") 1, bit 43 ("ignore texture unit output") 0 (GX525 erratum 650468; anything else requests
// the shader-driven texture prefetch that can hang the PP).
inline constexpr uint32_t kPpSamplerUnknown2 = 0x39001;
// The varying field's imm-form offset_vector when no register is added to the index.
inline constexpr uint32_t kPpVaryingNoOffset = 0xF;
// TempWrite slot: bits 1-5 of the fb_read form are 7 for a framebuffer read; the temp_write form's dest is 3.
inline constexpr uint32_t kPpFramebufferReadMarker = 7;
inline constexpr uint32_t kPpTempWriteDest = 3;
// The branch target is a signed 27-bit word offset.
inline constexpr int32_t kPpBranchTargetMin = -(1 << 26), kPpBranchTargetMax = (1 << 26) - 1;

// The varying field's 4-bit source code, source_type x 4 + perspective (11.4).
namespace pp_varying_source {
inline constexpr uint32_t kVarying = 0, kVaryingDivideZ = 2, kVaryingDivideW = 3;   // imm form
inline constexpr uint32_t kRegister = 4, kRegisterDivideZ = 6, kRegisterDivideW = 7;   // register form (texture coordinates from a register)
inline constexpr uint32_t kCubeVarying = 8;    // imm form
inline constexpr uint32_t kCubeRegister = 9;   // register form
inline constexpr uint32_t kNormalize = 10;     // register form
inline constexpr uint32_t kFragCoord = 11, kPointCoord = 12, kFrontFacing = 13;   // imm form
}  // namespace pp_varying_source

enum class PpDecodeError : uint8_t {
  None,
  Truncated,   // no control word, or fewer words than its count
  Count,       // count is not 1 + the present fields' words
  Padding,     // a bit after the fields, inside the last word, is set
};

class PpInstruction {
 public:
  using Slot = pp_isa::Slot;
  // No field, control word 0.
  PpInstruction() = default;

  bool has(Slot slot) const { return (present_ >> static_cast<uint32_t>(slot) & 1u) != 0; }
  uint32_t present() const { return present_; }
  // Marks the slot present with every bit 0, except the sampler (unknown_2 = kPpSamplerUnknown2) and the temporary write (dest = 3), whose
  // Mesa values make the empty field a valid one. A slot already present is left as it is.
  void add(Slot slot);
  // Absent again, its bits cleared.
  void remove(Slot slot);

  // A field of one form of a slot (or of the control word: pp_isa::Ctrl). get() of an absent slot is 0; set() marks the slot present and is false
  // (nothing changed) when the value does not fit.
  template <class F>
  uint32_t get(F field) const {
    return read(pp_isa::slot_of(field), pp_isa::layout_of(field));
  }
  template <class F>
  [[nodiscard]] bool set(F field, uint32_t value) {
    return write(pp_isa::slot_of(field), pp_isa::layout_of(field), value);
  }

  // The branch form's signed target in words, relative to the start of this instruction; set_branch() writes the target, `next_count` and the
  // three conditions with both sources (unconditional: all three, sources 0), and is false for a target outside 27 bits or a next_count outside 5.
  int32_t branch_target() const;
  [[nodiscard]] bool set_branch(int32_t target, uint32_t next_count, uint32_t arg0, uint32_t arg1, bool lt, bool eq, bool gt);
  [[nodiscard]] bool set_unconditional_branch(int32_t target, uint32_t next_count) { return set_branch(target, next_count, 0, 0, true, true, true); }
  void set_discard();
  bool is_discard() const;
  // Which form the bits of a slot are (11.4): the varying field's register form (source codes 4-7, 9, 10), a framebuffer read in the TempWrite slot,
  // the combiner's vector form (dest_vec = src_vec = 1).
  bool varying_register_form() const;
  uint32_t varying_source() const;
  bool is_framebuffer_read() const;
  bool combine_vector_form() const;

  // Constant 0 or 1: four float16 values. False for `which` > 1 or more than four values (the rest are 0).
  [[nodiscard]] bool set_constant(uint32_t which, ArrayView<const uint16_t> halves);
  uint16_t constant(uint32_t which, uint32_t component) const;

  // The present fields' bits, and the instruction's length in words (control word included): what encode() writes into `count`.
  uint32_t field_bits() const;
  uint32_t words() const { return 1 + (field_bits() + 31) / 32; }

  // Writes words() words; false (nothing written) when `out` is shorter.
  [[nodiscard]] bool encode(ArrayView<uint32_t> out) const;
  // The instruction at the start of `code`.
  [[nodiscard]] static PpDecodeError decode(ArrayView<const uint32_t> code, PpInstruction* out);

  bool operator==(const PpInstruction& other) const;

 private:
  uint32_t read(uint32_t slot, pp_isa::FieldLayout layout) const;
  bool write(uint32_t slot, pp_isa::FieldLayout layout, uint32_t value);

  uint32_t control_ = 0;   // count and fields are recomputed by encode()
  uint16_t present_ = 0;
  uint32_t bits_[pp_isa::kSlotCount][kPpSlotWords] = {};   // absent slots stay 0
};

enum class PpProgramError : uint8_t {
  None,
  Empty,              // no instruction
  Truncated,          // an instruction runs past the end of the code
  Count,              // count is not 1 + the present fields' words
  Padding,            // a set bit after the fields
  ControlUnknown,     // control word bits 31:26 not 0
  Link,               // next_count is not the next instruction's length (0 for the last), or prefetch is not set exactly when it is valid
  Stop,               // stop missing on the last instruction, or set before it
  Sync,               // a texture load or a dFdx/dFdy without sync
  SamplerPrefetch,    // sampler unknown_2 not 0x39001 (GX525 erratum 650468: the texture prefetch request can hang the PP)
  UnknownField,       // a field Mesa writes as a fixed value holds another
  UnknownOpcode,      // an opcode, sampler type, uniform source or alignment the document does not define
  UnknownSource,      // a varying source code the document does not define (1, 5, 14, 15)
  MissingConstant,    // register 12 or 13 read in an instruction without constant 0 or 1
  MissingMultiplier,  // mul_in without the multiplier, a select without the scalar multiplier (its condition), or an unwritten scalar product that goes nowhere
  BranchTarget,       // a branch outside the program, not to an instruction's start, or whose next_count is not that instruction's length
};
const char* pp_program_error_name(PpProgramError error);

struct PpProgramIssue {
  PpProgramError error = PpProgramError::None;
  uint32_t index = 0;    // the instruction
  uint32_t offset = 0;   // its first word
};

// The rules of 11.4 that the code shows on its own (the program a compiler or a client hands over, checked before it reaches the hardware). False
// with the first problem in `issue`.
[[nodiscard]] bool check_pp_program(ArrayView<const uint32_t> code, PpProgramIssue* issue);

// The length of the first instruction, which the RSW carries (control word & 0x1F); 0 for empty code.
uint32_t pp_first_instruction_words(ArrayView<const uint32_t> code);

// A program in array order. link_pp_program() sets each control word's next_count and prefetch from the next instruction (0 and clear for the last),
// stop on the last instruction only, and for every instruction whose `branch_to` entry is not kPpNoBranch the branch field's target (in words from
// that instruction) and next_count (the target's length). `branch_to` is empty or one entry per instruction. False (the program unchanged) when a
// target index is outside the program, its instruction has no branch field or is a discard, or the program is empty.
inline constexpr uint32_t kPpNoBranch = 0xFFFFFFFFu;
[[nodiscard]] bool link_pp_program(ArrayView<PpInstruction> program, ArrayView<const uint32_t> branch_to);
uint32_t pp_program_words(ArrayView<const PpInstruction> program);
// Writes pp_program_words() words; false (nothing written) when `out` is shorter.
[[nodiscard]] bool encode_pp_program(ArrayView<const PpInstruction> program, ArrayView<uint32_t> out);

}  // namespace hardware::mali_utgard
