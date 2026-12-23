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

// The SoC side and the host interface of a Vivante GC core (GCSeries.md sections 4, 6, 7, 15): clock, reset line and power-domain order
// with rollback, the soft-reset loop with its exact writes, retries and timeout, the clock divider, the hardware initialisation per core
// and the linear window. Register values are worked out by hand from the document.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::viv_gc;
using namespace drivertest;
using driver::PlatformReferenceKind;
using driver::ResourceStatus;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kIdleBoth = (1u << 16) | (1u << 17);   // HI_CLOCK_CONTROL IDLE_3D | IDLE_2D

// A host interface that comes out of reset idle: the clock control's idle bits read 1, every unit idle.
struct Core {
  EventLog log;
  FakeDriverTime time{&log};
  RegisterModel hi{"hi", 0x4000, &log};
  VivGcIdentity id;
  Core(uint32_t model, uint32_t revision) {
    id.model = model;
    id.revision = revision;
    id.set(kFeatures_Pipe3d);
    derive_decisions(id);
    hi.define(reg::kHiClockControl).read_only(kIdleBoth).reset_value(kIdleBoth);
    hi.define(reg::kHiIdleState).read_only().reset_value(0x7FFFFFFF);
  }
};

void test_reset_exact_sequence() {
  Core core(0x2000, 0x5108);
  VivGcHardware hw(core.hi, core.id, core.time);
  CHECK(hw.soft_reset(0));
  CHECK(hw.reset_attempts() == 1);
  CHECK(core.hi.wrote_exactly({
      {reg::kPmPowerControls, 0},
      {reg::kPmPulseEater, 0x015B0880},
      {reg::kPmPulseEater, 0x015B0881},
      {reg::kHiClockControl, (64u << 2) | (1u << 9)},
      {reg::kHiClockControl, 64u << 2},
      {reg::kHiClockControl, (64u << 2) | (1u << 19)},
      {reg::kHiClockControl, (64u << 2) | (1u << 19) | (1u << 12)},
      {reg::kHiClockControl, (64u << 2) | (1u << 19)},
      {reg::kHiClockControl, 64u << 2},
      {reg::kHiClockControl, (64u << 2) | kIdleBoth},   // step 11: as read, DISABLE_DEBUG_REGISTERS clear
  }));
  // Every PM write was read back before the next step.
  CHECK(core.hi.read_count(reg::kPmPowerControls) == 1 && core.hi.read_count(reg::kPmPulseEater) == 2);
  CHECK(core.log.in_order({"hi w 0x0 0x81100", "delay 10", "hi w 0x0 0x80100"}));
  CHECK(core.hi.violations().empty());

  // The throttle step: freq_scale 2 is FSCALE_VAL 16; above 6 is refused without a write.
  Core slow(0x2000, 0x5108);
  VivGcHardware hw2(slow.hi, slow.id, slow.time);
  CHECK(hw2.soft_reset(2));
  CHECK(slow.hi.writes_to(reg::kHiClockControl)[0] == ((16u << 2) | (1u << 9)));
  Core bad(0x2000, 0x5108);
  VivGcHardware hw3(bad.hi, bad.id, bad.time);
  CHECK(!hw3.soft_reset(7));
  CHECK(bad.hi.write_count() == 0);
}

