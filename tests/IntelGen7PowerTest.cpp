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

// Section 15 RC6 and section 7 step 12 of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md: the wave 1 RC6 programming checked against the
// document's tables for Ivy Bridge, Haswell and Bay Trail (through the real forcewake and uncore over the serialized BAR), park and
// unpark, the residency sum across wraps and suspend (Bay Trail's 40-bit counter through its window), and the power-up order with its
// undo on every failure.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelGen7Gt.hpp"
#include "FakeIntelGen7Sideband.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Power.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Serialized.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"

using namespace hardware::intel_gen7;
namespace im = hardware::intel_mem;
using im::MemStatus;
using im::PcodeStatus;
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

constexpr uint32_t cap(uint32_t rp0, uint32_t rp1, uint32_t rpn) { return rp0 | (rp1 << 8) | (rpn << 16); }

class RecordingEvents final : public IIntelGen7RpsEvents {
 public:
  void set_rps_events(uint16_t events) override { calls.push_back(events); }
  std::vector<uint16_t> calls;
};

struct Rig {
  explicit Rig(uint16_t device, uint64_t power_context = 0, bool with_sideband = true, uint32_t cpu_max_mhz = 3400)
      : v(variant(device)), bar(gt.regs), fw(bar, time, {mem_device(v)}), uncore(bar, time, fw, mem_device(v)), mmio(uncore),
        mailbox(bar, time, mem_device(v)), pcode(mailbox, v), rc6(uncore, v, power_context),
        rps(mmio, time, v, v.byt() ? nullptr : &pcode, with_sideband ? &sb : nullptr),
        power(v, mmio, time, rc6, rps, v.byt() ? nullptr : &pcode, with_sideband ? &sb : nullptr, &events, {cpu_max_mhz}) {
    gt.follow_forcewake();
    gt.pcode_model();
    gt.plain(0x145998, v.hsw() ? cap(20, 10, 4) : cap(22, 12, 6));
    gt.plain(0x145e04, 0x5);
    if (fw.reset() != im::ForcewakeStatus::Ok) printf("forcewake reset failed\n");
    // Bay Trail: the CCK clocks and the NC / Punit fuses.
    sb.poke(Unit::Cck, kCckHpllFuse, 0x1);
    sb.poke(Unit::Cck, kCckCzClock, 0x0f0f);
    sb.poke(Unit::Cck, kCckGpllReference, 0x0303);
    sb.poke(Unit::Nc, 0x1c, (0xe0u << 3) | (0xd8u << 11));
    sb.poke(Unit::Nc, 0x30, 0x1au << 27);
    sb.poke(Unit::Nc, 0x34, 0x6u);
    sb.poke(Unit::Punit, 0xd3, 0xc8u);
  }
  // The index of the first write of (offset, value) at or after `from`, or SIZE_MAX.
  size_t find(uint32_t offset, uint32_t value, size_t from = 0) const {
    const auto all = gt.regs.writes();
    for (size_t i = from; i < all.size(); ++i)
      if (all[i].offset == offset && all[i].value == value) return i;
    return SIZE_MAX;
  }
  Gen7Variant v;
  drivertest::FakeDriverTime time;
  drivertest::FakeIntelGen7Gt gt;
  drivertest::FakeIntelGen7Sideband sb;
  RecordingEvents events;
  IntelGen7SerializedBar bar;
  im::IntelMemForcewake fw;
  im::IntelMemUncore uncore;
  IntelGen7UncoreMmio mmio;
  im::IntelMemPcode mailbox;
  IntelGen7Pcode pcode;
  IntelGen7Rc6 rc6;
  IntelGen7Rps rps;
  IntelGen7Power power;
};

