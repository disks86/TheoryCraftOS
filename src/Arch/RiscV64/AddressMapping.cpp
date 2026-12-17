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

#include "Arch/AddressMapping.hpp"
#include "Arch/RiscV64/PageProtector.hpp"

namespace arch {

// Walks the page tables, which lie in identity-mapped memory.
bool cpu_maps(uint64_t address) {
  const uint64_t satp = arch_riscv64::cpu_paging_host().satp(), mode = satp >> 60;
  if (mode == 0) return true;                      // no translation
  if (mode < 8 || mode > 10) [[unlikely]] return false;
  const uint32_t levels = static_cast<uint32_t>(mode) - 5, unused = 64 - (12 + 9 * levels);
  if (static_cast<uint64_t>(static_cast<int64_t>(address << unused) >> unused) != address) return false;   // (addresses are signed)
  uint64_t table = (satp & ((uint64_t{1} << 44) - 1)) << 12;
  for (uint32_t level = levels; level > 0; --level) {
    // The firmware's table, which the CPU is using: 512 entries at a page boundary.
    const uint64_t entry = reinterpret_cast<const volatile uint64_t*>(table)[(address >> (12 + 9 * (level - 1))) & 511];
    if (!(entry & 1)) return false;
    if (entry & 0xE) return (entry & 2) != 0;      // a page: readable?
    table = ((entry >> 10) & ((uint64_t{1} << 44) - 1)) << 12;
  }
  return false;
}

}  // namespace arch
