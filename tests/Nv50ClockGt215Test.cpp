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

// I3a of the NV50 unit: GT215-family and MCP89 engine reclocking against docs/Hardware/Nvidia/NV50Tesla.md 15.3 steps 1-7. A register
// model of the clock tree (the PLLs report lock while enabled, 0x2504 bit 4 follows the halt request, 0x251c reports every engine
// idle) runs the sequence; the clocks are then read back through the unit's own 15.3 clock read (I1), so the plan, the programming and
// the read rules have to agree. The expected values are worked out by hand in the comments:
//  - the divider rule of step 1 (27/100/108 MHz words, sdiv from the VCO, the "prefer slower" step, sdiv > 4, the 6-bit field);
//  - the PLL search of step 1 (P from the VCO maximum, the M range from the input limits, the nearest N, the smallest error);
//  - core by divider and by PLL with core_intm first, fb_delay before a faster and after a slower core, shader, display, vdec, both
//    host forms; the order of steps 2-7 (halt, PFIFO pause, clocks, PFIFO resume, release);
//  - the failures: a pending interrupt or busy engines (Timeout, nothing changed, PFIFO resumed if it was paused), a PLL that does not
//    lock (LockFailed, the PLL left bypassed, the other domains still set), refusals and a dead device.
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNv50Check.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Clock.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50ClockGt215.hpp"

using namespace hardware::nv_nv50;
using drivertest::EventLog;
using drivertest::RegisterModel;