void check_max_idle(Rig& r) {
  const bool vebox = r.v.hsw();
  for (uint32_t base : {0x2000u, 0x12000u, 0x22000u}) CHECK(r.gt.regs.writes_to(base + 0x54) == std::vector<uint64_t>{10});
  CHECK(r.gt.regs.writes_to(0x1a054) == (vebox ? std::vector<uint64_t>{10} : std::vector<uint64_t>{}));
}

void test_rc6_ivybridge_haswell() {
  for (uint16_t device : {uint16_t{0x0162}, uint16_t{0x0416}}) {
    Rig r(device);
    const bool ivb = r.v.ivb();
    const uint32_t control = (1u << 31) | (1u << 27) | (1u << 18) | (ivb ? (1u << 17) : 0u);
    CHECK(r.rc6.control_value() == control);
    CHECK(r.rc6.wave1().column() == im::Rc6Column::SandyBridge);
    CHECK(r.rc6.park() == MemStatus::NotReady && r.rc6.unpark() == MemStatus::NotReady);
    CHECK(r.rc6.enable() == MemStatus::Ok && r.rc6.enabled());
    // The table of section 15, in its order (forcewake traffic between the rows).
    CHECK(r.gt.regs.wrote_in_order({{0xa090, 0}, {0xa098, 1000u << 16}, {0xa09c, (40u << 16) | 30}, {0xa0a0, 30}, {0xa0a8, 125000},
                                    {0xa0ac, 25}, {0xa0b0, 0}, {0xa0b4, 1000}, {0xa0b8, 50000}, {0xa0bc, 150000}, {0xa0c0, 64000},
                                    {0xa090, control}}));
    CHECK(r.gt.regs.writes_to(0xa090) == (std::vector<uint64_t>{0, control}));
    check_max_idle(r);
    CHECK(r.find(0x2054, 10) > r.find(0xa0ac, 25) && r.find(0x2054, 10) < r.find(0xa0b0, 0));
    // Park: software control and the deepest enabled state (RC6p on Ivy Bridge, RC6 on Haswell); unpark: the final value again.
    r.gt.regs.clear_log();
    CHECK(r.rc6.park() == MemStatus::Ok && r.rc6.parked());
    CHECK(r.gt.regs.wrote_in_order({{0xa090, 1u << 18}, {0xa094, (ivb ? 5u : 4u) << 16}}));
    CHECK(r.rc6.unpark() == MemStatus::Ok && !r.rc6.parked());
    CHECK(r.gt.regs.writes_to(0xa090).back() == control);
    r.gt.regs.clear_log();
    CHECK(r.rc6.unpark() == MemStatus::Ok && r.gt.regs.writes_to(0xa090).empty());   // not parked: nothing
    // Disable.
    CHECK(r.rc6.disable() == MemStatus::Ok && !r.rc6.enabled());
    CHECK(r.gt.regs.wrote_in_order({{0xa090, 0}, {0xa094, 0}}));
    CHECK(r.gt.regs.violations().empty());
  }
}

void test_rc6_baytrail() {
  {
    Rig r(0x0f31, 0x7d000000ull);
    CHECK(r.rc6.wave1().column() == im::Rc6Column::Valleyview);
    CHECK(r.rc6.enable() == MemStatus::Ok);
    CHECK(r.gt.regs.wrote_in_order({{0xa090, 0}, {0xa09c, 0x00280000u}, {0xa0a8, 125000}, {0xa0ac, 25}, {0xa0b8, 0x557},
                                    {0x182120, 0x7d000000u}, {0x138104, 0x80338033u}, {0xa090, (1u << 28) | (1u << 24)}}));
    check_max_idle(r);
    // Bay Trail runs in timeout mode: park and unpark write nothing.
    r.gt.regs.clear_log();
    CHECK(r.rc6.park() == MemStatus::Ok && r.rc6.unpark() == MemStatus::Ok && r.gt.regs.write_count() == 0);
  }
  {
    // The firmware's power context is kept.
    Rig r(0x0f31, 0x7d000000ull);
    r.gt.plain(0x182120, 0x7c100000u);
    CHECK(r.rc6.enable() == MemStatus::Ok && r.gt.regs.writes_to(0x182120).empty());
  }
  {
    // No power context: refused, RC6 left off.
    Rig r(0x0f31, 0);
    CHECK(r.rc6.enable() == MemStatus::BadArgument && !r.rc6.enabled());
    CHECK(r.gt.regs.writes_to(0xa090).back() == 0);
  }
}

