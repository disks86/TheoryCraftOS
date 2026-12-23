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

// The bus resources of a PowerVR Rogue core (PvrRoguePower, docs/Hardware/Imagination/PowerVrRogue.md section 4) against FakeResourceControl: the node's
// clocks, reset and power domains read from its description, the exact power-on and power-off orders, the 1 us reset hold, every failing call undone,
// the domain rules (none, one unnamed, a..e, more than five refused, wrong names refused), and the path without a resource control.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRoguePower.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using Kind = driver::PlatformReferenceKind;
using drivertest::FakePlatformBus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

driver::PlatformDevice node(uint32_t domains, bool named, bool three_clocks, bool reset) {
  driver::PlatformDevice d = FakePlatformBus::make("gpu", "img,img-rogue");
  FakePlatformBus::add_reference(d, Kind::Clock, "core", 1);
  if (three_clocks) {
    FakePlatformBus::add_reference(d, Kind::Clock, "mem", 1);
    FakePlatformBus::add_reference(d, Kind::Clock, "sys", 1);
  }
  static const char* kNames[] = {"a", "b", "c", "d", "e", "f"};
  for (uint32_t i = 0; i < domains; ++i) FakePlatformBus::add_reference(d, Kind::PowerDomain, named ? kNames[i] : "", 2);
  if (reset) FakePlatformBus::add_reference(d, Kind::Reset, "", 3);
  return d;
}

void test_orders() {
  drivertest::EventLog log;
  drivertest::FakeResourceControl resources(log);
  drivertest::FakeDriverTime time;
  const driver::PlatformDevice device = node(5, true, true, true);
  PvrRoguePower power(&resources, device, time);
  CHECK(power.configure() == PowerError::None);
  CHECK(power.domain_count() == 5 && power.has_sys() && power.has_mem() && power.has_reset());
  CHECK(resources.in_reset(device, ""));
  CHECK(power.power_on() == PowerError::None);
  CHECK(log.in_order({"reset_assert gpu ", "power_on gpu a", "power_on gpu b", "power_on gpu c", "power_on gpu d", "power_on gpu e", "clock_enable gpu core",
                      "clock_enable gpu sys", "clock_enable gpu mem", "reset_release gpu "}));
  CHECK(time.total_delay_us() == kResetHoldUs);
  CHECK(!resources.in_reset(device, "") && resources.enable_count(device, "core") == 1 && resources.powered(device, "e"));
  CHECK(power.power_on() == PowerError::None);   // (already on: nothing counted twice)
  CHECK(resources.enable_count(device, "core") == 1);
  log.clear();
  power.power_off();
  CHECK(log.in_order({"reset_assert gpu ", "clock_disable gpu mem", "clock_disable gpu sys", "clock_disable gpu core", "power_off gpu e", "power_off gpu d",
                      "power_off gpu c", "power_off gpu b", "power_off gpu a"}));
  CHECK(resources.all_off() && resources.unbalanced == 0 && power.power_off_failures() == 0);
}

