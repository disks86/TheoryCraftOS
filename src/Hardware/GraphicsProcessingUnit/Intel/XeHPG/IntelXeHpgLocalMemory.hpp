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

// The allocator of DG2 / ATS-M local memory (docs/Hardware/Intel/XeHPG.md 9.1, 9.4): offsets in [0, ccs_base), the usable part below
// the flat-CCS store, in units of the 64 KiB local page (sizes and alignments are multiples of it, so every buffer can be mapped with
// 64 KiB, 2 MiB or 1 GiB entries). Two regions after the policy of 9.1:
//
//  - the CPU-visible region [0, min(BAR 2, usable)): buffers that need CPU access come only from here, and a request fails early when its
//    free count is too small;
//  - the rest: buffers without that need go here first ("top-down", so the visible part stays free), and fall back to the visible region.
//
// A page reported bad is retired: the 64 KiB page that holds it is taken out and never handed out again. Every allocation is one
// contiguous range (the copy engine and the identity map of 9.7 work on ranges). Thread-safe: one kernel::Mutex around both regions.
// Large: allocate it with UniquePointer.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgMemory.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::intel_xehpg {

struct LocalAllocation {
  uint64_t offset = 0;   // in local memory (the device address a page-table entry holds, 9.4)
  uint64_t bytes = 0;
  bool cpu_visible = false;
};

class XeHpgLocalMemory {
 public:
  static constexpr uint64_t kPage = 64 * 1024;
  static constexpr uint32_t kRecords = 2048;

  XeHpgLocalMemory() = default;
  XeHpgLocalMemory(const XeHpgLocalMemory&) = delete;
  XeHpgLocalMemory& operator=(const XeHpgLocalMemory&) = delete;

  // From the probed layout (probe_local_memory). `reserved_low` bytes at offset 0 are kept out (the firmware framebuffer, or 0); it is
  // rounded up to 64 KiB. BadArgument for a layout with nothing usable or a reserve larger than it.
  [[nodiscard]] XeHpgStatus initialize(const LocalMemoryLayout& layout, uint64_t reserved_low = 0);

  // `bytes` (rounded up to 64 KiB) aligned to `alignment` (a power of two; at least 64 KiB is used). `cpu_access`: from the visible region
  // only. NoSpace when it does not fit (an ordinary outcome), BadArgument for 0 bytes or a bad alignment, NotReady before initialize().
  [[nodiscard]] XeHpgStatus allocate(uint64_t bytes, uint64_t alignment, bool cpu_access, LocalAllocation* out);
  // Gives an allocation back. BadArgument for an offset that is not an allocation's start.
  [[nodiscard]] XeHpgStatus release(uint64_t offset);
  // Takes the 64 KiB page holding `offset` out for good. Busy when the page is part of a live allocation (the owner must move the buffer
  // first and retire again), BadArgument outside the usable range; Ok when the page was free or retired already.
  [[nodiscard]] XeHpgStatus retire(uint64_t offset);

  uint64_t usable_bytes() const { return usable_; }
  uint64_t visible_bytes() const { return visible_; }
  uint64_t free_bytes() const;
  uint64_t free_visible_bytes() const;
  uint32_t retired_pages() const;

 private:
  struct Region {
    uint64_t start = 0, end = 0;
    uint64_t free = 0;
    RangeAllocator<kRecords> space;
  };
  static constexpr uint32_t kMaxRetired = 256;
  Region* region_of(uint64_t offset);
  bool is_retired(uint64_t page) const;

  Region visible_region_, hidden_region_;
  uint64_t usable_ = 0, visible_ = 0;
  uint64_t retired_[kMaxRetired] = {};
  uint32_t retired_count_ = 0;
  bool ready_ = false;
  mutable kernel::Mutex mutex_;
};

}  // namespace hardware::intel_xehpg
