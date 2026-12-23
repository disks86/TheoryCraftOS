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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcPower.hpp"

namespace hardware::viv_gc {

using driver::PlatformReferenceKind;
using driver::ResourceStatus;

namespace {
constexpr const char* kClockSteps[VivGcPower::kClockCount] = {"clock reg", "clock bus", "clock core", "clock shader"};
constexpr uint64_t kResetSettleUs = 1;   // section 4: at least 32 core cycles before, 128 after
}  // namespace

ResourceStatus VivGcPower::power_up() {
  failed_step_ = nullptr;
  if (powered_) return ResourceStatus::Ok;
  if (!resources_) {
    // Nothing can be switched on this platform: the core runs as the firmware left it (or does not answer, which identification sees).
    note_ = "clocks and power as the firmware left them (no resource control)";
    powered_ = true;
    return ResourceStatus::Ok;
  }
  note_ = nullptr;

  bool domain_on = false;
  if (device_.reference(PlatformReferenceKind::PowerDomain, "")) {
    const ResourceStatus status = resources_->power_on(device_, "");
    if (status != ResourceStatus::Ok) [[unlikely]] {
      failed_step_ = "power domain";
      return status;
    }
    domain_on = true;
  }

  uint32_t clocks_on = 0;
  for (uint32_t clock = 0; clock < kClockCount; ++clock) {
    if (!clock_listed(static_cast<Clock>(clock))) {
      if (clock == kCore) [[unlikely]] {   // the one clock the binding requires
        failed_step_ = "no core clock in the device tree";
        undo(clocks_on, domain_on);
        return ResourceStatus::NotFound;
      }
      continue;
    }
    const ResourceStatus status = resources_->clock_enable(device_, kClockNames[clock]);
    if (status == ResourceStatus::Unsupported) {
      note_ = "a clock is left as the firmware set it";   // the platform cannot switch it (section 12 of the driver contract: no SCMI)
      continue;
    }
    if (status != ResourceStatus::Ok) [[unlikely]] {
      failed_step_ = kClockSteps[clock];
      undo(clocks_on, domain_on);
      return status;
    }
    clocks_on |= 1u << clock;
  }

  if (const driver::PlatformReference* reset = device_.reference(PlatformReferenceKind::Reset, "")) {
    time_.delay_us(kResetSettleUs);
    const ResourceStatus status = resources_->reset_release(device_, reset->name.view());
    if (status != ResourceStatus::Ok) [[unlikely]] {
      failed_step_ = "reset release";
      undo(clocks_on, domain_on);
      return status;
    }
    reset_held_ = true;
    time_.delay_us(kResetSettleUs);
  }

  if (!rates_taken_) {
    base_rate_[kCore] = clock_listed(kCore) ? resources_->clock_rate(device_, kClockNames[kCore]) : 0;
    base_rate_[kShader] = clock_listed(kShader) ? resources_->clock_rate(device_, kClockNames[kShader]) : 0;
    rates_taken_ = true;
  }
  clocks_on_ = static_cast<uint8_t>(clocks_on);
  domain_on_ = domain_on;
  powered_ = true;
  return ResourceStatus::Ok;
}

void VivGcPower::undo(uint32_t clocks_on, bool domain_on) {
  if (!resources_) return;
  for (uint32_t clock = kClockCount; clock-- > 0;) {
    if (clocks_on & (1u << clock)) (void)resources_->clock_disable(device_, kClockNames[clock]);
  }
  if (domain_on) (void)resources_->power_off(device_, "");
}

void VivGcPower::power_down() {
  if (!powered_) return;
  powered_ = false;
  if (!resources_) return;
  if (reset_held_) {
    const driver::PlatformReference* reset = device_.reference(PlatformReferenceKind::Reset, "");
    if (reset) (void)resources_->reset_assert(device_, reset->name.view());   // (a failure leaves the line released: nothing else to do)
    reset_held_ = false;
  }
  undo(clocks_on_, domain_on_);
  clocks_on_ = 0;
  domain_on_ = false;
}

ResourceStatus VivGcPower::set_scaled_rates(uint32_t freq_scale) {
  if (!resources_) [[unlikely]] return ResourceStatus::Unsupported;
  if (freq_scale > 6) [[unlikely]] return ResourceStatus::Failed;
  static constexpr Clock kScaled[] = {kCore, kShader};
  for (Clock clock : kScaled) {
    if (!clock_listed(clock) || base_rate_[clock] == 0) continue;
    const ResourceStatus status = resources_->clock_set_rate(device_, kClockNames[clock], base_rate_[clock] >> freq_scale);
    if (status != ResourceStatus::Ok) [[unlikely]] return status;
  }
  return ResourceStatus::Ok;
}

}  // namespace hardware::viv_gc
