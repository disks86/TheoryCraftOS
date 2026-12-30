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

// IntelXe2Services: the SoC-level parts of 7.1 steps 17 and 21 joined to a probed device (Xe2Xe3.md 7.1, 14.7, 15.6, 15.8, 15.9).
// BAR 0 is tests/FakeIntelXe2Device.hpp with the flash window routed to tests/FakeIntelXe2Nvm.hpp and a small DesignWare controller
// model on the I2C block (as IntelXe2I2cTest's).
//
// Checks: which parts exist per platform (Lunar Lake none, Battlemage remapper/PMT/flash/I2C, Crescent Island remapper/UID/MERT/flash/
// I2C) and in boot survivability (no I2C interrupt, the flash only with FDO mode, no MERT); the I2C bring-up order (interrupt reset,
// the master with the firmware's counts, the interrupt enable), a bus without counts and a controller that is not DesignWare; the AMC
// alert from the interrupt to the wedge through the worker, held back across a suspend and asked after the resume; the D3hot/D0 and
// D3cold power sequence with the master set up again; PMT reads refused while suspended; MERT errors wedging from the worker once; a
// CSC error's runtime survivability carried out by the worker; the device UID; missing parts; stop() giving everything back; and the
// worker thread with interrupts raised from several threads.
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "FakeIntelXe2Nvm.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Services.hpp"

namespace hardware {
void delay_us(uint64_t) {}   // DesignWareI2c's own short polls: the controller model answers at once
}  // namespace hardware

using namespace hardware::intel_xe2;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;
using drivertest::FakeIntelXe2Nvm;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kPrefix = 0x280164, kPostfix = 0x280168;
constexpr uint32_t kCfgCmd = 0x376004, kCfgPm = 0x376084, kBridge = 0x359200;
constexpr uint32_t kDw = 0x377400;
constexpr uint32_t kScratch = 0x138320;
constexpr uint32_t kRemap = 0x280008;
constexpr uint32_t kGuid = (0xE2F8u << 12) | (1u << 28);   // power unit, telemetry, Battlemage
constexpr uint32_t kSmbusStat = kDw + 0xC8, kSmbusClear = kDw + 0xD4, kAlert = 1u << 10;

struct FakeWedge final : IXe2WedgeSink {
  std::mutex m;
  std::vector<WedgeRecovery> calls;
  void declare_wedged(WedgeRecovery recovery) override {
    std::lock_guard<std::mutex> g(m);
    calls.push_back(recovery);
  }
  size_t count() {
    std::lock_guard<std::mutex> g(m);
    return calls.size();
  }
  WedgeRecovery last() {
    std::lock_guard<std::mutex> g(m);
    return calls.empty() ? WedgeRecovery::None : calls.back();
  }
};

// The flash window and its two status registers go to the flash model, everything else to the device model.
struct Bar0 final : hardware::driver::IRegisterSpace {
  FakeIntelXe2Device& dev;
  FakeIntelXe2Nvm& nvm;
  Bar0(FakeIntelXe2Device& d, FakeIntelXe2Nvm& n) : dev(d), nvm(n) {}
  static bool flash(uint64_t offset) {
    return (offset >= FakeIntelXe2Nvm::kWindow && offset < FakeIntelXe2Nvm::kWindow + 0x80) || offset == FakeIntelXe2Nvm::kDebug ||
           offset == FakeIntelXe2Nvm::kProtected || offset == FakeIntelXe2Nvm::kFwsts2;
  }
  uint64_t read(uint64_t offset, uint8_t bytes) override { return flash(offset) ? nvm.read(offset, bytes) : dev.regs.read(offset, bytes); }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (flash(offset)) return nvm.write(offset, bytes, value);
    dev.regs.write(offset, bytes, value);
  }
  uint64_t length() const override { return FakeIntelXe2Device::kBar0Bytes; }
};

