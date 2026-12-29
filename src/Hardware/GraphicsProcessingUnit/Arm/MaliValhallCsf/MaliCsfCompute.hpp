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

// A compute dispatch on a Mali CSF GPU (docs/Hardware/Arm/MaliValhallCsf.md 11, 18 item 10): the descriptors it reads and the command-stream
// instructions that start it.
//
// In memory (a DescriptorArena of GPU-visible memory): the Shader Program descriptor (SPD, stage Compute), the Local Storage descriptor (TSD:
// thread-local stack and workgroup memory), the resource table (16-byte Resource entries, 64-byte aligned, the count padded to 4) with one array of
// 32-byte Buffer descriptors per table used, and the push constants (FAU).
//
// In the stream: the COMPUTE staging registers of the Commands companion (v10..v14 alike: SRT_0 r0, FAU_0 r8, SPD_0 r16, TSD_0 r24, global attribute
// offset r32, workgroup size r33, job offset r34..r36, job size r37..r39), then RUN_COMPUTE with set 0 of each and the task increment and axis.
//
// Facts taken from MaliValhallJm.md 11 (the Valhall descriptors the CSF document shares, its 11 naming them only): the resource-table pointer carries
// the entry count in its low 6 bits; the TLS size is log2 of the per-thread stack in 16-byte units with the TLS address mode Packed, total TLS =
// next power of two of the per-thread size x THREAD_TLS_ALLOC (THREAD_MAX_THREADS when 0) x the core ID range; the workgroup memory (WLS) sizing
// and instance count of 11.10; "allow merging workgroups" when the program has no barriers and no workgroup memory; task increment 1, task axis Z.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfGpuId.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStream.hpp"

namespace hardware::mali_csf {

inline constexpr uint32_t kMaxResourceTables = 12;     // tables 0..11 (the immediate forms of the Valhall instructions, MaliValhallJm.md 11.3)
inline constexpr uint32_t kMaxTableEntries = 256;
inline constexpr uint32_t kMaxPushWords = 512;         // 32-bit push words (256 64-bit FAU slots: the FAU register's count byte)
inline constexpr uint32_t kMaxWorkgroupDimension = 1024;   // the workgroup size fields (10 bits, minus 1)
inline constexpr uint32_t kNoWorkgroupMemory = 0x80000000u;

// A compiled compute program (MaliShaderIsa.md 11.1: compute preloads r55..r62).
struct ComputeProgram {
  uint64_t code_va = 0;                // where its code is (in the dispatch's VM)
  uint32_t register_allocation = 0;    // the SPD field: 0 (64 registers per thread) or 2 (32)
  uint32_t preload_mask = 0;           // bit n: r(48 + n) preloaded (v10..v14)
  uint32_t workgroup[3] = {1, 1, 1};   // threads per workgroup in x, y, z
  uint32_t stack_bytes = 0;            // thread-local stack per thread (0: none)
  uint32_t shared_bytes = 0;           // workgroup memory (0: none)
  bool barriers = false;               // uses workgroup barriers
};

// One Buffer descriptor: `bytes` at `va`, at index `index` of resource table `table`.
struct ComputeBuffer {
  uint32_t table = 0, index = 0;
  uint64_t va = 0, bytes = 0;
};

// Memory the dispatch needs besides its descriptors (compute_storage()); the caller allocates it and passes it in ComputeDispatch.
struct ComputeStorage {
  uint64_t tls_bytes = 0;              // the whole TLS area (0: no stack)
  uint32_t tls_size_field = 0;         // the Local Storage descriptor's TLS Size
  uint64_t wls_bytes = 0;              // the whole WLS area (0: no workgroup memory)
  uint32_t wls_size = 0;               // bytes per instance (a power of two, at least 128)
  uint32_t wls_instances = kNoWorkgroupMemory;
};
// The storage of `program` dispatched as `groups` workgroups on the GPU of `info`. InvalidArgument for a workgroup size outside 1..1024 per dimension
// or above THREAD_MAX_WORKGROUP_SIZE (when non-zero), no shader cores, or sizes that overflow.
[[nodiscard]] Status compute_storage(const GpuInfo& info, const ComputeProgram& program, const uint32_t groups[3], ComputeStorage* out);

struct ComputeDispatch {
  ComputeProgram program;
  ArrayView<const ComputeBuffer> buffers;
  ArrayView<const uint32_t> push_words;    // the 32-bit FAU words in push order (copied into the arena)
  uint32_t groups[3] = {1, 1, 1};
  uint64_t tls_va = 0;                      // ComputeStorage::tls_bytes at a 4 KiB boundary (when non-zero)
  uint64_t wls_va = 0;                      // ComputeStorage::wls_bytes at a 4 KiB boundary, not crossing a 4 GiB boundary (when non-zero)
};

// Where the dispatch's pieces went (for tests and dumps).
struct ComputeEncoded {
  uint64_t spd_va = 0, tsd_va = 0, resources_va = 0, fau_va = 0;
  uint64_t srt_value = 0, fau_value = 0;
  uint32_t resource_count = 0;
};

// Lays the descriptors of `dispatch` out in `arena` and appends its staging registers and RUN_COMPUTE to `stream` (one dispatch: the caller chooses the
// scoreboard entries and waits). InvalidArgument: a bad dispatch (no code, a buffer table or index out of range, groups of 0, missing storage, too
// many push words); OutOfMemory: the arena is full; Unsupported: a stream error (CsBuilder::error() says which).
[[nodiscard]] Status encode_compute(const GpuInfo& info, uint32_t arch, const ComputeDispatch& dispatch, DescriptorArena& arena, CsBuilder& stream,
                                    ComputeEncoded* out);

// The highest shader core number + 1 (the core ID range of MaliValhallJm.md 11.10); 0 when no core is present.
constexpr uint32_t core_id_range(uint64_t shader_present) { return shader_present ? 64u - static_cast<uint32_t>(__builtin_clzll(shader_present)) : 0u; }

}  // namespace hardware::mali_csf
