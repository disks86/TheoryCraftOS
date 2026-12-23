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

// The GGTT of a device (docs/Hardware/Intel/MemoryAndSubmission.md 9.2, 7 steps 5 and 9): address-space allocation under the layout rules
// (two reserved pages at 0, the last entry as a guard, the mappable limit, the GuC's WOPCM and 0xfee00000 limits, Sandy Bridge's
// cache-colour guard pages, an SR-IOV virtual function's slice), binding pages through the GTT half of BAR 0 with every unused entry on
// scratch, a shadow of every entry for resume, the posting reads of Broxton and Cherryview, and the periodic GMD_ID write of
// Wa_22019338487.
//
// Large (three range allocators): allocate it with UniquePointer. Thread-safe: one mutex for allocation and entry writes.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgttEntry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::intel_mem {

class IntelMemUncore;
class IntelMemTlb;

struct GgttConfig {
  uint64_t entries = 0;                 // GGTT entries (StolenLayout::ggtt_entries); the address space is entries x 4 KiB, capped at 4 GiB
  uint64_t mappable_bytes = 0;          // the aperture size: the first bytes of the GGTT the CPU reaches through BAR 2 (0: none)
  uint64_t scratch_bus = 0;             // the scratch page's bus address (local-memory offset when scratch_local)
  bool scratch_local = false;
  bool use_scratch = true;              // false: unused entries are 0 (not present), the xe driver's choice without a scratch page
  bool guc = false;                     // a GuC will read GGTT objects: [0xfee00000, top) is reserved
  uint64_t wopcm_bytes = 0;             // with the GuC: objects it touches lie at or above this
  bool wc_mapping = false;              // the GTT window is mapped write-combining (gen 8+ then flushes explicitly)
  bool guc_running = false;             // TLB invalidation also tells the GuC (9.6)
  uint32_t gmd_id_write_interval = 0;   // Wa_22019338487: 1100 (discrete) or 63 (integrated); 0 where the part does not have it
  IntelMemUncore* gmd_id_gt = nullptr;  // whose GMD_ID gets the dummy write (the primary GT on discrete parts, the media GT on integrated)
  uint64_t vf_start = 0, vf_bytes = 0;  // SR-IOV virtual function: the slice of the GGTT it owns (vf_bytes 0: the whole GGTT)
  uint64_t preserve_start = 0, preserve_bytes = 0;   // the firmware framebuffer's entries, kept as they are and reserved (7 step 5)
};

struct GgttPlacement {
  bool mappable = false;    // CPU access through the aperture, or fenced: below the mappable limit
  bool guc = false;         // the GuC reads it: at or above the WOPCM size, below 0xfee00000
  CacheLevel cache = CacheLevel::Cached;   // Sandy Bridge: objects of different cache level are kept a guard page apart
  uint64_t alignment = 4096;
};

class IntelMemGgtt {
 public:
  static constexpr uint64_t kPage = 4096;
  static constexpr uint64_t kGucTop = 0xfee00000;
  static constexpr uint32_t kGmdId = 0xd8c;
  static constexpr uint32_t kPostingRead = 0x101008;
  static constexpr uint32_t kRegions = 3;
  static constexpr uint32_t kRecords = 1024;

  // `gtt` is the GTT window (entry i at i x entry size), `uncore` the primary GT, `tlb` flushes after updates.
  IntelMemGgtt(driver::IRegisterSpace& gtt, IntelMemUncore& uncore, IntelMemTlb& tlb, allocators::IAllocator& allocator);
  IntelMemGgtt(const IntelMemGgtt&) = delete;
  IntelMemGgtt& operator=(const IntelMemGgtt&) = delete;

  // Sets up the allocator, the shadow, and fills every entry with scratch (or 0) except the preserved range, then flushes. OutOfMemory if
  // the shadow cannot be allocated; BadArgument for an inconsistent configuration (no entries, a window too small, a VF slice outside).
  [[nodiscard]] MemStatus initialize(const GgttConfig& config);
  bool ready() const { return ready_; }

  // An address range of `bytes` (rounded up to pages) under `placement`. NoSpace when nothing fits.
  [[nodiscard]] MemStatus allocate(uint64_t bytes, const GgttPlacement& placement, uint64_t* address);
  // A fixed range (a firmware buffer that must stay where it is); NoSpace unless all of it is free.
  [[nodiscard]] MemStatus reserve(uint64_t address, uint64_t bytes);
  // Gives an allocation back; its entries go back to scratch first. BadArgument for an address that is not an allocation's start.
  [[nodiscard]] MemStatus release(uint64_t address);

  // Points the entries from `address` at `pages` (bus addresses, or local-memory offsets with `local`), then flushes. The range must lie in
  // one allocation (or reservation) of this GGTT.
  [[nodiscard]] MemStatus bind(uint64_t address, ArrayView<const uint64_t> pages, CacheLevel cache, bool local = false);
  // `bytes` of physically contiguous memory from `physical`.
  [[nodiscard]] MemStatus bind_contiguous(uint64_t address, uint64_t physical, uint64_t bytes, CacheLevel cache, bool local = false);
  // Entries written as given (the gen 6/7 page-directory entries of 9.3.1), kept in the shadow like any other; the last one is read back
  // before the flush. The range must lie in one allocation.
  [[nodiscard]] MemStatus bind_raw(uint64_t address, ArrayView<const uint64_t> entries);
  // Back to scratch (or 0).
  [[nodiscard]] MemStatus unbind(uint64_t address, uint64_t bytes);
  // Resume (7): the GTT contents are lost; every entry is written again from the shadow, then flushed.
  [[nodiscard]] MemStatus restore();

  // The shadow copy of an entry; 0 past the end.
  uint64_t entry(uint64_t index) const;
  uint64_t scratch_entry() const { return scratch_entry_; }
  uint64_t address_space() const { return space_; }
  uint64_t gmd_id_writes() const { return gmd_id_writes_; }
  // Aperture users on Broxton with VT-d and Cherryview take this lock around CPU access through the aperture (9.2 "Updating").
  kernel::Mutex& aperture_lock() { return aperture_lock_; }
  bool serialize_with_aperture() const;

 private:
  struct Region {
    uint64_t start = 0, end = 0;
    bool mappable = false, guc_ok = false, used = false;
    RangeAllocator<kRecords> space;
  };
  struct Reservation {
    uint64_t start = 0, bytes = 0;
  };
  static constexpr uint32_t kReservations = 8;
  MemStatus write_entries(uint64_t first, uint64_t count, uint64_t fill);
  MemStatus write_one(uint64_t index, uint64_t value);
  MemStatus flush();
  Region* region_of(uint64_t address);
  bool inside_allocation(uint64_t address, uint64_t bytes);

  driver::IRegisterSpace& gtt_;
  IntelMemUncore& uncore_;
  IntelMemTlb& tlb_;
  IntelMemDevice device_;
  GgttConfig config_;
  List<uint64_t> shadow_;
  Region regions_[kRegions];
  Reservation reservations_[kReservations];
  uint64_t space_ = 0;
  uint64_t scratch_entry_ = 0;
  uint32_t entry_bytes_ = 4;
  uint64_t writes_since_gmd_ = 0;
  uint64_t gmd_id_writes_ = 0;
  bool ready_ = false;
  mutable kernel::Mutex mutex_;
  kernel::Mutex aperture_lock_;
};

}  // namespace hardware::intel_mem
