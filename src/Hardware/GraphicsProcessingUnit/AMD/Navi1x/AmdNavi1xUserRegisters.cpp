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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xUserRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRegisters.hpp"

namespace hardware::amd_navi1x {

namespace {

namespace gc = reg::gc;

// Ascending, so that a lookup is a binary search.
constexpr uint32_t kRegisters[kUserReadableRegisterCount] = {
    gc::kSdma0StatusReg,   gc::kSdma1StatusReg,      gc::kGrbmStatus2,    gc::kGrbmStatus,   gc::kGrbmStatusSe0,
    gc::kGrbmStatusSe1,    gc::kGrbmStatusSe2,       gc::kGrbmStatusSe3,  gc::kCpCpcStatus,  gc::kCpCpcBusyStat,
    gc::kCpCpcStalledStat1, gc::kCpCpfStatus,        gc::kCpCpfBusyStat,  gc::kCpCpfStalledStat1, gc::kCpStalledStat3,
    gc::kCpStalledStat1,   gc::kCpStalledStat2,      gc::kCpStat,         gc::kGbAddrConfig,
};
constexpr uint32_t kListed = kUserReadableRegisterCount;

constexpr bool ascending() {
  for (uint32_t i = 1; i < kListed; ++i) {
    if (kRegisters[i - 1] >= kRegisters[i]) return false;
  }
  return true;
}
static_assert(ascending(), "the 11.11 list must stay sorted for the lookup");
static_assert(gc::kGrbmStatus == 0x08010 && gc::kCpStat == 0x08680 && gc::kGbAddrConfig == 0x098F8 && gc::kSdma1StatusReg == 0x06214,
              "11.11 register offsets");

}  // namespace

ArrayView<const uint32_t> user_readable_registers() { return ArrayView<const uint32_t>(kRegisters, kListed); }

bool user_readable_register(uint32_t byte_offset) {
  uint32_t low = 0, high = kListed;
  while (low < high) {
    const uint32_t mid = (low + high) / 2;
    const uint32_t value = kRegisters[mid];
    if (value == byte_offset) return true;
    low = value < byte_offset ? mid + 1 : low;
    high = value < byte_offset ? high : mid;
  }
  return false;
}

}  // namespace hardware::amd_navi1x