// A DesignWare controller as DesignWareI2c and 15.9 use it (the shape of IntelXe2I2cTest's): the enable status follows the enable bit,
// the transmit FIFO has room, a read command queues the next reply byte, the receive level counts the queued bytes.
struct DwModel {
  FakeIntelXe2Device& dev;
  std::mutex m;
  std::vector<std::vector<uint8_t>> written;
  std::deque<uint8_t> replies;
  std::deque<uint8_t> rx;
  uint32_t con_writes = 0;

  explicit DwModel(FakeIntelXe2Device& d, bool designware = true) : dev(d) {
    dev.regs.poke(kDw + 0xFC, designware ? 0x44570140 : 0x12345678);
    dev.regs.poke(kDw + 0xF4, (7u << 16) | (7u << 8));
    dev.regs.define(kDw + 0x9C).on_read([this](uint64_t) -> uint64_t { return dev.regs.peek(kDw + 0x6C) & 1; });
    dev.regs.define(kDw + 0x78).on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> g(m);
      return rx.size();
    });
    dev.regs.define(kDw + 0x00).on_write([this](uint64_t) {
      std::lock_guard<std::mutex> g(m);
      ++con_writes;
    });
    dev.regs.define(kDw + 0x04).on_write([this](uint64_t) {
      std::lock_guard<std::mutex> g(m);
      written.emplace_back();
    });
    dev.regs.define(kDw + 0x10).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(m);
      if (v & (1u << 8)) {
        rx.push_back(replies.empty() ? 0xEE : replies.front());
        if (!replies.empty()) replies.pop_front();
      } else if (!written.empty()) {
        written.back().push_back(static_cast<uint8_t>(v));
      }
    });
    dev.regs.define(kDw + 0x10).on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> g(m);
      if (rx.empty()) return 0;
      const uint8_t b = rx.front();
      rx.pop_front();
      return b;
    });
  }
  void counts(uint32_t ss_h, uint32_t ss_l, uint32_t fs_h, uint32_t fs_l, uint32_t hold) {
    dev.regs.poke(kDw + 0x14, ss_h);
    dev.regs.poke(kDw + 0x18, ss_l);
    dev.regs.poke(kDw + 0x1C, fs_h);
    dev.regs.poke(kDw + 0x20, fs_l);
    dev.regs.poke(kDw + 0x7C, hold);
  }
  void reply(uint8_t reason) {
    const uint8_t r[13] = {0x0F, 11, 0x8F, 1, 12, 8, 0xC8, 0x7E, 0x80, 0x86, 0x01, 0x00, reason};
    std::lock_guard<std::mutex> g(m);
    for (uint8_t b : r) replies.push_back(b);
  }
  size_t transactions() {
    std::lock_guard<std::mutex> g(m);
    return written.size();
  }
};

void set_endpoint(FakeIntelXe2Device& dev, uint8_t caps, uint16_t amc) {
  dev.regs.poke(kPrefix, 0xDEu | (uint32_t{caps} << 8));
  dev.regs.poke(kPostfix, amc);
}

// A healthy discrete pcode: the ready wait passes.
void ready_pcode(FakeIntelXe2Device& dev) {
  dev.set_pcode_handler([](const FakeIntelXe2Device::PcodeRequest& r) {
    FakeIntelXe2Device::PcodeAnswer a;
    if (r.command == 0x7E && r.param1 == 0) a.data0 = 1;
    else a.error = 1;
    return a;
  });
}

void layout(FakeIntelXe2Nvm& nvm) { nvm.set_layout({{0, {0, 1}}, {2, {2, 5}}}, (1u << 8) | (1u << 10)); }

struct Rig {
  FakeIntelXe2Device dev;
  FakeIntelXe2Nvm nvm;
  Bar0 bar{dev, nvm};
  FakeDriverTime time;
  IntelXe2Mmio mmio{bar, false};
  IntelXe2Pcode pcode{mmio, time};
  FakeWedge wedge;
  Xe2Identity identity;
  Optional<IntelXe2Survivability> surv;
  Optional<IntelXe2Services> services;
  Optional<DwModel> dw;

