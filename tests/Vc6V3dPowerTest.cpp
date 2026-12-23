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

// The V3D power domain, reset and clock through the Raspberry Pi PM block (docs/Hardware/Broadcom/VideoCoreVIandVII.md 15.1, VideoCoreIV.md 15):
// the exact sequences on BCM2711 and BCM2712, every poll running out with what is undone, counting, and the reset as off-then-on.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeVc6V3dPm.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dPower.hpp"

using namespace hardware::vc6_v3d;
using drivertest::FakeVc6V3dPm;
using hardware::driver::ResourceStatus;
using P = drivertest::FakeVc6V3dPm;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kPw = 0x5a000000;

struct Rig {
  explicit Rig(bool bcm2712, bool with_clock = true, bool firmware_powered = false)
      : time(&log), pm(&log, firmware_powered), clock(&log), device(drivertest::FakePlatformBus::make("gpu@7ec00000", bcm2712 ? "brcm,2712-v3d" : "brcm,2711-v3d")),
        power(registers(bcm2712), time, with_clock ? &clock : nullptr) {}
  Vc6V3dPmPower::Registers registers(bool bcm2712) {
    Vc6V3dPmPower::Registers r;
    r.pm = &pm.pm;
    if (!bcm2712) {
      r.asb = &pm.asb;
      r.rpivid_asb = &pm.rpivid_asb;
    }
    r.bcm2712 = bcm2712;
    return r;
  }
  drivertest::EventLog log;
  drivertest::FakeDriverTime time;
  FakeVc6V3dPm pm;
  drivertest::FakeVc6V3dClock clock;
  drivertest::FakePlatformBus::Device device;
  Vc6V3dPmPower power;
};

void test_bcm2711() {
  Rig rig(false);
  CHECK(rig.power.power_on(rig.device, "") == ResourceStatus::Ok);
  // No GRAFX switch (the firmware owns it): the clock pulse, V3DRSTN, the clock, the bridge id, master then slave.
  CHECK(rig.log.in_order({"clock on", "delay 1", "clock off", "pm w 0x10c 0x5a000040", "clock on", "asb r 0x20 0x62726467",
                          "rpivid_asb w 0xc 0x5a000002", "rpivid_asb w 0x8 0x5a000002"}));   // (read-modify-write: ACK still read set)
  CHECK(rig.pm.pm.writes_to(P::kGrafx) == std::vector<uint64_t>{kPw | P::kRstn});
  CHECK(rig.pm.bridge(P::kAsbMaster) == 0 && rig.pm.bridge(P::kAsbSlave) == 0 && rig.clock.on() && rig.power.domain_on() && !rig.power.in_reset());
  CHECK(rig.pm.password_violations == 0 && !rig.power.switched_parent());
  // Counted: a second user, then the first off keeps it on.
  CHECK(rig.power.power_on(rig.device, "") == ResourceStatus::Ok);
  CHECK(rig.power.power_off(rig.device, "") == ResourceStatus::Ok && rig.power.domain_on() && rig.clock.on());
  rig.log.clear();
  CHECK(rig.power.power_off(rig.device, "") == ResourceStatus::Ok && !rig.power.domain_on());
  // Off: slave, then master stopped and acknowledged, the clock off, V3DRSTN cleared.
  CHECK(rig.log.in_order({"rpivid_asb w 0x8 0x5a000001", "rpivid_asb w 0xc 0x5a000001", "clock off", "pm w 0x10c 0x5a000000"}));
  CHECK(rig.pm.bridge(P::kAsbMaster) == 3 && rig.pm.bridge(P::kAsbSlave) == 3 && !rig.clock.on() && rig.power.in_reset());
  CHECK(rig.power.power_off(rig.device, "") == ResourceStatus::Failed && rig.power.failed_step() == Vc6V3dPmPower::Step::NotOn);
  CHECK(rig.power.power_on(rig.device, "gpu") == ResourceStatus::NotFound);
  CHECK(rig.pm.password_violations == 0);
}

