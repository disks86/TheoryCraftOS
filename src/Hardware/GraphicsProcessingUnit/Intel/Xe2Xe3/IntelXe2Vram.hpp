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

// The allocator of a tile's device memory (docs/Hardware/Intel/Xe2Xe3.md 9.1, 14.5.6 step 6): the usable part of local memory (from
// the tile's start to the flat-CCS area or GSMBASE, Xe2LocalMemory::usable_size) handed out in power-of-two blocks of 4 KiB pages
// (a binary buddy system), and the IXe2VramReserver that page offlining takes corrupted pages out of it with.
//
// The document fixes what is managed and that an offlined page is never handed out again; the allocation scheme is this driver's own.
// Layout: one bitmap of free blocks per order (order k = 4 KiB << k, up to 1 GiB, and no larger than the alignment of the tile's
// start, so that every block is aligned to its size in device physical addresses as well), the blocks of a memory that is not a power
// of two laid out greedily from the start. Each order keeps a hint, the first bitmap word that may hold a free block, so that a search
// does not rescan the full words below it. Allocation splits the smallest free block that fits; freeing merges a block with its buddy
// while the buddy is free. Live allocations are kept by address with their order, so a free of an unknown address, of the wrong size or
// a second free is refused instead of corrupting the bitmaps. Reserved (offlined) pages are kept apart and never return.
//
// All calls may come from any thread (one mutex; no call sleeps while holding it).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Ras.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::intel_xe2 {

inline constexpr uint64_t kVramPageBytes = 4096;
inline constexpr uint32_t kVramMaxOrder = 18;   // 1 GiB blocks

enum class VramStatus : uint8_t {
  Ok,
  BadArgument,    // a size of 0, an alignment that is not a power of two, an address outside the memory or not page aligned
  NoMemory,       // no free block that large (device memory is full or too fragmented)
  OutOfMemory,    // the bookkeeping could not be allocated
  NotAllocated,   // free(): not an allocation, or not of this size
  InUse,          // reserve_page(): the page is allocated
  AlreadyReserved,
  NotReady,       // init() has not run
};
const char* vram_status_name(VramStatus status);

struct VramStats {
  uint64_t total = 0;        // bytes managed
  uint64_t free = 0;
  uint64_t largest_free = 0; // the largest block that one allocation can get
  uint64_t reserved = 0;     // offlined bytes
  uint32_t allocations = 0;
};

class IntelXe2Vram final : public IXe2VramReserver {
 public:
  explicit IntelXe2Vram(allocators::IAllocator& allocator);
  IntelXe2Vram(const IntelXe2Vram&) = delete;
  IntelXe2Vram& operator=(const IntelXe2Vram&) = delete;

  // Manages [local.tile_offset, local.tile_offset + local.usable_size), rounded down to pages. Again after shutdown().
  [[nodiscard]] VramStatus init(const Xe2LocalMemory& local);
  // The same for any page-aligned range (tests, and a tile without the probe's structure).
  [[nodiscard]] VramStatus init_range(uint64_t base, uint64_t bytes);
  void shutdown();
  bool ready() const { return ready_; }

  // A block of at least `bytes`, aligned to `alignment` (a power of two; 0 means a page) and to its own size: its device physical
  // address in *address.
  [[nodiscard]] VramStatus allocate(uint64_t bytes, uint64_t alignment, uint64_t* address);
  // Gives back an allocation (`bytes` as it was asked for).
  [[nodiscard]] VramStatus free(uint64_t address, uint64_t bytes);
  // 14.5.6 step 6: takes the free page at `address` out for good.
  [[nodiscard]] VramStatus reserve(uint64_t address);
  bool reserve_page(uint64_t address) override { return reserve(address) == VramStatus::Ok; }
  bool is_reserved(uint64_t address);
  VramStats stats();

 private:
  struct Order {
    explicit Order(allocators::IAllocator& a) : bits(a) {}
    List<uint64_t> bits;    // bit i: block i (offset i << (12 + k) from the base) is free at this order
    uint64_t blocks = 0;    // blocks of this order that lie inside the memory
    uint64_t hint = 0;      // no word below this holds a free block
    uint64_t free = 0;      // free blocks
  };
  static uint32_t order_for(uint64_t bytes);
  bool test(uint32_t k, uint64_t i) const;
  void set_free(uint32_t k, uint64_t i);
  void clear_free(uint32_t k, uint64_t i);
  // The first free block of order k at or above the hint; false when none.
  [[nodiscard]] bool find_free(uint32_t k, uint64_t* index);
  void release_locked(uint64_t offset, uint32_t k);

  kernel::Mutex mutex_;
  bool ready_ = false;
  uint64_t base_ = 0, bytes_ = 0;
  uint32_t max_order_ = 0;
  Order orders_[kVramMaxOrder + 1];
  Dictionary<uint64_t, uint8_t> allocated_;   // offset -> order
  Dictionary<uint64_t, uint8_t> reserved_;    // offset of each offlined page
};

}  // namespace hardware::intel_xe2
