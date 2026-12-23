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

// Vc4V3dPower: the PM block's GRAFX and V3D sequences and the ASB bridges in the exact order of docs/Hardware/Broadcom/VideoCoreIV.md section 15
// (every inrush step, the password on every write, each timeout and how it is undone), the firmware's domain 11 and clock 5 (the probe, refusals,
// wrong answers), and the IResourceControl the unit offers: which path it takes, the enable counts, the names it knows, the answers for what V3D
// does not have, and several threads switching it at once.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeVc4V3dPower.hpp"

using namespace hardware;
using namespace hardware::vc4_v3d;
using namespace drivertest;
using namespace vc4v3dtest;
using driver::ResourceStatus;
using Status = Vc4V3dPmBlock::Status;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void dump(const std::vector<std::string>& log) {
  for (const std::string& line : log) printf("    %s\n", line.c_str());
}
bool log_is(const std::vector<std::string>& log, const std::vector<std::string>& wanted) {
  if (log == wanted) return true;
  printf("  log was:\n");
  dump(log);
  return false;
}

struct Rig {
  std::vector<std::string> log;
  PmModel model{&log};
  FirmwareModel firmware{&log};
  FakeDriverTime time;
  VcMailbox mailbox{firmware, firmware};
  Vc4V3dFirmware fw{mailbox};
  Vc4V3dPmBlock pm{model.pm, model.asb, time};
  driver::PlatformDevice device;
};

// The clock the PM sequences switch: the firmware's, as Vc4V3dPower lends it.
class TestClock final : public IV3dClock {
 public:
  explicit TestClock(Vc4V3dFirmware& fw) : fw_(fw) {}
  ResourceStatus enable() override { return fw_.set_clock(true) ? ResourceStatus::Ok : ResourceStatus::Failed; }
  ResourceStatus disable() override { return fw_.set_clock(false) ? ResourceStatus::Ok : ResourceStatus::Failed; }

 private:
  Vc4V3dFirmware& fw_;
};

const std::vector<std::string> kGrafxOn = {"grafx 000001", "grafx 002003", "grafx 004003", "grafx 006003", "grafx 006007", "grafx 00600f", "grafx 00603f"};
const std::vector<std::string> kV3dOn = {"fw clock 5 1", "fw clock 5 0", "grafx 00607f", "fw clock 5 1", "master go", "slave go"};
const std::vector<std::string> kV3dOff = {"slave stop", "master stop", "fw clock 5 0", "grafx 00603f"};
const std::vector<std::string> kGrafxOff = {"grafx 00601f", "grafx 00601b", "grafx 00601a"};

std::vector<std::string> join(std::initializer_list<std::vector<std::string>> parts) {
  std::vector<std::string> all;
  for (const auto& part : parts) all.insert(all.end(), part.begin(), part.end());
  return all;
}

void pm_sequences() {
  Rig r;
  TestClock clock(r.fw);
  CHECK(r.pm.bridge_present());
  CHECK(!r.pm.grafx_powered() && r.pm.reset_asserted());
  CHECK(r.pm.grafx_on() == Status::Ok);
  CHECK(log_is(r.log, kGrafxOn));
  // All four inrush steps, each with its 3 us poll (which succeeds at once here).
  CHECK(r.pm.grafx_powered());
  r.log.clear();
  CHECK(r.pm.v3d_on(clock) == Status::Ok);
  CHECK(log_is(r.log, kV3dOn));
  CHECK(!r.pm.reset_asserted() && r.firmware.clock_on == 1);
  r.log.clear();
  CHECK(r.pm.v3d_off(clock) == Status::Ok);
  CHECK(log_is(r.log, kV3dOff));
  CHECK(r.pm.reset_asserted() && r.firmware.clock_on == 0);
  r.log.clear();
  r.pm.grafx_off();
  CHECK(log_is(r.log, kGrafxOff));
  CHECK(!r.pm.grafx_powered());
  r.log.clear();
  r.pm.grafx_off();   // a second time: nothing
  CHECK(r.log.empty());
  CHECK(r.model.bad_password_writes == 0);
  CHECK(r.model.pm.violations().empty() && r.model.asb.violations().empty());
  CHECK(Vc4V3dPmBlock::status_name(Status::BridgeTimeout)[0] != '?');
}

