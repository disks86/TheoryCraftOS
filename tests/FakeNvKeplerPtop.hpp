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

// A PTOP device table (docs/Hardware/Nvidia/NVE0Kepler.md 5.3) encoded word by word from the document's field layout, independently of
// the MemoryAndFifo decoder: each record is a DATA word, an ENUM word and an ENGINE_TYPE word, bit 31 chaining the first two to the next.
//
// Assumptions of this model: a record carries all three word types in that order; a field given as -1 is left out (its "valid" bit
// clear). The board of kepler_board() uses the MMU fault IDs of 14.3's gk104 table; the PMC interrupt and enable bits of the copy and
// video engines are picked so that none collides with table 5.1a (no source gives the real values for every board).
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeNvKeplerCheck.hpp"

namespace nvktest {

struct PtopRecord {
  uint32_t type;
  uint32_t instance;
  int32_t fault;       // MMU fault id, DATA bits 9:3 (bit 2 valid)
  int32_t engine;      // ENUM bits 29:26 (bit 5 valid)
  int32_t runlist;     // ENUM bits 24:21 (bit 4 valid)
  int32_t interrupt;   // ENUM bits 19:15 (bit 3 valid)
  int32_t reset;       // ENUM bits 13:9 (bit 2 valid)
  uint32_t base;       // DATA bits 23:12
};

inline std::vector<uint32_t> ptop_words(const std::vector<PtopRecord>& records) {
  std::vector<uint32_t> words;
  for (const PtopRecord& r : records) {
    uint32_t data = 1u | (r.instance & 0xf) << 26 | (r.base & 0x00fff000u);
    if (r.fault >= 0) data |= 1u << 2 | (static_cast<uint32_t>(r.fault) & 0x7f) << 3;
    uint32_t enumw = 2u;
    if (r.engine >= 0) enumw |= 1u << 5 | (static_cast<uint32_t>(r.engine) & 0xf) << 26;
    if (r.runlist >= 0) enumw |= 1u << 4 | (static_cast<uint32_t>(r.runlist) & 0xf) << 21;
    if (r.interrupt >= 0) enumw |= 1u << 3 | (static_cast<uint32_t>(r.interrupt) & 0x1f) << 15;
    if (r.reset >= 0) enumw |= 1u << 2 | (static_cast<uint32_t>(r.reset) & 0x1f) << 9;
    const uint32_t typew = 3u | (r.type & 0x1fffffffu) << 2;
    words.push_back(data | 0x80000000u);
    words.push_back(enumw | 0x80000000u);
    words.push_back(typew);
  }
  return words;
}

// Writes the table into 0x022700 (64 words; the rest reads 0, "not valid").
inline void write_ptop(drivertest::RegisterModel& bar0, const std::vector<PtopRecord>& records) {
  const std::vector<uint32_t> words = ptop_words(records);
  for (uint32_t i = 0; i < 64; ++i) bar0.poke(0x022700 + 4 * i, i < words.size() ? words[i] : 0);
}

// GR, CE0-CE2, MSVLD, MSPDEC, MSPPP, MSENC.
inline std::vector<PtopRecord> kepler_board() {
  return {
      {0x00, 0, 0x00, 0, 0, 12, 12, 0x400000},
      {0x01, 0, 0x15, 1, 1, 5, 6, 0x104000},
      {0x02, 0, 0x16, 2, 1, 6, 7, 0x105000},
      {0x03, 0, 0x1b, 3, 2, 7, 21, 0x106000},
      {0x0a, 0, 0x10, 4, 3, 15, 15, 0x084000},
      {0x08, 0, 0x14, 5, 4, 17, 17, 0x085000},
      {0x09, 0, 0x11, 6, 5, 1, 1, 0x086000},
      {0x0b, 0, 0x19, 7, 6, 16, 18, 0x1c2000},
  };
}

}  // namespace nvktest
