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

// A small PM4 stream reader for the Navi2x host tests: splits a stream into type-3 packets and replays SET_*_REG packets into a
// register map keyed by the byte offset the register companion uses, so a test can check what a stream leaves in each register.
#pragma once
#include <stdint.h>
#include <map>
#include <vector>

namespace navi2xtest {

struct Packet {
  uint8_t opcode = 0;
  bool compute = false;
  bool predicate = false;
  std::vector<uint32_t> body;
};

// False for a non-type-3 header or a packet that runs past the end.
inline bool split_packets(const uint32_t* words, uint32_t count, std::vector<Packet>* out) {
  uint32_t i = 0;
  while (i < count) {
    const uint32_t h = words[i];
    if ((h >> 30) != 3) return false;
    const uint32_t n = ((h >> 16) & 0x3FFF) + 1;
    if (n > count - i - 1) return false;
    Packet p;
    p.opcode = static_cast<uint8_t>(h >> 8);
    p.compute = (h >> 1 & 1) != 0;
    p.predicate = (h & 1) != 0;
    p.body.assign(words + i + 1, words + i + 1 + n);
    out->push_back(p);
    i += 1 + n;
  }
  return true;
}

// The dword base of each SET_*_REG space.
inline bool set_reg_base(uint8_t opcode, uint32_t* base) {
  switch (opcode) {
    case 0x68: *base = 0x2000; return true;   // SET_CONFIG_REG
    case 0x69: *base = 0xA000; return true;   // SET_CONTEXT_REG
    case 0x76: *base = 0x2C00; return true;   // SET_SH_REG
    case 0x79: *base = 0xC000; return true;   // SET_UCONFIG_REG
    default: return false;
  }
}

// Replays every SET_*_REG packet; returns the number of registers written (each write counted).
inline uint32_t replay_registers(const std::vector<Packet>& packets, std::map<uint32_t, uint32_t>* regs) {
  uint32_t writes = 0;
  for (const Packet& p : packets) {
    uint32_t base = 0;
    if (!set_reg_base(p.opcode, &base) || p.body.empty()) continue;
    const uint32_t first = base + p.body[0];
    for (size_t k = 1; k < p.body.size(); ++k) {
      (*regs)[(first + static_cast<uint32_t>(k - 1)) * 4] = p.body[k];
      ++writes;
    }
  }
  return writes;
}

}  // namespace navi2xtest
