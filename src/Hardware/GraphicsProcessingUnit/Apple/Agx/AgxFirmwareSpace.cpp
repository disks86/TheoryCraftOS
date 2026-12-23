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

#include "AgxFirmwareSpace.hpp"
#include "AgxBarriers.hpp"

namespace hardware::agx {

using namespace fwspace;
using uat::kPageBytes;
using uat::Protection;

namespace {
// The bytes of the firmware's upper first-level table that belong to the OS: everything after the two entries Apple's boot firmware set up.
constexpr uint64_t kKeptRootBytes = 0x10;

struct HeapRange {
  uint64_t base, bytes;
  Protection protection;
  bool deferred;   // the firmware may cache these objects (10.10)
};
constexpr HeapRange kHeapRanges[AgxFirmwareSpace::kHeapCount] = {
    {kPrivateBase, kGpuReadOnlyBase - kPrivateBase, Protection::FwPrivateRw, true},
    {kGpuReadOnlyBase, kSharedBase - kGpuReadOnlyBase, Protection::GpuRoFwPrivateRw, true},
    {kSharedBase, kSharedReadOnlyBase - kSharedBase, Protection::FwSharedRw, false},
    {kSharedReadOnlyBase, kGpuBase - kSharedReadOnlyBase, Protection::FwSharedRo, false},
    {kGpuBase, kRtkitBase - kGpuBase, Protection::GpuFwSharedRw, false},
};
}  // namespace

AgxFirmwareSpace::AgxFirmwareSpace(allocators::IAllocator& allocator, IAgxTlb& tlb, uint32_t oas)
    : allocator_(allocator), tlb_(tlb), upper_(allocator, oas, true), lower_(allocator, oas, false) {}

Status AgxFirmwareSpace::initialize(ByteView pagetables, uint64_t pagetables_bus) {
  kernel::ScopedMutex guard(lock_);
  if (ready()) [[unlikely]] return Status::Busy;
  if (pagetables.size() < kPageBytes) [[unlikely]] return Status::Invalid;
  ByteView root = pagetables.first(kPageBytes);
  const Status attached = upper_.attach_root(root, pagetables_bus, false);
  if (attached != Status::Ok) [[unlikely]] return attached;
  root.subview(kKeptRootBytes, kPageBytes - kKeptRootBytes).fill(0);
  root_ = root;
  Status status = lower_.allocate_root();
  if (status == Status::Ok) {
    if (!rtkit_.reset(kRtkitBase, kTimestampBase - kRtkitBase) || !timestamps_.reset(kTimestampBase, kTimestampEnd - kTimestampBase) ||
        !mmio_.reset(kMmioBase, kMmioEnd - kMmioBase)) [[unlikely]] {
      status = Status::Invalid;
    }
  }
  for (uint32_t i = 0; i < kHeapCount && status == Status::Ok; ++i) {
    AgxHeap::Config config;
    config.base = kHeapRanges[i].base;
    config.bytes = kHeapRanges[i].bytes;
    config.chunk_bytes = kKernelChunkBytes;
    config.protection = kHeapRanges[i].protection;
    config.deferred_free = kHeapRanges[i].deferred;
    heaps_[i] = UniquePointer<AgxHeap>::make(allocator_, allocator_, locked_mapper_, config);
    if (!heaps_[i]) [[unlikely]] status = Status::OutOfMemory;
  }
  if (status != Status::Ok) [[unlikely]] {
    for (UniquePointer<AgxHeap>& heap : heaps_) heap.reset();
    lower_.shutdown();
    upper_.shutdown();
    root_ = ByteView();
  }
  return status;
}

void AgxFirmwareSpace::install(AgxTtbs& ttbs) {
  tlb_.invalidate_all();
  tlb_.sync();
  ttbs.install_firmware_context(lower_.root_bus(), upper_.root_bus());
}

void AgxFirmwareSpace::shutdown() {
  kernel::ScopedMutex guard(lock_);
  flush_ = nullptr;   // only after the firmware stopped: nothing left to flush
  for (UniquePointer<AgxHeap>& heap : heaps_) {
    if (heap) heap->shutdown();
    heap.reset();
  }
  if (buffer_manager_.valid()) {
    (void)unmap_locked(kBufferManagerLower, kPageBytes);
    (void)unmap_locked(kBufferManagerUpper, kPageBytes);
    buffer_manager_.release();
  }
  // The windows' mappings go with the tables; the firmware's root must not keep pointing at tables that are freed below.
  if (!root_.empty()) root_.subview(kKeptRootBytes, kPageBytes - kKeptRootBytes).fill(0);
  root_ = ByteView();
  const bool had_tables = lower_.ready();
  lower_.shutdown();
  upper_.shutdown();
  (void)rtkit_.reset(kRtkitBase, kTimestampBase - kRtkitBase);
  (void)timestamps_.reset(kTimestampBase, kTimestampEnd - kTimestampBase);
  (void)mmio_.reset(kMmioBase, kMmioEnd - kMmioBase);
  if (had_tables) {
    full_barrier();
    tlb_.invalidate_all();
    tlb_.sync();
  }
}

Status AgxFirmwareSpace::map_locked(uint64_t va, uint64_t physical, uint64_t bytes, Protection protection, bool repeat) {
  if (!ready()) [[unlikely]] return Status::Invalid;
  const Status mapped = half(va).map(va, physical, bytes, protection, false, repeat);
  if (mapped != Status::Ok) [[unlikely]] return mapped;
  uat_invalidate_range(tlb_, 0, va, bytes >> uat::kPageShift);
  return Status::Ok;
}

void AgxFirmwareSpace::set_cache_flush(IAgxCacheFlush* flush) {
  kernel::ScopedMutex guard(lock_);
  flush_ = flush;
}

Status AgxFirmwareSpace::unmap_locked(uint64_t va, uint64_t bytes) {
  if (!ready()) [[unlikely]] return Status::Invalid;
  if (flush_ != nullptr) {
    bool cached = false;
    const Status remapped = half(va).make_uncached(va, bytes, &cached);
    if (remapped != Status::Ok) [[unlikely]] return remapped;
    if (cached) {
      uat_invalidate_range(tlb_, 0, va, bytes >> uat::kPageShift);
      const Status flushed = flush_->flush(0, 0, va, bytes);
      if (flushed != Status::Ok) [[unlikely]] return flushed;
    }
  }
  const Status cleared = half(va).unmap(va, bytes);
  if (cleared != Status::Ok) [[unlikely]] return cleared;
  uat_invalidate_range(tlb_, 0, va, bytes >> uat::kPageShift);
  return Status::Ok;
}

Status AgxFirmwareSpace::map(uint64_t va, uint64_t physical, uint64_t bytes, Protection protection, bool repeat) {
  kernel::ScopedMutex guard(lock_);
  return map_locked(va, physical, bytes, protection, repeat);
}

Status AgxFirmwareSpace::unmap(uint64_t va, uint64_t bytes) {
  kernel::ScopedMutex guard(lock_);
  return unmap_locked(va, bytes);
}

Status AgxFirmwareSpace::allocate(AgxKernelHeap which, uint64_t bytes, uint64_t alignment, AgxAllocation* out) {
  kernel::ScopedMutex guard(lock_);
  *out = AgxAllocation();
  const uint32_t index = static_cast<uint32_t>(which);
  if (index >= kHeapCount || !heaps_[index]) [[unlikely]] return Status::Invalid;
  return heaps_[index]->allocate(bytes, alignment, out);
}

Status AgxFirmwareSpace::free(AgxKernelHeap which, uint64_t gpu) {
  kernel::ScopedMutex guard(lock_);
  const uint32_t index = static_cast<uint32_t>(which);
  if (index >= kHeapCount || !heaps_[index]) [[unlikely]] return Status::Invalid;
  return heaps_[index]->free(gpu);
}

bool AgxFirmwareSpace::object_cache_flush_wanted() {
  kernel::ScopedMutex guard(lock_);
  bool wanted = false;
  for (const UniquePointer<AgxHeap>& heap : heaps_) wanted |= heap && heap->flush_wanted();
  return wanted;
}

void AgxFirmwareSpace::object_cache_flushed() {
  kernel::ScopedMutex guard(lock_);
  for (UniquePointer<AgxHeap>& heap : heaps_)
    if (heap) heap->release_pending();
}

ByteView AgxFirmwareSpace::cpu_view(AgxKernelHeap which, uint64_t gpu, uint64_t bytes) {
  kernel::ScopedMutex guard(lock_);
  const uint32_t index = static_cast<uint32_t>(which);
  if (index >= kHeapCount || !heaps_[index]) return ByteView();
  return heaps_[index]->cpu_view(gpu, bytes);
}

Status AgxFirmwareSpace::map_rtkit_buffer(uint64_t bus, uint64_t bytes, uint64_t* va) {
  kernel::ScopedMutex guard(lock_);
  *va = 0;
  if (bytes == 0 || ((bus | bytes) & (kPageBytes - 1)) != 0) [[unlikely]] return Status::Invalid;
  const Optional<uint64_t> address = rtkit_.allocate(bytes, kPageBytes);
  if (!address.has_value()) [[unlikely]] return Status::OutOfMemory;
  const Status mapped = map_locked(address.value(), bus, bytes, Protection::FwSharedRw, false);
  if (mapped != Status::Ok) [[unlikely]] {
    (void)rtkit_.release(address.value());
    return mapped;
  }
  *va = address.value();
  return Status::Ok;
}

Status AgxFirmwareSpace::unmap_window(RangeAllocator<256>& window, uint64_t va, uint64_t guard) {
  const Optional<RangeAllocator<256>::Range> range = window.allocation_containing(va & ~(kPageBytes - 1));
  if (!range.has_value() || range.value().start != (va & ~(kPageBytes - 1))) [[unlikely]] return Status::Invalid;
  const Status cleared = unmap_locked(range.value().start, range.value().bytes - guard);
  if (cleared != Status::Ok) [[unlikely]] return cleared;
  (void)window.release(range.value().start);
  return Status::Ok;
}

Status AgxFirmwareSpace::unmap_rtkit_buffer(uint64_t va) {
  kernel::ScopedMutex guard(lock_);
  return unmap_window(rtkit_, va, 0);
}

Status AgxFirmwareSpace::map_timestamps(ArrayView<const uint64_t> pages, uint64_t* va) {
  kernel::ScopedMutex guard(lock_);
  *va = 0;
  if (pages.empty() || pages.size() > (kTimestampEnd - kTimestampBase) / kPageBytes) [[unlikely]] return Status::Invalid;
  for (uint64_t page : pages)
    if ((page & (kPageBytes - 1)) != 0) [[unlikely]] return Status::Invalid;
  const uint64_t bytes = pages.size() * kPageBytes;
  const Optional<uint64_t> address = timestamps_.allocate(bytes, kPageBytes);
  if (!address.has_value()) [[unlikely]] return Status::OutOfMemory;
  uint64_t done = 0;
  Status status = Status::Ok;
  for (uint64_t page : pages) {
    status = half(address.value()).map(address.value() + done, page, kPageBytes, Protection::FwSharedRw, false, false);
    if (status != Status::Ok) [[unlikely]] break;
    done += kPageBytes;
  }
  if (status != Status::Ok) [[unlikely]] {
    if (done) (void)half(address.value()).unmap(address.value(), done);
    (void)timestamps_.release(address.value());
    uat_invalidate_range(tlb_, 0, address.value(), bytes >> uat::kPageShift);
    return status;
  }
  uat_invalidate_range(tlb_, 0, address.value(), bytes >> uat::kPageShift);
  *va = address.value();
  return Status::Ok;
}

Status AgxFirmwareSpace::unmap_timestamps(uint64_t va) {
  kernel::ScopedMutex guard(lock_);
  return unmap_window(timestamps_, va, 0);
}

Status AgxFirmwareSpace::map_mmio(uint64_t physical, uint64_t bytes, bool writable, uint64_t* va) {
  const uint64_t pieces[1] = {physical};
  return map_mmio_copies(ArrayView<const uint64_t>(pieces), bytes, writable, va);
}

Status AgxFirmwareSpace::map_mmio_copies(ArrayView<const uint64_t> copies, uint64_t bytes, bool writable, uint64_t* va) {
  kernel::ScopedMutex guard(lock_);
  *va = 0;
  if (copies.empty() || bytes == 0) [[unlikely]] return Status::Invalid;
  // Every copy rounded out to whole pages; the copies follow each other in the window.
  uint64_t total = 0;
  for (uint64_t physical : copies) {
    if (bytes > ~physical) [[unlikely]] return Status::Invalid;
    const uint64_t last = physical + bytes - 1;
    if (last > ~uint64_t{0} - (kPageBytes - 1)) [[unlikely]] return Status::Invalid;
    const uint64_t size = ((last + kPageBytes) & ~(kPageBytes - 1)) - (physical & ~(kPageBytes - 1));
    if (size > (kMmioEnd - kMmioBase) - kPageBytes - total) [[unlikely]] return Status::Invalid;
    total += size;
  }
  const Optional<uint64_t> address = mmio_.allocate(total + kPageBytes, kPageBytes);   // one unmapped page after it
  if (!address.has_value()) [[unlikely]] return Status::OutOfMemory;
  const Protection protection = writable ? Protection::FwMmioRw : Protection::FwMmioRo;
  uint64_t done = 0;
  Status status = Status::Ok;
  for (uint64_t physical : copies) {
    const uint64_t first = physical & ~(kPageBytes - 1);
    const uint64_t size = ((physical + bytes - 1 + kPageBytes) & ~(kPageBytes - 1)) - first;
    status = map_locked(address.value() + done, first, size, protection, false);
    if (status != Status::Ok) [[unlikely]] break;
    done += size;
  }
  if (status != Status::Ok) [[unlikely]] {
    if (done) (void)unmap_locked(address.value(), done);
    (void)mmio_.release(address.value());
    return status;
  }
  *va = address.value() + (copies[0] & (kPageBytes - 1));
  return Status::Ok;
}

Status AgxFirmwareSpace::unmap_mmio(uint64_t va) {
  kernel::ScopedMutex guard(lock_);
  return unmap_window(mmio_, va, kPageBytes);
}

Status AgxFirmwareSpace::unmap_buffer_manager_control() {
  kernel::ScopedMutex guard(lock_);
  if (!buffer_manager_.valid()) [[unlikely]] return Status::Invalid;
  const Status lower = unmap_locked(kBufferManagerLower, kPageBytes);
  const Status upper = unmap_locked(kBufferManagerUpper, kPageBytes);
  if (lower != Status::Ok || upper != Status::Ok) [[unlikely]] return lower != Status::Ok ? lower : upper;
  buffer_manager_.release();
  return Status::Ok;
}

Status AgxFirmwareSpace::map_buffer_manager_control() {
  kernel::ScopedMutex guard(lock_);
  if (!ready()) [[unlikely]] return Status::Invalid;
  if (buffer_manager_.valid()) [[unlikely]] return Status::Busy;
  if (!buffer_manager_.allocate(allocator_, kPageBytes, kPageBytes)) [[unlikely]] return Status::OutOfMemory;
  Status status = map_locked(kBufferManagerLower, buffer_manager_.bus(), kPageBytes, Protection::GpuSharedRw, false);
  if (status == Status::Ok) {
    status = map_locked(kBufferManagerUpper, buffer_manager_.bus(), kPageBytes, Protection::FwSharedRw, false);
    if (status != Status::Ok) [[unlikely]] (void)unmap_locked(kBufferManagerLower, kPageBytes);
  }
  if (status != Status::Ok) [[unlikely]] buffer_manager_.release();
  return status;
}

Optional<uint64_t> AgxFirmwareSpace::translate(uint64_t va) const {
  const AgxUatTables& tables = va >= uat::kUpperHalfBase ? upper_ : lower_;
  return tables.translate(va);
}

bool AgxFirmwareSpace::entry_for(uint64_t va, uint64_t* entry) const {
  const AgxUatTables& tables = va >= uat::kUpperHalfBase ? upper_ : lower_;
  return tables.entry_for(va, entry);
}

}  // namespace hardware::agx
