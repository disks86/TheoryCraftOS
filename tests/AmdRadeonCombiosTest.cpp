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

// COMBIOS data tables (RadeonKmsCore/AmdRadeonCombios) against docs/Hardware/AMD/RadeonKmsCore.Combios.md sections 1 to 5 and 9 to 12:
// the table pointers (absolute, header-size limit, relative), the DDC lines of each chip class and the start-up buses, the PLL table by
// revision, the DAC/TV/panel/TMDS tables and their defaults, the panel read back from registers, the external TMDS location, the
// connector table with every per-board correction, the built-in tables, the power state, the thermal chip and the hard-coded EDID.
// Made-up images; every table also on every truncation of the image and single-bit flips (ASan watches the reads).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdRadeonCombios.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCombios.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdRadeonChip chip(Family family, uint32_t flags = flag::kPci, uint16_t device = 0x5144, uint16_t vendor = 0, uint16_t sub = 0) {
  return AmdRadeonChip(family, flags, device, vendor, sub);
}

// Pointer offsets of section 2.
constexpr uint8_t kPllInfo = 0x30, kTvInfo = 0x32, kDfpInfo = 0x34, kLcdInfo = 0x40, kMobileInfo = 0x42, kMemConfig = 0x48,
                  kHardcodedEdid = 0x4c, kConnectorInfo = 0x50, kExtTmdsInfo = 0x58, kMiscInfo = 0x5e, kCrtInfo = 0x60,
                  kIntegratedSystemInfo = 0x62, kOverdriveInfo = 0x68, kI2cInfo = 0x70;

void table_pointers() {
  CombiosRomBuilder b;
  const uint32_t pll = b.table(kPllInfo, 0x10);
  const uint32_t i2c = b.table(kI2cInfo, 0x10);
  const AmdRadeonCombios rom = b.rom(chip(Family::R100));
  CHECK(rom.valid());
  CHECK(rom.table(CombiosTable::PllInfo) == pll && rom.table(CombiosTable::I2cInfo) == i2c);
  CHECK(rom.table(CombiosTable::TvInfo) == 0);   // pointer 0
  // Section 1 step 4: a pointer at p >= header size is not read.
  b.put8(CombiosRomBuilder::kHeader + 6, 0x70);
  CHECK(b.rom(chip(Family::R100)).table(CombiosTable::I2cInfo) == 0);
  CHECK(b.rom(chip(Family::R100)).table(CombiosTable::PllInfo) == pll);
  b.put8(CombiosRomBuilder::kHeader + 6, CombiosRomBuilder::kHeaderSize);
  // A pointer outside the image.
  b.put16(CombiosRomBuilder::kHeader + kPllInfo, 0xfff0);
  CHECK(b.rom(chip(Family::R100)).table(CombiosTable::PllInfo) == 0);
  // Header outside the image, or zero.
  CHECK(!AmdRadeonCombios(b.view(), 0x3000, chip(Family::R100)).valid());
  CHECK(!AmdRadeonCombios(b.view(), 0, chip(Family::R100)).valid());
  CHECK(AmdRadeonCombios(b.view(), 0x3000, chip(Family::R100)).table(CombiosTable::PllInfo) == 0);
  CHECK(strcmp(combios_table_name(CombiosTable::HardcodedEdid), "HARDCODED_EDID") == 0);
  CHECK(strcmp(combios_table_name(CombiosTable::TmdsPowerOff), "TMDS_POWER_OFF") == 0);

  // Relative tables through MISC_INFO: revision 0 none, 1 the three, 2 also ASIC_INIT_5.
  CombiosRomBuilder r;
  const uint32_t misc = r.table(kMiscInfo, 0x10);
  const uint32_t init3 = r.reserve(4), init4 = r.reserve(4), detected = r.reserve(8), init5 = r.reserve(4);
  r.put16(misc + 3, init3);
  r.put16(misc + 5, init4);
  r.put16(misc + 7, detected);
  r.put16(misc + 9, init5);
  CHECK(r.rom(chip(Family::R100)).table(CombiosTable::AsicInit3) == 0);
  r.put8(misc, 1);
  {
    const AmdRadeonCombios rom1 = r.rom(chip(Family::R100));
    CHECK(rom1.table(CombiosTable::AsicInit3) == init3 && rom1.table(CombiosTable::AsicInit4) == init4);
    CHECK(rom1.table(CombiosTable::DetectedMem) == detected && rom1.table(CombiosTable::AsicInit5) == 0);
  }
  r.put8(misc, 2);
  CHECK(r.rom(chip(Family::R100)).table(CombiosTable::AsicInit5) == init5);
  r.put8(misc, 3);
  CHECK(r.rom(chip(Family::R100)).table(CombiosTable::AsicInit5) == 0 && r.rom(chip(Family::R100)).table(CombiosTable::AsicInit3) == init3);

  // RAM_RESET: past the NUL-terminated string at MEM_CONFIG, then 2 more bytes.
  const uint32_t mem = r.table(kMemConfig, 0x10);
  r.put(mem, {'D', 'D', 'R', 0});
  CHECK(r.rom(chip(Family::R100)).table(CombiosTable::RamReset) == mem + 4 + 2);
  // Through MOBILE_INFO and TMDS_POWER.
  const uint32_t mobile = r.table(kMobileInfo, 0x20);
  const uint32_t pp = r.reserve(0x20), gpio = r.reserve(4), lcd_ddc = r.reserve(0x10), power = r.reserve(8), on = r.reserve(8), off = r.reserve(8);
  r.put16(mobile + 0x11, pp);
  r.put16(mobile + 0x13, gpio);
  r.put16(mobile + 0x15, lcd_ddc);
  r.put16(mobile + 0x17, power);
  r.put16(power + 2, on);
  r.put16(power + 4, off);
  const AmdRadeonCombios rel = r.rom(chip(Family::R100));
  CHECK(rel.table(CombiosTable::Powerplay) == pp && rel.table(CombiosTable::Gpio) == gpio && rel.table(CombiosTable::LcdDdcInfo) == lcd_ddc);
  CHECK(rel.table(CombiosTable::TmdsPower) == power && rel.table(CombiosTable::TmdsPowerOn) == on && rel.table(CombiosTable::TmdsPowerOff) == off);

  // A MEM_CONFIG string that never ends: no RAM_RESET, no read past the end.
  CombiosRomBuilder s(0x300);
  const uint32_t m = s.table(kMemConfig, 0x10);
  for (uint32_t i = m; i < 0x300; ++i) s.put8(i, 'x');
  CHECK(s.rom(chip(Family::R100)).table(CombiosTable::RamReset) == 0);
}