  explicit Rig(Xe2Platform platform, bool designware = true) {
    identity.platform = platform;
    ready_pcode(dev);
    layout(nvm);
    dw.emplace(dev, designware);
    surv.emplace(mmio, pcode, wedge, platform, false);
  }
  IntelXe2Services& make(bool worker = false) {
    Xe2ServicesParts p;
    p.mmio = &mmio;
    p.time = &time;
    p.wedge = &wedge;
    p.survivability = &*surv;
    p.identity = &identity;
    Xe2ServicesOptions o;
    o.worker = worker;
    return services.emplace(p, o);
  }
};

void test_missing_parts() {
  Rig r(Xe2Platform::Battlemage);
  Xe2ServicesParts p;
  IntelXe2Services none(p, Xe2ServicesOptions{});
  CHECK(!none.start() && !none.started());
  p.mmio = &r.mmio;
  p.time = &r.time;
  p.wedge = &r.wedge;
  p.survivability = &*r.surv;
  IntelXe2Services no_identity(p, Xe2ServicesOptions{});
  CHECK(!no_identity.start());
  Xe2Identity bad;
  bad.platform = Xe2Platform::Count;
  p.identity = &bad;
  IntelXe2Services bad_platform(p, Xe2ServicesOptions{});
  CHECK(!bad_platform.start() && r.dev.regs.write_count() == 0);
  none.stop();
  none.suspend();
  none.resume(true);
  CHECK(!none.mert_interrupt() && !none.i2c_interrupt());
}

void test_integrated() {
  Rig r(Xe2Platform::LunarLake);
  CHECK(r.surv->boot_check(false).decision == SurvivabilityDecision::Normal);
  set_endpoint(r.dev, 1, 0x50);   // even a record that reads right is not looked at
  IntelXe2Services& s = r.make();
  CHECK(s.start() && s.started());
  CHECK(!s.remapper() && !s.pmt() && !s.mert() && !s.nvm() && !s.i2c() && !s.i2c_bus());
  CHECK(s.bus_state() == Xe2I2cBusState::Absent && s.nvm_status() == NvmStatus::NotProbed && !s.device_uid().has_value());
  CHECK(r.dev.regs.read_count(kPrefix) == 0 && r.dev.regs.write_count() == 0);
  CHECK(!s.mert_interrupt() && !s.i2c_interrupt());
  CHECK(!s.start());   // once
  s.stop();
  CHECK(!s.started());
}

