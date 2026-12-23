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

// Section 15 of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md: the Bay Trail CCK clocks, the RPS step algorithm and power-mode choice, the
// Ivy Bridge / Haswell register sequences (limits, enable, request, park, unpark, interactive, disable) as exact write orders, the
// pcode refinements, Bay Trail's Punit path and its C0 decision, every failure path, and several threads at once.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelGen7Gt.hpp"
#include "FakeIntelGen7Sideband.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Clocks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Rps.hpp"

using namespace hardware::intel_gen7;
namespace im = hardware::intel_mem;
using im::MemStatus;
using Unit = im::IIntelMemSideband::Unit;
using W = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

void test_clocks() {
  CHECK(byt_hpll_vco_khz(0) == 800000 && byt_hpll_vco_khz(1) == 1600000 && byt_hpll_vco_khz(2) == 2000000 &&
        byt_hpll_vco_khz(3) == 2400000 && byt_hpll_vco_khz(0xfffffff5u) == 1600000);
  uint32_t khz = 7;
  CHECK(byt_divided_clock_khz(0x0f0f, 1600000, &khz) == MemStatus::Ok && khz == 200000);
  CHECK(byt_divided_clock_khz(0x0202, 200000, &khz) == MemStatus::Ok && khz == 133333);   // 400000 / 3, rounded
  CHECK(byt_divided_clock_khz(0x0202, 1, &khz) == MemStatus::Ok && khz == 1);              // 2 / 3 rounds up
  CHECK(byt_divided_clock_khz(0xffff0000u | 0x0000, 1000, &khz) == MemStatus::Ok && khz == 2000);   // bits above 12:8 ignored
  khz = 7;
  CHECK(byt_divided_clock_khz(0x0e0f, 1600000, &khz) == MemStatus::Busy && khz == 7);
  CHECK(byt_divided_clock_khz(0xffffffffu, 1600000, &khz) == MemStatus::Dead && khz == 7);
  CHECK(byt_divided_clock_khz(0x0f0f, 0, &khz) == MemStatus::BadArgument);

  drivertest::FakeIntelGen7Sideband sb;
  sb.poke(Unit::Cck, kCckHpllFuse, 0x1);
  sb.poke(Unit::Cck, kCckCzClock, 0x0f0f);
  sb.poke(Unit::Cck, kCckGpllReference, 0x0303);
  BytClocks c;
  CHECK(byt_read_clocks(sb, &c) == MemStatus::Ok && c.hpll_khz == 1600000 && c.cz_khz == 200000 && c.gpll_reference_khz == 100000);
  // A divider change in progress on the GPLL register: Busy, nothing written.
  sb.poke(Unit::Cck, kCckGpllReference, 0x0403);
  BytClocks d;
  CHECK(byt_read_clocks(sb, &d) == MemStatus::Busy && d.cz_khz == 0);
  sb.poke(Unit::Cck, kCckGpllReference, 0x0303);
  // Every transaction failing in turn.
  for (int n = 0; n < 3; ++n) {
    sb.fail_after(n);
    CHECK(byt_read_clocks(sb, &d) == MemStatus::Timeout && d.cz_khz == 0);
  }
  sb.fail_after(-1);
  sb.poke(Unit::Cck, kCckHpllFuse, 0xffffffffu);
  CHECK(byt_read_clocks(sb, &d) == MemStatus::Dead);
}

Gen7RpsLimits ivb_limits(uint8_t max = 22) {
  Gen7RpsLimits l;
  l.rp0 = 22;
  l.rp1 = 12;
  l.rpn = 6;
  l.rpe = 12;
  l.max = max;
  return l;
}

