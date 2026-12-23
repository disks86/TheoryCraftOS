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

// A model of what the A6xx CP sees in a command stream, for the command-stream tests: the stream decoded through the PM4 header decoder into
// register writes (one item per register, type 4) and packets (type 7), and a register file holding the last value written to each register.
// A header that does not decode (parity, reserved bits, a packet running past the end) fails the parse.
#pragma once
#include <stdint.h>
#include <map>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsPm4.hpp"
#include "ObjectContainer/List.hpp"

namespace fakeadreno6 {

struct Item {
  bool is_reg = false;
  uint32_t reg = 0, value = 0;       // register writes
  uint8_t opcode = 0;                // packets
  std::vector<uint32_t> payload;
};

struct Stream {
  bool ok = true;
  std::vector<Item> items;
  std::map<uint32_t, uint32_t> regs;   // last value per register

  // The index of the first item at or after `from` that writes `reg` (or is packet `opcode`), or -1.
  int find_reg(uint32_t reg, size_t from = 0) const {
    for (size_t i = from; i < items.size(); ++i) {
      if (items[i].is_reg && items[i].reg == reg) return static_cast<int>(i);
    }
    return -1;
  }
  int find_packet(uint8_t opcode, size_t from = 0) const {
    for (size_t i = from; i < items.size(); ++i) {
      if (!items[i].is_reg && items[i].opcode == opcode) return static_cast<int>(i);
    }
    return -1;
  }
  size_t count_packets(uint8_t opcode) const {
    size_t n = 0;
    for (const Item& it : items) n += !it.is_reg && it.opcode == opcode;
    return n;
  }
  // The CP_EVENT_WRITE event codes in order.
  std::vector<uint32_t> events() const {
    std::vector<uint32_t> e;
    for (const Item& it : items) {
      if (!it.is_reg && it.opcode == hardware::adreno_cs::op::kCpEventWrite && !it.payload.empty()) e.push_back(it.payload[0] & 0xff);
    }
    return e;
  }
  uint32_t reg(uint32_t r) const {
    auto it = regs.find(r);
    return it == regs.end() ? 0xdeadbeefu : it->second;
  }
  bool has_reg(uint32_t r) const { return regs.count(r) != 0; }
};

inline Stream parse(const List<uint32_t>& list) {
  using namespace hardware::adreno_cs;
  Stream s;
  const ArrayView<const uint32_t> w = list.view();
  for (uint64_t i = 0; i < w.size();) {
    const PacketHeader h = decode_header(Generation::A6xx, w[i]);
    if (!h.ok() || h.count > w.size() - i - 1) {
      s.ok = false;
      return s;
    }
    if (h.type == PacketType::Type4) {
      for (uint32_t k = 0; k < h.count; ++k) {
        Item it;
        it.is_reg = true;
        it.reg = h.reg + k;
        it.value = w[i + 1 + k];
        s.regs[it.reg] = it.value;
        s.items.push_back(it);
      }
    } else if (h.type == PacketType::Type7) {
      Item it;
      it.opcode = h.opcode;
      it.payload.assign(w.data() + i + 1, w.data() + i + 1 + h.count);
      s.items.push_back(it);
    } else {
      s.ok = false;
      return s;
    }
    i += 1 + h.count;
  }
  return s;
}

}  // namespace fakeadreno6
