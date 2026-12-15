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

#include "Desktop/BatteryStatus.hpp"
#include "Desktop/Format.hpp"

namespace desktop {

bool battery_charge_text(const TaskBattery& battery, String* out) {
  out->clear();
  if (!battery.present || battery.percent < 0) return true;
  String level(out->allocator());
  if (!level.append_uint(static_cast<uint64_t>(battery.percent > 100 ? 100 : battery.percent))) [[unlikely]] return false;
  const char* pattern = battery.state == ChargeState::Charging      ? "%1% - Charging"
                        : battery.state == ChargeState::Discharging ? "%1% - Discharging"
                        : battery.state == ChargeState::Full        ? "%1% - Full"
                        : battery.state == ChargeState::NotCharging ? "%1% - Not charging"
                                                                    : "%1%";
  return format_message(out, pattern, level.view());
}

}  // namespace desktop
