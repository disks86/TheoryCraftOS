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

// One Mali Utgard L2 cache (docs/Hardware/Arm/MaliUtgard.md 5.4 and 7.4): the read cache in front of the bus, through which page-table walks go too.
// A command written while STATUS COMMAND_BUSY is set is ignored, so every COMMAND or CLEAR_PAGE write waits for COMMAND_BUSY clear first, and a flush
// waits for it again afterwards (busy poll, 1000 us).
//
// Not synchronized: the device serializes (one job start or one recovery at a time). The waits are short busy polls through the ITimeSource.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardRegisters.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_utgard {

// SIZE (5.4), decoded from its log2 fields. Informative only.
struct L2CacheSize {
  uint32_t bus_width_bits = 0;
  uint64_t cache_bytes = 0;
  uint32_t associativity = 0;
  uint32_t line_bytes = 0;
};
// Each field is 2^field; a field of 32 or more (not a real cache) gives 0 for that value.
L2CacheSize decode_l2_size(uint32_t size);

class MaliUtgardL2Cache {
 public:
  static constexpr uint32_t kMaxReads = 0x1C;
  static constexpr uint32_t kEnable = reg::kL2EnableAccess | reg::kL2EnableReadAllocate;
  static constexpr uint64_t kBusyTimeoutUs = 1000, kBusyIntervalUs = 1;
  static constexpr uint32_t kMaxPageClears = 3;   // more pages than this: CLEAR_ALL (vendor driver, 5.4)

  enum class Status : uint8_t { Ok, Timeout };

  MaliUtgardL2Cache(driver::IRegisterSpace& l2, driver::ITimeSource& time) : l2_(l2), time_(time) {}

  // 7.4: flush, ENABLE = ACCESS | READ_ALLOCATE, MAX_READS = 0x1C.
  [[nodiscard]] Status initialize();
  // CLEAR_ALL and the wait for it (before every job, 10.1).
  [[nodiscard]] Status flush();
  // Invalidates the lines of the 4 KiB pages at these physical addresses (page tables and directories that changed): CLEAR_PAGE for each, or one
  // CLEAR_ALL for more than kMaxPageClears. Addresses are taken down to their page.
  [[nodiscard]] Status invalidate_pages(ArrayView<const uint32_t> physical_pages);
  L2CacheSize size() { return decode_l2_size(l2_.read32(reg::kL2Size)); }

 private:
  [[nodiscard]] bool wait_idle();
  driver::IRegisterSpace& l2_;
  driver::ITimeSource& time_;
};

}  // namespace hardware::mali_utgard
