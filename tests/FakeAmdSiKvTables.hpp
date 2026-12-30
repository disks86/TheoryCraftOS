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

// The video BIOS tables of a Kaveri-class APU for the AmdSi DPM tests (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md 6.1, AtomBios.PowerPlay.md,
// the IntegratedSystemInfo V1_8 layout of the AtomBios companion), written independently of the driver:
//   - kv_powerplay(): a PPLib frev 5 table with Kaveri clock infos, VDDC on SCLK and (optionally) the extended header with the UVD, VCE,
//     SAMU and ACP tables; state 0 is the boot state (battery UI class) with clock infos 0 and 1;
//   - kv_integrated_info(): IntegratedSystemInfo revision 8 with the engine-clock / VID list, NB P-states, NB DPM and DFS bypass;
//   - kv_pll_table(): a ComputeMemoryEnginePLL (crev 6) that answers post divider `divider` for every clock.
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeAmdAtomImage.hpp"

namespace amdsitest {

// A table body written by offsets counted from the start of the table (the 4-byte header included, as the layouts count).
struct Body {
  std::vector<uint8_t> bytes;
  explicit Body(uint32_t size) : bytes(size - 4, 0) {}
  void u8(uint32_t at, uint32_t v) {
    if (bytes.size() < at - 3) bytes.resize(at - 3, 0);
    bytes[at - 4] = static_cast<uint8_t>(v);
  }
  void u16(uint32_t at, uint32_t v) { u8(at, v & 0xFF); u8(at + 1, v >> 8); }
  void u24(uint32_t at, uint32_t v) { u16(at, v & 0xFFFF); u8(at + 2, v >> 16); }
  void u32(uint32_t at, uint32_t v) { u16(at, v & 0xFFFF); u16(at + 2, v >> 16); }
};
inline std::vector<uint8_t> kv_powerplay(bool multimedia = true) {
  Body b(0x60);
  b.u8(0x04, 1); b.u8(0x05, 1); b.u8(0x06, 3); b.u8(0x07, 16); b.u8(0x08, 24);
  b.u16(0x09, 0x60); b.u16(0x0B, 0x70); b.u16(0x0D, 0xA0); b.u16(0x13, 88);
  b.u16(0x21, 0x70); b.u16(0x23, 0xA0);
  b.u16(0x2C, multimedia ? 0xF0 : 0);   // extended header
  b.u16(0x36, 0x110);                     // VDDC on SCLK
  b.u8(0x60, 0); b.u8(0x61, 0); b.u8(0x62, 1);
  // Clock infos (SUMO / KV): engine clock low/high, vddcIndex, tdpLimit.
  for (uint32_t i = 0; i < 3; ++i) {
    const uint32_t at = 0x70 + 16 * i, sclk = 20000 + 10000 * i;
    b.u16(at, sclk & 0xFFFF); b.u8(at + 2, sclk >> 16); b.u8(at + 3, i); b.u16(at + 4, 10);
  }
  b.u16(0xA0, 0x0008 | 1);
  if (multimedia) {
    b.u16(0xF0, 0x1A); b.u16(0xFA, 0x180); b.u16(0xFC, 0x1C0); b.u16(0xFE, 0x150); b.u16(0x102, 0x160);
  }
  // VDDC on SCLK: 3 records of clock (24 bits) and VID.
  b.u8(0x110, 3);
  b.u24(0x111, 20000); b.u16(0x114, 216);
  b.u24(0x116, 30000); b.u16(0x119, 208);
  b.u24(0x11B, 40000); b.u16(0x11E, 200);
  if (multimedia) {
    // SAMU: 1 record (VID, clock); ACP: 2 records.
    b.u8(0x150, 0); b.u8(0x151, 1); b.u16(0x152, 212); b.u24(0x154, 20000);
    b.u8(0x160, 0); b.u8(0x161, 2); b.u16(0x162, 216); b.u24(0x164, 10000); b.u16(0x167, 214); b.u24(0x169, 40000);
    // VCE: 2 clocks, 2 limits, 1 state naming clock info 1 (with P-state bits 0x40).
    b.u8(0x180, 1); b.u8(0x181, 2);
    b.u24(0x182, 15000); b.u24(0x185, 15100);
    b.u24(0x188, 30000); b.u24(0x18B, 30100);
    b.u8(0x18E, 2); b.u16(0x18F, 210); b.u8(0x191, 0); b.u16(0x192, 206); b.u8(0x194, 1);
    b.u8(0x195, 1); b.u8(0x196, 1); b.u8(0x197, 0x41);
    // UVD: 1 clock, 1 limit.
    b.u8(0x1C0, 0); b.u8(0x1C1, 1); b.u24(0x1C2, 10000); b.u24(0x1C5, 20000); b.u8(0x1C8, 1); b.u16(0x1C9, 204); b.u8(0x1CB, 0);
  }
  return b.bytes;
}


inline std::vector<uint8_t> kv_integrated_info() {
  Body b(512);   // ATOM_INTEGRATED_SYSTEM_INFO_V1_8
  b.u32(0x04, 30000);    // ulBootUpEngineClock
  b.u32(0x0C, 53300);    // ulBootUpUMAClock
  b.u32(0x38, 0x10);     // ulGPUCapInfo: DFS bypass
  b.u32(0x48, 0x8);      // ulSystemConfig: NB DPM
  const uint32_t sclk[5] = {20000, 30000, 30000, 0, 40000};
  const uint16_t index[5] = {0, 1, 2, 0, 3}, vid[5] = {216, 208, 200, 99, 196};
  for (uint32_t i = 0; i < 5; ++i) {
    b.u32(0xD4 + 8 * i, sclk[i]);
    b.u16(0xD4 + 8 * i + 4, index[i]);
    b.u16(0xD4 + 8 * i + 6, vid[i]);
  }
  const uint32_t memclk[4] = {80000, 66700, 53300, 40000};
  for (uint32_t i = 0; i < 4; ++i) {
    b.u32(0x144 + 4 * i, memclk[i]);
    b.u32(0x158 + 4 * i, 100000 + i);
  }
  b.u16(0x170, 2);       // usBootUpNBVoltage
  return b.bytes;
}

inline std::vector<uint8_t> kv_pll_table(uint8_t divider) {
  using namespace amdatomtest;
  // PS dword 2 = divider << 8: ucPllPostDiv of the crev 6 output.
  const uint32_t value = uint32_t{divider} << 8;
  std::vector<uint8_t> code = {static_cast<uint8_t>(kMove + kDPs), attr(kSImm), 2, lo(value), hi(value), static_cast<uint8_t>(value >> 16),
                               static_cast<uint8_t>(value >> 24)};
  code.push_back(kEot);
  return code;
}

}  // namespace amdsitest
