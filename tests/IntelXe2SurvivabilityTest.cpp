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

// Survivability mode (Xe2Xe3.md 15.6, 7.1 step 5) against the pcode model of FakeIntelXe2Device: integrated parts and virtual
// functions never wait, the ready wait and every outcome of the boot decision (failures of both kinds and both breadcrumb versions,
// time-outs with and without the administrator's switch, a dead device), the words read as word 0 flags them, what may run in each
// state (with and without FDO mode, per platform), the change to runtime survivability from a CSC error and from a RAS report with
// its wedge, dropped requests, and many threads racing to report errors.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Survivability.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kScratch = 0x138320;

struct FakeWedge final : IXe2WedgeSink {
  std::atomic<int> calls{0};
  std::atomic<int> last{-1};
  void declare_wedged(WedgeRecovery recovery) override {
    calls.fetch_add(1);
    last.store(static_cast<int>(recovery));
  }
};

// pcode answers the discrete status command with `data0` (bit 0: initialisation complete).
void ready_pcode(FakeIntelXe2Device& dev, uint32_t data0) {
  dev.set_pcode_handler([data0](const FakeIntelXe2Device::PcodeRequest& r) {
    FakeIntelXe2Device::PcodeAnswer a;
    if (r.command == 0x7E && r.param1 == 0) a.data0 = data0;
    else a.error = 1;
    return a;
  });
}

void set_scratch(FakeIntelXe2Device& dev, const uint32_t (&words)[8]) {
  for (uint32_t n = 0; n < 8; ++n) dev.regs.poke(kScratch + 4 * n, words[n]);
}

struct Rig {
  FakeIntelXe2Device dev;
  FakeDriverTime time;
  IntelXe2Mmio mmio{dev.regs, false};
  IntelXe2Pcode pcode{mmio, time};
  FakeWedge wedge;
  IntelXe2Survivability surv;
  Rig(Xe2Platform platform, bool vf = false) : surv(mmio, pcode, wedge, platform, vf) {}
};

void test_not_applicable() {
  for (const Xe2Platform p : {Xe2Platform::LunarLake, Xe2Platform::PantherLake, Xe2Platform::WildcatLake, Xe2Platform::NovaLakeS,
                              Xe2Platform::NovaLakeP}) {
    Rig r(p);
    r.dev.regs.poke(kScratch, 4u << 1);   // a failure in the scratch word changes nothing on an integrated part
    const SurvivabilityBoot b = r.surv.boot_check(false);
    CHECK(b.decision == SurvivabilityDecision::Normal && !b.waited && b.pcode == PcodeStatus::Ok);
    CHECK(r.dev.pcode_commands() == 0 && r.dev.regs.read_count(kScratch) == 0);
    CHECK(r.surv.state() == SurvivabilityState::Normal && !r.surv.active() && !r.surv.flash_required());
    // A CSC error report on an integrated part is dropped.
    r.surv.csc_firmware_error(1);
    CHECK(!r.surv.process_pending() && r.surv.dropped_requests() == 1 && r.wedge.calls == 0);
  }
  // A virtual function of Battlemage: no wait, never the mode.
  Rig r(Xe2Platform::Battlemage, true);
  CHECK(r.surv.boot_check(true).decision == SurvivabilityDecision::Normal && r.dev.pcode_commands() == 0);
  r.surv.ras_csc_firmware_error();
  CHECK(!r.surv.process_pending() && r.surv.state() == SurvivabilityState::Normal);
}