void test_bcm2712() {
  {
    Rig rig(true);
    CHECK(rig.power.power_on(rig.device, "") == ResourceStatus::Ok);
    // The GRAFX switch at 0x10c: INRUSH 0..3 with POWUP, then ISPOW, MEMREP, ISFUNC; then V3DRSTN at 0x304. No clock pulse, no bridges.
    const std::vector<uint64_t> grafx = rig.pm.pm.writes_to(P::kGrafx);
    CHECK(grafx.size() == 7);
    if (grafx.size() == 7) {
      for (uint32_t i = 0; i < 4; ++i) CHECK((grafx[i] & ~0x2u & ~0x10u) == (kPw | (i << 13) | P::kPowup));
      CHECK((grafx[4] & P::kIspow) && (grafx[5] & P::kMemrep) && (grafx[6] & P::kIsfunc));
    }
    CHECK(rig.pm.pm.writes_to(P::kGrafx2712) == std::vector<uint64_t>{kPw | P::kRstn});
    CHECK(rig.clock.switches == 0 && rig.pm.rpivid_asb.writes().empty() && rig.power.switched_parent());
    CHECK(!rig.power.in_reset());   // read from 0x304, the register the sub-domain writes (section 16)
    CHECK(rig.power.power_off(rig.device, "") == ResourceStatus::Ok);
    CHECK((rig.pm.grafx() & (P::kPowup | P::kIspow | P::kIsfunc)) == 0 && (rig.pm.grafx_2712() & P::kRstn) == 0 && !rig.power.switched_parent());
    CHECK(rig.pm.password_violations == 0);
  }
  {
    // The firmware powered GRAFX already: no switch writes, and power_off leaves it on.
    Rig rig(true, true, true);
    CHECK(rig.power.power_on(rig.device, "") == ResourceStatus::Ok && rig.pm.pm.writes_to(P::kGrafx).empty() && !rig.power.switched_parent());
    CHECK(rig.power.power_off(rig.device, "") == ResourceStatus::Ok && rig.pm.pm.writes_to(P::kGrafx).empty() && (rig.pm.grafx() & P::kPowup));
  }
  {
    Rig rig(true);
    rig.pm.powok_never = true;
    CHECK(rig.power.power_on(rig.device, "") == ResourceStatus::Timeout && rig.power.failed_step() == Vc6V3dPmPower::Step::GrafxPowok);
    CHECK((rig.pm.grafx() & (P::kPowup | (3u << 13))) == 0 && rig.pm.pm.writes_to(P::kGrafx2712).empty() && !rig.power.domain_on());
  }
  {
    Rig rig(true);
    rig.pm.mrdone_never = true;
    CHECK(rig.power.power_on(rig.device, "") == ResourceStatus::Timeout && rig.power.failed_step() == Vc6V3dPmPower::Step::GrafxMemoryRepair);
    CHECK((rig.pm.grafx() & (P::kPowup | P::kIspow | (3u << 13))) == 0 && !rig.power.domain_on());
  }
  {
    // POWOK only at the highest inrush current: still on (every step is taken).
    Rig rig(true);
    rig.pm.powok_at_inrush = 3;
    CHECK(rig.power.power_on(rig.device, "") == ResourceStatus::Ok);
  }
}

void test_bridge_failures() {
  {
    Rig rig(false);
    rig.pm.master_stuck = true;
    CHECK(rig.power.power_on(rig.device, "") == ResourceStatus::Timeout && rig.power.failed_step() == Vc6V3dPmPower::Step::MasterBridge);
    // Undone in reverse: the master stopped again, the clock off, V3DRSTN cleared.
    CHECK((rig.pm.bridge(P::kAsbMaster) & 1) && !rig.clock.on() && rig.power.in_reset() && !rig.power.domain_on());
    CHECK(rig.time.total_delay_us() >= pm::kAsbTimeoutUs);
  }
  {
    Rig rig(false);
    rig.pm.slave_stuck = true;
    CHECK(rig.power.power_on(rig.device, "") == ResourceStatus::Timeout && rig.power.failed_step() == Vc6V3dPmPower::Step::SlaveBridge);
    CHECK((rig.pm.bridge(P::kAsbMaster) & 1) && !rig.clock.on() && rig.power.in_reset());
  }
  {
    Rig rig(false);
    rig.pm.asb.define(P::kBridgeId).reset_value(0x12345678);
    rig.pm.asb.reset();
    CHECK(rig.power.power_on(rig.device, "") == ResourceStatus::Failed && rig.power.failed_step() == Vc6V3dPmPower::Step::BridgeId);
    CHECK(rig.pm.rpivid_asb.writes().empty() && !rig.clock.on() && rig.power.in_reset());
  }
  {
    // Power-off: the slave does not stop: it is let go again and the domain stays on.
    Rig rig(false);
    CHECK(rig.power.power_on(rig.device, "") == ResourceStatus::Ok);
    rig.pm.slave_stuck = true;
    CHECK(rig.power.power_off(rig.device, "") == ResourceStatus::Timeout && rig.power.domain_on() && rig.clock.on());
    CHECK((rig.pm.bridge(P::kAsbSlave) & 1) == 0 && !rig.power.in_reset());
    rig.pm.slave_stuck = false;
    rig.pm.master_stuck = true;
    CHECK(rig.power.power_off(rig.device, "") == ResourceStatus::Timeout && rig.power.failed_step() == Vc6V3dPmPower::Step::MasterBridge);
    CHECK((rig.pm.bridge(P::kAsbSlave) & 1) == 0 && (rig.pm.bridge(P::kAsbMaster) & 1) == 0 && rig.power.domain_on());
    rig.pm.master_stuck = false;
    CHECK(rig.power.power_off(rig.device, "") == ResourceStatus::Ok && !rig.power.domain_on());
  }
  {
    Rig rig(false);
    rig.clock.refuse = true;
    CHECK(rig.power.power_on(rig.device, "") == ResourceStatus::Failed && rig.power.failed_step() == Vc6V3dPmPower::Step::Clock);
    CHECK(rig.pm.pm.writes().empty() && !rig.power.domain_on());
  }
}

