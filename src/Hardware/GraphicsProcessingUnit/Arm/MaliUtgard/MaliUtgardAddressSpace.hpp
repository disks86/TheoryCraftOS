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

// The GPU address spaces of Mali Utgard (docs/Hardware/Arm/MaliUtgard.md 9): 32-bit virtual to 32-bit physical addresses, a page directory of 1024
// entries indexed by VA bits 31:22 and page tables of 1024 entries indexed by VA bits 21:12, both 4 KiB. All MMUs a job uses point at one directory.
//
//   MaliUtgardAddressSpace space(allocator);
//   if (!space.initialize(Model::Mali450, dlbu_page.bus())) ...    // Mali-450/470: the DLBU working page at 0xFFF00000 (9.4)
//   uint32_t va = 0;
//   TouchedPages touched;
//   if (!space.map(buffer, kPageDefault, &va, &touched)) ...       // a driver::DmaBuffer below 4 GiB
//   (void)l2.invalidate_pages(touched.view());                     // page-table walks go through the L2 (9.3)
//   mmu.zap();                                                     // if a job of this space may run
//
// Locking: every call takes the space's mutex, so map, unmap and translate may come from any thread (never from an interrupt routine: map allocates).
// The TLB zap and the L2 invalidation are the caller's: it knows which MMUs the space is loaded on.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/PageTableBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardLayout.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::mali_utgard {

// --- Page-table entries (9.2).
inline constexpr uint32_t kPagePresent = 1u << 0, kPageRead = 1u << 1, kPageWrite = 1u << 2, kPageOverrideCache = 1u << 3, kPageWriteCacheable = 1u << 4,
                          kPageWriteAllocate = 1u << 5, kPageWriteBufferable = 1u << 6, kPageReadCacheable = 1u << 7, kPageReadAllocate = 1u << 8;
inline constexpr uint32_t kPageFlagMask = 0x1FFu;
// What Linux maps every page with: present, read, write, override cache, write cacheable, write bufferable, read cacheable, read allocate.
inline constexpr uint32_t kPageDefault = 0x1DF;
// The uncached combination (present, read, write): the fault-flush page (15.3).
inline constexpr uint32_t kPageUncached = 0x7;
static_assert(kPageDefault == (kPagePresent | kPageRead | kPageWrite | kPageOverrideCache | kPageWriteCacheable | kPageWriteBufferable | kPageReadCacheable |
                               kPageReadAllocate));
inline constexpr uint32_t kPageBytes = 4096;
inline constexpr uint32_t kDlbuPageVa = 0xFFF00000;   // Mali-450/470: the DLBU's working page in every address space (9.1, 9.4)

// The format for driver::PageTableBuilder: two levels of 1024 32-bit entries. A directory entry is the table's physical address (bits 31:12) with
// PRESENT; a page entry the page's address with the flags given to map(). The MMU walks through the L2 cache, not the CPU's caches, so every entry
// written is cleaned to memory.
class MaliUtgardPageFormat final : public driver::IPageTableFormat {
 public:
  static driver::PageTableShape shape();
  uint64_t table_entry(uint64_t table_bus_address, uint32_t) const override { return (table_bus_address & 0xFFFFF000u) | kPagePresent; }
  uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t) const override {
    return (physical & 0xFFFFF000u) | (flags & kPageFlagMask) | kPagePresent;
  }
  bool present(uint64_t entry, uint32_t) const override { return (entry & kPagePresent) != 0; }
  bool is_block(uint64_t, uint32_t) const override { return false; }
  uint64_t table_address(uint64_t entry, uint32_t) const override { return entry & 0xFFFFF000u; }
  uint64_t leaf_address(uint64_t entry, uint32_t) const override { return entry & 0xFFFFF000u; }
  void entries_written(ConstByteView entries, bool) const override { driver::dma_clean(entries); }
};

// The page-table and directory pages a change wrote: what must be invalidated in the L2 caches (CLEAR_PAGE for up to three, CLEAR_ALL beyond, 5.4).
struct TouchedPages {
  static constexpr uint32_t kMax = 3;
  uint32_t pages[kMax] = {};
  uint32_t count = 0;
  bool many = false;   // more than kMax pages: flush the whole cache
  void add(uint32_t page);
  ArrayView<const uint32_t> view() const { return ArrayView<const uint32_t>(pages, count); }
};

