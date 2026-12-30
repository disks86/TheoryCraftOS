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
// The page-reclaim list of Nova Lake P (docs/Hardware/Intel/Xe2Xe3.md 9.4.1) and the 1 MiB pool its buffers come from.
//
// When an unbind on the primary GT produced a valid list, the range invalidation goes out without a sequence number and without the
// flush-cache bit, followed by PAGE_RECLAMATION with the real sequence number and the list's address (IntelUc's
// UcTlbInvalidator::invalidate_range_reclaim sends that pair). An abandoned list, or one whose buffer could not be had, means the
// normal range invalidation with flush-cache instead. The list is filled by IntelXe2PageTable::unmap (the rules of 9.4.1 steps 2 to 4).
//
// The list itself is plain data built by one thread. The pool hands out slots lock-free (an atomic bitmap): any thread may allocate
// and release; a slot is released when its invalidation fence signals.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_xe2 {

inline constexpr uint32_t kReclaimBufferBytes = 4096;
inline constexpr uint32_t kReclaimSlotEntries = kReclaimBufferBytes / 8;   // 512, the last one is the terminator
inline constexpr uint32_t kReclaimMaxEntries = kReclaimSlotEntries - 1;    // 511 pages
inline constexpr uint8_t kReclaimCode4K = 0, kReclaimCode64K = 4, kReclaimCode2M = 9;
inline constexpr uint64_t kReclaimAddressMask = 0x000FFFFFFFFFF000ull;    // bits 51:12

// An entry: bit 0 valid, bits 6:1 the size code (page = 2^(12 + code) bytes), bits 51:12 the page's physical address (masked to the
// page size) in 4 KiB units placed at bit 12; reserved bits 0.
constexpr uint64_t reclaim_entry(uint64_t physical, uint8_t size_code) {
  const uint64_t page_mask = ~((uint64_t{1} << (12 + size_code)) - 1);
  return 1u | (uint64_t{size_code & 0x3Fu} << 1) | (physical & page_mask & kReclaimAddressMask);
}

enum class ReclaimAbandon : uint8_t {
  None,
  Full,              // more than 511 pages
  UnsupportedSize,   // a page that is not 4 KiB, 64 KiB or 2 MiB (a 1 GiB page)
  UnwrittenEntry,    // a page-table entry in the range read back as 0
  UnlistedTable,     // a table whose pages the walk could not list
};
const char* reclaim_abandon_name(ReclaimAbandon reason);

class Xe2PageReclaimList {
 public:
  // The page at `physical` (any address inside it) of 2^(12 + code) bytes. A code other than 0, 4 and 9 abandons the list, as does
  // the 512th page. Adding to an abandoned list does nothing.
  void add(uint64_t physical, uint8_t size_code);
  void abandon(ReclaimAbandon reason);
  void clear();

  bool valid() const { return reason_ == ReclaimAbandon::None; }
  ReclaimAbandon reason() const { return reason_; }
  uint32_t count() const { return count_; }
  ArrayView<const uint64_t> entries() const { return ArrayView<const uint64_t>(entries_, count_); }
  // The bytes handed to the GuC: the entries and the all-zero terminator, (count + 1) x 8.
  uint32_t bytes() const { return (count_ + 1) * 8; }
  // Writes the entries and the terminator, little-endian, at the start of `out`. False (nothing written) for an abandoned list or a
  // view shorter than bytes().
  [[nodiscard]] bool write_to(ByteView out) const;

 private:
  uint64_t entries_[kReclaimMaxEntries] = {};
  uint32_t count_ = 0;
  ReclaimAbandon reason_ = ReclaimAbandon::None;
};

// The tile's 1 MiB pool of 4 KiB list buffers (9.4.1).
class Xe2ReclaimPool {
 public:
  static constexpr uint32_t kPoolBytes = 1u << 20;
  static constexpr uint32_t kSlots = kPoolBytes / kReclaimBufferBytes;   // 256

  // Allocates the pool's memory. `gpu_base` is the address the GuC sees it at (its GGTT address once mapped there).
  [[nodiscard]] bool initialize(allocators::IAllocator& allocator, driver::DmaZone zone = driver::DmaZone::Below4G);
  void set_gpu_base(uint64_t gpu_base) { gpu_base_ = gpu_base; }
  void shutdown();

  // A free slot; empty when every slot is in use (an ordinary outcome: the unbind then flushes the normal way).
  [[nodiscard]] Optional<uint32_t> allocate();
  void release(uint32_t slot);
  uint32_t in_use() const;

  ByteView slot_view(uint32_t slot) const { return memory_.view().subview(uint64_t{slot} * kReclaimBufferBytes, kReclaimBufferBytes); }
  uint64_t slot_bus(uint32_t slot) const { return memory_.bus() + uint64_t{slot} * kReclaimBufferBytes; }
  uint64_t slot_gpu_address(uint32_t slot) const { return gpu_base_ + uint64_t{slot} * kReclaimBufferBytes; }
  // Writes `list` into the slot and cleans it to memory. False for an abandoned list.
  [[nodiscard]] bool fill(uint32_t slot, const Xe2PageReclaimList& list) const;
  bool ready() const { return memory_.valid(); }

 private:
  driver::DmaBuffer memory_;
  uint64_t gpu_base_ = 0;
  uint64_t used_[kSlots / 64] = {};
};

// Which PAT indices carry the transient-display L3 policy (bit n: index n), whose pages are left out of the list (9.4.1 step 2).
uint32_t transient_display_pat_mask(uint16_t graphics_version);

}  // namespace hardware::intel_xe2