void test_reset_and_clock() {
  Rig rig(false);
  CHECK(rig.power.reset_assert(rig.device, "") == ResourceStatus::Failed);   // only while the domain is on
  CHECK(rig.power.power_on(rig.device, "") == ResourceStatus::Ok);
  // The device's own clock enable: counted with the sequence's, so the sub-domain cycle keeps it on.
  CHECK(rig.power.clock_enable(rig.device, "") == ResourceStatus::Ok);
  rig.log.clear();
  CHECK(rig.power.reset_assert(rig.device, "") == ResourceStatus::Ok && rig.power.in_reset() && rig.clock.on());
  CHECK(rig.power.reset_assert(rig.device, "") == ResourceStatus::Ok);
  CHECK(rig.power.reset_release(rig.device, "") == ResourceStatus::Ok && !rig.power.in_reset());
  CHECK(rig.log.in_order({"rpivid_asb w 0x8 0x5a000001", "rpivid_asb w 0xc 0x5a000001", "pm w 0x10c 0x5a000000", "pm w 0x10c 0x5a000040",
                          "rpivid_asb w 0xc 0x5a000002", "rpivid_asb w 0x8 0x5a000002"}));
  CHECK(!rig.log.contains("clock off"));
  CHECK(rig.power.reset_release(rig.device, "") == ResourceStatus::Ok);
  CHECK(rig.power.clock_disable(rig.device, "") == ResourceStatus::Ok && rig.clock.on());   // the domain still uses it
  CHECK(rig.power.clock_disable(rig.device, "") == ResourceStatus::Failed);
  CHECK(rig.power.clock_set_rate(rig.device, "", 600'000'000) == ResourceStatus::Ok && rig.power.clock_rate(rig.device, "") == 600'000'000);
  // Powered off while held in reset: nothing left to switch.
  CHECK(rig.power.reset_assert(rig.device, "") == ResourceStatus::Ok);
  CHECK(rig.power.power_off(rig.device, "") == ResourceStatus::Ok && !rig.clock.on() && !rig.power.domain_on());
  CHECK(rig.power.set_operating_point(rig.device, 1, 1) == ResourceStatus::Unsupported);
  CHECK(rig.power.supply_enable(rig.device, "vdd") == ResourceStatus::NotFound);

  // Without a clock the clock is the firmware's.
  Rig bare(false, false);
  CHECK(bare.power.clock_assumed() && bare.power.clock_enable(bare.device, "") == ResourceStatus::Unsupported && bare.power.clock_rate(bare.device, "") == 0);
  CHECK(bare.power.power_on(bare.device, "") == ResourceStatus::Ok && !bare.log.contains("clock on") && bare.pm.bridge(P::kAsbMaster) == 0);
  for (int s = 0; s <= static_cast<int>(Vc6V3dPmPower::Step::NotOn); ++s) CHECK(strcmp(Vc6V3dPmPower::step_name(static_cast<Vc6V3dPmPower::Step>(s)), "?") != 0);
  // No PM window at all.
  Vc6V3dPmPower none(Vc6V3dPmPower::Registers{}, rig.time, nullptr);
  CHECK(none.power_on(rig.device, "") == ResourceStatus::NotFound && none.failed_step() == Vc6V3dPmPower::Step::NoRegisters);
}

}  // namespace

int main() {
  test_bcm2711();
  test_bcm2712();
  test_bridge_failures();
  test_reset_and_clock();
  if (g_failed) {
    printf("Vc6V3dPowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc6V3dPowerTest: all passed\n");
  return 0;
}
