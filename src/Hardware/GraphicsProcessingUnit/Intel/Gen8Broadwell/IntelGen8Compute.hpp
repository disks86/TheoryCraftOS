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

// A compute dispatch on the Gen8 render engine (docs/Hardware/Intel/Gen8Broadwell.md 11.6), after the compute context setup
// (PIPELINE_SELECT GPGPU and STATE_BASE_ADDRESS, IntelGen8ContextSetup::emit_compute):
//
//   PIPE_CONTROL with CS stall; MEDIA_VFE_STATE; MEDIA_CURBE_LOAD; MEDIA_INTERFACE_DESCRIPTOR_LOAD; for an indirect dispatch the
//   GPGPU_DISPATCHDIMX/Y/Z loads; GPGPU_WALKER; MEDIA_STATE_FLUSH.
//
// and the INTERFACE_DESCRIPTOR_DATA the descriptor load points at.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8PipeControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Topology.hpp"

namespace hardware::intel_gen8 {

enum class Gen8SimdSize : uint8_t { Simd8 = 0, Simd16 = 1, Simd32 = 2 };
constexpr uint32_t gen8_simd_width(Gen8SimdSize s) { return 8u << static_cast<uint32_t>(s); }

// One kernel and its group shape.
struct Gen8ComputeKernel {
  uint64_t kernel_offset = 0;           // from the instruction base, 64-byte aligned
  uint32_t sampler_state = 0;           // offset in dynamic state (32-byte aligned), 0 for none
  uint32_t sampler_count = 0;           // 0 to 16
  uint32_t binding_table = 0;           // offset in surface state (32-byte aligned)
  uint32_t binding_table_entries = 0;   // 0 to 31 (a prefetch hint)
  Gen8SimdSize simd = Gen8SimdSize::Simd8;
  uint32_t local_x = 1, local_y = 1, local_z = 1;   // invocations per group
  uint32_t per_thread_constant_registers = 0;       // 32-byte registers of push data per thread
  uint32_t cross_thread_constant_registers = 0;     // 32-byte registers shared by the group
  uint32_t shared_local_memory_bytes = 0;           // 0 to 64 KiB
  bool barrier = false;                             // the kernel uses a barrier
  uint32_t scratch_per_thread = 0;                  // bytes, 0 for none or a power of two from 1 KiB to 2 MiB
};

struct Gen8ComputeDispatch {
  Gen8ComputeKernel kernel;
  uint32_t threads_per_subslice = 0;   // compute_threads_per_subslice()
  uint32_t subslices = 0;              // in the topology
  uint64_t scratch_base = 0;           // 1 KiB aligned; the buffer holds scratch_per_thread x threads_per_subslice x subslices
  uint64_t scratch_bytes = 0;
  uint32_t curbe_offset = 0;           // the push data in dynamic state (32-byte aligned); length from the kernel
  uint32_t descriptor_offset = 0;      // the INTERFACE_DESCRIPTOR_DATA in dynamic state (32-byte aligned)
  uint32_t group_start[3] = {0, 0, 0};
  uint32_t groups[3] = {1, 1, 1};      // direct: groups per dimension
  bool indirect = false;               // the group counts come from three dwords at indirect_address
  uint64_t indirect_address = 0;       // dword aligned, PPGTT
  bool predicated = false;
};

// Facts derived from a kernel (11.6).
struct Gen8ComputeShape {
  uint32_t invocations = 0;            // per group
  uint32_t threads = 0;                // per group: invocations / SIMD width, rounded up
  uint32_t right_mask = 0;             // execution mask of the last thread
  uint32_t curbe_registers = 0;        // per-thread x threads + cross-thread, rounded up to even
  uint32_t slm_encoding = 0;           // Shared Local Memory Size field
};
// BadArgument for a group of no invocations or more threads than one subslice runs (or 64, the width counter's limit), SLM above 64 KiB.
[[nodiscard]] MemStatus gen8_compute_shape(const Gen8ComputeKernel& kernel, uint32_t threads_per_subslice, Gen8ComputeShape* out);

// INTERFACE_DESCRIPTOR_DATA (8 dwords).
[[nodiscard]] MemStatus gen8_interface_descriptor(const Gen8ComputeKernel& kernel, const Gen8ComputeShape& shape, uint32_t (&dwords)[8]);
// MEDIA_VFE_STATE (9 dwords).
[[nodiscard]] MemStatus gen8_vfe_state(const Gen8ComputeDispatch& dispatch, const Gen8ComputeShape& shape, uint32_t (&dwords)[9]);
// GPGPU_WALKER (15 dwords).
[[nodiscard]] MemStatus gen8_gpgpu_walker(const Gen8ComputeDispatch& dispatch, const Gen8ComputeShape& shape, uint32_t (&dwords)[15]);

class IntelGen8Compute {
 public:
  // The dispatch sequence of 11.6 into `w` (under the GPGPU pipeline). The interface descriptor is written to `descriptor` for the caller
  // to place at descriptor_offset in dynamic state.
  [[nodiscard]] static MemStatus emit_dispatch(IntelMemCommandWriter& w, const Gen8ComputeDispatch& dispatch, uint32_t (&descriptor)[8]);
  // Dwords emit_dispatch writes (the room it checks first).
  static uint32_t dispatch_dwords(const Gen8ComputeDispatch& dispatch, const Gen8ComputeShape& shape);
};

}  // namespace hardware::intel_gen8