void pm_left_on_by_firmware() {
  Rig r;
  r.model.pm.poke(reg::kPmGrafx, reg::kPmGrafx_Powup.mask() | reg::kPmGrafx_Powok.mask() | reg::kPmGrafx_Ispow.mask() | reg::kPmGrafx_Isfunc.mask());
  CHECK(r.pm.grafx_on() == Status::Ok);
  CHECK(r.log.empty());
  r.pm.grafx_off();   // not ours to switch off
  CHECK(r.log.empty() && r.pm.grafx_powered());
}

void pm_power_timeouts() {
  {
    Rig r;
    r.model.power_good_works = false;
    CHECK(r.pm.grafx_on() == Status::PowerTimeout);
    // Every step ran, then POWUP and INRUSH were cleared.
    CHECK(log_is(r.log, {"grafx 000001", "grafx 002001", "grafx 004001", "grafx 006001", "grafx 000000"}));
    CHECK(r.time.total_delay_us() >= 4 * Vc4V3dPmBlock::kPowerGoodTimeoutUs);
    CHECK(!r.pm.grafx_powered());
    r.log.clear();
    r.pm.grafx_off();
    CHECK(r.log.empty());
  }
  {
    // Power only becomes good at the last (20 mA) step: success is judged after it.
    Rig r;
    r.model.power_good_from_step = 3;
    CHECK(r.pm.grafx_on() == Status::Ok);
    CHECK(r.pm.grafx_powered());
  }
  {
    // Good at the first step, not at the later ones (a supply that sags): the last poll decides, and fails.
    Rig r;
    r.model.pm.define(reg::kPmGrafx).on_write([&r](uint64_t v) {
      uint32_t value = static_cast<uint32_t>(v) & 0x00ffffff;
      value &= ~reg::kPmGrafx_Powok.mask();
      if ((value & reg::kPmGrafx_Powup.mask()) && reg::kPmGrafx_Inrush.take(value) == 0) value |= reg::kPmGrafx_Powok.mask();
      r.model.pm.poke(reg::kPmGrafx, value);
    });
    CHECK(r.pm.grafx_on() == Status::PowerTimeout);
  }
  {
    Rig r;
    r.model.repair_works = false;
    CHECK(r.pm.grafx_on() == Status::RepairTimeout);
    // ISPOW cleared, then POWUP and INRUSH.
    const std::vector<std::string> wanted = {"grafx 000001", "grafx 002003", "grafx 004003", "grafx 006003", "grafx 006007", "grafx 00600f", "grafx 00600b", "grafx 00000a"};
    CHECK(log_is(r.log, wanted));
    CHECK(!r.pm.grafx_powered());
  }
}

void pm_bridge_timeouts() {
  {
    // The master does not let go: stopped again, clock off, V3DRSTN cleared.
    Rig r;
    TestClock clock(r.fw);
    r.model.master_acks = false;
    r.model.asb.poke(reg::kAsbV3dMasterCtrl, reg::kAsbAcknowledge);   // (stopped at reset)
    CHECK(r.pm.grafx_on() == Status::Ok);
    r.log.clear();
    CHECK(r.pm.v3d_on(clock) == Status::BridgeTimeout);
    CHECK(log_is(r.log, {"fw clock 5 1", "fw clock 5 0", "grafx 00607f", "fw clock 5 1", "master go", "master stop", "fw clock 5 0", "grafx 00603f"}));
    CHECK(r.pm.reset_asserted() && r.firmware.clock_on == 0);
  }
  {
    Rig r;
    TestClock clock(r.fw);
    r.model.slave_acks = false;
    r.model.asb.poke(reg::kAsbV3dSlaveCtrl, reg::kAsbAcknowledge);
    CHECK(r.pm.grafx_on() == Status::Ok);
    r.log.clear();
    CHECK(r.pm.v3d_on(clock) == Status::BridgeTimeout);
    CHECK(log_is(r.log, {"fw clock 5 1", "fw clock 5 0", "grafx 00607f", "fw clock 5 1", "master go", "slave go", "slave stop", "master stop", "fw clock 5 0",
                         "grafx 00603f"}));
  }
  {
    // Going down with a bridge that never acknowledges: the rest of the sequence still runs, and the timeout is reported.
    Rig r;
    TestClock clock(r.fw);
    CHECK(r.pm.grafx_on() == Status::Ok && r.pm.v3d_on(clock) == Status::Ok);
    r.model.slave_acks = false;
    r.log.clear();
    const uint64_t before = r.time.total_delay_us();
    CHECK(r.pm.v3d_off(clock) == Status::BridgeTimeout);
    CHECK(log_is(r.log, kV3dOff));
    CHECK(r.time.total_delay_us() - before >= Vc4V3dPmBlock::kBridgeTimeoutUs);
    CHECK(r.pm.reset_asserted());
  }
  {
    // The clock refuses during the reset pulse.
    Rig r;
    TestClock clock(r.fw);
    r.firmware.fail_clock_after = 1;
    CHECK(r.pm.v3d_on(clock) == Status::ClockFailed);
    CHECK(r.pm.reset_asserted());
  }
  {
    // A wrong bridge id.
    Rig r;
    r.model.asb.define(reg::kAsbBridgeId).reset_value(0).read_only();
    CHECK(!r.pm.bridge_present());
  }
}

