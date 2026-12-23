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

// The firmware's address space, UAT context 0 (Agx.md 8.2, 9.1.2, 9.1.5): the upper half on the firmware's first-level table in the
// `pagetables` region, a lower half of the kernel's own, the five kernel heaps, the RTKit-buffer and user-timestamp windows, the MMIO
// window with a guard page between mappings, and the buffer-manager control page mapped twice (7.2 step 8).
//
// Everything mapped here stays mapped until shutdown(), which runs only once the firmware can no longer use it (8.2: a firmware access to
// an unmapped address is not recoverable). Kernel-heap chunks are never unmapped while the firmware runs, so the firmware-cached flush of
// 9.1.4 is not needed for them.
//
// Thread-safe: one mutex serializes every map, unmap and heap call (they may allocate and sleep: not from an interrupt routine).
#pragma once
#include <stdint.h>
#include "AgxCacheFlush.hpp"
#include "AgxHeap.hpp"
#include "AgxUat.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::agx {

namespace fwspace {
// 9.1.5: the ranges of context 0's upper half.
inline constexpr uint64_t kPrivateBase = 0xffffffa000000000ull, kGpuReadOnlyBase = 0xffffffa600000000ull, kSharedBase = 0xffffffa800000000ull,
                          kSharedReadOnlyBase = 0xffffffaa00000000ull, kGpuBase = 0xffffffac00000000ull, kRtkitBase = 0xffffffae00000000ull,
                          kTimestampBase = 0xffffffae10000000ull, kTimestampEnd = 0xffffffae14000000ull,
                          kBufferManagerUpper = 0xffffffaeffff0000ull, kMmioBase = 0xffffffaf00000000ull, kMmioEnd = 0xffffffb000000000ull;
inline constexpr uint64_t kBufferManagerLower = 0x2000000000ull;   // the only mapping of context 0's lower half
// Growth step of the kernel heaps. The document gives none for them (only for the per-VM heaps, 9.1.6): see the status file.
inline constexpr uint64_t kKernelChunkBytes = 0x40000;
}  // namespace fwspace

enum class AgxKernelHeap : uint8_t { Private, GpuReadOnly, Shared, SharedReadOnly, Gpu, Count };

class AgxFirmwareSpace final : public IAgxMapper {
 public:
  static constexpr uint32_t kHeapCount = static_cast<uint32_t>(AgxKernelHeap::Count);

  AgxFirmwareSpace(allocators::IAllocator& allocator, IAgxTlb& tlb, uint32_t oas);
  ~AgxFirmwareSpace() { shutdown(); }
  AgxFirmwareSpace(const AgxFirmwareSpace&) = delete;
  AgxFirmwareSpace& operator=(const AgxFirmwareSpace&) = delete;

  // Builds both halves: the upper on the first 16 KiB of the `pagetables` region (cleared from byte 0x10 on, keeping the two entries Apple's
  // boot firmware set up, as m1n1 does), the lower on a fresh table. Invalid for a region that is too small or unaligned.
  [[nodiscard]] Status initialize(ByteView pagetables, uint64_t pagetables_bus);
  // tlbi vmalle1os, then context 0's TTBs (9.1.2).
  void install(AgxTtbs& ttbs);
  // Everything unmapped and freed. Only after the firmware stopped.
  void shutdown();
  bool ready() const { return upper_.ready() && lower_.ready(); }

  // IAgxMapper: firmware (global) mappings in either half, the TLB invalidated for ASID 0.
  [[nodiscard]] Status map(uint64_t va, uint64_t physical, uint64_t bytes, uat::Protection protection, bool repeat) override;
  [[nodiscard]] Status unmap(uint64_t va, uint64_t bytes) override;

  // Once the firmware runs: unmapping firmware-cached pages first remaps them uncached, has the firmware flush them (9.1.4) and only then
  // clears them. Without a flush (before the firmware starts, after it stopped) such pages are unmapped directly. A failed flush leaves the
  // range mapped (uncached) and returns its status. nullptr detaches; shutdown() detaches as well.
  void set_cache_flush(IAgxCacheFlush* flush);

  // Kernel objects (9.1.5, 0x80-byte granular, zeroed).
  [[nodiscard]] Status allocate(AgxKernelHeap heap, uint64_t bytes, uint64_t alignment, AgxAllocation* out);
  [[nodiscard]] Status free(AgxKernelHeap heap, uint64_t gpu);
  // 10.10: the private or GPU read-only heap has passed 16 MiB or 2048 freed objects; the owner sends the object-cache flush, then calls
  // object_cache_flushed().
  bool object_cache_flush_wanted();
  void object_cache_flushed();
  ByteView cpu_view(AgxKernelHeap heap, uint64_t gpu, uint64_t bytes);

