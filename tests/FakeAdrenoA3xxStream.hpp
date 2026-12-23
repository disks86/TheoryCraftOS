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

// Host tests only: decodes an A3xx PM4 stream (docs/Hardware/Qualcomm/AdrenoCommandStream.md 10.2: type 0, type 2, type 3) into the sequence of
// steps a CP would take: each register a type-0 packet writes (in order, with its value), each type-3 packet with its payload, each type-2 filler.
// `registers` holds the last value of every register written, as the context registers would after the stream. A malformed stream (a packet
// running past the end, type 1, a type-3 header with bit 15 set) sets `error`.
#pragma once
#include <stdint.h>
#include <map>
#include <string>
#include <vector>

namespace drivertest {

struct A3xxStep {
  enum class Kind { Write, Packet, Filler } kind;
  uint32_t reg = 0, value = 0;      // Write
  uint8_t opcode = 0;               // Packet
  std::vector<uint32_t> payload;    // Packet
};

class A3xxStream {
 public:
  std::vector<A3xxStep> steps;
  std::map<uint32_t, uint32_t> registers;
  std::string error;

  template <class Words>
  explicit A3xxStream(const Words& words) {
    std::vector<uint32_t> w(words.begin(), words.end());
    size_t at = 0;
    while (at < w.size() && error.empty()) {
      const uint32_t header = w[at++];
      const uint32_t type = header >> 30;
      if (type == 0) {
        const uint32_t count = ((header >> 16) & 0x3fff) + 1;
        const uint32_t reg = header & 0x7fff;
        const bool same = (header >> 15) & 1;
        if (at + count > w.size()) {
          error = "type 0 past the end";
          break;
        }
        for (uint32_t i = 0; i < count; ++i) {
          const uint32_t r = same ? reg : reg + i;
          steps.push_back({A3xxStep::Kind::Write, r, w[at + i], 0, {}});
          registers[r] = w[at + i];
        }
        at += count;
      } else if (type == 2) {
        steps.push_back({A3xxStep::Kind::Filler, 0, 0, 0, {}});
      } else if (type == 3) {
        if (header & 0x8000) {
          error = "type 3 with bit 15";
          break;
        }
        const uint32_t count = ((header >> 16) & 0x3fff) + 1;
        if (at + count > w.size()) {
          error = "type 3 past the end";
          break;
        }
        A3xxStep step{A3xxStep::Kind::Packet, 0, 0, static_cast<uint8_t>((header >> 8) & 0x7f), {}};
        step.payload.assign(w.begin() + at, w.begin() + at + count);
        steps.push_back(step);
        at += count;
      } else {
        error = "type 1";
      }
    }
  }

  bool has(uint32_t reg) const { return registers.count(reg) != 0; }
  uint32_t reg(uint32_t r) const { return registers.count(r) ? registers.at(r) : 0xdeadbeef; }
  // The packets with this opcode, in order.
  std::vector<std::vector<uint32_t>> packets(uint8_t opcode) const {
    std::vector<std::vector<uint32_t>> out;
    for (const A3xxStep& s : steps)
      if (s.kind == A3xxStep::Kind::Packet && s.opcode == opcode) out.push_back(s.payload);
    return out;
  }
  // Index of the first step that writes `reg` (or the first packet with `opcode`), from `from`; -1 when none.
  int write_index(uint32_t r, int from = 0) const {
    for (size_t i = from; i < steps.size(); ++i)
      if (steps[i].kind == A3xxStep::Kind::Write && steps[i].reg == r) return static_cast<int>(i);
    return -1;
  }
  int packet_index(uint8_t opcode, int from = 0) const {
    for (size_t i = from; i < steps.size(); ++i)
      if (steps[i].kind == A3xxStep::Kind::Packet && steps[i].opcode == opcode) return static_cast<int>(i);
    return -1;
  }
  uint32_t write_count(uint32_t r) const {
    uint32_t n = 0;
    for (const A3xxStep& s : steps) n += s.kind == A3xxStep::Kind::Write && s.reg == r;
    return n;
  }
};

}  // namespace drivertest
