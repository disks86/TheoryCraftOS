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

// Host test of the A5xx power sequence and runtime-suspend timer (docs/Hardware/Qualcomm/AdrenoA5xx.md 4, 7 "Power on", 15 "Suspend" step 3):
// the exact resource calls for a GDSC SoC (MSM8996) and an RPM-rail SoC (MSM8998), the optional supplies, the OPP fallback when the platform
// cannot set operating points, failure of every single call with everything undone, power off in its order (core parked at 27 MHz), and the
// 66 / 250 ms idle delay.
#include <stdio.h>
#include <sstream>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPower.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::EventLog;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using Kind = driver::PlatformReferenceKind;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

driver::PlatformDevice msm8996(bool supplies) {
  driver::PlatformDevice d = FakePlatformBus::make("gpu@b00000", "qcom,adreno-530.2");
  FakePlatformBus::add_range(d, "kgsl_3d0_reg_memory", 0xb00000, 0x3f000);
  FakePlatformBus::add_interrupt(d, "", 332);
  for (const char* c : {"core", "iface", "rbbmtimer", "mem", "mem_iface"}) FakePlatformBus::add_reference(d, Kind::Clock, c, 10, {1});
  FakePlatformBus::add_reference(d, Kind::PowerDomain, "", 11, {0});
  FakePlatformBus::add_reference(d, Kind::Interconnect, "gfx-mem", 12, {0, 1});
  if (supplies) {
    FakePlatformBus::add_reference(d, Kind::Supply, "vdd", 13);
    FakePlatformBus::add_reference(d, Kind::Supply, "vddcx", 14);
  }
  return d;
}

driver::PlatformDevice msm8998() {
  driver::PlatformDevice d = FakePlatformBus::make("gpu@5000000", "qcom,adreno-540.1");
  for (const char* c : {"iface", "rbbmtimer", "mem", "mem_iface", "rbcpr", "core"}) FakePlatformBus::add_reference(d, Kind::Clock, c, 10, {1});
  return d;
}

OperatingPoint fast_point() {
  OperatingPoint p;
  p.hz = 624'000'000;
  p.microvolt = 1'000'000;
  p.peak_kbps = 6'400'000;
  return p;
}

void test_msm8996() {
  EventLog log;
  FakeResourceControl resources(log);
  const driver::PlatformDevice d = msm8996(true);
  AdrenoA5xxPower power(resources, d);
  CHECK(power.power_on(fast_point()).ok());
  CHECK(power.on());
  CHECK(log.in_order({"power_on gpu@b00000 ", "supply_enable gpu@b00000 vdd", "supply_enable gpu@b00000 vddcx",
                      "set_operating_point gpu@b00000 624000000 1000000", "set_bandwidth gpu@b00000 gfx-mem 0 51200000",
                      "clock_set_rate gpu@b00000 rbbmtimer 19200000", "clock_enable gpu@b00000 core", "clock_enable gpu@b00000 iface",
                      "clock_enable gpu@b00000 rbbmtimer", "clock_enable gpu@b00000 mem", "clock_enable gpu@b00000 mem_iface"}));
  CHECK_EQ(log.size(), 11);
  CHECK(power.power_on(fast_point()).ok());   // already on: nothing
  CHECK_EQ(log.size(), 11);
  log.clear();
  CHECK(power.power_off().ok());
  CHECK(!power.on());
  CHECK(log.in_order({"clock_set_rate gpu@b00000 core 27000000", "clock_disable gpu@b00000 mem_iface", "clock_disable gpu@b00000 mem",
                      "clock_disable gpu@b00000 rbbmtimer", "clock_disable gpu@b00000 iface", "clock_disable gpu@b00000 core",
                      "supply_disable gpu@b00000 vddcx", "supply_disable gpu@b00000 vdd", "power_off gpu@b00000 ",
                      "set_bandwidth gpu@b00000 gfx-mem 0 0"}));
  CHECK(resources.all_off());
  CHECK_EQ(resources.unbalanced, 0);
  CHECK_EQ(resources.rate(d, "core"), kParkingRateHz);
  CHECK(power.power_off().ok());   // already off: nothing
}

void test_msm8998() {
  // No GDSC, no supplies, no interconnect: the rail follows the OPP.
  EventLog log;
  FakeResourceControl resources(log);
  const driver::PlatformDevice d = msm8998();
  AdrenoA5xxPower power(resources, d);
  CHECK(power.power_on(fast_point()).ok());
  CHECK(!log.contains("power_on gpu@5000000 "));
  CHECK(!log.contains("set_bandwidth gpu@5000000 gfx-mem 0 51200000"));
  CHECK(log.in_order({"set_operating_point gpu@5000000 624000000 1000000", "clock_set_rate gpu@5000000 rbbmtimer 19200000",
                      "clock_enable gpu@5000000 iface", "clock_enable gpu@5000000 core"}));
  CHECK(power.power_off().ok());
  CHECK(resources.all_off());
}