void test_battlemage() {
  Rig r(Xe2Platform::Battlemage);
  CHECK(r.surv->boot_check(false).decision == SurvivabilityDecision::Normal);
  set_endpoint(r.dev, 1, 0x50);
  r.dw->counts(0x190, 0x1D6, 0x3C, 0x82, 0x1E);
  r.dev.regs.poke(kCfgCmd, 0x0400);
  r.dev.regs.poke(kCfgPm, 0x0003);
  r.dev.regs.poke(kBridge, 0x01);
  r.dev.regs.poke(0x35B004, kGuid);
  r.nvm.fwsts2_value = 0x8;   // no override
  IntelXe2Services& s = r.make();
  r.dev.regs.clear_log();
  CHECK(s.start());
  CHECK(s.remapper() && s.remapper()->has_telemetry() && !s.remapper()->has_sysctrl() && s.pmt() && s.pmt()->supported());
  CHECK(!s.mert() && !s.device_uid().has_value() && s.device_uid_status() == DeviceUidStatus::Unsupported);
  CHECK(s.nvm() != nullptr && s.nvm_status() == NvmStatus::Ok);
  CHECK(s.i2c() && s.i2c()->interrupt_usable() && s.bus_state() == Xe2I2cBusState::Ready && s.i2c_bus());
  // The firmware's counts were written back as they were, fast mode, and the interrupt was reset before the master was set up and
  // enabled after it.
  CHECK(r.dev.regs.peek(kDw + 0x1C) == 0x3C && r.dev.regs.peek(kDw + 0x20) == 0x82 && r.dev.regs.peek(kDw + 0x7C) == 0x1E);
  CHECK((r.dev.regs.peek(kDw + 0x00) & (3u << 1)) == (2u << 1));
  std::vector<uint64_t> bridge = r.dev.regs.writes_to(kBridge);
  CHECK(bridge.size() == 2 && bridge[0] == 0x01 && bridge[1] == 0x03);
  std::vector<uint64_t> cmd = r.dev.regs.writes_to(kCfgCmd);
  CHECK(cmd.size() == 3 && cmd[0] == 0x0406 && cmd[1] == 0x0406 && cmd[2] == 0x0006);   // power-up, reset, enable
  CHECK(r.dev.regs.peek(kCfgPm) == 0);

  // PMT telemetry through the remapper.
  uint64_t energy = 0;
  CHECK(s.pmt()->read_counter(PmtCounter::Energy, &energy) == PmtStatus::Ok);
  CHECK((r.dev.regs.peek(kRemap) >> 24) == 0);

  // An alert: cleared in the interrupt, asked for on the worker (here pump), reason 2 wedges the device, INTx on again.
  r.dw->reply(2);
  r.dev.regs.poke(kSmbusStat, kAlert);
  r.dev.regs.poke(kCfgCmd, 0x0406);
  CHECK(s.i2c_interrupt());
  CHECK(r.dev.regs.writes_to(kSmbusClear) == std::vector<uint64_t>{kAlert} && r.wedge.count() == 0);
  const uint64_t t0 = r.time.now_us();
  s.pump();
  CHECK(r.wedge.count() == 1 && r.wedge.last() == WedgeRecovery::RebindOrBusReset);
  CHECK(r.time.now_us() - t0 >= kAmcResponseDelayUs && r.dw->transactions() == 2);
  CHECK(s.last_alert().status == AmcStatus::Ok && s.last_alert().alert == AmcAlert::ThermalTrip && s.last_alert().wedged);
  CHECK((r.dev.regs.peek(kCfgCmd) & kPciCommandIntxDisable) == 0);
  Xe2ServicesCounters c = s.counters();
  CHECK(c.i2c_interrupts == 1 && c.amc_alerts == 1 && c.amc_wedges == 1 && c.amc_failures == 0 && c.worker_runs == 1);
  s.pump();   // nothing pending: nothing runs
  CHECK(s.counters().worker_runs == 1);

  // A source that is not an alert: cleared, no worker run.
  r.dev.regs.poke(kSmbusStat, 0x3);
  CHECK(s.i2c_interrupt());
  s.pump();
  CHECK(s.counters().worker_runs == 1 && s.counters().amc_alerts == 1);

  // An alert just before a suspend is held back (the controller is in D3hot), then asked after the resume.
  r.dw->reply(0);   // no reason: no wedge
  r.dev.regs.poke(kSmbusStat, kAlert);
  CHECK(s.i2c_interrupt());
  r.dev.regs.clear_log();
  s.suspend();
  CHECK((r.dev.regs.peek(kCfgPm) & 3) == 3 && (r.dev.regs.peek(kCfgCmd) & kPciCommandIntxDisable) != 0);
  CHECK(s.pmt()->read_counter(PmtCounter::Energy, &energy) == PmtStatus::Suspended);
  s.pump();
  CHECK(s.counters().amc_alerts == 1 && r.dw->transactions() == 2 && s.i2c()->alert_pending());
  const uint32_t con_before = r.dw->con_writes;
  s.resume(false);
  CHECK((r.dev.regs.peek(kCfgPm) & 3) == 0 && r.dw->con_writes == con_before);   // from D3hot the master keeps its programming
  s.pump();
  CHECK(s.counters().amc_alerts == 2 && r.wedge.count() == 1 && s.last_alert().alert == AmcAlert::Unknown && !s.last_alert().wedged);
  CHECK(s.pmt()->read_counter(PmtCounter::Energy, &energy) == PmtStatus::Ok);
  // From D3cold: memory and bus master again, and the master is set up again.
  s.suspend();
  r.dev.regs.poke(kCfgCmd, 0);
  s.resume(true);
  CHECK((r.dev.regs.peek(kCfgCmd) & (kPciCommandMemory | kPciCommandMaster)) == (kPciCommandMemory | kPciCommandMaster));
  CHECK(r.dw->con_writes > con_before && s.bus_state() == Xe2I2cBusState::Ready);

  // Removal: the interrupt off, every part gone.
  r.dev.regs.poke(kBridge, 0x03);
  s.stop();
  CHECK((r.dev.regs.peek(kBridge) & 2) == 0 && (r.dev.regs.peek(kCfgCmd) & kPciCommandIntxDisable) != 0);
  CHECK(!s.started() && !s.i2c() && !s.pmt() && !s.remapper() && !s.nvm() && s.bus_state() == Xe2I2cBusState::Absent);
  CHECK(!s.i2c_interrupt());
}

