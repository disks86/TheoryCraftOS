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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfContext.hpp"

namespace hardware::mali_csf {

namespace {

// The stream memory as 64-bit instructions. Safe: DMA memory is at least cache-line aligned (DmaBuffer::allocate), its size a multiple of the page,
// and it lives as long as the ContextMemory the view is taken from (the job memory, kept until destroy()).
ArrayView<uint64_t> instruction_words(ByteView bytes) {
  return ArrayView<uint64_t>(reinterpret_cast<uint64_t*>(bytes.data()), bytes.size() / sizeof(uint64_t));
}

constexpr uint64_t kPage = 4096;

}  // namespace

MaliCsfContext::MaliCsfContext(MaliCsfDevice& device, allocators::IAllocator& allocator)
    : device_(device), allocator_(allocator), memory_(allocator) {}

Status MaliCsfContext::create(GroupPriority priority) {
  if (ready_ || device_.state() != DeviceState::Active || device_.mcu() == nullptr) [[unlikely]]
    return Status::InvalidArgument;
  if (!encoding_.resolve(device_.id().arch_major)) [[unlikely]] return Status::Unsupported;
  const InterfaceLayout& layout = device_.mcu()->layout();
  if (layout.group_num == 0) [[unlikely]] return Status::InvalidArgument;
  cs_reg_count_ = layout.stream(0, 0).work_registers();
  Status s = device_.create_vm(0, &vm_);
  if (s != Status::Ok) [[unlikely]] return s;
  have_vm_ = true;
  const GpuInfo& info = device_.info();
  const DeviceQueue queue{0, kContextRingBytes};
  DeviceGroup group;
  group.vm = vm_;
  group.priority = priority;
  group.compute_core_mask = group.fragment_core_mask = info.shader_present;
  group.tiler_core_mask = info.tiler_present;
  group.max_compute_cores = group.max_fragment_cores = static_cast<uint32_t>(__builtin_popcountll(info.shader_present));
  group.max_tiler_cores = static_cast<uint32_t>(__builtin_popcountll(info.tiler_present));
  group.queues = ArrayView<const DeviceQueue>(&queue, 1);
  s = device_.create_group(group, &group_);
  if (s != Status::Ok) [[unlikely]] {
    destroy();
    return s;
  }
  have_group_ = true;
  ready_ = true;
  s = allocate(uint64_t{kContextStreamWords} * sizeof(uint64_t), kMapNoExec, &stream_);
  if (s == Status::Ok) s = allocate(kContextArenaBytes, kMapNoExec, &arena_);
  if (s != Status::Ok) [[unlikely]] {
    destroy();
    return s;
  }
  return Status::Ok;
}

void MaliCsfContext::destroy() {
  ready_ = false;
  if (have_group_) (void)device_.destroy_group(group_);   // (its queue's jobs end with it)
  have_group_ = false;
  stream_ = arena_ = tls_ = wls_ = nullptr;
  stream_bytes_ = 0;
  last_job_ = 0;
  ObjectCursor cursor;
  while (memory_.first(&cursor)) {
    ContextMemory* memory = memory_.element(cursor);
    release_memory(memory);
    if (memory_.contains(memory)) [[unlikely]] {
      // (the device could not take a stale buffer: kMaxStaleBuffers are waiting for a reset already. The memory may still be reachable by the GPU
      // through a stale TLB entry, so it is not freed: the device's next reset empties the TLBs, and the device keeps the reset pending.)
      device_.request_reset();
      device_.service();
      release_memory(memory);
      if (memory_.contains(memory)) break;
    }
  }
  if (have_vm_ && memory_.count() == 0) {
    if (device_.destroy_vm(vm_) == Status::Ok) have_vm_ = false;
  }
}

Status MaliCsfContext::allocate(uint64_t bytes, uint64_t flags, ContextMemory** out) {
  *out = nullptr;
  if (!ready_ || bytes == 0 || bytes > (uint64_t{1} << 40)) [[unlikely]] return Status::InvalidArgument;
  MaliCsfVm* vm = device_.vm(vm_);
  if (vm == nullptr) [[unlikely]] return Status::InvalidArgument;
  ContextMemory* memory = memory_.emplace();
  if (memory == nullptr) [[unlikely]] return Status::OutOfMemory;
  const uint64_t rounded = (bytes + kPage - 1) & ~(kPage - 1);
  if (!memory->buffer.allocate(allocator_, rounded, kPage)) [[unlikely]] {
    (void)memory_.erase(memory);
    return Status::OutOfMemory;
  }
  memory->buffer.clean();   // (zeroed by allocate(): the GPU must not see older contents)
  memory->flags = flags;
  const Status s = vm->map_auto(memory->buffer, flags, &memory->va);
  if (s != Status::Ok) [[unlikely]] {
    // (MmuStuck with the tables written: it is mapped, so it goes through the unmap and is kept)
    release_memory(memory);
    return s;
  }
  *out = memory;
  return Status::Ok;
}

void MaliCsfContext::free(ContextMemory* memory) {
  if (memory == nullptr || !memory_.contains(memory)) [[unlikely]] return;
  if (memory == stream_ || memory == arena_ || memory == tls_ || memory == wls_) [[unlikely]] return;   // (the job memory goes at destroy())
  release_memory(memory);
}

void MaliCsfContext::release_memory(ContextMemory* memory) {
  MaliCsfVm* vm = have_vm_ ? device_.vm(vm_) : nullptr;
  bool stuck = false;
  if (memory->va != 0 && vm != nullptr) stuck |= vm->unmap(memory->va, memory->buffer.size()) == Status::MmuStuck;
  memory->va = 0;
  const bool was_stale = memory->stale;
  if (stuck || was_stale) [[unlikely]] {
    // The GPU may still hold TLB entries for it (9.4): the device keeps it until its next reset.
    if (device_.retire_buffer(memory->buffer) != Status::Ok) {
      if (!was_stale) ++stale_count_;
      memory->stale = true;   // (kept here, handed over later)
      return;
    }
    if (was_stale) --stale_count_;
  }
  (void)memory_.erase(memory);
}

Status MaliCsfContext::submit(uint64_t stream_va, uint32_t bytes, uint64_t* fence) {
  *fence = 0;
  if (!ready_ || stream_va == 0 || (stream_va & 63) != 0 || bytes == 0 || (bytes & 7) != 0) [[unlikely]] return Status::InvalidArgument;
  SubmitRequest request;
  request.stream_addr = stream_va;
  request.stream_size = bytes;
  SubmitResult result;
  const Status s = device_.submit(group_, 0, request, &result);
  if (s != Status::Ok) [[unlikely]] return s;
  *fence = result.fence;
  return Status::Ok;
}

Status MaliCsfContext::wait(uint64_t fence, uint64_t timeout_us) {
  if (!have_group_ || fence == 0 || device_.scheduler() == nullptr) [[unlikely]] return Status::InvalidArgument;
  driver::FenceStatus status = driver::FenceStatus::TimedOut;
  const Status s = device_.scheduler()->wait(group_, 0, fence, timeout_us, &status);
  if (s != Status::Ok) [[unlikely]] return Status::Lost;
  if (status == driver::FenceStatus::Done) return Status::Ok;
  if (status == driver::FenceStatus::TimedOut) return Status::Timeout;
  return Status::Lost;
}

JobError MaliCsfContext::job_error(uint64_t fence) {
  if (!have_group_ || device_.scheduler() == nullptr) [[unlikely]] return JobError::Invalid;
  return device_.scheduler()->job_error(group_, 0, fence);
}

Status MaliCsfContext::ensure_scratch(ContextMemory** memory, uint64_t bytes) {
  if (bytes == 0 || (*memory != nullptr && (*memory)->bytes() >= bytes)) return Status::Ok;
  ContextMemory* old = *memory;
  *memory = nullptr;
  if (old != nullptr) release_memory(old);
  return allocate(bytes, kMapNoExec, memory);
}

Status MaliCsfContext::job_memory_free() {
  if (last_job_ == 0) return Status::Ok;
  const Status s = wait(last_job_, 0);
  if (s == Status::Timeout) return Status::Busy;
  last_job_ = 0;   // (done or failed: either way the GPU is finished with the job memory)
  return Status::Ok;
}

Status MaliCsfContext::submit_dispatch(const ComputeDispatch& dispatch, uint64_t* fence) {
  *fence = 0;
  if (!ready_) [[unlikely]] return Status::InvalidArgument;
  Status s = job_memory_free();
  if (s != Status::Ok) return s;
  const GpuInfo& info = device_.info();
  ComputeStorage storage;
  s = compute_storage(info, dispatch.program, dispatch.groups, &storage);
  if (s != Status::Ok) [[unlikely]] return s;
  s = ensure_scratch(&tls_, storage.tls_bytes);
  if (s == Status::Ok) s = ensure_scratch(&wls_, storage.wls_bytes);
  if (s != Status::Ok) [[unlikely]] return s;
  ComputeDispatch job = dispatch;
  job.tls_va = storage.tls_bytes ? tls_->va : 0;
  job.wls_va = storage.wls_bytes ? wls_->va : 0;

  DescriptorArena arena(arena_->host(), arena_->va);
  CsBuilder stream(encoding_, instruction_words(stream_->host()), cs_reg_count_);
  const uint32_t zero_reg = stream.usable_registers() - 1;   // holds 0: the end-of-job flush is never skipped (10.9)
  stream.select_scoreboards(kEndpointScoreboard, kOtherScoreboard);
  stream.request_resources(kResourceCompute);
  ComputeEncoded encoded;
  s = encode_compute(info, device_.id().arch_major, job, arena, stream, &encoded);
  if (s != Status::Ok) [[unlikely]] return s;
  stream.move32(zero_reg, 0);
  stream.flush_caches(kCsFlushClean, kCsFlushClean, 0, 1u << kEndpointScoreboard, kOtherScoreboard, zero_reg);
  stream.wait(1u << kOtherScoreboard);
  stream.request_resources(0);
  if (!stream.finish()) [[unlikely]] return Status::Unsupported;
  stream_bytes_ = stream.bytes();
  arena_->clean();
  stream_->clean();
  s = submit(stream_->va, stream_bytes_, fence);
  if (s != Status::Ok) [[unlikely]] return s;
  last_job_ = *fence;
  return Status::Ok;
}

Status MaliCsfContext::dispatch(const ComputeDispatch& dispatch, uint64_t timeout_us) {
  uint64_t fence = 0;
  const Status s = submit_dispatch(dispatch, &fence);
  if (s != Status::Ok) [[unlikely]] return s;
  return wait(fence, timeout_us);
}

}  // namespace hardware::mali_csf
