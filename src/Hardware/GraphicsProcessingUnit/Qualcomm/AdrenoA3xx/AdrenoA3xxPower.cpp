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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"

namespace hardware::adreno_a3xx {

using driver::PlatformReferenceKind;
using driver::ResourceStatus;

namespace {
constexpr uint8_t kClockCount = static_cast<uint8_t>(Clock::Count);
constexpr uint8_t index_of(Clock clock) { return static_cast<uint8_t>(clock); }
}  // namespace

PlanError plan_power(const driver::PlatformDevice& device, const ChipConfig& chip, PowerPlan* plan, const char** missing) {
  *plan = PowerPlan();
  *missing = "";
  for (uint8_t i = 0; i < kClockCount; ++i) {
    const Clock clock = static_cast<Clock>(i);
    const char* name = clock_name(clock);
    const char* alternative = clock == Clock::Core ? "core_clk" : clock == Clock::Bus ? "ebi1" : nullptr;
    const driver::PlatformReference* found = device.reference(PlatformReferenceKind::Clock, name);
    if (!found && alternative) {
      found = device.reference(PlatformReferenceKind::Clock, alternative);
      name = found ? alternative : name;
    }
    if (found) {
      plan->clock[i] = true;
      (void)plan->clock_names[i].assign(name);
    } else if (clock_required(chip, clock)) [[unlikely]] {
      *missing = clock_name(clock);
      return PlanError::MissingClock;
    }
  }
  plan->vdd = device.reference(PlatformReferenceKind::Supply, "vdd") != nullptr;
  plan->vddcx = device.reference(PlatformReferenceKind::Supply, "vddcx") != nullptr;
  plan->power_domain = device.reference(PlatformReferenceKind::PowerDomain, StringView()) != nullptr;
  plan->gfx_mem_path = device.reference(PlatformReferenceKind::Interconnect, "gfx-mem") != nullptr;
  plan->ocmem_path = device.reference(PlatformReferenceKind::Interconnect, "ocmem") != nullptr;
  if (!device.reference(PlatformReferenceKind::Iommu, StringView())) [[unlikely]] return PlanError::NoIommu;
  return PlanError::None;
}

const char* power_step_name(PowerStep step) {
  switch (step) {
    case PowerStep::None: return "none";
    case PowerStep::SupplyVdd: return "vdd supply";
    case PowerStep::SupplyVddcx: return "vddcx supply";
    case PowerStep::PowerDomain: return "power domain";
    case PowerStep::CoreRate: return "core clock rate";
    case PowerStep::Clock: return "clock";
    case PowerStep::Bandwidth: return "bandwidth vote";
  }
  return "?";
}

bool AdrenoA3xxPower::ok(ResourceStatus status, PowerStep step) {
  if (status == ResourceStatus::Ok) return true;
  if (status == ResourceStatus::Unsupported) {
    ++assumed_;
    return true;
  }
  failed_step_ = step;
  failed_status_ = status;
  return false;
}

bool AdrenoA3xxPower::apply_rate(const OperatingPoint& point) {
  const StringView core = plan_.clock_names[index_of(Clock::Core)].view();
  const ResourceStatus status = point.microvolts != 0 ? resources_->set_operating_point(device_, point.hertz, point.microvolts)
                                                      : resources_->clock_set_rate(device_, core, point.hertz);
  return ok(status, PowerStep::CoreRate);
}

void AdrenoA3xxPower::vote(uint64_t hertz) {
  const uint32_t kbps = bandwidth_kbps(hertz);
  // (a vote the platform refuses leaves the bus at its default: counted, not fatal)
  if (plan_.gfx_mem_path) (void)ok(resources_->set_bandwidth(device_, "gfx-mem", kbps, kbps), PowerStep::Bandwidth);
  if (plan_.ocmem_path) (void)ok(resources_->set_bandwidth(device_, "ocmem", kbps, kbps), PowerStep::Bandwidth);
}

void AdrenoA3xxPower::undo(uint32_t clocks_on, bool domain, bool vddcx, bool vdd) {
  for (uint32_t i = clocks_on; i-- > 0;) {
    if (plan_.clock[i]) (void)resources_->clock_disable(device_, plan_.clock_names[i].view());
  }
  if (domain) (void)resources_->power_off(device_, StringView());
  if (vddcx) (void)resources_->supply_disable(device_, "vddcx");
  if (vdd) (void)resources_->supply_disable(device_, "vdd");
}

bool AdrenoA3xxPower::power_on(const OperatingPoint& point) {
  failed_step_ = PowerStep::None;
  failed_status_ = ResourceStatus::Ok;
  if (on_) return true;
  if (!resources_) {
    on_ = true;
    return true;
  }
  if (plan_.vdd && !ok(resources_->supply_enable(device_, "vdd"), PowerStep::SupplyVdd)) [[unlikely]] return false;
  if (plan_.vddcx && !ok(resources_->supply_enable(device_, "vddcx"), PowerStep::SupplyVddcx)) [[unlikely]] {
    undo(0, false, false, plan_.vdd);
    return false;
  }
  if (plan_.power_domain && !ok(resources_->power_on(device_, StringView()), PowerStep::PowerDomain)) [[unlikely]] {
    undo(0, false, plan_.vddcx, plan_.vdd);
    return false;
  }
  if (!apply_rate(point)) [[unlikely]] {
    undo(0, plan_.power_domain, plan_.vddcx, plan_.vdd);
    return false;
  }
  // The clocks in binding order; the bus clock is last in the enum.
  for (uint8_t i = 0; i < kClockCount; ++i) {
    if (!plan_.clock[i]) continue;
    if (!ok(resources_->clock_enable(device_, plan_.clock_names[i].view()), PowerStep::Clock)) [[unlikely]] {
      undo(i, plan_.power_domain, plan_.vddcx, plan_.vdd);
      return false;
    }
  }
  vote(point.hertz);
  on_ = true;
  return true;
}

void AdrenoA3xxPower::power_off() {
  if (!on_) return;
  on_ = false;
  if (!resources_) return;
  // The bus clock first, then the others in reverse order (the bus clock is the last entry: the reverse walk takes it first).
  for (uint8_t i = kClockCount; i-- > 0;) {
    if (plan_.clock[i]) (void)resources_->clock_disable(device_, plan_.clock_names[i].view());
  }
  // Old parts misbehave with a zero rate (15.1).
  (void)resources_->clock_set_rate(device_, plan_.clock_names[index_of(Clock::Core)].view(), kParkedCoreHz);
  if (plan_.vddcx) (void)resources_->supply_disable(device_, "vddcx");
  if (plan_.vdd) (void)resources_->supply_disable(device_, "vdd");
  if (plan_.power_domain) (void)resources_->power_off(device_, StringView());
  if (plan_.gfx_mem_path) (void)resources_->set_bandwidth(device_, "gfx-mem", 0, 0);
  if (plan_.ocmem_path) (void)resources_->set_bandwidth(device_, "ocmem", 0, 0);
}

bool AdrenoA3xxPower::set_point(const OperatingPoint& point) {
  if (!on_) [[unlikely]] return false;
  if (!resources_) return true;   // (firmware power: the rate is the firmware's; nothing to switch)
  if (!apply_rate(point)) [[unlikely]] return false;
  vote(point.hertz);
  return true;
}

bool halt_vbif(driver::IRegisterSpace& registers, const ChipConfig& chip, driver::ITimeSource& time) {
  const uint32_t mask = vbif_halt_mask(chip);
  registers.write32(reg::byte(reg::kVbifXinHaltCtrl0), mask);
  const bool halted = registers.poll32(reg::byte(reg::kVbifXinHaltCtrl1), mask, mask, time, kVbifHaltTimeoutUs, kVbifHaltPollUs);
  registers.write32(reg::byte(reg::kVbifXinHaltCtrl0), 0);
  return halted;
}

}  // namespace hardware::adreno_a3xx
