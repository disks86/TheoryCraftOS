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
#include "FakeAmdSiCiTables.hpp"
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
  // A Bonaire-class discrete board's DPM tables: the PowerPlay table of FakeAmdSiCiTables.hpp (frev 5), ComputeMemoryEnginePLL crev 6
  // answering feedback divider 100.0, reference divider 1 and PLL post divider 2 for every clock, ComputeMemoryClockParam (2.1) answering
  // feedback divider 0x20 + 0x100 / 65536, DLL speed 5, post divider 1 and bandwidth control 3, and DynamicMemorySettings (1.1) that only
  // returns (the arbiter registers keep their values). Replaces
  // `powerplay`; no voltage object table (no rail is controlled).
  bool ci_dpm = false;
  // A Tahiti-class discrete board's DPM tables: the GFX6 PowerPlay table of si_powerplay() (frev 5), the VDDC rail as a GPIO LUT
  // (VOLTAGE_OBJECT_INFO 3.1, si_vddc_objects()), ComputeMemoryEnginePLL crev 5 (si_pll_table()) and the memory-clock and
  // memory-settings tables of ci_dpm. Replaces `powerplay`.
  bool si_dpm = false;
};

// VOLTAGE_OBJECT_INFO 3.1 with one object: VDDC (type 1) by a GPIO LUT (mode 0) of five voltages on pins 0x70: object header (type, mode,
// size 16-bit), then the LUT payload (control id, entry count, phase delay, reserved, the 32-bit mask, then 32-bit pattern and 16-bit mV).
inline std::vector<uint8_t> si_vddc_objects() {
  std::vector<uint8_t> payload = {7, 5, 15, 0, 0x70, 0, 0, 0};
  const std::pair<uint32_t, uint16_t> entries[5] = {{0x00, 850}, {0x10, 900}, {0x20, 950}, {0x30, 1000}, {0x40, 1150}};
  for (const auto& e : entries) {
    for (int i = 0; i < 4; ++i) payload.push_back(static_cast<uint8_t>(e.first >> (8 * i)));
    payload.push_back(static_cast<uint8_t>(e.second));
    payload.push_back(static_cast<uint8_t>(e.second >> 8));
  }
  std::vector<uint8_t> object = {1, 0, 0, 0};
  object.insert(object.end(), payload.begin(), payload.end());
  object[2] = static_cast<uint8_t>(object.size());
  object[3] = static_cast<uint8_t>(object.size() >> 8);
  return object;
}

// A GFX6 PPLib table (header revision 5, SI clock infos of 16 bytes, non-clock infos of 24 bytes, AtomBios.PowerPlay.md) with four states
// of five clock indices each: boot (clock infos 0, 1), battery (2), performance (3, 4, 5) and a UVD state that is also ACPI and ULV
// (clock info 6). Clock infos: engine clock (24 bits), memory clock (24 bits), VDDC, VDDCI, PCIe generation.
inline std::vector<uint8_t> si_powerplay() {
  const uint32_t states = 0x60, clocks = 0x80, non_clocks = 0x80 + 16 * 7, non_clock = 24;
  Body b(non_clocks + 4u * non_clock);
  b.u8(0x04, 1); b.u8(0x05, 4); b.u8(0x06, 6); b.u8(0x07, 16); b.u8(0x08, non_clock);
  b.u16(0x09, states); b.u16(0x0B, clocks); b.u16(0x0D, non_clocks);
  b.u16(0x11, 500);   // usVoltageTime
  b.u16(0x13, 88);
  b.u16(0x21, clocks); b.u16(0x23, non_clocks);
  const uint8_t entries[4][6] = {{0, 0, 1, 1, 1, 1}, {1, 2, 2, 2, 2, 2}, {2, 3, 4, 5, 5, 5}, {3, 6, 6, 6, 6, 6}};
  for (uint32_t st = 0; st < 4; ++st) {
    for (uint32_t k = 0; k < 6; ++k) b.u8(states + 6 * st + k, entries[st][k]);
  }
  struct Clock { uint32_t sclk, mclk; uint16_t vddc, vddci; uint8_t gen; };
  const Clock c[7] = {{30000, 15000, 850, 850, 0}, {30000, 15000, 850, 850, 0},   {30000, 15000, 850, 850, 0}, {30000, 15000, 900, 900, 0},
                      {60000, 125000, 1000, 950, 1}, {100000, 137500, 1150, 1000, 2}, {40000, 20000, 950, 900, 1}};
  for (uint32_t i = 0; i < 7; ++i) {
    const uint32_t at = clocks + 16 * i;
    b.u16(at, c[i].sclk & 0xFFFF); b.u8(at + 2, c[i].sclk >> 16);
    b.u16(at + 3, c[i].mclk & 0xFFFF); b.u8(at + 5, c[i].mclk >> 16);
    b.u16(at + 6, c[i].vddc); b.u16(at + 8, c[i].vddci); b.u8(at + 10, c[i].gen);
  }
  const uint16_t classes[4] = {0x0008, 0x0001, 0x0005, 0x0400 | 0x1000};   // boot, battery, performance, UVD + ACPI
  for (uint32_t st = 0; st < 4; ++st) {
    const uint32_t at = non_clocks + non_clock * st;
    b.u16(at, classes[st]);
    b.u8(at + 4, static_cast<uint8_t>((st == 1 ? 7 : 15) << 3));   // battery x8, the others x16
    if (st == 3) {
      b.u16(at + 9, 0x2);   // ATOM_PPLIB_CLASSIFICATION2_ULV
      b.u16(at + 11, 7000); b.u16(at + 15, 6000);
    }
  }
  return b.bytes;
}

