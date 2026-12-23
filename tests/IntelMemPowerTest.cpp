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

// Power and clocks of the Intel memory-and-submission unit against the GT register model (MemoryAndSubmission.md 15.1, 15.2, 15.5): the
// command-streamer clock of every generation, RC6 in every column with its platform conditions, manual control, disable and residency
// counters (wraps, units, the Valleyview 40-bit window), RPS limits, encodings, thresholds, PMINTRMSK, the enable sequences, the step
// algorithm, the gen 12 timer, the ring frequency table, and Valleyview / Cherryview through a sideband model.
//
// Model assumptions: the pcode mailbox answers every command with the same result words (tests/FakeIntelMemGt.hpp); the sideband model is
// plain storage per unit; VLV_COUNTER_CONTROL is a masked register whose bit 15 selects the upper 32 bits of a 40-bit counter.
#include <stdio.h>
#include <map>
#include <set>
#include <thread>
#include <vector>
#include "FakeIntelMemRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemClock.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRc6.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRps.hpp"

using namespace hardware::intel_mem;
using drivertest::IntelMemRig;
using W = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

// The writes of a test without the forcewake requests the unit made around them.
std::vector<W> device_writes(IntelMemRig& rig) {
  std::set<uint64_t> wells;
  for (uint32_t i = 0; i < kDomainCount; ++i) {
    ForcewakeRegisters r;
    if (rig.fw.registers_of(static_cast<Domain>(i), &r)) wells.insert(r.request);
  }
  std::vector<W> out;
  for (const W& w : rig.gt.regs.writes()) {
    if (!wells.count(w.offset)) out.push_back(w);
  }
  return out;
}

bool same(const std::vector<W>& got, const std::vector<W>& want) {
  if (got.size() != want.size()) {
    for (const W& w : got) printf("  got 0x%llx = 0x%llx\n", (unsigned long long)w.offset, (unsigned long long)w.value);
    return false;
  }
  for (size_t i = 0; i < got.size(); ++i) {
    if (got[i].offset != want[i].offset || got[i].value != want[i].value) {
      printf("  write %zu: got 0x%llx = 0x%llx, want 0x%llx = 0x%llx\n", i, (unsigned long long)got[i].offset, (unsigned long long)got[i].value,
             (unsigned long long)want[i].offset, (unsigned long long)want[i].value);
      return false;
    }
  }
  return true;
}

class FakeSideband final : public IIntelMemSideband {
 public:
  bool read(Unit unit, uint32_t reg, uint32_t* value) override {
    if (fail) return false;
    *value = regs[{unit, reg}];
    return true;
  }
  bool write(Unit unit, uint32_t reg, uint32_t value) override {
    if (fail) return false;
    regs[{unit, reg}] = value;
    log.push_back({unit, reg, value});
    return true;
  }
  struct Entry {
    Unit unit;
    uint32_t reg, value;
  };
  std::map<std::pair<Unit, uint32_t>, uint32_t> regs;
  std::vector<Entry> log;
  bool fail = false;
};

// ---------------------------------------------------------------- clock

