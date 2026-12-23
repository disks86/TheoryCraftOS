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

// Suspend, resume, runtime PM with DC9, the underrun reaction and the display reset of document 15.3 and 15.6, on the core model
// (FakeIntelDisplaySklCore.hpp): the order of the output-level hooks against the register writes, the S0ix path that keeps the core,
// DC9 with Wa_14010685332 around it (PCH CNP to TGP), the power well sanitize and core re-init on resume, hot-plug polling without PME,
// the OpRegion adapter state, DC6/DC5 allowed again after runtime resume, Wa_14022081154 on version 30, failures (DC9 refused, the
// core not coming back, outputs not restored) and wrong-state calls.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklCore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklSuspend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklWorkarounds.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelDisplaySklCore;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

constexpr uint32_t kDcStateEn = 0x45504, kSouthChicken1 = 0xC2000, kRefclkDis = 1u << 7, kDc9 = 1u << 3;

DisplayInfo info_for(uint16_t id, uint8_t version, uint8_t release = 0, Stepping stepping = Stepping{}) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, release, stepping, &info);
  CHECK(ok);
  return info;
}

struct Hooks final : IPowerWellHooks, IDcStateHooks, ICdclkHooks, ISuspendHooks {
  std::vector<std::string>* log = nullptr;
  RegisterModel* r = nullptr;
  bool restore_ok = true, c10_ok = true;
  void note(const char* what) {
    // Each hook call is placed among the register writes by the write count at the time.
    log->push_back(std::string(what) + "@" + std::to_string(r->write_count()));
  }
  // Core hooks.
  void pipe_interrupts_restore(uint8_t) override {}
  void pipe_interrupts_reset(uint8_t) override {}
  void vga_disable() override {}
  bool dpio_common_power(uint8_t, bool) override { return true; }
  bool dpio_common_enabled(uint8_t) override { return false; }
  bool aux_drives_edp(uint8_t) override { return false; }
  bool tc_port_legacy(uint8_t) override { return false; }
  bool verify_after_dc_exit() override { return true; }
  void psr_dc_possible(bool) override {}
  void pps_reset_all() override { note("pps_reset"); }
  void pps_unlock() override { note("pps_unlock"); }
  void wait_vblank(uint8_t) override {}
  // Suspend hooks.
  void disable_outputs() override { note("outputs_off"); }
  void flush_work() override { note("flush"); }
  void interrupts_off() override { note("irq_off"); }
  void interrupts_on() override { note("irq_on"); }
  void type_c_early_disconnect() override { note("tc_disconnect"); }
  bool restore_outputs() override {
    note("restore");
    return restore_ok;
  }
  void hotplug_polling(bool on) override { note(on ? "poll_on" : "poll_off"); }
  void opregion_adapter_state(bool runtime_suspended) override { note(runtime_suspended ? "opregion_d1" : "opregion_d0"); }
  bool c10_pll_sanitize() override {
    note("c10");
    return c10_ok;
  }
};

