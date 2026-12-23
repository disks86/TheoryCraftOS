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

// Job descriptors (docs/Hardware/Arm/MaliBifrost.md section 10 "Jobs and job chains"; MaliBifrost.Descriptors.md "Job Header", "Write Value Job Payload",
// "Cache Flush Job Payload" and the job aggregates): the header every job starts with, and the three payloads the kernel side builds itself (Null, Write
// Value, Cache Flush). The header and these payloads are the same in v6 and v7.
//
//   JobHeader header;  header.type = desc::common::job_type::kWriteValue;  header.index = 1;
//   WriteValue value;  value.address = va;  value.type = desc::common::write_value_type::kImmediate32;  value.immediate = 0xCAFE;
//   if (!write_write_value_job(memory.view().subview(offset, kJobBytes), header, value)) ...
//   ... the GPU runs the chain ...
//   JobStatus status;  if (read_job_status(view, &status) && status.exception() == reg::exception::kDone) ...
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDescriptors.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_bifrost {

inline constexpr uint32_t kJobAlignment = desc::common::job_header::kAlign;   // 64
// The bytes the three kernel-built job kinds take, rounded to the job alignment (a chain lays them out back to back).
inline constexpr uint32_t kJobBytes = 64;
static_assert(desc::common::write_value_job::kSize <= kJobBytes && desc::common::cache_flush_job::kSize <= kJobBytes);

// The scheduling fields of the header (section 10). The status words (Exception Status, First Incomplete Task, Fault Pointer) are written 0: the
// hardware writes them back.
struct JobHeader {
  uint32_t type = desc::common::job_type::kNull;
  uint16_t index = 1;          // unique within the chain, from 1
  uint16_t dependency1 = 0;    // indices of earlier jobs of the chain (0: none)
  uint16_t dependency2 = 0;
  bool barrier = false;
  bool suppress_prefetch = false;
  uint64_t next = 0;           // the next job's GPU address (64-byte aligned), 0 at the end
};

struct WriteValue {
  uint64_t address = 0;
  uint32_t type = desc::common::write_value_type::kImmediate32;
  uint64_t immediate = 0;      // for the Immediate types: must fit 8, 16, 32 or 64 bits
};

struct CacheFlush {
  bool clean_shader_core_ls = false, invalidate_shader_core_ls = false, invalidate_shader_core_other = false;
  bool job_manager_clean = false, job_manager_invalidate = false;
  bool tiler_clean = false, tiler_invalidate = false;
  bool l2_clean = false, l2_invalidate = false;
};

// What the hardware wrote back into a job's header.
struct JobStatus {
  uint32_t exception_status = 0;
  uint32_t first_incomplete_task = 0;
  uint64_t fault_pointer = 0;
  uint32_t exception() const { return exception_status & 0xFF; }   // the exception code (MaliBifrost.Registers.md "Exception codes")
  uint32_t access() const { return (exception_status >> 8) & 3; }   // desc::common::exception_access
};

// Each clears the job's bytes, then fills them in. False (and nothing meaningful written) when the view is shorter than the job, the header has a bad
// field (index 0, a dependency not earlier than the job, a type outside the enumeration, a `next` that is not 64-byte aligned), or the payload holds a
// value its field cannot (an immediate wider than its type, an unknown write type).
[[nodiscard]] bool write_job_header(ByteView job, const JobHeader& header);
[[nodiscard]] bool write_null_job(ByteView job, const JobHeader& header);
[[nodiscard]] bool write_write_value_job(ByteView job, JobHeader header, const WriteValue& value);
[[nodiscard]] bool write_cache_flush_job(ByteView job, JobHeader header, const CacheFlush& flush);
// Re-links a job already written.
[[nodiscard]] bool set_job_next(ByteView job, uint64_t next);
[[nodiscard]] bool read_job_status(ConstByteView job, JobStatus* out);
// The header's scheduling fields as written.
[[nodiscard]] bool read_job_header(ConstByteView job, JobHeader* out);

}  // namespace hardware::mali_bifrost
