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
// A model of the Xe2/Xe3 page walker, written from docs/Hardware/Intel/Xe2Xe3.md 9.3 (not from the driver), for IntelXe2PageTableTest.
// It reads the tables the driver built in DmaArena memory, starting at the root, as the GPU would.
//
// Assumptions of this model:
//  1. Five levels, the root at level 4; an entry of level n is indexed by address bits 12 + 9n + 8 : 12 + 9n.
//  2. Bit 0 clear: the access faults. Bit 7 at level 1 or 2: a 2 MiB or 1 GiB leaf. Levels 3 and 4 have no huge pages.
//  3. A level-1 table entry with bit 6 points at a compact table of 32 entries of 64 KiB, indexed by address bits 20:16.
//  4. A leaf with bit 9 is a null page: it reads as zero and has no backing memory (its address bits are not used).
//  5. Addresses are bits 51:12 of an entry; a leaf's address is masked to its page size.
//  6. Every table the walk touches must lie inside a live DmaArena allocation (a walk into freed memory is reported).
#pragma once
#include <stdint.h>
#include "DmaArena.hpp"

namespace drivertest {

struct Xe2Walk {
  enum Kind { Fault, Null, Page, BadTable } kind = Fault;
  uint64_t physical = 0;
  uint64_t page_bytes = 0;
  uint64_t entry = 0;
  int level = -1;
  bool compact = false;
};

inline uint64_t xe2_read_entry(uint64_t table, uint32_t index) {
  return *reinterpret_cast<const uint64_t*>(table + uint64_t{index} * 8);
}

inline Xe2Walk xe2_walk(const DmaArena& arena, uint64_t root, uint64_t va) {
  Xe2Walk w;
  constexpr uint64_t kAddress = 0x000FFFFFFFFFF000ull;
  uint64_t table = root;
  bool compact = false;
  for (int level = 4; level >= 0; --level) {
    const uint32_t shift = compact ? 16 : 12 + 9 * level;
    const uint32_t index = static_cast<uint32_t>((va >> shift) & (compact ? 31 : 511));
    if (!arena.device_range_ok(table + uint64_t{index} * 8, 8)) {
      w.kind = Xe2Walk::BadTable;
      return w;
    }
    const uint64_t entry = xe2_read_entry(table, index);
    w.entry = entry;
    w.level = level;
    w.compact = compact;
    if ((entry & 1) == 0) {
      w.kind = Xe2Walk::Fault;
      return w;
    }
    const bool leaf = level == 0 || ((level == 1 || level == 2) && (entry & (1u << 7)) != 0);
    if (leaf) {
      const uint64_t page = compact ? 1ull << 16 : 1ull << shift;
      w.page_bytes = page;
      if (entry & (1u << 9)) {
        w.kind = Xe2Walk::Null;
        return w;
      }
      w.kind = Xe2Walk::Page;
      w.physical = (entry & kAddress & ~(page - 1)) + (va & (page - 1));
      return w;
    }
    compact = level == 1 && (entry & (1u << 6)) != 0;
    table = entry & kAddress;
  }
  return w;
}

}  // namespace drivertest