struct Rig {
  FakeIntelDisplaySklCore hw;
  RegisterModel& r = hw.r;
  FakeDriverTime time;
  DisplayInfo info;
  PchType pch;
  std::vector<std::string> log;
  Hooks hooks;
  IntelDisplaySklPcode pcode{r, time};
  IntelDisplaySklDekel dekel{r};
  IntelDisplaySklWakelock wakelock{r, time, false};
  IntelDisplaySklDcStates dc{r, time, info, wakelock, hooks, dc_caps(info).default_level};
  IntelDisplaySklPowerWells wells{r, time, info, pcode, dekel, dc, hooks};
  IntelDisplaySklDbuf dbuf{r, time, info};
  IntelDisplaySklPmDemand pm{r, time, info};
  IntelDisplaySklCdclk cdclk{r, time, info, pcode, &dbuf, hooks};
  IntelDisplaySklComboPhy combo{r, info};
  IntelDisplaySklClockGating gating{r, info, pch};
  IntelDisplaySklCore core;
  IntelDisplaySklSuspend pm_flow;
  Rig(const DisplayInfo& display, PchType south)
      : info(display),
        pch(south),
        core(r, time, info, pch, CoreParts{dc, wells, cdclk, dbuf, pm, combo, gating, nullptr}),
        pm_flow(r, info, pch, SuspendParts{core, dc, wells, gating}, hooks) {
    hooks.log = &log;
    hooks.r = &r;
  }
  // The position of an entry ("name") in the log, or -1.
  int at(const char* name) const {
    const std::string prefix = std::string(name) + "@";
    for (size_t i = 0; i < log.size(); ++i)
      if (log[i].compare(0, prefix.size(), prefix) == 0) return int(i);
    return -1;
  }
  // The register write count when the entry ran.
  uint64_t writes_at(const char* name) const {
    const int i = at(name);
    return i < 0 ? ~uint64_t{0} : std::stoull(log[size_t(i)].substr(log[size_t(i)].find('@') + 1));
  }
};

// Index of the first write of `value` (masked) to `offset` at or after `from`; writes().size() when none.
size_t write_index(const RegisterModel& r, uint64_t offset, uint64_t mask, uint64_t value, size_t from = 0) {
  const auto all = r.writes();
  for (size_t i = from; i < all.size(); ++i)
    if (all[i].offset == offset && (all[i].value & mask) == value) return i;
  return all.size();
}

void test_system_suspend_icelake() {
  Rig rig(info_for(0x8A52, 11), PchType::Icp);
  CHECK(workaround_applies(rig.info, rig.pch, Workaround::Wa14010685332));
  CoreInitResult result;
  CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok);
  rig.r.clear_log();
  CHECK(rig.pm_flow.suspend(SuspendOptions{}) == SuspendStatus::Ok && rig.pm_flow.suspended() && rig.pm_flow.in_dc9());
  // Outputs, work, interrupts and Type-C go first, then the core, then the refclk workaround and DC9.
  CHECK(rig.at("outputs_off") == 0 && rig.at("flush") == 1 && rig.at("irq_off") == 2 && rig.at("tc_disconnect") == 3);
  CHECK(!rig.core.initialised() && (rig.r.peek(kDcStateEn) & kDc9) && (rig.r.peek(kSouthChicken1) & kRefclkDis));
  const size_t refclk = write_index(rig.r, kSouthChicken1, kRefclkDis, kRefclkDis);
  const size_t dc9 = write_index(rig.r, kDcStateEn, kDc9, kDc9);
  CHECK(rig.writes_at("tc_disconnect") <= refclk && refclk < dc9 && dc9 < rig.r.writes().size());
  CHECK(write_index(rig.r, 0x45404, 0x2u, 0) < refclk);   // PW1's driver request dropped before
  CHECK(!rig.dc.dmc_loaded());
  // A second suspend is refused.
  CHECK(rig.pm_flow.suspend(SuspendOptions{}) == SuspendStatus::WrongState);
  CHECK(rig.pm_flow.runtime_suspend(false) == SuspendStatus::WrongState);
  // Resume: the workaround bit and DC9 first, then a left-over well goes off, the core comes back, interrupts, outputs.
  rig.hw.power.foreign_request(0, 1, 1, true);   // a driver request for PW_2 nobody holds (left by the firmware)
  rig.log.clear();
  rig.r.clear_log();
  CoreStatus core = CoreStatus::DeviceNotAnswering;
  CHECK(rig.pm_flow.resume(CoreInitOptions{}, &core) == SuspendStatus::Ok && core == CoreStatus::Ok && !rig.pm_flow.suspended());
  CHECK(!(rig.r.peek(kSouthChicken1) & kRefclkDis) && !(rig.r.peek(kDcStateEn) & kDc9) && rig.core.initialised());
  CHECK(write_index(rig.r, kSouthChicken1, kRefclkDis, 0) < write_index(rig.r, kDcStateEn, kDc9, 0));
  CHECK((rig.hw.power.request(0, 1) & (2u << 2)) == 0);   // PW_2 sanitized
  CHECK(rig.at("irq_on") == 0 && rig.at("restore") == 1 && rig.writes_at("irq_on") == rig.r.writes().size());
  CHECK(rig.pm_flow.resume(CoreInitOptions{}) == SuspendStatus::WrongState);
}