void pm_reset() {
  Rig r;
  TestClock clock(r.fw);
  CHECK(r.pm.grafx_on() == Status::Ok && r.pm.v3d_on(clock) == Status::Ok);
  r.log.clear();
  CHECK(r.pm.reset(clock) == Status::Ok);
  CHECK(log_is(r.log, join({kV3dOff, kV3dOn})));
  CHECK(!r.pm.reset_asserted());
}

void firmware_calls() {
  Rig r;
  CHECK(r.fw.domains_available());
  CHECK(r.fw.domains_available() && r.firmware.probes == 1);   // asked once
  CHECK(r.fw.set_domain(true) && r.firmware.domain_state[11] == 1);
  CHECK(r.fw.set_domain(false) && r.firmware.domain_state[11] == 0);
  CHECK(log_is(r.log, {"fw get-domain 23", "fw domain 11 1", "fw domain 11 0"}));
  uint32_t hz = 0;
  CHECK(r.fw.clock_rate(&hz) && hz == 250000000);
  CHECK(r.fw.max_clock_rate(&hz) && hz == 300000000);
  CHECK(r.fw.min_clock_rate(&hz) && hz == 250000000);
  CHECK(r.fw.set_clock_rate(300000000, &hz) && hz == 300000000);
  r.firmware.refuse_domain = true;
  CHECK(!r.fw.set_domain(true));
  r.firmware.refuse_domain = false;
  r.firmware.wrong_clock_id = true;
  CHECK(!r.fw.clock_rate(&hz) && !r.fw.set_clock(true) && !r.fw.set_clock_rate(1, nullptr));
  r.firmware.wrong_clock_id = false;
  r.firmware.clock_missing = true;
  CHECK(!r.fw.set_clock(true) && !r.fw.set_clock(false));
  r.firmware.clock_missing = false;
  r.firmware.refuse_all = true;
  CHECK(!r.fw.set_clock(true) && !r.fw.clock_rate(&hz) && !r.fw.set_domain(true));
  {
    // An old firmware: the probe comes back unchanged.
    Rig old;
    old.firmware.domain_interface = false;
    old.firmware.domain_state[23] = Vc4V3dFirmware::kProbeState;   // (unused: the answer is the request)
    CHECK(!old.fw.domains_available() && !old.fw.set_domain(true));
    CHECK(old.firmware.probes == 1);
  }
  {
    Rig dead;
    dead.firmware.refuse_all = true;
    CHECK(!dead.fw.domains_available());
  }
}