void test_failures() {
  struct Case {
    const char* call;
    const char* resource;
    const char* step;
  } cases[] = {{"power_on", "a", "power_on a"},       {"power_on", "c", "power_on c"},     {"clock_enable", "core", "clock_enable core"},
               {"clock_enable", "sys", "clock_enable sys"}, {"clock_enable", "mem", "clock_enable mem"}, {"reset_release", "", "reset_release"}};
  for (const Case& c : cases) {
    drivertest::EventLog log;
    drivertest::FakeResourceControl resources(log);
    drivertest::FakeDriverTime time;
    const driver::PlatformDevice device = node(3, true, true, true);
    PvrRoguePower power(&resources, device, time);
    CHECK(power.configure() == PowerError::None);
    resources.fail(c.call, c.resource, driver::ResourceStatus::Timeout);
    CHECK(power.power_on() == PowerError::ResourceFailed);
    CHECK(std::string(power.step()) == c.step && power.resource_status() == driver::ResourceStatus::Timeout);
    CHECK(resources.all_off() && resources.unbalanced == 0 && !power.on());
    // And then it works.
    CHECK(power.power_on() == PowerError::None && power.on());
    power.power_off();
    CHECK(resources.all_off());
  }
  {  // The reset cannot be asserted at configure().
    drivertest::EventLog log;
    drivertest::FakeResourceControl resources(log);
    drivertest::FakeDriverTime time;
    const driver::PlatformDevice device = node(1, false, false, true);
    PvrRoguePower power(&resources, device, time);
    resources.fail("reset_assert", "", driver::ResourceStatus::Failed);
    CHECK(power.configure() == PowerError::ResourceFailed && std::string(power.step()) == "reset_assert");
    CHECK(power.power_on() == PowerError::NoCoreClock);   // (not configured)
  }
  {  // Power-off failures are counted, the sequence goes on.
    drivertest::EventLog log;
    drivertest::FakeResourceControl resources(log);
    drivertest::FakeDriverTime time;
    const driver::PlatformDevice device = node(2, true, false, false);
    PvrRoguePower power(&resources, device, time);
    CHECK(power.configure() == PowerError::None && power.power_on() == PowerError::None);
    resources.fail("clock_disable", "core", driver::ResourceStatus::Failed);
    power.power_off();
    CHECK(power.power_off_failures() == 1 && !resources.powered(device, "a") && !resources.powered(device, "b"));
  }
}

void test_domains() {
  drivertest::EventLog log;
  drivertest::FakeResourceControl resources(log);
  drivertest::FakeDriverTime time;
  {
    const driver::PlatformDevice device = node(6, true, false, false);
    PvrRoguePower power(&resources, device, time);
    CHECK(power.configure() == PowerError::TooManyDomains);
  }
  {
    driver::PlatformDevice device = node(0, true, false, false);
    FakePlatformBus::add_reference(device, Kind::PowerDomain, "x", 2);
    FakePlatformBus::add_reference(device, Kind::PowerDomain, "y", 2);
    PvrRoguePower power(&resources, device, time);
    CHECK(power.configure() == PowerError::DomainMissing);
  }
  {  // One unnamed domain (TH1520), switched by its empty name; no domain at all.
    const driver::PlatformDevice device = node(1, false, false, false);
    PvrRoguePower power(&resources, device, time);
    CHECK(power.configure() == PowerError::None && power.power_on() == PowerError::None);
    CHECK(resources.powered(device, ""));
    power.power_off();
    const driver::PlatformDevice bare = node(0, false, false, false);
    PvrRoguePower bare_power(&resources, bare, time);
    CHECK(bare_power.configure() == PowerError::None && bare_power.power_on() == PowerError::None && bare_power.domain_count() == 0);
    bare_power.power_off();
    CHECK(resources.all_off());
  }
  {  // One domain named `a` (AM62).
    const driver::PlatformDevice device = node(1, true, false, false);
    PvrRoguePower power(&resources, device, time);
    CHECK(power.configure() == PowerError::None && power.power_on() == PowerError::None && resources.powered(device, "a"));
    power.power_off();
  }
  {  // No core clock.
    driver::PlatformDevice device = FakePlatformBus::make("gpu", "img,img-rogue");
    PvrRoguePower power(&resources, device, time);
    CHECK(power.configure() == PowerError::NoCoreClock);
  }
  {  // No resource control: assumed on, nothing switched, no rate.
    const driver::PlatformDevice device = node(2, true, true, true);
    log.clear();
    PvrRoguePower power(nullptr, device, time);
    CHECK(power.configure() == PowerError::None && power.power_on() == PowerError::None && power.on() && power.assumed_on());
    CHECK(power.core_clock_rate() == 0);
    power.power_off();
    CHECK(log.size() == 0);
  }
  {  // The rate from the resource control.
    const driver::PlatformDevice device = node(0, false, false, false);
    resources.set_rate(device, "core", 500'000'000);
    PvrRoguePower power(&resources, device, time);
    CHECK(power.core_clock_rate() == 500'000'000);
  }
}

}  // namespace

int main() {
  test_orders();
  test_failures();
  test_domains();
  if (g_failed) {
    printf("PvrRoguePowerTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("PvrRoguePowerTest: all passed\n");
  return 0;
}
