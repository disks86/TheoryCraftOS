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

// Whole Valhall (v9 to v14) and v15 programs as text: an assembler with labels and a disassembler that names branch targets.
//
//   // a comment runs to the end of the line
//   loop:
//     IADD_IMM.i32 r0, ^r0, #1
//     BRANCH.reconverge r0, @loop
//   done: NOP.end
//
// One instruction per line, in the form of MaliIsaText.hpp. A label is an identifier followed by a colon, alone on its line or in front of an
// instruction; a label at the end of the text names the end of the program. A label operand (BRANCH and BLEND offsets, ADR) is written `@name`
// instead of `#bytes`; `@r5` and `@sr` stay staging registers, so `sr` and `r<digits>` cannot be label names. The disassembler writes the labels
// L0, L1, ... in address order before each instruction a label operand reaches; an offset that lands outside the program or between instructions
// stays `#bytes`.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaText.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhallProgram.hpp"

namespace hardware::mali_isa::valhall {

enum class AssembleError : uint8_t {
  None,
  OutOfMemory,
  BadInstruction,   // the line does not assemble (AssembleStatus::parse says why)
  BadLabel,         // a label name that is not an identifier, or `sr` / `r<digits>`
  DuplicateLabel,
  UnknownLabel,
  LabelOperand,     // `@name` on an instruction without a label operand, or more than one
  OffsetRange,      // the distance to a label does not fit the instruction's offset field
  LineTooLong,
};
const char* assemble_error_name(AssembleError error);

struct AssembleStatus {
  AssembleError error = AssembleError::None;
  ParseError parse = ParseError::None;
  uint32_t line = 0;   // 1-based; 0 when the error is not on one line
};

// Assembles `text` into `out` (replacing its contents). Every item with a label operand gets its target; offsets are resolved.
[[nodiscard]] AssembleStatus assemble_program(const Codec& codec, uint8_t arch, allocators::IAllocator& allocator, StringView text,
                                              List<ProgramItem>& out);

// Writes the program as text, one line per instruction (indented by two spaces) and one per label. False when a word does not decode, memory ran
// out, or `out` overflowed.
[[nodiscard]] bool disassemble_program(const Codec& codec, uint8_t arch, allocators::IAllocator& allocator, ArrayView<const uint64_t> words,
                                       TextWriter& out);

}  // namespace hardware::mali_isa::valhall