void ddc_lines() {
  // Section 3: the GPIO register of each line, by chip.
  const auto reg = [](Family f, DdcLine line) { return AmdRadeonCombios::ddc_bus_of(chip(f), line).a_reg; };
  CHECK(reg(Family::R100, DdcLine::Dvi) == 0x64 && reg(Family::R100, DdcLine::Vga) == 0x60);
  CHECK(reg(Family::R100, DdcLine::Monid) == 0x68 && reg(Family::R100, DdcLine::Crt2) == 0x6c);
  CHECK(reg(Family::R200, DdcLine::Crt2) == 0x64 && reg(Family::R300, DdcLine::Crt2) == 0x64 && reg(Family::R350, DdcLine::Crt2) == 0x64);
  CHECK(reg(Family::RV350, DdcLine::Crt2) == 0x68 && reg(Family::R420, DdcLine::Crt2) == 0x68 && reg(Family::RS300, DdcLine::Crt2) == 0x68);
  CHECK(reg(Family::RV280, DdcLine::Crt2) == 0x6c);
  CHECK(reg(Family::R300, DdcLine::Monid) == 0x64);
  CHECK(AmdRadeonCombios::ddc_bus_of(chip(Family::R300), DdcLine::Monid).id == 2);   // the id becomes DVI
  CHECK(AmdRadeonCombios::ddc_bus_of(chip(Family::RV250), DdcLine::Monid).id == 1);
  const CombiosI2cBus vga = AmdRadeonCombios::ddc_bus_of(chip(Family::R100), DdcLine::Vga);
  CHECK(vga.kind == CombiosI2cBus::Kind::Gpio && vga.mask_reg == 0x60 && vga.en_reg == 0x60 && vga.y_reg == 0x60);
  CHECK(vga.a_clk == 0x2 && vga.a_data == 0x1 && vga.y_clk == 0x200 && vga.y_data == 0x100);
  CHECK(vga.en_clk == 0x20000 && vga.en_data == 0x10000 && vga.mask_clk == 0x2000000 && vga.mask_data == 0x1000000);
  const CombiosI2cBus pad = AmdRadeonCombios::ddc_bus_of(chip(Family::RS400), DdcLine::Monid);
  CHECK(pad.mask_reg == 0x198 && pad.a_reg == 0x19c && pad.en_reg == 0x1a0 && pad.y_reg == 0x1a4);
  CHECK(pad.a_clk == 0x2000 && pad.a_data == 0x80 && pad.y_clk == 0x2000 && pad.mask_data == 0x80);
  const CombiosI2cBus md = AmdRadeonCombios::ddc_bus_of(chip(Family::R100), DdcLine::Gpio, 0x10, 0x20);
  CHECK(md.mask_reg == 0x1a8 && md.a_reg == 0x1ac && md.en_reg == 0x1b0 && md.y_reg == 0x1b4 && md.en_clk == 0x10 && md.en_data == 0x20);
  CHECK(!AmdRadeonCombios::ddc_bus_of(chip(Family::R100), DdcLine::None).valid());
  CHECK(!AmdRadeonCombios::ddc_bus_of(chip(Family::R100), static_cast<DdcLine>(9)).valid());
  CHECK(AmdRadeonCombios::mm_engine_bus().kind == CombiosI2cBus::Kind::MmEngine && AmdRadeonCombios::mm_engine_bus().id == 0xa0);

  // I2C_INFO: block count at +2, 5-byte blocks at +3, block id 136 gives the GPIOPAD bus.
  CombiosRomBuilder b;
  const uint32_t info = b.table(kI2cInfo, 0x20);
  b.put8(info + 2, 2);
  b.put(info + 3, {0x10, 0, 0, 1, 2});
  b.put(info + 8, {136, 0, 0, 12, 9});
  const CombiosI2cBus i2c = b.rom(chip(Family::RS480)).i2c_info_bus();
  CHECK(i2c.valid() && i2c.a_reg == 0x19c && i2c.a_clk == (1u << 12) && i2c.a_data == (1u << 9) && i2c.mask_clk == (1u << 12));
  b.put8(info + 11, 40);   // a bit no register has
  CHECK(!b.rom(chip(Family::RS480)).i2c_info_bus().valid());
  b.put8(info + 2, 50);    // blocks past the end of the image: no bus, no read outside
  CHECK(!CombiosRomBuilder(0x300).rom(chip(Family::R100)).i2c_info_bus().valid());

  // Start-up buses.
  b.put8(info + 2, 2);
  b.put8(info + 11, 12);
  CombiosI2cBus buses[6];
  uint32_t n = b.rom(chip(Family::R300)).startup_buses(buses);
  CHECK(n == 3 && buses[0].a_reg == 0x64 && buses[1].a_reg == 0x60 && buses[2].kind == CombiosI2cBus::Kind::MmEngine);
  n = b.rom(chip(Family::RS480)).startup_buses(buses);
  CHECK(n == 5 && buses[3].a_reg == 0x68 && buses[3].id == 4 && buses[4].a_reg == 0x19c);
  n = b.rom(chip(Family::R420)).startup_buses(buses);
  CHECK(n == 4 && buses[3].a_reg == 0x68 && buses[3].id == 1);
  n = b.rom(chip(Family::R200)).startup_buses(buses);
  CHECK(n == 4 && buses[3].a_reg == 0x68);
  n = b.rom(chip(Family::RV100)).startup_buses(buses);
  CHECK(n == 5 && buses[3].a_reg == 0x68 && buses[4].a_reg == 0x6c);
  n = b.rom(chip(Family::RV250)).startup_buses(buses);
  CHECK(n == 5 && buses[4].a_reg == 0x6c);
}

void clock_info() {
  CombiosRomBuilder b;
  const uint32_t pll = b.table(kPllInfo, 0x70);
  b.put8(pll, 9);
  b.put16(pll + 0x08, 0);        // memory clock 0: 200 MHz
  b.put16(pll + 0x0a, 16600);
  b.put16(pll + 0x0e, 2700);
  b.put16(pll + 0x10, 12);
  b.put32(pll + 0x12, 12500);
  b.put32(pll + 0x16, 35000);
  b.put16(pll + 0x1a, 2700);
  b.put16(pll + 0x1c, 13);
  b.put32(pll + 0x1e, 10000);
  b.put32(pll + 0x22, 40000);
  b.put16(pll + 0x26, 2700);
  b.put16(pll + 0x28, 14);
  b.put32(pll + 0x2a, 11000);
  b.put32(pll + 0x2e, 41000);
  b.put32(pll + 0x36, 100);
  b.put32(pll + 0x3a, 1350);
  b.put32(pll + 0x48, 200);
  b.put32(pll + 0x4c, 1200);
  b.put32(pll + 0x5a, 300);
  b.put32(pll + 0x5e, 1300);
  CombiosClockInfo info;
  CHECK(b.rom(chip(Family::R100)).clock_info(&info) == CombiosStatus::Ok);
  CHECK(info.default_mclk == 20000 && info.default_sclk == 16600 && info.max_pixel_clock == 35000);
  CHECK(info.p1pll.reference_freq == 2700 && info.p1pll.reference_div == 12 && info.p1pll.pll_out_min == 12500 && info.p1pll.pll_out_max == 35000);
  CHECK(info.p1pll.pll_in_min == 40 && info.p1pll.pll_in_max == 500);   // revision 9: the defaults
  CHECK(info.p1pll.max_post_div == 16 && info.p2pll.max_post_div == 12 && info.p2pll.reference_freq == 2700);
  CHECK(info.spll.reference_div == 13 && info.spll.pll_out_max == 40000 && info.spll.max_feedback_div == 0xff && info.spll.pll_in_min == 40);
  CHECK(info.mpll.reference_div == 14 && info.mpll.pll_out_min == 11000);
  b.put8(pll, 10);
  CHECK(b.rom(chip(Family::R100)).clock_info(&info) == CombiosStatus::Ok);
  CHECK(info.p1pll.pll_in_min == 100 && info.p1pll.pll_in_max == 1350 && info.spll.pll_in_min == 40);
  b.put8(pll, 11);
  CHECK(b.rom(chip(Family::R100)).clock_info(&info) == CombiosStatus::Ok);
  CHECK(info.spll.pll_in_min == 200 && info.spll.pll_in_max == 1200 && info.mpll.pll_in_min == 300 && info.mpll.pll_in_max == 1300);
  b.put32(pll + 0x16, 0);
  CHECK(b.rom(chip(Family::R100)).clock_info(&info) == CombiosStatus::Ok && info.max_pixel_clock == 35000 && info.p1pll.pll_out_max == 0);
  b.put32(pll + 0x16, 40000);
  CHECK(b.rom(chip(Family::R100)).clock_info(&info) == CombiosStatus::Ok && info.max_pixel_clock == 40000);
  CHECK(CombiosRomBuilder().rom(chip(Family::R100)).clock_info(&info) == CombiosStatus::Absent);
  // Every truncation of the image: Ok only once the last field read is inside.
  for (uint32_t length = 0; length <= pll + 0x62; ++length) {
    const AmdRadeonCombios rom(ConstByteView(b.image.data(), length), CombiosRomBuilder::kHeader, chip(Family::R100));
    const CombiosStatus status = rom.clock_info(&info);
    CHECK((status == CombiosStatus::Ok) == (length >= pll + 0x62));
  }

  // 4.2 sideport.
  CombiosRomBuilder s;
  const uint32_t sys = s.table(kIntegratedSystemInfo, 8);
  s.put16(sys + 4, 1);
  CHECK(s.rom(chip(Family::RS480, flag::kIgp)).sideport_memory());
  CHECK(!s.rom(chip(Family::RS400, flag::kIgp)).sideport_memory());
  CHECK(!s.rom(chip(Family::RS480)).sideport_memory());
  s.put16(sys + 4, 0);
  CHECK(!s.rom(chip(Family::RS480, flag::kIgp)).sideport_memory());
}

