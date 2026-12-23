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

// The stolen-memory allocator of a Gen7 GPU (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md sections 4, 9 "Tiling, fences and stolen memory"
// and 15 "RC6, Bay Trail" step 1, section 18 item 5):
//
//  - only [stolen base, reserved base) is handed out: nothing is ever placed in the hardware's reserved range at the top (section 4),
//    and nothing at all when the probe found stolen memory unusable (a virtual machine, an inconsistent reserved range);
//  - ranges the firmware already uses (its boot framebuffer) are reserved at their address;
//  - the Bay Trail power context: VLV_PCBR (0x182120) holds the physical address of a 24 KiB area in bits 31:12. If the firmware left it 0
//    the unit allocates 24 KiB, 4 KiB aligned, at the top of the allocatable range (the place the wave 1 RC6 code expects) and hands the
//    address to the RC6 code, which writes the register; if it is non-zero, that range is marked as in use.
//
// Thread-safe (one mutex). Addresses are bus addresses (stolen memory is physical memory the firmware set aside).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStolen.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_gen7 {

inline constexpr uint32_t kVlvPcbrOffset = 0x182120;
inline constexpr uint64_t kVlvPowerContextBytes = 24 * 1024;

class IntelGen7Stolen {
 public:
  static constexpr uint32_t kRecords = 64;
  static constexpr uint64_t kPage = 4096;

  IntelGen7Stolen() = default;
  IntelGen7Stolen(const IntelGen7Stolen&) = delete;
  IntelGen7Stolen& operator=(const IntelGen7Stolen&) = delete;

  // Sets the allocator up from the probe. Ok with nothing to hand out when stolen memory is unusable or empty (allocations then answer
  // NoSpace). BadArgument for a layout whose reserved range is not inside stolen memory.
  [[nodiscard]] intel_mem::MemStatus initialize(const intel_mem::StolenLayout& layout);
  // A firmware range at a fixed address (rounded out to pages, clipped to the allocatable range). NoSpace unless all of it is free.
  [[nodiscard]] intel_mem::MemStatus reserve(uint64_t address, uint64_t bytes);
  // `bytes` (rounded up to pages) with `alignment` (a power of two, at least a page). NoSpace when nothing fits; NotReady before
  // initialize(); BadArgument for a zero size or a bad alignment.
  [[nodiscard]] intel_mem::MemStatus allocate(uint64_t bytes, uint64_t alignment, uint64_t* address);
  // BadArgument unless `address` is the start of an allocation (reservations are kept).
  [[nodiscard]] intel_mem::MemStatus release(uint64_t address);

  // Bay Trail, section 15 step 1. Reads VLV_PCBR through `uncore`: non-zero, the 24 KiB from its address are reserved (BadArgument if
  // that range is not free stolen memory: the firmware's value cannot be honoured); zero, 24 KiB are allocated at the top. `*address` is
  // the power context's address either way, `*from_firmware` which case it was. Unsupported on Ivy Bridge and Haswell; Dead / NoWake as
  // the register access reports.
  [[nodiscard]] intel_mem::MemStatus power_context(const Gen7Variant& variant, intel_mem::IntelMemUncore& uncore, uint64_t* address,
                                                   bool* from_firmware);

  uint64_t base() const { return base_; }
  uint64_t end() const { return end_; }
  uint64_t free_bytes() const;

 private:
  mutable kernel::Mutex mutex_;
  RangeAllocator<kRecords> space_;
  uint64_t base_ = 0, end_ = 0;
  bool ready_ = false;
};

}  // namespace hardware::intel_gen7
