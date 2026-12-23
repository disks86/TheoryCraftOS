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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxInit.hpp"

namespace hardware::adreno_a4xx {

using driver::PlatformReferenceKind;
using driver::ResourceStatus;

namespace {

bool is_core(StringView name) { return name.equals("core") || name.equals("core_clk"); }
bool is_timer(StringView name) { return name.equals("rbbmtimer") || name.equals("rbbmtimer_clk"); }
bool is_bus(StringView name) { return name.equals("bus") || name.equals("bus_clk"); }

}  // namespace

// rate x 8 bytes per second, in kilobits per second (4).
uint32_t bandwidth_kbps(uint64_t core_hz) {
  const uint64_t kbps = core_hz / 1000 * 64;
  return kbps > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(kbps);
}

ResourceStatus set_core_rate(const PowerPlan& plan, driver::IResourceControl& resources) {
  if (plan.core_microvolts != 0) return resources.set_operating_point(*plan.device, plan.core_rate_hz, plan.core_microvolts);
  if (plan.core_clock.empty()) return ResourceStatus::Ok;
  return resources.clock_set_rate(*plan.device, plan.core_clock, plan.core_rate_hz);
}

const char* power_step_name(PowerStep step) {
  static constexpr const char* kNames[] = {"none", "supply", "power domain", "core clock rate", "timer clock rate", "clock", "bandwidth", "SP/TP rail"};
  const uint8_t index = static_cast<uint8_t>(step);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

bool build_power_plan(const driver::PlatformDevice& device, const ChipInfo& chip, PowerPlan* out) {
  PowerPlan plan;
  plan.device = &device;
  plan.chip = &chip;
  plan.core_rate_hz = chip.fast_rate_hz;
  StringView bus;
  for (const driver::PlatformReference& r : device.reference_view()) {
    const StringView name = r.name.view();
    switch (r.kind) {
      case PlatformReferenceKind::Clock:
        if (is_bus(name)) {
          bus = name;
          break;
        }
        if (plan.clock_count >= kMaxPlanClocks - 1) [[unlikely]] return false;   // (one place kept for `bus`)
        plan.clocks[plan.clock_count++] = name;
        if (is_core(name)) plan.core_clock = name;
        if (is_timer(name)) plan.timer_clock = name;
        break;
      case PlatformReferenceKind::Supply:
        if (!name.equals("vdd") && !name.equals("vddcx")) break;
        if (plan.supply_count >= kMaxPlanSupplies) [[unlikely]] return false;
        plan.supplies[plan.supply_count++] = name;
        break;
      case PlatformReferenceKind::PowerDomain:
        if (plan.domain_count >= kMaxPlanDomains) [[unlikely]] return false;
        plan.domains[plan.domain_count++] = name;
        break;
      case PlatformReferenceKind::Interconnect:
        if (!name.equals("gfx-mem") && !name.equals("ocmem")) break;
        if (plan.path_count >= kMaxPlanPaths) [[unlikely]] return false;
        plan.paths[plan.path_count++] = name;
        break;
      default:
        break;
    }
  }
  if (!bus.empty()) plan.clocks[plan.clock_count++] = bus;
  *out = plan;
  return true;
}

void power_down(const PowerPlan& plan, driver::IResourceControl& resources, driver::IRegisterSpace& registers) {
  const driver::PlatformDevice& device = *plan.device;
  // Collapse SP/TP while the clocks still run (KGSL: avoids current spikes at power down).
  sptp_collapse(registers, *plan.chip);
  for (uint32_t i = plan.path_count; i > 0; --i) (void)resources.set_bandwidth(device, plan.paths[i - 1], 0, 0);
  for (uint32_t i = plan.clock_count; i > 0; --i) (void)resources.clock_disable(device, plan.clocks[i - 1]);
  if (!plan.core_clock.empty()) (void)resources.clock_set_rate(device, plan.core_clock, kParkedCoreHz);
  if (!plan.timer_clock.empty()) (void)resources.clock_set_rate(device, plan.timer_clock, 0);
  for (uint32_t i = plan.supply_count; i > 0; --i) (void)resources.supply_disable(device, plan.supplies[i - 1]);
  for (uint32_t i = plan.domain_count; i > 0; --i) (void)resources.power_off(device, plan.domains[i - 1]);
}

bool power_up(const PowerPlan& plan, driver::IResourceControl& resources, driver::IRegisterSpace& registers, driver::ITimeSource& time,
              PowerStep* failed) {
  const driver::PlatformDevice& device = *plan.device;
  uint32_t supplies = 0, domains = 0, clocks = 0, paths = 0;
  PowerStep step = PowerStep::None;
  bool rates_set = false;
  for (; supplies < plan.supply_count; ++supplies)
    if (resources.supply_enable(device, plan.supplies[supplies]) != ResourceStatus::Ok) [[unlikely]] {
      step = PowerStep::Supply;
      break;
    }
  if (step == PowerStep::None)
    for (; domains < plan.domain_count; ++domains)
      if (resources.power_on(device, plan.domains[domains]) != ResourceStatus::Ok) [[unlikely]] {
        step = PowerStep::Domain;
        break;
      }
  if (step == PowerStep::None) {
    rates_set = true;
    if (set_core_rate(plan, resources) != ResourceStatus::Ok) [[unlikely]]
      step = PowerStep::CoreRate;
    else if (!plan.timer_clock.empty() && resources.clock_set_rate(device, plan.timer_clock, kRbbmTimerHz) != ResourceStatus::Ok) [[unlikely]]
      step = PowerStep::TimerRate;
  }
  if (step == PowerStep::None)
    for (; clocks < plan.clock_count; ++clocks)
      if (resources.clock_enable(device, plan.clocks[clocks]) != ResourceStatus::Ok) [[unlikely]] {
        step = PowerStep::Clock;
        break;
      }
  if (step == PowerStep::None) {
    const uint32_t kbps = bandwidth_kbps(plan.core_rate_hz);
    for (; paths < plan.path_count; ++paths)
      if (resources.set_bandwidth(device, plan.paths[paths], kbps, kbps) != ResourceStatus::Ok) [[unlikely]] {
        step = PowerStep::Bandwidth;
        break;
      }
  }
  if (step == PowerStep::None && !sptp_power_up(registers, *plan.chip, time)) [[unlikely]] {
    step = PowerStep::SpTpRail;
    sptp_collapse(registers, *plan.chip);
  }
  if (failed) *failed = step;
  if (step == PowerStep::None) return true;
  // Undo in reverse order.
  for (uint32_t i = paths; i > 0; --i) (void)resources.set_bandwidth(device, plan.paths[i - 1], 0, 0);
  for (uint32_t i = clocks; i > 0; --i) (void)resources.clock_disable(device, plan.clocks[i - 1]);
  if (rates_set && !plan.core_clock.empty()) (void)resources.clock_set_rate(device, plan.core_clock, kParkedCoreHz);
  if (rates_set && !plan.timer_clock.empty()) (void)resources.clock_set_rate(device, plan.timer_clock, 0);
  for (uint32_t i = domains; i > 0; --i) (void)resources.power_off(device, plan.domains[i - 1]);
  for (uint32_t i = supplies; i > 0; --i) (void)resources.supply_disable(device, plan.supplies[i - 1]);
  return false;
}

}  // namespace hardware::adreno_a4xx