void test_opp_unsupported() {
  // A platform without operating points: the core rate alone, counted as unsupported. Unsupported clocks are left as they are.
  EventLog log;
  FakeResourceControl resources(log);
  const driver::PlatformDevice d = msm8996(false);
  resources.fail("set_operating_point", "", driver::ResourceStatus::Unsupported);
  resources.fail("clock_enable", "mem", driver::ResourceStatus::Unsupported);
  AdrenoA5xxPower power(resources, d);
  CHECK(power.power_on(fast_point()).ok());
  CHECK(log.contains("clock_set_rate gpu@b00000 core 624000000"));
  CHECK_EQ(power.unsupported(), 2);
  CHECK_EQ(resources.rate(d, "core"), 624'000'000);
  CHECK(power.power_off().ok());
  CHECK_EQ(resources.unbalanced, 0);   // the unsupported clock is not disabled: it was left as the firmware set it
  CHECK(!log.contains("clock_disable gpu@b00000 mem"));
  CHECK(resources.all_off());
}

// Fails each call of the power-on sequence in turn: power_on fails with that step and nothing stays on.
void test_every_failure() {
  std::vector<std::string> calls;
  {
    EventLog log;
    FakeResourceControl resources(log);
    const driver::PlatformDevice d = msm8996(true);
    AdrenoA5xxPower power(resources, d);
    CHECK(power.power_on(fast_point()).ok());
    calls = log.events;
  }
  CHECK_EQ(calls.size(), 11);
  for (size_t i = 0; i < calls.size(); ++i) {
    std::istringstream words(calls[i]);
    std::string call, device, resource;
    words >> call >> device >> resource;
    if (call == "set_operating_point" || call == "power_on") resource.clear();
    for (driver::ResourceStatus status : {driver::ResourceStatus::Failed, driver::ResourceStatus::Timeout}) {
      EventLog log;
      FakeResourceControl resources(log);
      const driver::PlatformDevice d = msm8996(true);
      resources.fail(call, resource, status);
      AdrenoA5xxPower power(resources, d);
      const PowerResult r = power.power_on(fast_point());
      CHECK(!r.ok());
      CHECK(r.status == status);
      CHECK(r.step != PowerStep::None);
      CHECK(!power.on());
      CHECK(resources.all_off());
      CHECK_EQ(resources.unbalanced, 0);
      if (call == "set_bandwidth") CHECK(r.step == PowerStep::Bandwidth);
      if (call == "clock_enable") CHECK(r.step == PowerStep::ClockEnable);
      // Retrying works.
      CHECK(power.power_on(fast_point()).ok());
      CHECK(power.power_off().ok());
      CHECK(resources.all_off());
    }
  }
  CHECK(power_step_name(PowerStep::Supply)[0] != 0);
}

void test_power_off_failure() {
  // A failing disable is reported, and the rest of the sequence still runs.
  EventLog log;
  FakeResourceControl resources(log);
  const driver::PlatformDevice d = msm8996(false);
  AdrenoA5xxPower power(resources, d);
  CHECK(power.power_on(fast_point()).ok());
  resources.fail("clock_disable", "mem", driver::ResourceStatus::Failed);
  const PowerResult r = power.power_off();
  CHECK(!r.ok());
  CHECK(r.step == PowerStep::ClockEnable);
  CHECK(log.contains("power_off gpu@b00000 "));
  CHECK(log.contains("clock_disable gpu@b00000 core"));
  CHECK(!power.on());
}

void test_bandwidth_units() {
  CHECK_EQ(peak_kbytes_to_kbits(0), 0);
  CHECK_EQ(peak_kbytes_to_kbits(1000), 8000);
  CHECK_EQ(peak_kbytes_to_kbits(0xFFFFFFFFu / 8), (0xFFFFFFFFu / 8) * 8);
  CHECK_EQ(peak_kbytes_to_kbits(0xFFFFFFFFu / 8 + 1), 0xFFFFFFFFu);
}

void test_idle_timer() {
  // A505 66 ms, the others 250 ms (section 7 step 1).
  CHECK_EQ(kChips[0].autosuspend_ms, 66);
  for (const ChipInfo& c : kChips)
    if (c.kind != ChipKind::A505) CHECK_EQ(c.autosuspend_ms, 250);
  AdrenoA5xxIdleTimer timer(66);
  timer.busy(1000);
  CHECK(!timer.expired(1000 + 65'999, false));
  CHECK(timer.expired(1000 + 66'000, false));
  CHECK(!timer.expired(1000 + 66'000, true));   // work pending
  CHECK(!timer.expired(500, false));            // clock behind the last busy
  timer.busy(200'000);
  CHECK(!timer.expired(200'000 + 1000, false));
  CHECK_EQ(timer.delay_us(), 66'000);
}

}  // namespace

int main() {
  test_msm8996();
  test_msm8998();
  test_opp_unsupported();
  test_every_failure();
  test_power_off_failure();
  test_bandwidth_units();
  test_idle_timer();
  if (g_failed) {
    printf("AdrenoA5xxPowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxPowerTest: all passed\n");
  return 0;
}
