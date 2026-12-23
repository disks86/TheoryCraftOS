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

// The platform resources of a Midgard GPU (docs/Hardware/Arm/MaliMidgard.md sections 4, 7 step 1 and 15.3): its power domain, its reset
// lines, the core clock and the optional "bus" and "bus_ace" clocks, and the "mali" supply, switched in the panfrost order through the
// IResourceControl the platform lends (DriverArchitecture.md 3.4) and undone in reverse on a failure.
//
//   MaliMidgardPlatform platform(resources, device);    // `resources` may be null: everything is as the firmware left it
//   if (platform.power_up() != driver::ResourceStatus::Ok) ...   // platform.failure_text() names the step
//   platform.runtime_suspend();  platform.runtime_resume();      // only the power domain follows runtime PM (15.3 step 4)
//   platform.power_down();
//
// A resource the OS cannot switch (Unsupported) is taken as "left as the firmware set it", recorded, and not undone; firmware_owned() says
// whether any was. The order between supply and power domain is the panfrost one (domain first); Arm's Rockchip code turns the supply on
// first. Which one the GPU needs is not documented (section 19, an open gap). Not synchronized: the device serializes the calls; they may
// sleep.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::mali_midgard {

class MaliMidgardPlatform {
 public:
  enum class StepKind : uint8_t { kPowerDomain, kReset, kCoreClock, kBusClock, kBusAceClock, kSupply };
  static constexpr uint32_t kMaxSteps = 16;
  struct Step {
    StepKind kind = StepKind::kPowerDomain;
    FixedString<24> name;
    bool done = false;             // switched on by power_up() (to be undone)
    bool firmware_owned = false;   // Unsupported: left as the firmware set it
  };

  MaliMidgardPlatform(driver::IResourceControl* resources, const driver::PlatformDevice& device);
  MaliMidgardPlatform(const MaliMidgardPlatform&) = delete;
  MaliMidgardPlatform& operator=(const MaliMidgardPlatform&) = delete;

  // Section 7 step 1: power domains, resets released, core clock, "bus", "bus_ace", the "mali" supply. On a failure everything switched so
  // far is switched back in reverse order and the failing status is returned. Calling it while powered returns Ok and changes nothing.
  [[nodiscard]] driver::ResourceStatus power_up();
  // The reverse of power_up(): supply, clocks, resets asserted, power domains (only what power_up() switched).
  void power_down();
  // 15.3 step 4: during runtime suspend only the power domain is turned off; clocks and the supply stay on. Resume turns it on again.
  void runtime_suspend();
  [[nodiscard]] driver::ResourceStatus runtime_resume();

  bool powered() const { return powered_; }
  bool domain_off() const { return domain_off_; }
  bool firmware_owned() const;
  // A short static text for the step that failed last ("power domain failed", ...), or nullptr.
  const char* failure_text() const { return failure_; }
  uint32_t step_count() const { return step_count_; }
  const Step& step(uint32_t i) const { return steps_[i < kMaxSteps ? i : 0]; }

 private:
  void add(StepKind kind, StringView name);
  [[nodiscard]] driver::ResourceStatus switch_on(const Step& step);
  void switch_off(const Step& step);
  static const char* text_of(StepKind kind);

  driver::IResourceControl* resources_;
  const driver::PlatformDevice& device_;
  Step steps_[kMaxSteps];
  uint32_t step_count_ = 0;
  const char* failure_ = nullptr;
  bool powered_ = false;
  bool domain_off_ = false;
};

}  // namespace hardware::mali_midgard
