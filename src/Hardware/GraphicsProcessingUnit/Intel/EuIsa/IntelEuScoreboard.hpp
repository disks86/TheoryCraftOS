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

// The software scoreboard of Gen12 and later (docs/Hardware/Intel/ExecutionUnitIsa.md section 11.9; checklist items F1 to F3): the SWSB
// field of every instruction in its logical form and its 8-bit (Gen12, Gen12.5) and 10-bit (Xe2 and later) encodings, the pipe an
// instruction executes in, and the pass that fills in the field for a whole program. Instruction::swsb holds the encoded field;
// encode_swsb and decode_swsb convert.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInstruction.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_eu {

// The in-order pipes (3.4, 11.9.2). None: an unordered instruction, or, in a RegDist of Gen12.0 (one pipe) and in a combined
// RegDist + SBID form of Gen12 and Gen12.5, "the implicit pipe" (the instruction's inferred pipe; all pipes for a SEND). In a combined form
// of Xe2 and later None means the instruction's own pipe.
enum class Pipe : uint8_t { None, All, Float, Int, Long, Math, Scalar };

enum class SbidMode : uint8_t {
  None,
  Set,   // allocate the token (unordered instructions only)
  Dst,   // wait until the token's instruction has written its destination
  Src,   // wait until the token's instruction has read its sources
  Inc,   // Xe3P SBID counter on a SEND ($n.inc)
};

struct Swsb {
  uint8_t regdist = 0;        // 1 to 7; 0 for none
  Pipe pipe = Pipe::None;
  uint8_t sbid = 0;           // token: 16 before Xe3, 32 from Xe3
  SbidMode mode = SbidMode::None;
  bool no_acc_sb_set = false; // Xe2 and later special token 0x0f0 ({NoAccSBSet}); the whole field
  constexpr bool operator==(const Swsb&) const = default;
};

inline constexpr Swsb swsb_regdist(uint8_t distance, Pipe pipe) { return Swsb{distance, pipe, 0, SbidMode::None, false}; }
inline constexpr Swsb swsb_token(SbidMode mode, uint8_t sbid) { return Swsb{0, Pipe::None, sbid, mode, false}; }

// What the combined forms mean depends on the kind of instruction that carries the field (11.9.1).
enum class SwsbClass : uint8_t { Ordered, Unordered, Send, Dpas };

// Unordered instructions (11.9): the SEND family, MATH before Xe2, DPAS, and on devices that run 64-bit floats in the math pipe any
// instruction with a DF operand.
bool is_unordered(const DeviceTraits& device, const Instruction& inst);
SwsbClass swsb_class(const DeviceTraits& device, const Instruction& inst);

// The field value of `swsb` on `g` for an instruction of class `cls`; empty when the generation cannot express it (no scoreboard before
// Gen12, a pipe the generation lacks, a token beyond the generation's count, SET on an ordered instruction, a DST or SRC wait on an Xe2
// SEND (11.9.3 rule 6), a combined form the class does not have).
[[nodiscard]] Optional<uint16_t> encode_swsb(Generation g, const Swsb& swsb, SwsbClass cls);
// The inverse; empty for a reserved value. encode_swsb(decode_swsb(v)) == v for every value it accepts.
[[nodiscard]] Optional<Swsb> decode_swsb(Generation g, uint16_t field, SwsbClass cls);

// The pipe `inst` executes in (11.9.2): None for unordered instructions and before Gen12; All (the single pipe) on Gen12.0.
Pipe execution_pipe(const DeviceTraits& device, const Instruction& inst);
// Gen12.5: the pipe of the RegDist in a combined RegDist + SBID form, inferred from the instruction's sources (long if a source is 64-bit,
// integer if a source is an integer, float otherwise; None for the SEND family) (11.9.2).
Pipe combined_inferred_pipe(const DeviceTraits& device, const Instruction& inst);

// --- The scoreboard pass (11.9.3) ------------------------------------------------------------------------------------------------------

// A basic block of the input: instructions [first, first + count), and the blocks control may continue in (the next block for a fall
// through, the target of a branch; a back edge names an earlier block). Blocks are given in program order and cover the program.
struct ScoreboardBlock {
  uint32_t first = 0, count = 0;
  uint32_t successors[2] = {0, 0};
  uint8_t successor_count = 0;
};

enum class ScoreboardStatus : uint8_t {
  Ok,
  NoScoreboard,     // the generation has no software scoreboard (before Gen12)
  BadBlocks,        // blocks out of order, overlapping, not covering the program, or a successor out of range
  OutOfMemory,
  Unencodable,      // an instruction whose field the pass cannot write (a SWSB the generation cannot express)
};

struct ScoreboardOptions {
  bool sync_before_eot = false;   // put SYNC.allwr before an end-of-thread SEND while tokens are outstanding (11.9.3 rule 8)
  // Section 16 (see scoreboard_workaround_options in IntelEuWorkarounds):
  bool eot_regdist_one = false;         // Wa_14013672992: the EOT SEND carries RegDist 1 against all pipes, its token waits go on SYNC.nop
  bool eot_writes_accumulator = false;  // Wa_14010017096: the EOT SEND counts as an implicit accumulator writer
  bool masked_waits_on_sync = false;    // Wa_1407528679: a masked instruction's waits go on separate NoMask SYNC.nop instructions
};

// Assigns the SWSB field of every instruction of `code` (replacing what it held) and inserts the SYNC.nop instructions that carry the
// dependencies an instruction's own field cannot hold (11.9.3 rules 1 to 9, with the accumulator hazard Wa_22012725308). `out` receives
// the new program; `new_index[i]` is the position of input instruction i in it, for the branch offset fix-up of the assembler. An empty
// `blocks` means one block. Registers are tracked per whole register (GRF), per flag register, per accumulator (acc0, acc1), a0 and s0;
// an indirect operand or a gather send counts as reading every GRF, and a SEND whose lengths are only known at run time as touching
// every register from its operand to the last.
[[nodiscard]] ScoreboardStatus assign_scoreboard(const DeviceTraits& device, ArrayView<const Instruction> code, ArrayView<const ScoreboardBlock> blocks,
                                                 allocators::IAllocator& allocator, List<Instruction>& out, List<uint32_t>& new_index,
                                                 const ScoreboardOptions& options = {});

}  // namespace hardware::intel_eu
