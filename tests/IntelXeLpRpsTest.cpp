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

// RPS of docs/Hardware/Intel/Gen12XeLP.md 15.3 (M3) against the GT model with a PCODE mailbox: the limits, the ring table, the power-mode
// registers in 16-tick units, the transitions, RP_INTERRUPT_LIMITS and PMINTRMSK after each change, the step algorithm.
#include <stdio.h>
#include <initializer_list>
#include <thread>
#include <vector>
#include "FakeIntelXeLpGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

using namespace hardware::intel_xelp;
using hardware::intel_mem::GtClock;
using hardware::intel_mem::IntelMemPcode;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::Platform;

static int g_failed = 0;
#define CHECK(cond)                                                             \
  do {                                                                          \
    if (!(cond)) {                                                              \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failed;                                                               \
    }                                                                           \
  } while (0)

static XeLpIdentity id_of(uint16_t device) {
  XeLpIdentity id;
  CHECK(identify(kIntelVendor, device, 0, &id));
  return id;
}

static GtClock clock_19_2() {
  GtClock c;
  c.millihertz = 19'200'000'000ull;
  return c;
}

// RP0 1100 MHz (22 x 50), RP1 600 MHz (FREQ_INFO_REC 12), RPn 300 MHz (6); PCODE 0x1a answers 10 (500 MHz): ratios 66, 36, 18, RPe 30.
struct RpsRig {
  explicit RpsRig(Platform platform, uint16_t device)
      : gt(platform), id(id_of(device)), pcode(gt.regs, gt.rig.time, gt.rig.device) {
    gt.plain(0x145998, 0x00060c16u);
    gt.plain(0x145ef0, 0x00000c00u);
    gt.regs.define(IntelMemPcode::kData0);
    gt.regs.define(IntelMemPcode::kData1);
    gt.regs.define(IntelMemPcode::kMailbox).on_write([this](uint64_t v) {
      if ((v & (1u << 31)) == 0) return;
      const uint32_t command = static_cast<uint32_t>(v) & 0xFFu;
      if (command == 0x1a) gt.regs.poke(IntelMemPcode::kData0, rpe_fails ? 0 : 0x0a00u);
      if (command == 0x08) ring.push_back(static_cast<uint32_t>(gt.regs.peek(IntelMemPcode::kData0)));
      if (command == 0x0c) gt.regs.poke(IntelMemPcode::kData0, 0);
      gt.regs.poke(IntelMemPcode::kMailbox, (rpe_fails && command == 0x1a) ? 0x1u : 0u);
    });
    for (uint32_t r : {0xa008u, 0xa014u, 0xa024u, 0xa02cu, 0xa030u, 0xa068u, 0xa06cu, 0xa070u, 0xa168u, 0x1381b4u}) gt.plain(r);
  }
  drivertest::FakeIntelXeLpGt gt;
  XeLpIdentity id;
  IntelMemPcode pcode;
  std::vector<uint32_t> ring;
  bool rpe_fails = false;
};