void test_reset_retries_and_timeout() {
  // Busy twice, then idle: three attempts.
  Core core(0x2000, 0x5108);
  core.hi.define(reg::kHiIdleState).read_only().reset_value(0x7FFFFFFF).script({0x7FFFFFFE, 0x7FFFFFFE});
  VivGcHardware hw(core.hi, core.id, core.time);
  CHECK(hw.soft_reset(0));
  CHECK(hw.reset_attempts() == 3);
  // The clock control's idle bits stay clear: one second of attempts, then false.
  Core stuck(0x2000, 0x5108);
  stuck.hi.define(reg::kHiClockControl).read_only(kIdleBoth).reset_value(0);
  VivGcHardware hw2(stuck.hi, stuck.id, stuck.time);
  const uint64_t start = stuck.time.now_us();
  CHECK(!hw2.soft_reset(0));
  CHECK(stuck.time.now_us() - start >= VivGcHardware::kResetTimeoutUs);
  CHECK(hw2.reset_attempts() > 1);
  // AXI_LP is not part of the idle mask: a core idle but for it resets at once.
  Core lp(0x2000, 0x5108);
  lp.hi.define(reg::kHiIdleState).read_only().reset_value(0x7FFFFFFF);
  VivGcHardware hw3(lp.hi, lp.id, lp.time);
  CHECK(hw3.soft_reset(0) && hw3.reset_attempts() == 1);
  // A dead core (all-ones) never passes the MMUv2 check.
  Core dead(0x7000, 0x6214);
  dead.id.set(kMinor1_MmuVersion);
  derive_decisions(dead.id);
  dead.hi.set_dead(true);
  VivGcHardware hw4(dead.hi, dead.id, dead.time);
  CHECK(!hw4.soft_reset(0));
}

void test_reset_mmuv2_and_secure() {
  // MMUv2: an MMU still enabled after the reset means the reset did not take.
  Core core(0x7000, 0x6214);
  core.id.set(kMinor1_MmuVersion);
  derive_decisions(core.id);
  core.hi.define(reg::kMmuv2Control).script({1, 1});   // still enabled after the first two resets
  VivGcHardware hw(core.hi, core.id, core.time);
  CHECK(hw.soft_reset(0));
  CHECK(hw.reset_attempts() == 3);
  // Kernel-secure: the reset goes through MMUv2_AHB_CONTROL, SOFT_RESET stays clear, and MMUv2_SEC_CONTROL is checked.
  Core secure(0x7000, 0x6214);
  secure.id.set(kMinor1_MmuVersion);
  secure.id.set(kMinor7_BitSecurity);
  secure.id.set(kMinor10_SecurityAhb);
  derive_decisions(secure.id);
  CHECK(secure.id.security == SecurityMode::KernelSecure);
  VivGcHardware hw2(secure.hi, secure.id, secure.time);
  CHECK(hw2.soft_reset(0));
  CHECK(secure.hi.writes_to(reg::kMmuv2AhbControl) == std::vector<uint64_t>{1});
  for (uint64_t v : secure.hi.writes_to(reg::kHiClockControl)) CHECK((v & (1u << 12)) == 0);
  CHECK(secure.hi.read_count(reg::kMmuv2SecControl) == 1 && secure.hi.read_count(reg::kMmuv2Control) == 0);
}

void test_relocated_pm_and_fe_reads() {
  Core core(0x300, 0x1051);
  core.id.idle_mask = 0xFF;
  VivGcHardware hw(core.hi, core.id, core.time);
  CHECK(hw.soft_reset(0));
  CHECK(core.hi.writes_to(0x200) == std::vector<uint64_t>{0});
  CHECK(core.hi.writes_to(0x20C).size() == 2);
  CHECK(core.hi.writes_to(0x100).empty() && core.hi.writes_to(0x10C).empty());
  // FE status registers are read twice, others once.
  core.hi.poke(reg::kFeDmaAddress, 0x1234);
  CHECK(hw.read_fe(reg::kFeDmaAddress) == 0x1234);
  CHECK(core.hi.read_count(reg::kFeDmaAddress) == 2);
  (void)hw.read_fe(reg::kFeDmaStatus);
  (void)hw.read_fe(reg::kFeAutoFlush);
  (void)hw.read_fe(reg::kFeCommandAddress);
  CHECK(core.hi.read_count(reg::kFeDmaStatus) == 2 && core.hi.read_count(reg::kFeAutoFlush) == 2 && core.hi.read_count(reg::kFeCommandAddress) == 1);
}

