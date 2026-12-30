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
#include <utility>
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
  uint16_t classification2 = 0;  // usClassification2 (written by pplib_v4 only)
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

// A PPLib table with the version 4 header (66 bytes, the arrays after it at 0x50) for the BTC tests: usClassification2 in the non-clock
// infos, the extended header (maximum clocks), the three clock / voltage dependency tables and the DC limit table after the arrays.
struct V4Extras {
  uint32_t max_sclk = 0, max_mclk = 0;   // 0: no extended header
  std::vector<std::pair<uint32_t, uint16_t>> vddc_on_sclk, vddci_on_mclk, vddc_on_mclk;
  bool max_on_dc = false;
  Clock dc{0, 0, 0, 0};
  // The version 5 header (88 bytes, the arrays after it at 0x60) for the Cayman tests: TDP and near-TDP limits, the SQ ramping threshold,
  // the leakage current, the overdrive TDP limit and the CAC leakage table (VDDC, leakage) after the other tables.
  bool v5 = false;
  uint32_t tdp = 0, near_tdp = 0, sq_ramping = 0, cac_leakage = 0;
  uint16_t tdp_od = 0;
  std::vector<std::pair<uint16_t, uint32_t>> leakage;
  // The Sumo clock-info layout (the IGPs): each Clock's sclk with its vddc as the 2-bit voltage index (tdpLimit 25).
  bool sumo = false;
  // An extended-header VCE table (written with the extended header, usSize 12): its clock array (EVCLK, ECCLK), its clock/voltage
  // limits (voltage, clock index) and its states (VCE clock index, ucClockInfoIndex).
  std::vector<std::pair<uint32_t, uint32_t>> vce_clocks;
  std::vector<std::pair<uint16_t, uint8_t>> vce_limits;
  std::vector<std::pair<uint8_t, uint8_t>> vce_states;
  bool vce = false;
};