void test_residency() {
  {
    Rig r(0x0162);
    r.gt.regs.poke(0x138108, 0xffffff00u);
    r.gt.regs.poke(0x13810c, 10);
    r.gt.regs.poke(0x138110, 20);
    uint64_t ns = 1;
    CHECK(r.rc6.residency_ns(&ns) == MemStatus::Ok && ns == 0);   // the first sample is the base
    r.gt.regs.poke(0x138108, 0x100);                              // wrapped: 0x200 counts
    r.gt.regs.poke(0x13810c, 30);
    r.gt.regs.poke(0x138110, 20);
    CHECK(r.rc6.residency_ns(&ns) == MemStatus::Ok && ns == (0x200 + 20) * 1280ull);
    // Suspend: a last sample; the counters restart at resume and only give a new base.
    r.gt.regs.poke(0x138108, 0x180);
    CHECK(r.rc6.suspend() == MemStatus::Ok);
    r.rc6.resume();
    r.gt.regs.poke(0x138108, 5);
    r.gt.regs.poke(0x13810c, 0);
    r.gt.regs.poke(0x138110, 0);
    uint64_t after = 0;
    CHECK(r.rc6.residency_ns(&after) == MemStatus::Ok && after == (0x280 + 20) * 1280ull);
    r.gt.regs.poke(0x138108, 105);
    CHECK(r.rc6.residency_ns(&after) == MemStatus::Ok && after == (0x280 + 20 + 100) * 1280ull);
    // A failed read takes nothing.
    r.gt.regs.set_dead(true);
    CHECK(r.rc6.residency_ns(&after) == MemStatus::Dead);
    r.gt.regs.set_dead(false);
    CHECK(r.rc6.residency_ns(&after) == MemStatus::Ok && after == (0x280 + 20 + 100) * 1280ull);
  }
  {
    // Bay Trail: 40 bits through the VLV_COUNTER_CONTROL window (bit 15 high: bits 39:8), in CZ clock ticks.
    Rig r(0x0f31, 0x7d000000ull);
    uint64_t counter = (uint64_t{0xab} << 32) | 0x12345678u;
    r.gt.masked(0x138104);
    r.gt.regs.define(0x138108).on_read([&](uint64_t) -> uint64_t {
      const bool high = (r.gt.regs.peek(0x138104) & 0x8000u) != 0;
      return high ? (counter >> 8) & 0xffffffffu : counter & 0xffffffffu;
    });
    uint64_t ns = 0;
    CHECK(r.rc6.residency_ns(&ns) == MemStatus::BadArgument);   // no CZ clock yet
    r.rc6.set_cz_khz(200000);                                    // 5 ns per tick
    CHECK(r.rc6.residency_ns(&ns) == MemStatus::Ok && ns == 0);
    counter += 1000;
    CHECK(r.rc6.residency_ns(&ns) == MemStatus::Ok && ns == 5000);
    counter = (uint64_t{1} << 40) - 10;   // to just below the 40-bit wrap ...
    uint64_t before = 0;
    CHECK(r.rc6.residency_ns(&before) == MemStatus::Ok);
    counter = 30;                         // ... and across it: 40 ticks
    CHECK(r.rc6.residency_ns(&ns) == MemStatus::Ok && ns == before + 200);
  }
}

