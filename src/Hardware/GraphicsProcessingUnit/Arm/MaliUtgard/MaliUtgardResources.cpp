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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardResources.hpp"

namespace hardware::mali_utgard {

using driver::PlatformReferenceKind;
using driver::ResourceStatus;

void MaliUtgardResources::configure(driver::IResourceControl* resources, const driver::PlatformDevice& device) {
  resources_ = resources;
  device_ = &device;
  has_domain_ = device.reference(PlatformReferenceKind::PowerDomain, "") != nullptr;
  has_bus_ = device.reference(PlatformReferenceKind::Clock, "bus") != nullptr;
  has_core_ = device.reference(PlatformReferenceKind::Clock, "core") != nullptr;
  has_supply_ = device.reference(PlatformReferenceKind::Supply, "mali") != nullptr;
  reset_count_ = 0;
  resets_truncated_ = false;
  bool unnamed = false;
  for (const driver::PlatformReference& reference : device.reference_view()) {
    if (reference.kind != PlatformReferenceKind::Reset) continue;
    const StringView name = reference.name.view();
    // The interface addresses a reset by its name: several unnamed lines, or the same name twice, are one line to it.
    bool seen = name.empty() && unnamed;
    for (uint32_t i = 0; i < reset_count_ && !seen; ++i) seen = reset_names_[i].equals(name);
    if (seen || reset_count_ == kMaxResets) {
      resets_truncated_ = true;
      continue;
    }
    unnamed |= name.empty();
    reset_names_[reset_count_++] = name;
  }
  up_ = false;
  assumed_ = 0;
  failed_step_ = "";
}

template <class Call>
ResourceStatus MaliUtgardResources::take(bool referenced, bool required, uint32_t assumed_bit, const char* step, Taken* taken, Call call) {
  *taken = Taken::No;
  if (!referenced) {
    if (!required) return ResourceStatus::Ok;
    failed_step_ = step;
    return ResourceStatus::NotFound;   // the binding requires it (4.3)
  }
  const ResourceStatus status = call();
  if (status == ResourceStatus::Ok) {
    *taken = Taken::Yes;
    return status;
  }
  if (status == ResourceStatus::Unsupported || status == ResourceStatus::NotFound) {
    // The node names it but the platform cannot switch it: as the firmware left it.
    *taken = Taken::Assumed;
    assumed_ |= assumed_bit;
    return ResourceStatus::Ok;
  }
  failed_step_ = step;
  return status;
}

ResourceStatus MaliUtgardResources::power_up() {
  if (up_) return ResourceStatus::Ok;
  failed_step_ = "";
  if (!device_) [[unlikely]] {
    failed_step_ = "no device";
    return ResourceStatus::NotFound;
  }
  if (!resources_) {
    assumed_ = kDomain | kBusClock | kCoreClock | kResets | kSupply;
    up_ = true;
    return ResourceStatus::Ok;
  }
  driver::IResourceControl& r = *resources_;
  const driver::PlatformDevice& d = *device_;
  ResourceStatus status = take(has_domain_, false, kDomain, "power domain", &domain_, [&] { return r.power_on(d, ""); });
  if (status == ResourceStatus::Ok) status = take(has_bus_, true, kBusClock, "clock bus", &bus_, [&] { return r.clock_enable(d, "bus"); });
  if (status == ResourceStatus::Ok) status = take(has_core_, true, kCoreClock, "clock core", &core_, [&] { return r.clock_enable(d, "core"); });
  for (uint32_t i = 0; i < reset_count_ && status == ResourceStatus::Ok; ++i)
    status = take(true, false, kResets, "reset", &resets_[i], [&] { return r.reset_release(d, reset_names_[i]); });
  if (status == ResourceStatus::Ok) status = take(has_supply_, false, kSupply, "supply mali", &supply_, [&] { return r.supply_enable(d, "mali"); });
  if (status != ResourceStatus::Ok) [[unlikely]] {
    undo();
    return status;
  }
  up_ = true;
  return ResourceStatus::Ok;
}

void MaliUtgardResources::undo() {
  if (!resources_ || !device_) return;
  driver::IResourceControl& r = *resources_;
  const driver::PlatformDevice& d = *device_;
  // (Failures on the way down are not recoverable here; every step is attempted.)
  if (supply_ == Taken::Yes) (void)r.supply_disable(d, "mali");
  for (uint32_t i = reset_count_; i-- > 0;)
    if (resets_[i] == Taken::Yes) (void)r.reset_assert(d, reset_names_[i]);
  if (core_ == Taken::Yes) (void)r.clock_disable(d, "core");
  if (bus_ == Taken::Yes) (void)r.clock_disable(d, "bus");
  if (domain_ == Taken::Yes) (void)r.power_off(d, "");
  supply_ = core_ = bus_ = domain_ = Taken::No;
  for (Taken& reset : resets_) reset = Taken::No;
}

void MaliUtgardResources::power_down() {
  if (!up_) return;
  undo();
  up_ = false;
}

}  // namespace hardware::mali_utgard
