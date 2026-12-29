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

// A synthetic Fermi laptop VBIOS (a GF108M board) with the display tables, laid out from docs/Hardware/Nvidia/VideoBios.md section 6
// (DCB 4.0 with CCB 4.0, GPIO 4.0 and connector table 4.0) and section 12 (IED table 2.1 of BIT 'U', DP table 2.1 of BIT 'd' with its
// per-output level entries and the 10 kHz link-compare list, PLL limits 0x40 of BIT 'C' v2, LVDS 0x40 of BIT 'L', DAC load values of
// BIT 'i' +13), for the NvFermiDisplayBios tests. Not checked against a real board (none was available).
//
// The board: DCB output 0 LVDS on SOR 0 link A (straps, connector 0 LVDS); 1 an unused entry (type 0xf); 2 a CRT on DAC 0 (CCB 1, heads
// 0x7 of which GT215-style display has 0 and 1, 350 MHz, connector 1 DVI-I); 3 TMDS on SOR 1 link A (CCB 1, HDMI allowed, connector 1);
// 4 DP on SOR 2 link A (CCB 2, 2.7 Gb/s, 2 lanes, connector 2 DP); then the end entry. VPLL0 0x614100 and VPLL1 0x614900 (GT215-style
// display) in the limits table. Every script is ZM_REG (0x7a) to a scratch register with an address modifier, then DONE (0x71), so that
// a test sees which script ran with which head (bit 31: + head x 0x800), OR (bit 30: + OR x 0x800) or link (bit 29: + 0x80 for link B).
#pragma once
#include <stdint.h>
#include "FakeNvVbiosImage.hpp"

namespace nvfermitest {

struct FermiDisplayVbios {
  static constexpr uint32_t kSize = 0x4000;
  static constexpr uint32_t kBit = 0x100;
  static constexpr uint32_t kTokI = 0x200, kTokC = 0x220, kTokL = 0x230, kTokU = 0x240, kTokD = 0x250;
  static constexpr uint32_t kDcb = 0x1000, kCcb = 0x1100, kGpio = 0x1200, kConnectors = 0x1300;
  static constexpr uint32_t kIed = 0x1400, kIedTmds = 0x1420, kIedLvds = 0x1460, kClock0 = 0x1480, kClock1 = 0x1490;
  static constexpr uint32_t kIedScripts = 0x1500;   // init, off1, off2, on2 high, on2 low, on3, lvds init, bad: 0x10 apart
  static constexpr uint32_t kDp = 0x1600, kDpOutput = 0x1610, kLinkList = 0x1660, kDpScripts = 0x1680;   // 0, 1, 2, 3, 4, HBR, RBR
  static constexpr uint32_t kDac = 0x1800, kPll = 0x1900, kPllBlock = 0x1940, kLvds = 0x1a00;
  static constexpr uint32_t kVpll0 = 0x614100, kVpll1 = 0x614900;
  static constexpr uint32_t kIedReg = 0x00d000, kDpReg = 0x00d400;   // the scratch registers the scripts write
  static constexpr uint32_t kDpOutputHeader = 0x12, kDpLevelLength = 5;

  static constexpr uint32_t ied_script(uint32_t n) { return kIedScripts + 0x10 * n; }
  static constexpr uint32_t dp_script(uint32_t n) { return kDpScripts + 0x10 * n; }

