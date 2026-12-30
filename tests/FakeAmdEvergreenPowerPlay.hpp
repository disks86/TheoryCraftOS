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

// A made-up PPLib PowerPlay table builder (docs/Hardware/AMD/AtomBios.PowerPlay companion) and the standard table of the Evergreen
// power-management tests (AmdEvergreenPmTest, AmdEvergreenDeviceTest).
#pragma once
#include <stdint.h>
#include <vector>

namespace drivertest::evergreen_powerplay {

// A PPLib table (AtomBios.PowerPlay companion): ATOM_PPLIB_POWERPLAYTABLE (37 bytes), states of 4 bytes (non-clock index and three clock
// indices), 16-byte clock infos, 24-byte non-clock infos. Offsets are from the table start (header included).

struct Body {
  std::vector<uint8_t> bytes;   // the table without its 4-byte common header
  void u8(uint32_t at, uint32_t v) {
    if (bytes.size() < at - 3) bytes.resize(at - 3, 0);
    bytes[at - 4] = static_cast<uint8_t>(v);
  }
  void u16(uint32_t at, uint32_t v) { u8(at, v & 0xFF); u8(at + 1, (v >> 8) & 0xFF); }
  void u32(uint32_t at, uint32_t v) { u16(at, v & 0xFFFF); u16(at + 2, v >> 16); }
};

struct Clock {
  uint32_t sclk, mclk;
  uint16_t vddc, vddci;
};
struct NonClock {
  uint16_t classification;
  uint32_t caps;
  uint32_t vclk = 0, dclk = 0;   // ulVCLK / ulDCLK (10 kHz)
};
struct State {
  uint8_t non_clock;
  uint8_t clocks[3];
};

constexpr uint32_t kStateArray = 0x30, kStateBytes = 4, kClockBytes = 16, kNonClockBytes = 24;

std::vector<uint8_t> pplib(const std::vector<State>& states, const std::vector<Clock>& clocks, const std::vector<NonClock>& non_clocks,
                           bool sumo = false) {
  Body b;
  const uint32_t clock_array = kStateArray + kStateBytes * static_cast<uint32_t>(states.size());
  const uint32_t non_clock_array = clock_array + kClockBytes * static_cast<uint32_t>(clocks.size());
  b.u8(0x04, 1);
  b.u8(0x05, static_cast<uint32_t>(states.size()));
  b.u8(0x06, kStateBytes);
  b.u8(0x07, kClockBytes);
  b.u8(0x08, kNonClockBytes);
  b.u16(0x09, kStateArray);
  b.u16(0x0B, clock_array);
  b.u16(0x0D, non_clock_array);
  b.u16(0x13, 0x25);   // usTableSize: the version 1 header
  for (uint32_t i = 0; i < states.size(); ++i) {
    const uint32_t at = kStateArray + kStateBytes * i;
    b.u8(at, states[i].non_clock);
    for (uint32_t l = 0; l < 3; ++l) b.u8(at + 1 + l, states[i].clocks[l]);
  }
  for (uint32_t i = 0; i < clocks.size(); ++i) {
    const uint32_t at = clock_array + kClockBytes * i;
    b.u16(at, clocks[i].sclk & 0xFFFF);
    b.u8(at + 2, clocks[i].sclk >> 16);
    if (sumo) {
      b.u8(at + 3, 2);      // vddcIndex
      b.u16(at + 4, 25);    // tdpLimit
    } else {
      b.u16(at + 3, clocks[i].mclk & 0xFFFF);
      b.u8(at + 5, clocks[i].mclk >> 16);
      b.u16(at + 6, clocks[i].vddc);
      b.u16(at + 8, clocks[i].vddci);
    }
    b.u32(at + 12, 0);
  }
  for (uint32_t i = 0; i < non_clocks.size(); ++i) {
    const uint32_t at = non_clock_array + kNonClockBytes * i;
    b.u16(at, non_clocks[i].classification);
    b.u32(at + 4, non_clocks[i].caps);
    b.u32(at + 0x0B, non_clocks[i].vclk);
    b.u32(at + 0x0F, non_clocks[i].dclk);
  }
  b.u8(non_clock_array + kNonClockBytes * static_cast<uint32_t>(non_clocks.size()) - 1, 0);
  return b.bytes;
}

// The standard table of these tests: five states, one without a usable mode.
const std::vector<Clock> kClocks = {
    {15700, 30000, 950, 1000},    // 0
    {50000, 90000, 1050, 1100},   // 1
    {72500, 100000, 0xFF01, 1150},   // 2: a leakage id
    {0, 90000, 900, 900},         // 3: no engine clock
    {40000, 0, 900, 900},         // 4: no memory clock (unusable on a discrete chip)
};
const std::vector<NonClock> kNonClocks = {
    {0x0008, 0},        // 0: boot
    {0x0001, 0x1},      // 1: battery, single display only
    {0x0005, 0},        // 2: performance
    {0x0003, 0},        // 3: balanced
    {0x0100, 0},        // 4: UI none with 3D performance
};
const std::vector<State> kStates = {
    {0, {0, 1, 2}}, {1, {0, 0, 1}}, {2, {0, 4, 2}}, {3, {3, 3, 3}}, {4, {1, 2, 2}},
};

}  // namespace drivertest::evergreen_powerplay