inline std::vector<uint8_t> pplib_v4(const std::vector<State>& states, const std::vector<Clock>& clocks,
                                     const std::vector<NonClock>& non_clocks, const V4Extras& x) {
  const uint32_t kArrays = x.v5 ? 0x60 : 0x50;
  Body b;
  const uint32_t clock_array = kArrays + kStateBytes * static_cast<uint32_t>(states.size());
  const uint32_t non_clock_array = clock_array + kClockBytes * static_cast<uint32_t>(clocks.size());
  uint32_t at = non_clock_array + kNonClockBytes * static_cast<uint32_t>(non_clocks.size());
  b.u8(0x04, 1);
  b.u8(0x05, static_cast<uint32_t>(states.size()));
  b.u8(0x06, kStateBytes);
  b.u8(0x07, kClockBytes);
  b.u8(0x08, kNonClockBytes);
  b.u16(0x09, kArrays);
  b.u16(0x0B, clock_array);
  b.u16(0x0D, non_clock_array);
  b.u16(0x13, x.v5 ? 88 : 66);   // usTableSize: the version 4 or 5 header
  if (x.v5) {
    b.u32(0x42, x.tdp);
    b.u32(0x46, x.near_tdp);
    b.u32(0x4A, x.sq_ramping);
    b.u32(0x50, x.cac_leakage);
    b.u16(0x54, x.tdp_od);
    b.u16(0x56, 0);
  }
  for (uint32_t i = 0; i < states.size(); ++i) {
    const uint32_t s = kArrays + kStateBytes * i;
    b.u8(s, states[i].non_clock);
    for (uint32_t l = 0; l < 3; ++l) b.u8(s + 1 + l, states[i].clocks[l]);
  }
  for (uint32_t i = 0; i < clocks.size(); ++i) {
    const uint32_t c = clock_array + kClockBytes * i;
    b.u16(c, clocks[i].sclk & 0xFFFF);
    b.u8(c + 2, clocks[i].sclk >> 16);
    if (x.sumo) {
      b.u8(c + 3, clocks[i].vddc);
      b.u16(c + 4, 25);
    } else {
      b.u16(c + 3, clocks[i].mclk & 0xFFFF);
      b.u8(c + 5, clocks[i].mclk >> 16);
      b.u16(c + 6, clocks[i].vddc);
      b.u16(c + 8, clocks[i].vddci);
    }
    b.u32(c + 12, 0);
  }
  for (uint32_t i = 0; i < non_clocks.size(); ++i) {
    const uint32_t n = non_clock_array + kNonClockBytes * i;
    b.u16(n, non_clocks[i].classification);
    b.u32(n + 4, non_clocks[i].caps);
    b.u16(n + 9, non_clocks[i].classification2);
    b.u32(n + 0x0B, non_clocks[i].vclk);
    b.u32(n + 0x0F, non_clocks[i].dclk);
  }
  b.u8(at - 1, 0);
  if (x.max_sclk != 0 || x.vce) {
    const uint32_t header = at;
    b.u16(0x2C, header);
    b.u16(header, x.vce ? 12 : 10);   // usSize: the two clocks (and the VCE table offset)
    b.u32(header + 2, x.max_sclk);
    b.u32(header + 6, x.max_mclk);
    at += x.vce ? 12 : 10;
    if (x.vce) {
      b.u16(header + 10, at);
      b.u8(at++, 1);   // revid
      b.u8(at++, static_cast<uint32_t>(x.vce_clocks.size()));
      for (const auto& c : x.vce_clocks) {
        b.u16(at, c.first & 0xFFFF);
        b.u8(at + 2, c.first >> 16);
        b.u16(at + 3, c.second & 0xFFFF);
        b.u8(at + 5, c.second >> 16);
        at += 6;
      }
      b.u8(at++, static_cast<uint32_t>(x.vce_limits.size()));
      for (const auto& l : x.vce_limits) {
        b.u16(at, l.first);
        b.u8(at + 2, l.second);
        at += 3;
      }
      b.u8(at++, static_cast<uint32_t>(x.vce_states.size()));
      for (const auto& st : x.vce_states) {
        b.u8(at, st.first);
        b.u8(at + 1, st.second);
        at += 2;
      }
    }
  }
  auto dependency = [&](uint32_t field, const std::vector<std::pair<uint32_t, uint16_t>>& entries) {
    if (entries.empty()) return;
    b.u16(field, at);
    b.u8(at, static_cast<uint32_t>(entries.size()));
    for (uint32_t i = 0; i < entries.size(); ++i) {
      const uint32_t r = at + 1 + 5 * i;
      b.u16(r, entries[i].first & 0xFFFF);
      b.u8(r + 2, entries[i].first >> 16);
      b.u16(r + 3, entries[i].second);
    }
    at += 1 + 5 * static_cast<uint32_t>(entries.size());
  };
  dependency(0x36, x.vddc_on_sclk);
  dependency(0x38, x.vddci_on_mclk);
  dependency(0x3A, x.vddc_on_mclk);
  if (x.max_on_dc) {
    b.u16(0x3C, at);
    b.u8(at, 1);
    b.u16(at + 1, x.dc.sclk & 0xFFFF);
    b.u8(at + 3, x.dc.sclk >> 16);
    b.u16(at + 4, x.dc.mclk & 0xFFFF);
    b.u8(at + 6, x.dc.mclk >> 16);
    b.u16(at + 7, x.dc.vddc);
    b.u16(at + 9, x.dc.vddci);
    at += 11;
  }
  if (x.v5 && !x.leakage.empty()) {
    b.u16(0x4E, at);
    b.u8(at, static_cast<uint32_t>(x.leakage.size()));
    for (uint32_t i = 0; i < x.leakage.size(); ++i) {
      b.u16(at + 1 + 6 * i, x.leakage[i].first);
      b.u32(at + 3 + 6 * i, x.leakage[i].second);
    }
    at += 1 + 6 * static_cast<uint32_t>(x.leakage.size());
  }
  b.u8(at, 0);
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