void dac_and_tv() {
  // 5.1.
  CombiosRomBuilder b;
  CHECK(b.rom(chip(Family::R100)).primary_dac_adjust() == 0x808);
  CHECK(b.rom(chip(Family::RS400)).primary_dac_adjust() == 0);
  const uint32_t crt = b.table(kCrtInfo, 8);
  b.put8(crt, 1);
  b.put8(crt + 2, 0x53);
  CHECK(b.rom(chip(Family::R100)).primary_dac_adjust() == 0x305);
  b.put8(crt, 2);
  b.put8(crt + 3, 0x0a);
  CHECK(b.rom(chip(Family::R100)).primary_dac_adjust() == 0x30a);
  b.put8(crt + 3, 0x00);
  CHECK(b.rom(chip(Family::R100)).primary_dac_adjust() == 0x808);   // a zero part: the default
  b.put8(crt + 3, 0x0a);
  CHECK(b.rom(chip(Family::R100, flag::kPci, 0x5159, 0x174b, 0x7c28)).primary_dac_adjust() == 0x808);
  CHECK(b.rom(chip(Family::R100, flag::kPci, 0x514d, 0x174b, 0x7149)).primary_dac_adjust() == 0x808);
  CHECK(b.rom(chip(Family::R100, flag::kPci, 0x514d, 0x174b, 0x7148)).primary_dac_adjust() == 0x30a);

  // 5.2 TV standard.
  const uint32_t tv = b.table(kTvInfo, 0x20);
  TvStandard standard = TvStandard::Pal;
  uint32_t ref = 9;
  CHECK(b.rom(chip(Family::R100)).tv_standard(&standard, &ref) == CombiosStatus::Invalid);
  b.put8(tv + 6, 'T');
  b.put8(tv + 9, 0x0c);
  const TvStandard want[8] = {TvStandard::Ntsc, TvStandard::Ntsc, TvStandard::Pal, TvStandard::PalM,
                              TvStandard::Pal60, TvStandard::NtscJ, TvStandard::ScartPal, TvStandard::Ntsc};
  for (uint8_t code = 0; code < 8; ++code) {
    b.put8(tv + 7, static_cast<uint8_t>(0xf0 | code));
    CHECK(b.rom(chip(Family::R100)).tv_standard(&standard, &ref) == CombiosStatus::Ok && standard == want[code] && ref == 3);
  }

  // 5.2 TV DAC adjust: revision above 4, 2 to 4, then CRT_INFO, then the family defaults.
  b.put8(tv + 3, 5);
  b.put(tv + 0xc, {0x12, 0x34, 0x05, 0x06, 0x07, 0x08});
  TvDacAdjust adj = b.rom(chip(Family::RV100)).tv_dac_adjust();
  CHECK(adj.ps2 == (2u << 16 | 4u << 20) && adj.pal == (5u << 16 | 6u << 20) && adj.ntsc == (7u << 16 | 8u << 20));
  b.put8(tv + 3, 3);
  adj = b.rom(chip(Family::RV100)).tv_dac_adjust();
  CHECK(adj.ps2 == (2u << 16 | 1u << 20) && adj.pal == (4u << 16 | 3u << 20) && adj.ntsc == (5u << 16 | 0u << 20));
  b.put(tv + 0xc, {0, 0, 0});        // all zero: not used, CRT_INFO revision 2 next
  b.put8(crt + 4, 0x13);
  b.put8(crt + 5, 0x1e);
  adj = b.rom(chip(Family::RV100)).tv_dac_adjust();
  CHECK(adj.ps2 == (3u << 16 | 0xeu << 20) && adj.pal == adj.ps2 && adj.ntsc == adj.ps2);
  b.put8(crt, 1);
  b.put8(crt + 3, 0x9a);
  adj = b.rom(chip(Family::RV100)).tv_dac_adjust();
  CHECK(adj.ps2 == (0xau << 16 | 9u << 20));
  b.put8(crt + 3, 0);
  CHECK(b.rom(chip(Family::RV100)).tv_dac_adjust().ps2 == 0x280000);
  b.put8(tv + 3, 1);                 // revision 1: not usable
  b.put8(crt + 3, 0x9a);
  CHECK(b.rom(chip(Family::RV100)).tv_dac_adjust().ps2 == (0xau << 16 | 9u << 20));
  const auto def = [](Family f, uint32_t flags = 0) { return AmdRadeonCombios::default_tv_dac_adjust(chip(f, flags)).ps2; };
  CHECK(def(Family::R100) == 0 && def(Family::RS100) == 0 && def(Family::RS200) == 0 && def(Family::R200) == 0);
  CHECK(def(Family::RV100) == 0x280000 && def(Family::RV200) == 0x880000 && def(Family::RV250) == 0x770000);
  CHECK(def(Family::RV250, flag::kMobility) == 0x880000 && def(Family::RS300) == 0x290000 && def(Family::RV280) == 0x560000);
  CHECK(def(Family::R300) == 0x780000 && def(Family::R350) == 0x770000 && def(Family::RV350) == 0x780000 && def(Family::RV380) == 0x780000);
  CHECK(def(Family::R420) == 0x1080000 && def(Family::R423) == 0x1080000 && def(Family::RV410) == 0x1080000);
  CHECK(def(Family::RS400) == 0x780000 && def(Family::RS480) == 0x780000);
  CHECK(AmdRadeonCombios::default_tv_dac_adjust(chip(Family::RV100)).ntsc == 0x280000);
}