void test_boot_normal() {
  Rig r(Xe2Platform::Battlemage);
  ready_pcode(r.dev, 1u | (1u << 31));
  const SurvivabilityBoot b = r.surv.boot_check(false);
  CHECK(b.decision == SurvivabilityDecision::Normal && b.waited && b.pcode == PcodeStatus::Ok);
  CHECK(r.surv.link_downgrade());
  CHECK(r.surv.state() == SurvivabilityState::Normal && r.surv.cause() == SurvivabilityCause::None);
  PcodeScratch s;
  CHECK(!r.surv.scratch(&s));   // nothing published for a normal boot
  CHECK(r.dev.regs.read_count(kScratch) == 1);
  // Everything of the platform may run.
  for (const Xe2Service sv : {Xe2Service::CscHeci, Xe2Service::SocRemapper, Xe2Service::HardwareMonitor, Xe2Service::Nvm,
                              Xe2Service::I2c, Xe2Service::I2cInterrupt, Xe2Service::Gt, Xe2Service::Guc, Xe2Service::Display,
                              Xe2Service::MemoryManager}) {
    CHECK(r.surv.allowed(sv));
  }
  CHECK(!r.surv.allowed(Xe2Service::Count));
}

void test_boot_enter() {
  // Breadcrumb version 2, critical failure, FDO mode, history, overflow and auxiliary words.
  const uint32_t word0 = (2u << 29) | (1u << 11) | (1u << 10) | (1u << 9) | (1u << 4) | (4u << 1);
  const uint32_t words[8] = {word0, 0x04030201, 0x55, 3, 4, 5, 6, 7};
  Rig r(Xe2Platform::Battlemage);
  ready_pcode(r.dev, 1);
  set_scratch(r.dev, words);
  const SurvivabilityBoot b = r.surv.boot_check(false);
  CHECK(b.decision == SurvivabilityDecision::Enter && b.pcode == PcodeStatus::Ok);
  CHECK(r.surv.state() == SurvivabilityState::Boot && r.surv.cause() == SurvivabilityCause::BootFailure);
  CHECK(r.surv.active() && r.surv.flash_required() && r.surv.fdo_mode());
  PcodeScratch s;
  CHECK(r.surv.scratch(&s));
  for (uint32_t n = 0; n < 8; ++n) CHECK(s.words[n] == words[n]);
  CHECK(s.boot == BootStatus::CriticalFailure && s.breadcrumb_version == 2 && s.postcode(0) == 1 && s.postcode(3) == 4);
  // What runs in the mode.
  CHECK(r.surv.allowed(Xe2Service::CscHeci) && r.surv.allowed(Xe2Service::SocRemapper) && r.surv.allowed(Xe2Service::HardwareMonitor));
  CHECK(r.surv.allowed(Xe2Service::I2c) && !r.surv.allowed(Xe2Service::I2cInterrupt));
  CHECK(r.surv.allowed(Xe2Service::Nvm));   // FDO mode
  CHECK(!r.surv.allowed(Xe2Service::Gt) && !r.surv.allowed(Xe2Service::Guc) && !r.surv.allowed(Xe2Service::Display) &&
        !r.surv.allowed(Xe2Service::MemoryManager));
  // The mode is not left, and a later CSC error adds nothing.
  r.surv.csc_firmware_error(1);
  CHECK(!r.surv.process_pending() && r.surv.dropped_requests() == 1 && r.wedge.calls == 0);
  CHECK(r.surv.state() == SurvivabilityState::Boot);

  // Non-critical failure without FDO: the flash is not reachable directly.
  {
    Rig q(Xe2Platform::Battlemage);
    ready_pcode(q.dev, 1);
    q.dev.regs.poke(kScratch, (2u << 29) | (7u << 1));
    CHECK(q.surv.boot_check(false).decision == SurvivabilityDecision::Enter);
    CHECK(!q.surv.fdo_mode() && !q.surv.allowed(Xe2Service::Nvm) && q.surv.allowed(Xe2Service::CscHeci));
    PcodeScratch t;
    CHECK(q.surv.scratch(&t) && t.boot == BootStatus::NonCriticalFailure);
    // Word 0 flags no other word: none is read.
    CHECK(q.dev.regs.read_count(kScratch + 4) == 0 && q.dev.regs.read_count(kScratch + 12) == 0);
  }
  // Version 1: a non-critical failure enters, a critical one fails the probe (with the words kept for the log).
  {
    Rig q(Xe2Platform::Battlemage);
    ready_pcode(q.dev, 1);
    q.dev.regs.poke(kScratch, (1u << 29) | (7u << 1));
    CHECK(q.surv.boot_check(false).decision == SurvivabilityDecision::Enter);
  }
  {
    Rig q(Xe2Platform::Battlemage);
    ready_pcode(q.dev, 1);
    q.dev.regs.poke(kScratch, (1u << 29) | (4u << 1));
    CHECK(q.surv.boot_check(true).decision == SurvivabilityDecision::FailProbe);
    CHECK(q.surv.state() == SurvivabilityState::Normal);
    PcodeScratch t;
    CHECK(q.surv.scratch(&t) && t.boot == BootStatus::CriticalFailure);
  }
  // Forced by the administrator with a healthy pcode.
  {
    Rig q(Xe2Platform::Battlemage);
    ready_pcode(q.dev, 1);
    CHECK(q.surv.boot_check(true).decision == SurvivabilityDecision::Enter);
    CHECK(q.surv.state() == SurvivabilityState::Boot && q.surv.cause() == SurvivabilityCause::Forced);
  }
  // Crescent Island: no CSC HECI; the NVM only with FDO mode.
  {
    Rig q(Xe2Platform::CrescentIsland);
    ready_pcode(q.dev, 1);
    q.dev.regs.poke(kScratch, (3u << 29) | (1u << 4) | (7u << 1));
    CHECK(q.surv.boot_check(false).decision == SurvivabilityDecision::Enter);
    CHECK(!q.surv.allowed(Xe2Service::CscHeci) && q.surv.allowed(Xe2Service::Nvm) && q.surv.allowed(Xe2Service::SocRemapper));
  }
}