void test_governor() {
  IntelGen7RpsGovernor g;
  g.reset(ivb_limits());
  CHECK(g.current() == 12 && g.min_limit() == 6 && g.max_limit() == 22 && g.step() == 0);
  // Up threshold: steps 1, 2, 4, 8, clamped to the maximum; at the maximum the step is 0.
  const uint32_t up[] = {13, 15, 19, 22};
  for (uint32_t want : up) {
    const uint32_t next = g.on_events(im::kPmUpThreshold);
    CHECK(next == want);
    g.set_current(next);
  }
  CHECK(g.on_events(im::kPmUpThreshold) == 22 && g.step() == 0);
  // Down threshold: -1, -2, -4, -8, then clamped to the minimum, then 0.
  const uint32_t down[] = {21, 19, 15, 7, 6};
  for (uint32_t want : down) {
    const uint32_t next = g.on_events(im::kPmDownThreshold);
    CHECK(next == want);
    g.set_current(next);
  }
  CHECK(g.on_events(im::kPmDownThreshold) == 6 && g.step() == 0);
  // Down timeout: to RPe from above it, to the minimum from between, nowhere from the minimum; the step cleared.
  g.set_current(20);
  (void)g.on_events(im::kPmUpThreshold);
  CHECK(g.step() == 1);
  CHECK(g.on_events(im::kPmDownTimeout) == 12 && g.step() == 0);
  g.set_current(10);
  CHECK(g.on_events(im::kPmDownTimeout) == 6);
  g.set_current(6);
  CHECK(g.on_events(im::kPmDownTimeout) == 6);
  // One decision per interrupt: up threshold before the down events, the down timeout before the down threshold.
  g.set_current(10);
  CHECK(g.on_events(im::kPmUpThreshold | im::kPmDownTimeout | im::kPmDownThreshold) == 11);
  g.set_current(10);
  CHECK(g.on_events(im::kPmDownTimeout | im::kPmDownThreshold) == 6);
  // Other events change nothing, not even the step.
  g.set_current(10);
  (void)g.on_events(im::kPmUpThreshold);
  CHECK(g.on_events(im::kPmUpEiExpired | im::kPmDownEiExpired) == 10 && g.step() == 1);
  // The step saturates instead of overflowing when the request never takes effect.
  for (int i = 0; i < 64; ++i) (void)g.on_events(im::kPmUpThreshold);
  CHECK(g.step() == 256);
  // Soft limits.
  CHECK(g.set_limits(5, 22) == MemStatus::BadArgument && g.set_limits(6, 23) == MemStatus::BadArgument &&
        g.set_limits(15, 10) == MemStatus::BadArgument);
  g.set_current(21);
  CHECK(g.set_limits(8, 20) == MemStatus::Ok && g.current() == 20 && g.min_limit() == 8 && g.max_limit() == 20);
  CHECK(g.clamp(-5) == 8 && g.clamp(100) == 20 && g.clamp(9) == 9);
  // Boost and idle.
  CHECK(g.boost() == 20 && g.step() == 0);
  g.set_boost(18);
  CHECK(g.boost() == 18);
  g.set_boost(30);
  CHECK(g.boost() == 20);
  CHECK(g.idle(false) == 8 && g.idle(true) == 12);
  CHECK(g.set_limits(14, 20) == MemStatus::Ok && g.idle(true) == 14);
}

void test_modes() {
  IntelGen7RpsGovernor g;
  g.reset(ivb_limits(24));   // overclocked maximum above RP0 separates the RP0 rule from the forced High
  using M = Gen7PowerMode;
  // From Low: to Between when f > RPe + 1 and f > cur.
  CHECK(g.choose_mode(M::Low, 14, 13, false) == M::Between);
  CHECK(g.choose_mode(M::Low, 13, 12, false) == M::Low);
  CHECK(g.choose_mode(M::Low, 14, 14, false) == M::Low);
  // From Between: to Low when f <= RPe and f < cur; to High when f >= RP0 and f > cur.
  CHECK(g.choose_mode(M::Between, 12, 13, false) == M::Low);
  CHECK(g.choose_mode(M::Between, 12, 12, false) == M::Between);
  CHECK(g.choose_mode(M::Between, 22, 20, false) == M::High);
  CHECK(g.choose_mode(M::Between, 22, 23, false) == M::Between);
  CHECK(g.choose_mode(M::Between, 21, 20, false) == M::Between);
  // From High: to Between when f < (RP1 + RP0) / 2 = 17 and f < cur.
  CHECK(g.choose_mode(M::High, 16, 18, false) == M::Between);
  CHECK(g.choose_mode(M::High, 17, 18, false) == M::High);
  CHECK(g.choose_mode(M::High, 16, 15, false) == M::High);
  // Forced: Low at the minimum, High at the maximum, High while interactive.
  for (M m : {M::Low, M::Between, M::High}) {
    CHECK(g.choose_mode(m, 6, 6, false) == M::Low);
    CHECK(g.choose_mode(m, 24, 24, false) == M::High);
    CHECK(g.choose_mode(m, 6, 10, true) == M::High);
  }
}