  // A buffer the coprocessor asked for over RTKit (6.2), mapped firmware shared read-write in the RTKit window.
  [[nodiscard]] Status map_rtkit_buffer(uint64_t bus, uint64_t bytes, uint64_t* va);
  [[nodiscard]] Status unmap_rtkit_buffer(uint64_t va);
  // A user timestamp object (17.3 GEM_BIND_OBJECT): its 16 KiB pages, firmware shared read-write, consecutive in the timestamp window.
  [[nodiscard]] Status map_timestamps(ArrayView<const uint64_t> pages, uint64_t* va);
  [[nodiscard]] Status unmap_timestamps(uint64_t va);
  // An I/O window (7.2 step 10): [physical, physical + bytes) rounded out to 16 KiB pages, device memory, firmware read-write or read-only,
  // followed by one unmapped 16 KiB page. `va` receives the address of `physical` itself (the page address plus the sub-page offset).
  [[nodiscard]] Status map_mmio(uint64_t physical, uint64_t bytes, bool writable, uint64_t* va);
  // Several copies of `bytes` (one per entry of `copies`), each rounded out to pages, at consecutive addresses, then one guard page.
  // `va` receives the address of the first copy's first byte.
  [[nodiscard]] Status map_mmio_copies(ArrayView<const uint64_t> copies, uint64_t bytes, bool writable, uint64_t* va);
  // Takes out a window map_mmio() or map_mmio_copies() made (by the address it returned). Only while the firmware does not use it.
  [[nodiscard]] Status unmap_mmio(uint64_t va);
  // The buffer-manager control page: 16 KiB zeroed, at 0x20_0000_0000 GPU shared read-write and at 0xffff_ffae_ffff_0000 firmware shared
  // read-write (7.2 step 8). Busy when it exists already.
  [[nodiscard]] Status map_buffer_manager_control();
  // Unmaps both mappings and frees the page (a failed bring-up, or shutdown after the firmware stopped). Invalid when it does not exist.
  [[nodiscard]] Status unmap_buffer_manager_control();
  uint64_t buffer_manager_control_bus() const { return buffer_manager_.bus(); }

  uint64_t upper_root() const { return upper_.root_bus(); }
  uint64_t lower_root() const { return lower_.root_bus(); }
  Optional<uint64_t> translate(uint64_t va) const;
  bool entry_for(uint64_t va, uint64_t* entry) const;
  AgxHeap& heap(AgxKernelHeap which) { return *heaps_[static_cast<uint32_t>(which)]; }

 private:
  // What the heaps map through: they run under lock_ already.
  class LockedMapper final : public IAgxMapper {
   public:
    explicit LockedMapper(AgxFirmwareSpace& space) : space_(space) {}
    Status map(uint64_t va, uint64_t physical, uint64_t bytes, uat::Protection protection, bool repeat) override {
      return space_.map_locked(va, physical, bytes, protection, repeat);
    }
    Status unmap(uint64_t va, uint64_t bytes) override { return space_.unmap_locked(va, bytes); }

   private:
    AgxFirmwareSpace& space_;
  };

  [[nodiscard]] Status map_locked(uint64_t va, uint64_t physical, uint64_t bytes, uat::Protection protection, bool repeat);
  [[nodiscard]] Status unmap_locked(uint64_t va, uint64_t bytes);
  AgxUatTables& half(uint64_t va) { return va >= uat::kUpperHalfBase ? upper_ : lower_; }
  [[nodiscard]] Status unmap_window(RangeAllocator<256>& window, uint64_t va, uint64_t guard);

  allocators::IAllocator& allocator_;
  IAgxTlb& tlb_;
  kernel::Mutex lock_;
  AgxUatTables upper_, lower_;
  ByteView root_;   // the firmware's upper first-level table, in the `pagetables` region
  LockedMapper locked_mapper_{*this};
  UniquePointer<AgxHeap> heaps_[kHeapCount];
  RangeAllocator<256> rtkit_, timestamps_, mmio_;
  driver::DmaBuffer buffer_manager_;
  IAgxCacheFlush* flush_ = nullptr;
};

}  // namespace hardware::agx
