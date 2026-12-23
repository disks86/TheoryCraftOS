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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostJobs.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDescriptorPack.hpp"

namespace hardware::mali_bifrost {

namespace {

namespace hdr = desc::common::job_header;
namespace wv = desc::common::write_value_job_payload;
namespace cf = desc::common::cache_flush_job_payload;
namespace jt = desc::common::job_type;
namespace wvt = desc::common::write_value_type;

[[nodiscard]] bool header_ok(const JobHeader& header) {
  if (header.type > jt::kIndexedVertex) [[unlikely]] return false;
  if (header.index == 0) [[unlikely]] return false;
  // Dependencies name jobs that come earlier in the chain (section 10), which have smaller indices.
  if (header.dependency1 >= header.index || header.dependency2 >= header.index) [[unlikely]] return false;
  if ((header.next & (kJobAlignment - 1)) != 0) [[unlikely]] return false;
  return true;
}

// The immediate's width per write type, 0 for the types that write no immediate.
[[nodiscard]] bool immediate_fits(uint32_t type, uint64_t immediate) {
  switch (type) {
    case wvt::kCycleCounter:
    case wvt::kSystemTimestamp:
    case wvt::kZero: return true;   // (the immediate is not used)
    case wvt::kImmediate8: return immediate <= 0xFF;
    case wvt::kImmediate16: return immediate <= 0xFFFF;
    case wvt::kImmediate32: return immediate <= 0xFFFFFFFFu;
    case wvt::kImmediate64: return true;
    default: return false;
  }
}

}  // namespace

bool write_job_header(ByteView job, const JobHeader& header) {
  if (job.size() < hdr::kSize || !header_ok(header)) [[unlikely]] return false;
  job.first(hdr::kSize).fill(0);
  const ByteView h = job.first(hdr::kSize);
  bool ok = desc::pack(h, hdr::kIs64b, hdr::kIs64b.default_value);
  ok &= desc::pack(h, hdr::kType, header.type);
  ok &= desc::pack(h, hdr::kBarrier, header.barrier ? 1 : 0);
  ok &= desc::pack(h, hdr::kSuppressPrefetch, header.suppress_prefetch ? 1 : 0);
  ok &= desc::pack(h, hdr::kIndex, header.index);
  ok &= desc::pack(h, hdr::kDependency1, header.dependency1);
  ok &= desc::pack(h, hdr::kDependency2, header.dependency2);
  ok &= desc::pack(h, hdr::kNext, header.next);
  return ok;
}

bool write_null_job(ByteView job, const JobHeader& header) {
  if (job.size() < kJobBytes || header.type != jt::kNull || !header_ok(header)) [[unlikely]] return false;
  job.first(kJobBytes).fill(0);
  return write_job_header(job, header);
}

bool write_write_value_job(ByteView job, JobHeader header, const WriteValue& value) {
  header.type = jt::kWriteValue;
  if (job.size() < kJobBytes || !header_ok(header) || !immediate_fits(value.type, value.immediate)) [[unlikely]] return false;
  job.first(kJobBytes).fill(0);
  if (!write_job_header(job, header)) [[unlikely]] return false;
  const ByteView payload = job.subview(desc::common::write_value_job::kPayload, wv::kSize);
  bool ok = desc::pack(payload, wv::kAddress, value.address);
  ok &= desc::pack(payload, wv::kType, value.type);
  ok &= desc::pack(payload, wv::kImmediateValue, value.immediate);
  return ok;
}

bool write_cache_flush_job(ByteView job, JobHeader header, const CacheFlush& flush) {
  header.type = jt::kCacheFlush;
  if (job.size() < kJobBytes || !header_ok(header)) [[unlikely]] return false;
  job.first(kJobBytes).fill(0);
  if (!write_job_header(job, header)) [[unlikely]] return false;
  const ByteView payload = job.subview(desc::common::cache_flush_job::kPayload, cf::kSize);
  bool ok = desc::pack(payload, cf::kCleanShaderCoreLS, flush.clean_shader_core_ls);
  ok &= desc::pack(payload, cf::kInvalidateShaderCoreLS, flush.invalidate_shader_core_ls);
  ok &= desc::pack(payload, cf::kInvalidateShaderCoreOther, flush.invalidate_shader_core_other);
  ok &= desc::pack(payload, cf::kJobManagerClean, flush.job_manager_clean);
  ok &= desc::pack(payload, cf::kJobManagerInvalidate, flush.job_manager_invalidate);
  ok &= desc::pack(payload, cf::kTilerClean, flush.tiler_clean);
  ok &= desc::pack(payload, cf::kTilerInvalidate, flush.tiler_invalidate);
  ok &= desc::pack(payload, cf::kL2Clean, flush.l2_clean);
  ok &= desc::pack(payload, cf::kL2Invalidate, flush.l2_invalidate);
  return ok;
}

bool set_job_next(ByteView job, uint64_t next) {
  if ((next & (kJobAlignment - 1)) != 0) [[unlikely]] return false;
  return desc::pack(job, hdr::kNext, next);
}

bool read_job_status(ConstByteView job, JobStatus* out) {
  uint64_t status = 0, task = 0, fault = 0;
  if (!desc::unpack(job, hdr::kExceptionStatus, &status) || !desc::unpack(job, hdr::kFirstIncompleteTask, &task) ||
      !desc::unpack(job, hdr::kFaultPointer, &fault)) [[unlikely]]
    return false;
  out->exception_status = static_cast<uint32_t>(status);
  out->first_incomplete_task = static_cast<uint32_t>(task);
  out->fault_pointer = fault;
  return true;
}

bool read_job_header(ConstByteView job, JobHeader* out) {
  uint64_t type = 0, barrier = 0, prefetch = 0, index = 0, d1 = 0, d2 = 0, next = 0;
  if (!desc::unpack(job, hdr::kType, &type) || !desc::unpack(job, hdr::kBarrier, &barrier) || !desc::unpack(job, hdr::kSuppressPrefetch, &prefetch) ||
      !desc::unpack(job, hdr::kIndex, &index) || !desc::unpack(job, hdr::kDependency1, &d1) || !desc::unpack(job, hdr::kDependency2, &d2) ||
      !desc::unpack(job, hdr::kNext, &next)) [[unlikely]]
    return false;
  out->type = static_cast<uint32_t>(type);
  out->barrier = barrier != 0;
  out->suppress_prefetch = prefetch != 0;
  out->index = static_cast<uint16_t>(index);
  out->dependency1 = static_cast<uint16_t>(d1);
  out->dependency2 = static_cast<uint16_t>(d2);
  out->next = next;
  return true;
}

}  // namespace hardware::mali_bifrost