void test_boot_timeout_and_dead() {
  // pcode never reports ready: with no failure in the scratch word the probe fails; forced, the mode is entered.
  for (const bool forced : {false, true}) {
    Rig r(Xe2Platform::Battlemage);
    ready_pcode(r.dev, 0);
    const SurvivabilityBoot b = r.surv.boot_check(forced, 20'000);
    CHECK(b.pcode == PcodeStatus::Timeout && r.dev.pcode_commands() > 1);
    CHECK(b.decision == (forced ? SurvivabilityDecision::Enter : SurvivabilityDecision::FailProbe));
    CHECK(r.surv.active() == forced);
  }
  // Time-out with a failure reported: the failure decides.
  {
    Rig r(Xe2Platform::Battlemage);
    ready_pcode(r.dev, 0);
    r.dev.regs.poke(kScratch, (2u << 29) | (4u << 1));
    CHECK(r.surv.boot_check(false, 20'000).decision == SurvivabilityDecision::Enter);
  }
  // A mailbox that never finishes a command.
  {
    Rig r(Xe2Platform::Battlemage);
    r.dev.set_pcode_never_done(true);
    CHECK(r.surv.boot_check(false, 50'000).decision == SurvivabilityDecision::FailProbe);
  }
  // A dead device: all-ones would read as a non-critical failure; the probe fails instead and no scratch word is read.
  {
    Rig r(Xe2Platform::Battlemage);
    r.dev.regs.set_dead(true);
    const SurvivabilityBoot b = r.surv.boot_check(true);
    CHECK(b.pcode == PcodeStatus::Dead && b.decision == SurvivabilityDecision::FailProbe && !r.surv.active());
    CHECK(r.dev.regs.read_count(kScratch) == 0);
  }
}

void test_runtime() {
  Rig r(Xe2Platform::Battlemage);
  ready_pcode(r.dev, 1);
  CHECK(r.surv.boot_check(false).decision == SurvivabilityDecision::Normal);
  // pcode sets FDO mode with the error.
  r.dev.regs.poke(kScratch, (2u << 29) | (1u << 4) | (1u << 9));
  for (uint32_t n = 3; n < 8; ++n) r.dev.regs.poke(kScratch + 4 * n, 0x100 + n);
  r.surv.csc_firmware_error(0);   // no error bit: nothing recorded
  CHECK(!r.surv.pending());
  // Interrupt side: recorded only, nothing read.
  const uint64_t reads_before = r.dev.regs.read_count(kScratch);
  r.surv.csc_firmware_error(1u << 2);
  CHECK(r.surv.pending() && r.dev.regs.read_count(kScratch) == reads_before && r.wedge.calls == 0);
  r.surv.csc_firmware_error(1u);   // a second before the work ran
  CHECK(r.surv.dropped_requests() == 1);
  CHECK(r.surv.process_pending());
  CHECK(!r.surv.pending() && r.wedge.calls == 1 && r.wedge.last == static_cast<int>(WedgeRecovery::VendorSpecific));
  CHECK(r.surv.state() == SurvivabilityState::Runtime && r.surv.cause() == SurvivabilityCause::CscFatalError);
  CHECK(r.surv.flash_required() && r.surv.fdo_mode());
  PcodeScratch s;
  CHECK(r.surv.scratch(&s) && s.auxinfo && s.words[3] == 0x103 && s.words[7] == 0x107);
  CHECK(!r.surv.allowed(Xe2Service::Gt) && !r.surv.allowed(Xe2Service::Guc) && r.surv.allowed(Xe2Service::Nvm) &&
        r.surv.allowed(Xe2Service::CscHeci) && r.surv.allowed(Xe2Service::I2cInterrupt));
  // Nothing pending: nothing done. Another report: dropped, no second wedge.
  CHECK(!r.surv.process_pending());
  r.surv.ras_csc_firmware_error();
  CHECK(!r.surv.process_pending() && r.wedge.calls == 1 && r.surv.dropped_requests() == 2);
  CHECK(wedge_recovery_name(WedgeRecovery::VendorSpecific)[0] == 'v' && survivability_state_name(SurvivabilityState::Runtime)[0] == 'r');

  // Crescent Island RAS report.
  Rig c(Xe2Platform::CrescentIsland);
  ready_pcode(c.dev, 1);
  CHECK(c.surv.boot_check(false).decision == SurvivabilityDecision::Normal);
  c.surv.ras_csc_firmware_error();
  CHECK(c.surv.process_pending() && c.surv.cause() == SurvivabilityCause::RasCscFirmwareError && c.wedge.calls == 1);
  CHECK(!c.surv.fdo_mode() && !c.surv.allowed(Xe2Service::Nvm));
}

void test_threads() {
  for (int round = 0; round < 20; ++round) {
    Rig r(Xe2Platform::Battlemage);
    ready_pcode(r.dev, 1);
    CHECK(r.surv.boot_check(false).decision == SurvivabilityDecision::Normal);
    std::atomic<int> entered{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
      threads.emplace_back([&, t] {
        for (int i = 0; i < 200; ++i) {
          if (((t + i) & 1) == 0) r.surv.csc_firmware_error(1);
          else if (r.surv.process_pending()) entered.fetch_add(1);
          PcodeScratch s;
          if (r.surv.scratch(&s)) CHECK(s.words[0] == 0);
          (void)r.surv.allowed(Xe2Service::Gt);
        }
      });
    }
    for (auto& th : threads) th.join();
    while (r.surv.process_pending()) entered.fetch_add(1);
    CHECK(entered == 1 && r.wedge.calls == 1 && r.surv.state() == SurvivabilityState::Runtime);
  }
}

}  // namespace

int main() {
  test_not_applicable();
  test_boot_normal();
  test_boot_enter();
  test_boot_timeout_and_dead();
  test_runtime();
  test_threads();
  if (g_failed != 0) {
    printf("IntelXe2SurvivabilityTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2SurvivabilityTest: all passed\n");
  return 0;
}
