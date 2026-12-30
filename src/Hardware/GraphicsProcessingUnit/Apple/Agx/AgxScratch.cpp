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

#include "AgxScratch.hpp"
#include "AgxPipelineState.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::agx {

// ------------------------------------------------------------------------------------------------------------------- helper runtime

Status AgxHelperRuntime::load_helper() {
  if (helper_.valid()) return Status::Ok;
  ByteBuffer code(allocator_);
  uint32_t halves = 0;
  const char* message = nullptr;
  const gpu::ShaderError error = agx_helper_program(code, &halves, &message);
  if (error == gpu::ShaderError::OutOfMemory) [[unlikely]] return Status::OutOfMemory;
  if (error != gpu::ShaderError::None) [[unlikely]] return Status::Invalid;
  return heap_.upload(code.view(), &helper_);
}

Status AgxHelperRuntime::prepare(AgxScratchStage stage, uint32_t dwords) {
  if (dwords == 0) [[unlikely]] return Status::Invalid;
  Stage& s = stages_[index(stage)];
  if (s.buffer.valid() && s.layout.dwords >= dwords) return Status::Ok;
  Status status = load_helper();
  if (status != Status::Ok) [[unlikely]] return status;
  // The chip's cores from the parameters (17.2): the masks are 32-bit per cluster in the scratch header's numbering.
  const AgxParamsGlobal& p = client_.params();
  uint32_t masks[uapi::kMaxClusters] = {};
  if (p.num_clusters_total == 0 || p.num_clusters_total > uapi::kMaxClusters) [[unlikely]] return Status::Invalid;
  for (uint32_t c = 0; c < p.num_clusters_total; ++c) {
    if ((p.core_masks[c] >> 32) != 0) [[unlikely]] return Status::Invalid;
    masks[c] = static_cast<uint32_t>(p.core_masks[c]);
  }
  AgxScratchConfig config;
  config.clusters = p.num_clusters_total;
  config.cores_per_cluster = p.num_cores_per_cluster;
  config.core_masks = ArrayView<const uint32_t>(masks, p.num_clusters_total);
  config.subgroups = subgroups_;
  config.dwords = dwords;
  AgxScratchLayout layout;
  status = agx_scratch_plan(config, layout);
  if (status != Status::Ok) [[unlikely]] return status;
  // The buffer is page-aligned; larger block alignments are met inside it.
  const uint64_t slack = layout.alignment > uapi::kPageBytes ? layout.alignment - uapi::kPageBytes : 0;
  if (layout.total_bytes > (1ull << 40) - slack) [[unlikely]] return Status::OutOfMemory;
  if (!retired_.reserve(retired_.count() + 1)) [[unlikely]] return Status::OutOfMemory;
  AgxClientBuffer buffer;
  status = client_.allocate(layout.total_bytes + slack, AgxHeapKind::General, false, &buffer);
  if (status != Status::Ok) [[unlikely]] return status;
  const uint64_t base = (buffer.gpu + layout.alignment - 1) & ~(layout.alignment - 1);
  // The header and block lists, written through the pages; the blocks need no initial value (a fresh buffer is zero anyway).
  ByteBuffer lists(allocator_);
  status = lists.put_zeros(layout.blocks_offset) ? Status::Ok : Status::OutOfMemory;
  if (status == Status::Ok) status = agx_scratch_write_lists(config, layout, base, lists.writable_view());
  if (status == Status::Ok) status = buffer.write(base - buffer.gpu, lists.view());
  if (status != Status::Ok) [[unlikely]] {
    client_.release(buffer);
    return status;
  }
  // A command buffer being built may still name the old memory: it is kept until release().
  if (s.buffer.valid()) (void)retired_.push_back(s.buffer);   // reserved above
  s.buffer = buffer;
  s.layout = layout;
  s.base = base;
  return Status::Ok;
}

Status AgxHelperRuntime::fields(AgxScratchStage stage, AgxHelperProgram* out) const {
  *out = AgxHelperProgram();
  const Stage& s = stages_[index(stage)];
  if (!s.buffer.valid() || !helper_.valid()) [[unlikely]] return Status::Invalid;
  return agx_helper_fields(helper_.usc_offset, false, s.base, *out) ? Status::Ok : Status::Invalid;
}

Status AgxHelperRuntime::core_state(AgxScratchStage stage, uint32_t core_id, AgxScratchCoreState* out) const {
  *out = AgxScratchCoreState();
  const Stage& s = stages_[index(stage)];
  if (!s.buffer.valid()) [[unlikely]] return Status::Invalid;
  if (core_id >= kAgxScratchCores) [[unlikely]] return Status::Range;
  // The header is 11 KiB: on the heap, not the kernel stack.
  ByteBuffer header(allocator_);
  if (!header.put_zeros(kAgxScratchHeaderBytes)) [[unlikely]] return Status::OutOfMemory;
  const Status status = s.buffer.read(s.base - s.buffer.gpu, header.writable_view());
  if (status != Status::Ok) [[unlikely]] return status;
  return agx_scratch_core_state(header.view(), core_id, *out) ? Status::Ok : Status::Invalid;
}

void AgxHelperRuntime::release() {
  for (Stage& s : stages_) {
    client_.release(s.buffer);
    s = Stage();
  }
  for (AgxClientBuffer& b : retired_) client_.release(b);
  retired_.clear();
  (void)heap_.free(helper_);
}

// ------------------------------------------------------------------------------------------------------------------- occlusion counters

Status AgxOcclusionPool::create(uint32_t counters) {
  if (buffer_.valid() || counters == 0 || counters > kAgxMaxOcclusionCounters) [[unlikely]] return Status::Invalid;
  // A fresh buffer is zero (AgxClient::allocate).
  const Status status = client_.allocate(uint64_t{counters} * 8, AgxHeapKind::General, false, &buffer_);
  if (status != Status::Ok) [[unlikely]] return status;
  count_ = counters;
  return Status::Ok;
}

Status AgxOcclusionPool::reset(uint32_t first, uint32_t count) {
  if (first > count_ || count > count_ - first) [[unlikely]] return Status::Range;
  if (count == 0) return Status::Ok;
  return agx_gem_fill(*buffer_.gem, uint64_t{first} * 8, uint64_t{count} * 8, 0);
}

Status AgxOcclusionPool::read(uint32_t index, uint64_t* out) const {
  *out = 0;
  if (index >= count_) [[unlikely]] return Status::Range;
  uint8_t bytes[8];
  const Status status = buffer_.read(uint64_t{index} * 8, ByteView(bytes, 8));
  if (status != Status::Ok) [[unlikely]] return status;
  *out = ByteReader(ConstByteView(bytes, 8)).le64();
  return Status::Ok;
}

void AgxOcclusionPool::release() {
  client_.release(buffer_);
  count_ = 0;
}

}  // namespace hardware::agx
