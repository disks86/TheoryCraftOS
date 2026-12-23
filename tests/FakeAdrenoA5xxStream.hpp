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

// A decoder of A5xx command streams for host tests of the rendering emitters (docs/Hardware/Qualcomm/AdrenoA5xx.md 10 "Packets"): written from the
// type-4 and type-7 header layouts of the document, independently of adreno_cs's encoder, so a framing error in either shows up.
//
//   PKT4: bits 31:28 = 4, bit 27 odd parity of the register, 25:8 the first register, bit 7 odd parity of the count, 6:0 the count.
//   PKT7: bits 31:28 = 7, bit 23 odd parity of the opcode, 22:16 the opcode, bit 15 odd parity of the count, 13:0 the count.
//
// Every register written by a type-4 packet becomes one Entry (consecutive registers), every type-7 packet one Entry with its payload, in stream
// order. last() gives a register's final value; the index helpers check ordering.
#pragma once
#include <stdint.h>
#include <map>
#include <optional>
#include <vector>
#include "Utility/ArrayView.hpp"

namespace drivertest {

class FakeAdrenoA5xxStream {
 public:
  struct Entry {
    bool is_register = false;
    uint32_t reg = 0, value = 0;           // a register write
    uint8_t opcode = 0;                    // a type-7 packet
    std::vector<uint32_t> payload;
    size_t dword = 0;                      // offset of the header in the stream
  };

  // False (with error()) at the first malformed header or truncated packet.
  bool decode(ArrayView<const uint32_t> words) {
    entries_.clear();
    error_ = nullptr;
    size_t i = 0;
    while (i < words.size()) {
      const uint32_t header = words[i];
      const uint32_t type = header >> 28;
      if (type == 4) {
        const uint32_t reg = (header >> 8) & 0x3FFFF, count = header & 0x7F;
        if (((header >> 27) & 1) != odd_parity(reg) || ((header >> 7) & 1) != odd_parity(count) || ((header >> 26) & 1) != 0) return fail("pkt4 parity", i);
        if (count == 0 || i + 1 + count > words.size()) return fail("pkt4 length", i);
        for (uint32_t k = 0; k < count; ++k) {
          Entry e;
          e.is_register = true;
          e.reg = reg + k;
          e.value = words[i + 1 + k];
          e.dword = i;
          entries_.push_back(e);
        }
        i += 1 + count;
      } else if (type == 7) {
        const uint32_t opcode = (header >> 16) & 0x7F, count = header & 0x3FFF;
        if (((header >> 23) & 1) != odd_parity(opcode) || ((header >> 15) & 1) != odd_parity(count) || ((header >> 24) & 0xF) != 0 || ((header >> 14) & 1) != 0)
          return fail("pkt7 parity", i);
        if (i + 1 + count > words.size()) return fail("pkt7 length", i);
        Entry e;
        e.opcode = static_cast<uint8_t>(opcode);
        for (uint32_t k = 0; k < count; ++k) e.payload.push_back(words[i + 1 + k]);
        e.dword = i;
        entries_.push_back(e);
        i += 1 + count;
      } else {
        return fail("not a type-4 or type-7 header", i);
      }
    }
    return true;
  }

  const std::vector<Entry>& entries() const { return entries_; }
  const char* error() const { return error_; }

  // The last value written to `reg`, or nothing.
  std::optional<uint32_t> last(uint32_t reg) const {
    for (size_t k = entries_.size(); k-- > 0;) {
      if (entries_[k].is_register && entries_[k].reg == reg) return entries_[k].value;
    }
    return std::nullopt;
  }
  uint32_t value(uint32_t reg) const { return last(reg).value_or(0xDEADBEEF); }
  size_t writes(uint32_t reg) const {
    size_t n = 0;
    for (const Entry& e : entries_) n += e.is_register && e.reg == reg;
    return n;
  }
  // Index (into entries()) of the n-th write of `reg` / the n-th packet with `opcode`, or SIZE_MAX.
  size_t write_index(uint32_t reg, size_t n = 0) const {
    for (size_t k = 0; k < entries_.size(); ++k) {
      if (entries_[k].is_register && entries_[k].reg == reg && n-- == 0) return k;
    }
    return SIZE_MAX;
  }
  size_t packet_index(uint8_t opcode, size_t n = 0) const {
    for (size_t k = 0; k < entries_.size(); ++k) {
      if (!entries_[k].is_register && entries_[k].opcode == opcode && n-- == 0) return k;
    }
    return SIZE_MAX;
  }
  std::vector<const Entry*> packets(uint8_t opcode) const {
    std::vector<const Entry*> out;
    for (const Entry& e : entries_) {
      if (!e.is_register && e.opcode == opcode) out.push_back(&e);
    }
    return out;
  }
  // CP_EVENT_WRITE packets whose event (dword 0 bits 7:0) is `event`.
  std::vector<const Entry*> events(uint8_t event_write_opcode, uint8_t event) const {
    std::vector<const Entry*> out;
    for (const Entry& e : entries_) {
      if (!e.is_register && e.opcode == event_write_opcode && !e.payload.empty() && (e.payload[0] & 0xFF) == event) out.push_back(&e);
    }
    return out;
  }
  // The value `reg` holds just before entry `index` (the last write before it).
  std::optional<uint32_t> value_before(uint32_t reg, size_t index) const {
    std::optional<uint32_t> v;
    for (size_t k = 0; k < index && k < entries_.size(); ++k) {
      if (entries_[k].is_register && entries_[k].reg == reg) v = entries_[k].value;
    }
    return v;
  }

 private:
  static uint32_t odd_parity(uint32_t value) {
    uint32_t ones = 0;
    for (uint32_t v = value; v != 0; v &= v - 1) ++ones;
    return (ones & 1) ^ 1;
  }
  bool fail(const char* what, size_t) {
    error_ = what;
    return false;
  }

  std::vector<Entry> entries_;
  const char* error_ = nullptr;
};

}  // namespace drivertest
