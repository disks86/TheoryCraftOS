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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenGartTable.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDma.hpp"

namespace hardware::amd_evergreen {

namespace {

// The table is little-endian in VRAM (6.5): the CPU stores the entry byte-swapped on a big-endian host.
constexpr uint64_t to_device(uint64_t value) {
  return __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__ ? __builtin_bswap64(value) : value;
}

ArrayView<uint64_t> entry_view(ByteView table) {
  ArrayView<uint64_t> out;
  if (!table.try_cast<uint64_t>(&out)) [[unlikely]] return ArrayView<uint64_t>();
  return out;
}

// The largest IB a VM update may use: one pool piece of 64 KiB (16384 dwords); dma_vm_update_ib splits copies into packets itself.
constexpr uint64_t kMaxUpdateIbBytes = 64u << 10;

}  // namespace

AmdEvergreenGartTable::AmdEvergreenGartTable(AmdEvergreenGart& gart, ByteView table, uint64_t table_address)
    : gart_(gart), table_(entry_view(table)), table_address_(table_address) {}

uint64_t AmdEvergreenGartTable::encode(uint64_t address, uint32_t flags) {
  using namespace amd_radeon;
  return (address & gart_entry::kAddressMask) | gart_entry::kSystem | ((flags & gart_flag::kValid) ? gart_entry::kValid : 0) |
         ((flags & gart_flag::kSnooped) ? gart_entry::kSnooped : 0) | ((flags & gart_flag::kReadable) ? gart_entry::kReadable : 0) |
         ((flags & gart_flag::kWritable) ? gart_entry::kWriteable : 0);
}

void AmdEvergreenGartTable::write_entry(uint32_t index, uint64_t entry) {
  uint64_t* slot = table_.try_at(index);
  if (!slot) [[unlikely]] {
    __atomic_add_fetch(&refused_writes_, 1, __ATOMIC_RELAXED);
    return;
  }
  // One 64-bit store, so that the MC never fetches half an old and half a new entry.
  __atomic_store_n(slot, to_device(entry), __ATOMIC_RELAXED);
}

uint64_t AmdEvergreenGartTable::entry(uint32_t index) const {
  const uint64_t* slot = table_.try_at(index);
  return slot ? to_device(__atomic_load_n(slot, __ATOMIC_RELAXED)) : 0;
}

void AmdEvergreenGartTable::flush_tlb() {
  // The common GART issued its barrier; the entries are in VRAM (an uncached window), so the HDP flush of the sequence makes them
  // visible to the MC before the TLB is invalidated.
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  if (gart_.flush(1) != TlbFlush::Ok) [[unlikely]] __atomic_add_fetch(&flush_failures_, 1, __ATOMIC_RELAXED);
}

bool AmdEvergreenVramPool::init(ByteView window, uint64_t mc_start) {
  kernel::ScopedMutex guard(lock_);
  window_ = ByteView();
  used_ = 0;
  if (window.empty() || window.size() > ~uint64_t{0} - mc_start) [[unlikely]] return false;
  if (!space_.reset(mc_start, window.size())) [[unlikely]] return false;
  window_ = window;
  mc_start_ = mc_start;
  return true;
}

Optional<uint64_t> AmdEvergreenVramPool::allocate(uint64_t bytes, uint64_t alignment) {
  if (bytes == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0) [[unlikely]] return {};
  if (alignment < amd_radeon::kGpuPageBytes) alignment = amd_radeon::kGpuPageBytes;
  if (bytes > ~uint64_t{0} - (amd_radeon::kGpuPageBytes - 1)) [[unlikely]] return {};
  const uint64_t rounded = (bytes + amd_radeon::kGpuPageBytes - 1) & ~(amd_radeon::kGpuPageBytes - 1);
  kernel::ScopedMutex guard(lock_);
  if (window_.empty()) [[unlikely]] return {};
  const Optional<uint64_t> address = space_.allocate(rounded, alignment);
  if (address) used_ += rounded;
  return address;
}

bool AmdEvergreenVramPool::release(uint64_t mc_address) {
  kernel::ScopedMutex guard(lock_);
  uint64_t bytes = 0;
  if (!space_.release(mc_address, &bytes)) [[unlikely]] return false;
  used_ -= bytes;
  return true;
}

bool AmdEvergreenVramPool::cpu_view(uint64_t mc_address, uint64_t bytes, ByteView* out) const {
  kernel::ScopedMutex guard(lock_);
  if (mc_address < mc_start_) [[unlikely]] return false;
  return window_.try_subview(mc_address - mc_start_, bytes, out);
}

uint64_t AmdEvergreenVramPool::bytes_used() const {
  kernel::ScopedMutex guard(lock_);
  return used_;
}

bool AmdEvergreenVramPool::allocate_table(uint64_t bytes, uint64_t alignment, uint64_t* gpu_address) {
  const Optional<uint64_t> address = allocate(bytes, alignment);
  if (!address) [[unlikely]] return false;
  *gpu_address = *address;
  return true;
}

void AmdEvergreenVramPool::free_table(uint64_t gpu_address) { (void)release(gpu_address); }

const char* vm_update_status_name(VmUpdateStatus status) {
  switch (status) {
    case VmUpdateStatus::Ok: return "ok";
    case VmUpdateStatus::Empty: return "nothing to update";
    case VmUpdateStatus::TooBig: return "update larger than one IB";
    case VmUpdateStatus::NoMemory: return "IB pool full";
    case VmUpdateStatus::Refused: return "operation refused";
    case VmUpdateStatus::NotReady: return "DMA ring not ready";
    case VmUpdateStatus::Failed: return "submission failed";
  }
  return "?";
}

VmUpdateStatus submit_vm_update(amd_radeon::AmdRadeonScheduler& scheduler, amd_radeon::AmdRadeonIbPool& pool,
                                amd_radeon::RingIndex ring, const amd_radeon::AmdRadeonVmUpdate& update, amd_radeon::RingFence* fence) {
  using namespace amd_radeon;
  if (ring != RingIndex::Dma0 && ring != RingIndex::Dma1) [[unlikely]] return VmUpdateStatus::Refused;
  if (update.ops().empty()) return VmUpdateStatus::Empty;
  if (!scheduler.ready(ring)) [[unlikely]] return VmUpdateStatus::NotReady;
  const uint64_t words = dma_vm_update_words(update);
  if (words == 0 || words > kMaxUpdateIbBytes / 4) [[unlikely]] return VmUpdateStatus::TooBig;
  PoolAllocation piece;
  if (pool.allocate(words * 4, ib_pool::kAlignment, &piece) != PoolStatus::Ok) [[unlikely]] return VmUpdateStatus::NoMemory;
  const uint32_t written = dma_vm_update_ib(piece.words, update);
  if (written == 0) [[unlikely]] {
    pool.release(piece, RingFence{});
    return VmUpdateStatus::Refused;
  }
  IbSubmission submission;
  submission.ring = ring;
  submission.address = piece.gpu_address;
  submission.words = written;
  AmdRadeonSync sync;
  RingFence done;
  const ScheduleStatus status = scheduler.schedule(submission, sync, &done);
  if (status != ScheduleStatus::Ok) [[unlikely]] {
    pool.release(piece, RingFence{});
    return status == ScheduleStatus::NotReady ? VmUpdateStatus::NotReady : VmUpdateStatus::Failed;
  }
  pool.release(piece, done);
  *fence = done;
  return VmUpdateStatus::Ok;
}

}  // namespace hardware::amd_evergreen
