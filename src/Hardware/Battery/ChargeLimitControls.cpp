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

#include "Hardware/Battery/ChargeLimitControls.hpp"

namespace hardware {

namespace {
// A limit of `percent` (0 or 100: none, as both ECs report "off").
ChargeLimitState limit_at(uint32_t percent) {
  ChargeLimitState s;
  s.limited = percent > 0 && percent < 100;
  s.stop_percent = static_cast<uint8_t>(s.limited ? percent : 100);
  return s;
}
}  // namespace

Optional<ChargeLimitState> FrameworkChargeLimitControl::state() {
  const Optional<FrameworkChargeLimit> limit = stack_.charge_limit();
  if (!limit) [[unlikely]] return {};
  return limit_at(limit->max_percent);
}

bool FrameworkChargeLimitControl::set_limit(uint8_t max_percent) {
  if (max_percent < kMinPercent || max_percent > 100) [[unlikely]] return false;
  FrameworkEc* ec = stack_.framework();
  return ec && ec->set_charge_limit(max_percent);
}

Optional<ChargeLimitState> SteamDeckChargeLimitControl::state() {
  const Optional<uint32_t> limit = deck_.charge_limit_percent();
  if (!limit) [[unlikely]] return {};
  return limit_at(*limit);
}

bool SteamDeckChargeLimitControl::set_limit(uint8_t max_percent) {
  if (max_percent < kMinPercent || max_percent > 100) [[unlikely]] return false;
  return deck_.set_charge_limit_percent(max_percent);
}

}  // namespace hardware
