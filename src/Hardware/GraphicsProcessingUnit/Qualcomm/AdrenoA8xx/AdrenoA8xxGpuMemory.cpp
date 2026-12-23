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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxGpuMemory.hpp"

namespace hardware::adreno_a8xx {

namespace {
constexpr uint64_t kPage = 4096;
}  // namespace

const char* gpu_memory_status_name(GpuMemoryStatus status) {
  switch (status) {
    case GpuMemoryStatus::Ok: return "ok";
    case GpuMemoryStatus::BadArgument: return "bad argument";
    case GpuMemoryStatus::NoSlot: return "too many GPU buffers";
    case GpuMemoryStatus::OutOfMemory: return "out of device memory";
    case GpuMemoryStatus::NoAddress: return "GPU address space full";
  }
  return "?";
}

GpuMemoryStatus AdrenoA8xxGpuMemory::allocate(uint64_t bytes, uint32_t flags, adreno_gmu::GpuBuffer* out) {
  *out = adreno_gmu::GpuBuffer{};
  if (bytes == 0 || bytes > UINT64_MAX - (kPage - 1) || (flags & ~adreno_cs::kMapFlagsMask) != 0) [[unlikely]] return GpuMemoryStatus::BadArgument;
  const uint64_t rounded = (bytes + kPage - 1) & ~(kPage - 1);
  kernel::ScopedMutex guard(mutex_);
  Slot* slot = nullptr;
  for (Slot& candidate : slots_) {
    if (!candidate.used) {
      slot = &candidate;
      break;
    }
  }
  if (slot == nullptr) [[unlikely]] return GpuMemoryStatus::NoSlot;
  if (!slot->memory.allocate(allocator_, rounded, kPage, driver::DmaZone::Anywhere)) [[unlikely]] return GpuMemoryStatus::OutOfMemory;
  // The zeroes the allocation wrote must be in memory before the GPU can reach the buffer.
  slot->memory.clean();
  uint64_t iova = 0;
  if (space_.map(slot->memory.bus(), rounded, flags, &iova, kPage) != adreno_cs::VmStatus::Ok) [[unlikely]] {
    slot->memory.release();
    return GpuMemoryStatus::NoAddress;
  }
  slot->gpu_address = iova;
  slot->used = true;
  out->host = slot->memory.view();
  out->gpu_address = iova;
  return GpuMemoryStatus::Ok;
}

void AdrenoA8xxGpuMemory::free_slot(Slot& slot) {
  // The mapping goes first (with its TLB flush), then the memory: the GPU must never reach memory that is being reused. A TLB flush that timed
  // out still leaves the entries removed; the memory is freed anyway (there is nothing else to do with it).
  (void)space_.unmap(slot.gpu_address);
  slot.memory.release();
  slot.gpu_address = 0;
  slot.used = false;
}

GpuMemoryStatus AdrenoA8xxGpuMemory::free(const adreno_gmu::GpuBuffer& buffer) {
  if (buffer.gpu_address == 0) [[unlikely]] return GpuMemoryStatus::BadArgument;
  kernel::ScopedMutex guard(mutex_);
  for (Slot& slot : slots_) {
    if (slot.used && slot.gpu_address == buffer.gpu_address && slot.memory.view().data() == buffer.host.data()) {
      free_slot(slot);
      return GpuMemoryStatus::Ok;
    }
  }
  return GpuMemoryStatus::BadArgument;
}

void AdrenoA8xxGpuMemory::release_all() {
  kernel::ScopedMutex guard(mutex_);
  for (Slot& slot : slots_) {
    if (slot.used) free_slot(slot);
  }
}

uint32_t AdrenoA8xxGpuMemory::live() const {
  kernel::ScopedMutex guard(mutex_);
  uint32_t count = 0;
  for (const Slot& slot : slots_) count += slot.used ? 1u : 0u;
  return count;
}

}  // namespace hardware::adreno_a8xx
