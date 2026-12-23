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

// The sizing rules of docs/Hardware/Arm/MaliBifrost.md section 11 that every compute, vertex and tiler job needs: the Invocation encoding of a dispatch
// ("Invocation encoding"), the padded per-instance vertex count, the sample-position buffer ("Sample positions"), and the thread-local and
// workgroup-local storage of the Local Storage descriptor ("Thread-local and workgroup-local storage").
//
//   InvocationFields fields;
//   if (!compute_invocation({8, 8, 1}, {64, 32, 1}, &fields)) -> the dispatch does not fit the 32-bit counter
//   if (!write_invocation(job.subview(kInvocation, desc::common::invocation::kSize), fields)) ...
//   const uint32_t split = compute_job_task_split({8, 8, 1});         // Compute Job Parameters "Job Task Split"
//
//   const LocalStorageSizes sizes = local_storage_sizes(properties, {tls_bytes_per_thread, wls_bytes, local, groups});
//   ... allocate sizes.tls_bytes and sizes.wls_bytes (4 KiB aligned, not crossing 4 GiB) ...
//   if (!write_local_storage(descriptor, sizes, tls_va, wls_va)) ...
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDescriptorPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostProperties.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_bifrost {

struct Dimensions {
  uint32_t x = 1, y = 1, z = 1;
};

// The fields of an Invocation descriptor.
struct InvocationFields {
  uint32_t invocations = 0;
  uint32_t size_y_shift = 0, size_z_shift = 0;
  uint32_t workgroups_x_shift = 0, workgroups_y_shift = 0, workgroups_z_shift = 0;
  uint32_t thread_group_split = 0;
};

inline constexpr uint32_t kVertexThreadGroupSplit = 2;    // the "minimum efficient" split of vertex work
inline constexpr uint32_t kVertexJobTaskSplit = 5;        // the vertex job's Compute Job Parameters
inline constexpr uint32_t kTilerJobTaskSplit = 6;         // the tiler or IDVS Primitive
inline constexpr uint32_t kGraphicsSingleInstanceZShift = 32;

// Step 1 and 2 for a compute dispatch of `groups` workgroups of `local` threads: sx-1, sy-1, sz-1, wx-1, wy-1, wz-1 packed from bit 0 in their bit
// lengths. False when a count is 0 or the six fields need more than 32 bits.
[[nodiscard]] bool compute_invocation(Dimensions local, Dimensions groups, InvocationFields* out);
// The same for vertex work: 1 x vertices x instances workgroups of one thread, Workgroups Z shift 32 with at most one instance, split 2. A draw of one
// instance gets Invocations = vertices - 1.
[[nodiscard]] bool vertex_invocation(uint32_t vertices, uint32_t instances, InvocationFields* out);
// Step 3: the sum of ceil(log2(size + 1)) over the three local sizes.
uint32_t compute_job_task_split(Dimensions local);
[[nodiscard]] bool write_invocation(ByteView descriptor, const InvocationFields& fields);
[[nodiscard]] bool read_invocation(ConstByteView descriptor, InvocationFields* out);

// The padded per-instance vertex count p of an instanced draw of `vertices` vertices (rounded up to a multiple of 4 first for IDVS); its shift/odd form
// goes into the Draw's Instance Size and the per-vertex attributes' divisor. 0 for 0 vertices.
uint32_t padded_vertex_count(uint32_t vertices, bool idvs);

// --- Sample positions: one 256-byte block per pattern, 64 (u16 x, u16 y) entries in 1/256 pixel from the top-left corner: entries 0 to 31 the
// positions, entry 32 the pixel origin (128, 128), the rest zero.
inline constexpr uint32_t kSamplePatternCount = 5;
inline constexpr uint32_t kSamplePatternBytes = 256;
inline constexpr uint32_t kSamplePositionBytes = kSamplePatternCount * kSamplePatternBytes;
// The pattern Mesa uses for a sample count (1: single sampled, 4: rotated, 8 and 16: the D3D grids); empty for any other count.
[[nodiscard]] Optional<uint32_t> sample_pattern_for(uint32_t samples);
uint32_t sample_pattern_samples(uint32_t pattern);
// Fills `out` (at least kSamplePositionBytes) with the five blocks, pattern n at n * 256. False when it is too short.
[[nodiscard]] bool write_sample_positions(ByteView out);
// The position of sample `index` of a pattern in 1/16 pixel from the pixel centre (the document's table).
[[nodiscard]] bool sample_position(uint32_t pattern, uint32_t index, int32_t* x, int32_t* y);

// --- Thread-local and workgroup-local storage.
struct LocalStorageRequest {
  uint32_t tls_bytes_per_thread = 0;   // spilling and stack per thread (0: none)
  uint32_t wls_bytes = 0;              // shared memory per workgroup (0: none)
  Dimensions local;                    // threads per workgroup (compute)
  Dimensions groups;                   // workgroups of the dispatch
};
struct LocalStorageSizes {
  uint32_t tls_size_field = 0;         // TLS Size: ceil(log2(ceil(bytes / 16))), 0 if none
  uint64_t tls_bytes = 0;              // the TLS buffer: npot(align16(bytes)) x TLS instances per core x core id range
  bool wls = false;
  uint32_t wls_instance_size = 0;      // npot(max(bytes, 128))
  uint32_t wls_size_scale = 0;         // log2(size) + 1
  uint32_t wls_instances = 0;          // a power of two; kNoWorkgroupMem without WLS
  uint64_t wls_bytes = 0;              // size x instances x core id range
};
inline constexpr uint32_t kNoWorkgroupMem = 0x80000000u;
inline constexpr uint64_t kWlsAlignment = 4096;
// Empty when the request cannot be met (no threads per workgroup with WLS, a TLS size the 5-bit field cannot hold).
[[nodiscard]] Optional<LocalStorageSizes> local_storage_sizes(const Properties& properties, const LocalStorageRequest& request);
// The 32-byte Local Storage descriptor. False when the view is short, the WLS base is not 4 KiB aligned or its buffer crosses a 4 GiB boundary, or a base
// is missing for a buffer the sizes need.
[[nodiscard]] bool write_local_storage(ByteView descriptor, const LocalStorageSizes& sizes, uint64_t tls_base, uint64_t wls_base);

}  // namespace hardware::mali_bifrost