uint32_t build_panel(CombiosRomBuilder& b, uint16_t width, uint16_t height) {
  const uint32_t lcd = b.table(kLcdInfo, 0x80);
  const char* name = "Made-up panel 1024x768";
  for (uint32_t i = 0; name[i] != 0; ++i) b.put8(lcd + 1 + i, static_cast<uint8_t>(name[i]));
  b.put16(lcd + 0x19, width);
  b.put16(lcd + 0x1b, height);
  b.put8(lcd + 0x24, 50);
  b.put16(lcd + 0x2c, 3000);   // clamped to 2000
  b.put16(lcd + 0x2e, 12);
  b.put8(lcd + 0x30, 4);
  b.put16(lcd + 0x31, 200);
  b.put8(lcd + 0x38, 0x53);
  b.put32(lcd + 0x39, 0x1 | 0x10 | (2u << 8) | 0x10000 | 0x40000 | 0x800000 | 0x30000000);
  // Records: the first one of another size, then the panel's.
  const uint32_t other = b.reserve(0x20), mine = b.reserve(0x20);
  b.put16(lcd + 0x40, other);
  b.put16(lcd + 0x42, mine);
  b.put16(other, 800);
  b.put16(other + 2, 600);
  b.put16(mine, width);
  b.put16(mine + 2, height);
  b.put16(mine + 9, 6500);   // 65.00 MHz
  b.put16(mine + 17, 200);   // htotal = w + (200 - 160) * 8 = w + 320
  b.put16(mine + 19, 160);
  b.put16(mine + 21, 163);   // hsync offset (163 - 160 - 1) * 8 = 16
  b.put8(mine + 23, 17);     // hsync width 136
  b.put16(mine + 24, 806);   // vtotal = h + (806 - 768)
  b.put16(mine + 26, 768);
  b.put16(mine + 28, static_cast<uint16_t>((6u << 11) | 771));   // vsync start h + 3, width 6
  return lcd;
}

void panel() {
  CombiosRomBuilder b;
  const uint32_t lcd = build_panel(b, 1024, 768);
  CombiosPanel p;
  CHECK(b.rom(chip(Family::RV200, flag::kMobility)).panel(&p) == CombiosStatus::Ok);
  CHECK(strcmp(p.name, "Made-up panel 1024x768") == 0 && p.width == 1024 && p.height == 768 && !p.from_registers);
  CHECK(p.power_delay_ms == 50 && p.vcc_delay_ms == 2000 && p.ref_divider == 12 && p.post_divider == 4 && p.fb_divider == 200);
  CHECK(p.use_bios_dividers && p.digon_delay == 3 && p.blon_delay == 5);
  CHECK(p.lvds_gen_cntl == (0xff00u | 0x8 | 0x4 | 0x20 | 0x100000 | 0x400000 | 0x20000 | 0x30000000));
  CHECK(p.has_mode && p.mode.htotal == 1344 && p.mode.hsync_start == 1040 && p.mode.hsync_end == 1176);
  CHECK(p.mode.vtotal == 806 && p.mode.vsync_start == 771 && p.mode.vsync_end == 777 && p.mode.clock == 6500);
  // Frame modulation 1 and 3, no flags.
  b.put32(lcd + 0x39, 1u << 8);
  CHECK(b.rom(chip(Family::RV200)).panel(&p) == CombiosStatus::Ok && p.lvds_gen_cntl == (0xff00u | 0x10));
  b.put32(lcd + 0x39, 3u << 8);
  CHECK(b.rom(chip(Family::RV200)).panel(&p) == CombiosStatus::Ok && p.lvds_gen_cntl == 0xff00u);
  // An hsync offset that goes negative (unsigned: huge) becomes 72.
  const uint32_t mine = static_cast<uint32_t>(b.image[lcd + 0x42] | b.image[lcd + 0x43] << 8);
  b.put16(mine + 21, 100);
  CHECK(b.rom(chip(Family::RV200)).panel(&p) == CombiosStatus::Ok && p.mode.hsync_start == 1024 + 72);
  // No BIOS dividers when the reference divider is 0 or the feedback divider is 3 or less.
  b.put16(lcd + 0x31, 3);
  CHECK(b.rom(chip(Family::RV200)).panel(&p) == CombiosStatus::Ok && !p.use_bios_dividers);
  // No record of the panel's size.
  b.put16(mine, 1280);
  CHECK(b.rom(chip(Family::RV200)).panel(&p) == CombiosStatus::Ok && !p.has_mode);
  // A record pointer outside the image.
  b.put16(lcd + 0x42, 0x1ffe);
  CHECK(b.rom(chip(Family::RV200)).panel(&p) == CombiosStatus::Truncated);
  CHECK(CombiosRomBuilder().rom(chip(Family::RV200)).panel(&p) == CombiosStatus::Absent);

  // Every truncation and every bit flip of a whole panel table: an answer, never a read outside.
  CombiosRomBuilder full;
  build_panel(full, 1024, 768);
  for (size_t length = 0; length < 0x400; ++length) {
    const AmdRadeonCombios rom(ConstByteView(full.image.data(), length), CombiosRomBuilder::kHeader, chip(Family::RV200));
    CombiosPanel q;
    (void)rom.panel(&q);
  }
  uint32_t ok = 0;
  for (size_t byte = 0x100; byte < 0x300; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = full.image;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      const AmdRadeonCombios rom(ConstByteView(flipped.data(), flipped.size()), CombiosRomBuilder::kHeader, chip(Family::RV200));
      CombiosPanel q;
      ok += rom.panel(&q) == CombiosStatus::Ok;
      CombiosConnectors c;
      (void)rom.connectors(&c);
      CombiosClockInfo ci;
      (void)rom.clock_info(&ci);
    }
  }
  CHECK(ok > 0);

  // LCD_DDC_INFO.
  CombiosRomBuilder d;
  const uint32_t mobile = d.table(kMobileInfo, 0x20);
  const uint32_t ddc = d.reserve(0x10);
  d.put16(mobile + 0x15, ddc);
  d.put8(ddc + 2, 3);
  CombiosI2cBus bus;
  CHECK(d.rom(chip(Family::RV200)).panel_ddc(&bus) == CombiosStatus::Ok && bus.a_reg == 0x60);
  d.put8(ddc + 2, 5);
  d.put32(ddc + 3, 0x400);
  d.put32(ddc + 7, 0x800);
  CHECK(d.rom(chip(Family::RV200)).panel_ddc(&bus) == CombiosStatus::Ok && bus.a_reg == 0x19c && bus.a_clk == 0x400 && bus.y_data == 0x800);
  d.put8(ddc + 2, 6);
  CHECK(d.rom(chip(Family::RV200)).panel_ddc(&bus) == CombiosStatus::Ok && bus.a_reg == 0x1ac && bus.en_clk == 0x400);
  d.put8(ddc + 2, 7);
  CHECK(d.rom(chip(Family::RV200)).panel_ddc(&bus) == CombiosStatus::Invalid);
}

