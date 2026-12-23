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

// Page-granular DMA memory that need not be physically contiguous, and the radix-3 table that describes it to GSP (docs/Hardware/Nvidia/
// GspRm.md section 8.4): the RM image and the suspend/resume buffer (15.2) are both handed over this way. The memory is allocated in chunks
// (so a tens-of-MiB image does not need one contiguous block), and every 4 KiB page has a bus address the table lists in order.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::nv_gsp {

inline constexpr uint64_t kGspPageBytes = 4096;

class NvGspPagedMemory {
 public:
  static constexpr uint64_t kDefaultChunkBytes = 2ull << 20;

  explicit NvGspPagedMemory(allocators::IAllocator& allocator) : allocator_(allocator), chunks_(allocator) {}

  // Zeroed memory of `bytes` rounded up to whole pages, in chunks of at most `chunk_bytes` (a multiple of the page). False when memory runs
  // out; nothing stays allocated then.
  [[nodiscard]] bool allocate(uint64_t bytes, uint64_t chunk_bytes = kDefaultChunkBytes);
  void release();

  uint64_t size() const { return size_; }                       // whole pages
  uint64_t page_count() const { return size_ / kGspPageBytes; }
  // The bus address of page `index` (index < page_count()).
  uint64_t page_address(uint64_t index) const;
  // Copies `bytes` in at `offset` (false when it does not fit), and out again.
  [[nodiscard]] bool write(uint64_t offset, ConstByteView bytes);
  [[nodiscard]] bool read(uint64_t offset, ByteView out) const;
  void clean() const;        // the CPU wrote, the device will read
  void invalidate() const;   // the device wrote, the CPU will read

 private:
  allocators::IAllocator& allocator_;
  List<driver::DmaBuffer> chunks_;
  uint64_t chunk_bytes_ = 0;
  uint64_t size_ = 0;
};

// The three-level table: level 2 lists every page of the memory in order (512 addresses per page), level 1 is one page listing the level-2
// pages, level 0 is one page whose first entry is the level-1 page. One level-1 page limits the memory to 512 x 512 pages (1 GiB).
class NvGspRadix3 {
 public:
  static constexpr uint64_t kEntriesPerPage = kGspPageBytes / 8;
  static constexpr uint64_t kMaxBytes = kEntriesPerPage * kEntriesPerPage * kGspPageBytes;

  explicit NvGspRadix3(allocators::IAllocator& allocator) : allocator_(allocator) {}

  // Builds the table for `memory` (which must stay allocated while GSP uses the table). False for empty memory, memory above 1 GiB, or when the
  // table cannot be allocated; nothing stays allocated then.
  [[nodiscard]] bool build(const NvGspPagedMemory& memory);
  void release();

  // What the WPR metadata (sysmemAddrOfRadix3Elf) or the S/R metadata takes.
  uint64_t level0_address() const { return level0_.bus(); }
  bool built() const { return level0_.valid(); }
  // Walks the table as GSP does: the bus address of the byte at `offset` of the described memory, or 0 when the table has no page there.
  uint64_t translate(uint64_t offset) const;

 private:
  allocators::IAllocator& allocator_;
  driver::DmaBuffer level0_, level1_, level2_;
  uint64_t pages_ = 0;
};

}  // namespace hardware::nv_gsp
