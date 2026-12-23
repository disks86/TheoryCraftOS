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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardPlatform.hpp"

namespace hardware::mali_midgard {

using driver::PlatformReferenceKind;
using driver::ResourceStatus;

MaliMidgardPlatform::MaliMidgardPlatform(driver::IResourceControl* resources, const driver::PlatformDevice& device)
    : resources_(resources), device_(device) {
  // The panfrost order (7 step 1): power domains, resets, the core clock (the node's first clock), "bus", "bus_ace", the "mali" supply.
  for (const driver::PlatformReference& r : device_.reference_view()) {
    if (r.kind == PlatformReferenceKind::PowerDomain) add(StepKind::kPowerDomain, r.name.view());
  }
  for (const driver::PlatformReference& r : device_.reference_view()) {
    if (r.kind == PlatformReferenceKind::Reset) add(StepKind::kReset, r.name.view());
  }
  const driver::PlatformReference* core = nullptr;
  for (const driver::PlatformReference& r : device_.reference_view()) {
    if (r.kind != PlatformReferenceKind::Clock || r.name.equals("bus") || r.name.equals("bus_ace")) continue;
    core = &r;
    break;
  }
  if (core) add(StepKind::kCoreClock, core->name.view());
  if (device_.reference(PlatformReferenceKind::Clock, "bus")) add(StepKind::kBusClock, "bus");
  if (device_.reference(PlatformReferenceKind::Clock, "bus_ace")) add(StepKind::kBusAceClock, "bus_ace");
  if (device_.reference(PlatformReferenceKind::Supply, "mali")) add(StepKind::kSupply, "mali");
}

void MaliMidgardPlatform::add(StepKind kind, StringView name) {
  for (uint32_t i = 0; i < step_count_; ++i) {
    if (steps_[i].kind == kind && steps_[i].name.view().equals(name)) return;   // (two unnamed resets are one call)
  }
  if (step_count_ >= kMaxSteps) [[unlikely]] return;
  steps_[step_count_].kind = kind;
  steps_[step_count_].name = FixedString<24>(name);
  ++step_count_;
}

const char* MaliMidgardPlatform::text_of(StepKind kind) {
  switch (kind) {
    case StepKind::kPowerDomain: return "power domain failed";
    case StepKind::kReset: return "reset release failed";
    case StepKind::kCoreClock: return "core clock failed";
    case StepKind::kBusClock: return "bus clock failed";
    case StepKind::kBusAceClock: return "bus_ace clock failed";
    case StepKind::kSupply: return "mali supply failed";
  }
  return "resource failed";
}

ResourceStatus MaliMidgardPlatform::switch_on(const Step& step) {
  const StringView name = step.name.view();
  switch (step.kind) {
    case StepKind::kPowerDomain: return resources_->power_on(device_, name);
    case StepKind::kReset: return resources_->reset_release(device_, name);
    case StepKind::kCoreClock:
    case StepKind::kBusClock:
    case StepKind::kBusAceClock: return resources_->clock_enable(device_, name);
    case StepKind::kSupply: return resources_->supply_enable(device_, name);
  }
  return ResourceStatus::Failed;
}

void MaliMidgardPlatform::switch_off(const Step& step) {
  const StringView name = step.name.view();
  // (Undoing is best effort: a failure to switch something off leaves it on, which is safe for the GPU.)
  switch (step.kind) {
    case StepKind::kPowerDomain: (void)resources_->power_off(device_, name); return;
    case StepKind::kReset: (void)resources_->reset_assert(device_, name); return;
    case StepKind::kCoreClock:
    case StepKind::kBusClock:
    case StepKind::kBusAceClock: (void)resources_->clock_disable(device_, name); return;
    case StepKind::kSupply: (void)resources_->supply_disable(device_, name); return;
  }
}

ResourceStatus MaliMidgardPlatform::power_up() {
  if (powered_) return ResourceStatus::Ok;
  failure_ = nullptr;
  for (uint32_t i = 0; i < step_count_; ++i) {
    Step& step = steps_[i];
    step.done = false;
    step.firmware_owned = resources_ == nullptr;
    if (!resources_) continue;   // no platform control at all: everything is as the firmware left it
    const ResourceStatus status = switch_on(step);
    if (status == ResourceStatus::Ok) {
      step.done = true;
      continue;
    }
    if (status == ResourceStatus::Unsupported) {
      step.firmware_owned = true;
      continue;
    }
    // A real failure: undo in reverse order (enables are counted).
    failure_ = text_of(step.kind);
    for (uint32_t j = i; j-- > 0;) {
      if (steps_[j].done) switch_off(steps_[j]);
      steps_[j].done = false;
    }
    return status;
  }
  powered_ = true;
  domain_off_ = false;
  return ResourceStatus::Ok;
}

void MaliMidgardPlatform::power_down() {
  if (!powered_) return;
  for (uint32_t i = step_count_; i-- > 0;) {
    Step& step = steps_[i];
    if (step.done && !(step.kind == StepKind::kPowerDomain && domain_off_)) switch_off(step);
    step.done = false;
  }
  powered_ = false;
  domain_off_ = false;
}

void MaliMidgardPlatform::runtime_suspend() {
  if (!powered_ || domain_off_) return;
  for (uint32_t i = step_count_; i-- > 0;) {
    if (steps_[i].kind == StepKind::kPowerDomain && steps_[i].done) switch_off(steps_[i]);
  }
  domain_off_ = true;
}

ResourceStatus MaliMidgardPlatform::runtime_resume() {
  if (!powered_ || !domain_off_) return ResourceStatus::Ok;
  for (uint32_t i = 0; i < step_count_; ++i) {
    if (steps_[i].kind != StepKind::kPowerDomain || !steps_[i].done) continue;
    const ResourceStatus status = switch_on(steps_[i]);
    if (status != ResourceStatus::Ok) [[unlikely]] {
      failure_ = text_of(StepKind::kPowerDomain);
      // The domains turned on again here go off again, so the device stays in its suspended state.
      for (uint32_t j = i; j-- > 0;) {
        if (steps_[j].kind == StepKind::kPowerDomain && steps_[j].done) switch_off(steps_[j]);
      }
      return status;
    }
  }
  domain_off_ = false;
  return ResourceStatus::Ok;
}

bool MaliMidgardPlatform::firmware_owned() const {
  for (uint32_t i = 0; i < step_count_; ++i) {
    if (steps_[i].firmware_owned) return true;
  }
  return false;
}

}  // namespace hardware::mali_midgard
