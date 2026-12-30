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

// A synthetic Turing / GA10x board VBIOS for NvTuringDisplayBios and NvTuringDisplay, laid out from VideoBios.md's tables with the
// VideoBios unit's builder (tests/FakeNvVbiosImage.hpp, read only):
//
//   one PCI expansion ROM image of 32 KiB (checksummed) with a BIT header at 0x100 and the tokens 'U' (version 1, data at 0x180: the IED
//   table pointer) and 'd' (version 1, data at 0x190: the DP table pointer);
//   DCB 4.1 at 0x400 (pointer at 0x36), three entries of 8 bytes:
//     0: TMDS (type 2) on SOR 0 (OR mask 1), link A, heads 0-3, I2C index 0, connector 0, HDMI allowed (DFP);
//     1: DP (type 6) on SOR 1 (OR mask 2), link A, heads 0-3, I2C index 1, connector 1, 4 lanes at 5.4 Gb/s;
//     2: an entry disabled in place (type 0xf), then the end entry (type 0xe);
//   CCB 4.1 at 0x480 (PMGR entries): 0 = I2C port 0 without AUX, 1 = I2C port 1 sharing its pad with AUX port 1;
//   GPIO 4.1 at 0x4c0: line 3 = hot plug A (function 0x07), line 4 = hot plug B (function 0x08), both inputs, and an unused entry;
//   connector table 0x40 at 0x500: 0 = HDMI (0x61) with hot plug A, 1 = DisplayPort (0x46) with hot plug B, 2 = VGA without a pin;
//   IED table 0x21 at 0x580 with one output entry (TMDS on SOR 0, link A, any head) whose Init script (0x700) writes kIedScriptReg;
//   DP table 0x41 at 0x600 with one output entry (DP on SOR 1, link A, any head) whose scripts 0 - 4 sit at 0x720 + 0x10 n (script n writes
//   kDpScriptReg + 4 n, then ends), a link-compare list at 0x7a0 ({0x1e, 0x800}, {0x14, 0x810}, {0x0a, 0x820}, {0x06, 0x830}; script
//   0x800 + 0x10 i writes kDpScriptReg + 0x40 + 4 i) and one level table of 40 entries {post-cursor i, drive 0x40 + i, pre-emphasis 0x80 + i, TX power-up 1}.
//   With `ga10x_script0` the DP output's script 0 points at a rate list in the 0x30 form (0x7c0: {0x14, 0x800}, {0x0a, 0x810}), as GA100
//   and later VBIOSes have it.
//
// Scripts: 0x7a ZM_REG (u32 register, u32 value) and 0x71 DONE.
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeNvVbiosImage.hpp"

