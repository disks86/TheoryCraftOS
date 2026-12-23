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

// Job chains of a Mali Valhall JM GPU (docs/Hardware/Arm/MaliValhallJm.md section 10.5, the Job Header of MaliValhallJm.Descriptors.md): a builder
// that lays job records out in one buffer the GPU sees at a known address and links them by the rules Mesa follows, and the validator the job
// manager runs on a chain before the hardware sees it.
//
//   MaliValhallJmChainBuilder chain(buffer.view(), gpu_address);         // gpu_address: where the GPU sees buffer.view()[0] (128-aligned)
//   if (chain.add_write_value(target, desc::WriteValueType::kImmediate32, 42) != ChainError::None) [[unlikely]] return false;
//   if (chain.add_null() != ChainError::None) [[unlikely]] return false;
//   buffer.clean();
//   submission.first_job = chain.first();
//
// Rules of 10.5 the builder applies and the validator checks: every job is a 128-byte-aligned record beginning with the 32-byte Job Header; the
// index is the job's position in the chain, from 1; a dependency names an earlier job (0: none); every tiling job (tiler, indexed vertex, malloc
// vertex, fullscreen) has Dependency 2 = the previous tiling job, since they share one tiler context; Next is the next record's address, 0 for the
// last. The GPU-written words (exception status, first incomplete task, fault pointer) are zero before submission.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDescriptors.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_valhall_jm {

inline constexpr uint64_t kJobRecordAlign = desc::JobHeader::kAlign;   // 128
inline constexpr uint32_t kMaxChainJobs = 0xFFFF;                        // the 16-bit index
// The largest job type number the Job Type enumeration names, and the types v9 knows (10.5): 0 not started, 1 null, 2 write value, 3 cache flush,
// 4 compute, 7 tiler, 9 fragment, 10 indexed vertex, 11 malloc vertex, 12 fullscreen.
inline constexpr uint32_t kMaxJobType = 12;
inline constexpr uint32_t kKnownJobTypes = (1u << desc::JobType::kNotStarted) | (1u << desc::JobType::kNull) | (1u << desc::JobType::kWriteValue) |
                                           (1u << desc::JobType::kCacheFlush) | (1u << desc::JobType::kCompute) | (1u << desc::JobType::kTiler) |
                                           (1u << desc::JobType::kFragment) | (1u << desc::JobType::kIndexedVertex) |
                                           (1u << desc::JobType::kMallocVertex) | (1u << desc::JobType::kFullscreen);
inline constexpr uint32_t kTilingJobTypes = (1u << desc::JobType::kTiler) | (1u << desc::JobType::kIndexedVertex) | (1u << desc::JobType::kMallocVertex) |
                                            (1u << desc::JobType::kFullscreen);

constexpr bool is_known_job_type(uint32_t type) { return type <= kMaxJobType && ((kKnownJobTypes >> type) & 1u) != 0; }
constexpr bool is_tiling_job(uint32_t type) { return type <= kMaxJobType && ((kTilingJobTypes >> type) & 1u) != 0; }

// The JS_FEATURES bit a slot must have to accept a job type (5.1: bit 1 null, 2 write value, 3 cache flush, 4 compute, 7 tiler, 9 fragment). The
// register names no bit for the v9 tiling job types 10 to 12, which took over the tiler's work: they are checked against the tiler bit (7). Type
// 0 (not started: patched by an earlier job of the chain) needs no bit. See the status file, open gaps.
constexpr uint32_t js_feature_bit(uint32_t type) {
  return type == desc::JobType::kNotStarted ? 0u : is_tiling_job(type) ? (1u << desc::JobType::kTiler) : (1u << type);
}
// Every JS_FEATURES bit a set of job types (bit t = type t) needs.
uint32_t js_features_needed(uint32_t job_types);

enum class ChainError : uint8_t {
  None,
  NoSpace,        // the buffer has no room for the record
  BadArguments,   // an unknown type, a dependency on a job that is not earlier, a value that does not fit its field
  TooManyJobs,    // 65535 jobs already
  NotReady,       // the builder's buffer or address is unusable (not 128-aligned, address 0)
};
const char* chain_error_name(ChainError error);

