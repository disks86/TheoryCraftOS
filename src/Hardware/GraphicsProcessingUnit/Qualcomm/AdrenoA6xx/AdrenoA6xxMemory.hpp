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

// The kernel's GPU buffers of the Adreno A6xx (docs/Hardware/Qualcomm/AdrenoA6xx.md 9.1, 9.2, 9.3, 10.1 and 18 item 4):
//
//   AdrenoA6xxGpuMemory   buffers of device memory mapped into the kernel's address space (the TTBR1 half of SMMU context bank 0, an
//                         adreno_cs::AdrenoCsAddressSpace of kind Kernel): GPU read-only (the SQE image, the ring), privileged (what the CP writes
//                         on the kernel's behalf) and ordinary GPU read-write buffers, cached-coherent only on HAS_CACHED_COHERENT parts. It is
//                         the adreno_gmu::IAdrenoGmuGpuMemory the AdrenoGmu unit loads the SQE and the crash-dumper buffer through.
//   AdrenoA6xxRingMemory  ring 0 (32 KiB) and its memptrs block (with the read-pointer shadow at offset 0), mapped as 9.2 asks for the chip's
//                         read-pointer policy: privileged only on HW_APRIV parts, where the CP's ring fetch and RPTR write-back are privileged.
//
// CPU side. RAM is mapped 1:1 and cacheable for the CPU in this OS; the SMMU maps the buffers non-cacheable for the GPU (or cached-coherent). The
// "write-combined" CPU mapping of 9.3 is therefore a cacheable view that is cleaned to memory after the CPU writes (clean()) and invalidated
// before the CPU reads what the GPU wrote (invalidate()); the status file records this.
//
// Locking: AdrenoA6xxGpuMemory locks itself (a kernel::Mutex around its slot table; the address space locks itself as well, lock order: this
// object, then the address space). Not from an interrupt routine: mapping allocates page tables. AdrenoA6xxRingMemory is owned by the device
// and used from its serialized start, resume and recovery paths.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsRing.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSmmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSecureWorld.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::adreno_a6xx {

enum class MemoryStatus : uint8_t {
  Ok,
  BadArgument,      // zero bytes, a size that wraps when rounded to pages, or unknown flags
  NotAllowed,       // cached-coherent on a part without HAS_CACHED_COHERENT (9.3)
  OutOfMemory,      // no device memory
  NoSpace,          // the address space has no free range, or every slot is in use
  MapFailed,        // the page tables could not be written (out of memory for a table, or a TLB flush timed out)
  NotFound,         // release() of a buffer this object did not hand out
};
const char* memory_status_name(MemoryStatus status);

class AdrenoA6xxGpuMemory final : public adreno_gmu::IAdrenoGmuGpuMemory {
 public:
  static constexpr uint32_t kMaxBuffers = 64;
  static constexpr uint64_t kPage = 4096;

  // `space` is the kernel's address space (initialized). `cached_coherent`: the part has HAS_CACHED_COHERENT (allows_cached_coherent()).
  AdrenoA6xxGpuMemory(allocators::IAllocator& allocator, adreno_cs::AdrenoCsAddressSpace& space, bool cached_coherent)
      : allocator_(allocator), space_(space), cached_coherent_(cached_coherent) {}
  AdrenoA6xxGpuMemory(const AdrenoA6xxGpuMemory&) = delete;
  AdrenoA6xxGpuMemory& operator=(const AdrenoA6xxGpuMemory&) = delete;
  ~AdrenoA6xxGpuMemory() { release_all(); }

  // A zeroed buffer of `bytes` (rounded up to whole pages) with adreno_cs::kMap* `flags`, mapped at a page-aligned kernel GPU address. On a failure
  // nothing stays allocated or mapped.
  [[nodiscard]] MemoryStatus allocate(uint64_t bytes, uint32_t flags, adreno_gmu::GpuBuffer* out);
  // Unmaps (with the TLB flush) and frees one buffer. NotFound for a buffer this object does not hold; MapFailed when the unmap did not complete
  // (the memory is then kept, so that the GPU can never reach freed memory).
  [[nodiscard]] MemoryStatus free(const adreno_gmu::GpuBuffer& buffer);
  // Makes what the CPU wrote into a buffer visible to the GPU / what the GPU wrote visible to the CPU.
  static void clean(const adreno_gmu::GpuBuffer& buffer) { driver::dma_clean(buffer.host); }
  static void invalidate(const adreno_gmu::GpuBuffer& buffer) { driver::dma_invalidate(buffer.host); }
  // Cleans the whole buffer that starts at `gpu_address` (for buffers another unit filled through the interface, such as the SQE image). False when
  // this object holds no buffer there.
  [[nodiscard]] bool clean_at(uint64_t gpu_address) const;