static void test_helpers() {
  // 15.3: at 19.2 MHz, 16000 us = 307200000 ticks... in 16-tick units: ceil(16000e3 x 19.2e6 / 1e9 / 16) = 19200.
  const XeLpRpsThresholds low = rps_thresholds(XeLpPowerMode::Low, clock_19_2());
  CHECK(low.up_ei == 19200 && low.up_threshold == 18240 && low.down_ei == 38400 && low.down_threshold == 32640);
  const XeLpRpsThresholds mid = rps_thresholds(XeLpPowerMode::Between, clock_19_2());
  CHECK(mid.up_ei == 15600 && mid.up_threshold == 14820 && mid.down_ei == 38400);
  const XeLpRpsThresholds high = rps_thresholds(XeLpPowerMode::High, clock_19_2());
  CHECK(high.up_ei == 12000 && high.up_threshold == 11400);
  // A clock that does not divide evenly rounds up: 24 MHz x 10 ms / 16 = 15000 exactly; 38.4 MHz x 13 ms x 0.95 / 16 = 29640.
  GtClock c38;
  c38.millihertz = 38'400'000'000ull;
  CHECK(rps_thresholds(XeLpPowerMode::Between, c38).up_threshold == 29640);
  GtClock odd;
  odd.millihertz = 19'200'001'000ull;
  CHECK(rps_thresholds(XeLpPowerMode::Low, odd).up_ei == 19201);
  CHECK(rps_thresholds(XeLpPowerMode::Low, GtClock{}).up_ei == 0);
  // PMINTRMSK: at the minimum only the up events; at the maximum only the down events; between both; bit 31 always 0.
  CHECK(pmintrmsk_value(18, 18, 66, false) == ~((1u << 2) | (1u << 5) | (1u << 31)));
  CHECK(pmintrmsk_value(66, 18, 66, false) == ~((1u << 2) | (1u << 4) | (1u << 6) | (1u << 31)));
  CHECK(pmintrmsk_value(40, 18, 66, false) == ~((1u << 2) | (1u << 4) | (1u << 5) | (1u << 6) | (1u << 31)));
  CHECK(pmintrmsk_value(40, 18, 66, true) == ~((1u << 2) | (1u << 4) | (1u << 5) | (1u << 6) | (1u << 9) | (1u << 31)));
  // RP_INTERRUPT_LIMITS: the lower limit only at or below the minimum.
  CHECK(interrupt_limits_value(40, 18, 66) == (66u << 23));
  CHECK(interrupt_limits_value(18, 18, 66) == ((66u << 23) | (18u << 14)));
  // Transitions (RPe 30, RP1 36, RP0 66).
  hardware::intel_mem::RpsLimits l;
  l.rp0 = 66, l.rp1 = 36, l.rpn = 18, l.efficient = 30;
  CHECK(next_power_mode(XeLpPowerMode::Low, 30, 31, l, 18, 66, false) == XeLpPowerMode::Low);       // not above RPe + 1
  CHECK(next_power_mode(XeLpPowerMode::Low, 30, 32, l, 18, 66, false) == XeLpPowerMode::Between);
  CHECK(next_power_mode(XeLpPowerMode::Low, 40, 35, l, 18, 66, false) == XeLpPowerMode::Low);       // falling
  CHECK(next_power_mode(XeLpPowerMode::Between, 40, 30, l, 18, 66, false) == XeLpPowerMode::Low);
  CHECK(next_power_mode(XeLpPowerMode::Between, 40, 31, l, 18, 66, false) == XeLpPowerMode::Between);
  CHECK(next_power_mode(XeLpPowerMode::Between, 60, 66, l, 18, 70, false) == XeLpPowerMode::High);  // at RP0, rising
  CHECK(next_power_mode(XeLpPowerMode::High, 66, 51, l, 18, 70, false) == XeLpPowerMode::High);     // (36 + 66) / 2 = 51
  CHECK(next_power_mode(XeLpPowerMode::High, 66, 50, l, 18, 70, false) == XeLpPowerMode::Between);
  CHECK(next_power_mode(XeLpPowerMode::High, 40, 18, l, 18, 66, false) == XeLpPowerMode::Low);      // at the minimum
  CHECK(next_power_mode(XeLpPowerMode::Low, 18, 66, l, 18, 66, false) == XeLpPowerMode::High);      // at the maximum
  CHECK(next_power_mode(XeLpPowerMode::Low, 18, 20, l, 18, 66, true) == XeLpPowerMode::High);       // interactive
}

