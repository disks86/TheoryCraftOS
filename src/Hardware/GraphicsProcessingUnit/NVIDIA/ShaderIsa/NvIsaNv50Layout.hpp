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

// NV50 (Tesla) program layout (docs/Hardware/Nvidia/ShaderIsa.md 6.1): which instructions take their 32-bit short form, where each one
// lands, which one carries the exit bit, and where an explicit EXIT folds into the instruction before it.
//
//   - Short forms come in pairs so that every long instruction stays 8-byte aligned. A short-capable instruction stays short only when
//     its neighbour in the pair is short-capable too; otherwise both are long ("its neighbour is lengthened too"). Pairs never cross a
//     basic block, so every block starts 8-byte aligned and its size is a multiple of 8.
//   - The exit and join flags exist only in the long form (bits 32 and 33), so an instruction carrying either is long.
//   - An explicit EXIT folds into the instruction before it in the same block when that instruction is not flow control, has no immediate
//     operand (the long immediate form puts 3 in bits 33:32, where the exit bit is) and is not predicated; the EXIT itself must not be
//     predicated (its condition would be lost) and must not start a block (a branch may target it). Otherwise it stays a long instruction
//     of its own with the exit bit.
//   - The last instruction of the program carries the exit bit. If it is not an EXIT and cannot carry the bit by the same rule, an EXIT is
//     appended.
//
// The encoder (E11) says which instructions have a short form; the layout says which form to write. Reentrant: lists come from the caller.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaScheduler.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_isa {

// What the layout needs to know of one instruction.
struct Nv50LayoutInstr {
  bool short_form = false;       // the encoder can write it in 32 bits (GPRs 0-63, all four lanes, no flags operand, ...)
  bool exit = false;             // an explicit EXIT
  bool join = false;             // carries the join flag (long only)
  bool flow = false;             // a flow-control instruction (BRA, CALL, RET, BREAK, JOINAT, PREBREAK, QUADON, ...)
  bool immediate = false;        // the long immediate form (bits 33:32 = 3)
  bool predicated = false;       // has a condition other than "always"
};

struct Nv50Placed {
  static constexpr uint32_t kAddedExit = 0xffffffffu;
  uint32_t instruction = kAddedExit;   // index into the program, or an EXIT the layout appended
  uint32_t offset = 0;                 // byte offset from the start of the code
  bool long_form = true;
  bool exit_bit = false;
};

enum class Nv50LayoutError : uint8_t {
  None,
  BadProgram,     // blocks that do not cover the program in order, an empty program
  OutOfMemory,
};

// Lays out `program` split into `blocks` (layout order, covering it without gaps; successors are not used). `out` gets the placed
// instructions in order (folded EXITs are dropped), `block_offsets` the byte offset of every block (an empty block starts where the next
// one does). On error both lists are left empty.
[[nodiscard]] Nv50LayoutError nv50_layout(ArrayView<const Nv50LayoutInstr> program, ArrayView<const SchedBlock> blocks, List<Nv50Placed>& out,
                                          List<uint32_t>& block_offsets);

// The size in bytes of the laid-out code: the end of the last instruction.
uint32_t nv50_code_size(ArrayView<const Nv50Placed> placed);

// The flags of a long instruction: exit at bit 32, join at bit 33. False for a short instruction, and for the exit bit on the long
// immediate form (33:32 = 3), which uses those bits.
[[nodiscard]] bool nv50_set_exit(InstructionBits& instruction);
[[nodiscard]] bool nv50_set_join(InstructionBits& instruction);

// The NV50 long flag (bit 0 of the first word): true for a 64-bit instruction word.
inline constexpr bool nv50_is_long(uint32_t first_word) { return (first_word & 1u) != 0; }

}  // namespace hardware::nv_isa