namespace nvturingtest {

inline constexpr uint32_t kVbiosBytes = 0x8000;
inline constexpr uint32_t kDcb = 0x400, kCcb = 0x480, kGpio = 0x4c0, kConnectors = 0x500, kIed = 0x580, kDp = 0x600;
inline constexpr uint32_t kIedInit = 0x700, kDpScripts = 0x720, kDpLinkList = 0x7a0, kDpRateList = 0x7c0, kLinkScripts = 0x800;
inline constexpr uint32_t kIedScriptReg = 0x00aa0000, kDpScriptReg = 0x00aa0100;
inline constexpr uint8_t kHotplugLineA = 3, kHotplugLineB = 4;

struct VbiosOptions {
  bool dcb = true;
  bool tables = true;          // the 'U' and 'd' tokens
  bool ga10x_script0 = false;  // DP script 0 is a rate list
  uint16_t device = 0x1e84;
};

inline void zm_reg(nvvbiostest::VbiosBuilder& b, uint32_t at, uint32_t reg, uint32_t value) {
  b.u8(at, 0x7a);
  b.u32(at + 1, reg);
  b.u32(at + 5, value);
  b.u8(at + 9, 0x71);
}

inline std::vector<uint8_t> turing_vbios(const VbiosOptions& options = {}) {
  nvvbiostest::VbiosBuilder b(kVbiosBytes);
  b.image(0, kVbiosBytes / 512, 0x00, true, 0x40, options.device);
  if (options.tables) {
    // Token data: 'U' {u16 IED table, u8 ?, u8 flags, ...}, 'd' {u16 DP table}.
    b.bit(0x100, {{'U', 1, 4, 0x180}, {'d', 1, 2, 0x190}});
    b.u16(0x180, kIed);
    b.u16(0x190, kDp);
  } else {
    b.bit(0x100, {});
  }
  if (options.dcb) {
    b.u16(0x36, kDcb);
    // Header: version, header length, entry count, entry length; +4 CCB; +6 signature; +0x0a GPIO; +0x14 connector table.
    b.bytes(kDcb, {0x41, 0x17, 4, 8});
    b.u16(kDcb + 0x04, kCcb);
    b.u32(kDcb + 0x06, 0x4edcbdcbu);
    b.u16(kDcb + 0x0a, kGpio);
    b.u16(kDcb + 0x14, kConnectors);
    const uint32_t e = kDcb + 0x17;
    // Word 0: type 3:0, I2C 7:4, heads 11:8, connector 15:12, bus 19:16, location 21:20, OR mask 27:24.
    b.u32(e + 0, 0x2u | 0x0u << 4 | 0xfu << 8 | 0u << 12 | 0u << 16 | 1u << 24);
    b.u32(e + 4, 1u << 4 | 1u << 17);                    // link A, HDMI allowed
    b.u32(e + 8, 0x6u | 0x1u << 4 | 0xfu << 8 | 1u << 12 | 1u << 16 | 2u << 24);
    b.u32(e + 12, 1u << 4 | 2u << 21 | 4u << 24);       // link A, 5.4 Gb/s, 4 lanes
    b.u32(e + 16, 0x0000000fu);                          // disabled in place
    b.u32(e + 20, 0);
    b.u32(e + 24, 0x0000000eu);                          // end
    b.u32(e + 28, 0);
    // CCB 4.1: version, header 6, count, entry length 4, primary, secondary; PMGR entries I2C 4:0, AUX 9:5 (0x1f none).
    b.bytes(kCcb, {0x41, 6, 2, 4, 0, 1});
    b.u32(kCcb + 6, 0u | 0x1fu << 5);
    b.u32(kCcb + 10, 1u | 1u << 5);
    // GPIO 4.1: version, header 6, count, entry length 5, external table.
    b.bytes(kGpio, {0x41, 6, 3, 5, 0, 0});
    const uint32_t g = kGpio + 6;
    b.u32(g + 0, kHotplugLineA | 0x07u << 8);
    b.u8(g + 4, 2u << 4 | 3u << 6);
    b.u32(g + 5, kHotplugLineB | 0x08u << 8);
    b.u8(g + 9, 2u << 4 | 3u << 6);
    b.u32(g + 10, 0x0000ff00u);
    b.u8(g + 14, 0);
    // Connector table 0x40: version, header 5, count, entry length 4, platform. Entry: type 7:0, location 11:8, hot plug A 12, B 13.
    b.bytes(kConnectors, {0x40, 5, 3, 4, 0});
    b.u32(kConnectors + 5, 0x61u | 0u << 8 | 1u << 12);
    b.u32(kConnectors + 9, 0x46u | 1u << 8 | 1u << 13);
    b.u32(kConnectors + 13, 0x00u | 2u << 8);
  }
  if (options.tables) {
    // IED 0x21: version, header 5, entry length 2, count 1, output header 0x0c; the output entry at 0x5a0.
    b.bytes(kIed, {0x21, 5, 2, 1, 0x0c});
    b.u16(kIed + 5, 0x5a0);
    b.u16(0x5a0, 0x0002);                // type: TMDS, no external device
    b.u16(0x5a2, 0x0f41);                // heads 0-3, link A, SOR 0
    b.bytes(0x5a4, {0x00, 0});           // no configurations
    b.u16(0x5a6, kIedInit);
    b.u16(0x5a8, 0);
    b.u16(0x5aa, 0);
    zm_reg(b, kIedInit, kIedScriptReg, 0x1ed);
    // DP 0x41: version, header 9, entry length 2, count 1, output length 0x13, level tables 1, level length 4, 40 levels, flags.
    b.bytes(kDp, {0x41, 9, 2, 1, 0x13, 1, 4, 40, 0x00});
    b.u16(kDp + 9, 0x6c0);
    const uint32_t levels = kDp + 9 + 2;
    for (uint32_t i = 0; i < 40; ++i) {
      b.bytes(levels + 4 * i, {static_cast<uint8_t>(i), static_cast<uint8_t>(0x40 + i), static_cast<uint8_t>(0x80 + i), 1});
    }
    b.u32(0x6c0, 0x0f42u << 16 | 0x0006u);   // DP on SOR 1, link A, any head
    b.u8(0x6c4, 0x00);
    b.u16(0x6c5, options.ga10x_script0 ? kDpRateList : kDpScripts);
    b.u16(0x6c7, kDpScripts + 0x10);
    b.u16(0x6c9, kDpLinkList);
    b.u16(0x6cb, kDpScripts + 0x20);
    b.u16(0x6cd, kDpScripts + 0x30);
    b.u16(0x6cf, kDpScripts + 0x40);
    b.u8(0x6d1, 0);
    for (uint32_t n = 0; n < 5; ++n) zm_reg(b, kDpScripts + 0x10 * n, kDpScriptReg + 4 * n, 0xd0 + n);
    // Link-compare list (0x30 form), highest rate first; its scripts at 0x800 + 0x10 i write kDpScriptReg + 0x40 + 4 i.
    const uint8_t rates[4] = {0x1e, 0x14, 0x0a, 0x06};
    for (uint32_t i = 0; i < 4; ++i) {
      b.u8(kDpLinkList + 3 * i, rates[i]);
      b.u16(kDpLinkList + 3 * i + 1, static_cast<uint16_t>(kLinkScripts + 0x10 * i));
    }
    for (uint32_t i = 0; i < 4; ++i) zm_reg(b, kLinkScripts + 0x10 * i, kDpScriptReg + 0x40 + 4 * i, 0xe0 + i);
    b.u8(kDpRateList, 0x14);
    b.u16(kDpRateList + 1, kLinkScripts);
    b.u8(kDpRateList + 3, 0x0a);
    b.u16(kDpRateList + 4, kLinkScripts + 0x10);
  }
  b.fix_checksum(0, kVbiosBytes, kVbiosBytes - 1);
  return b.rom;
}

}  // namespace nvturingtest