void test_clock() {
  GtClock c;
  {
    IntelMemRig rig(Platform::I830);
    CHECK(IntelMemClock::read(rig.uncore, &c) == MemStatus::Unsupported);
  }
  {
    IntelMemRig rig(Platform::I965G);
    CHECK(IntelMemClock::read(rig.uncore, &c) == MemStatus::BadArgument);
    CHECK(IntelMemClock::read(rig.uncore, &c, 800'000'000) == MemStatus::Ok && c.hz() == 200'000'000);
  }
  {
    IntelMemRig rig(Platform::G4x);
    CHECK(IntelMemClock::read(rig.uncore, &c) == MemStatus::Ok);
    CHECK(c.millihertz == 976'562'500 && c.ticks_to_ns(1) == 1024 && c.ticks_to_ns(1000) == 1'024'000);
  }
  {
    IntelMemRig rig(Platform::Ironlake);
    CHECK(IntelMemClock::read(rig.uncore, &c) == MemStatus::Ok && c.hz() == 1'000'000);
  }
  {
    IntelMemRig rig(Platform::Cherryview);
    CHECK(IntelMemClock::read(rig.uncore, &c) == MemStatus::Ok && c.hz() == 12'500'000);
    CHECK(c.ticks_to_ns(1) == 80 && c.us_to_rps_units(1280) == 1000 && c.ns_to_ticks(800) == 10);
  }
  {
    IntelMemRig rig(Platform::Skylake);
    rig.gt.regs.poke(IntelMemClock::kCtcMode, 0x6);   // crystal, shift 3 - 3 = 0
    CHECK(IntelMemClock::read(rig.uncore, &c) == MemStatus::Ok && c.hz() == 24'000'000);
    rig.gt.regs.poke(IntelMemClock::kCtcMode, 0x0);   // shift 3
    CHECK(IntelMemClock::read(rig.uncore, &c) == MemStatus::Ok && c.hz() == 3'000'000);
    rig.gt.regs.poke(IntelMemClock::kCtcMode, 0x1);   // divide logic: 19 + 1 MHz + 1 MHz / 2
    rig.gt.regs.poke(IntelMemClock::kTimestampOverride, 0x1013);
    CHECK(IntelMemClock::read(rig.uncore, &c) == MemStatus::Ok && c.hz() == 20'500'000);
    CHECK(IntelMemClock::divide_logic_millihertz(0x2000) == 1'333'333'333);
    rig.gt.regs.set_dead(true);
    CHECK(IntelMemClock::read(rig.uncore, &c) == MemStatus::Dead);
  }
  {
    IntelMemRig rig(Platform::Broxton);
    rig.gt.regs.poke(IntelMemClock::kCtcMode, 0x6);
    CHECK(IntelMemClock::read(rig.uncore, &c) == MemStatus::Ok && c.hz() == 19'200'000);
  }
  {
    IntelMemRig rig(Platform::TigerLake);
    rig.gt.regs.poke(IntelMemClock::kRpmConfig0, (2u << 3) | (2u << 1));   // 38.4 MHz >> 1
    CHECK(IntelMemClock::read(rig.uncore, &c) == MemStatus::Ok && c.hz() == 19'200'000);
    rig.gt.regs.poke(IntelMemClock::kRpmConfig0, (3u << 3) | (3u << 1));   // 25 MHz
    CHECK(IntelMemClock::read(rig.uncore, &c) == MemStatus::Ok && c.hz() == 25'000'000);
    rig.gt.regs.poke(IntelMemClock::kRpmConfig0, 5u << 3);
    CHECK(IntelMemClock::read(rig.uncore, &c) == MemStatus::Invalid && !c.valid());
  }
  {
    IntelMemRig rig(Platform::IceLake);
    rig.gt.regs.poke(IntelMemClock::kRpmConfig0, (0u << 3) | (3u << 1));
    CHECK(IntelMemClock::read(rig.uncore, &c) == MemStatus::Ok && c.hz() == 24'000'000);
    CHECK(IntelMemClock::read_context(rig.uncore, &c) == MemStatus::Ok && c.hz() == 13'750'000);
  }
}

// ---------------------------------------------------------------- RC6

EngineSet snb_engines() {
  EngineSet e;
  e.render = 1;
  e.video = 1;
  e.copy = 1;
  return e;
}

void test_rc6_sandybridge() {
  IntelMemRig rig(Platform::SandyBridge);
  IntelMemPcode pcode(rig.gt.regs, rig.time, rig.device);
  Rc6Config cfg;
  cfg.engines = snb_engines();
  IntelMemRc6 rc6(rig.uncore, &pcode, cfg);
  CHECK(rc6.column() == Rc6Column::SandyBridge);
  rig.gt.pcode_result0 = 0x30;   // RC6 at 485 mV: no raise
  CHECK(rc6.enable() == MemStatus::Ok);
  CHECK(rig.gt.pcode_commands == 1);
  CHECK(same(device_writes(rig), {{0xa090, 0}, {0x138128, 0}, {0x13812c, 0}, {0x138124, 0x80000005},
                                  {0xa098, 1000u << 16}, {0xa09c, (40u << 16) | 30}, {0xa0a0, 30}, {0xa0a8, 125000}, {0xa0ac, 25},
                                  {0x2054, 10}, {0x12054, 10}, {0x22054, 10}, {0xa0b0, 0}, {0xa0b4, 1000}, {0xa0b8, 50000},
                                  {0xa0bc, 150000}, {0xa0c0, 64000}, {0xa090, 0x88040000u}}));
  // A voltage below 450 mV is raised with command 0x4: RC6 byte (450 - 245) / 5 = 41, the others kept.
  rig.gt.regs.clear_log();
  rig.gt.pcode_result0 = 0x00302010;
  bool raised = false;
  CHECK(rc6.sandybridge_voltage(&raised) == PcodeStatus::Ok && raised);
  CHECK(rig.gt.regs.wrote_in_order({{0x138128, 0x00302029}, {0x138124, 0x80000004}}));
  // The pcode never answers: RC6 stays off.
  rig.gt.regs.clear_log();
  rig.gt.regs.poke(0x138124, 0);
  rig.gt.pcode_never_completes = true;
  CHECK(rc6.enable() == MemStatus::Timeout);
  CHECK(rig.gt.regs.peek(0xa090) == 0);
  CHECK(rig.gt.regs.writes_to(0xa098).empty());
  // Without a pcode at all the check cannot run.
  IntelMemRc6 no_pcode(rig.uncore, nullptr, cfg);
  CHECK(no_pcode.enable() == MemStatus::Invalid);
  CHECK(rig.gt.regs.peek(0xa090) == 0);
}

void test_rc6_columns() {
  // Ivy Bridge adds RC6p.
  {
    IntelMemRig rig(Platform::IvyBridge);
    Rc6Config cfg;
    cfg.engines = snb_engines();
    IntelMemRc6 rc6(rig.uncore, nullptr, cfg);
    CHECK(rc6.enable() == MemStatus::Ok);
    CHECK(rig.gt.regs.peek(0xa090) == 0x88060000u);
  }
  // Broadwell.
  {
    IntelMemRig rig(Platform::Broadwell);
    Rc6Config cfg;
    cfg.engines = snb_engines();
    cfg.engines.video_enhance = 1;
    IntelMemRc6 rc6(rig.uncore, nullptr, cfg);
    CHECK(rc6.enable() == MemStatus::Ok);
    CHECK(same(device_writes(rig), {{0xa090, 0}, {0xa09c, 40u << 16}, {0xa0a8, 125000}, {0xa0ac, 25}, {0x2054, 10}, {0x12054, 10},
                                    {0x1a054, 10}, {0x22054, 10}, {0xa0b0, 0}, {0xa0b8, 625}, {0xa090, 0x90040000u}}));
  }
  // Gen 9: Skylake's wake rate limit differs from Kaby Lake's; power gating last.
  for (Platform p : {Platform::Skylake, Platform::KabyLake}) {
    IntelMemRig rig(p);
    Rc6Config cfg;
    cfg.engines.render = 1;
    IntelMemRc6 rc6(rig.uncore, nullptr, cfg);
    CHECK(rc6.enable() == MemStatus::Ok);
    CHECK(same(device_writes(rig), {{0xa090, 0}, {0xa09c, (p == Platform::Skylake ? 108u : 54u) << 16}, {0xa0a8, 125000}, {0xa0ac, 25},
                                    {0x2054, 10}, {0xa0b0, 0}, {0xa0b8, 37500}, {0xa0c4, 250}, {0xa0c8, 250}, {0xa090, 0x88040000u},
                                    {0xa210, 3}}));
  }
  // Gen 12 without GuC power control: per-video-engine gating (not on DG1).
  {
    IntelMemRig rig(Platform::TigerLake);
    Rc6Config cfg;
    cfg.engines.render = 1;
    cfg.engines.video = 0b101;
    IntelMemRc6 rc6(rig.uncore, nullptr, cfg);
    CHECK(rc6.column() == Rc6Column::Gen11);
    CHECK(rc6.enable() == MemStatus::Ok);
    CHECK(same(device_writes(rig), {{0xa090, 0}, {0xa09c, (54u << 16) | 85}, {0xa0a0, 150}, {0xa0a8, 125000}, {0xa0ac, 25},
                                    {0x2054, 10}, {0x1c0054, 10}, {0x1d0054, 10}, {0xa0b0, 0}, {0xa0b8, 50000}, {0xa0c4, 60},
                                    {0xa0c8, 60}, {0xa090, 0x88040000u}, {0xa210, 0x19f}}));
    IntelMemRig dg1(Platform::Dg1);
    IntelMemRc6 d(dg1.uncore, nullptr, cfg);
    CHECK(d.enable() == MemStatus::Ok);
    CHECK(dg1.gt.regs.peek(0xa210) == 7);
    // disable and manual control
    rig.gt.regs.clear_log();
    CHECK(rc6.force(Rc6ForcedState::Rc6p) == MemStatus::Ok);
    CHECK(same(device_writes(rig), {{0xa090, 0x40000}, {0xa094, 0x50000}}));
    rig.gt.regs.clear_log();
    CHECK(rc6.disable() == MemStatus::Ok);
    CHECK(same(device_writes(rig), {{0xa090, 0}, {0xa094, 0}, {0xa210, 0}}));
  }
  // GuC-controlled and the xe driver's own form.
  {
    IntelMemRig rig(Platform::Dg2);
    Rc6Config cfg;
    cfg.engines.render = 1;
    cfg.guc_controls = true;
    IntelMemRc6 rc6(rig.uncore, nullptr, cfg);
    CHECK(rc6.column() == Rc6Column::Guc);
    CHECK(rc6.enable() == MemStatus::Ok);
    CHECK(same(device_writes(rig), {{0xa090, 0}, {0xa090, 0x40000}}));
  }
  for (Platform p : {Platform::TigerLake, Platform::LunarLake}) {
    IntelMemRig rig(p);
    Rc6Config cfg;
    cfg.engines.video = 1;
    cfg.xe_flavour = true;
    IntelMemRc6 rc6(rig.uncore, nullptr, cfg);
    CHECK(rc6.column() == Rc6Column::XeOwn);
    CHECK(rc6.enable() == MemStatus::Ok);
    const uint32_t pg = (p == Platform::TigerLake ? 7u : 3u) | (1u << 3) | (1u << 4);   // media sampler only for media 11.00 to 12.54
    CHECK(same(device_writes(rig), {{0xa090, 0}, {0xa0ac, 0x3b9aca}, {0xa090, 0x90040000u}, {0xa0c4, 25}, {0xa0c8, 25}, {0xa210, pg}}));
  }
  // Before gen 6 and a dead device.
  {
    IntelMemRig rig(Platform::Ironlake);
    IntelMemRc6 rc6(rig.uncore, nullptr, Rc6Config{});
    CHECK(rc6.enable() == MemStatus::Unsupported);
    CHECK(rc6.disable() == MemStatus::Unsupported);
    IntelMemRig dead(Platform::Skylake);
    dead.gt.regs.set_dead(true);
    IntelMemRc6 d(dead.uncore, nullptr, Rc6Config{});
    CHECK(d.enable() == MemStatus::Dead || d.enable() == MemStatus::NoWake);
  }
}

void test_rc6_vlv_chv_bxt() {
  // Valleyview: the power context and counter control; no power context given while the firmware left none: nothing enabled.
  {
    IntelMemRig rig(Platform::Valleyview);
    Rc6Config cfg;
    cfg.engines.render = 1;
    IntelMemRc6 rc6(rig.uncore, nullptr, cfg);
    CHECK(rc6.enable() == MemStatus::BadArgument);
    CHECK(rig.gt.regs.peek(0xa090) == 0);
    cfg.power_context = 0x7ff00000;
    IntelMemRc6 ok(rig.uncore, nullptr, cfg);
    rig.gt.regs.clear_log();
    CHECK(ok.enable() == MemStatus::Ok);
    CHECK(same(device_writes(rig), {{0xa090, 0}, {0xa09c, 0x00280000}, {0xa0a8, 125000}, {0xa0ac, 25}, {0x2054, 10}, {0xa0b8, 0x557},
                                    {0x182120, 0x7ff00000}, {0x138104, 0x80338033u}, {0xa090, 0x11000000u}}));
    CHECK(IntelMemRc6::power_context_bytes(rig.device) == 24 * 1024);
  }
  // Cherryview: the firmware's power context is kept.
  {
    IntelMemRig rig(Platform::Cherryview);
    rig.gt.regs.poke(0x182120, 0x7fe00000);
    Rc6Config cfg;
    cfg.engines.render = 1;
    IntelMemRc6 rc6(rig.uncore, nullptr, cfg);
    CHECK(rc6.enable() == MemStatus::Ok);
    CHECK(same(device_writes(rig), {{0xa090, 0}, {0xa09c, 40u << 16}, {0xa0a8, 125000}, {0xa0ac, 25}, {0x2054, 10}, {0xa0b8, 0x186},
                                    {0xa090, 0x10000000u}}));
    CHECK(IntelMemRc6::power_context_bytes(rig.device) == 32 * 1024);
  }
  // Broxton: RC6 only when the firmware set it up.
  {
    IntelMemRig rig(Platform::Broxton);
    Rc6Config cfg;
    cfg.engines.render = 1;
    cfg.reserved_base = 0x7f000000;
    cfg.reserved_size = 0x100000;
    IntelMemRc6 rc6(rig.uncore, nullptr, cfg);
    CHECK(rc6.enable() == MemStatus::NotReady);
    CHECK(same(device_writes(rig), {{0xa090, 0}}));
    rig.gt.regs.poke(0xd48, 0x7f080000);
    for (uint32_t base : {0x2000u, 0x12000u, 0x1c000u, 0x1a000u}) rig.gt.regs.poke(base + 0x54, 0x20);
    for (uint32_t r : {0xa248u, 0xa250u, 0xa25cu, 0xa000u, 0xa180u}) rig.gt.regs.poke(r, 1);
    CHECK(rc6.broxton_setup_valid());
    rig.gt.regs.poke(0x1c054, 1);   // an engine whose idle wait is 1
    CHECK(!rc6.broxton_setup_valid());
    rig.gt.regs.poke(0x1c054, 0x20);
    rig.gt.regs.poke(0xd48, 0x7f200000);   // outside the reserved part
    CHECK(!rc6.broxton_setup_valid());
    rig.gt.regs.poke(0xd48, 0x7f080000);
    rig.gt.regs.poke(0xa000, 0);
    CHECK(!rc6.broxton_setup_valid());
    rig.gt.regs.poke(0xa000, 1);
    CHECK(rc6.enable() == MemStatus::Ok);
    CHECK(rig.gt.regs.peek(0xa090) == 0x88040000u);
  }
}

void test_rc6_residency() {
  {
    IntelMemRig rig(Platform::Skylake);
    IntelMemRc6 rc6(rig.uncore, nullptr, Rc6Config{});
    uint64_t ns = 0;
    rig.gt.regs.poke(0x138108, 0xFFFFFFF0u);
    CHECK(rc6.residency_ns(Rc6Counter::Rc6, &ns) == MemStatus::Ok && ns == 0);
    rig.gt.regs.poke(0x138108, 0x10);   // wrapped
    CHECK(rc6.residency_ns(Rc6Counter::Rc6, &ns) == MemStatus::Ok && ns == 0x20 * 1280);
    CHECK(rc6.residency_ns(Rc6Counter::Rc6p, &ns) == MemStatus::Unsupported);
    CHECK(rc6.residency_ns(Rc6Counter::MediaC6, &ns) == MemStatus::Unsupported);
    CHECK(rc6.residency_ns(Rc6Counter::VlvRender, &ns) == MemStatus::Unsupported);
  }
  {
    IntelMemRig rig(Platform::Geminilake);
    IntelMemRc6 rc6(rig.uncore, nullptr, Rc6Config{});
    CHECK(rc6.counter_ns(Rc6Counter::Rc6, 12) == 10000);
  }
  {
    IntelMemRig rig(Platform::IvyBridge);
    IntelMemRc6 rc6(rig.uncore, nullptr, Rc6Config{});
    uint64_t raw = 0;
    rig.gt.regs.poke(0x138110, 77);
    CHECK(rc6.read_counter(Rc6Counter::Rc6pp, &raw) == MemStatus::Ok && raw == 77);
  }
  {
    IntelMemRig rig(Platform::MeteorLake);
    IntelMemRc6 rc6(rig.uncore, nullptr, Rc6Config{});
    uint64_t raw = 0;
    rig.gt.regs.poke(0x138048, 5);
    CHECK(rc6.read_counter(Rc6Counter::MediaC6, &raw) == MemStatus::Ok && raw == 5);
  }
  // Valleyview: 40 bits through the window; the upper part moves once between the reads.
  {
    IntelMemRig rig(Platform::Valleyview);
    uint32_t control = 0;
    uint64_t counter = 0x12'3456'789aULL;
    int upper_reads = 0;
    rig.gt.regs.define(0x138104).on_write([&control](uint64_t v) {
      const uint32_t mask = static_cast<uint32_t>(v >> 16);
      control = (control & ~mask) | (static_cast<uint32_t>(v) & mask);
    });
    rig.gt.regs.define(0x138108).on_read([&](uint64_t) -> uint64_t {
      if (control & 0x8000) {
        if (++upper_reads == 2) counter += 0x100;   // the counter crosses into the next upper value between the reads
        return static_cast<uint32_t>(counter >> 8);
      }
      return static_cast<uint32_t>(counter);
    });
    Rc6Config cfg;
    IntelMemRc6 rc6(rig.uncore, nullptr, cfg);
    uint64_t ns = 0;
    CHECK(rc6.residency_ns(Rc6Counter::VlvRender, &ns) == MemStatus::BadArgument);   // no CZ clock
    uint64_t raw = 0;
    CHECK(rc6.read_counter(Rc6Counter::VlvRender, &raw) == MemStatus::Ok);
    CHECK(raw == 0x12'3456'799aULL);
    CHECK((control & 0x8000) != 0);   // left set
    CHECK(upper_reads == 3);
    cfg.cz_clock_khz = 200'000;
    IntelMemRc6 timed(rig.uncore, nullptr, cfg);
    CHECK(timed.counter_ns(Rc6Counter::VlvRender, 200) == 1000);
    CHECK(timed.read_counter(Rc6Counter::Rc6, &raw) == MemStatus::Unsupported);
  }
}

// ---------------------------------------------------------------- RPS

void test_rps_governor() {
  IntelMemRpsGovernor g;
  RpsLimits l;
  l.rpn = 10;
  l.rp0 = 30;
  l.rp1 = 15;
  l.efficient = 15;
  l.overclock_max = 34;
  g.reset(l, false);
  CHECK(g.current() == 10);
  CHECK(g.on_events(kPmUpThreshold) == 11 && g.last_step() == 1);
  CHECK(g.on_events(kPmUpThreshold) == 13 && g.last_step() == 2);
  CHECK(g.on_events(kPmUpThreshold) == 17);
  CHECK(g.on_events(kPmUpThreshold) == 25);
  CHECK(g.on_events(kPmUpThreshold) == 30);
  CHECK(g.on_events(kPmUpThreshold) == 30 && g.last_step() == 0);   // at the maximum soft limit: no step
  CHECK(g.on_events(kPmDownThreshold) == 29 && g.last_step() == -1);
  CHECK(g.on_events(kPmDownThreshold) == 27 && g.last_step() == -2);
  CHECK(g.on_events(kPmDownThreshold | kPmDownTimeout) == 15 && g.last_step() == 0);   // the timeout wins: to RPe
  CHECK(g.on_events(kPmDownTimeout) == 10);
  CHECK(g.on_events(kPmDownTimeout) == 10);
  CHECK(g.on_events(kPmDownThreshold) == 10 && g.last_step() == 0);
  CHECK(g.on_events(kPmUpThreshold | kPmDownThreshold) == 11);   // up wins
  CHECK(g.band_of(15) == RpsBand::Low && g.band_of(20) == RpsBand::Mid && g.band_of(30) == RpsBand::High);
  CHECK(g.idle_ratio(false) == 10 && g.idle_ratio(true) == 15 && g.boost_ratio() == 30);
  CHECK(g.set_soft_limits(12, 34) == MemStatus::Ok && g.current() == 12);
  CHECK(g.set_soft_limits(9, 20) == MemStatus::BadArgument);
  CHECK(g.set_soft_limits(20, 35) == MemStatus::BadArgument);
  CHECK(g.set_soft_limits(21, 20) == MemStatus::BadArgument);
  // Cherryview codes are even: steps of 2, results kept even.
  RpsLimits c;
  c.rpn = 0x60;
  c.rp0 = 0x90;
  c.efficient = 0x70;
  c.overclock_max = 0x90;
  g.reset(c, true);
  CHECK(g.on_events(kPmUpThreshold) == 0x62 && g.on_events(kPmUpThreshold) == 0x66);
  CHECK(g.on_events(kPmDownThreshold) == 0x64 && g.on_events(kPmDownThreshold) == 0x60);
  g.set_current(0x71);
  CHECK(g.current() == 0x70);
}

void test_rps_limits_and_encodings() {
  // Sandy Bridge: 50 MHz units, overclocking through pcode.
  {
    IntelMemRig rig(Platform::SandyBridge);
    IntelMemPcode pcode(rig.gt.regs, rig.time, rig.device);
    RpsConfig cfg;
    IntelMemRps rps(rig.uncore, &pcode, nullptr, cfg);
    rig.gt.regs.poke(IntelMemRps::kRpStateCap, 0x00050b11);
    rig.gt.pcode_result0 = 0x80000014;
    CHECK(rps.read_limits() == MemStatus::Ok);
    CHECK(rps.limits().rp0 == 0x11 && rps.limits().rp1 == 0x0b && rps.limits().rpn == 5 && rps.limits().efficient == 0x0b);
    CHECK(rps.limits().overclock_max == 0x14);
    CHECK(rig.gt.pcode_last_command == 0x8000000c);
    CHECK(rps.to_mhz(0x11) == 850 && rps.from_mhz(850) == 0x11);
    CHECK(rps.request_value(0x11) == 0x11u << 25);
    CHECK(rps.decode_status(0x1100) == 0x11);
    CHECK(rps.pmintrmsk_value() == ~0x74u);
    CHECK(rps.wanted_events() == (kPmUpThreshold | kPmDownThreshold | kPmDownTimeout));
  }
  // Skylake: capabilities in 50 MHz units, scaled by 3; the efficient frequency from pcode 0x1a.
  {
    IntelMemRig rig(Platform::Skylake);
    IntelMemPcode pcode(rig.gt.regs, rig.time, rig.device);
    RpsConfig cfg;
    cfg.guc_submission = true;
    IntelMemRps rps(rig.uncore, &pcode, nullptr, cfg);
    rig.gt.regs.poke(IntelMemRps::kRpStateCap, 0x00040b1c);
    rig.gt.pcode_result0 = 0x80000a20;
    CHECK(rps.read_limits() == MemStatus::Ok);
    CHECK(rps.limits().rp0 == 84 && rps.limits().rp1 == 33 && rps.limits().rpn == 12);
    CHECK(rps.limits().efficient == 30 && rps.limits().overclock_max == 96);
    CHECK(rps.to_mhz(30) == 500 && rps.from_mhz(500) == 30);
    CHECK(rps.request_value(30) == 30u << 23 && rps.decode_status(30u << 23) == 30);
    CHECK(rps.pmintrmsk_value() == ~(0x30u | (1u << 31) | (1u << 9)));
    // pcode failing: hardware values kept and counted.
    rig.gt.pcode_error = 0x1;
    CHECK(rps.read_limits() == MemStatus::Ok);
    CHECK(rps.limits().efficient == 33 && rps.limits().overclock_max == 84 && rps.pcode_failures() == 2);
  }
  // Haswell and Broadwell request/status fields.
  {
    IntelMemRig rig(Platform::Haswell);
    IntelMemRps rps(rig.uncore, nullptr, nullptr, RpsConfig{});
    CHECK(rps.request_value(0x10) == 0x10u << 24 && rps.decode_status(0x10u << 7) == 0x10);
  }
  // Tiger Lake: RP1 from GEN10_FREQ_INFO_REC; gen 12 status register.
  {
    IntelMemRig rig(Platform::TigerLake);
    IntelMemRps rps(rig.uncore, nullptr, nullptr, RpsConfig{});
    rig.gt.regs.poke(IntelMemRps::kRpStateCap, 0x00040b1c);
    rig.gt.regs.poke(IntelMemRps::kGen10FreqInfoRec, 0x0d00);
    CHECK(rps.read_limits() == MemStatus::Ok);
    CHECK(rps.limits().rp1 == 39 && rps.limits().efficient == 39);
    CHECK(rps.pcode_failures() == 2);   // (no pcode given: the refinement and the overclock read are counted as not done)
    rig.gt.regs.poke(IntelMemRps::kGen12RpStat1, 40u << 11);
    uint32_t ratio = 0;
    CHECK(rps.actual(&ratio) == MemStatus::Ok && ratio == 40);
    CHECK(rps.wanted_events() == 0);
  }
  // Broxton: its own capability register, already in ratio units.
  {
    IntelMemRig rig(Platform::Broxton);
    IntelMemRps rps(rig.uncore, nullptr, nullptr, RpsConfig{});
    rig.gt.regs.poke(IntelMemRps::kBxtRpStateCap, 0x00300c06);
    CHECK(rps.read_limits() == MemStatus::Ok);
    CHECK(rps.limits().rp0 == 0x30 && rps.limits().rp1 == 0x0c && rps.limits().rpn == 6 && rps.limits().overclock_max == 0x30);
  }
  // Meteor Lake: primary and media GT capability registers, the mirror for the achieved frequency, the limit reasons.
  {
    IntelMemRig rig(Platform::MeteorLake);
    RpsConfig cfg;
    IntelMemRps rps(rig.uncore, nullptr, nullptr, cfg);
    rig.gt.regs.poke(IntelMemRps::kMtlRpStateCap, (20u << 16) | 135);
    rig.gt.regs.poke(IntelMemRps::kMtlRpe, 60);
    CHECK(rps.read_limits() == MemStatus::Ok);
    CHECK(rps.limits().rp0 == 135 && rps.limits().rpn == 20 && rps.limits().efficient == 60);
    rig.gt.regs.poke(IntelMemRps::kMtlMirrorTargetWp1, 0x1000 | 70);
    uint32_t ratio = 0;
    CHECK(rps.actual(&ratio) == MemStatus::Ok && ratio == 70);
    cfg.media_gt = true;
    IntelMemRps media(rig.uncore, nullptr, nullptr, cfg);
    rig.gt.regs.poke(IntelMemRps::kMtlMediaStateCap, (15u << 16) | 66);
    rig.gt.regs.poke(IntelMemRps::kMtlMediaRpe, 40);
    CHECK(media.read_limits() == MemStatus::Ok && media.limits().rp0 == 66 && media.limits().efficient == 40);
    rig.gt.regs.poke(IntelMemRps::kMtlMediaPerfLimitReasons, 0x00020002);
    uint32_t reasons = 0;
    CHECK(media.limit_reasons(&reasons) == MemStatus::Ok && reasons == 0x00020002);
  }
  // No RPS before gen 6; impossible capabilities; a dead device.
  {
    IntelMemRig rig(Platform::Ironlake);
    IntelMemRps rps(rig.uncore, nullptr, nullptr, RpsConfig{});
    CHECK(rps.read_limits() == MemStatus::Unsupported);
    IntelMemRig bad(Platform::Broadwell);
    IntelMemRps b(bad.uncore, nullptr, nullptr, RpsConfig{});
    bad.gt.regs.poke(IntelMemRps::kRpStateCap, 0x00200010);   // minimum above maximum
    CHECK(b.read_limits() == MemStatus::Invalid);
    CHECK(b.enable() == MemStatus::NotReady);
    bad.gt.regs.set_dead(true);
    CHECK(b.read_limits() == MemStatus::Dead);
  }
}

void test_rps_enable() {
  // Sandy Bridge: steps 1 to 5 in order, the PM registers through the interrupt object, then the idle request.
  {
    IntelMemRig rig(Platform::SandyBridge);
    InterruptConfig ic;
    ic.engines = snb_engines();
    IntelMemInterrupts irq(rig.uncore, ic);
    RpsConfig cfg;
    cfg.clock.millihertz = 12'500'000'000;
    IntelMemRps rps(rig.uncore, nullptr, &irq, cfg);
    rig.gt.regs.poke(IntelMemRps::kRpStateCap, 0x00050b11);
    CHECK(rps.read_limits() == MemStatus::Ok);
    const IntelMemRps::Thresholds t = rps.thresholds(RpsBand::Low);
    CHECK(t.up_ei == 12500 && t.up_threshold == 11875 && t.down_ei == 25000 && t.down_threshold == 21250);
    const IntelMemRps::Thresholds h = rps.thresholds(RpsBand::High);
    CHECK(h.up_ei == 7825 && h.up_threshold == 7425);   // 7812.5 and 7421.9 rounded up to multiples of 25
    rig.gt.regs.clear_log();
    CHECK(rps.enable() == MemStatus::Ok);
    CHECK(same(device_writes(rig), {{0xa010, 50000}, {0xa070, 10}, {0xa068, 12500}, {0xa02c, 11875}, {0xa06c, 25000}, {0xa030, 21250},
                                    {0xa024, 0xd92}, {0xa014, (0x11u << 24) | (5u << 16)}, {0xa168, ~0x74u}, {0x4402c, 0x70},
                                    {0x44024, ~0x70u}, {0xa008, 5u << 25}, {0xa014, (0x11u << 24) | (5u << 16)}}));
    // A request into the high band reprograms the intervals.
    rig.gt.regs.clear_log();
    CHECK(rps.boost() == MemStatus::Ok);
    CHECK(same(device_writes(rig), {{0xa068, 7825}, {0xa02c, 7425}, {0xa06c, 25000}, {0xa030, 21250}, {0xa008, 0x11u << 25},
                                    {0xa014, (0x11u << 24) | (5u << 16)}}));
    CHECK(rps.band() == RpsBand::High);
    // Events step the frequency.
    CHECK(rps.idle() == MemStatus::Ok);
    rig.gt.regs.clear_log();
    CHECK(rps.on_events(kPmUpThreshold) == MemStatus::Ok);
    CHECK(rig.gt.regs.writes_to(0xa008) == std::vector<uint64_t>{6u << 25});
    CHECK(rps.on_events(kPmUpThreshold) == MemStatus::Ok);
    CHECK(rps.governor().current() == 8);
    CHECK(rps.on_events(0) == MemStatus::Ok && rps.governor().current() == 8);
    // Disable.
    rig.gt.regs.clear_log();
    CHECK(rps.disable() == MemStatus::Ok);
    CHECK(rig.gt.regs.peek(0xa024) == 0 && rig.gt.regs.peek(0xa168) == ~0x4u && rig.gt.regs.peek(0x4402c) == 0);
  }
  // Skylake: RC_VIDEO_FREQ = RP1 << 23, the gen 9 interrupt limits with the minimum while at the minimum.
  {
    IntelMemRig rig(Platform::Skylake);
    RpsConfig cfg;
    cfg.clock.millihertz = 24'000'000'000;
    IntelMemRps rps(rig.uncore, nullptr, nullptr, cfg);
    rig.gt.regs.poke(IntelMemRps::kRpStateCap, 0x00040b1c);
    CHECK(rps.read_limits() == MemStatus::Ok);
    CHECK(rps.thresholds(RpsBand::Low).up_ei == 24000);
    CHECK(rps.enable() == MemStatus::Ok);
    CHECK(rig.gt.regs.wrote_in_order({{0xa00c, 33u << 23}, {0xa070, 10}, {0xa068, 24000}, {0xa024, 0xd92},
                                      {0xa014, (84u << 23) | (12u << 14)}, {0xa168, ~(0x30u | (1u << 31))}, {0xa008, 12u << 23}}));
    CHECK(rps.request(40) == MemStatus::Ok);
    CHECK(rig.gt.regs.peek(0xa014) == (84u << 23));
    // No clock: the intervals cannot be computed.
    IntelMemRps noclock(rig.uncore, nullptr, nullptr, RpsConfig{});
    CHECK(noclock.read_limits() == MemStatus::Ok);
    CHECK(noclock.enable() == MemStatus::BadArgument);
  }
  // Ice Lake (gen 11): no media turbo bit.
  {
    IntelMemRig rig(Platform::IceLake);
    RpsConfig cfg;
    cfg.clock.millihertz = 19'200'000'000;
    IntelMemRps rps(rig.uncore, nullptr, nullptr, cfg);
    rig.gt.regs.poke(IntelMemRps::kRpStateCap, 0x00040b1c);
    CHECK(rps.read_limits() == MemStatus::Ok);
    CHECK(rps.enable() == MemStatus::Ok);
    CHECK(rig.gt.regs.peek(0xa024) == 0x592);
    CHECK(rig.gt.regs.peek(0xa168) == ~0x30u);
  }
  // Gen 12: the timer emulation.
  {
    IntelMemRig rig(Platform::TigerLake);
    IntelMemRps rps(rig.uncore, nullptr, nullptr, RpsConfig{});
    rig.gt.regs.poke(IntelMemRps::kRpStateCap, 0x00040b1c);
    rig.gt.regs.poke(IntelMemRps::kGen10FreqInfoRec, 0x0b00);
    uint64_t period = 0;
    CHECK(rps.timer_sample(100, 100, &period) == MemStatus::NotReady);
    CHECK(rps.read_limits() == MemStatus::Ok);
    rig.gt.regs.clear_log();
    CHECK(rps.enable() == MemStatus::Ok);
    CHECK(same(device_writes(rig), {{0xa008, 12u << 23}}));
    CHECK(rps.timer_sample(9900, 10000, &period) == MemStatus::Ok);   // 99 % busy: up
    CHECK(rps.governor().current() == 13 && period == IntelMemRps::kLowEiUs);
    CHECK(rps.timer_sample(9000, 10000, &period) == MemStatus::Ok);   // 90 %: between the thresholds, nothing changes
    CHECK(period == 32000);
    CHECK(rps.timer_sample(9000, 10000, &period) == MemStatus::Ok && period == 32000);
    CHECK(rps.timer_sample(1000, 10000, &period) == MemStatus::Ok);   // 10 %: down
    CHECK(rps.governor().current() == 12 && period == IntelMemRps::kLowEiUs);
    IntelMemRig old(Platform::Broadwell);
    IntelMemRps b(old.uncore, nullptr, nullptr, RpsConfig{});
    CHECK(b.timer_sample(1, 1, &period) == MemStatus::Unsupported);
  }
}

void test_rps_ring_frequencies() {
  {
    IntelMemRig rig(Platform::SandyBridge);
    IntelMemPcode pcode(rig.gt.regs, rig.time, rig.device);
    IntelMemRps rps(rig.uncore, &pcode, nullptr, RpsConfig{});
    rig.gt.regs.poke(IntelMemRps::kRpStateCap, 0x00050b11);
    rig.gt.pcode_result0 = 0;   // no overclocking
    CHECK(rps.read_limits() == MemStatus::Ok);
    const uint32_t before = rig.gt.pcode_commands;
    rig.gt.regs.clear_log();
    CHECK(rps.program_ring_frequencies(3400) == MemStatus::Ok);
    CHECK(rig.gt.pcode_commands - before == 13);   // 17 down to 5
    const std::vector<uint64_t> data = rig.gt.regs.writes_to(0x138128);
    CHECK(data.size() == 13 && data.front() == ((34u << 8) | 17) && data.back() == ((8u << 8) | 5));
    CHECK(rps.ring_frequency_entry(16, 17, 0, 3400) == ((33u << 8) | 16));   // (3400 - 90 + 50) / 100
    CHECK(rps.ring_frequency_entry(15, 17, 0, 100) == 15);                    // negative: 0
    rig.gt.pcode_never_completes = true;
    rig.gt.regs.poke(0x138124, 0);
    CHECK(rps.program_ring_frequencies(3400) == MemStatus::Timeout);
  }
  {
    IntelMemRig rig(Platform::Haswell);
    IntelMemPcode pcode(rig.gt.regs, rig.time, rig.device);
    IntelMemRps rps(rig.uncore, &pcode, nullptr, RpsConfig{});
    rig.gt.regs.poke(IntelMemRps::kRpStateCap, 0x00050b11);
    rig.gt.regs.poke(IntelMemRps::kDclk, 0x3);   // 800 MHz DDR: m = 8
    CHECK(rps.read_limits() == MemStatus::Ok);
    rig.gt.regs.clear_log();
    CHECK(rps.program_ring_frequencies(0) == MemStatus::Ok);
    const std::vector<uint64_t> data = rig.gt.regs.writes_to(0x138128);
    CHECK(!data.empty() && data.front() == ((21u << 16) | 17) && data.back() == ((8u << 16) | 5));
  }
  {
    IntelMemRig rig(Platform::Skylake);
    IntelMemPcode pcode(rig.gt.regs, rig.time, rig.device);
    IntelMemRps rps(rig.uncore, &pcode, nullptr, RpsConfig{});
    rig.gt.regs.poke(IntelMemRps::kRpStateCap, 0x00040b1c);
    CHECK(rps.read_limits() == MemStatus::Ok);
    rig.gt.regs.clear_log();
    CHECK(rps.program_ring_frequencies(0) == MemStatus::Ok);
    const std::vector<uint64_t> data = rig.gt.regs.writes_to(0x138128);
    CHECK(data.size() == 25 && data.front() == ((28u << 16) | 28) && data.back() == ((4u << 16) | 4));   // 84 / 3 down to 12 / 3
  }
  {
    IntelMemRig rig(Platform::Geminilake);
    IntelMemRps rps(rig.uncore, nullptr, nullptr, RpsConfig{});
    CHECK(rps.program_ring_frequencies(0) == MemStatus::Unsupported);
    CHECK(!IntelMemRps::has_shared_llc(make_device(Platform::Dg2)));
  }
}

void setup_vlv_sideband(FakeSideband& sb, bool vlv) {
  using U = IIntelMemSideband::Unit;
  sb.regs[{U::Cck, 0x8}] = 2;          // HPLL VCO 2000 MHz
  sb.regs[{U::Cck, 0x62}] = 0x0909;    // CZ = 2 x 2000000 / 10 = 400000 kHz
  sb.regs[{U::Cck, 0x67}] = 0x1f1f;    // G = 2 x 400000 / 32 = 25000 kHz
  sb.regs[{U::Punit, 0xd8}] = 1u << 4;  // GPLL enabled
  if (vlv) {
    sb.regs[{U::Nc, 0x1c}] = (0xf0u << 3) | (0xd0u << 11);
    sb.regs[{U::Nc, 0x30}] = 0x1au << 27;
    sb.regs[{U::Nc, 0x34}] = 0x6;
    sb.regs[{U::Punit, 0xd3}] = 0xb0;
  } else {
    sb.regs[{U::Punit, 0x136}] = 0x90a0b048;
    sb.regs[{U::Punit, 0xdf}] = 0x6400;
    sb.regs[{U::Punit, 0x137}] = 0x3000;
  }
}

void test_rps_vlv_chv() {
  using U = IIntelMemSideband::Unit;
  {
    IntelMemRig rig(Platform::Valleyview);
    FakeSideband sb;
    setup_vlv_sideband(sb, true);
    RpsConfig cfg;
    IntelMemRps none(rig.uncore, nullptr, nullptr, cfg);
    CHECK(none.read_limits() == MemStatus::NotReady);   // no sideband
    cfg.sideband = &sb;
    cfg.clock.millihertz = 12'500'000'000;
    InterruptConfig ic;
    ic.engines.render = 1;
    IntelMemInterrupts irq(rig.uncore, ic);
    IntelMemRps rps(rig.uncore, nullptr, &irq, cfg);
    CHECK(rps.read_limits() == MemStatus::Ok);
    CHECK(rps.gpll_khz() == 25000);
    CHECK(rps.limits().rp0 == 0xea && rps.limits().rp1 == 0xd0 && rps.limits().efficient == 0xda && rps.limits().rpn == 0xc0);
    CHECK(rps.to_mhz(0xc0) == 225 && rps.from_mhz(225) == 0xc0);
    rig.gt.regs.clear_log();
    CHECK(rps.enable() == MemStatus::Ok);
    CHECK(same(device_writes(rig), {{0xa010, 1000000}, {0xa02c, 59400}, {0xa030, 245000}, {0xa068, 66000}, {0xa06c, 350000},
                                    {0xa070, 10}, {0xa024, 0xd91}, {0xa168, ~0x4u}, {0x4402c, 0x4}, {0x44024, ~0x4u}}));
    CHECK(sb.log.size() == 2 && sb.log[0].reg == 0x04 && sb.log[0].value == 0x1b && sb.log[1].reg == 0xd4 && sb.log[1].value == 0xc0);
    // The software decision from the C0 counters (CZ 400000 kHz): busy enough to go up, then idle enough to go down.
    CHECK(rps.vlv_decide(2, 1, 1) == kPmUpThreshold);     // 51200000 x 100 > 400000 x 95
    CHECK(rps.vlv_decide(0, 1, 100) == kPmDownThreshold);
    CHECK(rps.vlv_decide(1, 0, 70) == 0);                  // 2560000000 between 28000000 x 85 and x 95
    rig.gt.regs.poke(IntelMemRps::kVlvRenderC0, 100);
    CHECK(rps.on_events(kPmUpEiExpired) == MemStatus::Ok);   // first sample: nothing decided
    CHECK(rps.governor().current() == 0xc0);
    rig.gt.regs.poke(IntelMemRps::kVlvRenderC0, 102);
    rig.time.advance(1);
    CHECK(rps.on_events(kPmUpEiExpired) == MemStatus::Ok);
    CHECK(rps.governor().current() == 0xc1 && sb.log.back().value == 0xc1);
    // GPLL off: no request.
    sb.regs[{U::Punit, 0xd8}] = 0;
    CHECK(rps.request(0xd0) == MemStatus::NotReady);
    sb.regs[{U::Punit, 0xd8}] = (0xc8u << 8) | (1u << 4) | 1u;
    uint32_t code = 0;
    bool moving = false;
    CHECK(rps.actual(&code, &moving) == MemStatus::Ok && code == 0xc8 && moving);
    // A divider change in progress, a failing sideband.
    sb.regs[{U::Cck, 0x62}] = 0x0809;
    uint32_t cz = 0, g = 0;
    CHECK(rps.read_vlv_clocks(&cz, &g) == MemStatus::Busy);
    sb.fail = true;
    CHECK(rps.read_limits() == MemStatus::Timeout);
  }
  {
    IntelMemRig rig(Platform::Cherryview);
    FakeSideband sb;
    setup_vlv_sideband(sb, false);
    RpsConfig cfg;
    cfg.sideband = &sb;
    cfg.eu_count = 12;
    cfg.clock.millihertz = 12'500'000'000;
    IntelMemRps rps(rig.uncore, nullptr, nullptr, cfg);
    CHECK(rps.read_limits() == MemStatus::Ok);
    CHECK(rps.limits().rp0 == 0xa0 && rps.limits().rp1 == 0x48 && rps.limits().efficient == 0x64 && rps.limits().rpn == 0x30);
    CHECK(rps.to_mhz(0x64) == 625 && rps.from_mhz(625) == 0x64);
    CHECK(rps.pmintrmsk_value() == ~(0x70u | (1u << 31)));
    rig.gt.regs.clear_log();
    CHECK(rps.enable() == MemStatus::Ok);
    CHECK(rig.gt.regs.peek(0xa024) == 0x592);
    CHECK(sb.log.size() == 2 && sb.log[0].value == 0xf && sb.log[1].value == 0x30);
    CHECK(rps.on_events(kPmUpThreshold) == MemStatus::Ok && sb.log.back().value == 0x32);
    cfg.eu_count = 8;
    IntelMemRps eight(rig.uncore, nullptr, nullptr, cfg);
    CHECK(eight.read_limits() == MemStatus::Ok && eight.limits().rp0 == 0x90);
  }
}

void test_rps_threads() {
  IntelMemRig rig(Platform::Skylake);
  RpsConfig cfg;
  cfg.clock.millihertz = 24'000'000'000;
  IntelMemRps rps(rig.uncore, nullptr, nullptr, cfg);
  rig.gt.regs.poke(IntelMemRps::kRpStateCap, 0x00040b1c);
  CHECK(rps.read_limits() == MemStatus::Ok);
  CHECK(rps.enable() == MemStatus::Ok);
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&rps, t] {
      for (int i = 0; i < 200; ++i) {
        MemStatus s = MemStatus::Ok;
        switch ((t + i) % 4) {
          case 0: s = rps.on_events(kPmUpThreshold); break;
          case 1: s = rps.on_events(kPmDownThreshold); break;
          case 2: s = rps.boost(); break;
          default: s = rps.idle(); break;
        }
        CHECK(s == MemStatus::Ok);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  const uint32_t cur = rps.governor().current();
  CHECK(cur >= 12 && cur <= 84);
  CHECK(rig.gt.regs.peek(0xa008) == (cur << 23));
}

}  // namespace

int main() {
  test_clock();
  test_rc6_sandybridge();
  test_rc6_columns();
  test_rc6_vlv_chv_bxt();
  test_rc6_residency();
  test_rps_governor();
  test_rps_limits_and_encodings();
  test_rps_enable();
  test_rps_ring_frequencies();
  test_rps_vlv_chv();
  test_rps_threads();
  if (g_failed) {
    printf("IntelMemPowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemPowerTest: all passed\n");
  return 0;
}
