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

// A GM107 board for the clock, voltage and performance-level tests (docs/Hardware/Nvidia/MaxwellPascal.md 15, NVE0Kepler.md 15.1 and
// 15.2), with a VBIOS laid out from VideoBios.PerfTables.md 2, 3, 4 and 7 and VideoBios.md "GPIO table" by the VideoBios unit's builder
// (tests/FakeNvVbiosImage.hpp, read only):
//
//   perf 0x40 at 0x200: header 7 bytes, entries 0x0c bytes, 8 sub-entries of 2 bytes, 3 entries:
//     0: P-state 0x0f, vmap id 0: gpc 270, hubk07 108, rop 270, mem 1350, hubk06 270, hubk01 135, vdec 135, pmu 108 MHz;
//     1: P-state 0x00, vmap id 1: gpc 621, hubk07 540, rop 540, mem 2500, hubk06 540, hubk01 270, vdec 270, pmu 108 MHz;
//     2: unused (0xff);
//   vmap 0x20 at 0x300: id 0 = 900 mV, id 1 = 1000 mV, id 2 = 800 mV (mode 2: the minimum), id 3 = (1050 + 1150) / 2 = 1100 mV (mode 3);
//   cstep 0x10 at 0x380: P-state 0x00 may use extra entries 1..0, P-state 0x0f extra 0; extra 0 = 405 MHz at vmap id 2, extra 1 = 540 MHz
//     at vmap id 1;
//   voltage 0x50 (GPIO VID, not ranged) at 0x400: VID mask 3, 850 / 900 / 950 / 1000 mV for VID 0..3, min 850 mV, max 1000 mV;
//   voltage 0x50 (PWM) at 0x480: 27648 Hz (divider 1000), base 600 mV, range 600 mV, min 600 mV, max 1200 mV;
//   GPIO 4.1 at 0x500: VID0 on line 5, VID1 on line 6 (log 0 = drive low, log 1 = drive high), VID_PWM (0x81) on line 7.
//
// The register model: VCO A at 2.7 GHz, every domain source on VCO A (bits 1:0 = 3), the PLL lock bit following the enable bit, and the
// GPIO lines of GK104 (0x00d610 + 4 * line) sensing the level they drive (bit 14 = bit 12 while bit 13, the output enable, is set).
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellClock.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"

namespace nvmaxperf {

inline constexpr uint32_t kCrystal = 27000;
inline constexpr uint32_t kPerf = 0x200, kVmap = 0x300, kCstep = 0x380, kVoltGpio = 0x400, kVoltPwm = 0x480, kGpio = 0x500;
inline constexpr uint8_t kVid0Line = 5, kVid1Line = 6, kPwmLine = 7;
inline constexpr uint32_t line_register(uint8_t line) { return 0x00d610 + 4u * line; }

struct PerfVbiosOptions {
  uint8_t perf_version = 0x40;
  bool all_unused = false;
  uint8_t level1_vmap_id = 1;
};

// Writes the tables above at their offsets into `b` (an image of at least 0x600 bytes).
inline void write_perf_tables(nvvbiostest::VbiosBuilder& b, const PerfVbiosOptions& o = {}) {
  // perf: version, header length, entry length, sub size, sub count, entry count.
  b.bytes(kPerf, {o.perf_version, 7, 0x0c, 2, 8, 3, 0});
  const uint16_t mhz[2][8] = {{270, 108, 270, 1350, 270, 135, 135, 108}, {621, 540, 540, 2500, 540, 270, 270, 108}};
  const uint8_t pstates[3] = {0x0f, 0x00, 0xff};
  const uint8_t vmap_ids[2] = {0, o.level1_vmap_id};
  for (uint32_t e = 0; e < 3; ++e) {
    const uint32_t at = kPerf + 7 + e * (0x0c + 8 * 2);
    b.u8(at, o.all_unused ? 0xff : pstates[e]);
    if (e < 2) {
      b.u8(at + 2, vmap_ids[e]);
      for (uint32_t d = 0; d < 8; ++d) b.u16(at + 0x0c + 2 * d, mhz[e][d]);
    }
  }
  // vmap 0x20: version, header length 0x0d, entry length 0x22, count 4; +7, +8, +0x0c max ids (none).
  b.bytes(kVmap, {0x20, 0x0d, 0x22, 4, 0, 0, 0, 0xff, 0xff, 0, 0, 0, 0xff});
  const uint32_t mins[4] = {900000, 1000000, 800000, 1050000}, maxes[4] = {1100000, 1100000, 1100000, 1150000};
  const uint8_t modes[4] = {2, 2, 2, 3};
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t at = kVmap + 0x0d + i * 0x22;
    b.u8(at, modes[i]);
    b.u8(at + 1, 0xff);
    b.u32(at + 2, mins[i]);
    b.u32(at + 6, maxes[i]);
  }
  // cstep 0x10: version, header 6, entry length 4, 2 entries, extra size 5, 2 extras.
  b.bytes(kCstep, {0x10, 6, 4, 2, 5, 2});
  b.u16(kCstep + 6, 0x00 << 5);
  b.u8(kCstep + 6 + 3, 1);
  b.u16(kCstep + 10, 0x0f << 5);
  b.u8(kCstep + 10 + 3, 0);
  b.u16(kCstep + 14, 405);
  b.u8(kCstep + 14 + 4, 2);
  b.u16(kCstep + 19, 540);
  b.u8(kCstep + 19 + 4, 1);
  // voltage 0x50, GPIO mode: version, header 0x1a, entry length 4, 4 entries, flags 0, +6 VID mask, +0x0a min, +0x0e max, +0x12 base.
  b.bytes(kVoltGpio, {0x50, 0x1a, 4, 4, 0, 0, 3});
  b.u32(kVoltGpio + 0x0a, 850000);
  b.u32(kVoltGpio + 0x0e, 1000000);
  b.u32(kVoltGpio + 0x12, 0);
  for (uint32_t v = 0; v < 4; ++v) b.u32(kVoltGpio + 0x1a + 4 * v, (850000 + 50000 * v) | v << 23);
  // voltage 0x50, PWM mode: flags 1, +5 frequency (Hz), +0x16 range.
  b.bytes(kVoltPwm, {0x50, 0x1a, 4, 0, 1});
  b.u32(kVoltPwm + 5, 27648);
  b.u32(kVoltPwm + 0x0a, 600000);
  b.u32(kVoltPwm + 0x0e, 1200000);
  b.u32(kVoltPwm + 0x12, 600000);
  b.u32(kVoltPwm + 0x16, 600000);
  // GPIO 4.1: version, header 6, 3 entries of 5 bytes; entry: line 5:0, function 15:8; byte +4: log[0] bits 5:4, log[1] bits 7:6.
  b.bytes(kGpio, {0x41, 6, 3, 5, 0, 0});
  const uint8_t lines[3] = {kVid0Line, kVid1Line, kPwmLine}, functions[3] = {0x04, 0x05, 0x81};
  for (uint32_t g = 0; g < 3; ++g) {
    b.u32(kGpio + 6 + 5 * g, lines[g] | uint32_t{functions[g]} << 8);
    b.u8(kGpio + 6 + 5 * g + 4, 0u << 4 | 1u << 6);
  }
}