void test_s0ix_keeps_core() {
  Rig rig(info_for(0x9A49, 12), PchType::Tgp);
  CoreInitResult result;
  CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok);
  rig.dc.set_dmc_loaded(true);   // as after a DMC load
  rig.r.clear_log();
  SuspendOptions s0ix;
  s0ix.s0ix = true;
  s0ix.dc9_allowed = false;
  CHECK(rig.pm_flow.suspend(s0ix) == SuspendStatus::Ok && rig.pm_flow.core_kept() && !rig.pm_flow.in_dc9());
  CHECK(rig.core.initialised() && rig.r.write_count() == 0);   // the DMC keeps the core in DC6: nothing written
  CHECK(rig.pm_flow.resume(CoreInitOptions{}) == SuspendStatus::Ok && rig.r.write_count() == 0 && !rig.pm_flow.core_kept());
  CHECK(rig.at("restore") > rig.at("irq_on"));
  // S0ix without the DMC: the core goes down, and DC9 is not allowed: no DC9.
  rig.dc.set_dmc_loaded(false);
  rig.r.clear_log();
  CHECK(rig.pm_flow.suspend(s0ix) == SuspendStatus::Ok && !rig.pm_flow.core_kept() && !rig.core.initialised() && !rig.pm_flow.in_dc9());
  CHECK(!(rig.r.peek(kDcStateEn) & kDc9) && rig.r.writes_to(kSouthChicken1).empty());
  CHECK(rig.pm_flow.resume(CoreInitOptions{}) == SuspendStatus::Ok && rig.core.initialised());
}

void test_runtime_pm() {
  Rig rig(info_for(0x9A49, 12), PchType::Tgp);
  CoreInitResult result;
  CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok);
  // No PME: polling; the OpRegion hears "D1"; the core goes down and DC9 is entered.
  CHECK(rig.pm_flow.runtime_suspend(false) == SuspendStatus::Ok && rig.pm_flow.in_dc9());
  CHECK(rig.at("tc_disconnect") == 0 && rig.at("poll_on") == 1 && rig.at("opregion_d1") == 2 && rig.at("outputs_off") == -1);
  CHECK(!rig.core.initialised() && (rig.r.peek(kDcStateEn) & kDc9));
  CHECK(rig.pm_flow.suspend(SuspendOptions{}) == SuspendStatus::WrongState);
  CHECK(rig.pm_flow.resume(CoreInitOptions{}) == SuspendStatus::WrongState);
  rig.log.clear();
  CHECK(rig.pm_flow.runtime_resume(CoreInitOptions{}) == SuspendStatus::Ok && rig.core.initialised() && !(rig.r.peek(kDcStateEn) & kDc9));
  CHECK(rig.at("opregion_d0") == 0 && rig.at("poll_off") == 1 && rig.at("irq_on") == 2 && rig.at("restore") == -1);
  // With PME the interrupts stay: no polling either way.
  rig.log.clear();
  CHECK(rig.pm_flow.runtime_suspend(true) == SuspendStatus::Ok && rig.at("poll_on") == -1);
  CHECK(rig.pm_flow.runtime_resume(CoreInitOptions{}) == SuspendStatus::Ok && rig.at("poll_off") == -1);
  CHECK(rig.pm_flow.runtime_resume(CoreInitOptions{}) == SuspendStatus::WrongState);
  // With the DMC loaded, DC6 is allowed again after the runtime resume.
  rig.dc.set_dmc_loaded(true);
  CHECK(rig.pm_flow.runtime_suspend(true) == SuspendStatus::Ok && !rig.dc.dmc_loaded());
  rig.dc.set_dmc_loaded(true);   // (the core reload would set it; this core has no DMC object)
  CHECK(rig.pm_flow.runtime_resume(CoreInitOptions{}) == SuspendStatus::Ok);
  CHECK(rig.dc.target() == DcTarget::Dc6 && (rig.r.peek(kDcStateEn) & 3u) == 2u);
}

