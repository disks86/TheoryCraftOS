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

// Host test: the platform resources of a Midgard node (docs/Hardware/Arm/MaliMidgard.md 4, 7 step 1, 15.3) through FakeResourceControl: the
// panfrost order, the rollback after a failure at each step, Unsupported taken as "left as the firmware set it", no resource control at
// all, two unnamed resets, runtime suspend and resume of the power domain only, and power-down in reverse.
#include <stdio.h>
#include <string.h>
#include <string>
#include "DriverEventLog.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardPlatform.hpp"

using namespace hardware::mali_midgard;
using hardware::driver::PlatformReferenceKind;
using hardware::driver::ResourceStatus;
using drivertest::EventLog;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;

static int g_failed = 0;
#define CHECK(condition)                                              \
  do {                                                                \
    if (!(condition)) {                                               \
      printf("FAILED line %d: %s\n", __LINE__, #condition);           \
      ++g_failed;                                                     \
    }                                                                 \
  } while (0)

// An RK3399-like node: one power domain, one reset, the core clock, bus and bus_ace, the mali supply.
static FakePlatformBus::Device rk3399_like() {
  FakePlatformBus::Device d = FakePlatformBus::make("gpu@ff9a0000", "arm,mali-t860");
  FakePlatformBus::add_range(d, "", 0xFF9A0000, 0x10000);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "", 1, {3});
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "bus_ace", 1, {4});
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "bus", 1, {5});
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Reset, "", 2, {7});
  FakePlatformBus::add_reference(d, PlatformReferenceKind::PowerDomain, "", 3, {1});
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Supply, "mali", 4);
  return d;
}

static void test_order() {
  EventLog log;
  FakeResourceControl resources(log);
  const FakePlatformBus::Device device = rk3399_like();
  MaliMidgardPlatform platform(&resources, device);
  CHECK(platform.step_count() == 6);
  CHECK(platform.power_up() == ResourceStatus::Ok && platform.powered() && !platform.firmware_owned());
  CHECK(log.in_order({"power_on gpu@ff9a0000 ", "reset_release gpu@ff9a0000 ", "clock_enable gpu@ff9a0000 ", "clock_enable gpu@ff9a0000 bus",
                      "clock_enable gpu@ff9a0000 bus_ace", "supply_enable gpu@ff9a0000 mali"}));
  CHECK(resources.powered(device) && resources.enable_count(device, "bus") == 1 && resources.supply_count(device, "mali") == 1);
  CHECK(platform.power_up() == ResourceStatus::Ok && resources.enable_count(device, "bus") == 1);   // already up: nothing changes
  // Runtime suspend: only the power domain goes off.
  platform.runtime_suspend();
  CHECK(platform.domain_off() && !resources.powered(device) && resources.enable_count(device, "") == 1 && resources.supply_count(device, "mali") == 1);
  platform.runtime_suspend();   // twice is once
  CHECK(resources.power_count(device) == 0);
  CHECK(platform.runtime_resume() == ResourceStatus::Ok && resources.powered(device) && !platform.domain_off());
  CHECK(platform.runtime_resume() == ResourceStatus::Ok && resources.power_count(device) == 1);
  const uint64_t before = log.size();
  platform.power_down();
  CHECK(!platform.powered() && resources.all_off() && resources.in_reset(device, ""));
  CHECK(log.in_order({"supply_disable gpu@ff9a0000 mali", "clock_disable gpu@ff9a0000 bus_ace", "clock_disable gpu@ff9a0000 bus",
                      "clock_disable gpu@ff9a0000 ", "reset_assert gpu@ff9a0000 ", "power_off gpu@ff9a0000 "}));
  CHECK(log.size() == before + 6);
  platform.power_down();   // twice is once
  CHECK(log.size() == before + 6);
  // Powered down while runtime-suspended: the domain is not switched off a second time.
  CHECK(platform.power_up() == ResourceStatus::Ok);
  platform.runtime_suspend();
  platform.power_down();
  CHECK(resources.all_off() && resources.unbalanced == 0);
}