void panel_registers() {
  FakeDriverTime time;
  RegisterModel mmio("mmio", 0x10000);
  FakeAmdRadeonPll pll(mmio);
  AmdRadeonRegisterAccess access(mmio, chip(Family::RV250, flag::kMobility), time);   // no PLL errata
  // Stretching on: the size from FP_HORZ/VERT_STRETCH.
  mmio.poke(0x02ec, (0x7u << 16) | (0x9u << 20));
  mmio.poke(0x028c, 0x02000000 | (127u << 16));   // (127 + 1) * 8 = 1024
  mmio.poke(0x0290, 0x02000000 | (767u << 12));
  mmio.poke(0x02d0, 0x1234ff08);
  mmio.poke(0x0008, 0x200);                       // CLOCK_CNTL_INDEX bits 9:8 = 2: PPLL_DIV_2
  pll.regs[0x06] = (6u << 16) | 0x123;            // post code 6 = divider 6
  pll.regs[0x03] = 0x40c;
  CombiosPanel p;
  AmdRadeonCombios::panel_from_registers(access, &p);
  CHECK(p.from_registers && p.width == 1024 && p.height == 768 && p.power_delay_ms == 200 && p.vcc_delay_ms == 200);
  CHECK(p.digon_delay == 7 && p.blon_delay == 9 && p.lvds_gen_cntl == 0x1234ff08);
  CHECK(p.ref_divider == 0xc && p.fb_divider == 0x123 && p.post_divider == 6 && p.use_bios_dividers);
  CHECK(pll.reads[0x06] == 1 && pll.reads[0x03] == 1);
  // Stretching off: from the CRTC; below 640x480 becomes 640x480; the firmware default divider value is not used.
  mmio.poke(0x028c, 0);
  mmio.poke(0x0290, 0);
  mmio.poke(0x0200, (79u << 16) | 0x63);           // (79 + 1) * 8 = 640
  mmio.poke(0x0208, (399u << 16) | 0x1ff);         // 400 lines
  mmio.poke(0x0008, 0);
  pll.regs[0x04] = 0x800001bb;                     // (value & 0x707ff) == 0x1bb
  AmdRadeonCombios::panel_from_registers(access, &p);
  CHECK(p.width == 640 && p.height == 480 && !p.use_bios_dividers && p.ref_divider == 0 && p.fb_divider == 0);
  mmio.poke(0x0200, (127u << 16));
  mmio.poke(0x0208, (767u << 16));
  AmdRadeonCombios::panel_from_registers(access, &p);
  CHECK(p.width == 1024 && p.height == 768);
  CHECK(pll.violations == 0 && pll.writes.empty());   // (0x08 is written as a byte and read as a word: the model notes the widths)
}

void tmds() {
  // 5.4 DFP_INFO.
  CombiosRomBuilder b;
  bool from_bios = true;
  TmdsPllTable t = b.rom(chip(Family::RV250)).tmds_pll_table(&from_bios);
  CHECK(!from_bios && t.entries[0].freq == 15500 && t.entries[0].value == 0x81b && t.entries[1].freq == 0xffffffffu && t.entries[1].value == 0x83f);
  const uint32_t dfp = b.table(kDfpInfo, 0x40);
  b.put8(dfp, 3);
  b.put8(dfp + 5, 1);   // two entries
  b.put32(dfp + 0x08, 0x111);
  b.put16(dfp + 0x10, 13000);
  b.put32(dfp + 0x12, 0x222);
  b.put16(dfp + 0x1a, 0xffff);
  t = b.rom(chip(Family::RV250)).tmds_pll_table(&from_bios);
  CHECK(from_bios && t.entries[0].value == 0x111 && t.entries[0].freq == 13000 && t.entries[1].value == 0x222 && t.entries[1].freq == 0xffff);
  CHECK(t.entries[2].freq == 0 && t.entries[2].value == 0);
  b.put8(dfp, 4);
  b.put8(dfp + 5, 9);   // more than 4: four
  // Revision 4 entries start at d(0) = 0, d(i) = 10 + 6(i - 1): 0, 10, 16, 22 (the companion's layout; the entries overlap).
  for (uint32_t i = 0; i < 0x30; ++i) b.put8(dfp + 8 + i, static_cast<uint8_t>(0x40 + i));
  const auto le32 = [&](uint32_t at) { return uint32_t{b.image[at]} | b.image[at + 1] << 8 | b.image[at + 2] << 16 | uint32_t{b.image[at + 3]} << 24; };
  const auto le16 = [&](uint32_t at) { return uint32_t{b.image[at]} | b.image[at + 1] << 8; };
  t = b.rom(chip(Family::RV250)).tmds_pll_table(&from_bios);
  CHECK(from_bios);
  const uint32_t step[4] = {0, 10, 16, 22};
  for (uint32_t i = 0; i < 4; ++i) CHECK(t.entries[i].value == le32(dfp + 8 + step[i]) && t.entries[i].freq == le16(dfp + 0x10 + step[i]));
  b.put8(dfp, 2);   // other revision: defaults
  t = b.rom(chip(Family::RV250)).tmds_pll_table(&from_bios);
  CHECK(!from_bios && t.entries[0].value == 0x81b);
  const auto first = [](Family f) { return AmdRadeonCombios::default_tmds_pll_table(chip(f)).entries[0]; };
  CHECK(first(Family::R100).freq == 12000 && first(Family::RV100).value == 0xa1b && first(Family::RS200).freq == 12000);
  CHECK(first(Family::RV200).freq == 15000 && first(Family::R200).value == 0xa1b);
  CHECK(first(Family::RV280).value == 0x400f4 && AmdRadeonCombios::default_tmds_pll_table(chip(Family::RV280)).entries[2].value == 0x40111);
  CHECK(first(Family::R300).freq == 0xffffffffu && first(Family::R300).value == 0xb01cb && first(Family::RV410).value == 0xb01cb);
  CHECK(first(Family::RV350).value == 0xb0155 && first(Family::RV380).freq == 15000);
  CHECK(first(Family::RS100).freq == 0 && first(Family::RS300).value == 0 && first(Family::RS400).freq == 0 && first(Family::RS480).freq == 0);

  // Section 6.
  ExternalTmds ext = b.rom(chip(Family::R300)).external_tmds();
  CHECK(!ext.present);
  ext = b.rom(chip(Family::R300)).external_tmds(true);
  CHECK(ext.present && ext.slave == 0x38 && ext.bus.a_reg == 0x64 && !ext.dual_link);   // MONID on R300 is the DVI register
  ext = b.rom(chip(Family::RS480, flag::kIgp)).external_tmds();
  CHECK(ext.present && ext.slave == 0x38 && ext.bus.a_reg == 0x19c && !ext.dual_link);
  const uint32_t info = b.table(kExtTmdsInfo, 0x40);
  b.put8(info, 2);
  b.put8(info + 6, 0x70);
  b.put8(info + 7, 2);
  ext = b.rom(chip(Family::R300)).external_tmds();
  CHECK(ext.present && ext.slave == 0x38 && ext.bus.a_reg == 0x64 && !ext.dual_link);
  b.put8(info + 9, 1);
  CHECK(b.rom(chip(Family::R300)).external_tmds().dual_link);
  b.put8(info + 9, 0);
  b.put8(info, 3);
  b.put8(info + 7, 5);
  ext = b.rom(chip(Family::R300)).external_tmds();
  CHECK(ext.dual_link && ext.bus.kind == CombiosI2cBus::Kind::MmEngine);
  b.put8(info + 7, 9);   // no such line
  CHECK(!b.rom(chip(Family::R300)).external_tmds().present);
}

bool has(const CombiosConnectors& list, uint8_t id, ConnectorKind kind, uint32_t devices, ConnectorObject object, HpdPin hpd, uint32_t ddc_reg) {
  for (uint32_t i = 0; i < list.count; ++i) {
    const CombiosConnector& c = list.items[i];
    if (c.id == id) return c.kind == kind && c.devices == devices && c.object == object && c.hpd == hpd && c.ddc.a_reg == ddc_reg;
  }
  return false;
}

