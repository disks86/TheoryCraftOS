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

// The scheduler that fills the scheduling information of NVIDIA shader code (docs/Hardware/Nvidia/ShaderIsa.md 6.3, 6.6, 16), from
// Kepler on. It takes the program as one SchedInstr per instruction, split into basic blocks in layout order, and returns the instruction
// order with the NOPs and TEXDEPBARs it inserted and, for every entry, the stall and (from Maxwell) the control fields:
//
//   1. variable-latency instructions get a write scoreboard if a later instruction reads or overwrites their destination, and a read
//      scoreboard if a later one overwrites a source ("later" includes everything when a loop can bring control back); six scoreboards,
//      the oldest freed when all are busy by making the current instruction wait on it;
//   2. every instruction waits on the scoreboards guarding the registers it reads (its guard included) or writes; branches, SYNC, BRK,
//      CONT and EXIT wait on all of them; an instruction that waits on a scoreboard set by the instruction just before it gets two cycles
//      (a barrier takes one cycle to be set);
//   3. stall counts from the fixed latencies of the generation (LatencyModel), by a forward pass over each block whose entry state is the
//      merge of what its predecessors leave pending, iterated over loops until it no longer changes; a wait the predecessors leave is paid
//      with a NOP at the start of the block; stalls above the field's maximum (15, or 32 on Kepler) are split into NOPs;
//   4. a NOP with stall 2 after every instruction with an execution latency above one cycle (Maxwell and later, not after TTUMACROFUSE),
//      and the yield bit on BAR, BSYNC and NANOSLEEP;
//   5. Kepler: no scoreboards; TEXDEPBAR n before the first use of a texture result, n the largest count that still covers it and at most
//      62, TEXDEPBAR 0 before a block is left with texture results outstanding; on SM 3.0 MEMBAR waits for every predicate and carry write.
//
// The serial mode of 6.6 (NAK's debugging scheme) is selectable: per block, BAR, BCLEAR, BSSY and BSYNC only yield, branches wait on all six
// scoreboards, every other instruction waits on the scoreboards used before it and sets write scoreboard 0 when it has a destination and read
// scoreboard 1 when it has sources or a guard. The scoreboards used are carried into a block reached by falling through.
//
// Reentrant: the working state is allocated from `allocator` and freed before the call returns; nothing is kept between calls. On any error
// both output lists are left empty.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaFraming.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSchedIr.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_isa {

inline constexpr uint32_t kNoBlock = 0xffffffffu;

// A basic block: `count` instructions from `first`, and the blocks control can go to next (the fall-through block included), kNoBlock for
// none. Blocks are given in layout order and cover the program without gaps.
struct SchedBlock {
  uint32_t first = 0;
  uint32_t count = 0;
  uint32_t successors[2] = {kNoBlock, kNoBlock};
};

enum class ScheduleMode : uint8_t { Normal, Serial };

enum class ScheduleError : uint8_t {
  None,
  NotScheduled,   // NV50 and Fermi encode no scheduling information
  BadProgram,     // blocks that do not cover the program, a successor out of range, a register outside its file
  OutOfMemory,
};

struct ScheduledInstr {
  static constexpr uint32_t kNop = 0xffffffffu, kTexDepBar = 0xfffffffeu;
  uint32_t instruction = kNop;   // index into the program, or an inserted NOP / TEXDEPBAR
  uint8_t stall = 1;             // cycles before the next instruction issues (1-32 on Kepler, 1-15 from Maxwell; also in control.stall)
  uint8_t texdepbar = 0;         // TEXDEPBAR n
  ControlFields control;         // Maxwell and later: what the control word or the instruction carries
};

[[nodiscard]] ScheduleError schedule_program(const Generation& generation, ArrayView<const SchedInstr> program, ArrayView<const SchedBlock> blocks,
                                             ScheduleMode mode, allocators::IAllocator& allocator, List<ScheduledInstr>& out,
                                             List<uint32_t>& block_starts);

// The Kepler scheduling byte of an entry: 0xc2 for TEXDEPBAR, 0x00 (long wait) for SYNC, otherwise the stall in the 0x20 form, or the 0x40
// form for an attribute store. False for a stall the byte cannot hold or an instruction index outside `program`.
[[nodiscard]] bool kepler_schedule_byte(const ScheduledInstr& entry, ArrayView<const SchedInstr> program, uint8_t* out);

}  // namespace hardware::nv_isa
