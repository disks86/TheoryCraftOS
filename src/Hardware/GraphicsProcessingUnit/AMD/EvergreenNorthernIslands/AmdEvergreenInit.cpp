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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenInit.hpp"

namespace hardware::amd_evergreen {

uint32_t apply_golden_table(driver::IRegisterSpace& mmio, ArrayView<const tables::GoldenEntry> table) {
  uint32_t skipped = 0;
  const uint64_t length = mmio.length();
  for (const tables::GoldenEntry& entry : table) {
    if ((entry.offset & 3) != 0 || length < 4 || entry.offset > length - 4) [[unlikely]] {
      ++skipped;
      continue;
    }
    if (entry.mask == 0xFFFFFFFFu) {
      mmio.write32(entry.offset, entry.value);
      continue;
    }
    const uint32_t old = mmio.read32(entry.offset);
    mmio.write32(entry.offset, (old & ~entry.mask) | entry.value);
  }
  return skipped;
}

uint32_t apply_golden_registers(driver::IRegisterSpace& mmio, const AmdEvergreenChip& chip) {
  const AmdEvergreenChip::GoldenTables tables = chip.golden_tables();
  uint32_t skipped = 0;
  for (uint32_t i = 0; i < tables.count; ++i) skipped += apply_golden_table(mmio, tables.table[i]);
  return skipped;
}

void clear_hdp_surfaces(driver::IRegisterSpace& mmio) {
  for (uint32_t set = 0; set < kHdpSurfaceSets; ++set) {
    const uint32_t base = kHdpSurfaceFirst + set * kHdpSurfaceStride;
    for (uint32_t r = 0; r < kHdpSurfaceRegisters; ++r) mmio.write32(base + r * 4, 0);
  }
}

}  // namespace hardware::amd_evergreen
