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

// The I2C controller and the AMC alert (Xe2Xe3.md 15.9): the endpoint record (every byte, wrong cookies, all-ones), the config-space
// power sequence at probe, suspend and resume, the interrupt reset and enable, the interrupt handler (alert, other sources, spurious,
// boot survivability), the register rules seen by the shared DesignWare master (disable around CON/TAR/SAR, the alert never masked, a
// controller that does not stop), and the AMC request and reply end to end through DesignWareI2c on a small controller model, with
// every reply check (truncation, empty, mismatch in each byte, AMC error, every reason, bit flips) and bus failures.
#include <stdio.h>
#include <atomic>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2I2c.hpp"

namespace hardware {
void delay_us(uint64_t) {}   // DesignWareI2c's own short polls: the controller model answers at once
}  // namespace hardware

using namespace hardware::intel_xe2;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kPrefix = 0x280164, kPostfix = 0x280168;
constexpr uint32_t kCfgCmd = 0x376004, kCfgPm = 0x376084, kBridge = 0x359200;
constexpr uint32_t kDw = 0x377400;
constexpr uint32_t kMaster = 0x190010;

struct FakeWedge final : IXe2WedgeSink {
  std::vector<WedgeRecovery> calls;
  void declare_wedged(WedgeRecovery recovery) override { calls.push_back(recovery); }
};

struct NullPcodeWedge final : IXe2WedgeSink {
  void declare_wedged(WedgeRecovery) override {}
};

void set_endpoint(FakeIntelXe2Device& dev, uint8_t cookie, uint8_t caps, uint16_t a0, uint16_t a1, uint16_t a2) {
  dev.regs.poke(kPrefix, cookie | (uint32_t{caps} << 8) | (uint32_t{a0} << 16));
  dev.regs.poke(kPostfix, a1 | (uint32_t{a2} << 16));
}

// A DesignWare controller as 15.9 and DesignWareI2c use it: the enable status follows the enable bit (or sticks with `stuck`), the
// transmit FIFO always has room, a read command queues the next reply byte, the receive level counts the queued bytes, the bus is idle
// at once. `abort_on` aborts the transaction of that number (1-based) with the abort status.
struct DwModel {
  FakeIntelXe2Device& dev;
  std::mutex m;
  std::vector<std::vector<uint8_t>> written;   // the bytes of each write-carrying transaction
  std::vector<uint32_t> targets;
  std::deque<uint8_t> replies;                 // the next bytes the device answers
  std::deque<uint8_t> rx;
  bool stuck = false;
  int transaction = 0;
  int abort_on = 0;
  std::vector<uint32_t> con_writes_enabled;    // the enable bit's state at each CON/TAR write (must be 0)

  explicit DwModel(FakeIntelXe2Device& d) : dev(d) {
    dev.regs.poke(kDw + 0xFC, 0x44570140);
    dev.regs.poke(kDw + 0xF4, (7u << 16) | (7u << 8));
    dev.regs.define(kDw + 0x9C).on_read([this](uint64_t) -> uint64_t { return stuck ? 1 : (dev.regs.peek(kDw + 0x6C) & 1); });
    dev.regs.define(kDw + 0x78).on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> g(m);
      return rx.size();
    });
    for (const uint32_t off : {0x00u, 0x04u, 0x08u}) {
      dev.regs.define(kDw + off).on_write([this, off](uint64_t v) {
        std::lock_guard<std::mutex> g(m);
        con_writes_enabled.push_back(stuck ? 1u : static_cast<uint32_t>(dev.regs.peek(kDw + 0x6C) & 1));
        if (off == 0x04) {
          targets.push_back(static_cast<uint32_t>(v));
          ++transaction;
          written.emplace_back();
          if (transaction == abort_on) dev.regs.poke(kDw + 0x34, 1u << 6);
        }
      });
    }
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
    dev.regs.define(kDw + 0x54).on_read([this](uint64_t v) {
      dev.regs.poke(kDw + 0x34, 0);   // reading the abort clear register clears the abort
      return v;
    });
  }
};

