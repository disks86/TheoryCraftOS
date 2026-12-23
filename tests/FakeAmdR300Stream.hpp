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

// A reader of R300-R500 command streams for the state tests, written from docs/Hardware/AMD/R300.md 10.1 (not from the driver): type-0
// packets become register writes in order (consecutive registers, or one register with the one-register bit), type-3 packets keep
// their opcode and parameters, type-2 fillers are skipped. A malformed stream (a packet past the end, an unknown type) is reported.
#pragma once
#include <stdint.h>
#include <map>
#include <vector>

namespace drivertest {

struct R300StreamItem {
  bool is_register = false;
  uint32_t reg = 0, value = 0;          // register write
  uint32_t opcode = 0;                  // type-3 packet
  std::vector<uint32_t> params;
  uint32_t word = 0;                    // index of the packet header
};

struct R300Stream {
  std::vector<R300StreamItem> items;
  bool ok = true;

  static R300Stream parse(const std::vector<uint32_t>& words) {
    R300Stream s;
    size_t i = 0;
    while (i < words.size()) {
      const uint32_t header = words[i];
      const uint32_t type = header >> 30;
      const uint32_t count = ((header >> 16) & 0x3FFF) + 1;
      if (type == 2) { ++i; continue; }
      if (type == 1 || i + count >= words.size()) { s.ok = false; return s; }   // type 1 is not used; the packet must fit
      if (type == 0) {
        const uint32_t reg = (header & 0x1FFF) << 2;
        const bool one = (header & (1u << 15)) != 0;
        for (uint32_t k = 0; k < count; ++k) {
          R300StreamItem item;
          item.is_register = true, item.reg = one ? reg : reg + 4 * k, item.value = words[i + 1 + k], item.word = static_cast<uint32_t>(i);
          s.items.push_back(item);
        }
      } else {
        R300StreamItem item;
        item.opcode = (header >> 8) & 0xFF, item.word = static_cast<uint32_t>(i);
        for (uint32_t k = 0; k < count; ++k) item.params.push_back(words[i + 1 + k]);
        s.items.push_back(item);
      }
      i += 1 + count;
    }
    return s;
  }
  // The last value written to `reg`, or `none`.
  uint32_t last(uint32_t reg, uint32_t none = 0xDEADBEEF) const {
    uint32_t value = none;
    for (const R300StreamItem& item : items) if (item.is_register && item.reg == reg) value = item.value;
    return value;
  }
  bool wrote(uint32_t reg) const { return last(reg, 0xDEADBEEF) != 0xDEADBEEF || count_writes(reg) != 0; }
  size_t count_writes(uint32_t reg) const {
    size_t n = 0;
    for (const R300StreamItem& item : items) n += item.is_register && item.reg == reg;
    return n;
  }
  size_t count_packets(uint32_t opcode) const {
    size_t n = 0;
    for (const R300StreamItem& item : items) n += !item.is_register && item.opcode == opcode;
    return n;
  }
};

}  // namespace drivertest
