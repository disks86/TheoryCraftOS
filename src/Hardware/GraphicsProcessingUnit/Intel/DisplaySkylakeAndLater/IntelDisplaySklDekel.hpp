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

// The Dekel PHY index window of display versions 12-13 Type-C ports (docs/Hardware/Intel/DisplaySkylakeAndLater.md 6.4). Each PHY has
// 16 KiB of registers but a 4 KiB window per port at 0x168000 + 0x1000 x tc_port; a PHY-internal offset o ([15:12] bank, [11:0]
// offset) is reached by writing the bank into the port's byte of HIP_INDEX_REG0 (0x1010A0, tc_port 0-3) or HIP_INDEX_REG1 (0x1010A4,
// tc_port 4-5), then accessing the window at o & 0xFFF.
//
// The whole index register is written (the other ports' bytes become 0), which is safe because every access sets the index first and
// all accesses, from every CPU, are serialised by the one mutex of this object: create exactly one per GPU. Callers must not hold a
// spin lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_display_skl {

class IntelDisplaySklDekel {
 public:
  static constexpr uint32_t kWindowBase = 0x168000, kWindowStride = 0x1000;
  static constexpr uint32_t kHipIndexReg0 = 0x1010A0, kHipIndexReg1 = 0x1010A4;
  static constexpr uint32_t kTcPorts = 6;
  static constexpr uint32_t kPhyBytes = 0x4000;   // 16 KiB: banks 0-3

  explicit IntelDisplaySklDekel(driver::IRegisterSpace& registers) : r_(registers) {}

  // False (and nothing touched) for a tc_port above 5, an offset beyond the 16 KiB or not dword-aligned, or a window outside the space.
  [[nodiscard]] bool read(uint32_t tc_port, uint32_t phy_offset, uint32_t* value);
  [[nodiscard]] bool write(uint32_t tc_port, uint32_t phy_offset, uint32_t value);
  // (old & ~clear) | set, with the index set once and the mutex held across the read and the write.
  [[nodiscard]] bool rmw(uint32_t tc_port, uint32_t phy_offset, uint32_t clear, uint32_t set);

  // The index register and the value written to it for a port and bank, and the MMIO address of a PHY offset.
  static constexpr uint32_t index_register(uint32_t tc_port) { return tc_port < 4 ? kHipIndexReg0 : kHipIndexReg1; }
  static constexpr uint32_t index_value(uint32_t tc_port, uint32_t bank) { return (bank & 0xFFu) << (8u * (tc_port % 4u)); }
  static constexpr uint32_t window_address(uint32_t tc_port, uint32_t phy_offset) { return kWindowBase + kWindowStride * tc_port + (phy_offset & 0xFFFu); }

 private:
  bool valid(uint32_t tc_port, uint32_t phy_offset) const;
  uint32_t select(uint32_t tc_port, uint32_t phy_offset);

  driver::IRegisterSpace& r_;
  kernel::Mutex mutex_;
};

}  // namespace hardware::intel_display_skl