inline std::vector<uint8_t> perf_vbios(const PerfVbiosOptions& o = {}) {
  nvvbiostest::VbiosBuilder b(0x1000);
  b.image(0, 0x1000 / 512, 0x00, true, 0x40, 0x1381);
  write_perf_tables(b, o);
  return b.rom;
}

// The DCB header that names the GPIO table (the rest of the DCB is not needed here).
inline hardware::nv_vbios::NvVbiosDcbHeader dcb_header() {
  hardware::nv_vbios::NvVbiosDcbHeader h;
  h.address = 0x600;
  h.version = 0x41;
  h.header_length = 0x17;
  h.gpio_table = kGpio;
  return h;
}

// The register model of the comment above, on any register model (this file's Board, or the device tests' FakeNvMaxwellBoard).
inline void model_clocks_and_gpio(drivertest::RegisterModel& bar0) {
  bar0.poke(hardware::nv_maxwell::kNvMaxwellVcoA, 1);
  bar0.poke(hardware::nv_maxwell::kNvMaxwellVcoA + 4, 100 << 8 | 1);
  for (uint32_t i : {0u, 1u, 2u, 7u, 8u, 0xcu, 0xeu}) bar0.poke(hardware::nv_maxwell::kNvMaxwellDomainSource + 4 * i, 3);
  for (uint32_t i : {0u, 1u, 2u, 7u})
    bar0.define(hardware::nv_maxwell::nvmaxwell_domain_pll(i)).on_read([](uint64_t v) {
      return (v & 1) ? v | (1u << 17) : v & ~uint64_t{1u << 17};
    });
  for (uint8_t line = 0; line < 32; ++line)
    bar0.define(line_register(line)).on_read([](uint64_t v) {
      const bool level = (v & 0x2000) && (v & 0x1000);
      return level ? v | 0x4000 : v & ~uint64_t{0x4000};
    });
}

struct Board {
  nvmaxtest::Bar0 bar0;
  drivertest::FakeDriverTime time;
  Board() { model_clocks_and_gpio(bar0); }
};

inline hardware::nv_maxwell::NvMaxwellPllLimitSet limits() {
  hardware::nv_maxwell::NvMaxwellPllLimitSet set;
  for (uint32_t i : {0u, 1u, 2u, 7u}) {
    hardware::nv_maxwell::NvMaxwellPllLimit& l = set.pll[i];
    l.present = true;
    l.vco_min = 500000;
    l.vco_max = 2000000;
    l.in_min = 10000;
    l.in_max = 50000;
    l.m_min = 1;
    l.m_max = 10;
    l.n_min = 20;
    l.n_max = 255;
    l.p_min = 1;
    l.p_max = 6;
  }
  return set;
}

}  // namespace nvmaxperf
