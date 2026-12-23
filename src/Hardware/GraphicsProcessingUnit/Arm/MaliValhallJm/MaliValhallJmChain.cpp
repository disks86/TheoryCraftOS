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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmChain.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmPack.hpp"

namespace hardware::mali_valhall_jm {

namespace {

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

// The bytes a write value job stores, by WriteValueType (1..7); 0 for a type that does not exist. The counters, the timestamp and "zero" write 64
// bits (the document gives no width for "zero": see the status file).
constexpr uint8_t kWriteValueBytes[8] = {0, 8, 8, 8, 1, 2, 4, 8};

}  // namespace

uint32_t js_features_needed(uint32_t job_types) {
  uint32_t needed = 0;
  for (uint32_t type = 0; type <= kMaxJobType; ++type) needed |= ((job_types >> type) & 1u) ? js_feature_bit(type) : 0u;
  return needed;
}

const char* chain_error_name(ChainError error) {
  switch (error) {
    case ChainError::None: return "none";
    case ChainError::NoSpace: return "no space left in the chain buffer";
    case ChainError::BadArguments: return "bad arguments";
    case ChainError::TooManyJobs: return "too many jobs in one chain";
    case ChainError::NotReady: return "chain buffer not usable";
  }
  return "unknown";
}

const char* chain_check_name(ChainCheck check) {
  switch (check) {
    case ChainCheck::Ok: return "ok";
    case ChainCheck::Empty: return "empty chain";
    case ChainCheck::Misaligned: return "job record not 128-byte aligned";
    case ChainCheck::OutsideMemory: return "job record outside the chain memory";
    case ChainCheck::BadType: return "unknown job type";
    case ChainCheck::BadIndex: return "job index out of order";
    case ChainCheck::BadDependency: return "bad job dependency";
    case ChainCheck::NotClean: return "GPU-written job words not zero";
    case ChainCheck::TooLong: return "chain too long";
  }
  return "unknown";
}

MaliValhallJmChainBuilder::MaliValhallJmChainBuilder(ByteView memory, uint64_t gpu_address) : memory_(memory), gpu_address_(gpu_address) {}

void MaliValhallJmChainBuilder::reset() {
  used_ = 0;
  last_record_ = 0;
  jobs_ = 0;
  types_ = 0;
  last_tiling_ = 0;
}

ChainError MaliValhallJmChainBuilder::add(uint32_t type, uint32_t payload_bytes, const JobOptions& options, ByteView* payload,
                                           uint64_t* job_address) {
  if (gpu_address_ == 0 || (gpu_address_ & (kJobRecordAlign - 1)) != 0) [[unlikely]] return ChainError::NotReady;
  if (!is_known_job_type(type)) [[unlikely]] return ChainError::BadArguments;
  if (jobs_ >= kMaxChainJobs) [[unlikely]] return ChainError::TooManyJobs;
  const uint32_t index = jobs_ + 1;
  if (options.dependency1 >= index) [[unlikely]] return ChainError::BadArguments;
  const uint64_t offset = align_up(used_, kJobRecordAlign);
  const uint64_t bytes = uint64_t{desc::JobHeader::kBytes} + payload_bytes;
  if (offset > memory_.size() || memory_.size() - offset < bytes) [[unlikely]] return ChainError::NoSpace;
  if (gpu_address_ > ~uint64_t{0} - offset) [[unlikely]] return ChainError::NoSpace;
  const uint64_t address = gpu_address_ + offset;

  ByteView record = memory_.subview(offset, bytes);
  record.fill(0);
  bool ok = pack::put(record, desc::JobHeader::kType, type);
  ok &= pack::put(record, desc::JobHeader::kBarrier, options.barrier ? 1 : 0);
  ok &= pack::put(record, desc::JobHeader::kSuppressPrefetch, options.suppress_prefetch ? 1 : 0);
  ok &= pack::put(record, desc::JobHeader::kRelaxDependency1, options.relax_dependency1 ? 1 : 0);
  ok &= pack::put(record, desc::JobHeader::kRelaxDependency2, options.relax_dependency2 ? 1 : 0);
  ok &= pack::put(record, desc::JobHeader::kIndex, index);
  ok &= pack::put(record, desc::JobHeader::kDependency1, options.dependency1);
  // Tiling jobs share one tiler context: each waits for the previous one (10.5).
  const bool tiling = is_tiling_job(type);
  ok &= pack::put(record, desc::JobHeader::kDependency2, tiling ? last_tiling_ : 0);
  if (!ok) [[unlikely]] return ChainError::BadArguments;   // (cannot happen: every value was checked above)
  if (jobs_ != 0) {
    ByteView previous = memory_.subview(last_record_, desc::JobHeader::kBytes);
    if (!pack::put(previous, desc::JobHeader::kNext, address)) [[unlikely]] return ChainError::BadArguments;
  }
  last_record_ = offset;
  used_ = offset + bytes;
  jobs_ = index;
  types_ |= 1u << type;
  if (tiling) last_tiling_ = static_cast<uint16_t>(index);
  if (payload) *payload = record.subview(desc::JobHeader::kBytes, payload_bytes);
  if (job_address) *job_address = address;
  return ChainError::None;
}

ChainError MaliValhallJmChainBuilder::add_null(const JobOptions& options) {
  return add(desc::JobType::kNull, 0, options, nullptr, nullptr);
}

ChainError MaliValhallJmChainBuilder::add_write_value(uint64_t target, uint32_t value_type, uint64_t immediate, const JobOptions& options) {
  if (value_type == 0 || value_type >= 8 || target == 0) [[unlikely]] return ChainError::BadArguments;
  const uint8_t width = kWriteValueBytes[value_type];
  if ((target & (width - 1u)) != 0) [[unlikely]] return ChainError::BadArguments;
  if (width < 8 && (immediate >> (8u * width)) != 0) [[unlikely]] return ChainError::BadArguments;
  ByteView payload;
  const ChainError error = add(desc::JobType::kWriteValue, desc::WriteValueJobPayload::kBytes, options, &payload, nullptr);
  if (error != ChainError::None) [[unlikely]] return error;
  bool ok = pack::put(payload, desc::WriteValueJobPayload::kAddress, target);
  ok &= pack::put(payload, desc::WriteValueJobPayload::kType, value_type);
  ok &= pack::put(payload, desc::WriteValueJobPayload::kImmediateValue, immediate);
  return ok ? ChainError::None : ChainError::BadArguments;
}

ChainError MaliValhallJmChainBuilder::add_cache_flush(const CacheFlushJob& flush, const JobOptions& options) {
  ByteView payload;
  const ChainError error = add(desc::JobType::kCacheFlush, desc::CacheFlushJobPayload::kBytes, options, &payload, nullptr);
  if (error != ChainError::None) [[unlikely]] return error;
  bool ok = pack::put(payload, desc::CacheFlushJobPayload::kCleanShaderCoreLs, flush.shader_core_ls_clean);
  ok &= pack::put(payload, desc::CacheFlushJobPayload::kInvalidateShaderCoreLs, flush.shader_core_ls_invalidate);
  ok &= pack::put(payload, desc::CacheFlushJobPayload::kInvalidateShaderCoreOther, flush.shader_core_other_invalidate);
  ok &= pack::put(payload, desc::CacheFlushJobPayload::kJobManagerClean, flush.job_manager_clean);
  ok &= pack::put(payload, desc::CacheFlushJobPayload::kJobManagerInvalidate, flush.job_manager_invalidate);
  ok &= pack::put(payload, desc::CacheFlushJobPayload::kTilerClean, flush.tiler_clean);
  ok &= pack::put(payload, desc::CacheFlushJobPayload::kTilerInvalidate, flush.tiler_invalidate);
  ok &= pack::put(payload, desc::CacheFlushJobPayload::kL2Clean, flush.l2_clean);
  ok &= pack::put(payload, desc::CacheFlushJobPayload::kL2Invalidate, flush.l2_invalidate);
  return ok ? ChainError::None : ChainError::BadArguments;
}

ChainCheck check_chain(ConstByteView memory, uint64_t gpu_address, uint64_t first, ChainSummary* summary) {
  ChainSummary local;
  ChainSummary& out = summary ? *summary : local;
  out = ChainSummary();
  if (first == 0) [[unlikely]] return ChainCheck::Empty;
  uint64_t address = first;
  uint32_t index = 0;
  uint32_t last_tiling = 0;
  while (address != 0) {
    if ((address & (kJobRecordAlign - 1)) != 0) [[unlikely]] return ChainCheck::Misaligned;
    if (index >= kMaxChainJobs) [[unlikely]] return ChainCheck::TooLong;
    if (address < gpu_address) [[unlikely]] return ChainCheck::OutsideMemory;
    const uint64_t offset = address - gpu_address;
    ConstByteView header;
    if (!memory.try_subview(offset, desc::JobHeader::kBytes, &header)) [[unlikely]] return ChainCheck::OutsideMemory;
    ++index;
    // (every field lies inside the 32-byte header: get_raw cannot fail here)
    const uint64_t type = pack::get_raw(header, desc::JobHeader::kType).value_or(~uint64_t{0});
    const uint64_t job_index = pack::get_raw(header, desc::JobHeader::kIndex).value_or(0);
    const uint64_t dependency1 = pack::get_raw(header, desc::JobHeader::kDependency1).value_or(~uint64_t{0});
    const uint64_t dependency2 = pack::get_raw(header, desc::JobHeader::kDependency2).value_or(~uint64_t{0});
    const uint64_t status = pack::get_raw(header, desc::JobHeader::kExceptionStatus).value_or(1);
    const uint64_t incomplete = pack::get_raw(header, desc::JobHeader::kFirstIncompleteTask).value_or(1);
    const uint64_t fault = pack::get_raw(header, desc::JobHeader::kFaultPointer).value_or(1);
    if (type > kMaxJobType || !is_known_job_type(static_cast<uint32_t>(type))) [[unlikely]] return ChainCheck::BadType;
    if (job_index != index) [[unlikely]] return ChainCheck::BadIndex;
    if (dependency1 >= index || dependency2 >= index) [[unlikely]] return ChainCheck::BadDependency;
    const bool tiling = is_tiling_job(static_cast<uint32_t>(type));
    if (tiling && last_tiling != 0 && dependency2 != last_tiling) [[unlikely]] return ChainCheck::BadDependency;
    if ((status | incomplete | fault) != 0) [[unlikely]] return ChainCheck::NotClean;
    if (tiling) last_tiling = index;
    out.types |= 1u << type;
    out.jobs = index;
    address = pack::get_raw(header, desc::JobHeader::kNext).value_or(1);
  }
  return ChainCheck::Ok;
}

}  // namespace hardware::mali_valhall_jm