void connectors() {
  CombiosRomBuilder b;
  const uint32_t info = b.table(kConnectorInfo, 0x10);
  b.put16(info + 2, (3u << 12) | (2u << 8) | 0x10 | 0x1);   // DVI-I, DVI DDC, external TMDS, TV DAC
  b.put16(info + 4, (2u << 12) | (3u << 8));                // VGA, VGA DDC, primary DAC
  b.put16(info + 6, (1u << 12) | (5u << 8));                // proprietary: DVI-D, the I2C_INFO bus
  b.put16(info + 8, (6u << 12));                            // S-video
  b.put16(info + 10, (4u << 12) | (2u << 8) | 0x10);        // a fifth entry: never read
  const uint32_t i2c = b.table(kI2cInfo, 0x10);
  b.put8(i2c + 2, 1);
  b.put(i2c + 3, {136, 0, 0, 3, 4});
  CombiosConnectors list;
  CHECK(b.rom(chip(Family::R300)).connectors(&list));
  CHECK(list.count == 4);
  CHECK(has(list, 0, ConnectorKind::DviI, device::kCrt2 | device::kDfp2, ConnectorObject::SingleLinkDviI, HpdPin::Hpd2, 0x64));
  CHECK(has(list, 1, ConnectorKind::Vga, device::kCrt1, ConnectorObject::Vga, HpdPin::None, 0x60));
  CHECK(has(list, 2, ConnectorKind::DviD, device::kDfp1, ConnectorObject::SingleLinkDviD, HpdPin::Hpd1, 0x19c));
  CHECK(list.items[2].ddc.a_clk == 8 && list.items[2].ddc.a_data == 16);
  CHECK(has(list, 3, ConnectorKind::SVideo, device::kTv1, ConnectorObject::SVideo, HpdPin::None, 0) && !list.items[3].ddc.valid());

  // Dual link from EXT_TMDS_INFO (revision 3), never on IGP.
  const uint32_t ext = b.table(kExtTmdsInfo, 0x10);
  b.put8(ext, 3);
  CHECK(b.rom(chip(Family::R300)).connectors(&list) && list.items[0].object == ConnectorObject::DualLinkDviI);
  CHECK(b.rom(chip(Family::RS480, flag::kIgp)).connectors(&list) && list.items[0].object == ConnectorObject::SingleLinkDviI);
  // DVI-D with bit 4 clear is a single-link DVI-I object; with bit 4 set and dual link, a dual-link DVI-D.
  b.put16(info + 2, (4u << 12) | (2u << 8));
  CHECK(b.rom(chip(Family::R300)).connectors(&list) && list.items[0].object == ConnectorObject::SingleLinkDviI && list.items[0].devices == device::kDfp1);
  b.put16(info + 2, (4u << 12) | (2u << 8) | 0x10);
  CHECK(b.rom(chip(Family::R300)).connectors(&list) && list.items[0].object == ConnectorObject::DualLinkDviD);
  b.put8(ext, 0);
  CHECK(b.rom(chip(Family::R300)).connectors(&list) && list.items[0].object == ConnectorObject::SingleLinkDviD);
  // Types 0 and 7 skipped; a zero word ends the table.
  b.put16(info + 2, (7u << 12) | (2u << 8));
  b.put16(info + 6, 0);
  CHECK(b.rom(chip(Family::R300)).connectors(&list) && list.count == 1 && list.items[0].id == 1);
  b.put16(info + 2, (5u << 12) | (3u << 8));   // composite: no DDC
  CHECK(b.rom(chip(Family::R300)).connectors(&list) && list.count == 2 && list.items[0].kind == ConnectorKind::Composite &&
        list.items[0].object == ConnectorObject::SVideo && !list.items[0].ddc.valid());

  // Corrections.
  CombiosRomBuilder q;
  const uint32_t qi = q.table(kConnectorInfo, 0x10);
  q.put16(qi + 2, (2u << 12) | (3u << 8));
  q.put16(qi + 4, (2u << 12) | (4u << 8));   // VGA on CRT2 DDC
  q.put16(qi + 6, (3u << 12) | (2u << 8));   // DVI-I at index 2
  CHECK(q.rom(chip(Family::RV100, flag::kPci, 0x515e, 0x1014, 0x1)).connectors(&list) && list.count == 2 && list.items[1].id == 2);
  CHECK(q.rom(chip(Family::RV100, flag::kPci, 0x515e, 0x1015, 0x1)).connectors(&list) && list.count == 3);
  CHECK(q.rom(chip(Family::RV100, flag::kPci, 0x5b60, 0x17af, 0x201e)).connectors(&list) && list.count == 2 && list.items[1].id == 1);
  q.put16(qi + 6, (3u << 12) | (2u << 8) | 0x10);
  CHECK(q.rom(chip(Family::RV100, flag::kPci, 0x5159, 0x1014, 0x029a)).connectors(&list) && list.items[2].devices == (device::kCrt1 | device::kDfp1) &&
        list.items[2].hpd == HpdPin::Hpd1);
  CHECK(q.rom(chip(Family::RV100)).connectors(&list) && list.items[2].devices == (device::kCrt1 | device::kDfp2));

  // LVDS (mobility or IGP with LCD_INFO) with its DDC, S-video (not R100/R200, TV_INFO with 'T', not the three boards).
  const uint32_t lcd = q.table(kLcdInfo, 0x40);
  (void)lcd;
  const uint32_t mobile = q.table(kMobileInfo, 0x20);
  const uint32_t lddc = q.reserve(0x10);
  q.put16(mobile + 0x15, lddc);
  q.put8(lddc + 2, 3);
  const uint32_t tv = q.table(kTvInfo, 0x10);
  q.put8(tv + 6, 'T');
  CHECK(q.rom(chip(Family::RV200, flag::kMobility)).connectors(&list) && list.count == 5);
  CHECK(has(list, 5, ConnectorKind::Lvds, device::kLcd1, ConnectorObject::Lvds, HpdPin::None, 0x60));
  CHECK(has(list, 6, ConnectorKind::SVideo, device::kTv1, ConnectorObject::SVideo, HpdPin::None, 0));
  CHECK(q.rom(chip(Family::RV200)).connectors(&list) && list.count == 4);                       // no LVDS without mobility/IGP
  CHECK(q.rom(chip(Family::R200)).connectors(&list) && list.count == 3);                        // R200: no S-video
  CHECK(q.rom(chip(Family::RV200, 0, 0x5975, 0x1025, 0x009f)).connectors(&list) && list.count == 3);
  CHECK(q.rom(chip(Family::RV200, 0, 0x5974, 0x103c, 0x280a)).connectors(&list) && list.count == 3);
  CHECK(q.rom(chip(Family::RV200, 0, 0x5955, 0x1462, 0x0131)).connectors(&list) && list.count == 3);
  q.put8(tv + 6, 'X');
  CHECK(q.rom(chip(Family::RV200)).connectors(&list) && list.count == 3);

  // Without CONNECTOR_INFO: DFP_INFO gives DVI-I, else CRT_INFO gives VGA, else false.
  CombiosRomBuilder f;
  CHECK(!f.rom(chip(Family::R100)).connectors(&list));
  const uint32_t crt = f.table(kCrtInfo, 8);
  (void)crt;
  CHECK(f.rom(chip(Family::R100)).connectors(&list) && list.count == 1 &&
        has(list, 0, ConnectorKind::Vga, device::kCrt1, ConnectorObject::Vga, HpdPin::None, 0x60));
  (void)f.table(kDfpInfo, 8);
  CHECK(f.rom(chip(Family::R100)).connectors(&list) && list.count == 1 &&
        has(list, 0, ConnectorKind::DviI, device::kCrt1 | device::kDfp1, ConnectorObject::SingleLinkDviI, HpdPin::Hpd1, 0x64));
}