const uint8_t kGoodReply[13] = {0x0F, 11, 0x8F, 1, 12, 8, 0xC8, 0x7E, 0x80, 0x86, 0x01, 0x00, 0x02};

void test_endpoint() {
  const I2cEndpoint e = decode_i2c_endpoint(0x1234'01DE, 0xBEEF'0056);
  CHECK(e.cookie == 0xDE && e.capabilities == 1 && e.present() && e.interrupt_wired());
  CHECK(e.address[0] == 0x1234 && e.address[1] == 0x0056 && e.address[2] == 0xBEEF);
  CHECK(!decode_i2c_endpoint(0x0000'01DF, 0).present());
  CHECK(!decode_i2c_endpoint(0xFFFF'FFFF, 0xFFFF'FFFF).present());
  CHECK(!decode_i2c_endpoint(0x0000'00DE, 0).interrupt_wired());
  // Every bit flip of the cookie makes the record absent.
  for (uint32_t bit = 0; bit < 8; ++bit) CHECK(!decode_i2c_endpoint(0xDEu ^ (1u << bit), 0).present());
}

void test_probe_and_power() {
  // Integrated parts have no controller: nothing is read.
  {
    FakeIntelXe2Device dev;
    IntelXe2Mmio mmio(dev.regs, false);
    set_endpoint(dev, 0xDE, 1, 0, 0x50, 0);
    IntelXe2I2c i2c(mmio, Xe2Platform::LunarLake, nullptr);
    CHECK(!i2c.probe() && !i2c.present() && dev.regs.read_count(kPrefix) == 0);
    CHECK(i2c.handle_interrupt(1u << 12) == I2cIrqResult::NotOurs);
  }
  // Wrong cookie, and an all-ones device: absent, nothing written.
  for (const bool dead : {false, true}) {
    FakeIntelXe2Device dev;
    IntelXe2Mmio mmio(dev.regs, false);
    set_endpoint(dev, 0xAD, 1, 0, 0x50, 0);
    dev.regs.set_dead(dead);
    IntelXe2I2c i2c(mmio, Xe2Platform::Battlemage, nullptr);
    CHECK(!i2c.probe() && dev.regs.write_count() == 0);
    i2c.suspend();
    i2c.resume(true);
    i2c.irq_reset();
    i2c.irq_postinstall();
    CHECK(dev.regs.write_count() == 0);
  }
  // Present: memory and bus master, then D0.
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  set_endpoint(dev, 0xDE, 1, 0x10, 0x50, 0x20);
  dev.regs.poke(kCfgCmd, 0x0400);   // INTx disabled by the firmware
  dev.regs.poke(kCfgPm, 0x0103);    // D3hot, other bits kept
  IntelXe2I2c i2c(mmio, Xe2Platform::Battlemage, nullptr);
  CHECK(i2c.probe() && i2c.present() && i2c.endpoint().address[kI2cClientAmc] == 0x50 && i2c.interrupt_usable());
  CHECK(dev.regs.wrote_exactly({{kCfgCmd, 0x0406}, {kCfgPm, 0x0100}}));
  // Suspend: D3hot; resume from D3hot: D0 only; from D3cold: memory, bus master and D0.
  dev.regs.clear_log();
  i2c.suspend();
  CHECK(dev.regs.wrote_exactly({{kCfgPm, 0x0103}}));
  dev.regs.clear_log();
  i2c.resume(false);
  CHECK(dev.regs.wrote_exactly({{kCfgPm, 0x0100}}));
  dev.regs.poke(kCfgCmd, 0);
  dev.regs.clear_log();
  i2c.resume(true);
  CHECK(dev.regs.wrote_exactly({{kCfgCmd, 0x0006}, {kCfgPm, 0x0100}}));
  // Interrupt reset: INTx off, the bridge's enable off; after install: bridge on, INTx on.
  dev.regs.poke(kBridge, 0x13);
  dev.regs.clear_log();
  i2c.irq_reset();
  CHECK(dev.regs.wrote_exactly({{kCfgCmd, 0x0406}, {kBridge, 0x11}}));
  dev.regs.clear_log();
  i2c.irq_postinstall();
  CHECK(dev.regs.wrote_exactly({{kBridge, 0x13}, {kCfgCmd, 0x0006}}));
  // Crescent Island has the controller too.
  FakeIntelXe2Device cdev;
  IntelXe2Mmio cmmio(cdev.regs, false);
  set_endpoint(cdev, 0xDE, 0, 0, 0x50, 0);
  IntelXe2I2c ci2c(cmmio, Xe2Platform::CrescentIsland, nullptr);
  CHECK(ci2c.probe() && !ci2c.interrupt_usable());   // no interrupt wired
  cdev.regs.clear_log();
  ci2c.irq_postinstall();
  CHECK(cdev.regs.write_count() == 0 && ci2c.handle_interrupt(1u << 12) == I2cIrqResult::NotOurs);
}

void test_interrupt() {
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  set_endpoint(dev, 0xDE, 1, 0, 0x50, 0);
  IntelXe2I2c i2c(mmio, Xe2Platform::Battlemage, nullptr);
  CHECK(i2c.probe());
  dev.regs.poke(kCfgCmd, 0x0406);
  dev.regs.clear_log();
  // Bit 12 clear: not ours, nothing read.
  CHECK(i2c.handle_interrupt(0x8000'0001u) == I2cIrqResult::NotOurs && dev.regs.accesses().empty());
  // Status 0: spurious.
  CHECK(i2c.handle_interrupt(1u << 12) == I2cIrqResult::Spurious);
  CHECK(dev.regs.wrote_exactly({{kCfgCmd, 0x0006}}));
  dev.regs.clear_log();
  // Another source: cleared by writing the status back, INTx re-enabled.
  dev.regs.poke(kDw + 0xC8, 0x3);
  CHECK(i2c.handle_interrupt(1u << 12) == I2cIrqResult::Cleared);
  CHECK(dev.regs.wrote_exactly({{kDw + 0xD4, 0x3}, {kCfgCmd, 0x0006}}) && !i2c.alert_pending());
  // The alert: cleared, handed to the AMC work, INTx left disabled until then.
  dev.regs.poke(kDw + 0xC8, (1u << 10) | 1);
  dev.regs.poke(kCfgCmd, 0x0406);
  dev.regs.clear_log();
  CHECK(i2c.handle_interrupt((1u << 12) | (1u << 31)) == I2cIrqResult::AlertPending && i2c.alert_pending());
  CHECK(dev.regs.wrote_exactly({{kDw + 0xD4, (1u << 10) | 1}}));
  // An alert without an AMC address: an ordinary source.
  FakeIntelXe2Device dev2;
  IntelXe2Mmio mmio2(dev2.regs, false);
  set_endpoint(dev2, 0xDE, 1, 0x30, 0, 0x31);
  IntelXe2I2c no_amc(mmio2, Xe2Platform::Battlemage, nullptr);
  CHECK(no_amc.probe());
  dev2.regs.poke(kDw + 0xC8, 1u << 10);
  CHECK(no_amc.handle_interrupt(1u << 12) == I2cIrqResult::Cleared && !no_amc.alert_pending());

  // Boot survivability: no interrupt (15.6).
  FakeIntelXe2Device sdev;
  FakeDriverTime time;
  IntelXe2Mmio smmio(sdev.regs, false);
  IntelXe2Pcode pcode(smmio, time);
  NullPcodeWedge null_wedge;
  sdev.set_pcode_handler([](const FakeIntelXe2Device::PcodeRequest&) {
    FakeIntelXe2Device::PcodeAnswer a;
    a.data0 = 1;
    return a;
  });
  sdev.regs.poke(0x138320, (2u << 29) | (7u << 1));
  IntelXe2Survivability surv(smmio, pcode, null_wedge, Xe2Platform::Battlemage, false);
  CHECK(surv.boot_check(false).decision == SurvivabilityDecision::Enter);
  set_endpoint(sdev, 0xDE, 1, 0, 0x50, 0);
  IntelXe2I2c si2c(smmio, Xe2Platform::Battlemage, &surv);
  CHECK(si2c.probe() && !si2c.interrupt_usable());
  sdev.regs.poke(kDw + 0xC8, 1u << 10);
  sdev.regs.clear_log();
  si2c.irq_postinstall();
  CHECK(si2c.handle_interrupt(1u << 12) == I2cIrqResult::NotOurs && sdev.regs.write_count() == 0);
}

void test_register_rules() {
  FakeIntelXe2Device dev;
  FakeDriverTime time;
  IntelXe2Mmio mmio(dev.regs, false);
  DwModel dw(dev);
  IntelXe2I2cRegisters regs(mmio, time);
  dev.regs.poke(kDw + 0x6C, 1 | (1u << 1));   // enabled, with another enable-register bit
  dev.regs.clear_log();
  regs.write32(0x04, 0x50);
  // Disable (keeping the other bit), the poll, the write, enable again.
  CHECK(dev.regs.wrote_exactly({{kDw + 0x6C, 0x2}, {kDw + 0x04, 0x50}, {kDw + 0x6C, 0x3}}));
  CHECK(dw.con_writes_enabled.size() == 1 && dw.con_writes_enabled[0] == 0);
  for (const uint32_t off : {0x00u, 0x08u}) {
    dev.regs.clear_log();
    regs.write32(off, 0x63);
    CHECK(dev.regs.wrote_exactly({{kDw + 0x6C, 0x2}, {kDw + off, 0x63}, {kDw + 0x6C, 0x3}}));
  }
  // The alert can never be masked.
  dev.regs.clear_log();
  regs.write32(0xCC, 0);
  regs.write32(0xCC, 0x5);
  CHECK(dev.regs.wrote_exactly({{kDw + 0xCC, 1u << 10}, {kDw + 0xCC, 0x5 | (1u << 10)}}));
  // Other registers pass through; reads are at the block.
  dev.regs.clear_log();
  regs.write32(0x6C, 0);
  regs.write32(0x30, 0x44);
  CHECK(dev.regs.wrote_exactly({{kDw + 0x6C, 0}, {kDw + 0x30, 0x44}}));
  CHECK(regs.read32(0xFC) == 0x44570140);
  // A controller that does not stop: 100 polls of 25 us, counted, and the write goes ahead.
  dw.stuck = true;
  dev.regs.clear_log();
  const uint64_t t0 = time.now_us();
  regs.write32(0x04, 0x51);
  CHECK(regs.disable_timeouts() == 1 && time.now_us() - t0 == 100 * 25);
  CHECK(dev.regs.read_count(kDw + 0x9C) == 100 && dev.regs.writes_to(kDw + 0x04) == std::vector<uint64_t>{0x51});
}

void test_amc_request_and_parse() {
  uint8_t req[kAmcRequestBytes];
  amc_build_request(req);
  const uint8_t want[15] = {0x0F, 13, 0x8F, 1, 12, 8, 0xC8, 0x7E, 0x80, 0x86, 0x01, 0, 0, 0, 0};
  for (uint32_t i = 0; i < 15; ++i) CHECK(req[i] == want[i]);

  AmcResult r = amc_parse_response(ConstByteView(kGoodReply, 13));
  CHECK(r.status == AmcStatus::Ok && r.alert == AmcAlert::ThermalTrip && r.raw_reason == 2);
  // Truncation at every length.
  for (uint32_t n = 0; n < 13; ++n) CHECK(amc_parse_response(ConstByteView(kGoodReply, n)).status == AmcStatus::Truncated);
  // Longer is fine (the first 13 bytes count).
  uint8_t longer[16] = {};
  for (uint32_t i = 0; i < 13; ++i) longer[i] = kGoodReply[i];
  CHECK(amc_parse_response(ConstByteView(longer, 16)).status == AmcStatus::Ok);
  // Every bit flip of every byte.
  for (uint32_t byte = 0; byte < 13; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      uint8_t b[13];
      for (uint32_t i = 0; i < 13; ++i) b[i] = kGoodReply[i];
      b[byte] ^= static_cast<uint8_t>(1u << bit);
      const AmcResult f = amc_parse_response(ConstByteView(b, 13));
      if (byte >= 7 && byte <= 10) CHECK(f.status == AmcStatus::Mismatch);
      else if (byte == 11) CHECK(f.status == AmcStatus::AmcError && f.error == (1u << bit));
      else if (byte == 1 && b[1] == 0) CHECK(f.status == AmcStatus::EmptyResponse);
      else if (byte == 12) CHECK(f.status == AmcStatus::Ok && f.raw_reason == b[12]);
      else CHECK(f.status == AmcStatus::Ok && f.alert == AmcAlert::ThermalTrip);   // the header's other bytes are not checked
    }
  }
  uint8_t empty[13];
  for (uint32_t i = 0; i < 13; ++i) empty[i] = kGoodReply[i];
  empty[1] = 0;
  CHECK(amc_parse_response(ConstByteView(empty, 13)).status == AmcStatus::EmptyResponse);
  // Every reason value.
  for (uint32_t v = 0; v < 256; ++v) {
    uint8_t b[13];
    for (uint32_t i = 0; i < 13; ++i) b[i] = kGoodReply[i];
    b[12] = static_cast<uint8_t>(v);
    const AmcResult f = amc_parse_response(ConstByteView(b, 13));
    CHECK(f.status == AmcStatus::Ok && f.alert == ((v >= 1 && v <= 5) ? static_cast<AmcAlert>(v) : AmcAlert::Unknown));
  }
  CHECK(amc_alert_name(AmcAlert::Catastrophic)[0] == 'c' && amc_status_name(AmcStatus::Mismatch)[0] == 'r');
}

struct AmcRig {
  FakeIntelXe2Device dev;
  FakeDriverTime time;
  IntelXe2Mmio mmio{dev.regs, false};
  DwModel dw{dev};
  IntelXe2I2cRegisters regs{mmio, time};
  hardware::DesignWareI2c bus{regs};
  IntelXe2I2c i2c{mmio, Xe2Platform::Battlemage, nullptr};
  FakeWedge wedge;
  explicit AmcRig(uint16_t amc = 0x50) {
    set_endpoint(dev, 0xDE, 1, 0, amc, 0);
    hardware::DesignWareI2c::Config c;
    c.bus_hz = 400000;
    CHECK(bus.initialize(c));
    CHECK(i2c.probe());
  }
  void raise_alert() {
    dev.regs.poke(kDw + 0xC8, 1u << 10);
    dev.regs.poke(kCfgCmd, 0x0406);
    CHECK(i2c.handle_interrupt(1u << 12) == I2cIrqResult::AlertPending);
  }
};

void test_amc_end_to_end() {
  // Each reason wedges the device with rebind or bus reset, and INTx comes back on.
  for (uint8_t reason = 0; reason <= 6; ++reason) {
    AmcRig r;
    r.raise_alert();
    r.dw.replies.assign(kGoodReply, kGoodReply + 13);
    r.dw.replies[12] = reason;
    const uint64_t t0 = r.time.now_us();
    const AmcResult res = r.i2c.process_alert(r.bus, r.time, r.wedge);
    CHECK(res.status == AmcStatus::Ok);
    const bool wedges = reason >= 1 && reason <= 5;
    CHECK(res.wedged == wedges && r.wedge.calls.size() == (wedges ? 1u : 0u));
    if (wedges) CHECK(r.wedge.calls[0] == WedgeRecovery::RebindOrBusReset);
    CHECK(r.time.now_us() - t0 >= 20'000);
    CHECK((r.dev.regs.peek(kCfgCmd) & 0x400) == 0 && !r.i2c.alert_pending());
    // Two transactions to the AMC: the 15-byte request, then the 13-byte read.
    CHECK(r.dw.targets.size() == 2 && r.dw.targets[0] == 0x50 && r.dw.targets[1] == 0x50);
    uint8_t req[kAmcRequestBytes];
    amc_build_request(req);
    CHECK(r.dw.written.size() == 2 && r.dw.written[0] == std::vector<uint8_t>(req, req + 15) && r.dw.written[1].empty());
    // The controller was disabled at every CON/TAR write.
    for (const uint32_t e : r.dw.con_writes_enabled) CHECK(e == 0);
    // Nothing pending afterwards: a second call does nothing.
    CHECK(r.i2c.process_alert(r.bus, r.time, r.wedge).status == AmcStatus::Ok && r.dw.targets.size() == 2);
  }
  // The request is not taken (abort on the first transaction), then the read fails (abort on the second).
  for (const int abort_on : {1, 2}) {
    AmcRig r;
    r.raise_alert();
    r.dw.replies.assign(kGoodReply, kGoodReply + 13);
    r.dw.abort_on = abort_on;
    const AmcResult res = r.i2c.process_alert(r.bus, r.time, r.wedge);
    CHECK(res.status == (abort_on == 1 ? AmcStatus::SendFailed : AmcStatus::ReceiveFailed));
    CHECK(r.wedge.calls.empty() && (r.dev.regs.peek(kCfgCmd) & 0x400) == 0);
  }
  // A reply that does not match, an AMC error.
  {
    AmcRig r;
    r.raise_alert();
    r.dw.replies.assign(kGoodReply, kGoodReply + 13);
    r.dw.replies[9] = 0x87;
    CHECK(r.i2c.process_alert(r.bus, r.time, r.wedge).status == AmcStatus::Mismatch && r.wedge.calls.empty());
    r.raise_alert();
    r.dw.replies.assign(kGoodReply, kGoodReply + 13);
    r.dw.replies[11] = 0x40;
    const AmcResult e = r.i2c.process_alert(r.bus, r.time, r.wedge);
    CHECK(e.status == AmcStatus::AmcError && e.error == 0x40 && r.wedge.calls.empty());
  }
  // An AMC address the 7-bit master cannot reach: the send fails, INTx is re-enabled.
  {
    AmcRig r(0x2050);
    r.raise_alert();
    CHECK(r.i2c.process_alert(r.bus, r.time, r.wedge).status == AmcStatus::SendFailed && (r.dev.regs.peek(kCfgCmd) & 0x400) == 0);
  }
}

void test_threads() {
  // Interrupts on one thread, the alert work on another: every alert is either processed or still pending at the end.
  AmcRig r;
  std::atomic<bool> stop{false};
  std::atomic<int> raised{0};
  std::thread irq([&] {
    for (int i = 0; i < 300; ++i) {
      r.dev.regs.poke(kDw + 0xC8, 1u << 10);
      if (r.i2c.handle_interrupt(1u << 12) == I2cIrqResult::AlertPending) raised.fetch_add(1);
    }
    stop = true;
  });
  int processed = 0;
  while (!stop.load() || r.i2c.alert_pending()) {
    {
      std::lock_guard<std::mutex> g(r.dw.m);
      r.dw.replies.assign(kGoodReply, kGoodReply + 13);
      r.dw.replies[12] = 0;
    }
    if (r.i2c.alert_pending()) {
      CHECK(r.i2c.process_alert(r.bus, r.time, r.wedge).status == AmcStatus::Ok);
      ++processed;
    }
  }
  irq.join();
  CHECK(raised == 300 && processed >= 1 && processed <= 300 && r.wedge.calls.empty() && !r.i2c.alert_pending());
}

}  // namespace

int main() {
  test_endpoint();
  test_probe_and_power();
  test_interrupt();
  test_register_rules();
  test_amc_request_and_parse();
  test_amc_end_to_end();
  test_threads();
  if (g_failed != 0) {
    printf("IntelXe2I2cTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2I2cTest: all passed\n");
  return 0;
}