  FermiDisplayVbios() : b(kSize) {
    b.image(0, kSize / 512, 0x00, true);
    b.u16(0x36, kDcb);
    b.bit(kBit, {{'i', 0, 15, kTokI}, {'C', 2, 4, kTokC}, {'L', 1, 2, kTokL}, {'U', 1, 5, kTokU}, {'d', 1, 2, kTokD}});
    // 'i': version 70.08.21.00.02 (+3 major, +2 chip, +1 minor, +0 micro, +4 patch), +13 the DAC load table.
    b.bytes(kTokI, {0x00, 0x21, 0xc1, 0x70, 0x02});
    b.u16(kTokI + 13, kDac);
    b.u32(kTokC, kPll);
    b.u16(kTokL, kLvds);
    b.u16(kTokU, kIed);
    b.u16(kTokD, kDp);

    // DCB 4.0: header 0x1b bytes, six 8-byte entries.
    b.bytes(kDcb, {0x40, 0x1b, 6, 8});
    b.u16(kDcb + 0x04, kCcb);
    b.u32(kDcb + 0x06, 0x4edcbdcb);
    b.u16(kDcb + 0x0a, kGpio);
    b.u16(kDcb + 0x14, kConnectors);
    const uint32_t e = kDcb + 0x1b;
    entry(e + 0x00, 0x3u | 0xfu << 4 | 0x3u << 8 | 0u << 12 | 0x1u << 24, 0x1u | 1u << 4);                        // LVDS, SOR 0, straps
    entry(e + 0x08, 0xfu | 0x1u << 4 | 0x3u << 8, 0);                                                              // unused
    entry(e + 0x10, 0x0u | 0x1u << 4 | 0x7u << 8 | 1u << 12 | 0x1u << 24, 35);                                    // CRT, DAC 0
    entry(e + 0x18, 0x2u | 0x1u << 4 | 0x3u << 8 | 1u << 12 | 0x2u << 24, 1u << 4 | 1u << 17);                    // TMDS, SOR 1
    entry(e + 0x20, 0x6u | 0x2u << 4 | 0x3u << 8 | 2u << 12 | 0x4u << 24, 1u << 4 | 1u << 21 | 0x2u << 24);       // DP, SOR 2
    entry(e + 0x28, 0xeu, 0);                                                                                      // end

    // CCB 4.0: header 5 (primary 1, secondary 0), three 4-byte entries.
    b.bytes(kCcb, {0x40, 5, 3, 4, 0x01});
    b.u32(kCcb + 5 + 0, 0x05000000);   // NVIO bit-bang, port 0
    b.u32(kCcb + 5 + 4, 0x05000001);   // NVIO bit-bang, port 1
    b.u32(kCcb + 5 + 8, 0x06000502);   // NVIO AUX, port 2, sharing the pad with I2C port 2

    // GPIO 4.0: header 4, three u32 entries.
    b.bytes(kGpio, {0x40, 4, 3, 4});
    b.u32(kGpio + 4 + 0, 8u | 0x01u << 8 | 0u << 27 | 1u << 29 | 1u << 24);   // PANEL_POWER on line 8, on at reset
    b.u32(kGpio + 4 + 4, 11u | 0x07u << 8 | 2u << 27 | 2u << 29 | 1u << 26);   // HPD A on line 11, input, unk1
    b.u32(kGpio + 4 + 8, 0x00u | 0xffu << 8);                                 // unused

    // Connector table 4.0: header 5, three 4-byte entries.
    b.bytes(kConnectors, {0x40, 5, 3, 4, 0x10});
    b.u32(kConnectors + 5 + 0, 0x40u);              // LVDS
    b.u32(kConnectors + 5 + 4, 0x30u | 1u << 12);   // DVI-I, hot-plug A
    b.u32(kConnectors + 5 + 8, 0x46u | 1u << 13);   // DP, hot-plug B

    // IED table 2.1: header 5, 2-byte entries, two of them, output headers of 0x0c bytes.
    b.bytes(kIed, {0x21, 5, 2, 2, 0x0c});
    b.u16(kIed + 5, kIedTmds);
    b.u16(kIed + 7, kIedLvds);
    // TMDS on SOR 1: type 0x0002, mask heads 0x3 | link A (1 << 6) | OR 2; two configurations.
    b.u16(kIedTmds + 0, 0x0002);
    b.u16(kIedTmds + 2, 0x0342);
    b.bytes(kIedTmds + 4, {0x00, 2});
    b.u16(kIedTmds + 6, ied_script(0));
    b.u16(kIedTmds + 8, ied_script(1));
    b.u16(kIedTmds + 10, ied_script(2));
    b.bytes(kIedTmds + 12, {0x01, 0x00});   // TMDS A, single link
    b.u16(kIedTmds + 14, kClock0);
    b.u16(kIedTmds + 16, kClock1);
    b.bytes(kIedTmds + 18, {0x05, 0x01});   // dual TMDS: no lists
    b.u16(kIedTmds + 20, 0);
    b.u16(kIedTmds + 22, 0);
    b.u16(kClock0 + 0, 16500);              // 165 MHz
    b.u16(kClock0 + 2, ied_script(3));
    b.u16(kClock0 + 4, 0);
    b.u16(kClock0 + 6, ied_script(4));
    b.u16(kClock1 + 0, 0);
    b.u16(kClock1 + 2, ied_script(5));
    // LVDS on SOR 0: init script 6 (which fails on a bad opcode when script 7 is patched in), one 24-bit configuration.
    b.u16(kIedLvds + 0, 0x0003);
    b.u16(kIedLvds + 2, 0x0341);
    b.bytes(kIedLvds + 4, {0x00, 1});
    b.u16(kIedLvds + 6, ied_script(6));
    b.u16(kIedLvds + 8, ied_script(7));
    b.bytes(kIedLvds + 12, {0x00, 0x02});   // LVDS, 24-bit
    zm_reg(ied_script(0), 0x40000000u | kIedReg, 0xa0);         // init: OR
    zm_reg(ied_script(1), 0x40000000u | (kIedReg + 4), 0xa1);   // off 1: OR
    zm_reg(ied_script(2), 0x80000000u | (kIedReg + 8), 0xa2);   // off 2: head
    zm_reg(ied_script(3), 0x80000000u | (kIedReg + 12), 0xb0);  // on 2 above 165 MHz: head
    zm_reg(ied_script(4), 0x80000000u | (kIedReg + 12), 0xb1);  // on 2 otherwise
    zm_reg(ied_script(5), 0x20000000u | (kIedReg + 16), 0xc0);  // on 3: link
    zm_reg(ied_script(6), kIedReg + 20, 0xe0);                  // LVDS init
    b.u8(ied_script(7), 0xfe);                                  // LVDS off 1: an opcode the specification does not define

    // DP table 2.1: header 6, 2-byte entries, one; output headers 0x12 bytes, level entries 5 bytes (three after the output's header).
    b.bytes(kDp, {0x21, 6, 2, 1, kDpOutputHeader, kDpLevelLength});
    b.u16(kDp + 6, kDpOutput);
    b.u16(kDpOutput + 0, 0x0006);
    b.u16(kDpOutput + 2, 0x0344);
    b.bytes(kDpOutput + 4, {3, 0x02});   // three levels, SPPLL1
    b.u16(kDpOutput + 0x06, dp_script(0));
    b.u16(kDpOutput + 0x08, dp_script(1));
    b.u16(kDpOutput + 0x0a, kLinkList);
    b.u16(kDpOutput + 0x0c, dp_script(2));
    b.u16(kDpOutput + 0x0e, dp_script(3));
    b.u16(kDpOutput + 0x10, dp_script(4));
    const uint32_t levels = kDpOutput + kDpOutputHeader;
    b.bytes(levels + 0, {0, 0, 0x11, 0x00, 2});    // (vs 0, pe 0)
    b.bytes(levels + 5, {1, 1, 0x20, 0x06, 4});    // (vs 1, pe 1)
    b.bytes(levels + 10, {0, 3, 0x22, 0x11, 4});   // (vs 0, pe 3)
    b.u16(kLinkList + 0, 27000);                   // HBR (bw 0x0a x 2700)
    b.u16(kLinkList + 2, dp_script(5));
    b.u16(kLinkList + 4, 16200);                   // RBR
    b.u16(kLinkList + 6, dp_script(6));
    for (uint32_t n = 0; n < 7; ++n) zm_reg(dp_script(n), 0x40000000u | (kDpReg + 4 * n), 0xd0 + n);   // OR modifier

    // DAC load: version 0x10, header 2, then the DAC and TV-DAC values.
    b.bytes(kDac, {0x10, 2});
    b.u32(kDac + 2, 0x154);
    b.u32(kDac + 6, 0x9c);

    // PLL limits 0x40: header 4, 11-byte entries, VPLL0 and VPLL1 sharing one block; reference 27 MHz.
    b.bytes(kPll, {0x40, 4, 11, 2});
    pll_entry(kPll + 4, 0x80, kVpll0);
    pll_entry(kPll + 4 + 11, 0x81, kVpll1);
    b.u16(kPllBlock + 0, 400);    // VCO 400 - 1600 MHz
    b.u16(kPllBlock + 2, 1600);
    b.u16(kPllBlock + 4, 13);     // input 13 - 27 MHz
    b.u16(kPllBlock + 6, 27);
    b.bytes(kPllBlock + 8, {1, 255, 8, 255, 1, 63});   // M 1 - 255, N 8 - 255, P 1 - 63

    // LVDS 0x40: header 7, 1-byte records; transition clock 100 MHz; record 2 single link 24-bit, record 3 dual link 24-bit.
    b.bytes(kLvds, {0x40, 7, 1, 0, 0});
    b.u16(kLvds + 5, 10000);
    b.bytes(kLvds + 7, {0x00, 0x01, 0x02, 0x03});
    seal();
  }

  void entry(uint32_t at, uint32_t conn, uint32_t conf) {
    b.u32(at, conn);
    b.u32(at + 4, conf);
  }
  void zm_reg(uint32_t at, uint32_t reg, uint32_t value) {
    b.u8(at, 0x7a);
    b.u32(at + 1, reg);
    b.u32(at + 5, value);
    b.u8(at + 9, 0x71);
  }
  void pll_entry(uint32_t at, uint8_t type, uint32_t reg) {
    b.u8(at, type);
    b.u16(at + 1, kPllBlock);
    b.u32(at + 3, reg);
    b.u16(at + 9, 27);   // reference clock, MHz
  }
  void seal() { b.fix_checksum(0, kSize, kSize - 1); }
  ConstByteView view() const { return b.view(); }

  nvvbiostest::VbiosBuilder b;
};

}  // namespace nvfermitest
