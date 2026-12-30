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

// The compute grid launch of FERMI_COMPUTE_A/B (docs/Hardware/Nvidia/NVC0Fermi.md 11.9, NVC0Fermi.MethodsOther.md): no queue meta-data
// on Fermi, the grid is launched through methods on the compute subchannel. One launch is
//
//   1. the constant buffers the program reads: per buffer SET_CONSTANT_BUFFER_SELECTOR_A/B/C (size, address) and BIND_CONSTANT_BUFFER
//      (valid, slot);
//   2. the launch parameters, when given, uploaded into their buffer (selector, LOAD_CONSTANT_BUFFER_OFFSET = 0, one LOAD_CONSTANT_BUFFER
//      per word: the offset advances with each) and bound to their slot;
//   3. the program: SET_CTA_PROGRAM_START (its offset in the code segment the screen set up, 11.5), local memory per thread
//      (SET_SHADER_LOCAL_MEMORY_LOW_SIZE, HIGH_SIZE 0, CRS_SIZE: the warp call-return stack), shared memory (rounded to 256 bytes),
//      the threads per block and barriers, the registers per thread;
//   4. SET_GRID_PARAM = 1, SET_LAUNCH_ID = 0, INVALIDATE_SHADER_CACHES_NO_WFI (global data and uniform);
//   5. the block (SET_CTA_THREAD_DIMENSION_A/B) and the grid (SET_CTA_RASTER_SIZE_A/B; on FERMI_COMPUTE_B the width's upper half in
//      WIDTH_UPPER);
//   6. BEGIN_GRID = 0, SET_LAUNCH_SIZE = 0, LAUNCH = 0x1000, END_GRID = 0, WAIT_REF_COUNT with FLUSH_SYS_MEM.
//
// The document gives the classes' methods and "grid and block dimensions, shared memory size, the program offset, constant buffers,
// then LAUNCH" but not the values of the launch handshake (steps 4 and 6): those are Mesa's (nvc0_compute.c), recorded in the status
// file as facts taken from it. Pure functions over caller-owned views; no allocation.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiScreen.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_fermi {

// Limits the fields and the screen set-up give (MethodsOther; 11.5's 48 KiB shared L1 split).
inline constexpr uint32_t kNvfComputeConstantSlots = 32;          // BIND_CONSTANT_BUFFER SHADER_SLOT[12:8]
inline constexpr uint32_t kNvfComputeConstantMax = 0x10000;       // SET_CONSTANT_BUFFER_SELECTOR_A SIZE[16:0]: up to 64 KiB
inline constexpr uint32_t kNvfComputeSharedMax = 48 * 1024;       // the screen's L1 configuration: 48 KiB shared
inline constexpr uint32_t kNvfComputeSharedAlign = 0x100;
inline constexpr uint32_t kNvfComputeLocalMax = 0xfffff0;         // LOW_SIZE V[23:0], 16-byte units
inline constexpr uint32_t kNvfComputeCrsMax = 0x1fffff;           // CRS_SIZE V[20:0]
inline constexpr uint32_t kNvfComputeCrsDefault = 0x800;          // Mesa's warp call-return stack
inline constexpr uint32_t kNvfComputeLaunch = 0x1000;             // the LAUNCH value (Mesa; the method has no fields in the companion)

struct NvFermiConstantBinding {
  uint8_t slot = 0;           // 0 .. kNvfComputeConstantSlots - 1
  uint64_t address = 0;       // kNvfConstantBufferAlign aligned, the buffer inside the 40-bit space
  uint32_t bytes = 0;         // 1 .. kNvfComputeConstantMax, a multiple of 16 (SELECTOR_A holds the size in bytes; Mesa sizes in vec4s)
};

struct NvFermiComputeLaunch {
  uint16_t class_compute = 0;          // FERMI_COMPUTE_A (0x90c0) or _B (0x91c0)
  uint32_t program_offset = 0;         // in the code segment, kNvfProgramAlign aligned
  uint32_t local_bytes = 0;            // per thread, a multiple of 16, at most kNvfComputeLocalMax
  uint32_t crs_bytes = kNvfComputeCrsDefault;
  uint32_t shared_bytes = 0;           // rounded up to 256, at most kNvfComputeSharedMax
  uint32_t registers = 0;              // per thread, 1 .. 63 (SM 2.x has 63 GPRs: ShaderIsa.md)
  uint32_t barriers = 0;               // 0 .. 0xff (SET_CTA_BARRIER_COUNT V[7:0])
  uint32_t block[3] = {1, 1, 1};       // threads; each 1 .. 0xffff, the product at most 0xffff (SET_CTA_THREAD_COUNT V[15:0])
  uint32_t grid[3] = {1, 1, 1};        // blocks; width 1 .. 0xffff on COMPUTE_A (0xffffffff on _B), height and depth 1 .. 0xffff
  ArrayView<const NvFermiConstantBinding> buffers;   // bound in this order; slots must not repeat
  // The launch parameters: uploaded into `params_buffer` (which must be large enough) and bound to its slot. Empty: nothing uploaded.
  ArrayView<const uint32_t> params;
  NvFermiConstantBinding params_buffer;
};

// The methods of the launch; 0 when nvf_compute_launch_methods would refuse it with BadArgument.
[[nodiscard]] uint32_t nvf_compute_launch_count(const NvFermiComputeLaunch& launch);
// The stream above on kNvfSubcCompute. BadArgument for a class that is not a Fermi compute class, a field outside the limits above, a
// constant buffer misaligned, outside the 40-bit space or bound to a slot twice (the parameters' slot included), parameters that do not
// fit their buffer; NoSpace when `out` is shorter than nvf_compute_launch_count(launch).
[[nodiscard]] NvFermiStatus nvf_compute_launch_methods(const NvFermiComputeLaunch& launch, ArrayView<NvFermiPushMethod> out, uint32_t* count);

}  // namespace hardware::nv_fermi
