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

// What a system-on-chip device needs switched on before its registers answer, behind one interface: clocks, resets, supplies, power domains, and the
// bus bandwidth and operating point it asks for. A driver unit names a resource the way its device tree binding does (PlatformDevice has the references);
// which register of which clock controller that means is the platform's business (an implementation per SoC family, e.g. the RK3588's CRU and PMU), and a
// test passes tests/FakeResourceControl.hpp, which records the calls in order.
//
// Calls may sleep (a regulator ramps, a power domain polls its status): never from an interrupt handler. Enables count: a resource shared by several
// devices stays on until the last user disables it.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"

namespace hardware::driver {

enum class ResourceStatus : uint8_t {
  Ok,
  NotFound,      // the device has no resource of that name, or the platform does not know its provider
  Timeout,       // the hardware did not report the new state in time (the resource is left as it was before the call where that can be done)
  Unsupported,   // the platform cannot do this to that resource (a fixed clock asked for another rate)
  Failed,        // the provider refused (firmware call failed, regulator out of range)
};

inline const char* resource_status_name(ResourceStatus s) {
  static constexpr const char* kNames[] = {"ok", "not found", "timed out", "unsupported", "failed"};
  return kNames[static_cast<uint8_t>(s) < 5 ? static_cast<uint8_t>(s) : 4];
}

class IResourceControl {
 public:
  // --- Clocks ("clocks" / "clock-names").
  [[nodiscard]] virtual ResourceStatus clock_enable(const PlatformDevice& device, StringView name) = 0;
  [[nodiscard]] virtual ResourceStatus clock_disable(const PlatformDevice& device, StringView name) = 0;
  [[nodiscard]] virtual ResourceStatus clock_set_rate(const PlatformDevice& device, StringView name, uint64_t hertz) = 0;
  // 0 when the platform cannot tell.
  virtual uint64_t clock_rate(const PlatformDevice& device, StringView name) = 0;

  // --- Resets ("resets" / "reset-names"). Asserted means held in reset.
  [[nodiscard]] virtual ResourceStatus reset_assert(const PlatformDevice& device, StringView name) = 0;
  [[nodiscard]] virtual ResourceStatus reset_release(const PlatformDevice& device, StringView name) = 0;

  // --- Supplies ("<name>-supply").
  [[nodiscard]] virtual ResourceStatus supply_enable(const PlatformDevice& device, StringView name) = 0;
  [[nodiscard]] virtual ResourceStatus supply_disable(const PlatformDevice& device, StringView name) = 0;
  // Any voltage in [min, max] microvolts will do; the lowest the regulator can make is taken.
  [[nodiscard]] virtual ResourceStatus supply_set_voltage(const PlatformDevice& device, StringView name, uint32_t min_microvolts, uint32_t max_microvolts) = 0;

  // --- Power domains ("power-domains" / "power-domain-names"). An empty name is the device's only domain. Parents are switched as needed.
  [[nodiscard]] virtual ResourceStatus power_on(const PlatformDevice& device, StringView name) = 0;
  [[nodiscard]] virtual ResourceStatus power_off(const PlatformDevice& device, StringView name) = 0;

  // --- Bus bandwidth ("interconnects" / "interconnect-names") in kilobits per second, and the operating point (frequency with the voltage that goes with
  // it, from the device's OPP table).
  [[nodiscard]] virtual ResourceStatus set_bandwidth(const PlatformDevice& device, StringView path, uint32_t average_kbps, uint32_t peak_kbps) = 0;
  [[nodiscard]] virtual ResourceStatus set_operating_point(const PlatformDevice& device, uint64_t hertz, uint32_t microvolts) = 0;

 protected:
  constexpr IResourceControl() = default;
  ~IResourceControl() = default;
};

}  // namespace hardware::driver