struct IvbRig {
  explicit IvbRig(uint16_t device, uint32_t cap)
      : v(variant(device)), mailbox(gt.regs, time, mem_device(v)), pcode(mailbox, v), mmio(gt.regs), rps(mmio, time, v, &pcode, nullptr) {
    gt.pcode_model();
    gt.plain(0x145998, cap);
  }
  Gen7Variant v;
  drivertest::FakeDriverTime time;
  drivertest::FakeIntelGen7Gt gt;
  im::IntelMemPcode mailbox;
  IntelGen7Pcode pcode;
  IntelGen7RawMmio mmio;
  IntelGen7Rps rps;
};

constexpr uint32_t cap(uint32_t rp0, uint32_t rp1, uint32_t rpn) { return rp0 | (rp1 << 8) | (rpn << 16); }

void test_mode_registers() {
  // Microseconds x 1000 / 1280, thresholds from the interval times the percentage.
  const auto low = IntelGen7Rps::mode_registers(Gen7PowerMode::Low);
  CHECK(low.up_ei == 12500 && low.up_threshold == 11875 && low.down_ei == 25000 && low.down_threshold == 21250);
  const auto mid = IntelGen7Rps::mode_registers(Gen7PowerMode::Between);
  CHECK(mid.up_ei == 10156 && mid.up_threshold == 9648 && mid.down_ei == 25000 && mid.down_threshold == 21250);
  const auto high = IntelGen7Rps::mode_registers(Gen7PowerMode::High);
  CHECK(high.up_ei == 7812 && high.up_threshold == 7421 && high.down_ei == 25000 && high.down_threshold == 21250);
  CHECK(IntelGen7Rps::kRpControlIvbHsw == ((1u << 11) | (2u << 9) | (1u << 8) | (1u << 7) | (2u << 3) | 2u));
  CHECK(IntelGen7Rps::kRpControlByt == ((1u << 11) | (2u << 9) | (1u << 8) | (1u << 7) | (2u << 3) | 1u));
}