// ComputeMemoryEnginePLL crev 6 (COMPUTE_GPU_CLOCK_OUTPUT_PARAMETERS_V1_6): PS dword 1 ulFbDiv (integer 16 bits high, fraction low),
// dword 2 ucPllRefDiv (byte 8) and ucPllPostDiv (byte 9).
inline std::vector<uint8_t> ci_pll_table() {
  using namespace amdatomtest;
  std::vector<uint8_t> code;
  const auto move = [&code](uint8_t dword, uint32_t value) {
    code.insert(code.end(), {static_cast<uint8_t>(kMove + kDPs), attr(kSImm), dword, lo(value), hi(value), static_cast<uint8_t>(value >> 16),
                             static_cast<uint8_t>(value >> 24)});
  };
  move(1, 100u << 16);
  move(2, 0x0201);
  code.push_back(kEot);
  return code;
}

// ComputeMemoryEnginePLL crev 5 (COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V3 / V5, the GFX6 layout): PS dword 0 ulFbDiv over the input clock,
// dword 1 ucRefDiv (byte 4) and ucPostDiv (byte 5): feedback divider 100.0, reference divider 1, post divider 2.
inline std::vector<uint8_t> si_pll_table() {
  using namespace amdatomtest;
  std::vector<uint8_t> code;
  const auto move = [&code](uint8_t dword, uint32_t value) {
    code.insert(code.end(), {static_cast<uint8_t>(kMove + kDPs), attr(kSImm), dword, lo(value), hi(value), static_cast<uint8_t>(value >> 16),
                             static_cast<uint8_t>(value >> 24)});
  };
  move(0, 100u << 16);
  move(1, 0x0201);
  code.push_back(kEot);
  return code;
}

// ComputeMemoryClockParam 2.1 (COMPUTE_MEMORY_CLOCK_PARAM_PARAMETERS_V2_1): PS dword 0 ulFbDiv over the input clock, dword 1 ucDllSpeed,
// ucPostDiv, ucPllCntlFlag, ucBWCntl.
inline std::vector<uint8_t> ci_memory_clock_table() {
  using namespace amdatomtest;
  std::vector<uint8_t> code;
  const auto move = [&code](uint8_t dword, uint32_t value) {
    code.insert(code.end(), {static_cast<uint8_t>(kMove + kDPs), attr(kSImm), dword, lo(value), hi(value), static_cast<uint8_t>(value >> 16),
                             static_cast<uint8_t>(value >> 24)});
  };
  move(0, 0x20u << 16 | 0x100);
  move(1, 5u | 1u << 8 | 3u << 24);
  code.push_back(kEot);
  return code;
}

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
  } else if (spec.ci_dpm || spec.si_dpm) {
    b.data(15, spec.si_dpm ? si_powerplay() : ci_powerplay(), 5, 1);
    if (spec.si_dpm) b.data(32, si_vddc_objects(), 3, 1);
    if (spec.si_dpm) {
      b.command(60, si_pll_table(), 0, 16, 1, 5);
    } else {
      b.command(60, ci_pll_table(), 0, 48, 1, 6);
    }
    b.command(63, {kEot}, 0, 16, 1, 1);
    b.command(70, ci_memory_clock_table(), 0, 16, 2, 1);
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
