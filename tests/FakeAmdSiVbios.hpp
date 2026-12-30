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

// A synthetic legacy video BIOS of a GFX6 / GFX7 board for the AmdSi tests, built with the AtomBios unit's image builder
// (FakeAmdAtomImage.hpp) from the layouts of docs/Hardware/AMD/AtomBios.md and its companions:
//   - FirmwareInfo (master data entry 4) in revision 2.2 (AtomBios.DataTables.md ATOM_FIRMWARE_INFO_V2_2): ulFirmwareRevision at 0x04,
//     ulDefaultEngineClock 0x08, ulDefaultMemoryClock 0x0C, usCoreReferenceClock 0x52, usMemoryReferenceClock 0x54;
//   - ASIC_Init (command 0, 16-dword parameter space): optionally CONFIG_MEMSIZE (dword 0x150A) set to the board's size, and PS[0] / PS[1]
//     (the boot engine and memory clocks the driver passes, AtomBios.md 7.6) copied to two otherwise unused registers so a test can see them;
//   - optionally a PPLib PowerPlay table (master data entry 15, frev 4: ATOM_PPLIB_POWERPLAYTABLE header with no states) whose platform caps
//     the test chooses (ATOM_PP_PLATFORM_CAP_BACO 0x20000, AtomBios.PowerPlay.md).
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdSiKvTables.hpp"

namespace amdsitest {

inline constexpr uint32_t kVbiosSclkEcho = 0x0100;   // dword index the ASIC_Init of the fake writes PS[0] to (byte 0x400)
inline constexpr uint32_t kVbiosMclkEcho = 0x0101;   // and PS[1] (byte 0x404)

struct VbiosSpec {
  bool firmware_info = true;
  uint8_t fi_frev = 2, fi_crev = 2;
  uint32_t revision = 0x0F0012AB;
  uint32_t sclk_10khz = 80000, mclk_10khz = 120000;
  uint16_t reference_10khz = 2700, memory_reference_10khz = 2700;
  bool asic_init = true;
  uint32_t memsize_mib = 0;      // what ASIC_Init writes to CONFIG_MEMSIZE; 0 leaves it alone
  bool echo_clocks = true;       // ASIC_Init copies PS[0] and PS[1] to kVbiosSclkEcho / kVbiosMclkEcho
  bool powerplay = false;
  uint32_t platform_caps = 0;
  // A Kaveri-class APU's DPM tables (FakeAmdSiKvTables.hpp): PowerPlay frev 5, IntegratedSystemInfo 1.8 and ComputeMemoryEnginePLL crev 6
  // answering post divider kv_post_divider. Replaces `powerplay`.
  bool kv_dpm = false;
  uint8_t kv_post_divider = 12;
};

inline std::vector<uint8_t> build_vbios(const VbiosSpec& spec) {
  using namespace amdatomtest;
  ImageBuilder b;
  if (spec.firmware_info) {
    std::vector<uint8_t> fi(108 - 4, 0);   // the body after the 4-byte common header
    const auto u16 = [&fi](uint32_t at, uint32_t v) { put16(fi, at - 4, v); };
    const auto u32 = [&fi](uint32_t at, uint32_t v) { put32(fi, at - 4, v); };
    u32(0x04, spec.revision);
    u32(0x08, spec.sclk_10khz);
    u32(0x0C, spec.mclk_10khz);
    u16(0x52, spec.reference_10khz);
    u16(0x54, spec.memory_reference_10khz);
    b.data(4, fi, spec.fi_frev, spec.fi_crev);
  }
  if (spec.asic_init) {
    std::vector<uint8_t> code;
    if (spec.memsize_mib != 0) {
      const uint32_t m = spec.memsize_mib;
      code.insert(code.end(), {static_cast<uint8_t>(kMove + kDReg), attr(kSImm), lo(0x150A), hi(0x150A), static_cast<uint8_t>(m),
                               static_cast<uint8_t>(m >> 8), static_cast<uint8_t>(m >> 16), static_cast<uint8_t>(m >> 24)});
    }
    if (spec.echo_clocks) {
      code.insert(code.end(), {static_cast<uint8_t>(kMove + kDReg), attr(kSPs), lo(kVbiosSclkEcho), hi(kVbiosSclkEcho), 0});
      code.insert(code.end(), {static_cast<uint8_t>(kMove + kDReg), attr(kSPs), lo(kVbiosMclkEcho), hi(kVbiosMclkEcho), 1});
    }
    code.push_back(kEot);
    b.command(0, code, 0, 64);
  }
  if (spec.kv_dpm) {
    b.data(15, kv_powerplay(), 5, 1);
    b.data(30, kv_integrated_info(), 1, 8);
    b.command(60, kv_pll_table(spec.kv_post_divider), 0, 48, 1, 6);
  } else if (spec.powerplay) {
    // ATOM_PPLIB_POWERPLAYTABLE (frev 4): header of 0x25 bytes, empty arrays at 0x30 with non-zero strides.
    std::vector<uint8_t> pp(0x30 - 4, 0);
    const auto u8 = [&pp](uint32_t at, uint32_t v) { pp[at - 4] = static_cast<uint8_t>(v); };
    const auto u16 = [&pp](uint32_t at, uint32_t v) { put16(pp, at - 4, v); };
    const auto u32 = [&pp](uint32_t at, uint32_t v) { put32(pp, at - 4, v); };
    u8(0x04, 1);      // ucDataRevision
    u8(0x05, 0);      // ucNumStates
    u8(0x06, 2);      // ucStateEntrySize
    u8(0x07, 16);     // ucClockInfoSize
    u8(0x08, 8);      // ucNonClockSize
    u16(0x09, 0x30);  // usStateArrayOffset
    u16(0x0B, 0x30);  // usClockInfoArrayOffset
    u16(0x0D, 0x30);  // usNonClockInfoArrayOffset
    u16(0x13, 0x25);  // usTableSize
    u32(0x15, spec.platform_caps);
    b.data(15, pp, 4, 1);
  }
  return b.build();
}

}  // namespace amdsitest
