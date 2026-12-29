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

// The clock tree of docs/Hardware/Nvidia/NVE0Kepler.md 15.1 on a BAR0 register model (NvKeplerClock): every read path (VCOs, the
// divider sources 0 / 108 MHz / 100 MHz / VCO with and without the divider, the domain PLLs and their references, the PLL select, the
// path-dependent post-divider field, the domains above 7 through PLL 0x1370e0, the memory PLLs with the fractional term and the bit-28
// P), the settings chosen for exact sources, divided VCOs, the PLL search against VBIOS-style limits, the hubk06 input of the upper
// domains, the seven programming stages with their masks in the document's order, a PLL that never locks, a select that never
// switches, and lost devices. The values are computed by hand from the document's formulas.
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerClock.hpp"

using namespace hardware::nv_kepler;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

namespace {

constexpr uint32_t kCrystal = 27000;

// VCO A (0xe800) at 27 MHz x 100 = 2.7 GHz; VCO B (0xe820) at 27 MHz x 60 = 1.62 GHz.
void vcos(RegisterModel& m) {
  m.poke(0x00e800, 1);
  m.poke(0x00e804, (100u << 8) | 1);
  m.poke(0x00e820, 1);
  m.poke(0x00e824, (60u << 8) | 1);
}

void reading() {
  RegisterModel m("bar0", nvktest::kBar0Bytes);
  FakeDriverTime time;
  uint32_t khz = 0;
  // VCOs: P forced to 1 (bits 21:16 ignored); a disabled one gives 0.
  vcos(m);
  m.poke(0x00e804, (5u << 16) | (100u << 8) | 1);
  CHECK(nvk_clk_read_pll(m, kCrystal, 0x00e800, &khz) == NvKeplerStatus::Ok && khz == 2700000);
  m.poke(0x00e820, 0);
  CHECK(nvk_clk_read_pll(m, kCrystal, 0x00e820, &khz) == NvKeplerStatus::Ok && khz == 0);
  m.poke(0x00e820, 1);
  // Divider sources.
  m.poke(0x137160, 0x0);
  CHECK(nvk_clk_read_divider(m, kCrystal, 0x137160, 0x1371d0, &khz) == NvKeplerStatus::Ok && khz == 27000);
  m.poke(0x137160, 0x00030000);
  CHECK(nvk_clk_read_divider(m, kCrystal, 0x137160, 0x1371d0, &khz) == NvKeplerStatus::Ok && khz == 108000);
  m.poke(0x137160, 0x2);
  CHECK(nvk_clk_read_divider(m, kCrystal, 0x137160, 0x1371d0, &khz) == NvKeplerStatus::Ok && khz == 100000);
  m.poke(0x137160, 0x1);   // not described: 0
  CHECK(nvk_clk_read_divider(m, kCrystal, 0x137160, 0x1371d0, &khz) == NvKeplerStatus::Ok && khz == 0);
  m.poke(0x137160, 0x3);   // VCO A, divider off
  m.poke(0x1371d0, 0x4);
  CHECK(nvk_clk_read_divider(m, kCrystal, 0x137160, 0x1371d0, &khz) == NvKeplerStatus::Ok && khz == 2700000);
  m.poke(0x1371d0, 0x80000004);   // 2 * 2.7 GHz / 6
  CHECK(nvk_clk_read_divider(m, kCrystal, 0x137160, 0x1371d0, &khz) == NvKeplerStatus::Ok && khz == 900000);
  m.poke(0x137160, 0x103);        // VCO B: 2 * 1.62 GHz / 6
  CHECK(nvk_clk_read_divider(m, kCrystal, 0x137160, 0x1371d0, &khz) == NvKeplerStatus::Ok && khz == 540000);
  CHECK(nvk_clk_read_vco(m, kCrystal, 0x137160, &khz) == NvKeplerStatus::Ok && khz == 1620000);

  // Domain 0 on the divider path: VCO A / ((2 + 2) / 2), post-divider bit 31 with the divider field (bits 5:0) 2: / 2.
  m.poke(0x137100, 0);
  m.poke(0x137160, 0x3);
  m.poke(0x1371d0, 0x80000002);
  m.poke(0x137250, 0x80000f02);   // bits 13:8 (PLL field) must not count here
  CHECK(nvk_clk_read(m, kCrystal, NvKeplerClockDomain::Gpc, &khz) == NvKeplerStatus::Ok && khz == 675000);
  // Domain 0 on its PLL: ref 0x137120 = 108 MHz, N 20, M 1, P 2 -> 1.08 GHz; post field (bits 13:8) 0x0f -> 2 * 1.08 GHz / 17.
  m.poke(0x137100, 0x1);
  m.poke(0x137000, 0x1);
  m.poke(0x137004, (2u << 16) | (20u << 8) | 1);
  m.poke(0x137120, 0x00030000);
  CHECK(nvk_clk_read(m, kCrystal, NvKeplerClockDomain::Gpc, &khz) == NvKeplerStatus::Ok && khz == 2160000 / 17);
  m.poke(0x137250, 0);   // post-divider off
  CHECK(nvk_clk_read(m, kCrystal, NvKeplerClockDomain::Gpc, &khz) == NvKeplerStatus::Ok && khz == 1080000);
  m.poke(0x137000, 0x0);   // PLL disabled
  CHECK(nvk_clk_read(m, kCrystal, NvKeplerClockDomain::Gpc, &khz) == NvKeplerStatus::Ok && khz == 0);
  m.poke(0x137004, (0u << 16) | (20u << 8) | 1);   // P = 0: 0, no division by zero
  m.poke(0x137000, 0x1);
  CHECK(nvk_clk_read(m, kCrystal, NvKeplerClockDomain::Gpc, &khz) == NvKeplerStatus::Ok && khz == 0);

  // Domain 8 (hubk01): S bits 1:0 = 3 with bit 8 and bit 30: PLL 0x1370e0 (ref 100 MHz, N 9, M 1, P 1 = 900 MHz), PLL post field.
  m.poke(0x1370e0, 1);
  m.poke(0x1370e4, (1u << 16) | (9u << 8) | 1);
  m.poke(0x137120 + 7 * 4, 0x2);
  m.poke(0x137160 + 8 * 4, 0x40000103);
  m.poke(0x137250 + 8 * 4, 0x80000100);   // bits 13:8 = 1: 2 * 900 / 3
  CHECK(nvk_clk_read(m, kCrystal, NvKeplerClockDomain::Hubk01, &khz) == NvKeplerStatus::Ok && khz == 600000);
  // Bit 30 clear: the divider output (VCO B through 0x1371d0 + 8 * 4 off = 1.62 GHz), still with the PLL post field.
  m.poke(0x137160 + 8 * 4, 0x00000103);
  CHECK(nvk_clk_read(m, kCrystal, NvKeplerClockDomain::Hubk01, &khz) == NvKeplerStatus::Ok && khz == 1080000);
  // Not 3-with-bit-8: the divider path and the divider field (bits 5:0 = 0: / 1).
  m.poke(0x137160 + 8 * 4, 0x00000002);
  CHECK(nvk_clk_read(m, kCrystal, NvKeplerClockDomain::Hubk01, &khz) == NvKeplerStatus::Ok && khz == 100000);

  // Memory: 0x1373f4 = 1 reads the reference PLL 0x132020 (ref 27 MHz, N 20, M 1, P 1, fN 0 -> 27000 * 20 + 4096 * 27000 >> 13),
  // 2 the memory PLL 0x132000 (that output, N 10, M 1, bit 28: P 2).
  m.poke(0x132020, 1);
  m.poke(0x132024, (1u << 16) | (20u << 8) | 1);
  m.poke(0x132030, 0x00000000);
  m.poke(0x137320, 0x0);
  m.poke(0x132000, 1);
  m.poke(0x132004, (1u << 28) | (10u << 8) | 1);
  m.poke(0x1373f4, 1);
  CHECK(nvk_clk_read(m, kCrystal, NvKeplerClockDomain::Mem, &khz) == NvKeplerStatus::Ok && khz == 553500);
  m.poke(0x1373f4, 2);
  CHECK(nvk_clk_read(m, kCrystal, NvKeplerClockDomain::Mem, &khz) == NvKeplerStatus::Ok && khz == 2767500);
  // fN = -4096 (0xf000): the fractional term vanishes (16-bit sum).
  m.poke(0x132030, 0xf0000000);
  m.poke(0x1373f4, 1);
  CHECK(nvk_clk_read(m, kCrystal, NvKeplerClockDomain::Mem, &khz) == NvKeplerStatus::Ok && khz == 540000);
  m.poke(0x1373f4, 0);
  CHECK(nvk_clk_read(m, kCrystal, NvKeplerClockDomain::Mem, &khz) == NvKeplerStatus::Ok && khz == 0);

  CHECK(nvk_clk_read_index(m, kCrystal, 16, &khz) == NvKeplerStatus::BadArgument);
  CHECK(nvk_clk_read(m, kCrystal, NvKeplerClockDomain::Count, &khz) == NvKeplerStatus::BadArgument);
  m.set_dead(true);
  CHECK(nvk_clk_read(m, kCrystal, NvKeplerClockDomain::Gpc, &khz) == NvKeplerStatus::DeviceLost);
  CHECK(nvk_clk_read(m, kCrystal, NvKeplerClockDomain::Mem, &khz) == NvKeplerStatus::DeviceLost);
  (void)time;
}

NvKeplerPllLimitSet limits() {
  NvKeplerPllLimitSet set;
  for (uint32_t i = 0; i < 8; ++i) {
    set.present[i] = true;
    hardware::nv_vbios::NvVbiosPllLimits& l = set.limits[i];
    l.version = 0x30;
    l.vco1_min = 1000000;
    l.vco1_max = 2000000;
    l.vco1_in_min = 10000;
    l.vco1_in_max = 30000;
    l.m1_min = 1;
    l.m1_max = 5;
    l.n1_min = 20;
    l.n1_max = 255;
    l.p_min = 1;
    l.p_max = 6;
  }
  return set;
}

void choosing() {
  RegisterModel m("bar0", nvktest::kBar0Bytes);
  vcos(m);
  const NvKeplerPllLimitSet set = limits();
  NvKeplerClockSetting c;
  // Exact sources: 108 MHz (dsrc 0x00030000), 100 MHz (2), 27 MHz (0); nothing divided.
  CHECK(nvk_clk_calc(m, kCrystal, 1, 108000, 0, set, &c) == NvKeplerStatus::Ok);
  CHECK(c.khz == 108000 && c.dsrc == 0x00030000 && c.ddiv == 0 && c.mdiv == 0 && c.ssel == 0 && c.coef == 0);
  CHECK(nvk_clk_calc(m, kCrystal, 2, 100000, 0, set, &c) == NvKeplerStatus::Ok && c.khz == 100000 && c.dsrc == 2);
  CHECK(nvk_clk_calc(m, kCrystal, 0xc, 27000, 0, set, &c) == NvKeplerStatus::Ok && c.khz == 27000 && c.dsrc == 0);
  // 450 MHz from VCO A (2.7 GHz): source divider 12 (field 10), exact, so no PLL.
  m.poke(0x137160, 0);
  CHECK(nvk_clk_calc(m, kCrystal, 0, 450000, 0, set, &c) == NvKeplerStatus::Ok);
  CHECK(c.khz == 450000 && c.dsrc == 3 && c.ddiv == 0x8000000a && c.mdiv == 0 && c.ssel == 0);
  // The source register names VCO B: the written source keeps bit 8; 1.62 GHz / (2 * 1.62 / 0.54 = 6) = 540 MHz.
  m.poke(0x137160, 0x103);
  CHECK(nvk_clk_calc(m, kCrystal, 0, 540000, 0, set, &c) == NvKeplerStatus::Ok && c.dsrc == 0x103 && c.ddiv == 0x80000004 && c.khz == 540000);
  m.poke(0x137160, 0);
  // 500 MHz: the divider path gives 540 MHz; the PLL (ref 27 MHz from 0x137120 = 0, P = 2 GHz / 500 MHz = 4, M 1 .. 3) gives
  // N 74 at M 1: 27000 * 74 / 4 = 499.5 MHz, closer: the PLL path.
  m.poke(0x137120, 0);
  CHECK(nvk_clk_calc(m, kCrystal, 0, 500000, 0, set, &c) == NvKeplerStatus::Ok);
  CHECK(c.khz == 499500 && c.ssel == 1 && c.dsrc == 0x40000100 && c.ddiv == 0 && c.mdiv == 0);
  CHECK(c.coef == ((4u << 16) | (74u << 8) | 1u));
  // Without limits for the domain: the divider path only.
  NvKeplerPllLimitSet none;
  CHECK(nvk_clk_calc(m, kCrystal, 0, 500000, 0, none, &c) == NvKeplerStatus::Ok && c.khz == 540000 && c.ssel == 0 && c.coef == 0);
  // Domain 3 is outside 0xff87: no PLL path even with limits.
  CHECK(nvk_clk_calc(m, kCrystal, 3, 500000, 0, set, &c) == NvKeplerStatus::Ok && c.ssel == 0 && c.khz == 540000);
  // Domain 8, 250 MHz: VCO A / 21 (no source divider above 7) = 257.142 MHz; the PLL path takes hubk06 (500 MHz) / 2 = exact.
  CHECK(nvk_clk_calc(m, kCrystal, 8, 250000, 500000, set, &c) == NvKeplerStatus::Ok);
  CHECK(c.khz == 250000 && c.ssel == (1u << 8) && c.coef == 0 && c.mdiv == (0x80000000u | (2u << 8)));
  // Domain 8, 270 MHz: VCO A / 20 exactly: the divider path, post-divider field 18.
  CHECK(nvk_clk_calc(m, kCrystal, 8, 270000, 500000, set, &c) == NvKeplerStatus::Ok);
  CHECK(c.khz == 270000 && c.ssel == 0 && c.dsrc == 3 && c.ddiv == 0 && c.mdiv == 0x80000012);
  // A frequency of 0: not part of the level.
  CHECK(nvk_clk_calc(m, kCrystal, 0, 0, 0, set, &c) == NvKeplerStatus::Ok && c.khz == 0 && c.dsrc == 0);
  CHECK(nvk_clk_calc(m, kCrystal, 16, 100000, 0, set, &c) == NvKeplerStatus::BadArgument);

  // A whole level: hubk06 first, its frequency feeds domain 8.
  uint32_t khz[kNvKeplerClockIndices] = {};
  khz[7] = 500000;
  khz[8] = 250000;
  khz[1] = 108000;
  NvKeplerClockLevel level;
  CHECK(nvk_clk_calc_level(m, kCrystal, khz, set, &level) == NvKeplerStatus::Ok);
  CHECK(level.index[8].ssel == (1u << 8) && level.index[8].khz == 250000 && level.index[1].dsrc == 0x00030000);
  CHECK(level.index[0].khz == 0 && level.index[2].khz == 0);

  // From a VBIOS P-state: positions 0 gpc, 1 hubk07, 2 rop, 3 mem, 4 hubk06, 5 hubk01, 6 vdec, 7 pmu.
  hardware::nv_vbios::NvVbiosPstate pstate;
  pstate.domain_count = 8;
  const uint32_t mhz[8] = {705, 324, 540, 3004, 405, 270, 405, 324};
  for (uint32_t i = 0; i < 8; ++i) pstate.domain_khz[i] = mhz[i] * 1000;
  uint32_t mem = 0;
  CHECK(nvk_clk_level_from_pstate(pstate, khz, &mem) == NvKeplerStatus::Ok && mem == 3004000);
  CHECK(khz[0] == 705000 && khz[2] == 324000 && khz[1] == 540000 && khz[7] == 405000 && khz[8] == 270000 && khz[0xe] == 405000 &&
        khz[0xc] == 324000 && khz[3] == 0);
  pstate.domain_count = 0;
  CHECK(nvk_clk_level_from_pstate(pstate, khz, &mem) == NvKeplerStatus::BadFirmware);
  m.set_dead(true);
  CHECK(nvk_clk_calc(m, kCrystal, 0, 500000, 0, set, &c) == NvKeplerStatus::DeviceLost);
}

void programming() {
  RegisterModel m("bar0", nvktest::kBar0Bytes);
  FakeDriverTime time;
  // The domain PLLs lock as soon as they are enabled.
  m.define(0x137000).on_write([&](uint64_t v) { m.poke(0x137000, (v & 1) ? (v | (1u << 17)) : (v & ~uint64_t{1u << 17})); });
  m.poke(0x137100, 0x3);            // domains 0 and 1 on their PLLs before the change
  m.poke(0x137250 + 8 * 4, 0x00001f3f);
  NvKeplerClockLevel level;
  level.index[0] = {499500, 0x40000100, 0, 0, (4u << 16) | (74u << 8) | 1u, 1u << 0};
  level.index[1] = {100000, 2, 0, 0, 0, 0};
  level.index[8] = {250000, 0x40000100, 0, 0x80000200, 0, 1u << 8};
  level.index[0xc] = {27000, 0, 0, 0, 0, 0};
  CHECK(nvk_clk_program(m, time, level) == NvKeplerStatus::Ok);
  const std::vector<RegisterModel::Write> want = {
      // Stage 1 (0x7f): domain 1's divider and source.
      {0x1371d4, 0}, {0x137164, 2},
      // Stage 2 (0x7f): both to the divider path.
      {0x137100, 0x2}, {0x137100, 0x0},
      // Stage 3 (0xff80): bit 8 of the upper domains' sources.
      {0x137180, 0}, {0x137190, 0},
      // Stage 4 (0xff): domain 0's PLL programmed and locked; domain 1's switched off.
      {0x137000, 0}, {0x137000, 0}, {0x137004, (4u << 16) | (74u << 8) | 1u}, {0x137000, 1}, {0x137000, 0x20001},
      {0x137000, 0x20011}, {0x137000, 0x20015}, {0x137020, 0}, {0x137020, 0},
      // Stage 5 (0xff80): post-dividers, PLL field for domain 8, divider field for 0xc.
      {0x137270, 0x8000023f}, {0x137280, 0},
      // Stage 6 (0x7f): domain 0 back on its PLL.
      {0x137100, 0x1},
      // Stage 7 (0xff80): domain 8 to the PLL of domain 7.
      {0x137180, 0x40000000}, {0x137180, 0x40000100},
  };
  CHECK(m.wrote_exactly(want));
  if (!m.wrote_exactly(want)) nvktest::dump_from(m, 0);

  // A PLL that never locks: Timeout after 2 s, the select is not set again.
  {
    RegisterModel dead_lock("bar0", nvktest::kBar0Bytes);
    FakeDriverTime t;
    NvKeplerClockLevel one;
    one.index[0] = level.index[0];
    CHECK(nvk_clk_program(dead_lock, t, one) == NvKeplerStatus::Timeout);
    CHECK(dead_lock.writes_to(0x137004).size() == 1 && dead_lock.peek(0x137100) == 0);
  }
  // A select that never switches back to the divider.
  {
    RegisterModel stuck("bar0", nvktest::kBar0Bytes);
    FakeDriverTime t;
    stuck.define(0x137100).read_only();
    stuck.poke(0x137100, 0x1);
    NvKeplerClockLevel one;
    one.index[0] = level.index[0];
    CHECK(nvk_clk_program(stuck, t, one) == NvKeplerStatus::Timeout && stuck.writes_to(0x137004).empty());
  }
  // A lost device while waiting.
  {
    RegisterModel gone("bar0", nvktest::kBar0Bytes);
    FakeDriverTime t;
    gone.poke(0x137100, 0x1);
    gone.set_dead(true);
    NvKeplerClockLevel one;
    one.index[0] = level.index[0];
    CHECK(nvk_clk_program(gone, t, one) == NvKeplerStatus::DeviceLost);
  }
  // An empty level writes nothing.
  {
    RegisterModel quiet("bar0", nvktest::kBar0Bytes);
    FakeDriverTime t;
    CHECK(nvk_clk_program(quiet, t, NvKeplerClockLevel{}) == NvKeplerStatus::Ok && quiet.writes().empty());
  }
}

}  // namespace

int main() {
  reading();
  choosing();
  programming();
  return nvktest::report("NvKeplerClockTest");
}