void test_clock() {
  Core core(0x2000, 0x5108);
  core.hi.poke(reg::kHiClockControl, 0x00000C00 | (64u << 2) | kIdleBoth);
  VivGcHardware hw(core.hi, core.id, core.time);
  CHECK(hw.set_internal_clock(1));
  CHECK(core.hi.wrote_exactly({{reg::kHiClockControl, 0xC00 | (32u << 2) | (1u << 9) | kIdleBoth}, {reg::kHiClockControl, 0xC00 | (32u << 2) | kIdleBoth}}));
  CHECK(!hw.set_internal_clock(7));
  CHECK(core.hi.write_count() == 2);
  CHECK(VivGcHardware::fe_wait_cycles(800'000'000, 0) == (800'000'000u >> 15));
  CHECK(VivGcHardware::fe_wait_cycles(800'000'000, 6) == 0xFFFF);
  CHECK(VivGcHardware::fe_wait_cycles(0, 0) == 200);
  CHECK(VivGcHardware::fe_wait_cycles(1'000'000, 0) == 200);
  CHECK(VivGcHardware::fe_wait_cycles(400'000'000, 3) == 0xFFFF);
  CHECK(VivGcHardware::fe_wait_cycles(10'000'000, 3) == (10'000'000u >> 12));
}

void test_initialize_gc2000() {
  Core core(0x2000, 0x5108);
  core.hi.poke(reg::kPmPowerControls, 0x00070000);
  core.hi.poke(reg::kPmModuleControls, 0x1);
  core.hi.poke(reg::kMcBusConfig, 0xFF);
  VivGcHardware hw(core.hi, core.id, core.time);
  hw.initialize();
  const uint32_t gating = (1u << 4) | (1u << 15) | (1u << 7) | (1u << 16) | (1u << 17);   // PA, bit 15, TX, RA_EZ, RA_HZ
  CHECK(hw.module_gating_disables() == gating);
  CHECK(core.hi.wrote_exactly({
      {reg::kPmPowerControls, 0x00070001},
      {reg::kPmModuleControls, 0x1 | gating},
      {reg::kHiAxiConfig, 0x2200},
      {reg::kMcBusConfig, 0x01},   // FE_BUS_CONFIG 1, TX_BUS_CONFIG 0, other bits kept
      {reg::kPmPulseEater, 0x01590880},
      {reg::kHiIntrEnbl, 0xFFFFFFFF},
  }));
  CHECK(core.hi.read_count(reg::kPmModuleControls) == 2);   // read, then read back
  CHECK(core.hi.read_count(reg::kMcDebugMemory) == 0);
}

