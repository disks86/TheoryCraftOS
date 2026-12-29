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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRoguePower.hpp"

namespace hardware::pvr_rogue {

using driver::PlatformReferenceKind;
using driver::ResourceStatus;

namespace {
constexpr StringView kDomainNames[kMaxPowerDomains] = {"a", "b", "c", "d", "e"};
constexpr const char* kPowerOnSteps[kMaxPowerDomains] = {"power_on a", "power_on b", "power_on c", "power_on d", "power_on e"};
}  // namespace

const char* power_error_name(PowerError error) {
  switch (error) {
    case PowerError::None: return "none";
    case PowerError::NoCoreClock: return "no core clock";
    case PowerError::TooManyDomains: return "more than five power domains";
    case PowerError::DomainMissing: return "power domains not named a, b, ...";
    case PowerError::ResourceFailed: return "a clock, reset or power domain failed";
  }
  return "unknown";
}

StringView PvrRoguePower::domain_name(uint32_t index) const {
  if (domain_count_ == 1) {
    const driver::PlatformReference* only = device_.reference(PlatformReferenceKind::PowerDomain, StringView());
    return only ? only->name.view() : StringView();
  }
  return index < kMaxPowerDomains ? kDomainNames[index] : StringView();
}

PowerError PvrRoguePower::configure() {
  configured_ = false;
  domain_count_ = device_.reference_count_of(PlatformReferenceKind::PowerDomain);
  if (domain_count_ > kMaxPowerDomains) [[unlikely]] return PowerError::TooManyDomains;
  if (domain_count_ >= 2) {
    for (uint32_t i = 0; i < domain_count_; ++i)
      if (!device_.reference(PlatformReferenceKind::PowerDomain, kDomainNames[i])) [[unlikely]] return PowerError::DomainMissing;
  }
  if (!device_.reference(PlatformReferenceKind::Clock, "core")) [[unlikely]] return PowerError::NoCoreClock;
  has_sys_ = device_.reference(PlatformReferenceKind::Clock, "sys") != nullptr;
  has_mem_ = device_.reference(PlatformReferenceKind::Clock, "mem") != nullptr;
  has_reset_ = device_.reference_count_of(PlatformReferenceKind::Reset) != 0;
  if (resources_ && has_reset_) {
    const ResourceStatus status = resources_->reset_assert(device_, StringView());
    if (status != ResourceStatus::Ok) [[unlikely]] {
      (void)fail("reset_assert", status);
      return PowerError::ResourceFailed;
    }
  }
  configured_ = true;
  return PowerError::None;
}

PowerError PvrRoguePower::power_on() {
  if (!configured_) [[unlikely]] return PowerError::NoCoreClock;
  if (on_) return PowerError::None;
  if (!resources_) {
    on_ = true;   // (taken as on: nothing to switch)
    return PowerError::None;
  }
  driver::IResourceControl& rc = *resources_;
  uint32_t domains_on = 0;
  bool core = false, sys = false, mem = false;
  bool ok = true;
  for (; ok && domains_on < domain_count_; ++domains_on) {
    const ResourceStatus status = rc.power_on(device_, domain_name(domains_on));
    if (status != ResourceStatus::Ok) [[unlikely]] {
      ok = fail(domain_count_ == 1 ? "power_on" : kPowerOnSteps[domains_on], status);
      break;
    }
  }
  if (ok) {
    const ResourceStatus status = rc.clock_enable(device_, "core");
    core = status == ResourceStatus::Ok;
    if (!core) [[unlikely]] ok = fail("clock_enable core", status);
  }
  if (ok && has_sys_) {
    const ResourceStatus status = rc.clock_enable(device_, "sys");
    sys = status == ResourceStatus::Ok;
    if (!sys) [[unlikely]] ok = fail("clock_enable sys", status);
  }
  if (ok && has_mem_) {
    const ResourceStatus status = rc.clock_enable(device_, "mem");
    mem = status == ResourceStatus::Ok;
    if (!mem) [[unlikely]] ok = fail("clock_enable mem", status);
  }
  if (ok) {
    time_.delay_us(kResetHoldUs);   // the reset held for at least 32 GPU clock cycles with the clocks running
    if (has_reset_) {
      const ResourceStatus status = rc.reset_release(device_, StringView());
      if (status != ResourceStatus::Ok) [[unlikely]] ok = fail("reset_release", status);
    }
  }
  if (ok) {
    on_ = true;
    return PowerError::None;
  }
  // Undo in reverse order (the enables are counted by the platform).
  if (mem) (void)rc.clock_disable(device_, "mem");
  if (sys) (void)rc.clock_disable(device_, "sys");
  if (core) (void)rc.clock_disable(device_, "core");
  while (domains_on > 0) {
    --domains_on;
    (void)rc.power_off(device_, domain_name(domains_on));
  }
  return PowerError::ResourceFailed;
}

void PvrRoguePower::power_off() {
  if (!on_) return;
  on_ = false;
  if (!resources_) return;
  driver::IResourceControl& rc = *resources_;
  auto count = [this](ResourceStatus status) { off_failures_ += status != ResourceStatus::Ok; };
  if (has_reset_) count(rc.reset_assert(device_, StringView()));
  if (has_mem_) count(rc.clock_disable(device_, "mem"));
  if (has_sys_) count(rc.clock_disable(device_, "sys"));
  count(rc.clock_disable(device_, "core"));
  for (uint32_t i = domain_count_; i > 0; --i) count(rc.power_off(device_, domain_name(i - 1)));
}

uint64_t PvrRoguePower::core_clock_rate() const { return resources_ ? resources_->clock_rate(device_, "core") : 0; }

PowerError PvrRoguePower::set_core_clock_rate(uint64_t hertz) {
  if (!resources_) [[unlikely]] {
    fail("clock_set_rate core", ResourceStatus::Unsupported);
    return PowerError::ResourceFailed;
  }
  const ResourceStatus status = resources_->clock_set_rate(device_, "core", hertz);
  if (status != ResourceStatus::Ok) [[unlikely]] {
    fail("clock_set_rate core", status);
    return PowerError::ResourceFailed;
  }
  return PowerError::None;
}

}  // namespace hardware::pvr_rogue