void test_bus_failures() {
  // No counts left by the firmware (0, or a dead read of all-ones): the bus is not started, an alert is still cleared and INTx comes
  // back after the failed request.
  for (const uint32_t bad : {0u, 0xFFFFFFFFu, 0x10000u}) {
    Rig r(Xe2Platform::Battlemage);
    CHECK(r.surv->boot_check(false).decision == SurvivabilityDecision::Normal);
    set_endpoint(r.dev, 1, 0x50);
    r.dw->counts(0x190, 0x1D6, bad, 0x82, 0);
    IntelXe2Services& s = r.make();
    CHECK(s.start() && s.i2c() && s.bus_state() == Xe2I2cBusState::NoCounts && !s.i2c_bus());
    CHECK(r.dw->con_writes == 0);
    r.dev.regs.poke(kSmbusStat, kAlert);
    r.dev.regs.poke(kCfgCmd, 0x0406);
    CHECK(s.i2c_interrupt());
    s.pump();
    CHECK(s.last_alert().status == AmcStatus::SendFailed && s.counters().amc_failures == 1 && r.wedge.count() == 0);
    CHECK((r.dev.regs.peek(kCfgCmd) & kPciCommandIntxDisable) == 0);
  }
  // A controller that is not DesignWare.
  Rig r(Xe2Platform::Battlemage, false);
  CHECK(r.surv->boot_check(false).decision == SurvivabilityDecision::Normal);
  set_endpoint(r.dev, 1, 0x50);
  r.dw->counts(1, 2, 3, 4, 0);
  IntelXe2Services& s = r.make();
  CHECK(s.start() && s.bus_state() == Xe2I2cBusState::NotDesignWare && !s.i2c_bus());
  CHECK(i2c_bus_state_name(Xe2I2cBusState::NotDesignWare)[0] != '?' && i2c_bus_state_name(Xe2I2cBusState::Ready)[0] != '?');
  // No controller (a wrong cookie): no I2C at all, the rest still there.
  Rig q(Xe2Platform::Battlemage);
  CHECK(q.surv->boot_check(false).decision == SurvivabilityDecision::Normal);
  q.dev.regs.poke(kPrefix, 0xAD);
  IntelXe2Services& t = q.make();
  CHECK(t.start() && !t.i2c() && t.bus_state() == Xe2I2cBusState::Absent && t.remapper() && !t.i2c_interrupt());
  // A flash without its signature: not offered, the reason kept.
  Rig f(Xe2Platform::Battlemage);
  CHECK(f.surv->boot_check(false).decision == SurvivabilityDecision::Normal);
  f.nvm.put32(0x10, 0);
  IntelXe2Services& u = f.make();
  CHECK(u.start() && !u.nvm() && u.nvm_status() == NvmStatus::NoSignature);
}

