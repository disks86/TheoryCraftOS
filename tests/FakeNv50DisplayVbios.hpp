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

// A synthetic NV50-family VBIOS with the display tables, laid out byte by byte from docs/Hardware/Nvidia/VideoBios.md section 6 (DCB 4.0,
// CCB 4.0, GPIO 4.0, connector table 4.0) and section 12 (IED table 2.1 of BIT 'U', PLL limits 0x40 of BIT 'C' v1, LVDS 0x40 of BIT 'L',
// DAC load of BIT 'i' +13), for the Nv50 display tests. Not checked against a real board (none was available).
//
// The board: DCB output 0 TMDS on SOR 0 (HDMI allowed, CCB 0, connector 0 HDMI-A with hot-plug A), 1 a CRT on DAC 0 (CCB 1, connector 1
// VGA, 400 MHz), 2 an unused entry (type 0xf, skipped), 3 LVDS on SOR 1 (connector 2), then the end entry. Every IED script is a ZM_REG
// (0x7a) to a scratch register with an address modifier and DONE (0x71), so that a test sees which script ran and with which head (bit 31:
// + head x 0x800) or OR (bit 30: + OR x 0x800). The GPIO table puts HPD A on line 3 and PANEL_POWER on line 5.
#pragma once
#include <stdint.h>
#include "FakeNvVbiosImage.hpp"

namespace nv50test {

struct Nv50DisplayVbios {
  static constexpr uint32_t kSize = 0x4000;
  static constexpr uint32_t kBit = 0x100;
  static constexpr uint32_t kTokI = 0x200, kTokC = 0x220, kTokL = 0x230, kTokU = 0x240;
  static constexpr uint32_t kDcb = 0x1000, kCcb = 0x1100, kGpio = 0x1200, kConnectors = 0x1300;
  static constexpr uint32_t kIed = 0x1400, kIedTmds = 0x1420, kClock0 = 0x1440, kClock1 = 0x1450;
  static constexpr uint32_t kIedScripts = 0x1500;   // init, off1, off2, on2 high, on2 low, on3: 0x10 apart
  static constexpr uint32_t kDac = 0x1800, kPll = 0x1900, kPllBlock = 0x1940, kLvds = 0x1a00;
  static constexpr uint32_t kVpll0 = 0x614100, kVpll1 = 0x614900;
  static constexpr uint32_t kIedReg = 0x00c200;   // the scratch registers the IED scripts write
  static constexpr uint8_t kHpdLine = 3, kPanelPowerLine = 5;

  static constexpr uint32_t ied_script(uint32_t n) { return kIedScripts + 0x10 * n; }

