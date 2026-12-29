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

// Compute dispatch of docs/Hardware/AMD/EvergreenNorthernIslands.md 11.9 (Mesa's): the compute start state, and each dispatch in
// two halves around the caller's bindings:
//   begin:    Evergreen GPR configuration for compute, the flush before the dispatch, CB_TARGET_MASK = the RAT mask;
//   (bindings: constant buffers, samplers and resources of the CS blocks, RAT targets: AmdEvergreenShaderState and
//    AmdEvergreenFramebuffer, emitted by the caller with the compute bit);
//   dispatch: the LS program, the grid registers, SQ_LDS_ALLOC, DISPATCH_DIRECT and the invalidation after it (with Cayman's
//             CS_PARTIAL_FLUSH and DEALLOC_STATE through the cache flusher).
// Every packet carries the compute bit (header bit 1). Each emitter has an exact `*_words` and writes nothing on failure.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenShaderState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenStartState.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_evergreen::compute {

inline constexpr uint32_t kLdsLimitEvergreen = 8192;   // dwords
inline constexpr uint32_t kLdsLimitCayman = 8160;      // 255 x 32
inline constexpr uint32_t kComputeLoopConst = 160;     // the compute stage's first loop constant
inline constexpr uint32_t kComputeLoopConstValue = 0x01000FFF;
inline constexpr uint32_t kComputeLsThreads = 128;

// SET_* packets of `writes` with the compute bit: one per run of consecutive registers of one space (as emit_state_writes).
uint32_t compute_writes_words(ArrayView<const StateWrite> writes);
[[nodiscard]] bool emit_compute_writes(AmdEvergreenWordWriter& out, ArrayView<const StateWrite> writes);

// 11.9 step 3: NUM_LS_STACK_ENTRIES (512 on Juniper, Cypress, Hemlock, Sumo2 and Barts, 256 on the other Evergreen-path chips).
uint32_t compute_ls_stack_entries(Family family);
// The LDS limit of the path.
uint32_t lds_limit(const AmdEvergreenChip& chip);

// The register writes of the compute start state (steps 2-7).
[[nodiscard]] bool build_compute_start_state(const AmdEvergreenChip& chip, StateWrites* out);
// Words of emit_compute_start (the CLEAR_STATE with VM included).
uint32_t compute_start_words(const AmdEvergreenChip& chip, bool vm);
// Step 1 (CLEAR_STATE with VM, EVENT_WRITE CS_PARTIAL_FLUSH) and the state of build_compute_start_state.
[[nodiscard]] bool emit_compute_start(AmdEvergreenWordWriter& out, const AmdEvergreenChip& chip, bool vm);

enum class DispatchError : uint8_t {
  Ok,
  BadGrid,       // a zero block or grid dimension, or a thread count beyond 32 bits
  LdsTooLarge,   // more LDS than the path has
  BadProgram,    // the LS program was refused (alignment, field overflow)
  BadMask,       // a RAT target mask beyond the 12 colour targets
  NoRoom,
};
const char* dispatch_error_name(DispatchError error);

struct DispatchBegin {
  uint32_t rat_target_mask = 0;   // CB_TARGET_MASK value (4 bits per RAT colour target)
  uint32_t rat_targets = 0;       // colour targets used as RATs (bit per target): flushed before the dispatch
};
uint32_t dispatch_begin_words(const AmdEvergreenChip& chip, const shader_state::AmdEvergreenCacheFlusher& flusher,
                              const DispatchBegin& begin);
// Steps 1-2: Evergreen SQ_GPR_RESOURCE_MGMT_1..3 (clause temporaries only) and SQ_DYN_GPR_CNTL_PS_FLUSH_REQ; then the wait for idle,
// the flush and invalidation of the caches (including the RAT targets), and CB_TARGET_MASK.
[[nodiscard]] DispatchError emit_dispatch_begin(AmdEvergreenWordWriter& out, const AmdEvergreenChip& chip,
                                                shader_state::AmdEvergreenCacheFlusher& flusher, const DispatchBegin& begin);

struct Dispatch {
  shader_state::ShaderProgram program;   // the kernel, run on LS (DX10_CLAMP as given; Mesa sets it)
  uint32_t block[3] = {1, 1, 1};         // threads per group
  uint32_t grid[3] = {1, 1, 1};          // groups
  uint32_t lds_dwords = 0;
};
// ceil(threads / (16 x max_pipes)) (11.9 step 6).
uint32_t wavefronts_per_group(const AmdEvergreenChip& chip, uint32_t threads);
// The register writes of steps 4-6.
[[nodiscard]] DispatchError build_dispatch_state(const AmdEvergreenChip& chip, const Dispatch& dispatch, StateWrites* out);
uint32_t dispatch_words(const AmdEvergreenChip& chip, const shader_state::AmdEvergreenCacheFlusher& flusher, const Dispatch& dispatch);
// Steps 4-8: the state, DISPATCH_DIRECT (groups X, Y, Z, VGT_DISPATCH_INITIATOR = 1), then the invalidation of the constant, vertex
// and texture caches, preceded on Cayman by CS_PARTIAL_FLUSH and DEALLOC_STATE.
[[nodiscard]] DispatchError emit_dispatch(AmdEvergreenWordWriter& out, const AmdEvergreenChip& chip,
                                          shader_state::AmdEvergreenCacheFlusher& flusher, const Dispatch& dispatch);

}  // namespace hardware::amd_evergreen::compute