void builtin_tables() {
  BoardIdentity mac;
  mac.powerpc_mac = true;
  const auto choose = [&](const char* machine, AmdRadeonChip c = chip(Family::RV350)) {
    BoardIdentity id = mac;
    id.machine = machine;
    return AmdRadeonCombios::choose_board_table(c, id);
  };
  CHECK(choose("PowerBook3,3") == BoardTable::PowerbookVga);
  CHECK(choose("PowerBook3,4") == BoardTable::PowerbookInternal && choose("PowerBook3,5") == BoardTable::PowerbookInternal);
  for (char n = '1'; n <= '9'; ++n) {
    char name[13] = "PowerBook5,0";
    name[11] = n;
    CHECK(choose(name) == BoardTable::PowerbookExternal);
  }
  CHECK(choose("PowerBook5,10") == BoardTable::Generic && choose("PowerBook5,") == BoardTable::Generic);
  CHECK(choose("PowerBook4,3") == BoardTable::Ibook && choose("PowerBook6,7") == BoardTable::Ibook && choose("PowerBook6,4") == BoardTable::Generic);
  CHECK(choose("PowerMac3,5") == BoardTable::MacG4Silver && choose("PowerMac4,4") == BoardTable::Emac);
  CHECK(choose("PowerMac10,1") == BoardTable::MiniInternal && choose("PowerMac10,2") == BoardTable::MiniExternal);
  CHECK(choose("PowerMac12,1") == BoardTable::ImacG5Isight);
  CHECK(choose(nullptr, chip(Family::R420, 0, 0x4a48, 0x1002, 0x4a48)) == BoardTable::MacX800);
  CHECK(choose("PowerMac7,3", chip(Family::RV350, 0, 0x4150, 0x1002, 0x4150)) == BoardTable::MacG59600);
  CHECK(choose("PowerMac7,1", chip(Family::RV350, 0, 0x4150, 0x1002, 0x4150)) == BoardTable::Generic);
  CHECK(choose(nullptr, chip(Family::RV250, 0, 0x4c66, 0x1002, 0x4c66)) == BoardTable::Sam440ep);
  BoardIdentity pc;   // not a Mac kernel: none of the Mac matches
  pc.machine = "PowerBook3,3";
  CHECK(AmdRadeonCombios::choose_board_table(chip(Family::R420, 0, 0x4a48, 0x1002, 0x4a48), pc) == BoardTable::Generic);
  pc.powerpc64 = true;
  CHECK(AmdRadeonCombios::choose_board_table(chip(Family::RV100, 0, 0x515e), pc) == BoardTable::Rn50Power);
  CHECK(AmdRadeonCombios::choose_board_table(chip(Family::RV100, 0, 0x5159), pc) == BoardTable::Generic);
  pc.of_node_name = "SUNW,XVR-300@1";
  CHECK(AmdRadeonCombios::choose_board_table(chip(Family::RV380, 0, 0x5b64), pc) == BoardTable::SunXvr300);
  CHECK(AmdRadeonCombios::mac_laptop_board(BoardTable::Ibook) && AmdRadeonCombios::mac_laptop_board(BoardTable::PowerbookVga));
  CHECK(!AmdRadeonCombios::mac_laptop_board(BoardTable::Emac) && !AmdRadeonCombios::mac_laptop_board(BoardTable::Generic));

  // Named tables: rows of the companion (generated), with each chip's DDC registers.
  CombiosConnectors list;
  AmdRadeonCombios::builtin_connectors(chip(Family::RV350), BoardTable::PowerbookExternal, &list);
  CHECK(list.count == 3);
  CHECK(has(list, 0, ConnectorKind::Lvds, device::kLcd1, ConnectorObject::Lvds, HpdPin::None, 0x64));
  CHECK(has(list, 1, ConnectorKind::DviI, device::kDfp2 | device::kCrt1, ConnectorObject::DualLinkDviI, HpdPin::Hpd2, 0x60));
  CHECK(has(list, 2, ConnectorKind::SVideo, device::kTv1, ConnectorObject::SVideo, HpdPin::None, 0));
  AmdRadeonCombios::builtin_connectors(chip(Family::RV350), BoardTable::Sam440ep, &list);
  CHECK(list.count == 4 && has(list, 3, ConnectorKind::SVideo, device::kTv1, ConnectorObject::SVideo, HpdPin::None, 0));
  AmdRadeonCombios::builtin_connectors(chip(Family::RV350), BoardTable::ImacG5Isight, &list);
  CHECK(has(list, 0, ConnectorKind::DviD, device::kDfp1, ConnectorObject::SingleLinkDviD, HpdPin::Hpd1, 0x68));
  AmdRadeonCombios::builtin_connectors(chip(Family::RV100), BoardTable::Emac, &list);
  CHECK(has(list, 1, ConnectorKind::Vga, device::kCrt2, ConnectorObject::Vga, HpdPin::None, 0x6c));
  AmdRadeonCombios::builtin_connectors(chip(Family::RV380), BoardTable::SunXvr300, &list);
  CHECK(list.count == 2 && has(list, 1, ConnectorKind::DviI, device::kDfp2 | device::kCrt1, ConnectorObject::SingleLinkDviI, HpdPin::Hpd2, 0x60));
  uint32_t rows = 0;
  const BoardTable named[] = {BoardTable::Ibook, BoardTable::PowerbookExternal, BoardTable::PowerbookInternal, BoardTable::PowerbookVga,
                              BoardTable::MiniExternal, BoardTable::MiniInternal, BoardTable::ImacG5Isight, BoardTable::Emac,
                              BoardTable::Rn50Power, BoardTable::MacX800, BoardTable::MacG59600, BoardTable::Sam440ep,
                              BoardTable::MacG4Silver, BoardTable::SunXvr300};
  for (BoardTable t : named) {
    AmdRadeonCombios::builtin_connectors(chip(Family::RV350), t, &list);
    CHECK(list.count >= 2);
    rows += list.count;
  }
  CHECK(rows == 38);

  // Generic.
  AmdRadeonCombios::builtin_connectors(chip(Family::RV100, flag::kSingleCrtc), BoardTable::Generic, &list);
  CHECK(list.count == 2 && has(list, 0, ConnectorKind::Vga, device::kCrt1, ConnectorObject::Vga, HpdPin::None, 0x60) &&
        has(list, 1, ConnectorKind::SVideo, device::kTv1, ConnectorObject::SVideo, HpdPin::None, 0));
  AmdRadeonCombios::builtin_connectors(chip(Family::R100, flag::kSingleCrtc), BoardTable::Generic, &list);
  CHECK(list.count == 1);
  AmdRadeonCombios::builtin_connectors(chip(Family::RV250, flag::kMobility), BoardTable::Generic, &list);
  CHECK(list.count == 3 && has(list, 0, ConnectorKind::Lvds, device::kLcd1, ConnectorObject::Lvds, HpdPin::None, 0) &&
        has(list, 1, ConnectorKind::Vga, device::kCrt1, ConnectorObject::Vga, HpdPin::None, 0x60));
  AmdRadeonCombios::builtin_connectors(chip(Family::R200), BoardTable::Generic, &list);
  CHECK(list.count == 2 && has(list, 0, ConnectorKind::DviI, device::kCrt2 | device::kDfp1, ConnectorObject::SingleLinkDviI, HpdPin::Hpd1, 0x64));
}