void test_power_up_ivybridge() {
  Rig r(0x0162);
  CHECK(r.power.park() == MemStatus::NotReady && r.power.unpark() == MemStatus::NotReady);
  CHECK(r.power.power_up() == MemStatus::Ok && r.power.up() && r.rc6.enabled() && r.rps.enabled());
  // Order: RC6, then RPS, then the ring table, then the events.
  const size_t rc6 = r.find(0xa090, r.rc6.control_value());
  const size_t rps = r.find(0xa024, IntelGen7Rps::kRpControlIvbHsw);
  const size_t ring = r.find(0x138124, 0x80000008u);
  CHECK(rc6 != SIZE_MAX && rps != SIZE_MAX && ring != SIZE_MAX && rc6 < rps && rps < ring);
  CHECK(r.events.calls == std::vector<uint16_t>{0x70});
  // The table: one entry per frequency from 22 down to 6; Ivy Bridge: ring 0, IA from the CPU's 3400 MHz.
  CHECK(r.power.ring_table_status() == PcodeStatus::Ok && r.power.ring_table_entries() == 17);
  std::vector<uint32_t> entries;
  for (const auto& call : r.gt.pcode_log)
    if (call.command == 0x08) entries.push_back(call.data0);
  CHECK(entries.size() == 17 && entries.front() == (22u | (34u << 8)) && entries.back() == (6u | (8u << 8)));
  CHECK(entries[1] == (21u | (33u << 8)));   // 3400 - 90 = 3310: 33
  // Park: RPS first (the idle frequency), then RC6; unpark the other way round.
  r.gt.regs.clear_log();
  CHECK(r.power.park() == MemStatus::Ok);
  CHECK(r.find(0xa008, 6u << 25) < r.find(0xa090, 1u << 18));
  r.gt.regs.clear_log();
  CHECK(r.power.unpark() == MemStatus::Ok);
  CHECK(r.find(0xa090, r.rc6.control_value()) < r.find(0xa008, 12u << 25));
  // Power down.
  r.gt.regs.clear_log();
  CHECK(r.power.power_down() == MemStatus::Ok && !r.power.up() && !r.rps.enabled() && !r.rc6.enabled());
  CHECK(r.events.calls.back() == 0);
  CHECK(r.find(0xa024, 0) < r.find(0xa090, 0));
  // Power up again (resume, or after a full reset): the same sequence.
  CHECK(r.power.power_up() == MemStatus::Ok && r.events.calls.back() == 0x70);
  CHECK(r.gt.regs.violations().empty());
}

void test_power_up_haswell() {
  Rig r(0x0416);
  r.gt.pcode_reply = [](uint32_t command, uint32_t, uint32_t* r0, uint32_t*) {
    if (command == 0x1a) *r0 = 0x00000c00u;
  };
  CHECK(r.power.power_up() == MemStatus::Ok);
  // Haswell: ring = max(round(5 x 8 / 3) = 13, g x 5 / 4), IA 0; from RP0 = 20 down to RPn = 4.
  std::vector<uint32_t> entries;
  for (const auto& call : r.gt.pcode_log)
    if (call.command == 0x08) entries.push_back(call.data0);
  CHECK(entries.size() == 17 && entries.front() == (20u | (25u << 16)) && entries.back() == (4u | (13u << 16)));
  CHECK(r.rps.limits().rpe == 12 && r.events.calls == std::vector<uint16_t>{0x70});
  // A pcode that fails the table: kept, power-up goes on.
  Rig bad(0x0416);
  bad.gt.pcode_error = 2;
  CHECK(bad.power.power_up() == MemStatus::Ok && bad.power.ring_table_status() == PcodeStatus::FirmwareTimeout &&
        bad.power.ring_table_entries() == 0 && bad.rps.pcode_failures() == 2);
  // Ivy Bridge without the CPU's frequency: no table.
  Rig ivb(0x0162, 0, true, 0);
  CHECK(ivb.power.power_up() == MemStatus::Ok && ivb.power.ring_table_status() == PcodeStatus::IllegalData);
  for (const auto& call : ivb.gt.pcode_log) CHECK(call.command != 0x08);
}

