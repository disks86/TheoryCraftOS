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

// A user GPU address space (Agx.md 9.1.6, 17.3): the lower half of a UAT context with its own first-level table, the usable window
// [0x4000, 0x7f_ffff_8000), the reserved zeroed page at 0x7f_ffff_8000 mapped GPU read-write, the kernel range chosen at creation with its
// two per-VM heaps (GPU-shared objects in 512 KiB chunks, firmware-and-GPU private objects in 64 KiB chunks), and VM_BIND with READ,
// WRITE and SINGLE_PAGE.
//
// A VM is bound to one of the 63 user contexts only while it has work (10.10); while bound, every page-table change is followed by an
// invalidation for its ASID, and while unbound none is needed (binding invalidates the whole context, 9.1.2). The context assignment
// itself (AgxTtbs::bind under the handoff lock) is the device's; it records the result with set_context().
//
// Thread-safe: one mutex serializes binds and heap calls (they allocate: not from an interrupt routine).
#pragma once
#include <stdint.h>
#include "AgxCacheFlush.hpp"
#include "AgxHeap.hpp"
#include "AgxUat.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::agx {

namespace vm {
inline constexpr uint64_t kWindowStart = 0x4000;
inline constexpr uint64_t kReservedPage = uat::kHalfBytes - 0x8000;   // 0x7f_ffff_8000: 2^39 - 32 KiB
inline constexpr uint64_t kWindowEnd = kReservedPage;                 // vm_end (exclusive)
inline constexpr uint64_t kKernelMinBytes = 0x20000000;               // vm_kernel_min_size (17.3)
inline constexpr uint64_t kKernelAlign = 0x8000;                      // the kernel range is aligned inwards to 32 KiB (9.1.6)
inline constexpr uint64_t kGpuHeapChunk = 512 * 1024, kFirmwareHeapChunk = 64 * 1024;

// drm_asahi_gem_bind_op flags (17.3).
inline constexpr uint32_t kBindUnbind = 1u << 0, kBindRead = 1u << 1, kBindWrite = 1u << 2, kBindSinglePage = 1u << 3;
inline constexpr uint32_t kBindKnown = kBindUnbind | kBindRead | kBindWrite | kBindSinglePage;
}  // namespace vm

enum class AgxVmHeap : uint8_t { GpuShared, FirmwarePrivate };

class AgxVm final : public IAgxMapper {
 public:
  AgxVm(allocators::IAllocator& allocator, IAgxTlb& tlb, uint32_t oas, uint32_t id);
  ~AgxVm() { destroy_now(); }
  AgxVm(const AgxVm&) = delete;
  AgxVm& operator=(const AgxVm&) = delete;

  // VM_CREATE (17.3): the kernel range must lie in the window, be at least 0x2000_0000 bytes and have 16 KiB-aligned ends (Invalid
  // otherwise). Builds the table, maps the reserved page and creates the two heaps in the range aligned inwards to 32 KiB.
  [[nodiscard]] Status create(uint64_t kernel_start, uint64_t kernel_end);
  // Unmaps and frees everything. Busy while the VM is still bound to a context: unbind it first (then the firmware cannot hold cached
  // lines of it, and no firmware flush is needed, 9.1.4 step 2).
  [[nodiscard]] Status destroy();

  // One drm_asahi_gem_bind_op. `object_pages`: the object's 16 KiB pages (physical addresses), ignored for UNBIND. Invalid for every
  // condition 17.3 lists; a bind over mapped pages replaces them. OutOfMemory leaves the range unmapped.
  [[nodiscard]] Status bind(ArrayView<const uint64_t> object_pages, uint32_t flags, uint64_t offset, uint64_t range, uint64_t addr);

  // IAgxMapper: user (nG) mappings, invalidated for the bound context's ASID.
  [[nodiscard]] Status map(uint64_t va, uint64_t physical, uint64_t bytes, uat::Protection protection, bool repeat) override;
  [[nodiscard]] Status unmap(uint64_t va, uint64_t bytes) override;

  // Per-VM kernel objects (tiler heaps, scenes, preemption buffers: 9.1.6).
  [[nodiscard]] Status allocate(AgxVmHeap heap, uint64_t bytes, uint64_t alignment, AgxAllocation* out);
  [[nodiscard]] Status free(AgxVmHeap heap, uint64_t gpu);

  // While the VM is bound, unmapping pages the firmware may cache (GpuFwPrivateRw, GpuRoFwPrivateRw) goes through the firmware flush of
  // 9.1.4; `flush` decides from the handoff state whether the firmware needs it. A failed flush leaves the range mapped uncached.
  void set_cache_flush(IAgxCacheFlush* flush) {
    kernel::ScopedMutex guard(lock_);
    flush_ = flush;
  }

  // The user context this VM is bound to (1..63), 0 when none.
  void set_context(uint32_t context) { __atomic_store_n(&context_, context, __ATOMIC_RELEASE); }
  uint32_t context() const { return __atomic_load_n(&context_, __ATOMIC_ACQUIRE); }

  bool ready() const { return tables_.ready(); }
  uint32_t id() const { return id_; }
  uint64_t root() const { return tables_.root_bus(); }
  uint64_t kernel_start() const { return kernel_start_; }
  uint64_t kernel_end() const { return kernel_end_; }
  Optional<uint64_t> translate(uint64_t va) const { return tables_.translate(va); }
  bool entry_for(uint64_t va, uint64_t* entry) const { return tables_.entry_for(va, entry); }
  const AgxHeap* heap(AgxVmHeap which) const { return heaps_[static_cast<uint32_t>(which)].get(); }

 private:
  class LockedMapper final : public IAgxMapper {
   public:
    explicit LockedMapper(AgxVm& vm) : vm_(vm) {}
    Status map(uint64_t va, uint64_t physical, uint64_t bytes, uat::Protection protection, bool repeat) override {
      return vm_.map_locked(va, physical, bytes, protection, repeat);
    }
    Status unmap(uint64_t va, uint64_t bytes) override { return vm_.unmap_locked(va, bytes); }

   private:
    AgxVm& vm_;
  };

  [[nodiscard]] Status map_locked(uint64_t va, uint64_t physical, uint64_t bytes, uat::Protection protection, bool repeat);
  [[nodiscard]] Status unmap_locked(uint64_t va, uint64_t bytes);
  void invalidate(uint64_t va, uint64_t bytes);
  void destroy_now();

  allocators::IAllocator& allocator_;
  IAgxTlb& tlb_;
  kernel::Mutex lock_;
  AgxUatTables tables_;
  LockedMapper locked_mapper_{*this};
  UniquePointer<AgxHeap> heaps_[2];
  driver::DmaBuffer reserved_;
  uint64_t kernel_start_ = 0, kernel_end_ = 0;
  uint32_t id_;
  uint32_t context_ = 0;
  IAgxCacheFlush* flush_ = nullptr;
};

}  // namespace hardware::agx