void test_crescent_island() {
  Rig r(Xe2Platform::CrescentIsland);
  CHECK(r.surv->boot_check(false).decision == SurvivabilityDecision::Normal);
  set_endpoint(r.dev, 0, 0x50);   // the interrupt not wired
  r.dw->counts(0x190, 0x1D6, 0x3C, 0x82, 0);
  r.dev.regs.poke(0x10200C, 0x0123'4567);
  r.dev.regs.poke(0x102008, 0x89AB'CDEF);
  IntelXe2Services& s = r.make();
  CHECK(s.start());
  CHECK(s.remapper() && s.remapper()->has_sysctrl() && !s.pmt() && s.mert() && s.mert()->supported());
  CHECK(s.device_uid().has_value() && *s.device_uid() == 0x0123'4567'89AB'CDEFull && s.device_uid_status() == DeviceUidStatus::Ok);
  CHECK(s.i2c() && !s.i2c()->interrupt_usable() && s.bus_state() == Xe2I2cBusState::Ready && s.nvm());
  // MERT: an LMTT fault is only counted; an unmapped-GGTT access wedges, from the worker, once.
  r.dev.regs.poke(kMertErrorPort, (3u << 9) | kMertCodeLmttFault);
  CHECK(s.mert_interrupt());
  s.pump();
  CHECK(r.wedge.count() == 0 && s.mert()->lmtt_faults() == 1 && r.dev.regs.peek(kMertErrorPort) == 0);
  r.dev.regs.poke(kMertErrorPort, (4u << 9) | kMertCodeUnmappedGgtt);
  CHECK(s.mert_interrupt());
  CHECK(r.wedge.count() == 0);   // not from interrupt context
  s.pump();
  CHECK(r.wedge.count() == 1 && r.wedge.last() == WedgeRecovery::RebindOrBusReset && s.counters().mert_wedges == 1);
  r.dev.regs.poke(kMertErrorPort, kMertCodeUnmappedGgtt);
  CHECK(s.mert_interrupt());
  s.pump();
  CHECK(r.wedge.count() == 1 && s.counters().mert_interrupts == 3);
  // The I2C bit with the interrupt not wired: the controller's handler says not ours.
  CHECK(s.i2c_interrupt() && s.counters().i2c_not_ours == 1);
  s.stop();
  CHECK(!s.mert() && !s.device_uid().has_value());
}

void test_survivability() {
  // Boot survivability on Battlemage (forced): remapper, telemetry and I2C run, the I2C interrupt does not, the flash only with FDO.
  for (const bool fdo : {false, true}) {
    Rig r(Xe2Platform::Battlemage);
    if (fdo) r.dev.regs.poke(kScratch, (1u << 4));
    CHECK(r.surv->boot_check(true).decision == SurvivabilityDecision::Enter && r.surv->state() == SurvivabilityState::Boot);
    set_endpoint(r.dev, 1, 0x50);
    r.dw->counts(0x190, 0x1D6, 0x3C, 0x82, 0);
    r.dev.regs.poke(kCfgCmd, 0x0400);
    r.dev.regs.poke(kBridge, 0x01);
    IntelXe2Services& s = r.make();
    CHECK(s.start() && s.remapper() && s.pmt() && s.i2c() && s.bus_state() == Xe2I2cBusState::Ready);
    CHECK(!s.i2c()->interrupt_usable() && (r.dev.regs.peek(kBridge) & 2) == 0);
    CHECK((r.dev.regs.peek(kCfgCmd) & kPciCommandIntxDisable) != 0);
    CHECK((s.nvm() != nullptr) == fdo);
    if (!fdo) CHECK(s.nvm_status() == NvmStatus::NotProbed);
  }
  // Boot survivability on Crescent Island: no MERT (no memory managers), the UID still read.
  {
    Rig r(Xe2Platform::CrescentIsland);
    CHECK(r.surv->boot_check(true).decision == SurvivabilityDecision::Enter);
    r.dev.regs.poke(0x10200C, 7);
    r.dev.regs.poke(0x102008, 9);
    IntelXe2Services& s = r.make();
    CHECK(s.start() && !s.mert() && s.device_uid().has_value() && *s.device_uid() == ((uint64_t{7} << 32) | 9));
  }
  // Runtime survivability: a CSC error recorded in interrupt context is carried out by the worker after the interrupt.
  {
    Rig r(Xe2Platform::Battlemage);
    CHECK(r.surv->boot_check(false).decision == SurvivabilityDecision::Normal);
    IntelXe2Services& s = r.make();
    CHECK(s.start());
    s.after_interrupt();
    s.pump();
    CHECK(s.counters().worker_runs == 0);   // nothing was pending
    r.surv->csc_firmware_error(1);
    s.after_interrupt();
    CHECK(r.surv->state() == SurvivabilityState::Normal);
    s.pump();
    CHECK(r.surv->state() == SurvivabilityState::Runtime && s.counters().survivability_entered == 1);
    CHECK(r.wedge.count() == 1 && r.wedge.last() == WedgeRecovery::VendorSpecific);
  }
  // A request recorded before start() (a CSC error during the probe) is carried out at the first pump.
  {
    Rig r(Xe2Platform::Battlemage);
    CHECK(r.surv->boot_check(false).decision == SurvivabilityDecision::Normal);
    r.surv->csc_firmware_error(2);
    IntelXe2Services& s = r.make();
    CHECK(s.start());
    s.pump();
    CHECK(r.surv->state() == SurvivabilityState::Runtime && r.wedge.count() == 1);
  }
}

void test_worker_thread() {
  Rig r(Xe2Platform::CrescentIsland);
  CHECK(r.surv->boot_check(false).decision == SurvivabilityDecision::Normal);
  set_endpoint(r.dev, 1, 0x50);
  r.dw->counts(0x190, 0x1D6, 0x3C, 0x82, 0);
  IntelXe2Services& s = r.make(true);
  CHECK(s.start());
  // Four threads raise MERT and I2C interrupts (LMTT faults and plain I2C sources) while the worker runs; one alert and one fatal MERT
  // error at the end each lead to exactly one wedge from the worker.
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&s, &r, t] {
      for (int i = 0; i < 200; ++i) {
        if (t % 2 == 0) {
          r.dev.regs.poke(kMertErrorPort, kMertCodeLmttFault);
          (void)s.mert_interrupt();
        } else {
          r.dev.regs.poke(kSmbusStat, 0x1);
          (void)s.i2c_interrupt();
        }
        s.after_interrupt();
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(r.wedge.count() == 0);
  r.dw->reply(5);
  r.dev.regs.poke(kSmbusStat, kAlert);
  CHECK(s.i2c_interrupt());
  for (int i = 0; i < 2000 && s.counters().amc_alerts == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  r.dev.regs.poke(kMertErrorPort, 9);   // an unnamed code: fatal
  CHECK(s.mert_interrupt());
  for (int i = 0; i < 2000 && s.counters().mert_wedges == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  CHECK(s.counters().amc_alerts == 1 && s.counters().amc_wedges == 1 && s.counters().mert_wedges == 1 && r.wedge.count() == 2);
  CHECK(s.last_alert().alert == AmcAlert::Catastrophic);
  CHECK(s.counters().mert_interrupts == 401 && s.counters().i2c_interrupts == 401);
  s.stop();
  CHECK(!s.started());
}

}  // namespace

int main() {
  test_missing_parts();
  test_integrated();
  test_battlemage();
  test_bus_failures();
  test_crescent_island();
  test_survivability();
  test_worker_thread();
  if (g_failed != 0) {
    printf("IntelXe2ServicesTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2ServicesTest: all checks passed\n");
  return 0;
}