namespace {

constexpr uint32_t kCrystal = 27000;
constexpr uint32_t kVcoSource = 0x00003021;   // VCO path (3), VCO = PLL 0xe820 (2), bit 0; disabled (bit 8 clear)

struct Rig {
  explicit Rig(uint16_t chipset, bool lock = true) : chip(nv50test::chip(chipset)) {
    bar0.poke(0, (uint32_t{chipset} << 20) | 0xa1);
    // Reference PLL 0xe820: 27000 x 60 / 1 = 1620000 (MCP89: its 0x471c reference instead of the crystal).
    bar0.poke(0x00e820, 1);
    bar0.poke(0x00e824, (60u << 8) | 1);
    for (uint32_t idx : {0x00u, 0x01u, 0x10u, 0x11u, 0x1du, 0x20u, 0x21u}) bar0.poke(0x004120 + idx * 4, kVcoSource);
    // Core and shader PLLs bypassed at first, running from src1 (idx 0x10 / 0x11) with a divider of 8: 405000.
    bar0.poke(0x004160, kVcoSource | 0x100 | (6u << 16));
    bar0.poke(0x004164, kVcoSource | 0x100 | (6u << 16));
    bar0.poke(0x004200, 0x19);
    bar0.poke(0x004220, 0x19);
    bar0.poke(0x10002c, 20);
    bar0.poke(0x020060, 0x00070000);
    bar0.poke(0x00251c, 0x3f);
    bar0.poke(0x002500, 1);
    bar0.poke(0x003250, 1);
    for (uint32_t pll : {0x004200u, 0x004220u}) {
      bar0.define(pll).on_read([lock](uint64_t v) { return lock && (v & 1) ? v | (1u << 17) : v & ~uint64_t{1u << 17}; });
    }
    bar0.define(0x002504).on_read([](uint64_t v) { return (v & 1) ? v | 0x10 : v & ~uint64_t{0x10}; });
  }
  Nv50Clocks read() {
    Nv50Clocks c;
    CHECK(nv50_clock_read(chip, bar0, kCrystal, &c));
    return c;
  }
  int64_t at(uint32_t reg, uint32_t value) const { return log.find("bar0 w " + drivertest::hex(reg) + " " + drivertest::hex(value)); }
  int64_t first_write(uint32_t reg) const {
    const std::string prefix = "bar0 w " + drivertest::hex(reg) + " ";
    for (uint64_t i = 0; i < log.events.size(); ++i)
      if (log.events[i].compare(0, prefix.size(), prefix) == 0) return static_cast<int64_t>(i);
    return -1;
  }
  Nv50Chip chip;
  EventLog log;
  RegisterModel bar0{"bar0", 0x1000000, &log};
  drivertest::FakeDriverTime time;
};

Nv50Gt215PllLimits core_limits() {
  Nv50Gt215PllLimits l;
  l.ref_khz = 108000;
  l.vco_max = 1400000;
  l.in_min = 5000;
  l.in_max = 54000;
  l.m_min = 1;
  l.m_max = 255;
  l.n_min = 8;
  l.n_max = 255;
  l.p_min = 1;
  l.p_max = 63;
  return l;
}

void divider_rule() {
  Rig r(0xa3);
  uint32_t word = 0, khz = 0;
  // The fixed words.
  CHECK(nv50_gt215_divider(r.bar0, kCrystal, kCrystal, 0x20, 27000, &word, &khz) && word == 0x100 && khz == 27000);
  CHECK(nv50_gt215_divider(r.bar0, kCrystal, kCrystal, 0x20, 100000, &word, &khz) && word == 0x2100 && khz == 100000);
  CHECK(nv50_gt215_divider(r.bar0, kCrystal, kCrystal, 0x20, 108000, &word, &khz) && word == 0x2140 && khz == 108000);
  // 2 x 1620000 / 162000 = 20: ((20 - 2) << 16) | 0x3100.
  CHECK(nv50_gt215_divider(r.bar0, kCrystal, kCrystal, 0x20, 162000, &word, &khz) && word == 0x00123100 && khz == 162000);
  // 2 x 1620000 / 600000 = 5 gives 648000, more than 603000: sdiv 6, 540000 (the slower clock).
  CHECK(nv50_gt215_divider(r.bar0, kCrystal, kCrystal, 0x20, 600000, &word, &khz) && word == 0x00043100 && khz == 540000);
  // 2 x 1620000 / 810000 = 4, exact: sdiv 4 is not usable.
  CHECK(!nv50_gt215_divider(r.bar0, kCrystal, kCrystal, 0x20, 810000, &word, &khz));
  // 1 MHz: sdiv capped at 65 gives 49846 > 4000, sdiv 66 does not fit the 6-bit field.
  CHECK(!nv50_gt215_divider(r.bar0, kCrystal, kCrystal, 0x20, 1000, &word, &khz));
  // VCO selection 1 (none), and a VCO PLL that is off.
  r.bar0.poke(0x004120 + 0x20 * 4, 0x3111);
  CHECK(!nv50_gt215_divider(r.bar0, kCrystal, kCrystal, 0x20, 162000, &word, &khz));
  r.bar0.poke(0x004120 + 0x20 * 4, kVcoSource);
  r.bar0.poke(0x00e820, 0);
  CHECK(!nv50_gt215_divider(r.bar0, kCrystal, kCrystal, 0x20, 162000, &word, &khz));
  // VCO selection 0: the crystal; 2 x 27000 / 9000 = 6.
  r.bar0.poke(0x004120 + 0x20 * 4, 0x3101);
  CHECK(nv50_gt215_divider(r.bar0, kCrystal, kCrystal, 0x20, 9000, &word, &khz) && word == 0x00043100 && khz == 9000);
  CHECK(!nv50_gt215_divider(r.bar0, kCrystal, kCrystal, 0x20, 0, &word, &khz));
  CHECK(!nv50_gt215_divider(r.bar0, kCrystal, kCrystal, 0x20, 9000, nullptr, &khz));
}

void pll_search() {
  uint32_t khz = 0;
  // 600000 from 108000: P = 1400000 / 600000 = 2, M 3..22; M = 9, N = 100 is exact.
  CHECK(nv50_gt215_pll_search(core_limits(), 600000, &khz) == 0x00026409 && khz == 600000);
  // 610000: P 2; the smallest error over M 3..22 is M = 17, N = 192: 108000 x 192 / 34 = 609882 (118 off).
  CHECK(nv50_gt215_pll_search(core_limits(), 610000, &khz) == ((2u << 16) | (192u << 8) | 17u) && khz == 609882);
  // P clamped to the table's maximum: 100000 with p_max 4 (1400000 / 100000 = 14).
  Nv50Gt215PllLimits l = core_limits();
  l.p_max = 4;
  // M = 17, N = 63: 108000 x 63 / 68 = 100058.
  CHECK(nv50_gt215_pll_search(l, 100000, &khz) == ((4u << 16) | (63u << 8) | 17u) && khz == 100058);
  // N above the maximum on the first M: nothing.
  l = core_limits();
  l.n_max = 10;
  CHECK(nv50_gt215_pll_search(l, 600000, &khz) == 0);
  l = core_limits();
  l.in_min = 0;
  CHECK(nv50_gt215_pll_search(l, 600000, &khz) == 0);
  CHECK(nv50_gt215_pll_search(core_limits(), 0, &khz) == 0);
}

void core_by_divider() {
  Rig r(0xa3);
  r.bar0.poke(0x004200, 0x01);   // the PLL running (not bypassed) to see the divider path take over
  r.bar0.poke(0x004204, (2u << 16) | (10u << 8) | 1);
  Nv50Gt215ClockTarget target;
  target.core = 405000;   // 2 x 1620000 / 8
  Nv50Gt215ClockPlan plan;
  CHECK(nv50_gt215_clock_set(r.chip, r.bar0, r.time, kCrystal, core_limits(), core_limits(), target, &plan) == Nv50ClockStatus::Ok);
  CHECK(plan.core.set && !plan.core.pll && plan.core.word == 0x00063100 && plan.core.khz == 405000 && !plan.core_intermediate.set);
  CHECK(plan.core.fb_delay == 27);   // (405000 + 7566) / 15133
  CHECK(r.read().core == 405000);
  // src1 = (0x3121 | 0x100 | 6 << 16) under 0x3f3141 with 0x101 | word; ctrl bits 3 and 4; then bit 0 cleared; src0 disabled.
  CHECK(r.bar0.peek(0x004160) == 0x00063121);
  CHECK((r.bar0.peek(0x004200) & 0x19) == 0x18 && (r.bar0.peek(0x004120) & 0x101) == 0);
  // fb_delay 20 -> 27 is written before the core changes.
  CHECK(r.bar0.peek(0x10002c) == 27 && r.at(0x10002c, 27) >= 0 && r.at(0x10002c, 27) < r.first_write(0x004160));
  // Steps 2 and 7 around it.
  CHECK(r.log.in_order({"bar0 w 0x20060 0x0", "bar0 w 0x2504 0x1", "bar0 w 0x2500 0x0", "bar0 w 0x3250 0x0", "bar0 w 0x3258 0x0",
                        "bar0 w 0x10002c 0x1b", "bar0 w 0x3250 0x1", "bar0 w 0x2500 0x1", "bar0 w 0x2504 0x10",
                        "bar0 w 0x20060 0x40000"}));
  CHECK(r.bar0.peek(0x020060) == 0x00040000 && (r.bar0.peek(0x002504) & 1) == 0);
  CHECK(r.time.total_delay_us() >= 20);
}

void core_by_pll() {
  Rig r(0xa3);
  r.bar0.poke(0x10002c, 60);
  Nv50Gt215ClockTarget target;
  target.core = 600000;               // no divider within -2 .. +3 MHz (540000 is the nearest below)
  target.core_intermediate = 324000;  // 2 x 1620000 / 10
  Nv50Gt215ClockPlan plan;
  CHECK(nv50_gt215_clock_set(r.chip, r.bar0, r.time, kCrystal, core_limits(), core_limits(), target, &plan) == Nv50ClockStatus::Ok);
  CHECK(plan.core.pll && plan.core.word == 0x2140 && plan.core.coef == 0x00026409 && plan.core.khz == 600000);
  CHECK(plan.core_intermediate.set && !plan.core_intermediate.pll && plan.core_intermediate.word == 0x00083100);
  CHECK(plan.core.fb_delay == 40 && plan.core_intermediate.fb_delay == 21);   // (600000 + 7566) / 15133, (324000 + 7566) / 15133
  // Read back: PLL 0x4200 enabled, not bypassed, input source 0 = 108 MHz: 108000 x 100 / (9 x 2).
  CHECK(r.read().core == 600000);
  CHECK(r.bar0.peek(0x004204) == 0x00026409 && (r.bar0.peek(0x004200) & 0x19) == 0x11);
  CHECK((r.bar0.peek(0x004160) & 0x101) == 0);   // src1 disabled
  // The intermediate first (src1 = its divider word), then the PLL. fb_delay 60 -> 21 after the intermediate (slower), 21 -> 40 before
  // the PLL (faster).
  const int64_t intm = r.at(0x004160, 0x00083121), coef = r.at(0x004204, 0x00026409);
  CHECK(intm >= 0 && coef > intm);
  CHECK(r.at(0x10002c, 21) > intm && r.at(0x10002c, 40) > r.at(0x10002c, 21) && r.at(0x10002c, 40) < coef && r.bar0.peek(0x10002c) == 40);
  // Without the intermediate clock: refused before anything is written.
  Rig q(0xa3);
  target.core_intermediate = 0;
  CHECK(nv50_gt215_clock_plan(q.chip, q.bar0, kCrystal, core_limits(), core_limits(), target, &plan) == Nv50ClockStatus::BadArgument);
  // A PLL reference that no divider gives exactly (2 x 1620000 / 50000 = 64 -> 50625, not 50000).
  Nv50Gt215PllLimits odd = core_limits();
  odd.ref_khz = 50000;
  target.core_intermediate = 324000;
  CHECK(nv50_gt215_clock_plan(q.chip, q.bar0, kCrystal, odd, core_limits(), target, &plan) == Nv50ClockStatus::NoSolution);
  CHECK(q.first_write(0x004200) < 0 && q.first_write(0x020060) < 0);
}

void other_domains() {
  Rig r(0xa3);
  Nv50Gt215ClockTarget target;
  target.shader = 540000;   // divider 6
  target.display = 162000;  // divider 20
  target.vdec = 27000;      // the crystal word
  target.host = 277000;     // the fixed output
  Nv50Gt215ClockPlan plan;
  CHECK(nv50_gt215_clock_set(r.chip, r.bar0, r.time, kCrystal, core_limits(), core_limits(), target, &plan) == Nv50ClockStatus::Ok);
  CHECK(plan.host_fixed && !plan.core.set);
  Nv50Clocks c = r.read();
  CHECK(c.shader == 540000 && c.display == 162000 && c.vdec == 27000 && c.host == 277000 && c.core == 405000);
  CHECK((r.bar0.peek(0x00c040) & 0x30000000) == 0x20000000 && (r.bar0.peek(0x004194) & 0x101) == 0 && r.bar0.peek(0x00c044) == 0x3e);
  CHECK(r.first_write(0x10002c) < 0 && r.first_write(0x004200) < 0);   // core untouched
  // Host by a divider while the fixed output is selected (bits 29:28 = 3): source 0x1d programmed, the selection cleared.
  Rig h(0xa3);
  h.bar0.poke(0x00c040, 0x30000000);
  Nv50Gt215ClockTarget host;
  host.host = 180000;   // 2 x 1620000 / 18
  CHECK(nv50_gt215_clock_set(h.chip, h.bar0, h.time, kCrystal, core_limits(), core_limits(), host) == Nv50ClockStatus::Ok);
  c = h.read();
  CHECK(c.host == 180000 && (h.bar0.peek(0x00c040) & 0x30000000) == 0 && h.bar0.peek(0x00c044) == 0x3e);
  // MCP89: the reference PLL runs from 0x471c x 1000 (25 MHz): VCO 1500000, display 2 x 1500000 / 20 = 150000.
  Rig m(0xaf);
  m.bar0.poke(0x00471c, 25);
  Nv50Gt215ClockTarget display;
  display.display = 150000;
  CHECK(nv50_gt215_clock_set(m.chip, m.bar0, m.time, kCrystal, core_limits(), core_limits(), display, &plan) == Nv50ClockStatus::Ok);
  CHECK(plan.display.word == 0x00123100 && m.read().display == 150000);
  // A display clock no divider reaches.
  display.display = 1000;
  CHECK(nv50_gt215_clock_plan(m.chip, m.bar0, kCrystal, core_limits(), core_limits(), display, &plan) == Nv50ClockStatus::NoSolution);
}

void failures() {
  Nv50Gt215ClockTarget target;
  target.shader = 540000;
  {
    // An interrupt stays pending: Timeout after 2 s, PFIFO never paused, the halt undone, no clock touched.
    Rig r(0xa3);
    r.bar0.poke(0x000100, 0x1000);
    CHECK(nv50_gt215_clock_set(r.chip, r.bar0, r.time, kCrystal, core_limits(), core_limits(), target) == Nv50ClockStatus::Timeout);
    CHECK(r.first_write(0x002500) < 0 && r.first_write(0x004164) < 0 && r.first_write(0x004220) < 0);
    CHECK(r.bar0.peek(0x020060) == 0x00040000 && (r.bar0.peek(0x002504) & 1) == 0 && r.time.now_us() >= 2000000);
  }
  {
    // An engine that does not go idle: PFIFO was paused, so it is resumed.
    Rig r(0xa3);
    r.bar0.poke(0x00251c, 0x1f);
    CHECK(nv50_gt215_clock_set(r.chip, r.bar0, r.time, kCrystal, core_limits(), core_limits(), target) == Nv50ClockStatus::Timeout);
    CHECK(r.at(0x002500, 0) >= 0 && r.bar0.peek(0x002500) == 1 && (r.bar0.peek(0x003250) & 1) == 1);
    CHECK(r.first_write(0x004164) < 0 && (r.bar0.peek(0x002504) & 1) == 0);
  }
  {
    // The PFIFO hash stays busy: resumed, Timeout. A hash failure is acknowledged on the way (next block).
    Rig r(0xa3);
    r.bar0.poke(0x003250, 1u | (1u << 12));
    CHECK(nv50_gt215_clock_set(r.chip, r.bar0, r.time, kCrystal, core_limits(), core_limits(), target) == Nv50ClockStatus::Timeout);
    CHECK(r.bar0.peek(0x002500) == 1 && r.first_write(0x003258) < 0);
    Rig f(0xa3);
    f.bar0.poke(0x003250, 1u | (1u << 4));
    CHECK(nv50_gt215_clock_set(f.chip, f.bar0, f.time, kCrystal, core_limits(), core_limits(), target) == Nv50ClockStatus::Ok);
    CHECK(f.at(0x002100, 1) >= 0);
  }
  {
    // The core PLL does not lock: bit 4 set again, src0 disabled, still bypassed on src1; the shader is still programmed.
    Rig r(0xa3, false);
    Nv50Gt215ClockTarget both;
    both.core = 600000;
    both.core_intermediate = 324000;
    both.shader = 540000;
    CHECK(nv50_gt215_clock_set(r.chip, r.bar0, r.time, kCrystal, core_limits(), core_limits(), both) == Nv50ClockStatus::LockFailed);
    CHECK((r.bar0.peek(0x004200) & 0x18) == 0x18 && (r.bar0.peek(0x004120) & 0x101) == 0);
    const Nv50Clocks c = r.read();
    CHECK(c.core == 324000 && c.shader == 540000);   // running from the intermediate divider
    CHECK(r.bar0.peek(0x002500) == 1 && r.bar0.peek(0x020060) == 0x00040000);
  }
  {
    // Refusals.
    Rig r(0xa3);
    Nv50Gt215ClockPlan plan;
    Rig g(0x94);
    CHECK(nv50_gt215_clock_plan(g.chip, g.bar0, kCrystal, core_limits(), core_limits(), target, &plan) == Nv50ClockStatus::Unsupported);
    CHECK(nv50_gt215_clock_program(g.chip, g.bar0, g.time, plan) == Nv50ClockStatus::Unsupported);
    CHECK(nv50_gt215_clock_plan(r.chip, r.bar0, kCrystal, core_limits(), core_limits(), target, nullptr) == Nv50ClockStatus::BadArgument);
    CHECK(nv50_gt215_clock_plan(r.chip, r.bar0, 0, core_limits(), core_limits(), target, &plan) == Nv50ClockStatus::BadArgument);
    Nv50Gt215ClockTarget pll;
    pll.core = 600000;
    pll.core_intermediate = 324000;
    Nv50Gt215PllLimits none = core_limits();
    none.in_max = 0;
    CHECK(nv50_gt215_clock_plan(r.chip, r.bar0, kCrystal, none, core_limits(), pll, &plan) == Nv50ClockStatus::BadArgument);
    none = core_limits();
    none.n_max = 10;
    CHECK(nv50_gt215_clock_plan(r.chip, r.bar0, kCrystal, none, core_limits(), pll, &plan) == Nv50ClockStatus::NoSolution);
    pll.core_intermediate = 1000;   // not a divider clock
    CHECK(nv50_gt215_clock_plan(r.chip, r.bar0, kCrystal, core_limits(), core_limits(), pll, &plan) == Nv50ClockStatus::NoSolution);
    CHECK(std::string(nv50_clock_status_name(Nv50ClockStatus::LockFailed)) != "?");
    CHECK(std::string(nv50_clock_status_name(Nv50ClockStatus::Timeout)) != "?");
    r.bar0.set_dead(true);
    CHECK(nv50_gt215_clock_plan(r.chip, r.bar0, kCrystal, core_limits(), core_limits(), target, &plan) == Nv50ClockStatus::DeviceLost);
    CHECK(nv50_gt215_clock_program(r.chip, r.bar0, r.time, plan) == Nv50ClockStatus::DeviceLost);
  }
}

}  // namespace

int main() {
  divider_rule();
  pll_search();
  core_by_divider();
  core_by_pll();
  other_domains();
  failures();
  return nv50test::report("Nv50ClockGt215Test");
}