class MaliUtgardAddressSpace {
 public:
  static constexpr uint32_t kMaxRanges = 2048;   // VA ranges allocated at one time
  static constexpr uint32_t kFirstVa = kPageBytes;   // page 0 is never handed out, so 0 can mean "no address"

  explicit MaliUtgardAddressSpace(allocators::IAllocator& allocator) : builder_(allocator, format_) {}
  MaliUtgardAddressSpace(const MaliUtgardAddressSpace&) = delete;
  MaliUtgardAddressSpace& operator=(const MaliUtgardAddressSpace&) = delete;

  // Allocates the directory and sets the VA range: up to 0xFFFFF000 on Mali-400, up to 0xFFF00000 on Mali-450/470 where the DLBU page at kDlbuPageVa is
  // mapped (`dlbu_page` its physical address; required there). False: out of memory, or a bad DLBU page.
  [[nodiscard]] bool initialize(Model model, uint64_t dlbu_page = 0);
  void shutdown();
  bool ready() const;
  // The physical address of the directory, for DTE_ADDR (0 before initialize()).
  uint32_t directory() const;
  uint32_t va_end() const { return va_end_; }

  // Takes a VA range of `bytes` (rounded up to 4 KiB) aligned to `alignment` (a power of two, at least 4 KiB), mapping nothing yet. False: no room.
  [[nodiscard]] bool reserve(uint64_t bytes, uint64_t alignment, uint32_t* va);
  // Maps [physical, physical + bytes) at `va`, inside one reserved range. `physical` page-aligned and below 4 GiB, `bytes` rounded up to 4 KiB.
  // False and nothing changed: outside a reservation, already mapped, or out of memory for a page table.
  [[nodiscard]] bool map_at(uint32_t va, uint64_t physical, uint64_t bytes, uint32_t flags, TouchedPages* touched = nullptr);
  // reserve() and map_at() in one.
  [[nodiscard]] bool map(uint64_t physical, uint64_t bytes, uint32_t flags, uint32_t* va, TouchedPages* touched = nullptr);
  [[nodiscard]] bool map(const driver::DmaBuffer& buffer, uint32_t flags, uint32_t* va, TouchedPages* touched = nullptr) {
    return buffer.valid() && map(buffer.bus(), buffer.size(), flags, va, touched);
  }
  // Takes the pages of [va, va + bytes) out (pages not mapped are passed over); the range stays reserved. False for a range outside a reservation.
  [[nodiscard]] bool unmap(uint32_t va, uint64_t bytes, TouchedPages* touched = nullptr);
  // Unmaps a whole reserved range and gives the VA back. False if no reservation starts at `va`.
  [[nodiscard]] bool release(uint32_t va, TouchedPages* touched = nullptr);

  Optional<uint64_t> translate(uint32_t va) const;
  // The raw page entry of `va` (0 when the table is missing), for fault reports and tests.
  uint32_t entry(uint32_t va) const;
  uint32_t table_count() const;
  uint32_t range_count() const;

 private:
  // The directory entry `index` as it is in memory.
  uint32_t directory_entry(uint32_t index) const;
  // The table pages behind [va, va + bytes), and the directory if `directory_changed`.
  void touched_pages(uint32_t va, uint64_t bytes, bool directory_changed, TouchedPages* out) const;
  bool inside_reservation(uint32_t va, uint64_t bytes) const;

  MaliUtgardPageFormat format_;
  driver::PageTableBuilder builder_;
  RangeAllocator<kMaxRanges> ranges_;
  uint32_t va_end_ = 0;
  bool dlbu_mapped_ = false;
  mutable kernel::Mutex mutex_;
};

// The vendor driver's fault-flush page directory (15.3): every one of its 1024 entries points at one page table whose 1024 entries all map one zeroed
// page with PRESENT | READ | WRITE, so every address resolves. A faulting MMU is pointed at it so its master can finish its accesses before the reset.
class MaliUtgardFlushDirectory {
 public:
  [[nodiscard]] bool initialize(allocators::IAllocator& allocator);
  void shutdown();
  bool ready() const { return directory_.valid(); }
  uint32_t directory() const { return static_cast<uint32_t>(directory_.bus()); }
  uint32_t page() const { return static_cast<uint32_t>(page_.bus()); }

 private:
  driver::DmaBuffer directory_, table_, page_;
};

}  // namespace hardware::mali_utgard