void test_no_dc9_and_broxton() {
  {
    // Skylake: no DC9; no refclk workaround (SPT).
    Rig rig(info_for(0x1916, 9), PchType::Spt);
    CoreInitResult result;
    CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok);
    CHECK(rig.pm_flow.suspend(SuspendOptions{}) == SuspendStatus::Ok && !rig.pm_flow.in_dc9() && !(rig.r.peek(kDcStateEn) & kDc9));
    CHECK(rig.r.writes_to(kSouthChicken1).empty());
    CHECK(rig.pm_flow.resume(CoreInitOptions{}) == SuspendStatus::Ok && rig.core.initialised());
  }
  {
    // Broxton: DC9 with the panel power sequencers reset before and unlocked after.
    Rig rig(info_for(0x5A84, 9), PchType::None);
    CoreInitResult result;
    CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok);
    CHECK(rig.pm_flow.suspend(SuspendOptions{}) == SuspendStatus::Ok && rig.pm_flow.in_dc9() && rig.at("pps_reset") > rig.at("tc_disconnect"));
    CHECK(rig.pm_flow.resume(CoreInitOptions{}) == SuspendStatus::Ok && rig.at("pps_unlock") >= 0 && rig.at("pps_unlock") < rig.at("irq_on"));
  }
}

void test_failures() {
  {
    // DC9 refused (DC_STATE_EN does not take it): the workaround bit is cleared again.
    Rig rig(info_for(0x8A52, 11), PchType::Icp);
    CoreInitResult result;
    CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok);
    rig.hw.power.dc_stuck = true;
    CHECK(rig.pm_flow.suspend(SuspendOptions{}) == SuspendStatus::Dc9 && !rig.pm_flow.in_dc9() && rig.pm_flow.suspended());
    CHECK(!(rig.r.peek(kSouthChicken1) & kRefclkDis));
    rig.hw.power.dc_stuck = false;
    CHECK(rig.pm_flow.resume(CoreInitOptions{}) == SuspendStatus::Ok);
  }
  {
    // The core does not come back (PW1 stuck off): Core, with the core status; outputs not restored.
    Rig rig(info_for(0x9A49, 12), PchType::Tgp);
    CoreInitResult result;
    CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok);
    CHECK(rig.pm_flow.suspend(SuspendOptions{}) == SuspendStatus::Ok);
    rig.hw.power.stuck[0] = 1u << 0;   // PW_1
    CoreStatus core = CoreStatus::Ok;
    rig.log.clear();
    CHECK(rig.pm_flow.resume(CoreInitOptions{}, &core) == SuspendStatus::Core && core == CoreStatus::PowerWell);
    CHECK(rig.at("restore") == -1 && rig.pm_flow.suspended());
    rig.hw.power.stuck[0] = 0;
    CHECK(rig.pm_flow.resume(CoreInitOptions{}, &core) == SuspendStatus::Ok && core == CoreStatus::Ok);
  }
  {
    // Outputs that cannot be restored.
    Rig rig(info_for(0x9A49, 12), PchType::Tgp);
    CoreInitResult result;
    CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok);
    CHECK(rig.pm_flow.suspend(SuspendOptions{}) == SuspendStatus::Ok);
    rig.hooks.restore_ok = false;
    CHECK(rig.pm_flow.resume(CoreInitOptions{}) == SuspendStatus::Outputs && !rig.pm_flow.suspended());
  }
  {
    // A dead device while suspending.
    Rig rig(info_for(0x9A49, 12), PchType::Tgp);
    CoreInitResult result;
    CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok);
    rig.r.set_dead(true);
    const SuspendStatus s = rig.pm_flow.suspend(SuspendOptions{});
    CHECK(s == SuspendStatus::DeviceNotAnswering || s == SuspendStatus::Core);
  }
}

