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

// The bus resources of a PowerVR Rogue core (docs/Hardware/Imagination/PowerVrRogue.md section 4) switched through the platform's IResourceControl:
//
//   clocks         `core` (required), `sys` and `mem` (optional: used when the node lists them)
//   reset          one optional unnamed line
//   power domains  none or one: that one (unnamed, as the node lists it); two to five: `a`, `b`, `c`, `d`, `e` in that order, powered up in that order and
//                  down in the reverse; more than five is refused (Linux: EOPNOTSUPP)
//
// Power-on: domains, then `core`, `sys`, `mem`, at least 1 us with the clocks running and the reset still held (the reset must see 32 GPU clock cycles),
// then the reset released. Power-off: the reset asserted, `mem`, `sys`, `core` disabled, the domains in reverse. Every failure undoes what the call did.
//
// The reset is asserted once in configure(), before anything is switched on, so that the first power-on holds it with the clocks running as the second
// rule asks (the firmware may have left it released).
//
// Without a resource control (the platform lends none: no clock and power unit for the SoC exists yet) nothing is switched and the core is taken to be
// powered as the firmware left it; assumed_on() says so, for the status text.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"

namespace hardware::pvr_rogue {

inline constexpr uint32_t kMaxPowerDomains = 5;
inline constexpr uint64_t kResetHoldUs = 1;

enum class PowerError : uint8_t {
  None,
  NoCoreClock,        // the node lists no `core` clock
  TooManyDomains,     // more than five power domains
  DomainMissing,      // two to five domains, but not named a, b, c, ...
  ResourceFailed,     // a call of the resource control failed: step() and resource_status() say which and how
};
const char* power_error_name(PowerError error);

class PvrRoguePower {
 public:
  // `resources` may be null (assumed on). `device` must outlive this object.
  PvrRoguePower(driver::IResourceControl* resources, const driver::PlatformDevice& device, driver::ITimeSource& time)
      : resources_(resources), device_(device), time_(time) {}

  // Reads the node's resources and asserts the reset. Nothing is on afterwards.
  [[nodiscard]] PowerError configure();
  [[nodiscard]] PowerError power_on();
  // Power-off failures are counted, never stop the sequence (everything that can be switched off is).
  void power_off();
  bool on() const { return on_; }
  bool assumed_on() const { return resources_ == nullptr; }
  uint32_t domain_count() const { return domain_count_; }
  bool has_sys() const { return has_sys_; }
  bool has_mem() const { return has_mem_; }
  bool has_reset() const { return has_reset_; }
  // The `core` clock's rate from the resource control (0: not known).
  uint64_t core_clock_rate() const;
  // Sets the `core` clock's rate (PowerVrRogue.FirmwareServices.md section 5, step 3). ResourceFailed without a resource control (nothing can switch
  // the clock) or when the resource control refuses (step() is "clock_set_rate core").
  [[nodiscard]] PowerError set_core_clock_rate(uint64_t hertz);
  // The step that failed last ("power_on a", "clock_enable core", "reset_release") and the status the resource control gave.
  const char* step() const { return step_; }
  driver::ResourceStatus resource_status() const { return status_; }
  uint32_t power_off_failures() const { return off_failures_; }

 private:
  StringView domain_name(uint32_t index) const;
  bool fail(const char* step, driver::ResourceStatus status) {
    step_ = step;
    status_ = status;
    return false;
  }

  driver::IResourceControl* resources_;
  const driver::PlatformDevice& device_;
  driver::ITimeSource& time_;
  uint32_t domain_count_ = 0;
  bool has_sys_ = false, has_mem_ = false, has_reset_ = false;
  bool configured_ = false;
  bool on_ = false;
  const char* step_ = "";
  driver::ResourceStatus status_ = driver::ResourceStatus::Ok;
  uint32_t off_failures_ = 0;
};

}  // namespace hardware::pvr_rogue
