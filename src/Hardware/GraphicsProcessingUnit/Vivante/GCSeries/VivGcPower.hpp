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

// The SoC side of a GC core (GCSeries.md section 4, 15): its power domain, its four clocks and its reset line, switched through the
// platform's IResourceControl in the documented order, and the SoC clock rates used for frequency scaling on cores with
// DYNAMIC_FREQUENCY_SCALING.
//
//   power_up():   power domain (if listed), clocks reg, bus, core, shader (each one the node lists; "core" is required), then, with a reset
//                 line, wait 1 us, release the reset, wait 1 us before the first register access.
//   power_down(): assert the reset, clocks shader, core, bus, reg off, power domain off.
//
// Without a resource control (services.resources null) nothing can be switched: the core is taken to be powered and clocked as the
// firmware left it, and status_note() says so. A clock the platform answers Unsupported for is likewise left as the firmware set it and
// named in status_note(). Any other failure undoes what was done, in reverse order. Not synchronized: the owner serializes.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"

namespace hardware::viv_gc {

class VivGcPower {
 public:
  // The clocks of the binding, in enable order.
  enum Clock : uint8_t { kReg, kBus, kCore, kShader, kClockCount };
  static constexpr const char* kClockNames[kClockCount] = {"reg", "bus", "core", "shader"};

  VivGcPower(driver::IResourceControl* resources, const driver::PlatformDevice& device, driver::ITimeSource& time)
      : resources_(resources), device_(device), time_(time) {}
  VivGcPower(const VivGcPower&) = delete;
  VivGcPower& operator=(const VivGcPower&) = delete;

  // Everything on, in order. On failure everything this call switched is off again and failed_step() names the step.
  [[nodiscard]] driver::ResourceStatus power_up();
  // Everything power_up() switched, off in reverse order. Safe to call when nothing is on.
  void power_down();
  bool powered() const { return powered_; }

  // The rate of the core and shader clocks when powered up (0: the platform cannot tell). Taken once, at the first power-up: the base of
  // frequency scaling.
  uint64_t base_rate_core() const { return base_rate_[kCore]; }
  uint64_t base_rate_shader() const { return base_rate_[kShader]; }
  // DYNAMIC_FREQUENCY_SCALING cores (section 7 "Clock setting", 15): core and shader clocks to base_rate >> freq_scale. A clock the node does
  // not list or whose base rate is unknown is left alone; Unsupported from the platform is reported, not hidden.
  [[nodiscard]] driver::ResourceStatus set_scaled_rates(uint32_t freq_scale);

  // The step that failed ("clock core", "reset release", ...), or nullptr.
  const char* failed_step() const { return failed_step_; }
  // A note for the status text when something was left as the firmware set it, or nullptr.
  const char* status_note() const { return note_; }
  bool clock_listed(Clock clock) const { return device_.reference(driver::PlatformReferenceKind::Clock, kClockNames[clock]) != nullptr; }

 private:
  void undo(uint32_t clocks_on, bool domain_on);

  driver::IResourceControl* resources_;
  const driver::PlatformDevice& device_;
  driver::ITimeSource& time_;
  bool powered_ = false;
  bool domain_on_ = false;
  bool reset_held_ = false;          // the reset line was released by us and is asserted again at power_down
  uint8_t clocks_on_ = 0;            // bit per Clock that we enabled
  uint64_t base_rate_[kClockCount] = {};
  bool rates_taken_ = false;
  const char* failed_step_ = nullptr;
  const char* note_ = nullptr;
};

}  // namespace hardware::viv_gc