void test_initialize_variants() {
  // GC320 r5007 / r5220: MC_DEBUG_MEMORY low byte, unless CHIP_TIME is 0x2062400.
  for (auto [rev, byte] : {std::pair<uint32_t, uint32_t>{0x5007, 0x0C}, {0x5220, 0x08}}) {
    Core core(0x320, rev);
    core.hi.poke(reg::kMcDebugMemory, 0xABCD12FF);
    VivGcHardware hw(core.hi, core.id, core.time);
    hw.initialize();
    CHECK(core.hi.writes_to(reg::kMcDebugMemory) == std::vector<uint64_t>{0xABCD1200 | byte});
    CHECK(core.hi.writes()[0].offset == reg::kMcDebugMemory);   // step 1 comes first
  }
  {
    Core core(0x320, 0x5007);
    core.id.time = 0x2062400;
    VivGcHardware hw(core.hi, core.id, core.time);
    hw.initialize();
    CHECK(core.hi.writes_to(reg::kMcDebugMemory).empty());
  }
  // Revisions 0x4301/0x4302: DISABLE_STALL_MODULE_CLOCK_GATING too; PE gating rule.
  {
    Core core(0x1000, 0x4301);
    core.id.set(kMinor0_Hz);
    VivGcHardware hw(core.hi, core.id, core.time);
    hw.initialize();
    CHECK(core.hi.writes_to(reg::kPmPowerControls) == std::vector<uint64_t>{0x3});
    CHECK((hw.module_gating_disables() & (1u << 2)) != 0);
    core.id.set(kMinor1_DisablePeGating);
    CHECK((hw.module_gating_disables() & (1u << 2)) == 0);
  }
  // GC420 and BUG_FIXES12: no PA; revision 0x5422 and later: no bit 15.
  {
    Core gc420(0x420, 0x5422);
    VivGcHardware hw(gc420.hi, gc420.id, gc420.time);
    CHECK(hw.module_gating_disables() == ((1u << 16) | (1u << 17)));
    Core fixed(0x3000, 0x5450);
    fixed.id.set(kMinor3_BugFixes12);
    VivGcHardware hw2(fixed.hi, fixed.id, fixed.time);
    CHECK(hw2.module_gating_disables() == ((1u << 16) | (1u << 17)));
  }
  // GC7000 r6202: TX, SE, RA; GC8000 r7200: SH_EU.
  {
    Core gc7000(0x7000, 0x6202);
    gc7000.id.set(kMinor3_BugFixes12);
    VivGcHardware hw(gc7000.hi, gc7000.id, gc7000.time);
    CHECK(hw.module_gating_disables() == ((1u << 16) | (1u << 17) | (1u << 7) | (1u << 5) | (1u << 6)));
    Core gc8000(0x8000, 0x7200);
    gc8000.id.set(kMinor3_BugFixes12);
    VivGcHardware hw2(gc8000.hi, gc8000.id, gc8000.time);
    CHECK(hw2.module_gating_disables() == ((1u << 16) | (1u << 17) | (1u << 10)));
  }
  // Pulse eater.
  {
    Core gc4000(0x4000, 0x5208);
    VivGcHardware hw(gc4000.hi, gc4000.id, gc4000.time);
    CHECK(hw.pulse_eater_value() == 0x01D90880);
    Core gc1000(0x1000, 0x5039);
    VivGcHardware hw2(gc1000.hi, gc1000.id, gc1000.time);
    CHECK(hw2.pulse_eater_value() == 0x015A0880);
    Core gc7000(0x7000, 0x6214);
    gc7000.hi.poke(reg::kPmPulseEater, 0x01590881);
    VivGcHardware hw3(gc7000.hi, gc7000.id, gc7000.time);
    CHECK(hw3.pulse_eater_value() == 0x015D0881);   // read, INTERNAL_DFS set
    Core no3d(0x7000, 0x6214);
    no3d.id.clear(kFeatures_Pipe3d);
    no3d.hi.poke(reg::kPmPulseEater, 0x12345678);
    VivGcHardware hw4(no3d.hi, no3d.id, no3d.time);
    CHECK(hw4.pulse_eater_value() == 0x01590880);
  }
  // GC300 r1051: PM at +0x100.
  {
    Core gc300(0x300, 0x1051);
    VivGcHardware hw(gc300.hi, gc300.id, gc300.time);
    hw.initialize();
    CHECK(gc300.hi.writes_to(0x200).size() == 1 && gc300.hi.writes_to(0x204).size() == 1 && gc300.hi.writes_to(0x20C).size() == 1);
    CHECK(gc300.hi.writes_to(0x100).empty());
  }
  // Kernel-secure: NONSEC_ACCESS set by read-modify-write.
  {
    Core secure(0x7000, 0x6214);
    secure.id.set(kMinor7_BitSecurity);
    secure.id.set(kMinor10_SecurityAhb);
    derive_decisions(secure.id);
    secure.hi.poke(reg::kMmuv2AhbControl, 0x4);
    VivGcHardware hw(secure.hi, secure.id, secure.time);
    hw.initialize();
    CHECK(secure.hi.writes_to(reg::kMmuv2AhbControl) == std::vector<uint64_t>{0x6});
  }
}

