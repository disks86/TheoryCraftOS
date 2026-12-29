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

// The kernel's GPU buffers (docs/Hardware/Qualcomm/AdrenoA8xx.md section 7 "Probe" steps 3 and 4, section 9): device memory mapped into the GPU's
// kernel (global) address space, the TTBR1 half of the GPU context bank (AdrenoCommandStream document section 9.1), which every ring and every
// process sees.
//
// It is the adreno_gmu::IAdrenoGmuGpuMemory the AdrenoGmu unit takes for the power-up list and the crash dumper, and the allocator of this unit's
// rings, read-pointer shadows, preemption records, SMMU-info blocks, the postamble and the SQE/AQE images. Each buffer is one driver::DmaBuffer
// (zeroed, page aligned, anywhere a device may reach) mapped at an address the address space chooses, with the kMap* flags of AdrenoCsSmmu.hpp:
// read-only for the GPU, privileged (only the CP's APRIV accesses reach it), or ordinary.
//
// The host view is cached RAM: whoever writes a buffer the GPU reads cleans it (clean()), whoever reads what the GPU wrote invalidates it first.
//
// Locking: a kernel::Mutex around the slot table; the address space locks itself (lock order: this, then the address space). Allocation may
// sleep: never from an interrupt routine.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSmmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSecureWorld.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::adreno_a8xx {

enum class GpuMemoryStatus : uint8_t {
  Ok,
  BadArgument,   // zero bytes, unknown flags, or a buffer this object does not own
  NoSlot,        // kMaxBuffers buffers are live
  OutOfMemory,   // the device memory could not be allocated
  NoAddress,     // the address space could not map it (no range, or no page-table memory)
};
const char* gpu_memory_status_name(GpuMemoryStatus status);

class AdrenoA8xxGpuMemory final : public adreno_gmu::IAdrenoGmuGpuMemory {
 public:
  // Four rings with their record, SMMU info and ring buffer, the shared memptrs block, the postamble, the SQE and AQE images, the power-up list,
  // the crash-dumper buffers and room for more.
  static constexpr uint32_t kMaxBuffers = 48;

  // `space` is the kernel (TTBR1) address space, initialised by the caller.
  AdrenoA8xxGpuMemory(allocators::IAllocator& allocator, adreno_cs::AdrenoCsAddressSpace& space) : allocator_(allocator), space_(space) {}
  // Unmaps and frees whatever is still live.
  ~AdrenoA8xxGpuMemory() { release_all(); }
  AdrenoA8xxGpuMemory(const AdrenoA8xxGpuMemory&) = delete;
  AdrenoA8xxGpuMemory& operator=(const AdrenoA8xxGpuMemory&) = delete;

  // A buffer of `bytes` (rounded up to a page) with adreno_cs::kMap* `flags`. `out` is cleared on failure.
  [[nodiscard]] GpuMemoryStatus allocate(uint64_t bytes, uint32_t flags, adreno_gmu::GpuBuffer* out);
  // Unmaps and frees a buffer from allocate(). BadArgument when it is not one of this object's.
  [[nodiscard]] GpuMemoryStatus free(const adreno_gmu::GpuBuffer& buffer);
  void release_all();
  uint32_t live() const;

  // adreno_gmu::IAdrenoGmuGpuMemory.
  [[nodiscard]] bool allocate_read_only(uint64_t bytes, adreno_gmu::GpuBuffer* out) override {
    return allocate(bytes, adreno_cs::kMapReadOnly, out) == GpuMemoryStatus::Ok;
  }
  [[nodiscard]] bool allocate_writable(uint64_t bytes, bool privileged, adreno_gmu::GpuBuffer* out) override {
    return allocate(bytes, privileged ? adreno_cs::kMapPrivileged : 0u, out) == GpuMemoryStatus::Ok;
  }
  void release(const adreno_gmu::GpuBuffer& buffer) override { (void)free(buffer); }

  // Cache maintenance on a buffer's host view (or a part of it).
  static void clean(ConstByteView view) { driver::dma_clean(view); }
  static void invalidate(ConstByteView view) { driver::dma_invalidate(view); }

  adreno_cs::AdrenoCsAddressSpace& space() { return space_; }

 private:
  struct Slot {
    driver::DmaBuffer memory;
    uint64_t gpu_address = 0;
    bool used = false;
  };
  void free_slot(Slot& slot);

  allocators::IAllocator& allocator_;
  adreno_cs::AdrenoCsAddressSpace& space_;
  mutable kernel::Mutex mutex_;
  Slot slots_[kMaxBuffers];
};

}  // namespace hardware::adreno_a8xx