  Nv50DisplayVbios() : b(kSize) {
    b.image(0, kSize / 512, 0x00, true);
    b.u16(0x36, kDcb);
    b.bit(kBit, {{'i', 0, 15, kTokI}, {'C', 1, 10, kTokC}, {'L', 1, 2, kTokL}, {'U', 1, 5, kTokU}});
    // 'i': version 60.84.10.00.01 (+3 major, +2 chip, +1 minor, +0 micro, +4 patch), +13 the DAC load table.
    b.bytes(kTokI, {0x00, 0x10, 0x84, 0x60, 0x01});
    b.u16(kTokI + 13, kDac);
    b.u16(kTokC + 8, kPll);   // 'C' v1: the PLL limits pointer at +8
    b.u16(kTokL, kLvds);
    b.u16(kTokU, kIed);

    // DCB 4.0: header 0x1b bytes, five 8-byte entries.
    b.bytes(kDcb, {0x40, 0x1b, 5, 8});
    b.u16(kDcb + 0x04, kCcb);
    b.u32(kDcb + 0x06, 0x4edcbdcb);
    b.u16(kDcb + 0x0a, kGpio);
    b.u16(kDcb + 0x14, kConnectors);
    const uint32_t e = kDcb + 0x1b;
    entry(e + 0x00, 0x2u | 0x0u << 4 | 0x3u << 8 | 0u << 12 | 0x1u << 24, 1u << 4 | 1u << 17);   // TMDS, SOR 0, heads 0-1, HDMI
    entry(e + 0x08, 0x0u | 0x1u << 4 | 0x3u << 8 | 1u << 12 | 0x1u << 24, 40);                   // CRT, DAC 0, 400 MHz
    entry(e + 0x10, 0xfu | 0x2u << 4 | 0x3u << 8, 0);                                             // unused
    entry(e + 0x18, 0x3u | 0xfu << 4 | 0x3u << 8 | 2u << 12 | 0x2u << 24, 0x1u | 1u << 4);        // LVDS, SOR 1 (straps)
    entry(e + 0x20, 0xeu, 0);                                                                     // end

    // CCB 4.0: header 5 (primary 0, secondary 1), two 4-byte entries.
    b.bytes(kCcb, {0x40, 5, 2, 4, 0x10});
    b.u32(kCcb + 5 + 0, 0x05000000);   // NVIO bit-bang, port 0
    b.u32(kCcb + 5 + 4, 0x05000001);   // NVIO bit-bang, port 1

    // GPIO 4.0: header 4, three u32 entries.
    b.bytes(kGpio, {0x40, 4, 3, 4});
    b.u32(kGpio + 4 + 0, kHpdLine | 0x07u << 8 | 2u << 27 | 2u << 29);                          // HPD A, input
    b.u32(kGpio + 4 + 4, kPanelPowerLine | 0x01u << 8 | 0u << 27 | 1u << 29 | 1u << 24);        // PANEL_POWER, on at reset
    b.u32(kGpio + 4 + 8, 0x00u | 0xffu << 8);                                                   // unused

    // Connector table 4.0: header 5, three 4-byte entries.
    b.bytes(kConnectors, {0x40, 5, 3, 4, 0});
    b.u32(kConnectors + 5 + 0, 0x61u | 1u << 12);   // HDMI-A, hot-plug A
    b.u32(kConnectors + 5 + 4, 0x00u);              // VGA
    b.u32(kConnectors + 5 + 8, 0x40u);              // LVDS

    // IED table 2.1: header 5, 2-byte entries, one of them, output headers of 0x0c bytes.
    b.bytes(kIed, {0x21, 5, 2, 1, 0x0c});
    b.u16(kIed + 5, kIedTmds);
    // TMDS on SOR 0: type 0x0002, mask heads 0x3 | link A (1 << 6) | OR 1; two configurations.
    b.u16(kIedTmds + 0, 0x0002);
    b.u16(kIedTmds + 2, 0x0341);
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
    zm_reg(ied_script(0), 0x40000000u | kIedReg, 0xa0);          // init: OR
    zm_reg(ied_script(1), 0x40000000u | (kIedReg + 4), 0xa1);    // off 1: OR
    zm_reg(ied_script(2), 0x80000000u | (kIedReg + 8), 0xa2);    // off 2: head
    zm_reg(ied_script(3), 0x80000000u | (kIedReg + 12), 0xb0);   // on 2 above 165 MHz: head
    zm_reg(ied_script(4), 0x80000000u | (kIedReg + 12), 0xb1);   // on 2 otherwise
    zm_reg(ied_script(5), 0x80000000u | (kIedReg + 16), 0xc0);   // on 3: head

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

  // I2 / I4 (NV50Tesla.md 15.1, 15.6; VideoBios.PerfTables.md): BIT 'P' v1 with a perf table 0x35 of three levels (core / shader /
  // memory MHz: 250 / 500 / 300, 540 / 1080 / 540, 2000 / 4000 / 540; the shader at least twice the core, as 15.1 requires), each with one 11-byte RAM configuration (timing 0, RON), the
  // timing table 0x10 of tests/Nv50RamTest.cpp (CL 9, CWL 4, WR 8), and PLL limits for NVPLL 0x4028, SPLL 0x4020 and MPLL 0x4008
  // (VCO 400 - 1400 MHz, input 1 - 400 MHz, M and N 1 - 255, P 0 - 3).
  static constexpr uint32_t kTokP = 0x260, kPerf = 0x1c00, kTiming = 0x1d00, kPllEngineBlock = 0x1960;
  static constexpr uint32_t kPerfEntry = 0x18, kPerfSub = 11, kPerfStride = kPerfEntry + kPerfSub;
  void add_performance() {
    b.bit(kBit, {{'i', 0, 15, kTokI}, {'C', 1, 10, kTokC}, {'L', 1, 2, kTokL}, {'U', 1, 5, kTokU}, {'P', 1, 0x14, kTokP}});
    b.u32(kTokP + 0x00, kPerf);
    b.u32(kTokP + 0x04, kTiming);
    b.bytes(kPerf, {0x35, 6, 3, kPerfEntry, 1, kPerfSub});
    const uint16_t clocks[3][3] = {{250, 500, 300}, {540, 1080, 540}, {2000, 4000, 540}};
    for (uint32_t i = 0; i < 3; ++i) {
      const uint32_t e = kPerf + 6 + i * kPerfStride;
      b.u8(e, static_cast<uint8_t>(0x03 + i));
      b.u16(e + 0x08, clocks[i][0]);
      b.u16(e + 0x0a, clocks[i][1]);
      b.u16(e + 0x0c, clocks[i][2]);
      b.bytes(e + kPerfEntry, {0, 0, 0, 0x10, 0, 0, 0, 0, 0, 0, 0});
    }
    b.bytes(kTiming, {0x10, 4, 1, 0x14});
    b.bytes(kTiming + 4, {8, 4, 9, 0x20, 0, 0x30, 0, 0x18, 0, 9, 9, 7, 5, 0x0b, 1, 0, 0, 0, 3, 4});
    b.u8(kPll + 3, 5);
    engine_pll_entry(kPll + 4 + 22, 0x01, 0x004028);
    engine_pll_entry(kPll + 4 + 33, 0x02, 0x004020);
    engine_pll_entry(kPll + 4 + 44, 0x04, 0x004008);
    b.u16(kPllEngineBlock + 0, 400);
    b.u16(kPllEngineBlock + 2, 1400);
    b.u16(kPllEngineBlock + 4, 1);
    b.u16(kPllEngineBlock + 6, 400);
    b.bytes(kPllEngineBlock + 8, {1, 255, 1, 255, 0, 3});
    seal();
  }
  void engine_pll_entry(uint32_t at, uint8_t type, uint32_t reg) {
    b.u8(at, type);
    b.u16(at + 1, kPllEngineBlock);
    b.u32(at + 3, reg);
    b.u16(at + 9, 27);
  }
  ConstByteView view() const { return b.view(); }

  nvvbiostest::VbiosBuilder b;
};

}  // namespace nv50test