void test_display_reset_and_underrun() {
  {
    Rig rig(info_for(0x9A49, 12), PchType::Tgp);
    CoreInitResult result;
    CHECK(rig.core.init(CoreInitOptions{}, &result) == CoreStatus::Ok);
    rig.r.clear_log();
    CHECK(rig.pm_flow.display_reset(CoreInitOptions{}) == SuspendStatus::Ok && rig.core.initialised());
    CHECK(rig.at("outputs_off") == 0 && rig.at("irq_off") == 1 && rig.at("irq_on") == 2 && rig.at("restore") == 3 && rig.at("c10") == -1);
    // The core went down and up again between interrupts off and on, and the clock gating was programmed after the core.
    CHECK(rig.writes_at("irq_off") < rig.writes_at("irq_on"));
    CHECK(write_index(rig.r, 0x45404, 0x2u, 0) < write_index(rig.r, 0x45404, 0x2u, 0x2u, write_index(rig.r, 0x45404, 0x2u, 0)));
    rig.hooks.restore_ok = false;
    CHECK(rig.pm_flow.display_reset(CoreInitOptions{}) == SuspendStatus::Outputs);
    rig.hooks.restore_ok = true;
    // Not while suspended.
    CHECK(rig.pm_flow.suspend(SuspendOptions{}) == SuspendStatus::Ok && rig.pm_flow.display_reset(CoreInitOptions{}) == SuspendStatus::WrongState);
  }
  {
    // Version 30: Wa_14022081154 after the interrupts, before the outputs.
    Rig rig(info_for(0xB080, 30, 0, step('B', 0)), PchType::Lnl);
    CHECK(workaround_applies(rig.info, rig.pch, Workaround::Wa14022081154));
    CHECK(rig.pm_flow.display_reset(CoreInitOptions{}) == SuspendStatus::Ok);
    CHECK(rig.at("irq_on") < rig.at("c10") && rig.at("c10") < rig.at("restore"));
    rig.hooks.c10_ok = false;
    rig.log.clear();
    CHECK(rig.pm_flow.display_reset(CoreInitOptions{}) == SuspendStatus::C10Pll && rig.at("restore") == -1);
  }
  {
    // 15.6 step 1: FBC on the pipe is switched off and stays off.
    Rig rig(info_for(0x9A49, 12), PchType::Tgp);
    struct NoStolen final : IFbcStolenMemory {
      uint64_t stolen_size() const override { return 64u << 20; }
      bool allocate(uint64_t, uint64_t, uint64_t, uint64_t* offset) override {
        *offset = 1u << 20;
        return true;
      }
      void release(uint64_t) override {}
    } stolen;
    IntelDisplaySklFbc fbc(rig.r, rig.info, stolen, 0, nullptr);
    rig.pm_flow.fifo_underrun(0, &fbc);
    CHECK(fbc.blocked_by_underrun() && rig.pm_flow.underruns(0) == 1);
    rig.pm_flow.fifo_underrun(1, nullptr);
    rig.pm_flow.fifo_underrun(9, nullptr);
    CHECK(rig.pm_flow.underruns(1) == 1 && rig.pm_flow.underruns(9) == 0);
  }
}

}  // namespace

int main() {
  test_system_suspend_icelake();
  test_s0ix_keeps_core();
  test_runtime_pm();
  test_no_dc9_and_broxton();
  test_failures();
  test_display_reset_and_underrun();
  if (g_failed) {
    printf("IntelDisplaySklSuspendTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklSuspendTest: all passed\n");
  return 0;
}
