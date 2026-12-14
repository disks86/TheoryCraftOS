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

#include "SystemBattery.hpp"

namespace {
desktop::BatteryChargeLimit describe(hardware::ILaptopChargeLimit& control, const Optional<hardware::ChargeLimitState>& state, const Optional<uint8_t>& known) {
  desktop::BatteryChargeLimit out;
  out.available = true;
  out.takes_percent = control.takes_percent();
  out.minimum = hardware::ILaptopChargeLimit::kMinPercent;
  out.source = control.name();
  if (state) {
    out.known = true;
    out.limited = state->limited;
    out.percent = state->stop_percent ? *state->stop_percent : static_cast<uint8_t>(100);
    if (!out.limited) out.percent = 100;
  } else if (known) {
    out.known = true;   // (a firmware that cannot be asked: what was set)
    out.limited = *known < 100;
    out.percent = *known;
  }
  return out;
}
}  // namespace

bool SystemBattery::restore() {
  if (!control_) return false;
  const Optional<uint8_t> saved = store_.load();
  if (!saved) return false;
  kernel::ScopedMutex guard(mutex_);
  if (!control_->set_limit(*saved)) [[unlikely]] return false;
  known_ = *saved;
  return true;
}

desktop::TaskBattery SystemBattery::status() {
  if (!reader_) return desktop::TaskBattery();
  return reader_(reader_context_);
}

desktop::BatteryChargeLimit SystemBattery::charge_limit() {
  if (!control_) return desktop::BatteryChargeLimit();
  kernel::ScopedMutex guard(mutex_);
  const Optional<hardware::ChargeLimitState> state = control_->state();
  return describe(*control_, state, known_);
}

bool SystemBattery::set_charge_limit(uint8_t percent) {
  if (!control_ || percent < hardware::ILaptopChargeLimit::kMinPercent || percent > 100) [[unlikely]] return false;
  {
    kernel::ScopedMutex guard(mutex_);
    if (!control_->set_limit(percent)) [[unlikely]] return false;
    known_ = percent;
  }
  (void)store_.store(percent);   // (the firmware has it either way; a store that failed only loses it at the next start)
  return true;
}
