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

// Compute dispatch on the render engine's GPGPU pipeline (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11, "Compute", and
// the GPGPU commands of the Commands companion), for a batch whose pipeline is already GPGPU (IntelGen7StateEmitter::pipeline_select)
// and whose STATE_BASE_ADDRESS is set:
//
//  - plan_compute(): the threads of one thread group for the SIMD width, the right execution mask of the last thread, the CURBE
//    size (cross-thread constants, Haswell, then one block per thread), the per-thread scratch field of each chip (Haswell
//    log2(bytes) - 11, 2 KiB to 2 MiB; Ivy Bridge and Bay Trail bytes / 1024 - 1, 1 KiB to 12 KiB) and the shared local memory field;
//  - encode_interface_descriptor(): INTERFACE_DESCRIPTOR_DATA of the generation (8 dwords, placed 64-byte aligned in dynamic state);
//  - emit_compute(): the CS-stall PIPE_CONTROL, MEDIA_VFE_STATE (GPGPU mode, maximum threads = max_compute_threads x subslices - 1,
//    bypass gateway control, reset gateway timer), MEDIA_CURBE_LOAD when there are constants, MEDIA_INTERFACE_DESCRIPTOR_LOAD and
//    GPGPU_WALKER; for an indirect dispatch first the three MI_LOAD_REGISTER_MEMs of 0x2500 / 0x2504 / 0x2508 and the MI_PREDICATE
//    sequence that skips the walker when any dimension is 0.
//
// Every function checks the whole request before it writes; a failure writes nothing.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7PipeControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

// Registers of the indirect dispatch (section 5) and of MI_PREDICATE (section 10's whitelist: SRC0 0x2400, SRC1 0x2408, 64 bits).
inline constexpr uint32_t kGpgpuDispatchDimX = 0x2500, kGpgpuDispatchDimY = 0x2504, kGpgpuDispatchDimZ = 0x2508;
inline constexpr uint32_t kMiPredicateSrc0 = 0x2400, kMiPredicateSrc1 = 0x2408;

inline constexpr uint32_t kInterfaceDescriptorDwords = 8;
inline constexpr uint32_t kComputeStateAlign = 64;   // interface descriptor and CURBE data in dynamic state
inline constexpr uint32_t kGrfBytes = 32;

struct ComputeKernel {
  uint32_t kernel_offset = 0;            // from the instruction base, 64-byte aligned
  uint32_t sampler_state_offset = 0;     // dynamic state, 32-byte aligned
  uint32_t sampler_count = 0;            // 0..16
  uint32_t binding_table_offset = 0;     // surface state, 32-byte aligned, below 64 KiB
  uint32_t binding_table_entries = 0;    // the entries to prefetch; at most 31 are prefetched
  uint32_t per_thread_constant_regs = 0; // GRFs of CURBE data each thread reads
  uint32_t cross_thread_constant_regs = 0;   // Haswell: GRFs every thread of a group shares (0 on Ivy Bridge and Bay Trail)
  uint32_t slm_bytes = 0;                // shared local memory of a group: 0..64 KiB
  bool barrier = false;
  uint32_t scratch_bytes = 0;            // per thread; 0 = none
  uint32_t scratch_base = 0;             // general state relative, 1 KiB aligned (when scratch_bytes is not 0)
  uint32_t simd = 16;                    // 8, 16 or 32 channels per thread
  uint32_t local_x = 1, local_y = 1, local_z = 1;   // invocations of one thread group
};

struct ComputePlan {
  uint32_t threads = 0;          // hardware threads per group
  uint32_t right_mask = 0;       // GPGPU_WALKER DW9: the channels of the group's last thread
  uint32_t curbe_regs = 0;       // CURBE GRFs: cross-thread + per-thread x threads
  uint32_t curbe_bytes = 0;      // MEDIA_CURBE_LOAD total length: curbe_regs x 32 rounded to 64
  uint32_t vfe_curbe_regs = 0;   // MEDIA_VFE_STATE CURBE allocation: curbe_regs rounded up to an even count
  uint32_t scratch_field = 0;    // MEDIA_VFE_STATE per-thread scratch space
  uint32_t slm_field = 0;        // INTERFACE_DESCRIPTOR_DATA shared local memory size
  uint32_t simd_field = 0;       // GPGPU_WALKER SIMD size
};

[[nodiscard]] intel_mem::MemStatus plan_compute(const Gen7Variant& variant, const ComputeKernel& kernel, ComputePlan* plan);
// The 8 dwords of INTERFACE_DESCRIPTOR_DATA; `out` holds at least 8.
[[nodiscard]] intel_mem::MemStatus encode_interface_descriptor(const Gen7Variant& variant, const ComputeKernel& kernel,
                                                               const ComputePlan& plan, ArrayView<uint32_t> out);

struct ComputeDispatch {
  uint32_t interface_descriptor_offset = 0;   // dynamic state, 64-byte aligned (where encode_interface_descriptor's dwords are)
  uint32_t curbe_offset = 0;                  // dynamic state, 64-byte aligned; ignored when the plan has no constants
  uint32_t groups_x = 1, groups_y = 1, groups_z = 1;   // a direct dispatch
  bool indirect = false;                      // the three group counts are read from memory at `indirect_address`
  uint32_t indirect_address = 0;              // dword aligned; GGTT when `indirect_ggtt`, else PPGTT
  bool indirect_ggtt = false;
};

// Dwords emit_compute writes for a plan (the PIPE_CONTROL count comes from `stream`'s rules).
uint32_t compute_dwords(const ComputePlan& plan, const ComputeDispatch& dispatch, uint32_t pipe_control_dwords);

[[nodiscard]] intel_mem::MemStatus emit_compute(intel_mem::IntelMemCommandWriter& w, IntelGen7PipeControl& stream, const Gen7Variant& variant,
                                                const ComputeKernel& kernel, const ComputePlan& plan, const ComputeDispatch& dispatch);

}  // namespace hardware::intel_gen7
