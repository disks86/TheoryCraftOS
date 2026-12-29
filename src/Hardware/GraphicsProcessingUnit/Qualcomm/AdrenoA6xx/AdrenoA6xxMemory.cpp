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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxMemory.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::adreno_a6xx {

const char* memory_status_name(MemoryStatus status) {
  switch (status) {
    case MemoryStatus::Ok: return "ok";
    case MemoryStatus::BadArgument: return "bad argument";
    case MemoryStatus::NotAllowed: return "cached-coherent not allowed";
    case MemoryStatus::OutOfMemory: return "out of memory";
    case MemoryStatus::NoSpace: return "no space";
    case MemoryStatus::MapFailed: return "map failed";
    case MemoryStatus::NotFound: return "not found";
  }
  return "unknown";
}

int32_t AdrenoA6xxGpuMemory::find_locked(uint64_t gpu_address, uint64_t host) const {
  for (uint32_t i = 0; i < kMaxBuffers; ++i) {
    const Slot& slot = slots_[i];
    if (slot.used && slot.gpu_address == gpu_address && slot.memory.bus() == host) return static_cast<int32_t>(i);
  }
  return -1;
}

MemoryStatus AdrenoA6xxGpuMemory::allocate(uint64_t bytes, uint32_t flags, adreno_gmu::GpuBuffer* out) {
  if (bytes == 0 || bytes > UINT64_MAX - (kPage - 1) || (flags & ~adreno_cs::kMapFlagsMask) != 0) [[unlikely]] return MemoryStatus::BadArgument;
  if ((flags & adreno_cs::kMapCachedCoherent) != 0 && !cached_coherent_) [[unlikely]] return MemoryStatus::NotAllowed;
  const uint64_t rounded = (bytes + kPage - 1) & ~(kPage - 1);
  kernel::ScopedMutex guard(mutex_);
  Slot* slot = nullptr;
  for (Slot& candidate : slots_) {
    if (!candidate.used) {
      slot = &candidate;
      break;
    }
  }
  if (!slot) [[unlikely]] return MemoryStatus::NoSpace;
  driver::DmaBuffer memory;
  if (!memory.allocate(allocator_, rounded, kPage, driver::DmaZone::Anywhere)) [[unlikely]] return MemoryStatus::OutOfMemory;
  // The zeroes must be in memory before the GPU can reach the buffer.
  memory.clean();
  uint64_t iova = 0;
  const adreno_cs::VmStatus mapped = space_.map(memory.bus(), rounded, flags, &iova, kPage);
  if (mapped != adreno_cs::VmStatus::Ok) [[unlikely]] {
    return mapped == adreno_cs::VmStatus::NoSpace ? MemoryStatus::NoSpace
           : mapped == adreno_cs::VmStatus::OutOfMemory ? MemoryStatus::OutOfMemory
                                                         : MemoryStatus::MapFailed;
  }
  out->host = memory.view().first(rounded);
  out->gpu_address = iova;
  slot->memory = static_cast<driver::DmaBuffer&&>(memory);
  slot->gpu_address = iova;
  slot->flags = flags;
  slot->used = true;
  return MemoryStatus::Ok;
}

MemoryStatus AdrenoA6xxGpuMemory::free(const adreno_gmu::GpuBuffer& buffer) {
  kernel::ScopedMutex guard(mutex_);
  const int32_t index = find_locked(buffer.gpu_address, driver::dma_bus_address(buffer.host.data()));
  if (index < 0) [[unlikely]] return MemoryStatus::NotFound;
  Slot& slot = slots_[index];
  const adreno_cs::VmStatus status = space_.unmap(slot.gpu_address);
  // TlbTimeout: the entries are gone but a stale translation may still reach the memory, so it is not freed: the slot keeps it until
  // release_all(). Any other failure leaves the mapping in place, and the memory with it.
  if (status != adreno_cs::VmStatus::Ok) [[unlikely]] return MemoryStatus::MapFailed;
  slot.memory.release();
  slot.gpu_address = 0;
  slot.flags = 0;
  slot.used = false;
  return MemoryStatus::Ok;
}

bool AdrenoA6xxGpuMemory::allocate_read_only(uint64_t bytes, adreno_gmu::GpuBuffer* out) {
  return allocate(bytes, adreno_cs::kMapReadOnly, out) == MemoryStatus::Ok;
}

bool AdrenoA6xxGpuMemory::allocate_writable(uint64_t bytes, bool privileged, adreno_gmu::GpuBuffer* out) {
  return allocate(bytes, privileged ? adreno_cs::kMapPrivileged : 0, out) == MemoryStatus::Ok;
}

void AdrenoA6xxGpuMemory::release_all() {
  kernel::ScopedMutex guard(mutex_);
  for (Slot& slot : slots_) {
    if (!slot.used) continue;
    // At teardown the address space goes with this object; a failed unmap leaves the table entry pointing at memory freed here, which only a
    // GPU that is already powered down could reach.
    (void)space_.unmap(slot.gpu_address);
    slot.memory.release();
    slot.gpu_address = 0;
    slot.flags = 0;
    slot.used = false;
  }
}

uint32_t AdrenoA6xxGpuMemory::live() const {
  kernel::ScopedMutex guard(mutex_);
  uint32_t count = 0;
  for (const Slot& slot : slots_) count += slot.used ? 1u : 0u;
  return count;
}

bool AdrenoA6xxGpuMemory::clean_at(uint64_t gpu_address) const {
  kernel::ScopedMutex guard(mutex_);
  for (const Slot& slot : slots_) {
    if (slot.used && slot.gpu_address == gpu_address) {
      slot.memory.clean();
      return true;
    }
  }
  return false;
}

bool AdrenoA6xxGpuMemory::flags_of(uint64_t gpu_address, uint32_t* flags) const {
  kernel::ScopedMutex guard(mutex_);
  for (const Slot& slot : slots_) {
    if (slot.used && slot.gpu_address == gpu_address) {
      *flags = slot.flags;
      return true;
    }
  }
  return false;
}

// ------------------------------------------------------------------------------------------------------------------------------ ring memory

MemoryStatus AdrenoA6xxRingMemory::allocate(AdrenoA6xxGpuMemory& memory, const adreno_cs::RptrPolicy& policy) {
  release();
  const uint32_t privileged = policy.privileged_buffers ? adreno_cs::kMapPrivileged : 0;
  adreno_gmu::GpuBuffer ring;
  MemoryStatus status = memory.allocate(kRingBytes, adreno_cs::kMapReadOnly | privileged, &ring);
  if (status != MemoryStatus::Ok) [[unlikely]] return status;
  adreno_gmu::GpuBuffer memptrs;
  status = memory.allocate(kMemptrsPageBytes, privileged, &memptrs);
  if (status != MemoryStatus::Ok) [[unlikely]] {
    (void)memory.free(ring);
    return status;
  }
  adreno_cs::Ring attached_ring;
  adreno_cs::Memptrs attached_memptrs;
  if (!attached_ring.attach(ring.host.first(kRingBytes), ring.gpu_address) ||
      !attached_memptrs.attach(memptrs.host.first(adreno_cs::kMemptrsBytes), memptrs.gpu_address)) [[unlikely]] {
    (void)memory.free(memptrs);
    (void)memory.free(ring);
    return MemoryStatus::BadArgument;
  }
  memory_ = &memory;
  ring_buffer_ = ring;
  memptrs_buffer_ = memptrs;
  ring_ = attached_ring;
  memptrs_ = attached_memptrs;
  return MemoryStatus::Ok;
}

void AdrenoA6xxRingMemory::release() {
  if (!memory_) return;
  (void)memory_->free(memptrs_buffer_);
  (void)memory_->free(ring_buffer_);
  memory_ = nullptr;
  ring_buffer_ = adreno_gmu::GpuBuffer{};
  memptrs_buffer_ = adreno_gmu::GpuBuffer{};
  ring_ = adreno_cs::Ring();
  memptrs_ = adreno_cs::Memptrs();
}

uint32_t AdrenoA6xxRingMemory::perfcntr_fence() const {
  if (!memory_) [[unlikely]] return 0;
  memptrs_.invalidate();
  ByteReader in(memptrs_buffer_.host);
  (void)in.skip(adreno_cs::kMemptrsPerfcounterFence);
  const uint32_t value = in.le32();
  return in.ok() ? value : 0;
}

void AdrenoA6xxRingMemory::zero_shadow() {
  if (!memory_) return;
  memptrs_.set_rptr(0);
  memptrs_.clean();
}

}  // namespace hardware::adreno_a6xx