void test_linear_window_and_idle() {
  VivGcIdentity mc10;
  mc10.set(kFeatures_Pipe3d);
  LinearWindow w = choose_linear_window(mc10, 0x10000000 + 0x1234);
  CHECK(w.memory_base == 0 && !w.disable_fast_clear);
  w = choose_linear_window(mc10, 0x78000000);   // + 128 MiB reaches 2 GiB
  CHECK(w.memory_base == 0x80000000 && w.disable_fast_clear);
  VivGcIdentity mc20 = mc10;
  mc20.set(kMinor0_Mc20);
  w = choose_linear_window(mc20, 0x13456789);
  CHECK(w.memory_base == 0x10000000 && !w.disable_fast_clear);
  w = choose_linear_window(mc20, 0x90000000);
  CHECK(w.memory_base == 0x80000000 && !w.disable_fast_clear);
  VivGcIdentity only2d;
  w = choose_linear_window(only2d, 0x48000000);
  CHECK(w.memory_base == 0x48000000);
  VivGcIdentity v2 = mc10;
  v2.mmu = MmuVersion::V2;
  w = choose_linear_window(v2, 0x7FFFFFFF);
  CHECK(w.memory_base == 0x78000000 && !w.disable_fast_clear);

  Core core(0x2000, 0x5108);
  VivGcHardware hw(core.hi, core.id, core.time);
  hw.write_linear_window(0x10000000);
  CHECK(core.hi.wrote_exactly({{reg::kMcMemoryBaseAddrRa, 0x10000000}, {reg::kMcMemoryBaseAddrFe, 0x10000000}, {reg::kMcMemoryBaseAddrTx, 0x10000000},
                               {reg::kMcMemoryBaseAddrPez, 0x10000000}, {reg::kMcMemoryBaseAddrPe, 0x10000000}}));
  CHECK(hw.wait_idle(100'000, 5));
  core.hi.define(reg::kHiIdleState).read_only().reset_value(0x7FFFFFFE);
  const uint64_t start = core.time.now_us();
  CHECK(!hw.wait_idle(100'000, 5));
  CHECK(core.time.now_us() - start >= 100'000);
}

// --- VivGcPower --------------------------------------------------------------------------------------------------------------------------

struct Soc {
  EventLog log;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  driver::PlatformDevice device = FakePlatformBus::make("gpu@130000", "vivante,gc");
  explicit Soc(bool full = true) {
    FakePlatformBus::add_range(device, "", 0x130000, 0x4000);
    if (full) FakePlatformBus::add_reference(device, PlatformReferenceKind::PowerDomain, "", 7);
    for (const char* clock : {"reg", "bus", "core", "shader"}) {
      if (!full && (std::string(clock) == "reg" || std::string(clock) == "shader")) continue;
      FakePlatformBus::add_reference(device, PlatformReferenceKind::Clock, clock, 3);
    }
    if (full) FakePlatformBus::add_reference(device, PlatformReferenceKind::Reset, "", 4);
    resources.set_rate(device, "core", 800'000'000);
    resources.set_rate(device, "shader", 600'000'000);
  }
};

void test_power_order() {
  Soc soc;
  VivGcPower power(&soc.resources, soc.device, soc.time);
  CHECK(power.power_up() == ResourceStatus::Ok);
  CHECK(soc.log.in_order({"power_on gpu@130000 ", "clock_enable gpu@130000 reg", "clock_enable gpu@130000 bus", "clock_enable gpu@130000 core",
                          "clock_enable gpu@130000 shader", "delay 1", "reset_release gpu@130000 ", "delay 1"}));
  CHECK(power.base_rate_core() == 800'000'000 && power.base_rate_shader() == 600'000'000);
  CHECK(power.status_note() == nullptr);
  CHECK(power.power_up() == ResourceStatus::Ok);   // already on: nothing more
  CHECK(soc.resources.enable_count(soc.device, "core") == 1);
  const uint64_t mark = soc.log.events.size();
  power.power_down();
  CHECK(soc.log.find("reset_assert gpu@130000 ", mark) >= 0);
  CHECK(soc.log.in_order({"reset_assert gpu@130000 ", "clock_disable gpu@130000 shader", "clock_disable gpu@130000 core", "clock_disable gpu@130000 bus",
                          "clock_disable gpu@130000 reg", "power_off gpu@130000 "}));
  CHECK(soc.resources.all_off() && soc.resources.in_reset(soc.device, "") && soc.resources.unbalanced == 0);
  power.power_down();   // twice: nothing
  CHECK(soc.resources.unbalanced == 0);

  // Frequency scaling of the SoC clocks.
  CHECK(power.power_up() == ResourceStatus::Ok);
  CHECK(power.set_scaled_rates(2) == ResourceStatus::Ok);
  CHECK(soc.resources.rate(soc.device, "core") == 200'000'000 && soc.resources.rate(soc.device, "shader") == 150'000'000);
  CHECK(power.set_scaled_rates(7) == ResourceStatus::Failed);
  CHECK(power.base_rate_core() == 800'000'000);   // the base is not re-read
  power.power_down();
  CHECK(soc.resources.all_off());
}

void test_power_minimal_and_failures() {
  // Only bus and core, no domain, no reset.
  Soc soc(false);
  VivGcPower power(&soc.resources, soc.device, soc.time);
  CHECK(power.power_up() == ResourceStatus::Ok);
  CHECK(!soc.log.contains("clock_enable gpu@130000 reg") && !soc.log.contains("power_on gpu@130000 ") && !soc.log.contains("delay 1"));
  power.power_down();
  CHECK(soc.resources.all_off() && !soc.log.contains("reset_assert gpu@130000 "));

  // Each step failing: everything undone, the step named.
  struct Case {
    const char* call;
    const char* resource;
    const char* step;
  };
  for (const Case& c : {Case{"power_on", "", "power domain"}, Case{"clock_enable", "reg", "clock reg"}, Case{"clock_enable", "bus", "clock bus"},
                        Case{"clock_enable", "core", "clock core"}, Case{"clock_enable", "shader", "clock shader"},
                        Case{"reset_release", "", "reset release"}}) {
    Soc s;
    s.resources.fail(c.call, c.resource, ResourceStatus::Timeout);
    VivGcPower p(&s.resources, s.device, s.time);
    CHECK(p.power_up() == ResourceStatus::Timeout);
    CHECK(p.failed_step() && std::string(p.failed_step()) == c.step);
    CHECK(s.resources.all_off() && s.resources.unbalanced == 0 && !p.powered());
    // The next try works.
    CHECK(p.power_up() == ResourceStatus::Ok && p.failed_step() == nullptr);
    p.power_down();
    CHECK(s.resources.all_off());
  }

  // A clock the platform cannot switch is left as the firmware set it, and said.
  Soc unsupported;
  unsupported.resources.fail("clock_enable", "shader", ResourceStatus::Unsupported);
  VivGcPower p(&unsupported.resources, unsupported.device, unsupported.time);
  CHECK(p.power_up() == ResourceStatus::Ok);
  CHECK(p.status_note() != nullptr);
  p.power_down();
  CHECK(unsupported.resources.all_off() && unsupported.resources.unbalanced == 0);

  // No core clock in the tree: refused, nothing left on.
  Soc nocore(false);
  nocore.device.reference_count = 0;
  FakePlatformBus::add_reference(nocore.device, PlatformReferenceKind::Clock, "bus", 3);
  VivGcPower q(&nocore.resources, nocore.device, nocore.time);
  CHECK(q.power_up() == ResourceStatus::NotFound);
  CHECK(nocore.resources.all_off());

  // No resource control at all.
  Soc none;
  VivGcPower r(nullptr, none.device, none.time);
  CHECK(r.power_up() == ResourceStatus::Ok && r.status_note() != nullptr);
  CHECK(r.set_scaled_rates(1) == ResourceStatus::Unsupported);
  r.power_down();
  CHECK(none.log.events.empty());
}

}  // namespace

int main() {
  test_reset_exact_sequence();
  test_reset_retries_and_timeout();
  test_reset_mmuv2_and_secure();
  test_relocated_pm_and_fe_reads();
  test_clock();
  test_initialize_gc2000();
  test_initialize_variants();
  test_linear_window_and_idle();
  test_power_order();
  test_power_minimal_and_failures();
  if (g_failed) {
    printf("VivGcHardwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VivGcHardwareTest: all passed\n");
  return 0;
}
