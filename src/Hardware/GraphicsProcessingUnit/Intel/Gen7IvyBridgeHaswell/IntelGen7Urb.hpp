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

// URB and push-constant allocation (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11, "URB and push constant allocation"):
// the document's allocation algorithm over the chip's entry limits, the push-constant split, and the commands that program both
// (3DSTATE_URB_VS/HS/DS/GS, 3DSTATE_PUSH_CONSTANT_ALLOC_VS/HS/DS/GS/PS) with the Ivy Bridge PIPE_CONTROLs around them.
//
// The URB is addressed in 8 KiB chunks; the push constants take the first chunks (16 KiB, 32 KiB on Haswell GT3).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7PipeControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_gen7 {

enum UrbStage : uint8_t { kUrbVs, kUrbHs, kUrbDs, kUrbGs, kUrbStageCount };
enum PushStage : uint8_t { kPushVs, kPushHs, kPushDs, kPushGs, kPushPs, kPushStageCount };

inline constexpr uint32_t kUrbChunkBytes = 8192;
inline constexpr uint32_t kUrbEntryUnitBytes = 64;
inline constexpr uint32_t kUrbMaxEntrySize = 512;   // 64-byte units: the 9-bit "entry size minus 1" field

// What the pipeline needs: which stages run, and each running stage's entry size in 64-byte units (from the shader's output layout).
struct UrbRequest {
  bool active[kUrbStageCount] = {true, false, false, false};
  uint16_t entry_size[kUrbStageCount] = {1, 1, 1, 1};
  uint32_t urb_kib = 0;   // the URB partition of the L3 configuration (l3_urb_kib)
};

// The result: start in 8 KiB chunks, entry count and entry size (64-byte units, at least 1) per stage, and the chunks each was given.
struct UrbAllocation {
  uint32_t start[kUrbStageCount] = {};
  uint32_t entries[kUrbStageCount] = {};
  uint32_t entry_size[kUrbStageCount] = {1, 1, 1, 1};
  uint32_t chunks[kUrbStageCount] = {};
};

// The algorithm of section 11 steps 1 to 7. BadArgument: VS not active, an active stage with entry size 0 or above 512, or a URB size
// that is not a whole number of chunks; NoSpace: the minimum entries of the active stages do not fit beside the push constants;
// Invalid: a start offset does not fit its field.
[[nodiscard]] intel_mem::MemStatus allocate_urb(const Gen7Variant& variant, const UrbRequest& request, UrbAllocation* out);

// Push-constant space per stage, in KiB.
struct PushConstantAllocation {
  uint8_t offset_kib[kPushStageCount] = {};
  uint8_t size_kib[kPushStageCount] = {};
};
// The push-constant space of the chip in KiB (16, Haswell GT3 32) and its granularity (1 KiB, Haswell GT3 2 KiB).
uint32_t push_constant_kib(const Gen7Variant& variant);
uint32_t push_constant_granularity_kib(const Gen7Variant& variant);
// The simple split of section 11: one fifth each (rounded down to the granularity) for VS, HS, DS and GS, the rest for PS.
PushConstantAllocation default_push_constants(const Gen7Variant& variant);
// BadArgument: a size or offset not a multiple of the granularity, a range past the end of the space or overlapping another, a value
// that does not fit its field.
[[nodiscard]] intel_mem::MemStatus check_push_constants(const Gen7Variant& variant, const PushConstantAllocation& allocation);

// Where the Ivy Bridge workaround PIPE_CONTROLs write their immediate (a dword nobody reads).
struct ScratchTarget {
  uint32_t address = 0;   // dword aligned
  bool ggtt = true;       // false: a PPGTT address (a batch of a process)
};

inline constexpr uint32_t kUrbSequenceMaxDwords = IntelGen7PipeControl::kMaxCommands * pc::kDwords + kUrbStageCount * 2;
inline constexpr uint32_t kPushSequenceMaxDwords = kPushStageCount * 2 + IntelGen7PipeControl::kMaxCommands * pc::kDwords;

// The Ivy Bridge PIPE_CONTROL that must precede 3DSTATE_URB_VS, 3DSTATE_CONSTANT_VS and 3DSTATE_VS (depth stall | write immediate);
// nothing on Bay Trail and Haswell.
[[nodiscard]] intel_mem::MemStatus emit_vs_state_workaround(intel_mem::IntelMemCommandWriter& writer, IntelGen7PipeControl& pipe_control,
                                                            const Gen7Variant& variant, const ScratchTarget& scratch);

// 3DSTATE_URB_VS, _HS, _DS, _GS (all four, in that order), preceded on Ivy Bridge by the workaround above. Nothing is written unless
// all of it fits (NoSpace); Invalid when a value does not fit its field.
[[nodiscard]] intel_mem::MemStatus emit_urb(intel_mem::IntelMemCommandWriter& writer, IntelGen7PipeControl& pipe_control,
                                            const Gen7Variant& variant, const UrbAllocation& allocation, const ScratchTarget& scratch);

// 3DSTATE_PUSH_CONSTANT_ALLOC_VS to _PS, followed on Ivy Bridge by a CS-stall PIPE_CONTROL with a write immediate. The constants of
// every stage must be re-emitted afterwards (3DSTATE_CONSTANT_xS). Checks the allocation first.
[[nodiscard]] intel_mem::MemStatus emit_push_constants(intel_mem::IntelMemCommandWriter& writer, IntelGen7PipeControl& pipe_control,
                                                       const Gen7Variant& variant, const PushConstantAllocation& allocation,
                                                       const ScratchTarget& scratch);

}  // namespace hardware::intel_gen7