static void test_failure_at_each_step() {
  const char* calls[] = {"power_on", "reset_release", "clock_enable", "clock_enable", "clock_enable", "supply_enable"};
  const char* names[] = {"", "", "", "bus", "bus_ace", "mali"};
  const char* texts[] = {"power domain failed", "reset release failed", "core clock failed", "bus clock failed", "bus_ace clock failed", "mali supply failed"};
  for (uint32_t i = 0; i < 6; ++i) {
    EventLog log;
    FakeResourceControl resources(log);
    const FakePlatformBus::Device device = rk3399_like();
    resources.fail(calls[i], names[i], ResourceStatus::Timeout);
    MaliMidgardPlatform platform(&resources, device);
    CHECK(platform.power_up() == ResourceStatus::Timeout);
    CHECK(!platform.powered() && platform.failure_text() && strcmp(platform.failure_text(), texts[i]) == 0);
    CHECK(resources.all_off() && resources.unbalanced == 0);
    if (i > 1) CHECK(resources.in_reset(device, ""));   // the released reset is asserted again
    // It comes up the second time (the failure was once).
    CHECK(platform.power_up() == ResourceStatus::Ok && platform.failure_text() == nullptr);
    platform.power_down();
    CHECK(resources.all_off());
  }
}

static void test_unsupported_and_none() {
  EventLog log;
  FakeResourceControl resources(log);
  const FakePlatformBus::Device device = rk3399_like();
  resources.fail("clock_enable", "", ResourceStatus::Unsupported, false);   // the core clock belongs to the firmware (SCMI)
  MaliMidgardPlatform platform(&resources, device);
  CHECK(platform.power_up() == ResourceStatus::Ok && platform.firmware_owned());
  CHECK(platform.step(2).kind == MaliMidgardPlatform::StepKind::kCoreClock && platform.step(2).firmware_owned && !platform.step(2).done);
  CHECK(resources.supply_count(device, "mali") == 1);
  platform.power_down();
  CHECK(resources.all_off());
  CHECK(!log.contains("clock_disable gpu@ff9a0000 "));   // not switched on, so not switched off
  // No resource control at all: everything is as the firmware left it.
  MaliMidgardPlatform bare(nullptr, device);
  CHECK(bare.power_up() == ResourceStatus::Ok && bare.firmware_owned() && bare.powered());
  bare.runtime_suspend();
  CHECK(bare.runtime_resume() == ResourceStatus::Ok);
  bare.power_down();
}

static void test_minimal_and_duplicates() {
  EventLog log;
  FakeResourceControl resources(log);
  FakePlatformBus::Device device = FakePlatformBus::make("gpu@11800000", "arm,mali-t628");
  FakePlatformBus::add_reference(device, PlatformReferenceKind::Clock, "g3d", 1);
  FakePlatformBus::add_reference(device, PlatformReferenceKind::Reset, "", 2, {1});
  FakePlatformBus::add_reference(device, PlatformReferenceKind::Reset, "", 2, {2});
  MaliMidgardPlatform platform(&resources, device);
  CHECK(platform.step_count() == 2);   // the two unnamed resets are one call; no domain, no supply, no bus clocks
  CHECK(platform.power_up() == ResourceStatus::Ok);
  CHECK(log.in_order({"reset_release gpu@11800000 ", "clock_enable gpu@11800000 g3d"}));
  platform.power_down();
  CHECK(resources.all_off());
}

static void test_resume_failure() {
  EventLog log;
  FakeResourceControl resources(log);
  const FakePlatformBus::Device device = rk3399_like();
  MaliMidgardPlatform platform(&resources, device);
  CHECK(platform.power_up() == ResourceStatus::Ok);
  platform.runtime_suspend();
  resources.fail("power_on", "", ResourceStatus::Failed);
  CHECK(platform.runtime_resume() == ResourceStatus::Failed && platform.domain_off());
  CHECK(strcmp(platform.failure_text(), "power domain failed") == 0);
  CHECK(platform.runtime_resume() == ResourceStatus::Ok && resources.powered(device));
  platform.power_down();
  CHECK(resources.all_off());
}

int main() {
  test_order();
  test_failure_at_each_step();
  test_unsupported_and_none();
  test_minimal_and_duplicates();
  test_resume_failure();
  if (g_failed) {
    printf("MaliMidgardPlatformTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliMidgardPlatformTest: all passed\n");
  return 0;
}
