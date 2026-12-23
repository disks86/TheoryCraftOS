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

// The SoC resources around a Mali Utgard GPU (docs/Hardware/Arm/MaliUtgard.md 4.3, 7.1 and 15.1): its power domain, clock `bus` then clock `core`,
// the reset lines (an array, optional), the supply `mali` (optional). power_up() switches them on in that order and power_down() off in the reverse
// order; a failure in the middle undoes every step already taken, so nothing stays on.
//
// What the platform cannot switch: a resource whose call answers Unsupported, or NotFound although the node refers to it (the platform does not know
// the provider), is taken as "left as the firmware set it" and named by assumed(); a clock the node does not name at all is a binding error (the clocks
// are required, 4.3) and power_up() fails. Without a resource control (`resources` null) everything is left as the firmware set it.
//
// Order: the power domain is switched first (it is the outermost: a clock of a powered-off domain does nothing) and off last. 7.1 does not place the
// power domain; Linux attaches it before the clocks are touched.
//
// Not synchronized: the device calls these under its mutex. The calls may sleep.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"

namespace hardware::mali_utgard {

class MaliUtgardResources {
 public:
  static constexpr uint32_t kMaxResets = 4;
  // Bits of assumed(): what was left as the firmware set it.
  static constexpr uint32_t kDomain = 1u << 0, kBusClock = 1u << 1, kCoreClock = 1u << 2, kResets = 1u << 3, kSupply = 1u << 4;

  MaliUtgardResources() = default;
  // `device` must outlive this object. `resources` may be null.
  void configure(driver::IResourceControl* resources, const driver::PlatformDevice& device);

  // 7.1 steps 2-4 (and the power domain before them). Ok, or the status of the step that failed (failed_step() names it) with everything undone.
  [[nodiscard]] driver::ResourceStatus power_up();
  // 15.1: supply off, resets asserted, `core` then `bus` off, the domain off: only what power_up() switched on. Idempotent.
  void power_down();
  bool up() const { return up_; }

  const char* failed_step() const { return failed_step_; }
  uint32_t assumed() const { return assumed_; }
  bool firmware_managed() const { return resources_ == nullptr; }
  // More reset lines than the interface can address by name (several unnamed ones, or more than kMaxResets): only the first unnamed line and the first
  // kMaxResets names are switched (MaliUtgard status file, open gaps).
  bool resets_truncated() const { return resets_truncated_; }
  uint32_t reset_count() const { return reset_count_; }

 private:
  enum class Taken : uint8_t { No, Yes, Assumed };
  // Calls `call` for a resource the node may or may not refer to. Ok also when it was assumed (or absent and optional).
  template <class Call>
  [[nodiscard]] driver::ResourceStatus take(bool referenced, bool required, uint32_t assumed_bit, const char* step, Taken* taken, Call call);
  void undo();

  driver::IResourceControl* resources_ = nullptr;
  const driver::PlatformDevice* device_ = nullptr;
  StringView reset_names_[kMaxResets];
  uint32_t reset_count_ = 0;
  bool resets_truncated_ = false;
  bool has_domain_ = false, has_bus_ = false, has_core_ = false, has_supply_ = false;
  Taken domain_ = Taken::No, bus_ = Taken::No, core_ = Taken::No, supply_ = Taken::No;
  Taken resets_[kMaxResets] = {};
  bool up_ = false;
  uint32_t assumed_ = 0;
  const char* failed_step_ = "";
};

}  // namespace hardware::mali_utgard