void resource_firmware_path() {
  Rig r;
  Vc4V3dPower power({&r.pm, &r.fw});
  CHECK(power.power_on(r.device, "") == ResourceStatus::Ok);
  CHECK(power.domain_path() == Vc4V3dPower::DomainPath::Firmware && r.firmware.domain_state[11] == 1);
  CHECK(power.power_on(r.device, "") == ResourceStatus::Ok && power.power_count() == 2);
  r.log.clear();
  CHECK(power.power_off(r.device, "") == ResourceStatus::Ok && r.log.empty() && r.firmware.domain_state[11] == 1);
  CHECK(power.power_off(r.device, "") == ResourceStatus::Ok && r.firmware.domain_state[11] == 0);
  CHECK(power.power_off(r.device, "") == ResourceStatus::Failed);
  CHECK(power.domain_path() == Vc4V3dPower::DomainPath::None);
  CHECK(r.model.pm.write_count() == 0);   // the PM block was never touched
  // Names the node does not have.
  CHECK(power.power_on(r.device, "v3d") == ResourceStatus::NotFound);
  CHECK(power.clock_enable(r.device, "core") == ResourceStatus::NotFound);
  CHECK(power.reset_assert(r.device, "x") == ResourceStatus::NotFound);
  // Refused.
  r.firmware.refuse_domain = true;
  CHECK(power.power_on(r.device, "") == ResourceStatus::Failed && power.power_count() == 0);
}

void resource_pm_path() {
  Rig r;
  r.firmware.domain_interface = false;
  Vc4V3dPower power({&r.pm, &r.fw});
  CHECK(power.power_on(r.device, "") == ResourceStatus::Ok);
  CHECK(power.domain_path() == Vc4V3dPower::DomainPath::PmBlock);
  CHECK(log_is(r.log, join({{"fw get-domain 23"}, kGrafxOn, kV3dOn})));
  r.log.clear();
  // The reset line: off then on of the sub-domain.
  CHECK(power.reset_assert(r.device, "") == ResourceStatus::Ok && r.pm.reset_asserted());
  CHECK(power.reset_release(r.device, "") == ResourceStatus::Ok && !r.pm.reset_asserted());
  CHECK(log_is(r.log, join({kV3dOff, kV3dOn})));
  r.log.clear();
  CHECK(power.power_off(r.device, "") == ResourceStatus::Ok);
  CHECK(log_is(r.log, join({kV3dOff, kGrafxOff})));
  CHECK(r.model.bad_password_writes == 0);
  {
    // GRAFX does not come up: nothing left on, the count stays 0.
    Rig t;
    t.firmware.domain_interface = false;
    t.model.power_good_works = false;
    Vc4V3dPower p({&t.pm, &t.fw});
    CHECK(p.power_on(t.device, "") == ResourceStatus::Timeout && p.power_count() == 0 && !t.pm.grafx_powered());
  }
  {
    // A bridge that never lets go: the V3D sub-domain is undone and GRAFX switched off again.
    Rig t;
    t.firmware.domain_interface = false;
    t.model.master_acks = false;
    t.model.asb.poke(reg::kAsbV3dMasterCtrl, reg::kAsbAcknowledge);
    Vc4V3dPower p({&t.pm, &t.fw});
    CHECK(p.power_on(t.device, "") == ResourceStatus::Timeout && p.power_count() == 0 && !t.pm.grafx_powered() && t.firmware.clock_on == 0);
  }
  {
    // The clock fails during the reset pulse.
    Rig t;
    t.firmware.domain_interface = false;
    t.firmware.fail_clock_after = 0;
    Vc4V3dPower p({&t.pm, &t.fw});
    CHECK(p.power_on(t.device, "") == ResourceStatus::Failed && !t.pm.grafx_powered());
  }
}

