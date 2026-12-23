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

// Encoders for the job descriptors that need no shader state (docs/Hardware/Arm/MaliMidgard.md 10.3, Descriptors companion "Job Header",
// "Write Value Job", "Cache Flush Job", "Fragment Job"): the 32-byte job header, write-value, cache-flush and fragment jobs (v4 and v5),
// and the reader of the words the GPU writes back. Every encoder checks its input against the rules of 10.3 and the field widths, writes
// the whole descriptor (zeroing the words it does not set) and refuses a too-small view or a bad value without writing anything.
//
//   uint32_t words[jobs::kFragmentJobWordsV5] = {};
//   jobs::FragmentJob job;  job.header.index = 1;  job.max_x = 119;  job.max_y = 67;  job.framebuffer = mfbd | tag;
//   if (!jobs::encode_fragment_job(Words(words, 16), 5, job)) ...
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardPack.hpp"

namespace hardware::mali_midgard::jobs {

// Descriptor sizes in 32-bit words (the allocation is 64-byte aligned and at least 64 bytes; 10.3).
inline constexpr uint32_t kHeaderWords = desc::JobHeader::kBytes / 4;                                       // 8
inline constexpr uint32_t kWriteValueJobWords = kHeaderWords + desc::WriteValueJobPayload::kBytes / 4;      // 11
inline constexpr uint32_t kCacheFlushJobWords = kHeaderWords + desc::CacheFlushJobPayload::kBytes / 4;      // 10
inline constexpr uint32_t kFragmentJobWordsV4 = kHeaderWords + desc::v4::FragmentJobPayload::kBytes / 4;    // 12
inline constexpr uint32_t kFragmentJobWordsV5 = kHeaderWords + desc::v5::FragmentJobPayload::kBytes / 4;    // 16
inline constexpr uint32_t kJobAlignment = desc::JobHeader::kAlignment;                                      // 64
inline constexpr uint32_t kMaxTile = 0xFFF;                                                                 // 12-bit tile coordinates

struct JobHeader {
  uint32_t type = 0;              // desc::enums::JobType (1 null .. 9 fragment)
  uint16_t index = 0;             // 1-based index in the chain (0: no index, then no dependencies either)
  uint16_t dependency1 = 0;       // earlier jobs of the chain (0: none)
  uint16_t dependency2 = 0;
  uint64_t next = 0;              // GPU address of the next descriptor (64-byte aligned), 0 at the end of the chain
  bool barrier = false;
  bool invalidate_cache = false;
  bool suppress_prefetch = false;
  bool enable_texture_mapper = false;
  bool relax_dependency1 = false;
  bool relax_dependency2 = false;
};

struct CacheFlush {
  bool clean_shader_core_ls = false, invalidate_shader_core_ls = false, invalidate_shader_core_other = false;
  bool job_manager_clean = false, job_manager_invalidate = false;
  bool tiler_clean = false, tiler_invalidate = false;
  bool l2_clean = false, l2_invalidate = false;
};

struct FragmentJob {
  JobHeader header;               // type is set to kFragment by the encoder
  uint16_t min_x = 0, min_y = 0, max_x = 0, max_y = 0;   // tile bounds, inclusive
  uint64_t framebuffer = 0;       // SFBD address (v4) or tagged MFBD pointer (v5); 64-byte aligned apart from the tag bits [5:0]
  uint64_t tile_enable_map = 0;   // v5 only: 0 = none
  uint8_t tile_enable_map_row_stride = 0;
};

// The rules of 10.3 for one header: a known type (1..9), index 0 only with no dependencies, dependencies on earlier indices (below
// `index`) and distinct when both are set, Next 64-byte aligned and within 48 bits.
bool valid_header(const JobHeader& header);

[[nodiscard]] bool encode_header(Words words, const JobHeader& header);
// Write value: 8-byte aligned address, type 1 cycle counter, 2 system timestamp or 3 zero.
[[nodiscard]] bool encode_write_value_job(Words words, const JobHeader& header, uint64_t address, uint32_t type);
[[nodiscard]] bool encode_cache_flush_job(Words words, const JobHeader& header, const CacheFlush& flush);
// Fragment: bounds min <= max within 12 bits; v4 has no tile-enable map.
[[nodiscard]] bool encode_fragment_job(Words words, uint8_t architecture, const FragmentJob& job);   // architecture 4 or 5

// What the GPU wrote back into a header (10.3): the final status, the first incomplete task and the fault pointer.
struct JobResult {
  uint32_t exception_status = 0;   // exception code in [7:0] (0x01 DONE); the access type and other bits above
  uint32_t first_incomplete_task = 0;
  uint64_t fault_pointer = 0;
};
[[nodiscard]] bool read_result(ConstWords words, JobResult* out);
// The decoded header of a descriptor (to walk a chain or check an encoding).
[[nodiscard]] bool decode_header(ConstWords words, JobHeader* out);

}  // namespace hardware::mali_midgard::jobs
