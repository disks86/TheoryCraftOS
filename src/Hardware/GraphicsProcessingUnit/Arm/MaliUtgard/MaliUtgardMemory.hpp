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

// GPU memory of Mali Utgard (docs/Hardware/Arm/MaliUtgard.md 4.3, 9, 10.5 and 17): buffers of device memory below 4 GiB mapped into one address
// space, and the growable tile heap (Linux's heap buffer: a VA range of the buffer's full size of which only a part is backed, 8 pages at first,
// doubled each time the PLBU runs out, up to the full size).
//
//   MaliUtgardHeap heap;
//   if (!heap.create(allocator, space, 16 << 20, &touched)) ...      // 16 MiB of VA, 32 KiB backed
//   HeapGrowth growth;
//   if (plan_heap_growth(end - heap.va(), heap.backed(), heap.size(), &growth) && growth.grow) (void)heap.grow_to(growth.backed_bytes, &touched);
//
// Not synchronized: the device calls these under its mutex (the address space locks itself). Never from an interrupt routine: they allocate.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardAddressSpace.hpp"

namespace hardware::mali_utgard {

// Device memory with a GPU address. Made and given back by MaliUtgardDevice (create_buffer / destroy_buffer).
struct MaliUtgardBuffer {
  driver::DmaBuffer memory;
  uint32_t va = 0;                            // the GPU address of memory.view()[0], 4 KiB aligned
  MaliUtgardAddressSpace* space = nullptr;    // the address space it is mapped in
  bool valid() const { return memory.valid(); }
  ByteView view() const { return memory.view(); }
  // After the CPU wrote what the GPU will read / before the CPU reads what the GPU wrote (6: the GPU does not see the CPU's caches).
  void clean() const { memory.clean(); }
  void invalidate() const { memory.invalidate(); }
};

// Allocates `bytes` (rounded up to 4 KiB) of zeroed device memory below 4 GiB (the GPU masters the bus with 32-bit addresses, 4.3) and maps it
// with the default flags. False, with nothing allocated or mapped, when memory or address space ran out.
[[nodiscard]] bool create_buffer(allocators::IAllocator& allocator, MaliUtgardAddressSpace& space, uint64_t bytes, MaliUtgardBuffer* out,
                                 TouchedPages* touched);
// Unmaps and frees. The caller has made sure no job uses it, and invalidates the L2 pages and zaps the TLBs of the MMUs the space is loaded on.
void destroy_buffer(MaliUtgardBuffer& buffer, TouchedPages* touched);

class MaliUtgardHeap;

// Where buffers and heaps come from: MaliUtgardDevice (which also invalidates the L2 pages of the tables it wrote and zaps the TLBs), or in host tests a
// stand-in over the free functions below. Used by the parts that own GPU memory of their own (MaliUtgardPlbSets).
class IMaliUtgardMemory {
 public:
  [[nodiscard]] virtual bool create_buffer(MaliUtgardAddressSpace& space, uint64_t bytes, MaliUtgardBuffer* out) = 0;
  virtual void destroy_buffer(MaliUtgardBuffer& buffer) = 0;
  [[nodiscard]] virtual bool create_heap(MaliUtgardAddressSpace& space, uint64_t bytes, MaliUtgardHeap* out) = 0;
  virtual void destroy_heap(MaliUtgardHeap& heap) = 0;

 protected:
  ~IMaliUtgardMemory() = default;   // not deleted through the interface (the kernel has no operator delete)
};

class MaliUtgardHeap {
 public:
  // Backing pieces: the first 32 KiB, then one piece per doubling. A 4 GiB range needs 1 + 17 pieces.
  static constexpr uint32_t kMaxPieces = 20;

  MaliUtgardHeap() = default;
  ~MaliUtgardHeap() { destroy(nullptr); }
  MaliUtgardHeap(const MaliUtgardHeap&) = delete;
  MaliUtgardHeap& operator=(const MaliUtgardHeap&) = delete;

  // Reserves `bytes` of VA (rounded up to 4 KiB; at least kHeapInitialBytes) and backs the first kHeapInitialBytes (17, `heap_init_nr_pages` 8).
  // False with nothing reserved or allocated.
  [[nodiscard]] bool create(allocators::IAllocator& allocator, MaliUtgardAddressSpace& space, uint64_t bytes, TouchedPages* touched);
  // Backs [backed(), `backed_bytes`) with one new piece and maps it. False, changing nothing, when `backed_bytes` is not larger than backed() or past
  // size(), or memory ran out.
  [[nodiscard]] bool grow_to(uint32_t backed_bytes, TouchedPages* touched);
  // Unmaps everything, gives the VA back and frees the pieces.
  void destroy(TouchedPages* touched);

  bool valid() const { return space_ != nullptr; }
  uint32_t va() const { return va_; }
  uint32_t size() const { return size_; }
  uint32_t backed() const { return backed_; }
  MaliUtgardAddressSpace* space() const { return space_; }
  uint32_t piece_count() const { return piece_count_; }

 private:
  allocators::IAllocator* allocator_ = nullptr;
  MaliUtgardAddressSpace* space_ = nullptr;
  uint32_t va_ = 0, size_ = 0, backed_ = 0;
  driver::DmaBuffer pieces_[kMaxPieces];
  uint32_t piece_count_ = 0;
};

}  // namespace hardware::mali_utgard