static void test_limits_and_ring() {
  RpsRig r(Platform::TigerLake, 0x9a49);
  IntelXeLpRps rps(r.gt.rig.uncore, &r.pcode, nullptr, r.id, clock_19_2(), false);
  CHECK(rps.program_ring_table() == MemStatus::NotReady);
  CHECK(rps.enable() == MemStatus::NotReady);
  CHECK(rps.read_limits() == MemStatus::Ok);
  CHECK(rps.limits().rp0 == 66 && rps.limits().rp1 == 36 && rps.limits().rpn == 18 && rps.limits().efficient == 30);
  CHECK(rps.soft_min() == 18 && rps.soft_max() == 66);
  // The ring table: g from 22 down to 6, DATA0 = g | g << 16.
  CHECK(rps.program_ring_table() == MemStatus::Ok);
  CHECK(r.ring.size() == 17 && r.ring.front() == (22u | (22u << 16)) && r.ring.back() == (6u | (6u << 16)));
  // The PCODE refinement fails: RPe stays RP1.
  RpsRig f(Platform::TigerLake, 0x9a49);
  f.rpe_fails = true;
  IntelXeLpRps fr(f.gt.rig.uncore, &f.pcode, nullptr, f.id, clock_19_2(), false);
  CHECK(fr.read_limits() == MemStatus::Ok && fr.limits().efficient == 36);
  // DG1: no ring table.
  RpsRig d(Platform::Dg1, 0x4905);
  IntelXeLpRps dr(d.gt.rig.uncore, &d.pcode, nullptr, d.id, clock_19_2(), true);
  CHECK(dr.read_limits() == MemStatus::Ok && dr.program_ring_table() == MemStatus::Unsupported && d.ring.empty());
  // Dead.
  RpsRig x(Platform::TigerLake, 0x9a49);
  x.gt.regs.set_dead(true);
  IntelXeLpRps xr(x.gt.rig.uncore, &x.pcode, nullptr, x.id, clock_19_2(), false);
  CHECK(xr.read_limits() != MemStatus::Ok);
}