void resource_missing_parts() {
  Rig r;
  {
    // PM block but no firmware (no clock): the sequence cannot pulse the clock.
    Vc4V3dPower p({&r.pm, nullptr});
    CHECK(p.power_on(r.device, "") == ResourceStatus::Unsupported);
    CHECK(p.clock_enable(r.device, "") == ResourceStatus::Unsupported);
    CHECK(p.clock_rate(r.device, "") == 0);
    CHECK(p.reset_assert(r.device, "") == ResourceStatus::Unsupported);
    CHECK(r.model.pm.write_count() == 0);
  }
  {
    // Firmware without the domain interface and no PM block.
    r.firmware.domain_interface = false;
    Vc4V3dFirmware fw(r.mailbox);
    Vc4V3dPower p({nullptr, &fw});
    CHECK(p.power_on(r.device, "") == ResourceStatus::Unsupported);
    CHECK(p.reset_assert(r.device, "") == ResourceStatus::NotFound && p.reset_release(r.device, "") == ResourceStatus::NotFound);
  }
  {
    Vc4V3dPower p({nullptr, nullptr});
    CHECK(p.power_on(r.device, "") == ResourceStatus::Unsupported && p.power_off(r.device, "") == ResourceStatus::Failed);
    CHECK(p.clock_disable(r.device, "") == ResourceStatus::Unsupported && p.clock_set_rate(r.device, "", 1) == ResourceStatus::Unsupported);
  }
  // What V3D does not have.
  Vc4V3dPower p({&r.pm, &r.fw});
  CHECK(p.supply_enable(r.device, "vdd") == ResourceStatus::NotFound && p.supply_disable(r.device, "") == ResourceStatus::NotFound);
  CHECK(p.supply_set_voltage(r.device, "", 1, 2) == ResourceStatus::NotFound);
  CHECK(p.set_bandwidth(r.device, "", 1, 1) == ResourceStatus::NotFound);
  CHECK(p.set_operating_point(r.device, 250000000, 0) == ResourceStatus::Unsupported);
}

void resource_clock() {
  Rig r;
  Vc4V3dPower power({&r.pm, &r.fw});
  CHECK(power.clock_enable(r.device, "") == ResourceStatus::Ok && r.firmware.clock_on == 1);
  r.log.clear();
  CHECK(power.clock_enable(r.device, "") == ResourceStatus::Ok && r.log.empty() && power.clock_count() == 2);
  CHECK(power.clock_disable(r.device, "") == ResourceStatus::Ok && r.firmware.clock_on == 1);
  CHECK(power.clock_disable(r.device, "") == ResourceStatus::Ok && r.firmware.clock_on == 0);
  CHECK(power.clock_disable(r.device, "") == ResourceStatus::Failed);
  CHECK(power.clock_rate(r.device, "") == 250000000);
  CHECK(power.clock_set_rate(r.device, "", 300000000) == ResourceStatus::Ok && power.clock_rate(r.device, "") == 300000000);
  CHECK(power.clock_set_rate(r.device, "", 0) == ResourceStatus::Unsupported);
  CHECK(power.clock_set_rate(r.device, "", uint64_t{1} << 32) == ResourceStatus::Unsupported);
  r.firmware.clock_missing = true;
  CHECK(power.clock_enable(r.device, "") == ResourceStatus::Failed && power.clock_count() == 0);
  r.firmware.clock_missing = false;
  r.firmware.wrong_clock_id = true;
  CHECK(power.clock_rate(r.device, "") == 0 && power.clock_set_rate(r.device, "", 1000) == ResourceStatus::Failed);
}

void threads() {
  Rig r;
  Vc4V3dPower power({&r.pm, &r.fw});
  std::vector<std::thread> workers;
  std::vector<int> failures(4, 0);
  for (int t = 0; t < 4; ++t) {
    workers.emplace_back([&, t] {
      for (int i = 0; i < 300; ++i) {
        failures[t] += power.power_on(r.device, "") != ResourceStatus::Ok;
        failures[t] += power.clock_enable(r.device, "") != ResourceStatus::Ok;
        failures[t] += power.clock_disable(r.device, "") != ResourceStatus::Ok;
        failures[t] += power.power_off(r.device, "") != ResourceStatus::Ok;
      }
    });
  }
  for (std::thread& worker : workers) worker.join();
  for (int f : failures) CHECK(f == 0);
  CHECK(power.power_count() == 0 && power.clock_count() == 0 && r.firmware.domain_state[11] == 0 && r.firmware.clock_on == 0);
}

}  // namespace

int main() {
  pm_sequences();
  pm_left_on_by_firmware();
  pm_power_timeouts();
  pm_bridge_timeouts();
  pm_reset();
  firmware_calls();
  resource_firmware_path();
  resource_pm_path();
  resource_missing_parts();
  resource_clock();
  threads();
  if (g_failed) return 1;
  printf("Vc4V3dPowerTest: all passed\n");
  return 0;
}
