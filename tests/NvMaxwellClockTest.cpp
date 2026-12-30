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

// The GM107 / GM108 clock tree (docs/Hardware/Nvidia/MaxwellPascal.md 15, NVE0Kepler.md 15.1) against a register model: every read path
// (VCOs, domain PLLs with their references, dividers and fixed sources, the PLL select, the post-divider, the domains above 7 on the PLL
// 0x1370e0, the memory PLLs with the fractional N), the divider and PLL searches, the choice between the paths, the seven programming
// stages with their domain masks and their order, and the failure paths (dead GPU, PRI errors, a PLL that never locks, bad arguments).
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellClock.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPoll.hpp"

using namespace hardware::nv_maxwell;
using drivertest::FakeDriverTime;

namespace {

constexpr uint32_t kCrystal = 27000;

// A board whose VCO A runs at 2.7 GHz (N = 100) and VCO B at 1.62 GHz (N = 60), with the PLL lock bit following the enable bit.
void vcos(nvmaxtest::Bar0& bar0) {
  bar0.poke(kNvMaxwellVcoA, 1);
  bar0.poke(kNvMaxwellVcoA + 4, 0x3f << 16 | 100 << 8 | 1);   // a P field that the VCO ignores
  bar0.poke(kNvMaxwellVcoB, 1);
  bar0.poke(kNvMaxwellVcoB + 4, 60 << 8 | 1);
}

void lock_follows_enable(nvmaxtest::Bar0& bar0, uint32_t pll) {
  bar0.define(pll).on_read([](uint64_t v) { return (v & 1) ? v | (1u << 17) : v & ~uint64_t{1u << 17}; });
}

NvMaxwellPllLimitSet limits_for_all() {
  NvMaxwellPllLimitSet set;
  for (uint32_t i : {0u, 1u, 2u, 7u}) {
    NvMaxwellPllLimit& l = set.pll[i];
    l.present = true;
    l.vco_min = 500000;
    l.vco_max = 2000000;
    l.in_min = 10000;
    l.in_max = 50000;
    l.m_min = 1;
    l.m_max = 10;
    l.n_min = 20;
    l.n_max = 255;
    l.p_min = 1;
    l.p_max = 6;
  }
  return set;
}

void test_read_sources() {
  nvmaxtest::Bar0 bar0;
  vcos(bar0);
  uint32_t khz = 0;
  CHECK(nvmaxwell_clk_read_pll(bar0, kCrystal, kNvMaxwellVcoA, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 2700000u);   // P forced to 1
  CHECK(nvmaxwell_clk_read_pll(bar0, kCrystal, kNvMaxwellVcoB, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 1620000u);
  // Fixed sources and the VCOs through a divider word.
  const uint32_t s = 0x137160, d = 0x1371d0;
  bar0.poke(s, 0);
  CHECK(nvmaxwell_clk_read_divider(bar0, kCrystal, s, d, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, kCrystal);
  CHECK(nvmaxwell_clk_read_divider(bar0, 25000, s, d, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 25000u);
  bar0.poke(s, 0x00030000);
  CHECK(nvmaxwell_clk_read_divider(bar0, kCrystal, s, d, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 108000u);
  bar0.poke(s, 0x00010000);   // bits 17:16 = 1: still the crystal
  CHECK(nvmaxwell_clk_read_divider(bar0, kCrystal, s, d, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, kCrystal);
  bar0.poke(s, 2);
  CHECK(nvmaxwell_clk_read_divider(bar0, kCrystal, s, d, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 100000u);
  bar0.poke(s, 1);   // undescribed
  CHECK(nvmaxwell_clk_read_divider(bar0, kCrystal, s, d, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 0u);
  bar0.poke(s, 3);
  bar0.poke(d, 0x00000006);   // field without the enable bit: undivided
  CHECK(nvmaxwell_clk_read_divider(bar0, kCrystal, s, d, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 2700000u);
  bar0.poke(d, 0x80000006);   // 2 * 2.7 GHz / 8
  CHECK(nvmaxwell_clk_read_divider(bar0, kCrystal, s, d, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 675000u);
  bar0.poke(s, 0x103);   // VCO B
  CHECK(nvmaxwell_clk_read_divider(bar0, kCrystal, s, d, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 405000u);
  // A disabled VCO and a zero M read 0.
  bar0.poke(kNvMaxwellVcoB, 0);
  CHECK(nvmaxwell_clk_read_pll(bar0, kCrystal, kNvMaxwellVcoB, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 0u);
  bar0.poke(kNvMaxwellVcoB, 1);
  bar0.poke(kNvMaxwellVcoB + 4, 60 << 8);
  CHECK(nvmaxwell_clk_read_pll(bar0, kCrystal, kNvMaxwellVcoB, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 0u);
  // Registers that are no PLL of 15.1.
  CHECK(nvmaxwell_clk_read_pll(bar0, kCrystal, 0x137060, &khz) == NvMaxwellStatus::BadArgument);   // domain 3 has none
  CHECK(nvmaxwell_clk_read_pll(bar0, kCrystal, 0x137004, &khz) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_clk_read_pll(bar0, kCrystal, 0x123456, &khz) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_clk_read_pll(bar0, kCrystal, kNvMaxwellVcoA, nullptr) == NvMaxwellStatus::BadArgument);
}

void test_read_domains() {
  nvmaxtest::Bar0 bar0;
  vcos(bar0);
  uint32_t khz = 0;
  // Domain 0 (gpc) on its divider: VCO A / 4, then the post-divider field 5:0 = 2 (divide by 2).
  bar0.poke(0x137160, 3);
  bar0.poke(0x1371d0, 0x80000002);
  CHECK(nvmaxwell_clk_read(bar0, kCrystal, NvMaxwellClockDomain::Gpc, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 1350000u);
  bar0.poke(0x137250, 0x80000002);
  CHECK(nvmaxwell_clk_read(bar0, kCrystal, NvMaxwellClockDomain::Gpc, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 675000u);
  // Its PLL (select bit 0): reference = crystal through 0x137120, N = 40, M = 1, P = 1; the PLL path uses the post-divider bits 13:8.
  bar0.poke(kNvMaxwellPllSelect, 1);
  bar0.poke(0x137000, 1);
  bar0.poke(0x137004, 1 << 16 | 40 << 8 | 1);
  CHECK(nvmaxwell_clk_read(bar0, kCrystal, NvMaxwellClockDomain::Gpc, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 1080000u);   // field 13:8 is 0: 2 * in / 2
  bar0.poke(0x137250, 0x80000200);
  CHECK(nvmaxwell_clk_read(bar0, kCrystal, NvMaxwellClockDomain::Gpc, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 540000u);
  // P = 2 and a reference through VCO A / 25 (0x137120 = 3, 0x137140 = 0x80000000 | 48): 108 MHz * 40 / 2.
  bar0.poke(0x137250, 0);
  bar0.poke(0x137004, 2 << 16 | 40 << 8 | 1);
  bar0.poke(0x137120, 3);
  bar0.poke(0x137140, 0x80000000 | 48);
  CHECK(nvmaxwell_clk_read(bar0, kCrystal, NvMaxwellClockDomain::Gpc, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 2160000u);
  // Rop (1) and hubk07 (2) read their own registers.
  bar0.poke(0x137164, 2);
  CHECK(nvmaxwell_clk_read(bar0, kCrystal, NvMaxwellClockDomain::Rop, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 100000u);
  bar0.poke(0x137168, 0x00030000);
  CHECK(nvmaxwell_clk_read(bar0, kCrystal, NvMaxwellClockDomain::Hubk07, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 108000u);
  // Domains 3..6 with the select bit set have no PLL: 0.
  bar0.poke(kNvMaxwellPllSelect, 1u << 3);
  CHECK(nvmaxwell_clk_read_index(bar0, kCrystal, 3, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 0u);
  // Hubk06 (7): S bits 1:0 = 3 with bit 8 = the PLL path; bit 30 selects PLL 0x1370e0 (crystal * 20).
  bar0.poke(0x1370e0, 1);
  bar0.poke(0x1370e4, 1 << 16 | 20 << 8 | 1);
  bar0.poke(0x13717c, 0x40000103);
  CHECK(nvmaxwell_clk_read(bar0, kCrystal, NvMaxwellClockDomain::Hubk06, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 540000u);
  // Hubk01 (8) takes the same PLL, and with the PLL path's post-divider field 13:8 = 2.
  bar0.poke(0x137180, 0x40000103);
  bar0.poke(0x137270, 0x80000200);
  CHECK(nvmaxwell_clk_read(bar0, kCrystal, NvMaxwellClockDomain::Hubk01, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 270000u);
  // Bit 30 clear: the divider output (VCO B through 0x1371f0 = 0x80000000 | 4: 2 * 1.62 GHz / 6).
  bar0.poke(0x137180, 0x00000103);
  bar0.poke(0x1371f0, 0x80000004);
  CHECK(nvmaxwell_clk_read(bar0, kCrystal, NvMaxwellClockDomain::Hubk01, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 270000u);   // 540000 through the PLL-path post-divider field (2)
  // Bit 8 clear: the divider path, post-divider field 5:0 (0 here).
  bar0.poke(0x137180, 0x00000003);
  CHECK(nvmaxwell_clk_read(bar0, kCrystal, NvMaxwellClockDomain::Hubk01, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 900000u);   // VCO A through 0x1371f0 (2 * 2.7 GHz / 6); field 5:0 of 0x137270 is 0
  CHECK(nvmaxwell_clk_read_index(bar0, kCrystal, 16, &khz) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_clk_read(bar0, kCrystal, NvMaxwellClockDomain::Count, &khz) == NvMaxwellStatus::BadArgument);
}

void test_read_memory() {
  nvmaxtest::Bar0 bar0;
  uint32_t khz = 1;
  CHECK(nvmaxwell_clk_read_mem(bar0, kCrystal, &khz) == NvMaxwellStatus::Ok);   // select 0: no source of 15.1
  CHECK_EQ(khz, 0u);
  bar0.poke(kNvMaxwellMemSelect, 1);
  bar0.poke(kNvMaxwellMemRefPll, 1);
  bar0.poke(kNvMaxwellMemRefPll + 4, 1 << 16 | 50 << 8 | 1);
  bar0.poke(kNvMaxwellMemRefFraction, 0xf000u << 16);   // fN + 4096 = 0 in 16 bits: no fraction
  CHECK(nvmaxwell_clk_read_mem(bar0, kCrystal, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 1350000u);
  bar0.poke(kNvMaxwellMemRefFraction, 0);   // fN = 0: + 4096 / 8192 = half a step
  CHECK(nvmaxwell_clk_read_mem(bar0, kCrystal, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 1363500u);
  // The memory PLL from the reference PLL: P is bit 28 (2), N = 2, M = 1.
  bar0.poke(kNvMaxwellMemSelect, 0xfff2);   // only bits 3:0 count
  bar0.poke(kNvMaxwellMemPll, 1);
  bar0.poke(kNvMaxwellMemPll + 4, 1u << 28 | 0x3f << 16 | 2 << 8 | 1);
  CHECK(nvmaxwell_clk_read_mem(bar0, kCrystal, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 1363500u);
  bar0.poke(kNvMaxwellMemPll + 4, 2 << 8 | 1);   // P = 1
  CHECK(nvmaxwell_clk_read(bar0, kCrystal, NvMaxwellClockDomain::Mem, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 2727000u);
  // The reference PLL's own reference through 0x137320 / 0x137330 (100 MHz).
  bar0.poke(kNvMaxwellMemRefSource, 2);
  bar0.poke(kNvMaxwellMemSelect, 1);
  bar0.poke(kNvMaxwellMemRefFraction, 0xf000u << 16);
  CHECK(nvmaxwell_clk_read_mem(bar0, kCrystal, &khz) == NvMaxwellStatus::Ok);
  CHECK_EQ(khz, 5000000u);
}

void test_read_failures() {
  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  uint32_t khz = 0;
  CHECK(nvmaxwell_clk_read(dead, kCrystal, NvMaxwellClockDomain::Gpc, &khz) == NvMaxwellStatus::DeviceLost);
  CHECK(nvmaxwell_clk_read(dead, kCrystal, NvMaxwellClockDomain::Mem, &khz) == NvMaxwellStatus::DeviceLost);
  CHECK(nvmaxwell_clk_read_pll(dead, kCrystal, kNvMaxwellVcoA, &khz) == NvMaxwellStatus::DeviceLost);
  nvmaxtest::Bar0 bar0;
  vcos(bar0);
  bar0.poke(0x137160, 3);
  bar0.poke(kNvMaxwellVcoA + 4, 0xbadf1100);
  CHECK(nvmaxwell_clk_read(bar0, kCrystal, NvMaxwellClockDomain::Gpc, &khz) == NvMaxwellStatus::PrivError);
  // A coefficient word that gives no 32-bit frequency (VCO 6.9 GHz into a domain PLL with N = 255 and the memory PLL with N = 255).
  nvmaxtest::Bar0 big;
  big.poke(kNvMaxwellVcoA, 1);
  big.poke(kNvMaxwellVcoA + 4, 255 << 8 | 1);
  big.poke(kNvMaxwellMemRefSource, 3);
  big.poke(kNvMaxwellMemRefPll, 1);
  big.poke(kNvMaxwellMemRefPll + 4, 1 << 16 | 255 << 8 | 1);
  big.poke(kNvMaxwellMemRefFraction, 0xf000u << 16);
  big.poke(kNvMaxwellMemPll, 1);
  big.poke(kNvMaxwellMemPll + 4, 255 << 8 | 1);
  big.poke(kNvMaxwellMemSelect, 2);
  CHECK(nvmaxwell_clk_read_mem(big, kCrystal, &khz) == NvMaxwellStatus::BadArgument);
}

void test_divide_and_search() {
  uint32_t field = 99;
  CHECK_EQ(nvmaxwell_clk_divide(2700000, 675000, &field), 675000u);
  CHECK_EQ(field, 6u);
  CHECK_EQ(nvmaxwell_clk_divide(100, 1000, &field), 100u);   // at least 2: undivided
  CHECK_EQ(field, 0u);
  CHECK_EQ(nvmaxwell_clk_divide(2700000, 1000, &field), 83076u);   // at most 65
  CHECK_EQ(field, 63u);
  CHECK_EQ(nvmaxwell_clk_divide(2700000, 0, &field), 0u);
  CHECK_EQ(nvmaxwell_clk_divide(2700000, 1000, nullptr), 0u);

  NvMaxwellPllLimit l = limits_for_all().pll[0];
  uint32_t coef = 0;
  // P = 2000000 / 540000 = 3; M from (27000 + 50000) / 50000 = 1 to (27000 + 10000) / 10000 = 3; N = 60 at M = 1 is exact.
  CHECK_EQ(nvmaxwell_clk_pll_search(l, kCrystal, 540000, &coef), 540000u);
  CHECK_EQ(coef, 3u << 16 | 60u << 8 | 1u);
  // An inexact target: the smallest error over M = 1..3 (M = 3 gives N = 200 and 27000 * 200 / 9 = 600000 for 600001).
  CHECK_EQ(nvmaxwell_clk_pll_search(l, kCrystal, 600001, &coef), 600000u);
  // P clamped to p_max (vco_max / f = 40 > 6) and to p_min.
  CHECK_EQ(nvmaxwell_clk_pll_search(l, kCrystal, 50000, &coef), 49500u);   // P = 6; M = 1 gives N = 11 < n_min, M = 2 gives N = 22
  CHECK_EQ(coef, 6u << 16 | 22u << 8 | 2u);
  l.n_min = 40;
  CHECK_EQ(nvmaxwell_clk_pll_search(l, kCrystal, 50000, &coef), 0u);   // N = 11, 22, 33: none reaches n_min
  l.n_min = 1;
  CHECK_EQ(nvmaxwell_clk_pll_search(l, kCrystal, 50000, &coef), 49500u);   // M = 1: N = 11, 27000 * 11 / 6
  CHECK_EQ(coef >> 16, 6u);
  // N above n_max ends the search.
  l = limits_for_all().pll[0];
  l.n_max = 50;
  coef = 7;
  CHECK_EQ(nvmaxwell_clk_pll_search(l, kCrystal, 540000, &coef), 0u);
  CHECK_EQ(coef, 7u);
  // Unlimited input range and in_min = 0 do not divide by zero.
  l = limits_for_all().pll[0];
  l.in_max = hardware::nv_vbios::kPllUnlimited;
  l.in_min = 0;
  CHECK_EQ(nvmaxwell_clk_pll_search(l, kCrystal, 540000, &coef), 540000u);
  // Absent limits, a zero reference or target, and a P that does not fit its 6-bit field.
  CHECK_EQ(nvmaxwell_clk_pll_search(NvMaxwellPllLimit{}, kCrystal, 540000, &coef), 0u);
  CHECK_EQ(nvmaxwell_clk_pll_search(limits_for_all().pll[0], 0, 540000, &coef), 0u);
  CHECK_EQ(nvmaxwell_clk_pll_search(limits_for_all().pll[0], kCrystal, 0, &coef), 0u);
  l = limits_for_all().pll[0];
  l.p_min = 64;
  l.p_max = 70;
  CHECK_EQ(nvmaxwell_clk_pll_search(l, kCrystal, 540000, &coef), 0u);
  l = limits_for_all().pll[0];
  l.p_min = 0;
  l.vco_max = 100;
  CHECK_EQ(nvmaxwell_clk_pll_search(l, kCrystal, 540000, &coef), 0u);   // P = 0
}

void test_calc() {
  nvmaxtest::Bar0 bar0;
  vcos(bar0);
  const NvMaxwellPllLimitSet limits = limits_for_all();
  NvMaxwellClockSetting s;
  // Exact fixed sources.
  CHECK(nvmaxwell_clk_calc(bar0, kCrystal, 0, kCrystal, 0, limits, &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.khz, kCrystal);
  CHECK_EQ(s.dsrc, 0u);
  CHECK_EQ(s.ddiv, 0u);
  CHECK_EQ(s.ssel, 0u);
  CHECK(nvmaxwell_clk_calc(bar0, kCrystal, 1, 100000, 0, limits, &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.dsrc, 2u);
  CHECK_EQ(s.khz, 100000u);
  CHECK(nvmaxwell_clk_calc(bar0, kCrystal, 2, 108000, 0, limits, &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.dsrc, 0x00030000u);
  // A 25 MHz board: its crystal is the exact source, 27 MHz is not.
  CHECK(nvmaxwell_clk_calc(bar0, 25000, 0, 25000, 0, limits, &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.dsrc, 0u);
  CHECK_EQ(s.khz, 25000u);
  // The VCO through a source divider, exact: VCO A / 4.
  bar0.poke(0x137160, 3);
  CHECK(nvmaxwell_clk_calc(bar0, kCrystal, 0, 675000, 0, limits, &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.khz, 675000u);
  CHECK_EQ(s.dsrc, 3u);
  CHECK_EQ(s.ddiv, 0x80000006u);
  CHECK_EQ(s.mdiv, 0u);
  CHECK_EQ(s.ssel, 0u);
  CHECK_EQ(s.coef, 0u);
  // The VCO B selection of the current source word is kept.
  bar0.poke(0x137160, 0x103);
  CHECK(nvmaxwell_clk_calc(bar0, kCrystal, 0, 405000, 0, limits, &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.dsrc, 0x103u);
  CHECK_EQ(s.ddiv, 0x80000006u);
  bar0.poke(0x137160, 3);
  // Inexact on the divider (2 * 2.7 GHz / 9 = 600 MHz for 540.001 MHz): the PLL is closer (540 MHz).
  CHECK(nvmaxwell_clk_calc(bar0, kCrystal, 0, 540001, 0, limits, &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.khz, 540000u);
  CHECK_EQ(s.ssel, 1u);
  CHECK_EQ(s.dsrc, 0x40000100u);
  CHECK_EQ(s.coef, 3u << 16 | 60u << 8 | 1u);
  CHECK_EQ(s.pll_khz, 540000u);
  CHECK_EQ(s.mdiv, 0u);   // domains 0..6 get no post-divider write
  // Without limits for the domain the divider path stays.
  NvMaxwellPllLimitSet none;
  CHECK(nvmaxwell_clk_calc(bar0, kCrystal, 0, 540001, 0, none, &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.khz, 600000u);
  CHECK_EQ(s.ssel, 0u);
  CHECK_EQ(s.ddiv, 0x80000007u);
  // A tie goes to the divider path: 600 MHz exactly is the divider's.
  CHECK(nvmaxwell_clk_calc(bar0, kCrystal, 0, 600000, 0, limits, &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.ssel, 0u);
  // The post-divider a domain 0..6 keeps is part of the result: field 5:0 = 2 halves the divider path.
  bar0.poke(0x137250, 0x80000002);
  CHECK(nvmaxwell_clk_calc(bar0, kCrystal, 0, 675000, 0, none, &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.khz, 337500u);
  bar0.poke(0x137250, 0);
  // Domains 3..6 have no PLL path (mask 0xff87).
  CHECK(nvmaxwell_clk_calc(bar0, kCrystal, 4, 540001, 540000, limits, &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.ssel, 0u);
  // Domain 8 with a source of bits 1:0 = 0: stage 7 (bits 30 and 8) cannot select the PLL, so only the divider path (crystal) is left.
  bar0.poke(0x137180, 0x100);
  CHECK(nvmaxwell_clk_calc(bar0, kCrystal, 8, 270000, 540000, limits, &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.khz, kCrystal);
  CHECK_EQ(s.ssel, 0u);
  // With bits 1:0 = 3: the divider path from VCO A (bit 8 cleared by stage 3; 2 * 2.7 GHz / 17) or PLL 0x1370e0's new output / 2.
  bar0.poke(0x137180, 0x103);
  CHECK(nvmaxwell_clk_calc(bar0, kCrystal, 8, 310500, 621000, limits, &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.khz, 310500u);
  CHECK_EQ(s.ssel, 1u << 8);
  CHECK_EQ(s.dsrc, 0x40000100u);
  CHECK_EQ(s.coef, 0u);
  CHECK_EQ(s.pll_khz, 0u);
  CHECK_EQ(s.mdiv, 0x80000200u);
  // Without a PLL 0x1370e0 output the divider path of domain 8 is the crystal through a post-divider.
  bar0.poke(0x137180, 0x100);
  CHECK(nvmaxwell_clk_calc(bar0, kCrystal, 8, 13500, 0, limits, &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.khz, 13500u);
  CHECK_EQ(s.ssel, 0u);
  CHECK_EQ(s.mdiv, 0x80000002u);
  // Domain 8 from VCO A (S = 3; bit 8 clear) with its current divider word (0x1371f0 enable, /2): 2.7 GHz / 2, then post /2.
  bar0.poke(0x137180, 0x103);
  bar0.poke(0x1371f0, 0x80000002);
  CHECK(nvmaxwell_clk_calc(bar0, kCrystal, 8, 675000, 0, limits, &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.khz, 675000u);
  CHECK_EQ(s.mdiv, 0x80000002u);
  // Target 0: not in the level.
  CHECK(nvmaxwell_clk_calc(bar0, kCrystal, 0, 0, 0, limits, &s) == NvMaxwellStatus::Ok);
  CHECK_EQ(s.khz, 0u);
  // A source that does not run (S bits 1:0 = 1) and nothing else: Unsupported.
  bar0.poke(0x137180, 1);
  CHECK(nvmaxwell_clk_calc(bar0, kCrystal, 8, 270000, 0, limits, &s) == NvMaxwellStatus::Unsupported);
  CHECK(nvmaxwell_clk_calc(bar0, kCrystal, 16, 270000, 0, limits, &s) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_clk_calc(bar0, kCrystal, 0, 270000, 0, limits, nullptr) == NvMaxwellStatus::BadArgument);
  nvmaxtest::Bar0 dead;
  dead.set_dead(true);
  CHECK(nvmaxwell_clk_calc(dead, kCrystal, 0, 540001, 0, limits, &s) == NvMaxwellStatus::DeviceLost);
}

void test_calc_level() {
  nvmaxtest::Bar0 bar0;
  vcos(bar0);
  const NvMaxwellPllLimitSet limits = limits_for_all();
  bar0.poke(0x137160, 3);
  bar0.poke(0x13717c, 3);
  bar0.poke(0x137180, 3);
  uint32_t khz[kNvMaxwellClockIndices] = {};
  khz[0] = 540001;   // gpc: PLL
  khz[7] = 621000;   // hubk06: PLL (N = 69, P = 3; VCO A / 8 is 675 MHz)
  khz[8] = 310500;   // hubk01: PLL 0x1370e0 / 2
  NvMaxwellClockLevel level;
  CHECK(nvmaxwell_clk_calc_level(bar0, kCrystal, khz, limits, &level) == NvMaxwellStatus::Ok);
  CHECK_EQ(level.index[0].ssel, 1u);
  CHECK_EQ(level.index[7].ssel, 1u << 7);
  CHECK_EQ(level.index[7].pll_khz, 621000u);
  CHECK_EQ(level.index[7].khz, 621000u);
  CHECK_EQ(level.index[8].ssel, 1u << 8);
  CHECK_EQ(level.index[8].khz, 310500u);
  CHECK_EQ(level.index[1].khz, 0u);
  // Hubk06 on its divider path: PLL 0x1370e0 goes off in stage 4, so hubk01 cannot take it.
  NvMaxwellPllLimitSet no7 = limits;
  no7.pll[7] = NvMaxwellPllLimit{};
  CHECK(nvmaxwell_clk_calc_level(bar0, kCrystal, khz, no7, &level) == NvMaxwellStatus::Ok);
  CHECK_EQ(level.index[7].ssel, 0u);
  CHECK_EQ(level.index[7].khz, 675000u);
  CHECK_EQ(level.index[8].ssel, 0u);
  CHECK_EQ(level.index[8].khz, 317647u);
  // Hubk06 not in the level: PLL 0x1370e0 as it runs now (crystal * 23).
  khz[7] = 0;
  bar0.poke(0x1370e0, 1);
  bar0.poke(0x1370e4, 1 << 16 | 23 << 8 | 1);
  CHECK(nvmaxwell_clk_calc_level(bar0, kCrystal, khz, limits, &level) == NvMaxwellStatus::Ok);
  CHECK_EQ(level.index[8].khz, 310500u);
  CHECK_EQ(level.index[8].ssel, 1u << 8);
  CHECK_EQ(level.index[8].mdiv, 0x80000200u);
  // An index outside the table of 15.1 is refused.
  khz[3] = 100000;
  CHECK(nvmaxwell_clk_calc_level(bar0, kCrystal, khz, limits, &level) == NvMaxwellStatus::BadArgument);
  khz[3] = 0;
  khz[9] = 100000;
  CHECK(nvmaxwell_clk_calc_level(bar0, kCrystal, khz, limits, &level) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_clk_calc_level(bar0, kCrystal, khz, limits, nullptr) == NvMaxwellStatus::BadArgument);
}

void test_pll_limits_lookup() {
  // No PLL limits table at all: every domain stays absent.
  std::vector<uint8_t> image(0x400, 0);
  image[0] = 0x55;
  image[1] = 0xaa;
  hardware::nv_vbios::NvVbiosRom rom;
  (void)rom.open(ConstByteView(image.data(), image.size()));
  hardware::nv_vbios::NvVbiosPllContext context;
  context.chipset = 0x117;
  context.crystal_khz = kCrystal;
  NvMaxwellPllLimitSet set = limits_for_all();
  nvmaxwell_clk_pll_limits(rom, 0, context, &set);
  for (const NvMaxwellPllLimit& l : set.pll) CHECK(!l.present);
  nvmaxwell_clk_pll_limits(rom, 0, context, nullptr);   // no crash
  // The field mapping from the VideoBios unit's limits.
  hardware::nv_vbios::NvVbiosPllLimits v;
  v.vco1_min = 1;
  v.vco1_max = 2;
  v.vco1_in_min = 3;
  v.vco1_in_max = 4;
  v.m1_min = 5;
  v.m1_max = 6;
  v.n1_min = 7;
  v.n1_max = 8;
  v.p_min = 9;
  v.p_max = 10;
  const NvMaxwellPllLimit l = nvmaxwell_clk_pll_limit(v);
  CHECK(l.present);
  CHECK_EQ(l.vco_min + l.vco_max * 10 + l.in_min * 100 + l.in_max * 1000, 4321u);
  CHECK_EQ(uint32_t{l.m_min} + l.m_max * 10u + l.n_min * 100u + l.n_max * 1000u, 8765u);
  CHECK_EQ(uint32_t{l.p_min} + l.p_max * 100u, 1009u);
}

// A board model for the programming stages: PLL locks follow their enable bit; the select register reads back as written.
struct ProgramBoard {
  nvmaxtest::Bar0 bar0;
  FakeDriverTime time;
  ProgramBoard() {
    vcos(bar0);
    for (uint32_t i : {0u, 1u, 2u, 7u}) lock_follows_enable(bar0, nvmaxwell_domain_pll(i));
  }
};

NvMaxwellClockLevel sample_level() {
  NvMaxwellClockLevel level;
  // gpc on the divider path, rop on its PLL, hubk06 on its PLL with a post-divider, hubk01 on the divider path with a post-divider.
  level.index[0] = {675000, 3, 0x80000006, 0, 0, 0, 0};
  level.index[1] = {540000, 0x40000100, 0, 0, 3u << 16 | 60u << 8 | 1u, 1u << 1, 540000};
  level.index[7] = {270000, 0x40000100, 0, 0x80000200, 3u << 16 | 60u << 8 | 1u, 1u << 7, 540000};
  level.index[8] = {13500, 0, 0x80000005, 0x80000002, 0, 0, 0};
  return level;
}

void test_program_order() {
  ProgramBoard b;
  b.bar0.poke(kNvMaxwellPllSelect, 1u << 0);   // gpc was on its PLL
  b.bar0.poke(0x137000, 0x15);                 // enabled, bits 2 and 4 set
  b.bar0.poke(0x1371d0, 0x7fffffc0);           // bits outside 0x8000003f are kept
  b.bar0.poke(0x137184, 0x7);                  // hubk01's source: not written (no stage writes 7..15's sources)
  b.bar0.poke(0x137270, 0x00000f00);
  b.bar0.poke(0x137180, 0x40000103);
  const NvMaxwellClockLevel level = sample_level();
  CHECK(nvmaxwell_clk_program(b.bar0, b.time, level) == NvMaxwellStatus::Ok);
  // Stage 1 (gpc only: rop has ssel), stage 2 (gpc, rop to the divider), stage 3 (7, 8: bit 8 off), stage 4 (PLLs of 0, 1, 7), stage 5
  // (post-dividers of 7, 8), stage 6 (rop to its PLL), stage 7 (hubk06 bits 30 and 8).
  CHECK(b.bar0.wrote_in_order({
      {0x1371d0, 0xffffffc6},                  // stage 1: mask 0x8000003f = 0x80000006
      {0x137160, 3},
      {kNvMaxwellPllSelect, 0},                // stage 2: gpc (and rop) to the divider
      {0x13717c, 0},                           // stage 3: hubk06 bit 8 cleared
      {0x137180, 0x40000003},                  // stage 3: hubk01
      {0x137024, 3u << 16 | 60u << 8 | 1u},    // stage 4: rop's coefficients ...
      {0x1370e4, 3u << 16 | 60u << 8 | 1u},    // ... then hubk06's
      {0x13726c, 0x80000200},                  // stage 5: hubk06 (PLL path, mask 0x80003f00)
      {0x137270, 0x80000f02},                  // stage 5: hubk01 (divider path, mask 0x8000003f): bits 13:8 kept
      {kNvMaxwellPllSelect, 2},                // stage 6: rop
      {0x13717c, 0x40000100},                  // stage 7: hubk06
  }));
  // Stage 4 on each PLL (the lock bit 17 is the model's status, masked out): bit 2 off, bit 0 off; with coefficients, enable, bit 4
  // off, (lock), bit 4 on, bit 2 on.
  const auto pll_writes = [&](uint32_t pll) {
    std::vector<uint64_t> w = b.bar0.writes_to(pll);
    for (uint64_t& v : w) v &= ~uint64_t{1u << 17};
    return w;
  };
  CHECK((pll_writes(0x137000) == std::vector<uint64_t>{0x11, 0x10}));
  CHECK((pll_writes(0x137020) == std::vector<uint64_t>{0, 0, 1, 1, 0x11, 0x15}));
  CHECK((pll_writes(0x1370e0) == std::vector<uint64_t>{0, 0, 1, 1, 0x11, 0x15}));
  CHECK_EQ(b.bar0.peek(0x137270), 0x80000f02u);
  CHECK(b.bar0.writes_to(0x137184).empty());
  CHECK(b.bar0.writes_to(0x1371f0).empty());   // hubk01's source divider: stage 1 is 0..6 only
  CHECK(b.bar0.writes_to(0x137250).empty());   // gpc's post-divider: stage 5 is 7..15 only
  CHECK(b.bar0.writes_to(0x137180).size() == 1);   // hubk01 is on the divider path: no stage 7
  CHECK_EQ(b.bar0.peek(kNvMaxwellPllSelect), 2u);
  CHECK(b.bar0.violations().empty());
}

void test_program_failures() {
  NvMaxwellClockLevel level = sample_level();
  {
    // The rop PLL never locks: Timeout after 2 s, and nothing after the PLL step of rop (no further PLL, no select).
    ProgramBoard b;
    b.bar0.define(0x137020).on_read([](uint64_t v) { return v & ~uint64_t{1u << 17}; });
    CHECK(nvmaxwell_clk_program(b.bar0, b.time, level) == NvMaxwellStatus::Timeout);
    CHECK(b.time.now_us() >= kNvMaxwellPollTimeoutUs);
    CHECK(b.bar0.writes_to(0x1370e4).empty());
    CHECK(b.bar0.writes_to(0x13726c).empty());
    CHECK_EQ(b.bar0.peek(kNvMaxwellPllSelect) & 2u, 0u);
  }
  {
    // The select never switches to the divider.
    ProgramBoard b;
    b.bar0.define(kNvMaxwellPllSelect).on_read([](uint64_t v) { return v | 1; });
    CHECK(nvmaxwell_clk_program(b.bar0, b.time, level) == NvMaxwellStatus::Timeout);
    CHECK(b.bar0.writes_to(0x13717c).empty());
  }
  {
    // A PRI error while waiting ends the wait at once.
    ProgramBoard b;
    b.bar0.define(kNvMaxwellPllSelect).on_read([](uint64_t) { return 0xbadf5040u; });
    CHECK(nvmaxwell_clk_program(b.bar0, b.time, level) == NvMaxwellStatus::PrivError);
    CHECK(b.time.now_us() < kNvMaxwellPollTimeoutUs);
  }
  {
    nvmaxtest::Bar0 dead;
    FakeDriverTime time;
    dead.set_dead(true);
    CHECK(nvmaxwell_clk_program(dead, time, level) == NvMaxwellStatus::DeviceLost);
  }
  {
    // An empty level writes nothing.
    ProgramBoard b;
    CHECK(nvmaxwell_clk_program(b.bar0, b.time, NvMaxwellClockLevel{}) == NvMaxwellStatus::Ok);
    CHECK(b.bar0.writes().empty());
  }
}

// A level computed and programmed, then read back through the read paths: the clocks the calculation promised are the ones running.
void test_round_trip() {
  ProgramBoard b;
  b.bar0.poke(0x137160, 3);
  b.bar0.poke(0x13717c, 3);
  b.bar0.poke(0x137180, 3);
  const NvMaxwellPllLimitSet limits = limits_for_all();
  uint32_t khz[kNvMaxwellClockIndices] = {};
  khz[0] = 675000;   // divider
  khz[1] = 540001;   // PLL
  khz[2] = 100000;   // fixed
  khz[7] = 621000;   // PLL
  khz[8] = 310500;   // PLL 0x1370e0 / 2
  khz[0xc] = 13500;  // divider path, crystal / 2
  NvMaxwellClockLevel level;
  CHECK(nvmaxwell_clk_calc_level(b.bar0, kCrystal, khz, limits, &level) == NvMaxwellStatus::Ok);
  CHECK(nvmaxwell_clk_program(b.bar0, b.time, level) == NvMaxwellStatus::Ok);
  for (uint32_t i : {0u, 1u, 2u, 7u, 8u, 0xcu}) {
    uint32_t got = 0;
    CHECK(nvmaxwell_clk_read_index(b.bar0, kCrystal, i, &got) == NvMaxwellStatus::Ok);
    CHECK_EQ(got, level.index[i].khz);
  }
  CHECK_EQ(level.index[1].khz, 540000u);
  CHECK_EQ(level.index[1].ssel, 2u);
  CHECK_EQ(level.index[7].ssel, 1u << 7);
  CHECK_EQ(level.index[8].ssel, 1u << 8);
  CHECK_EQ(level.index[0xc].khz, 13500u);
}

}  // namespace

int main() {
  test_read_sources();
  test_read_domains();
  test_read_memory();
  test_read_failures();
  test_divide_and_search();
  test_calc();
  test_calc_level();
  test_pll_limits_lookup();
  test_program_order();
  test_program_failures();
  test_round_trip();
  return nvmaxtest::report("NvMaxwellClockTest");
}