static void test_enable_and_steps() {
  RpsRig r(Platform::TigerLake, 0x9a49);
  hardware::intel_mem::IntelMemInterrupts irq(r.gt.rig.uncore, hardware::intel_mem::InterruptConfig{});
  IntelXeLpRps rps(r.gt.rig.uncore, &r.pcode, &irq, r.id, clock_19_2(), false);
  CHECK(rps.read_limits() == MemStatus::Ok);
  CHECK(rps.request(40) == MemStatus::NotReady);
  CHECK(rps.enable() == MemStatus::Ok);
  // Idle hysteresis, then the low mode's registers, the minimum, the limits and the mask.
  CHECK(r.gt.regs.wrote_in_order({{0xa070, 10},
                                  {0xa068, 19200},
                                  {0xa02c, 18240},
                                  {0xa06c, 38400},
                                  {0xa030, 32640},
                                  {0xa024, 0x592},
                                  {0xa008, 18u << 23},
                                  {0xa014, (66u << 23) | (18u << 14)},
                                  {0xa168, ~((1u << 2) | (1u << 5) | (1u << 31))}}));
  CHECK(rps.current() == 18 && rps.power_mode() == XeLpPowerMode::Low);
  // The PM events in the GT interrupt (14.1: 0x19003c enable, 0x1900ec mask, the upper half).
  const uint32_t events = (1u << 2) | (1u << 4) | (1u << 5) | (1u << 6);
  CHECK(r.gt.regs.writes_to(0x19003c).back() == (events << 16));
  // Up threshold: +1, +2, +4, ...
  r.gt.regs.clear_log();
  CHECK(rps.on_events(hardware::intel_mem::kPmUpThreshold) == MemStatus::Ok && rps.current() == 19 && rps.last_step() == 1);
  CHECK(r.gt.regs.writes_to(0xa068).empty());   // still low: no mode registers
  CHECK(r.gt.regs.writes_to(0xa014).back() == (66u << 23));
  CHECK(rps.on_events(hardware::intel_mem::kPmUpThreshold) == MemStatus::Ok && rps.current() == 21 && rps.last_step() == 2);
  CHECK(rps.on_events(hardware::intel_mem::kPmUpThreshold) == MemStatus::Ok && rps.current() == 25);
  CHECK(rps.on_events(hardware::intel_mem::kPmUpThreshold) == MemStatus::Ok && rps.current() == 33);   // above RPe + 1: between
  CHECK(rps.power_mode() == XeLpPowerMode::Between && r.gt.regs.writes_to(0xa068).back() == 15600);
  CHECK(rps.on_events(hardware::intel_mem::kPmUpThreshold) == MemStatus::Ok && rps.current() == 49);
  CHECK(rps.on_events(hardware::intel_mem::kPmUpThreshold) == MemStatus::Ok && rps.current() == 66);   // clamped; at the maximum: high
  CHECK(rps.power_mode() == XeLpPowerMode::High && r.gt.regs.writes_to(0xa068).back() == 12000);
  CHECK(r.gt.regs.writes_to(0xa168).back() == ~((1u << 2) | (1u << 4) | (1u << 6) | (1u << 31)));
  // At the maximum the step is 0.
  CHECK(rps.on_events(hardware::intel_mem::kPmUpThreshold) == MemStatus::Ok && rps.current() == 66 && rps.last_step() == 0);
  // Down threshold: -1, -2, -4.
  CHECK(rps.on_events(hardware::intel_mem::kPmDownThreshold) == MemStatus::Ok && rps.current() == 65 && rps.last_step() == -1);
  CHECK(rps.on_events(hardware::intel_mem::kPmDownThreshold) == MemStatus::Ok && rps.current() == 63);
  CHECK(rps.power_mode() == XeLpPowerMode::High);   // not below 51 yet
  CHECK(rps.on_events(hardware::intel_mem::kPmDownThreshold) == MemStatus::Ok && rps.current() == 59);
  CHECK(rps.on_events(hardware::intel_mem::kPmDownThreshold) == MemStatus::Ok && rps.current() == 51);
  CHECK(rps.on_events(hardware::intel_mem::kPmDownThreshold) == MemStatus::Ok && rps.current() == 35);
  CHECK(rps.power_mode() == XeLpPowerMode::Between);
  // Down timeout: to RPe, then to the minimum.
  CHECK(rps.on_events(hardware::intel_mem::kPmDownTimeout) == MemStatus::Ok && rps.current() == 30 && rps.power_mode() == XeLpPowerMode::Low);
  CHECK(rps.on_events(hardware::intel_mem::kPmDownTimeout) == MemStatus::Ok && rps.current() == 18);
  CHECK(r.gt.regs.writes_to(0xa014).back() == ((66u << 23) | (18u << 14)));
  // At the minimum a down threshold does nothing; the up threshold wins over the down events.
  CHECK(rps.on_events(hardware::intel_mem::kPmDownThreshold) == MemStatus::Ok && rps.current() == 18 && rps.last_step() == 0);
  CHECK(rps.on_events(hardware::intel_mem::kPmUpThreshold | hardware::intel_mem::kPmDownTimeout) == MemStatus::Ok && rps.current() == 19);
  // An event the algorithm does not use.
  CHECK(rps.on_events(hardware::intel_mem::kPmUpEiExpired) == MemStatus::Ok && rps.current() == 19);
  // Boost and idle.
  CHECK(rps.boost() == MemStatus::Ok && rps.current() == 66 && r.gt.regs.writes_to(0xa008).back() == (66u << 23));
  CHECK(rps.idle() == MemStatus::Ok && rps.current() == 18);
  // Requests are clamped.
  CHECK(rps.request(5) == MemStatus::Ok && rps.current() == 18);
  CHECK(rps.request(100) == MemStatus::Ok && rps.current() == 66);
  // Soft limits.
  CHECK(rps.set_soft_limits(20, 50) == MemStatus::Ok && rps.current() == 50);
  CHECK(r.gt.regs.writes_to(0xa014).back() == (50u << 23));
  CHECK(rps.set_soft_limits(10, 50) == MemStatus::BadArgument && rps.set_soft_limits(30, 20) == MemStatus::BadArgument &&
        rps.set_soft_limits(20, 67) == MemStatus::BadArgument);
  // Interactive: high from the next change.
  rps.set_interactive(true);
  CHECK(rps.request(25) == MemStatus::Ok && rps.power_mode() == XeLpPowerMode::High);
  rps.set_interactive(false);
  // The achieved frequency.
  r.gt.regs.poke(0x1381b4, 40u << 11);
  uint32_t actual = 0;
  CHECK(rps.actual(&actual) == MemStatus::Ok && actual == 40 && IntelXeLpRps::to_mhz(actual) == 666);
  // Disable: RP_CONTROL 0, everything masked but bit 31, the PM events off.
  CHECK(rps.disable() == MemStatus::Ok);
  CHECK(r.gt.regs.writes_to(0xa024).back() == 0 && r.gt.regs.writes_to(0xa168).back() == ~(1u << 31));
  CHECK(r.gt.regs.writes_to(0x19003c).back() == 0);
  CHECK(rps.on_events(hardware::intel_mem::kPmUpThreshold) == MemStatus::NotReady);
}

