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

// A synthetic Maxwell / Pascal display VBIOS, laid out from VideoBios.md section 6 ("DCB: display configuration block", the connector,
// GPIO and I2C (CCB) tables) with the VideoBios unit's low-level builder (tests/FakeNvVbiosImage.hpp, read only):
//
//   DCB 4.1 (0x41, header 0x17 bytes, signature 0x4edcbdcb at +6), pointer at ROM 0x36, with
//     output 0: TMDS on SOR 0 (OR mask 1, link A), heads 0-3, I2C index 0, connector 0, HDMI allowed;
//     output 1: DisplayPort on SOR 1 (OR mask 2, link A), heads 0-3, I2C index 1, connector 1, 4 lanes at 5.4 Gb/s;
//     the end entry (type 0xe);
//   CCB 4.1 (PMGR entries): 0 = I2C port 0 with no AUX, 1 = I2C port 1 sharing its pad with AUX port 1; primary and secondary 0;
//   GPIO 4.1 (6-byte header, 5-byte entries): line 3 = function 0x07 (hot plug A), line 4 = function 0x08 (hot plug B), both inputs
//     (log[0] = 2, log[1] = 3), and an unused entry (function 0xff);
//   connector table 0x40: 0 = DVI-D (0x31) with hot plug A, 1 = DisplayPort (0x46) at location 1 with hot plug B.
//
// The image is one PCI expansion ROM image of 32 KiB with a BIT header (no tokens) at 0x100, checksummed. The device id is the PCIR's.
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeNvVbiosImage.hpp"

namespace nvmtest {

inline constexpr uint32_t kDisplayVbiosBytes = 0x8000;
inline constexpr uint32_t kDisplayDcb = 0x400, kDisplayCcb = 0x480, kDisplayGpio = 0x4c0, kDisplayConnectors = 0x500;
inline constexpr uint8_t kHotplugLineA = 3, kHotplugLineB = 4;

struct DisplayVbiosOptions {
  bool dcb = true;              // false: ROM 0x36 = 0 (no DCB)
  bool connectors = true;       // false: DCB +0x14 = 0
  uint8_t dcb_version = 0x41;
};

inline std::vector<uint8_t> display_vbios(uint16_t device, const DisplayVbiosOptions& options = {}) {
  nvvbiostest::VbiosBuilder b(kDisplayVbiosBytes);
  b.image(0, kDisplayVbiosBytes / 512, 0x00, true, 0x40, device);
  b.bit(0x100, {});
  if (options.dcb) {
    b.u16(0x36, kDisplayDcb);
    // DCB header: version, header length, entry count, entry length; +4 CCB; +6 signature; +0x0a GPIO; +0x14 connector table.
    b.bytes(kDisplayDcb, {options.dcb_version, 0x17, 3, 8});
    b.u16(kDisplayDcb + 0x04, kDisplayCcb);
    b.u32(kDisplayDcb + 0x06, 0x4edcbdcbu);
    b.u16(kDisplayDcb + 0x0a, kDisplayGpio);
    b.u16(kDisplayDcb + 0x14, options.connectors ? kDisplayConnectors : 0);
    const uint32_t e = kDisplayDcb + 0x17;
    // Word 0: type 3:0, I2C 7:4, heads 11:8, connector 15:12, bus 19:16, location 21:20, OR mask 27:24.
    b.u32(e + 0, 0x2u | 0x0u << 4 | 0xfu << 8 | 0u << 12 | 0u << 16 | 1u << 24);
    b.u32(e + 4, 1u << 4 | 1u << 17);   // link A, HDMI allowed
    b.u32(e + 8, 0x6u | 0x1u << 4 | 0xfu << 8 | 1u << 12 | 1u << 16 | 2u << 24);
    b.u32(e + 12, 1u << 4 | 2u << 21 | 4u << 24);   // link A, 5.4 Gb/s, 4 lanes
    b.u32(e + 16, 0x0000000eu);
    b.u32(e + 20, 0);
    // CCB 4.1: version, header length 6, count, entry length 4, +4 primary, +5 secondary; PMGR entries I2C 4:0, AUX 9:5 (0x1f none).
    b.bytes(kDisplayCcb, {0x41, 6, 2, 4, 0, 0});
    b.u32(kDisplayCcb + 6, 0u | 0x1fu << 5);
    b.u32(kDisplayCcb + 10, 1u | 1u << 5);
    // GPIO 4.1: version, header length 6, count, entry length 5, +4 external GPIO table (none).
    b.bytes(kDisplayGpio, {0x41, 6, 3, 5, 0, 0});
    const uint32_t g = kDisplayGpio + 6;
    b.u32(g + 0, kHotplugLineA | 0x07u << 8);
    b.u8(g + 4, 2u << 4 | 3u << 6);
    b.u32(g + 5, kHotplugLineB | 0x08u << 8);
    b.u8(g + 9, 2u << 4 | 3u << 6);
    b.u32(g + 10, 0x0000ff00u);
    b.u8(g + 14, 0);
    // Connector table 0x40: version, header length 5, count, entry length 4, platform 0.
    b.bytes(kDisplayConnectors, {0x40, 5, 2, 4, 0});
    b.u32(kDisplayConnectors + 5, 0x31u | 0u << 8 | 1u << 12);
    b.u32(kDisplayConnectors + 9, 0x46u | 1u << 8 | 1u << 13);
  }
  b.fix_checksum(0, kDisplayVbiosBytes, kDisplayVbiosBytes - 1);
  return b.rom;
}

}  // namespace nvmtest
