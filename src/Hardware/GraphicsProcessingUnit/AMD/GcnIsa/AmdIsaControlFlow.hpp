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

// Divergent control flow (docs/Hardware/AMD/GcnShaderIsa.md 6.3): a branch whose condition differs between lanes is lowered to EXEC
// masking. An if saves EXEC with s_and_saveexec and the condition mask, skips the block with a uniform s_cbranch_execz when no lane is
// left, and restores EXEC with s_or at the end; an else takes the remaining lanes with s_andn2. A loop removes the lanes that leave it
// from EXEC and repeats while any lane is left, then restores EXEC. In wave32 every lane-mask instruction is the _b32 form on EXEC_LO,
// in wave64 the _b64 form on the EXEC pair; wave32 exists from GFX10 on.
//
// The helpers emit through an AmdIsaAssembler and report failures through it (NotOnTarget for a wave size the level lacks, BadOperand
// for a misaligned SGPR pair, FieldRange for too many breaks or a branch out of range).
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaAssembler.hpp"

namespace hardware::amd_isa {

struct DivergentIf {
  uint32_t saved = 0;              // the SGPR (wave32) or the first of the SGPR pair (wave64) holding EXEC before the if
  uint32_t skip = UINT32_MAX;      // the s_cbranch_execz to patch
  bool wave64 = true;
  bool in_else = false;
  bool open = false;
};

// s_and_saveexec saved, condition; s_cbranch_execz to the else part or the end. `condition` is the lane mask: an SGPR (pair) or VCC.
void begin_if(AmdIsaAssembler& code, bool wave64, const Operand& condition, uint32_t saved_sgpr, DivergentIf& block);
// The else part: the lanes of the saved mask that did not take the then part (s_andn2 exec, saved, exec), skipped when there are none.
void begin_else(AmdIsaAssembler& code, DivergentIf& block);
// The end: every lane of the saved mask runs again (s_or exec, exec, saved).
void end_if(AmdIsaAssembler& code, DivergentIf& block);

inline constexpr uint32_t kMaxLoopBreaks = 8;

struct DivergentLoop {
  uint32_t saved = 0;
  uint32_t head = 0;
  uint32_t breaks[kMaxLoopBreaks] = {};
  uint32_t break_count = 0;
  bool wave64 = true;
  bool open = false;
};

// s_mov saved, exec; the loop head (a branch target).
void begin_loop(AmdIsaAssembler& code, bool wave64, uint32_t saved_sgpr, DivergentLoop& loop);
// The lanes in `condition` leave the loop: s_andn2 exec, exec, condition; s_cbranch_execz to the loop's end when none is left.
void loop_break(AmdIsaAssembler& code, DivergentLoop& loop, const Operand& condition);
// s_cbranch_execnz back to the head; the exit (where the breaks go); s_mov exec, saved.
void end_loop(AmdIsaAssembler& code, DivergentLoop& loop);

}  // namespace hardware::amd_isa