static void test_guc_and_errors() {
  RpsRig r(Platform::AlderLake, 0x46b2);
  IntelXeLpRps rps(r.gt.rig.uncore, &r.pcode, nullptr, r.id, clock_19_2(), true);
  CHECK(rps.read_limits() == MemStatus::Ok && rps.enable() == MemStatus::Ok);
  CHECK(r.gt.regs.writes_to(0xa168).back() == ~((1u << 2) | (1u << 5) | (1u << 9) | (1u << 31)));
  CHECK(rps.disable() == MemStatus::Ok && r.gt.regs.writes_to(0xa168).back() == ~((1u << 9) | (1u << 31)));
  // No clock.
  RpsRig n(Platform::TigerLake, 0x9a49);
  IntelXeLpRps nr(n.gt.rig.uncore, &n.pcode, nullptr, n.id, GtClock{}, false);
  CHECK(nr.read_limits() == MemStatus::Ok && nr.enable() == MemStatus::BadArgument);
  uint32_t ratio = 0;
  CHECK(nr.actual(nullptr) == MemStatus::BadArgument);
  n.gt.regs.poke(0x1381b4, 0xFFFFFFFFu);
  CHECK(nr.actual(&ratio) == MemStatus::Dead);
}

// The interrupt thread and a client hammer the same object: every request stays within the limits, and the last RPNSWREQ written is the
// ratio the object reports.
static void test_threads() {
  RpsRig r(Platform::TigerLake, 0x9a49);
  IntelXeLpRps rps(r.gt.rig.uncore, &r.pcode, nullptr, r.id, clock_19_2(), false);
  CHECK(rps.read_limits() == MemStatus::Ok && rps.enable() == MemStatus::Ok);
  bool ok_events = true, ok_client = true;
  std::thread events([&] {
    const uint16_t kinds[] = {hardware::intel_mem::kPmUpThreshold, hardware::intel_mem::kPmDownThreshold, hardware::intel_mem::kPmDownTimeout};
    for (uint32_t i = 0; i < 300; ++i) ok_events = rps.on_events(kinds[i % 3]) == MemStatus::Ok && ok_events;
  });
  std::thread client([&] {
    for (uint32_t i = 0; i < 300; ++i) {
      const MemStatus s = (i % 3 == 0) ? rps.boost() : (i % 3 == 1) ? rps.idle() : rps.request(18 + i % 49);
      ok_client = s == MemStatus::Ok && ok_client;
      rps.set_interactive((i & 7) == 0);
    }
  });
  events.join();
  client.join();
  CHECK(ok_events && ok_client);
  CHECK(rps.current() >= 18 && rps.current() <= 66);
  CHECK(r.gt.regs.writes_to(0xa008).back() == (uint64_t{rps.current()} << 23));
}

int main() {
  test_helpers();
  test_threads();
  test_limits_and_ring();
  test_enable_and_steps();
  test_guc_and_errors();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpRpsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpRpsTest: all passed\n");
  return 0;
}
