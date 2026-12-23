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

// The SoC resources of the A4xx GPU node and the power-up / power-down orders (docs/Hardware/Qualcomm/AdrenoA4xx.md 4, 7, 15).
//
//   PowerPlan plan;
//   if (!build_power_plan(device, chip, &plan)) ...       // which clocks, supplies, domains and bus paths the node names
//   PowerStep failed;
//   if (!power_up(plan, resources, registers, time, &failed)) ...   // everything already switched on is switched off again
//   ...
//   power_down(plan, resources, registers);
//
// The clock names differ between the bindings: mainline names `core`, `iface`, `mem`, `mem_iface`, `alt_mem_iface`, `gfx3d`, `rbbmtimer` (and the
// optional `bus`); the vendor nodes `core_clk`, `iface_clk`, `rbbmtimer_clk` and others. The plan enables every clock the node lists, in its order,
// with `bus` last; the core clock (`core` / `core_clk`) runs at the fast rate and the timer (`rbbmtimer` / `rbbmtimer_clk`) at 19.2 MHz.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxChip.hpp"

namespace hardware::adreno_a4xx {

inline constexpr uint32_t kMaxPlanClocks = 12, kMaxPlanSupplies = 2, kMaxPlanDomains = 2, kMaxPlanPaths = 2;

struct PowerPlan {
  const driver::PlatformDevice* device = nullptr;
  const ChipInfo* chip = nullptr;
  StringView clocks[kMaxPlanClocks];   // in enable order, `bus` (if any) last
  uint32_t clock_count = 0;
  StringView core_clock;               // empty when the node names none: no rate is set
  StringView timer_clock;
  StringView supplies[kMaxPlanSupplies];   // `vdd`, `vddcx` when present
  uint32_t supply_count = 0;
  StringView domains[kMaxPlanDomains];
  uint32_t domain_count = 0;
  StringView paths[kMaxPlanPaths];         // `gfx-mem`, `ocmem` when present
  uint32_t path_count = 0;
  uint64_t core_rate_hz = 0;               // the fast rate unless frequency scaling lowers it
  uint32_t core_microvolts = 0;            // the operating point's voltage, 0 when the OPP table gives none
};

// The bandwidth vote of section 4: the core rate x 8 bytes per second, in kilobits per second (saturating).
uint32_t bandwidth_kbps(uint64_t core_hz);
// The core clock at plan.core_rate_hz: as an operating point (frequency with its voltage, the platform orders the two) when the OPP carries a voltage,
// else as the core clock's rate. Ok when the node names no core clock and the OPP no voltage (nothing to set).
[[nodiscard]] driver::ResourceStatus set_core_rate(const PowerPlan& plan, driver::IResourceControl& resources);

// False when the node names more clocks, supplies, domains or paths than the plan holds, or the chip is missing.
[[nodiscard]] bool build_power_plan(const driver::PlatformDevice& device, const ChipInfo& chip, PowerPlan* out);

// Where a power-up stopped.
enum class PowerStep : uint8_t { None, Supply, Domain, CoreRate, TimerRate, Clock, Bandwidth, SpTpRail };
const char* power_step_name(PowerStep step);

// Section 7 steps 1-3: supplies, power domains, the core clock at its rate, the timer at 19.2 MHz, every clock (bus last), the bandwidth votes, then on
// A430/A418 the SP/TP rail with the clocks on. On failure everything already switched on is switched off again in reverse order and `failed` names the
// step.
[[nodiscard]] bool power_up(const PowerPlan& plan, driver::IResourceControl& resources, driver::IRegisterSpace& registers, driver::ITimeSource& time,
                            PowerStep* failed);
// The KGSL order of section 15: SP/TP collapse with the clocks still on, bandwidth votes 0, clocks off in reverse order (core parked at 27 MHz, timer 0),
// supplies, power domains.
void power_down(const PowerPlan& plan, driver::IResourceControl& resources, driver::IRegisterSpace& registers);

}  // namespace hardware::adreno_a4xx
