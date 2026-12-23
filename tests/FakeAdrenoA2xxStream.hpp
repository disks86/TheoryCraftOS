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

// A reading of an A2xx PM4 stream for the renderer tests (docs/Hardware/Qualcomm/AdrenoA2xx.Commands.md): type-0 writes and CP_SET_CONSTANT
// type 4 become one register item per register, every other type-3 packet one packet item with its payload. A malformed stream (a packet running
// past the end, a type-1 packet) is reported through `ok`.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "ObjectContainer/List.hpp"

namespace a2xxtest {

struct Item {
  bool is_reg = false;
  uint32_t reg = 0, value = 0;   // register writes
  uint32_t opcode = 0;           // packets
  std::vector<uint32_t> payload;
};

struct Stream {
  std::vector<Item> items;
  bool ok = true;
};

inline Stream parse_words(const uint32_t* w, uint64_t n) {
  Stream s;
  for (uint64_t i = 0; i < n;) {
    const uint32_t h = w[i];
    const uint32_t type = h >> 30;
    if (type == 2) {
      ++i;
      continue;
    }
    const uint32_t count = (h >> 16 & 0x3FFF) + 1;
    if (type == 1 || i + 1 + count > n) {
      s.ok = false;
      return s;
    }
    if (type == 0) {
      for (uint32_t k = 0; k < count; ++k) s.items.push_back({true, (h & 0x7FFF) + k, w[i + 1 + k], 0, {}});
    } else {
      const uint32_t opcode = h >> 8 & 0xFF;
      std::vector<uint32_t> payload(w + i + 1, w + i + 1 + count);
      if (opcode == 0x2d && (payload[0] >> 16) == 4) {
        for (uint32_t k = 1; k < count; ++k) s.items.push_back({true, 0x2000 + (payload[0] & 0x7FF) + k - 1, payload[k], 0, {}});
      } else {
        s.items.push_back({false, 0, 0, opcode, payload});
      }
    }
    i += 1 + count;
  }
  return s;
}

inline std::vector<Item> parse(const List<uint32_t>& list) {
  const Stream s = parse_words(list.view().data(), list.view().size());
  if (!s.ok) printf("  malformed stream\n");
  return s.items;
}

struct Want {
  uint32_t reg_or_opcode;
  uint32_t value;
  bool is_reg;
};
inline Want R(uint32_t reg, uint32_t value) { return {reg, value, true}; }
inline Want P(uint32_t opcode) { return {opcode, 0, false}; }

// The items from `from` match `want` in order.
inline bool matches(const std::vector<Item>& items, size_t from, const std::vector<Want>& want) {
  if (from + want.size() > items.size()) {
    printf("  %zu items from %zu wanted, %zu there\n", want.size(), from, items.size());
    return false;
  }
  for (size_t i = 0; i < want.size(); ++i) {
    const Item& it = items[from + i];
    const Want& w = want[i];
    if (it.is_reg != w.is_reg) {
      printf("  item %zu: kind differs (%s 0x%x)\n", from + i, it.is_reg ? "reg" : "packet", it.is_reg ? it.reg : it.opcode);
      return false;
    }
    if (w.is_reg && (it.reg != w.reg_or_opcode || it.value != w.value)) {
      printf("  item %zu: reg 0x%x = 0x%x, expected 0x%x = 0x%x\n", from + i, it.reg, it.value, w.reg_or_opcode, w.value);
      return false;
    }
    if (!w.is_reg && it.opcode != w.reg_or_opcode) {
      printf("  item %zu: opcode 0x%x, expected 0x%x\n", from + i, it.opcode, w.reg_or_opcode);
      return false;
    }
  }
  return true;
}

// The first item from `from` that writes `reg`, or items.size().
inline size_t find_reg(const std::vector<Item>& items, uint32_t reg, size_t from = 0) {
  for (size_t i = from; i < items.size(); ++i) {
    if (items[i].is_reg && items[i].reg == reg) return i;
  }
  return items.size();
}
inline size_t count_packets(const std::vector<Item>& items, uint32_t opcode) {
  size_t n = 0;
  for (const Item& it : items) n += !it.is_reg && it.opcode == opcode;
  return n;
}

inline uint32_t bits_of(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

}  // namespace a2xxtest
