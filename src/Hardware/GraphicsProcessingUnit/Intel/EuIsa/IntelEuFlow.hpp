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

// Structured control flow (docs/Hardware/Intel/ExecutionUnitIsa.md 11.6, 11.6.1, 11.6.2, 11.7; checklist items E1 to E4 and E6).
//
// A code generator writes IF, ELSE, ENDIF, DO, WHILE, BREAK, CONTINUE and HALT in program order without offsets; link_control_flow matches
// the blocks and fills in what each generation needs:
//
//   - Gen7 and later: JIP and UIP in bytes per the table of 11.6 (end of block, the loop's WHILE, the halt target).
//   - Gen8 and Gen9: Wa_220160235, a NOP before the ENDIF of every IF that has an ELSE, the ELSE with branch control set and its JIP on the
//     NOP (11.6, section 16).
//   - Gen6: the single jump count of IF, ELSE, ENDIF and WHILE; JIP and UIP of BREAK, CONTINUE and HALT (11.6.1).
//   - Gen4 and Gen5: jump and pop counts of the mask stacks, IF without ELSE rewritten to IFF, DO emitted, thread control "switch" on IF,
//     IFF, ELSE and ENDIF; or, in single program flow mode, the IP arithmetic that replaces them (11.6.2).
//
// DO marks the start of a loop. Generations without a DO instruction (Gen6 and later) drop it. Offsets assume uncompacted 16-byte
// instructions; compaction moves them afterwards (checklist item I4).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInstruction.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_eu {

enum class FlowStatus : uint8_t {
  Ok,
  Unbalanced,      // ELSE or ENDIF without IF, two ELSEs, WHILE without DO, BREAK or CONTINUE outside a loop, a block left open
  Unstructured,    // GOTO, JOIN, JMPI, CALL, CALLA, RET, BRD, BRC: their targets are the caller's, not a block's
  BadHaltTarget,   // HALT without a halt target, a target that is not a HALT, or HALT where the generation has no rule for it
  NotInSpf,        // single program flow (Gen4/5) has IP arithmetic for IF, ELSE, ENDIF, DO and WHILE only
  OffsetTooFar,    // a jump the generation's field cannot hold
  OutOfMemory,
};

const char* flow_status_name(FlowStatus status);

struct FlowOptions {
  // Gen4 and Gen5 "single program flow": flow control by writing ip (11.6.2). Refused on other generations.
  bool single_program_flow = false;
  // The final HALT, the join point of every other HALT (11.6), as an index into the input. ~0u when the program has no HALT.
  uint32_t halt_target = ~0u;
};

// Links the flow control of `code` into `out`. new_index[i] is the position in `out` where input instruction i's code starts (a NOP of the
// ELSE workaround precedes its ENDIF and a dropped DO maps to the instruction after it), so a caller can carry its own references across.
[[nodiscard]] FlowStatus link_control_flow(const DeviceTraits& device, ArrayView<const Instruction> code, allocators::IAllocator& allocator,
                                           List<Instruction>& out, List<uint32_t>& new_index, const FlowOptions& options = {});

// Whether Wa_220160235 applies: Gen8 and Gen9 (11.6).
inline bool needs_else_workaround(Generation g) { return g == Generation::Gen8 || g == Generation::Gen9; }

// The live-channel mask (11.7 fact 1): `MOV (1) f, 0` with NoMask, then a CMP.z of r0.0 with itself under normal masking, which sets the
// flag bit of every channel that is live. `flag_nr`.`flag_subnr` names the flag subregister; `exec_size` is the dispatch width. Empty when
// the flag or the width does not exist on the generation (a 32-wide mask needs a whole flag register: flag_subnr 0).
struct LiveChannelSequence {
  Instruction clear, compare;
};
[[nodiscard]] Optional<LiveChannelSequence> live_channel_mask(const DeviceTraits& device, uint8_t flag_nr, uint8_t flag_subnr, uint8_t exec_size);

}  // namespace hardware::intel_eu
