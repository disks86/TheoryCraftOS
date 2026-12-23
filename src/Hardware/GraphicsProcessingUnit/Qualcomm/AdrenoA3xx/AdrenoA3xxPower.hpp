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

// Power of an A3xx (docs/Hardware/Qualcomm/AdrenoA3xx.md 4, 7 step 1, 15.1-15.3): which supplies, power domain, clocks and interconnect paths the
// GPU node lists, the power-on and power-off orders over IResourceControl, the VBIF halt, and the operating point.
//
// A resource the platform answers `Unsupported` for is taken as left as the firmware set it (DriverArchitecture 3.4) and counted in `assumed()`;
// `NotFound` and the other failures stop the power-on, which then undoes what it did in reverse order. Without any IResourceControl the plan is
// empty and the whole GPU power is taken as the firmware left it (`firmware_power()`).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxCatalog.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::adreno_a3xx {

// What the node lists (4).
struct PowerPlan {
  bool vdd = false, vddcx = false;              // optional supplies (legacy boards)
  bool power_domain = false;                    // the GDSC (none on APQ8064)
  bool clock[static_cast<uint8_t>(Clock::Count)] = {};
  FixedString<16> clock_names[static_cast<uint8_t>(Clock::Count)];   // as the node spells them (core may be "core_clk", bus "bus" or "ebi1")
  bool gfx_mem_path = false, ocmem_path = false;
};
enum class PlanError : uint8_t { None, MissingClock, NoIommu };
// The plan of `device` for `chip`. MissingClock (with `missing` named) when a clock the chip's binding requires is not listed; NoIommu when the node has
// no `iommus` reference (9.1: required).
[[nodiscard]] PlanError plan_power(const driver::PlatformDevice& device, const ChipConfig& chip, PowerPlan* plan, const char** missing);

enum class PowerStep : uint8_t { None, SupplyVdd, SupplyVddcx, PowerDomain, CoreRate, Clock, Bandwidth };
const char* power_step_name(PowerStep step);

class AdrenoA3xxPower {
 public:
  // `resources` null: firmware power (nothing is switched).
  AdrenoA3xxPower(driver::IResourceControl* resources, const driver::PlatformDevice& device, const PowerPlan& plan)
      : resources_(resources), device_(device), plan_(plan) {}

  bool firmware_power() const { return resources_ == nullptr; }
  // How many calls were answered Unsupported (resources left as the firmware set them).
  uint32_t assumed() const { return assumed_; }
  bool on() const { return on_; }

  // 7 step 1 / 15.1: vdd, vddcx, the power domain, the core rate, core, iface, mem, mem_iface, alt_mem_iface, gfx3d, the bus clock, then the bandwidth
  // votes at `point`. False: `failed_step()` / `failed_status()` say what failed, and everything done is undone.
  [[nodiscard]] bool power_on(const OperatingPoint& point);
  // 15.1 after the idle wait and the VBIF halt (the caller's): the bus clock, the clocks in reverse order, the core rate parked at 27 MHz, vddcx, vdd, the
  // power domain, and the bandwidth votes dropped.
  void power_off();
  // A new operating point while on: the rate (with its voltage when the point has one), then the bandwidth votes (15.2).
  [[nodiscard]] bool set_point(const OperatingPoint& point);

  PowerStep failed_step() const { return failed_step_; }
  driver::ResourceStatus failed_status() const { return failed_status_; }

 private:
  // Ok and Unsupported pass (Unsupported is counted).
  bool ok(driver::ResourceStatus status, PowerStep step);
  [[nodiscard]] bool apply_rate(const OperatingPoint& point);
  void vote(uint64_t hertz);
  void undo(uint32_t clocks_on, bool domain, bool vddcx, bool vdd);

  driver::IResourceControl* resources_;
  const driver::PlatformDevice& device_;
  PowerPlan plan_;
  uint32_t assumed_ = 0;
  PowerStep failed_step_ = PowerStep::None;
  driver::ResourceStatus failed_status_ = driver::ResourceStatus::Ok;
  bool on_ = false;
};

// 15.3: VBIF_XIN_HALT_CTRL0 = mask, poll VBIF_XIN_HALT_CTRL1 until (value & mask) == mask for up to 1 s, then CTRL0 = 0. False on timeout (CTRL0 is
// still cleared: the bus is stuck and power must not be removed).
inline constexpr uint64_t kVbifHaltTimeoutUs = 1'000'000, kVbifHaltPollUs = 100;
[[nodiscard]] bool halt_vbif(driver::IRegisterSpace& registers, const ChipConfig& chip, driver::ITimeSource& time);

}  // namespace hardware::adreno_a3xx