void power_thermal_edid() {
  // Section 10.
  CombiosRomBuilder b;
  CombiosPowerState s;
  CHECK(b.rom(chip(Family::RV250, flag::kMobility)).power_state(&s) == CombiosStatus::Absent);
  const uint32_t mobile = b.table(kMobileInfo, 0x20);
  const uint32_t pp = b.reserve(0x20);
  b.put16(mobile + 0x11, pp);
  b.put8(pp, 4);
  b.put16(pp + 5, 0x4 | 0x8);
  b.put32(pp + 7, 20000);
  b.put32(pp + 0x0b, 15000);
  b.put16(pp + 0x10, 0x0068 / 4);
  b.put8(pp + 0x12, 13);
  CHECK(b.rom(chip(Family::RV250)).power_state(&s) == CombiosStatus::Ok);
  CHECK(s.mclk == 20000 && s.sclk == 15000 && s.voltage_gpio && s.gpio_active_high && s.gpio_reg == 0x68 && s.gpio_bit == 13);
  CHECK(s.voltage_delay_us == 0 && s.pcie_lanes == 16);
  b.put8(pp, 5);
  b.put16(pp + 0x13, 3u << 8);
  CHECK(b.rom(chip(Family::RV250)).power_state(&s) == CombiosStatus::Ok && s.voltage_delay_us == 99);
  b.put16(pp + 0x13, 7u << 8);
  CHECK(b.rom(chip(Family::RV250)).power_state(&s) == CombiosStatus::Ok && s.voltage_delay_us == 0);
  // Revision 7: GPIO through a record, lanes.
  const uint32_t record = b.reserve(4);
  b.put8(pp, 7);
  b.put8(pp + 0x10, 1);
  b.put16(pp + 0x11, record);
  b.put16(pp + 0x13, 4u << 8);
  b.put8(pp + 0x15, 4);
  b.put16(record, 0x1ac / 4);
  b.put8(record + 2, 2);
  CHECK(b.rom(chip(Family::RV250)).power_state(&s) == CombiosStatus::Ok);
  CHECK(s.gpio_reg == 0x1ac && s.gpio_bit == 2 && s.voltage_delay_us == 132 && s.pcie_lanes == 4);
  b.put8(record + 2, 33);
  CHECK(b.rom(chip(Family::RV250)).power_state(&s) == CombiosStatus::Invalid);
  b.put16(pp + 5, 0);   // no GPIO: the record is not read
  CHECK(b.rom(chip(Family::RV250)).power_state(&s) == CombiosStatus::Ok && !s.voltage_gpio && s.gpio_reg == 0);

  // Section 11.
  CombiosThermal t;
  CHECK(b.rom(chip(Family::RV350)).thermal(&t) == CombiosStatus::Absent);
  CHECK(b.rom(chip(Family::RV350, 0, 0x4152, 0x1043, 0xc002)).thermal(&t) == CombiosStatus::Ok);
  CHECK(t.controller == ThermalController::F75375 && t.address == 0x28 && t.bus.a_reg == 0x68);
  const uint32_t od = b.table(kOverdriveInfo, 0x10);
  b.put(od, {0, 0, 0, 1, 0x43, 0x98});
  CHECK(b.rom(chip(Family::RV350)).thermal(&t) == CombiosStatus::Ok);
  CHECK(t.controller == ThermalController::Lm63 && t.bus.a_reg == 0x60 && t.address == 0x4c);
  b.put(od, {1, 0, 0, 0, 2, 0x45, 0x9a});
  CHECK(b.rom(chip(Family::RV350)).thermal(&t) == CombiosStatus::Ok && t.controller == ThermalController::Adm1032 && t.bus.kind == CombiosI2cBus::Kind::MmEngine && t.address == 0x4d);
  b.put(od, {2, 0, 0, 0, 1, 0x06, 0x98, 0, 0, 0, 5, 6});
  CHECK(b.rom(chip(Family::RV350)).thermal(&t) == CombiosStatus::Ok && t.bus.a_reg == 0x1ac && t.bus.a_clk == 0x20 && t.bus.a_data == 0x40);
  b.put8(od + 0xa, 32);
  CHECK(b.rom(chip(Family::RV350)).thermal(&t) == CombiosStatus::Invalid);
  b.put(od, {1, 0, 0, 0, 9, 0x02, 0x98});
  CHECK(b.rom(chip(Family::RV350)).thermal(&t) == CombiosStatus::Ok && t.controller == ThermalController::None);
  b.put8(od + 5, 0x3f);
  CHECK(b.rom(chip(Family::RV350)).thermal(&t) == CombiosStatus::Invalid);

  // Section 12.
  ConstByteView edid;
  CHECK(b.rom(chip(Family::RV350)).hardcoded_edid(&edid) == CombiosStatus::Absent);
  const uint32_t at = b.table(kHardcodedEdid, 256);
  const uint8_t header[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
  for (uint32_t i = 0; i < 8; ++i) b.put8(at + i, header[i]);
  const auto seal = [&](uint32_t block) {
    uint32_t sum = 0;
    for (uint32_t i = 0; i < 127; ++i) sum += b.image[block + i];
    b.put8(block + 127, static_cast<uint8_t>(0x100 - (sum & 0xff)));
  };
  b.put8(at + 0x10, 0x42);
  seal(at);
  CHECK(b.rom(chip(Family::RV350)).hardcoded_edid(&edid) == CombiosStatus::Ok && edid.size() == 128 && edid.data() == b.image.data() + at);
  b.put8(at + 0x10, 0x43);
  CHECK(b.rom(chip(Family::RV350)).hardcoded_edid(&edid) == CombiosStatus::Invalid);
  b.put8(at + 0x7e, 1);   // one extension
  seal(at);
  b.put8(at + 128, 0x02);
  seal(at + 128);
  CHECK(b.rom(chip(Family::RV350)).hardcoded_edid(&edid) == CombiosStatus::Ok && edid.size() == 256);
  b.put8(at + 200, 1);
  CHECK(b.rom(chip(Family::RV350)).hardcoded_edid(&edid) == CombiosStatus::Invalid);
  b.put8(at + 1, 0);
  seal(at);
  CHECK(!AmdRadeonCombios::edid_valid(ConstByteView(b.image.data() + at, 128)));
  b.put8(at + 0x7e, 200);   // 201 blocks: past the image
  CHECK(b.rom(chip(Family::RV350)).hardcoded_edid(&edid) == CombiosStatus::Truncated);
  CHECK(!AmdRadeonCombios::edid_valid(ConstByteView()));
}

}  // namespace

int main() {
  table_pointers();
  ddc_lines();
  clock_info();
  dac_and_tv();
  panel();
  panel_registers();
  tmds();
  connectors();
  builtin_tables();
  power_thermal_edid();
  if (g_failed != 0) {
    printf("AmdRadeonCombiosTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonCombiosTest: all passed\n");
  return 0;
}
