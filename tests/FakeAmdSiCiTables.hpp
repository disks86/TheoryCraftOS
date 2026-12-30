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

// The PowerPlay table of a Bonaire-class discrete board for the AmdSi GFX7 DPM tests (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md section 5,
// the PPLib layouts of AtomBios.PowerPlay.md), written independently of the driver. Header revision 5 with:
//   - VDDC on SCLK (30000 / 900, 60000 / 1000, 100000 / 1150), VDDCI on MCLK (15000 / 850, 125000 / 1000), VDDC on MCLK (15000 / 900,
//     125000 / 1100), the DC limit (60000 / 125000, VDDC 1000, VDDCI 950), phase shedding (2 records) and CAC leakage (3 records, the old VDDC / leakage format);
//   - usBackbiasTime 900 (the ULV voltage) and one state whose non-clock info has the ULV class 2 bit;
//   - the extended header with SAMU (1), ACP (2), VCE (2 limits), UVD (2 limits), PPM and PowerTune revision 1;
//   - a FANTABLE3 with output sensitivity 0x1234.
#pragma once
#include <stdint.h>
#include <initializer_list>
#include <utility>
#include <vector>
#include "FakeAmdSiKvTables.hpp"

namespace amdsitest {

inline constexpr uint32_t kCiFakeCaps = 0x80 | 0x20;   // STEPVDDC | HARDWAREDC

inline std::vector<uint8_t> ci_powerplay() {
  Body b(0x60);
  b.u8(0x04, 1); b.u8(0x05, 1); b.u8(0x06, 3); b.u8(0x07, 16); b.u8(0x08, 24);
  b.u16(0x09, 0x60); b.u16(0x0B, 0x70); b.u16(0x0D, 0xA0);
  b.u16(0x0F, 900);                         // usBackbiasTime: the ULV voltage
  b.u16(0x13, 88);
  b.u32(0x15, kCiFakeCaps);
  b.u16(0x21, 0x70); b.u16(0x23, 0xA0);
  b.u16(0x2A, 0x2A0);                       // fan table
  b.u16(0x2C, 0xF0);                        // extended header
  b.u16(0x36, 0x110); b.u16(0x38, 0x120); b.u16(0x3A, 0x130); b.u16(0x3C, 0x140); b.u16(0x3E, 0x200);
  b.u16(0x4E, 0x220);                       // CAC leakage
  // State 0: non-clock info 0, clock infos 0 and 1.
  b.u8(0x60, 0); b.u8(0x61, 0); b.u8(0x62, 1);
  for (uint32_t i = 0; i < 3; ++i) {
    const uint32_t at = 0x70 + 16 * i, sclk = 30000 + 30000 * i;
    b.u16(at, sclk & 0xFFFF); b.u8(at + 2, sclk >> 16);
  }
  b.u16(0xA0, 0x0008 | 1);
  b.u16(0xA9, 0x0002);                      // usClassification2: ULV
  // Extended header: usSize 26, VCE, UVD, SAMU, PPM, ACP, PowerTune.
  b.u16(0xF0, 0x1A); b.u16(0xFA, 0x180); b.u16(0xFC, 0x1C0); b.u16(0xFE, 0x150); b.u16(0x100, 0x240); b.u16(0x102, 0x160); b.u16(0x104, 0x270);
  // Dependency tables: count, then (clock 24 bits, voltage).
  auto dependency = [&b](uint32_t at, std::initializer_list<std::pair<uint32_t, uint16_t>> records) {
    b.u8(at, static_cast<uint32_t>(records.size()));
    uint32_t p = at + 1;
    for (const auto& r : records) {
      b.u24(p, r.first);
      b.u16(p + 3, r.second);
      p += 5;
    }
  };
  dependency(0x110, {{30000, 900}, {60000, 1000}, {100000, 1150}});
  dependency(0x120, {{15000, 850}, {125000, 1000}});
  dependency(0x130, {{15000, 900}, {125000, 1100}});
  // DC limit: sclk, mclk, VDDC, VDDCI.
  b.u8(0x140, 1); b.u24(0x141, 60000); b.u24(0x144, 125000); b.u16(0x147, 1000); b.u16(0x149, 950);
  // SAMU: revision, count, (voltage, clock); ACP likewise.
  b.u8(0x150, 0); b.u8(0x151, 1); b.u16(0x152, 950); b.u24(0x154, 20000);
  b.u8(0x160, 0); b.u8(0x161, 2); b.u16(0x162, 900); b.u24(0x164, 10000); b.u16(0x167, 1000); b.u24(0x169, 40000);
  // VCE: revision, 2 clock infos (evclk, ecclk), 2 limits (voltage, clock info), one state (VCE clock info 1, clock info 0).
  b.u8(0x180, 1); b.u8(0x181, 2);
  b.u24(0x182, 15000); b.u24(0x185, 15100);
  b.u24(0x188, 30000); b.u24(0x18B, 30100);
  b.u8(0x18E, 2); b.u16(0x18F, 950); b.u8(0x191, 0); b.u16(0x192, 1000); b.u8(0x194, 1);
  b.u8(0x195, 1); b.u8(0x196, 1); b.u8(0x197, 0);
  // UVD: revision, 2 clock infos (vclk, dclk), 2 limits.
  b.u8(0x1C0, 0); b.u8(0x1C1, 2); b.u24(0x1C2, 10000); b.u24(0x1C5, 20000); b.u24(0x1C8, 40000); b.u24(0x1CB, 50000);
  b.u8(0x1CE, 2); b.u16(0x1CF, 950); b.u8(0x1D1, 0); b.u16(0x1D2, 1050); b.u8(0x1D4, 1);
  // Phase shedding: count, (voltage, sclk 24, mclk 24).
  b.u8(0x200, 2);
  b.u16(0x201, 900); b.u24(0x203, 50000); b.u24(0x206, 50000);
  b.u16(0x209, 1150); b.u24(0x20B, 100000); b.u24(0x20E, 125000);
  // CAC leakage: count, (VDDC, leakage 32).
  b.u8(0x220, 3);
  b.u16(0x221, 900); b.u32(0x223, 950);
  b.u16(0x227, 1000); b.u32(0x229, 1050);
  b.u16(0x22D, 1150); b.u32(0x22F, 1200);
  // PPM: ulDGpuTDP 150000, ulTjmax 95.
  b.u8(0x240, 1); b.u32(0x240 + 0x18, 150000); b.u32(0x240 + 0x20, 95);
  // PowerTune revision 1: TDP 150, configurable 140, TDC 120, battery, small, low CAC 5000, high CAC 8000, max delivery 200, Tj 95.
  b.u8(0x270, 1); b.u16(0x271, 150); b.u16(0x273, 140); b.u16(0x275, 120); b.u16(0x277, 0); b.u16(0x279, 0); b.u16(0x27B, 5000);
  b.u16(0x27D, 8000); b.u16(0x27F, 200); b.u16(0x281, 95);
  for (uint32_t i = 0; i < 12; ++i) b.u8(0x283 + i, 0);
  // FANTABLE3: format 3, sensitivity 0x1234.
  b.u8(0x2A0, 3); b.u16(0x2A0 + 0x13, 0x1234);
  return b.bytes;
}

}  // namespace amdsitest