  // adreno_gmu::IAdrenoGmuGpuMemory.
  [[nodiscard]] bool allocate_read_only(uint64_t bytes, adreno_gmu::GpuBuffer* out) override;
  [[nodiscard]] bool allocate_writable(uint64_t bytes, bool privileged, adreno_gmu::GpuBuffer* out) override;
  void release(const adreno_gmu::GpuBuffer& buffer) override { (void)free(buffer); }

  // Frees every buffer (the destructor does it too).
  void release_all();
  uint32_t live() const;
  // The kMap* flags a buffer was mapped with (for tests and dumps); false when this object does not hold it.
  [[nodiscard]] bool flags_of(uint64_t gpu_address, uint32_t* flags) const;
  adreno_cs::AdrenoCsAddressSpace& space() { return space_; }

 private:
  struct Slot {
    driver::DmaBuffer memory;
    uint64_t gpu_address = 0;
    uint32_t flags = 0;
    bool used = false;
  };
  int32_t find_locked(uint64_t gpu_address, uint64_t host) const;

  allocators::IAllocator& allocator_;
  adreno_cs::AdrenoCsAddressSpace& space_;
  bool cached_coherent_;
  mutable kernel::Mutex mutex_;
  Slot slots_[kMaxBuffers];
};

// Ring 0 and its memptrs (10.1, 9.2). The read-pointer shadow is memptrs.rptr (offset 0), which CP_RB_RPTR_ADDR points at when the policy keeps one.
class AdrenoA6xxRingMemory {
 public:
  static constexpr uint32_t kRingBytes = adreno_cs::kRingBytes;   // 32 KiB
  static constexpr uint32_t kMemptrsPageBytes = 4096;

  AdrenoA6xxRingMemory() = default;
  AdrenoA6xxRingMemory(const AdrenoA6xxRingMemory&) = delete;
  AdrenoA6xxRingMemory& operator=(const AdrenoA6xxRingMemory&) = delete;
  ~AdrenoA6xxRingMemory() { release(); }

  // Allocates and attaches both: the ring GPU read-only, memptrs GPU read-write, both privileged when `policy.privileged_buffers` (HW_APRIV). On a
  // failure nothing stays allocated.
  [[nodiscard]] MemoryStatus allocate(AdrenoA6xxGpuMemory& memory, const adreno_cs::RptrPolicy& policy);
  void release();
  bool ready() const { return memory_ != nullptr; }

  adreno_cs::Ring& ring() { return ring_; }
  adreno_cs::Memptrs& memptrs() { return memptrs_; }
  const adreno_gmu::GpuBuffer& ring_buffer() const { return ring_buffer_; }
  const adreno_gmu::GpuBuffer& memptrs_buffer() const { return memptrs_buffer_; }
  // The shadow address CP_RB_RPTR_ADDR gets (memptrs.rptr).
  uint64_t rptr_shadow_address() const { return memptrs_.address_of(adreno_cs::kMemptrsRptr); }

  // Suspend (15.1, 15.2 suspend step 5): the GPU state is lost, so the read-pointer shadow is zeroed (memptrs.fence is kept: the fences that
  // retired before stay retired). The ring position is reset by the next hw_init (step 29).
  void zero_shadow();
  // memptrs.perfcntr_fence (9.2) as the CP last wrote it (invalidated first), and its GPU address for the CP_MEM_WRITE of the select programming.
  uint32_t perfcntr_fence() const;
  uint64_t perfcntr_fence_address() const { return memptrs_.address_of(adreno_cs::kMemptrsPerfcounterFence); }

 private:
  AdrenoA6xxGpuMemory* memory_ = nullptr;
  adreno_gmu::GpuBuffer ring_buffer_{}, memptrs_buffer_{};
  adreno_cs::Ring ring_;
  adreno_cs::Memptrs memptrs_;
};

}  // namespace hardware::adreno_a6xx
