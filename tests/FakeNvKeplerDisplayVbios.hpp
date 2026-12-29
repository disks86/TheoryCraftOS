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

// A synthetic Kepler VBIOS with the display tables, laid out byte by byte from docs/Hardware/Nvidia/VideoBios.md section 6 (DCB 4.0, CCB
// 4.0, GPIO 4.0, connector table 4.0) and section 12 (IED table 2.1 of BIT 'U', DP table 4.0 of BIT 'd', PLL limits 0x40 of BIT 'C' v2,
// LVDS 0x40 of BIT 'L', DAC load of BIT 'i' +13), for the NvKeplerDisplayBios tests. Not checked against a real board (none was
// available).
//
// The board: DCB output 0 TMDS on SOR 0 (HDMI allowed, CCB 0, connector 0 HDMI-A), 1 DP on SOR 1 link A (CCB 1, connector 1 eDP, 2.7
// Gb/s, 4 lanes), 2 an unused entry (type 0xf, skipped), 3 a CRT on DAC 0 (400 MHz), 4 LVDS on SOR 2 (straps), then the end entry.
// Every script is a ZM_REG (0x7a) to a scratch register with an address modifier and DONE (0x71), so that a test sees which script ran
// and with which head (bit 31: + head x 0x800), OR (bit 30: + OR x 0x800) or link (bit 29: + 0x80 for link B).
#pragma once
#include <stdint.h>
#include "FakeNvVbiosImage.hpp"

namespace nvktest {

struct KeplerDisplayVbios {
  static constexpr uint32_t kSize = 0x4000;
  static constexpr uint32_t kBit = 0x100;
  static constexpr uint32_t kTokI = 0x200, kTokC = 0x220, kTokL = 0x230, kTokU = 0x240, kTokD = 0x250;
  static constexpr uint32_t kDcb = 0x1000, kCcb = 0x1100, kGpio = 0x1200, kConnectors = 0x1300;
  static constexpr uint32_t kIed = 0x1400, kIedTmds = 0x1420, kIedDp = 0x1460, kClock0 = 0x1440, kClock1 = 0x1450;
  static constexpr uint32_t kIedScripts = 0x1500;   // init, off1, off2, on2 high, on2 low, on3: 0x10 apart
  static constexpr uint32_t kDp = 0x1600, kDpOutput = 0x1700, kLinkList = 0x1740, kDpScripts = 0x1760;   // 0x10 apart: 0, 1, 2, 3, 4, rate 5.4, rate 2.7
  static constexpr uint32_t kDac = 0x1800, kPll = 0x1900, kPllBlock = 0x1940, kLvds = 0x1a00;
  static constexpr uint32_t kVpll0 = 0x612050, kVpll1 = 0x612850;
  // The scratch registers the scripts write.
  static constexpr uint32_t kIedReg = 0x00c200, kDpReg = 0x00c400;
  static constexpr uint32_t kDpLevelTable = kDp + 9 + 2;   // header 9 + one 2-byte entry pointer
  static constexpr uint32_t kDpLevels = 40;

  static constexpr uint32_t ied_script(uint32_t n) { return kIedScripts + 0x10 * n; }
  static constexpr uint32_t dp_script(uint32_t n) { return kDpScripts + 0x10 * n; }

  // `memory_tables`: also BIT 'I' with one boot script, BIT 'P' v2 with a rammap 0x11 of one entry and two scripts, and BIT 'M' v2 with M0203 (strap 0: GDDR5), M0205
  // and M0209 without training entries (VideoBios.PerfTables.md; DDR3, so no training upload), so that the RAM init of 7.4 step 3.1 finds what it reads and a whole
  // device can start on the image. Off: the display tables alone (the bit-flip walk of NvKeplerDisplayBiosTest covers exactly those).
  static constexpr uint32_t kTokM = 0x260, kTokP = 0x280, kTokInit = 0x2a0, kInitScripts = 0x2200;
  static constexpr uint32_t kRammap = 0x2000, kM0203 = 0x2100, kM0205 = 0x2140, kM0209 = 0x2180;