void test_power_up_failures() {
  {
    // RPS refuses (the minimum above the maximum): RC6 is switched off again, no events.
    Rig r(0x0162);
    r.gt.plain(0x145998, cap(5, 12, 6));
    CHECK(r.power.power_up() == MemStatus::Invalid && !r.power.up() && !r.rc6.enabled() && !r.rps.enabled());
    CHECK(r.gt.regs.writes_to(0xa090).back() == 0 && r.events.calls.empty());
  }
  {
    // A dead GT: nothing enabled.
    Rig r(0x0162);
    r.gt.regs.set_dead(true);
    CHECK(r.power.power_up() != MemStatus::Ok && !r.rc6.enabled() && !r.rps.enabled() && r.events.calls.empty());
  }
  {
    // Bay Trail RC6 without its power context: RPS never starts.
    Rig r(0x0f31, 0);
    CHECK(r.power.power_up() == MemStatus::BadArgument && !r.rps.enabled());
    CHECK(r.sb.writes_to(Unit::Punit).empty());
  }
}

void test_power_up_baytrail() {
  {
    Rig r(0x0f31, 0x7d000000ull);
    CHECK(r.power.power_up() == MemStatus::Ok);
    CHECK(r.power.clocks().cz_khz == 200000 && r.power.clocks().gpll_reference_khz == 100000);
    CHECK(r.power.ring_table_status() == PcodeStatus::Unsupported && r.events.calls == std::vector<uint16_t>{im::kPmUpEiExpired});
    CHECK(r.rps.limits().rpn == 0xc8 && r.rps.limits().rp0 == 0xe0);
    const auto punit = r.sb.writes_to(Unit::Punit);
    CHECK(punit.size() == 2 && punit[1] == std::make_pair(0xd4u, 0xdau));
    uint64_t ns = 0;
    CHECK(r.rc6.residency_ns(&ns) == MemStatus::Ok);   // the CZ clock reached the RC6 counters
    CHECK(r.power.power_down() == MemStatus::Ok);
  }
  {
    // A divider change in progress twice, then settled: retried after 100 us each time.
    Rig r(0x0f31, 0x7d000000ull);
    r.sb.script(Unit::Cck, kCckCzClock, {0x0e0f, 0x0e0f});
    CHECK(r.power.power_up() == MemStatus::Ok && r.time.total_delay_us() >= 200);
  }
  {
    // Always changing: Busy after ten attempts, nothing enabled.
    Rig r(0x0f31, 0x7d000000ull);
    r.sb.poke(Unit::Cck, kCckCzClock, 0x0e0f);
    CHECK(r.power.power_up() == MemStatus::Busy && r.gt.regs.writes_to(0xa090).empty() && !r.rps.enabled());
  }
  {
    // No sideband: Bay Trail cannot be powered up.
    Rig r(0x0f31, 0x7d000000ull, false);
    CHECK(r.power.power_up() == MemStatus::NotReady && r.gt.regs.writes_to(0xa090).empty());
  }
  {
    // The Punit stops answering during the RPS enable: RC6 switched off again.
    Rig r(0x0f31, 0x7d000000ull);
    r.sb.fail_after(7);   // the three clocks and four fuse reads succeed, then the turbo override fails
    CHECK(r.power.power_up() == MemStatus::Timeout && !r.rc6.enabled());
    CHECK(r.gt.regs.writes_to(0xa090).back() == 0);
  }
}

}  // namespace

int main() {
  test_rc6_ivybridge_haswell();
  test_rc6_baytrail();
  test_residency();
  test_power_up_ivybridge();
  test_power_up_haswell();
  test_power_up_failures();
  test_power_up_baytrail();
  if (g_failed) {
    printf("IntelGen7PowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7PowerTest: all passed\n");
  return 0;
}
