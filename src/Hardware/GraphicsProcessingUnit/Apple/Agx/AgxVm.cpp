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

#include "AgxVm.hpp"

namespace hardware::agx {

using namespace vm;
using uat::kPageBytes;
using uat::Protection;

AgxVm::AgxVm(allocators::IAllocator& allocator, IAgxTlb& tlb, uint32_t oas, uint32_t id)
    : allocator_(allocator), tlb_(tlb), tables_(allocator, oas, false), id_(id) {}

Status AgxVm::create(uint64_t kernel_start, uint64_t kernel_end) {
  kernel::ScopedMutex guard(lock_);
  if (tables_.ready()) [[unlikely]] return Status::Busy;
  if (((kernel_start | kernel_end) & (kPageBytes - 1)) != 0) [[unlikely]] return Status::Invalid;
  if (kernel_start < kWindowStart || kernel_end > kWindowEnd || kernel_end <= kernel_start) [[unlikely]] return Status::Invalid;
  if (kernel_end - kernel_start < kKernelMinBytes) [[unlikely]] return Status::Invalid;

  Status status = tables_.allocate_root();
  if (status != Status::Ok) [[unlikely]] return status;
  if (!reserved_.allocate(allocator_, kPageBytes, kPageBytes)) [[unlikely]] {
    tables_.shutdown();
    return Status::OutOfMemory;
  }
  status = map_locked(kReservedPage, reserved_.bus(), kPageBytes, Protection::GpuSharedRw, false);

  // 9.1.6: aligned inwards to 32 KiB, the lower half for GPU-shared objects, the upper half for firmware-and-GPU private ones.
  const uint64_t start = (kernel_start + kKernelAlign - 1) & ~(kKernelAlign - 1);
  const uint64_t end = kernel_end & ~(kKernelAlign - 1);
  const uint64_t half = (end - start) / 2;   // a multiple of 16 KiB: both ends are 32 KiB aligned
  const AgxHeap::Config configs[2] = {
      {start, half, kGpuHeapChunk, Protection::GpuSharedRw, false},
      {start + half, end - start - half, kFirmwareHeapChunk, Protection::GpuFwPrivateRw, false},
  };
  for (uint32_t i = 0; i < 2 && status == Status::Ok; ++i) {
    heaps_[i] = UniquePointer<AgxHeap>::make(allocator_, allocator_, locked_mapper_, configs[i]);
    if (!heaps_[i]) [[unlikely]] status = Status::OutOfMemory;
  }
  if (status != Status::Ok) [[unlikely]] {
    for (UniquePointer<AgxHeap>& heap : heaps_) heap.reset();
    reserved_.release();
    tables_.shutdown();
    return status;
  }
  kernel_start_ = kernel_start;
  kernel_end_ = kernel_end;
  return Status::Ok;
}

void AgxVm::destroy_now() {
  kernel::ScopedMutex guard(lock_);
  for (UniquePointer<AgxHeap>& heap : heaps_) {
    if (heap) heap->shutdown();
    heap.reset();
  }
  reserved_.release();
  tables_.shutdown();
  kernel_start_ = kernel_end_ = 0;
}

Status AgxVm::destroy() {
  if (context() != 0) [[unlikely]] return Status::Busy;
  destroy_now();
  return Status::Ok;
}

void AgxVm::invalidate(uint64_t va, uint64_t bytes) {
  const uint32_t asid = context();
  if (asid != 0) uat_invalidate_range(tlb_, asid, va, bytes >> uat::kPageShift);
}

Status AgxVm::map_locked(uint64_t va, uint64_t physical, uint64_t bytes, Protection protection, bool repeat) {
  const Status mapped = tables_.map(va, physical, bytes, protection, true, repeat);
  if (mapped != Status::Ok) [[unlikely]] return mapped;
  invalidate(va, bytes);
  return Status::Ok;
}

Status AgxVm::unmap_locked(uint64_t va, uint64_t bytes) {
  const uint32_t bound = context();
  if (flush_ != nullptr && bound != 0) {
    bool cached = false;
    const Status remapped = tables_.make_uncached(va, bytes, &cached);
    if (remapped != Status::Ok) [[unlikely]] return remapped;
    if (cached) {
      invalidate(va, bytes);
      const Status flushed = flush_->flush(bound, tables_.root_bus(), va, bytes);
      if (flushed != Status::Ok) [[unlikely]] return flushed;
    }
  }
  const Status cleared = tables_.unmap(va, bytes);
  if (cleared != Status::Ok) [[unlikely]] return cleared;
  invalidate(va, bytes);
  return Status::Ok;
}

Status AgxVm::map(uint64_t va, uint64_t physical, uint64_t bytes, Protection protection, bool repeat) {
  kernel::ScopedMutex guard(lock_);
  return map_locked(va, physical, bytes, protection, repeat);
}

Status AgxVm::unmap(uint64_t va, uint64_t bytes) {
  kernel::ScopedMutex guard(lock_);
  return unmap_locked(va, bytes);
}

Status AgxVm::bind(ArrayView<const uint64_t> object_pages, uint32_t flags, uint64_t offset, uint64_t range, uint64_t addr) {
  kernel::ScopedMutex guard(lock_);
  if (!tables_.ready()) [[unlikely]] return Status::Invalid;
  if ((flags & ~kBindKnown) != 0) [[unlikely]] return Status::Invalid;
  const bool unbinding = (flags & kBindUnbind) != 0;
  if (range == 0 || ((range | addr) & (kPageBytes - 1)) != 0) [[unlikely]] return Status::Invalid;
  if (!unbinding && (offset & (kPageBytes - 1)) != 0) [[unlikely]] return Status::Invalid;
  if (range > ~addr) [[unlikely]] return Status::Invalid;
  const uint64_t end = addr + range;
  if (addr < kWindowStart || end > kWindowEnd) [[unlikely]] return Status::Invalid;
  if (addr < kernel_end_ && end > kernel_start_) [[unlikely]] return Status::Invalid;   // the VM's kernel range is the kernel's
  if (unbinding) return unmap_locked(addr, range);

  const bool read = (flags & kBindRead) != 0, write = (flags & kBindWrite) != 0;
  if (!read && !write) [[unlikely]] return Status::Invalid;
  const Protection protection = read && write ? Protection::GpuSharedRw : read ? Protection::GpuSharedRo : Protection::GpuSharedWo;
  const bool single = (flags & kBindSinglePage) != 0;
  const uint64_t object_bytes = object_pages.size() * kPageBytes;
  const uint64_t span = single ? kPageBytes : range;
  if (offset > object_bytes || span > object_bytes - offset) [[unlikely]] return Status::Invalid;
  for (uint64_t page = offset / kPageBytes, last = page + span / kPageBytes; page < last; ++page)
    if ((object_pages[page] & (kPageBytes - 1)) != 0) [[unlikely]] return Status::Invalid;

  // A bind replaces whatever was mapped in the range.
  Status status = unmap_locked(addr, range);
  if (status != Status::Ok) [[unlikely]] return status;
  if (single) {
    status = map_locked(addr, object_pages[offset / kPageBytes], range, protection, true);
  } else {
    // Runs of physically contiguous pages are mapped in one call.
    uint64_t done = 0;
    while (done < range && status == Status::Ok) {
      const uint64_t first = (offset + done) / kPageBytes;
      uint64_t run = 1;
      while (done + run * kPageBytes < range && object_pages[first + run] == object_pages[first] + run * kPageBytes) ++run;
      status = map_locked(addr + done, object_pages[first], run * kPageBytes, protection, false);
      done += run * kPageBytes;
    }
  }
  if (status != Status::Ok) [[unlikely]] (void)unmap_locked(addr, range);
  return status;
}

Status AgxVm::allocate(AgxVmHeap which, uint64_t bytes, uint64_t alignment, AgxAllocation* out) {
  kernel::ScopedMutex guard(lock_);
  *out = AgxAllocation();
  const uint32_t index = static_cast<uint32_t>(which);
  if (index >= 2 || !heaps_[index]) [[unlikely]] return Status::Invalid;
  return heaps_[index]->allocate(bytes, alignment, out);
}

Status AgxVm::free(AgxVmHeap which, uint64_t gpu) {
  kernel::ScopedMutex guard(lock_);
  const uint32_t index = static_cast<uint32_t>(which);
  if (index >= 2 || !heaps_[index]) [[unlikely]] return Status::Invalid;
  return heaps_[index]->free(gpu);
}

}  // namespace hardware::agx