std::vector<W> mode_writes(Gen7PowerMode mode) {
  const auto r = IntelGen7Rps::mode_registers(mode);
  return {{0xa068, r.up_ei}, {0xa02c, r.up_threshold}, {0xa06c, r.down_ei}, {0xa030, r.down_threshold}, {0xa024, 0xd92}};
}
std::vector<W> concat(std::vector<W> a, const std::vector<W>& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

void test_ivybridge() {
  IvbRig r(0x0162, cap(22, 12, 6));
  // Before the limits: nothing can be enabled or requested.
  CHECK(r.rps.enable() == MemStatus::NotReady && r.rps.request(10) == MemStatus::NotReady && r.rps.park() == MemStatus::NotReady);
  CHECK(r.rps.read_limits() == MemStatus::Ok);
  const Gen7RpsLimits l = r.rps.limits();
  CHECK(l.rp0 == 22 && l.rp1 == 12 && l.rpn == 6 && l.rpe == 12 && l.max == 22 && r.rps.pcode_failures() == 0);
  // Ivy Bridge asks pcode for the overclocking limit only (0x0c), never for RPe (0x1a is Haswell's).
  CHECK(r.gt.pcode_log.size() == 1 && r.gt.pcode_log[0].command == 0x0c);
  CHECK(r.rps.to_mhz(22) == 1100 && r.rps.from_mhz(1100) == 22 && r.rps.from_mhz(1124) == 22 && r.rps.from_mhz(1125) == 23);

  r.gt.regs.clear_log();
  CHECK(r.rps.enable() == MemStatus::Ok && r.rps.enabled());
  // Enable: down timeout, idle hysteresis, the power mode for RPe (Low), then the request of RPe.
  CHECK(r.gt.regs.wrote_exactly(concat(concat({{0xa010, 50000}, {0xa070, 10}}, mode_writes(Gen7PowerMode::Low)),
                                       {{0xa008, 12u << 25}, {0xa014, 22u << 24}, {0xa168, ~uint32_t{0x70 | 0x4}}})));
  CHECK(r.rps.events() == 0x70 && r.rps.mode() == Gen7PowerMode::Low && r.rps.current() == 12);

  // Up to 14: Between (14 > RPe + 1, 14 > cur).
  r.gt.regs.clear_log();
  CHECK(r.rps.request(14) == MemStatus::Ok);
  CHECK(r.gt.regs.wrote_exactly(concat(mode_writes(Gen7PowerMode::Between), {{0xa008, 14u << 25}, {0xa014, 22u << 24}, {0xa168, 0xffffff8bu}})));
  // The same frequency again: no mode registers.
  r.gt.regs.clear_log();
  CHECK(r.rps.request(14) == MemStatus::Ok);
  CHECK(r.gt.regs.wrote_exactly({{0xa008, 14u << 25}, {0xa014, 22u << 24}, {0xa168, 0xffffff8bu}}));
  // At the minimum: Low; the interrupt limits gain the minimum; only up events wanted (bit 2 still unmasked).
  r.gt.regs.clear_log();
  CHECK(r.rps.request(6) == MemStatus::Ok);
  CHECK(r.gt.regs.wrote_exactly(concat(mode_writes(Gen7PowerMode::Low),
                                       {{0xa008, 6u << 25}, {0xa014, (22u << 24) | (6u << 16)}, {0xa168, ~uint32_t{0x20 | 0x4}}})));
  // At the maximum (and above it, clamped): High; only down events.
  r.gt.regs.clear_log();
  CHECK(r.rps.request(40) == MemStatus::Ok && r.rps.current() == 22);
  CHECK(r.gt.regs.wrote_exactly(concat(mode_writes(Gen7PowerMode::High), {{0xa008, 22u << 25}, {0xa014, 22u << 24}, {0xa168, ~uint32_t{0x50 | 0x4}}})));
  for (uint32_t value : r.gt.regs.writes_to(0xa168)) CHECK((value & 0x4) == 0);   // bit 2 never masked

  // Park: the idle frequency (the minimum) and every event masked, nothing else; the frequency to come back to is kept.
  r.gt.regs.clear_log();
  CHECK(r.rps.park() == MemStatus::Ok);
  CHECK(r.gt.regs.wrote_exactly({{0xa008, 6u << 25}, {0xa168, 0xfffffffbu}}));
  CHECK(r.rps.current() == 22);
  // Events after the park are dropped; a request is remembered for the unpark.
  r.gt.regs.clear_log();
  CHECK(r.rps.on_events(im::kPmDownThreshold) == MemStatus::Ok && r.gt.regs.write_count() == 0);
  // Unpark: back at 22 with the normal mask (the mode is still High).
  CHECK(r.rps.unpark() == MemStatus::Ok);
  CHECK(r.gt.regs.wrote_exactly({{0xa008, 22u << 25}, {0xa014, 22u << 24}, {0xa168, ~uint32_t{0x50 | 0x4}}}));
  CHECK(r.rps.unpark() == MemStatus::Ok);   // not parked: nothing

  // The algorithm from the interrupt: down threshold at 22 steps to 21; High stays (21 is not below (RP1 + RP0) / 2).
  r.gt.regs.clear_log();
  CHECK(r.rps.on_events(im::kPmDownThreshold) == MemStatus::Ok && r.rps.current() == 21 && r.rps.mode() == Gen7PowerMode::High);
  CHECK(r.gt.regs.wrote_exactly({{0xa008, 21u << 25}, {0xa014, 22u << 24}, {0xa168, 0xffffff8bu}}));
  CHECK(r.rps.on_events(im::kPmDownTimeout) == MemStatus::Ok && r.rps.current() == 12 && r.rps.mode() == Gen7PowerMode::Between);
  CHECK(r.rps.on_events(im::kPmUpEiExpired) == MemStatus::Ok && r.rps.current() == 12);   // not an event of these chips
  CHECK(r.rps.boost() == MemStatus::Ok && r.rps.current() == 22);

  // Interactive forces High; released, the hysteresis keeps it until the frequency falls.
  CHECK(r.rps.request(14) == MemStatus::Ok && r.rps.mode() == Gen7PowerMode::Between);
  r.gt.regs.clear_log();
  CHECK(r.rps.set_interactive(true) == MemStatus::Ok && r.rps.mode() == Gen7PowerMode::High);
  CHECK(r.gt.regs.wrote_in_order(mode_writes(Gen7PowerMode::High)));
  CHECK(r.rps.request(8) == MemStatus::Ok && r.rps.mode() == Gen7PowerMode::High);
  // Released at 8: High stays (leaving High needs f below the current frequency); the next lower request leaves it.
  CHECK(r.rps.set_interactive(false) == MemStatus::Ok && r.rps.mode() == Gen7PowerMode::High);
  CHECK(r.rps.request(7) == MemStatus::Ok && r.rps.mode() == Gen7PowerMode::Between);

  // Soft limits from the user.
  CHECK(r.rps.set_limits(8, 30) == MemStatus::BadArgument);
  CHECK(r.rps.set_limits(10, 20) == MemStatus::Ok && r.rps.current() == 10);
  CHECK(r.gt.regs.writes_to(0xa014).back() == ((20u << 24) | (10u << 16)));

  // The current frequency: GEN6_RPSTAT1 bits 14:8.
  r.gt.regs.poke(0xa01c, (0x0fu << 8) | 0x80u);
  uint32_t f = 0;
  CHECK(r.rps.actual(&f) == MemStatus::Ok && f == 15);

  // Disable.
  r.gt.regs.clear_log();
  CHECK(r.rps.disable() == MemStatus::Ok && !r.rps.enabled() && r.rps.events() == 0);
  CHECK(r.gt.regs.wrote_exactly({{0xa024, 0}, {0xa168, 0xfffffffbu}}));
  CHECK(r.rps.on_events(im::kPmUpThreshold) == MemStatus::NotReady && r.rps.boost() == MemStatus::NotReady);
  CHECK(r.gt.regs.violations().empty());
}

void test_haswell() {
  IvbRig r(0x0416, cap(20, 10, 4));
  r.gt.pcode_reply = [](uint32_t command, uint32_t, uint32_t* r0, uint32_t*) {
    if (command == 0x1a) *r0 = 0x00000f00u;
    if (command == 0x0c) *r0 = 0x80000018u;
  };
  CHECK(r.rps.read_limits() == MemStatus::Ok);
  Gen7RpsLimits l = r.rps.limits();
  CHECK(l.rpe == 15 && l.max == 24 && l.rp0 == 20 && r.rps.pcode_failures() == 0);
  CHECK(r.gt.pcode_log.size() == 2 && r.gt.pcode_log[0].command == 0x1a && r.gt.pcode_log[0].data0 == 0 && r.gt.pcode_log[1].command == 0x0c);
  r.gt.regs.clear_log();
  CHECK(r.rps.enable() == MemStatus::Ok);
  CHECK(r.gt.regs.writes_to(0xa008).back() == 15u << 24);   // Haswell: bits 31:24
  CHECK(r.gt.regs.writes_to(0xa014).back() == 24u << 24);
  CHECK(r.rps.request(24) == MemStatus::Ok && r.gt.regs.writes_to(0xa008).back() == 24u << 24);
  r.gt.regs.poke(0xa01c, (0x13u << 7) | 0x40u);
  uint32_t f = 0;
  CHECK(r.rps.actual(&f) == MemStatus::Ok && f == 0x13);

  // Pcode refusing both: RPe stays RP1, the maximum RP0, both failures counted.
  IvbRig bad(0x0416, cap(20, 10, 4));
  bad.gt.pcode_error = 1;
  CHECK(bad.rps.read_limits() == MemStatus::Ok);
  l = bad.rps.limits();
  CHECK(l.rpe == 10 && l.max == 20 && bad.rps.pcode_failures() == 2);
  // Overclocking reported below the minimum is ignored; not supported is ignored.
  IvbRig low(0x0416, cap(20, 10, 4));
  low.gt.pcode_reply = [](uint32_t command, uint32_t, uint32_t* r0, uint32_t*) {
    if (command == 0x1a) *r0 = 0x00000100u;   // below RPn: clamped up
    if (command == 0x0c) *r0 = 0x80000002u;
  };
  CHECK(low.rps.read_limits() == MemStatus::Ok && low.rps.limits().max == 20 && low.rps.limits().rpe == 4);
  IvbRig none(0x0416, cap(20, 10, 4));
  none.gt.pcode_reply = [](uint32_t command, uint32_t, uint32_t* r0, uint32_t*) {
    if (command == 0x0c) *r0 = 0x00000030u;
  };
  CHECK(none.rps.read_limits() == MemStatus::Ok && none.rps.limits().max == 20);
  // Without pcode: the hardware values.
  drivertest::FakeDriverTime time;
  drivertest::FakeIntelGen7Gt gt;
  gt.plain(0x145998, cap(20, 10, 4));
  IntelGen7RawMmio mmio(gt.regs);
  IntelGen7Rps plain(mmio, time, variant(0x0416), nullptr, nullptr);
  CHECK(plain.read_limits() == MemStatus::Ok && plain.limits().rpe == 10 && plain.limits().max == 20);
}

void test_failures() {
  {
    IvbRig r(0x0162, cap(22, 12, 6));
    r.gt.regs.set_dead(true);
    CHECK(r.rps.read_limits() == MemStatus::Dead);
    r.gt.regs.set_dead(false);
    uint32_t f = 0;
    r.gt.regs.poke(0xa01c, 0xffffffffu);
    CHECK(r.rps.actual(&f) == MemStatus::Dead);
  }
  {
    IvbRig r(0x0162, cap(5, 12, 6));   // the minimum above the maximum
    CHECK(r.rps.read_limits() == MemStatus::Invalid && r.rps.enable() == MemStatus::NotReady);
  }
  // A GT whose accesses stop answering at every point of the enable sequence: the error comes back and RPS is not enabled.
  for (uint32_t budget = 0; budget < 13; ++budget) {
    drivertest::FakeDriverTime time;
    drivertest::FakeIntelGen7Gt gt;
    gt.plain(0x145998, cap(22, 12, 6));
    drivertest::FailingGen7Mmio mmio(gt.regs, 1 + budget);
    IntelGen7Rps rps(mmio, time, variant(0x0162), nullptr, nullptr);
    CHECK(rps.read_limits() == MemStatus::Ok);
    const MemStatus s = rps.enable();
    if (budget < 10) {
      CHECK(s == MemStatus::NoWake && !rps.enabled() && rps.events() == 0);
    } else {
      CHECK(s == MemStatus::Ok);
      // The next request fails part-way: the mode is programmed again by the request after it.
      const MemStatus q = rps.request(14);
      CHECK(q == MemStatus::NoWake);
    }
  }
  // A failed read of the limits.
  {
    drivertest::FakeDriverTime time;
    drivertest::FakeIntelGen7Gt gt;
    drivertest::FailingGen7Mmio mmio(gt.regs, 0);
    IntelGen7Rps rps(mmio, time, variant(0x0162), nullptr, nullptr);
    CHECK(rps.read_limits() == MemStatus::NoWake);
    uint32_t f = 0;
    CHECK(rps.actual(&f) == MemStatus::NoWake);
  }
}

struct BytRig {
  BytRig() : v(variant(0x0f31)), mmio(gt.regs), rps(mmio, time, v, nullptr, &sb) {
    sb.poke(Unit::Nc, 0x1c, (0xf0u << 3) | (0xd8u << 11));
    sb.poke(Unit::Nc, 0x30, 0x1au << 27);
    sb.poke(Unit::Nc, 0x34, 0x6u);
    sb.poke(Unit::Punit, 0xd3, 0xb0u);
    clocks.hpll_khz = 1600000;
    clocks.cz_khz = 200000;
    clocks.gpll_reference_khz = 100000;
  }
  Gen7Variant v;
  drivertest::FakeDriverTime time;
  drivertest::FakeIntelGen7Gt gt;
  drivertest::FakeIntelGen7Sideband sb;
  IntelGen7RawMmio mmio;
  IntelGen7Rps rps;
  BytClocks clocks;
};

void test_baytrail() {
  {
    BytRig r;
    CHECK(r.rps.read_limits() == MemStatus::BadArgument);   // the clocks are needed
    BytClocks zero;
    CHECK(r.rps.read_limits(&zero) == MemStatus::BadArgument);
    CHECK(r.rps.read_limits(&r.clocks) == MemStatus::Ok);
    const Gen7RpsLimits l = r.rps.limits();
    CHECK(l.rp0 == 0xea && l.max == 0xea && l.rp1 == 0xd8 && l.rpe == 0xda && l.rpn == 0xc0);
    // Codes: MHz = GPLL x (code - 0xb7) / 1000.
    CHECK(r.rps.to_mhz(0xc0) == 900 && r.rps.from_mhz(900) == 0xc0 && r.rps.to_mhz(0xb0) == 0 && r.rps.from_mhz(949) == 0xc0 &&
          r.rps.from_mhz(950) == 0xc1);
    r.gt.regs.clear_log();
    r.sb.clear_log();
    CHECK(r.rps.enable() == MemStatus::Ok && r.rps.events() == im::kPmUpEiExpired);
    CHECK(r.gt.regs.wrote_exactly({{0xa010, 1000000}, {0xa02c, 59400}, {0xa030, 245000}, {0xa068, 66000}, {0xa06c, 350000},
                                   {0xa070, 10}, {0xa024, 0xd91}, {0xa168, 0xfffffffbu}}));
    const auto punit = r.sb.writes_to(Unit::Punit);
    CHECK(punit.size() == 2 && punit[0] == std::make_pair(0x04u, 0x1bu) && punit[1] == std::make_pair(0xd4u, 0xdau));
    // The first "up EI expired" only records the counters.
    r.gt.regs.poke(0x138118, 0xffffff00u);
    r.gt.regs.poke(0x13811c, 100);
    r.sb.clear_log();
    CHECK(r.rps.on_events(im::kPmUpEiExpired) == MemStatus::Ok && r.sb.writes_to(Unit::Punit).empty());
    // 10 ms later, render busy 7936 counts (across its wrap): above 95 % (7421.875): up one step.
    r.time.advance(10000);
    r.gt.regs.poke(0x138118, 0x00001e00u);
    r.gt.regs.poke(0x13811c, 200);
    CHECK(r.rps.on_events(im::kPmUpEiExpired) == MemStatus::Ok && r.rps.current() == 0xdb);
    CHECK(r.sb.writes_to(Unit::Punit).back() == std::make_pair(0xd4u, 0xdbu));
    // Between 85 % and 95 %: nothing; media busier than render counts.
    r.time.advance(10000);
    r.gt.regs.poke(0x138118, 0x00001e00u + 100);
    r.gt.regs.poke(0x13811c, 200 + 7000);
    r.sb.clear_log();
    CHECK(r.rps.on_events(im::kPmUpEiExpired) == MemStatus::Ok && r.rps.current() == 0xdb && r.sb.writes_to(Unit::Punit).empty());
    r.time.advance(10000);
    r.gt.regs.poke(0x13811c, 200 + 7000 + 8000);
    CHECK(r.rps.on_events(im::kPmUpEiExpired) == MemStatus::Ok && r.rps.current() == 0xdd);   // the step doubled: 2
    // Idle: down one.
    r.time.advance(10000);
    CHECK(r.rps.on_events(im::kPmUpEiExpired) == MemStatus::Ok && r.rps.current() == 0xdc);
    // The threshold bits themselves are not Bay Trail events.
    CHECK(r.rps.on_events(im::kPmUpThreshold) == MemStatus::Ok && r.rps.current() == 0xdc);
    // Park: the minimum through the Punit, PMINTRMSK all but bit 2.
    r.sb.clear_log();
    r.gt.regs.clear_log();
    CHECK(r.rps.park() == MemStatus::Ok);
    CHECK(r.sb.writes_to(Unit::Punit).size() == 1 && r.sb.writes_to(Unit::Punit)[0] == std::make_pair(0xd4u, 0xc0u));
    CHECK(r.gt.regs.wrote_exactly({{0xa168, 0xfffffffbu}}));
    CHECK(r.rps.unpark() == MemStatus::Ok && r.sb.writes_to(Unit::Punit).back() == std::make_pair(0xd4u, 0xdcu));
    // Status: bits 15:8, GPLL bit 4.
    r.sb.poke(Unit::Punit, 0xd8, (0xd5u << 8) | 0x10u);
    uint32_t f = 0;
    bool gpll = false;
    CHECK(r.rps.actual(&f, &gpll) == MemStatus::Ok && f == 0xd5 && gpll);
    r.sb.poke(Unit::Punit, 0xd8, 0xd5u << 8);
    CHECK(r.rps.actual(&f, &gpll) == MemStatus::Ok && !gpll);
    // A sideband that stops answering.
    r.sb.fail_all = true;
    CHECK(r.rps.request(0xe0) == MemStatus::Timeout && r.rps.current() == 0xdc);
    CHECK(r.rps.actual(&f) == MemStatus::Timeout);
    CHECK(r.gt.regs.violations().empty());
  }
  {
    // The limits: no sideband, failures at each read, an all-ones fuse, a minimum above the maximum.
    drivertest::FakeDriverTime time;
    drivertest::FakeIntelGen7Gt gt;
    IntelGen7RawMmio mmio(gt.regs);
    BytClocks clocks{1600000, 200000, 100000};
    IntelGen7Rps none(mmio, time, variant(0x0f31), nullptr, nullptr);
    CHECK(none.read_limits(&clocks) == MemStatus::NotReady);
    for (int n = 0; n < 4; ++n) {
      BytRig r;
      r.sb.fail_after(n);
      CHECK(r.rps.read_limits(&r.clocks) == MemStatus::Timeout && r.rps.enable() == MemStatus::NotReady);
    }
    BytRig dead;
    dead.sb.poke(Unit::Nc, 0x1c, 0xffffffffu);
    CHECK(dead.rps.read_limits(&dead.clocks) == MemStatus::Dead);
    BytRig inverted;
    inverted.sb.poke(Unit::Nc, 0x1c, 0xb0u << 3);
    CHECK(inverted.rps.read_limits(&inverted.clocks) == MemStatus::Invalid);
    // The Punit refusing the turbo override: enable fails, RPS off.
    BytRig refused;
    CHECK(refused.rps.read_limits(&refused.clocks) == MemStatus::Ok);
    refused.sb.fail_all = true;
    CHECK(refused.rps.enable() == MemStatus::Timeout && !refused.rps.enabled());
    CHECK(refused.gt.regs.writes_to(0xa024).back() == 0);
  }
  // The decision itself.
  CHECK(IntelGen7Rps::byt_decide(7422, 0, 10000, 200000) == im::kPmUpThreshold);
  CHECK(IntelGen7Rps::byt_decide(7421, 0, 10000, 200000) == 0);
  CHECK(IntelGen7Rps::byt_decide(0, 6641, 10000, 200000) == 0);
  CHECK(IntelGen7Rps::byt_decide(0, 6640, 10000, 200000) == im::kPmDownThreshold);
  CHECK(IntelGen7Rps::byt_decide(100, 100, 0, 200000) == 0 && IntelGen7Rps::byt_decide(100, 100, 10, 0) == 0);
  CHECK(IntelGen7Rps::byt_decide(0xffffffffu, 0, 1, 1) == im::kPmUpThreshold);   // no overflow in the products
}

void test_threads() {
  IvbRig r(0x0162, cap(22, 12, 6));
  CHECK(r.rps.read_limits() == MemStatus::Ok && r.rps.enable() == MemStatus::Ok);
  std::atomic<int> errors{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 400; ++i) {
        MemStatus s = MemStatus::Ok;
        switch ((i + t) % 6) {
          case 0: s = r.rps.on_events(im::kPmUpThreshold); break;
          case 1: s = r.rps.on_events(im::kPmDownThreshold); break;
          case 2: s = r.rps.request(static_cast<uint32_t>(6 + (i % 17))); break;
          case 3: s = r.rps.park(); break;
          case 4: s = r.rps.unpark(); break;
          default: s = r.rps.boost(); break;
        }
        if (s != MemStatus::Ok) errors.fetch_add(1);
        const uint32_t cur = r.rps.current();
        if (cur < 6 || cur > 22) errors.fetch_add(1);
      }
    });
  }
  for (auto& th : threads) th.join();
  CHECK(errors.load() == 0);
  for (uint32_t value : r.gt.regs.writes_to(0xa168)) CHECK((value & 0x4) == 0);
  for (uint32_t value : r.gt.regs.writes_to(0xa008)) CHECK((value >> 25) >= 6 && (value >> 25) <= 22);
}

}  // namespace

int main() {
  test_clocks();
  test_governor();
  test_modes();
  test_mode_registers();
  test_ivybridge();
  test_haswell();
  test_failures();
  test_baytrail();
  test_threads();
  if (g_failed) {
    printf("IntelGen7RpsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7RpsTest: all passed\n");
  return 0;
}