struct JobOptions {
  bool barrier = false;             // wait for every earlier job of the chain (compute jobs that depend on earlier work)
  bool suppress_prefetch = false;
  bool relax_dependency1 = false, relax_dependency2 = false;
  uint16_t dependency1 = 0;         // an earlier job's index, 0 for none
};

// The Cache Flush Job Payload flags.
struct CacheFlushJob {
  bool shader_core_ls_clean = false, shader_core_ls_invalidate = false, shader_core_other_invalidate = false;
  bool job_manager_clean = false, job_manager_invalidate = false;
  bool tiler_clean = false, tiler_invalidate = false;
  bool l2_clean = false, l2_invalidate = false;
};

class MaliValhallJmChainBuilder {
 public:
  // `memory` is the CPU's view of the bytes the GPU sees at `gpu_address`. The builder writes records from the start of the view.
  MaliValhallJmChainBuilder(ByteView memory, uint64_t gpu_address);

  // A job record of `type` with `payload_bytes` after the header, zeroed, its header written and linked behind the previous job. `payload` gets
  // the payload's view (to be filled by the caller), `job_address` the record's GPU address (either may be null). Nothing changes on a failure.
  [[nodiscard]] ChainError add(uint32_t type, uint32_t payload_bytes, const JobOptions& options, ByteView* payload, uint64_t* job_address);
  [[nodiscard]] ChainError add_null(const JobOptions& options = JobOptions());
  // A write value job: `value_type` of WriteValueType (cycle counter, system timestamp, zero, 8/16/32/64-bit immediate) to `target`, which must be
  // aligned to the size written (8 bytes for the counters, the timestamp and zero).
  [[nodiscard]] ChainError add_write_value(uint64_t target, uint32_t value_type, uint64_t immediate, const JobOptions& options = JobOptions());
  [[nodiscard]] ChainError add_cache_flush(const CacheFlushJob& flush, const JobOptions& options = JobOptions());

  uint64_t first() const { return jobs_ ? gpu_address_ : 0; }
  uint16_t last_index() const { return static_cast<uint16_t>(jobs_); }
  uint32_t job_count() const { return jobs_; }
  uint32_t job_types() const { return types_; }   // bit t: the chain has a job of type t
  uint64_t bytes_used() const { return used_; }
  uint64_t gpu_address() const { return gpu_address_; }
  // Forgets every job (the memory is left as it is).
  void reset();

 private:
  ByteView memory_;
  uint64_t gpu_address_;
  uint64_t used_ = 0;
  uint64_t last_record_ = 0;      // offset of the last record
  uint32_t jobs_ = 0;
  uint32_t types_ = 0;
  uint16_t last_tiling_ = 0;      // index of the last tiling job, 0 for none
};

enum class ChainCheck : uint8_t {
  Ok,
  Empty,              // the first address is 0
  Misaligned,         // a record not on a 128-byte boundary
  OutsideMemory,      // a record that does not lie wholly inside the memory given
  BadType,            // a type v9 does not have
  BadIndex,           // an index that is not the job's position in the chain
  BadDependency,      // a dependency on a job that is not earlier, or a tiling job not ordered after the previous one
  NotClean,           // a GPU-written word is not zero
  TooLong,            // more than 65535 jobs
};
const char* chain_check_name(ChainCheck check);

struct ChainSummary {
  uint32_t jobs = 0;
  uint32_t types = 0;   // bit t: a job of type t
};

// Walks the chain from `first` through `memory`, which the GPU sees at `gpu_address`, and checks every rule above. Bounded: each step moves to a
// higher index, so a loop is a BadIndex and the walk ends after at most 65535 records.
[[nodiscard]] ChainCheck check_chain(ConstByteView memory, uint64_t gpu_address, uint64_t first, ChainSummary* summary);

}  // namespace hardware::mali_valhall_jm
