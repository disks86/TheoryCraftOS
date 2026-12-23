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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDekel.hpp"

namespace hardware::intel_display_skl {

bool IntelDisplaySklDekel::valid(uint32_t tc_port, uint32_t phy_offset) const {
  if (tc_port >= kTcPorts || phy_offset >= kPhyBytes || (phy_offset & 3u) != 0) [[unlikely]] return false;
  const uint64_t address = window_address(tc_port, phy_offset);
  return address + 4 <= r_.length() && uint64_t{kHipIndexReg1} + 4 <= r_.length();
}

// Step 1: the bank into the port's byte of the index register. Returns the window address of step 2.
uint32_t IntelDisplaySklDekel::select(uint32_t tc_port, uint32_t phy_offset) {
  r_.write32(index_register(tc_port), index_value(tc_port, phy_offset >> 12));
  return window_address(tc_port, phy_offset);
}

bool IntelDisplaySklDekel::read(uint32_t tc_port, uint32_t phy_offset, uint32_t* value) {
  if (!valid(tc_port, phy_offset)) [[unlikely]] return false;
  kernel::ScopedMutex hold(mutex_);
  *value = r_.read32(select(tc_port, phy_offset));
  return true;
}

bool IntelDisplaySklDekel::write(uint32_t tc_port, uint32_t phy_offset, uint32_t value) {
  if (!valid(tc_port, phy_offset)) [[unlikely]] return false;
  kernel::ScopedMutex hold(mutex_);
  r_.write32(select(tc_port, phy_offset), value);
  return true;
}

bool IntelDisplaySklDekel::rmw(uint32_t tc_port, uint32_t phy_offset, uint32_t clear, uint32_t set) {
  if (!valid(tc_port, phy_offset)) [[unlikely]] return false;
  kernel::ScopedMutex hold(mutex_);
  const uint32_t address = select(tc_port, phy_offset);
  const uint32_t old = r_.read32(address);
  r_.write32(address, (old & ~clear) | set);
  return true;
}

}  // namespace hardware::intel_display_skl
