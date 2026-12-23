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

// The L3 partition and the URB of docs/Hardware/Intel/Gen9Skylake.md 11.1:
//
//  - the validated L3CNTLREG configurations (the multi-bank and the single-bank table), the way size, the register value, the choice
//    of the row closest to wanted weights, and the MI_LOAD_REGISTER_IMM that programs it (behind the idle flush when it changes);
//  - the URB size of a configuration and the allocation of the four vertex stages in 8 KiB chunks after the push-constant area, with
//    the 3DSTATE_URB_VS/HS/DS/GS packets (always the four together) and the five 3DSTATE_PUSH_CONSTANT_ALLOC_xS.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_skl {

inline constexpr uint32_t kL3Cntlreg = 0x7034;
// L3CNTLREG fields (11.1).
inline constexpr uint32_t kL3SlmEnable = 1u << 0;
inline constexpr uint32_t kL3UrbShift = 1;
inline constexpr uint32_t kL3RoShift = 11;
inline constexpr uint32_t kL3DcShift = 18;
inline constexpr uint32_t kL3AllShift = 25;
inline constexpr uint32_t kL3WayMask = 0x7F;

// One row of the tables of 11.1, in ways.
struct L3Config {
  uint8_t slm, urb, all, dc, ro;
};

// Wanted relative sizes of the partitions; only the ratios matter. slm > 0 asks for a configuration with shared local memory.
struct L3Weights {
  uint32_t slm, urb, all, dc, ro;
};

// The rows a part may program: the single-bank table on the one-bank part (Broxton 2x6), the other table everywhere else.
ArrayView<const L3Config> l3_configs(const IntelSklLimits& limits);
// The size of one way in KiB: 2 * L3 banks, 4 * L3 banks on the single-bank part.
uint32_t l3_way_kib(const IntelSklLimits& limits);
// Row 0, the default for 3D.
const L3Config& default_l3_config(const IntelSklLimits& limits);
// The row whose normalised weights are closest to `wanted` (sum of the absolute differences of each partition's share), among the rows
// with shared local memory when wanted.slm > 0 and among those without it otherwise; the lowest row wins a tie. Null when every
// weight is zero.
const L3Config* choose_l3_config(const IntelSklLimits& limits, const L3Weights& wanted);
// The register value: the SLM flag and the URB, RO, DC and All way counts.
uint32_t l3cntlreg_value(const L3Config& config);
// The row a register value programs, for checking a context's value. False when the value is not one of the part's rows.
[[nodiscard]] bool l3_config_from_value(const IntelSklLimits& limits, uint32_t value, const L3Config** out);
// MI_LOAD_REGISTER_IMM of L3CNTLREG. With `pipeline_may_be_busy` (any change after the context's first state) it is preceded by a
// PIPE_CONTROL with CS stall and the render target, depth and DC flushes. BadArgument for a row the part may not program.
[[nodiscard]] intel_mem::MemStatus emit_l3_config(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w,
                                                  const IntelSklLimits& limits, const L3Config& config, bool pipeline_may_be_busy);

// The URB.
inline constexpr uint32_t kUrbChunkBytes = 8192;
inline constexpr uint32_t kUrbRowBytes = 64;
inline constexpr uint32_t kUrbMaxKib = 1008;
inline constexpr uint32_t kUrbMaxEntryRows = 512;   // the 9-bit entry size field holds rows - 1

enum UrbStage : uint8_t { kUrbVs, kUrbHs, kUrbDs, kUrbGs, kUrbStageCount };

// The URB per slice in KiB for a configuration: min(URB ways * way size, 1008) / design slices.
uint32_t urb_size_kib(const IntelSklLimits& limits, const L3Config& config);

struct UrbRequest {
  bool active[kUrbStageCount] = {true, false, false, false};
  uint32_t entry_rows[kUrbStageCount] = {1, 1, 1, 1};   // entry size in 64-byte rows (1 to 512) of the active stages
};

struct UrbAllocation {
  uint32_t start[kUrbStageCount] = {};        // first chunk (8 KiB)
  uint32_t entries[kUrbStageCount] = {};
  uint32_t entry_rows[kUrbStageCount] = {};
  uint32_t chunks[kUrbStageCount] = {};       // chunks given to the stage
  uint32_t push_chunks = 0;
  uint32_t total_chunks = 0;
};

// The algorithm of 11.1 steps 1 to 5. BadArgument for an entry size outside 1 to 512 rows on an active stage, or a URB smaller than the
// push-constant area; NoSpace when the minimum entries of the active stages do not fit.
[[nodiscard]] intel_mem::MemStatus allocate_urb(const IntelSklLimits& limits, uint32_t urb_kib, const UrbRequest& request, UrbAllocation* out);
// 3DSTATE_URB_VS, _HS, _DS and _GS, in that order.
[[nodiscard]] intel_mem::MemStatus emit_urb(intel_mem::IntelMemCommandWriter& w, const UrbAllocation& allocation);

enum PushStage : uint8_t { kPushVs, kPushHs, kPushDs, kPushGs, kPushPs, kPushStageCount };
// KiB of the push-constant area per stage, placed in stage order from offset 0.
struct PushConstantSplit {
  uint8_t kib[kPushStageCount] = {};
};
// The five 3DSTATE_PUSH_CONSTANT_ALLOC_xS (VS, HS, DS, GS, PS). BadArgument when the sizes add up to more than the part's area (32 KiB).
// A stage of size 0 gets offset 0.
[[nodiscard]] intel_mem::MemStatus emit_push_constant_alloc(intel_mem::IntelMemCommandWriter& w, const IntelSklLimits& limits,
                                                            const PushConstantSplit& split);

}  // namespace hardware::intel_skl