  explicit KeplerDisplayVbios(bool memory_tables = false) : b(kSize) {
    b.image(0, kSize / 512, 0x00, true);
    b.u16(0x36, kDcb);
    if (memory_tables) {
      b.bit(kBit, {{'i', 0, 15, kTokI}, {'C', 2, 4, kTokC}, {'L', 1, 2, kTokL}, {'U', 1, 5, kTokU}, {'d', 1, 2, kTokD},
                   {'M', 2, 13, kTokM}, {'P', 2, 8, kTokP}, {'I', 1, 14, kTokInit}});
      // BIT 'I': a script table naming one boot script (a ZM_REG to a scratch register), for the devinit a resume forces.
      b.u16(kTokInit, kInitScripts);
      b.u16(kInitScripts, kInitScripts + 0x10);
      b.u16(kInitScripts + 2, 0);
      zm_reg(kInitScripts + 0x10, 0x00c040, 0x11111111);
      b.u32(kTokP, 0);          // no performance table
      b.u32(kTokP + 4, kRammap);
      b.bytes(kRammap, {0x11, 0x15, 0x14, 0x1a, 1, 1});
      b.u32(kRammap + 0x10, kRammap + 0x40);   // two scripts, each a ZM_REG to a scratch register
      b.u8(kRammap + 0x14, 2);
      for (uint32_t i = 0; i < 2; ++i) {
        b.u32(kRammap + 0x40 + 4 * i, kRammap + 0x60 + 0x10 * i);
        zm_reg(kRammap + 0x60 + 0x10 * i, 0x00c048, 0xa0 + i);
      }
      b.u16(kRammap + 0x15, 100);
      b.u16(kRammap + 0x17, 3000);
      b.u8(kTokM, 1);
      b.u16(kTokM + 1, 0);
      b.u16(kTokM + 3, kM0203);
      b.u32(kTokM + 5, kM0205);
      b.u32(kTokM + 9, kM0209);
      b.bytes(kM0203, {0x10, 7, 2, 1, 0, 0, 0});
      b.bytes(kM0203 + 7, {0x01, 0x00});        // strap 0: DDR3 (no link training), group 0
      b.bytes(kM0205, {0x10, 6, 1, 1, 1, 0});   // no training slots
      b.bytes(kM0209, {0x10, 5, 4, 8, 0});      // no training entries
    } else {
      b.bit(kBit, {{'i', 0, 15, kTokI}, {'C', 2, 4, kTokC}, {'L', 1, 2, kTokL}, {'U', 1, 5, kTokU}, {'d', 1, 2, kTokD}});
    }
    // 'i': version 80.e4.10.00.01 (+3 major, +2 chip, +1 minor, +0 micro, +4 patch), +13 the DAC load table.
    b.bytes(kTokI, {0x00, 0x10, 0xe4, 0x80, 0x01});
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
    entry(e + 0x00, 0x2u | 0x0u << 4 | 0xfu << 8 | 0u << 12 | 0x1u << 24, 1u << 4 | 1u << 17);                    // TMDS, SOR 0, HDMI
    entry(e + 0x08, 0x6u | 0x1u << 4 | 0xfu << 8 | 1u << 12 | 0x2u << 24, 1u << 4 | 1u << 21 | 0xfu << 24);       // DP, SOR 1
    entry(e + 0x10, 0xfu | 0x2u << 4 | 0x3u << 8, 0);                                                              // unused
    entry(e + 0x18, 0x0u | 0x2u << 4 | 0x3u << 8 | 2u << 12 | 0x1u << 24, 40);                                    // CRT, DAC 0, 400 MHz
    entry(e + 0x20, 0x3u | 0xfu << 4 | 0x3u << 8 | 3u << 12 | 0x4u << 24, 0x1u | 1u << 4);                         // LVDS, SOR 2
    entry(e + 0x28, 0xeu, 0);                                                                                      // end

    // CCB 4.0: header 5 (primary 0, secondary 1), three 4-byte entries.
    b.bytes(kCcb, {0x40, 5, 3, 4, 0x10});
    b.u32(kCcb + 5 + 0, 0x05000000);   // NVIO bit-bang, port 0
    b.u32(kCcb + 5 + 4, 0x06000301);   // NVIO AUX, port 1, sharing the pad with I2C port 1
    b.u32(kCcb + 5 + 8, 0x05000002);   // NVIO bit-bang, port 2

    // GPIO 4.0: header 4, three u32 entries.
    b.bytes(kGpio, {0x40, 4, 3, 4});
    b.u32(kGpio + 4 + 0, 3u | 0x07u << 8 | 2u << 27 | 2u << 29);              // HPD A on line 3, input
    b.u32(kGpio + 4 + 4, 5u | 0x01u << 8 | 0u << 27 | 1u << 29 | 1u << 24);   // PANEL_POWER on line 5, on at reset
    b.u32(kGpio + 4 + 8, 0x00u | 0xffu << 8);                                 // unused

    // Connector table 4.0: header 5, four 4-byte entries.
    b.bytes(kConnectors, {0x40, 5, 4, 4, 0});
    b.u32(kConnectors + 5 + 0, 0x61u | 1u << 12);   // HDMI-A, hot-plug A
    b.u32(kConnectors + 5 + 4, 0x47u);              // eDP
    b.u32(kConnectors + 5 + 8, 0x00u);              // VGA
    b.u32(kConnectors + 5 + 12, 0x40u);             // LVDS

    // IED table 2.1: header 5, 2-byte entries, two of them, output headers of 0x0c bytes.
    b.bytes(kIed, {0x21, 5, 2, 2, 0x0c});
    b.u16(kIed + 5, kIedTmds);
    b.u16(kIed + 7, kIedDp);
    // TMDS on SOR 0: type 0x0002, mask heads 0xf | link A (1 << 6) | OR 1; two configurations.
    b.u16(kIedTmds + 0, 0x0002);
    b.u16(kIedTmds + 2, 0x0f41);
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
    // DP on SOR 1: one configuration (DP A) without lists, no scripts.
    b.u16(kIedDp + 0, 0x0006);
    b.u16(kIedDp + 2, 0x0f42);
    b.bytes(kIedDp + 4, {0x00, 1});
    b.bytes(kIedDp + 12, {0x08, 0x00});
    zm_reg(ied_script(0), 0x40000000u | kIedReg, 0xa0);         // init: OR
    zm_reg(ied_script(1), 0x40000000u | (kIedReg + 4), 0xa1);   // off 1: OR
    zm_reg(ied_script(2), 0x80000000u | (kIedReg + 8), 0xa2);   // off 2: head
    zm_reg(ied_script(3), 0x80000000u | (kIedReg + 12), 0xb0);  // on 2 above 165 MHz: head
    zm_reg(ied_script(4), 0x80000000u | (kIedReg + 12), 0xb1);  // on 2 otherwise
    zm_reg(ied_script(5), 0x20000000u | (kIedReg + 16), 0xc0);  // on 3: link

    // DP table 4.0: header 9 (MST at +8 bit 2), 2-byte entries, one; output entries 0x13 bytes; one level table of 40 4-byte entries.
    b.bytes(kDp, {0x40, 9, 2, 1, 0x13, 1, 4, kDpLevels, 0x04});
    b.u16(kDp + 9, kDpOutput);
    for (uint32_t i = 0; i < kDpLevels; ++i) {
      b.bytes(kDpLevelTable + 4 * i, {static_cast<uint8_t>(i), static_cast<uint8_t>(0x10 + i), static_cast<uint8_t>(0x40 + i),
                                       static_cast<uint8_t>(0x80 + i)});
    }
    b.u16(kDpOutput + 0, 0x0006);
    b.u16(kDpOutput + 2, 0x0f42);
    b.u8(kDpOutput + 4, 0x01);   // SPPLL0
    b.u16(kDpOutput + 5, dp_script(0));
    b.u16(kDpOutput + 7, dp_script(1));
    b.u16(kDpOutput + 9, kLinkList);
    b.u16(kDpOutput + 0x0b, dp_script(2));
    b.u16(kDpOutput + 0x0d, dp_script(3));
    b.u16(kDpOutput + 0x0f, dp_script(4));
    b.u8(kLinkList + 0, 0x14);
    b.u16(kLinkList + 1, dp_script(5));
    b.u8(kLinkList + 3, 0x0a);
    b.u16(kLinkList + 4, dp_script(6));
    b.u8(kLinkList + 6, 0x06);
    b.u16(kLinkList + 7, 0);
    for (uint32_t n = 0; n < 7; ++n) zm_reg(dp_script(n), 0x40000000u | (kDpReg + 4 * n), 0xd0 + n);   // OR modifier

    // DAC load: version 0x10, header 2, then the DAC and TV-DAC values.
    b.bytes(kDac, {0x10, 2});
    b.u32(kDac + 2, 0x150);
    b.u32(kDac + 6, 0xa0);

    // PLL limits 0x40: header 4, 11-byte entries, VPLL0 and VPLL1 sharing one block; reference 27 MHz.
    b.bytes(kPll, {0x40, 4, 11, 2});
    pll_entry(kPll + 4, 0x80, kVpll0);
    pll_entry(kPll + 4 + 11, 0x81, kVpll1);
    b.u16(kPllBlock + 0, 1000);   // VCO 1000 - 2000 MHz
    b.u16(kPllBlock + 2, 2000);
    b.u16(kPllBlock + 4, 13);     // input 13 - 54 MHz
    b.u16(kPllBlock + 6, 54);
    b.bytes(kPllBlock + 8, {1, 13, 32, 255, 1, 31});   // M 1 - 13, N 32 - 255, P 1 - 31

    // LVDS 0x40: header 7, 1-byte records; transition clock 112 MHz; record 3 dual link and 24-bit.
    b.bytes(kLvds, {0x40, 7, 1, 0, 0});
    b.u16(kLvds + 5, 11200);
    b.bytes(kLvds + 7, {0x00, 0x01, 0x02, 0x03});
    if (memory_tables) {
      // A whole board's GPIO table is version 4.1, the form a Kepler GPIO reset takes (VideoBios.md section 6, "GPIO table": u32 with
      // line 5:0, default 7, function 15:8, then a byte with log[0] in 5:4 and log[1] in 7:6): the same three entries.
      b.bytes(kGpio, {0x41, 4, 3, 5});
      b.u32(kGpio + 4 + 0, 3u | 0x07u << 8);            // HPD A on line 3
      b.u8(kGpio + 4 + 4, 2u << 4 | 2u << 6);
      b.u32(kGpio + 4 + 5, 5u | 1u << 7 | 0x01u << 8);  // PANEL_POWER on line 5, on at reset
      b.u8(kGpio + 4 + 9, 0u << 4 | 1u << 6);
      b.u32(kGpio + 4 + 10, 0x00u | 0xffu << 8);        // unused
      b.u8(kGpio + 4 + 14, 0);
    }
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

}  // namespace nvktest
