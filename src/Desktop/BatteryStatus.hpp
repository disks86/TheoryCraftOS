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

// The battery as the desktop sees it: its charge (TaskBattery, also the computer manager's Performance tab) and its charge limit, which the
// firmware of some laptops has (a ThinkPad, an IdeaPad, an ASUS, a Framework, the Steam Deck). The desktop knows nothing about the firmware:
// whoever builds the system hands it an IBatterySettings (SystemBattery, in the real system), which also keeps the limit in the system
// settings so that it is given to the firmware again at the next start.
#pragma once
#include <stdint.h>
#include "Utility/String.hpp"

namespace desktop {

enum class ChargeState : uint8_t { Unknown, Charging, Discharging, Full, NotCharging };

// The battery, if the machine has one.
struct TaskBattery {
  bool present = false;
  int32_t percent = -1;                  // 0-100, -1 unknown
  ChargeState state = ChargeState::Unknown;
};

// What the firmware's charge limit is and can do.
struct BatteryChargeLimit {
  bool available = false;       // the firmware has a charge limit
  bool takes_percent = false;   // it stops at a percentage; otherwise it is on or off and the firmware picks the level
  uint8_t minimum = 20;         // the lowest percentage it takes (takes_percent)
  bool known = false;           // the setting now could be read (or was set since the start)
  bool limited = false;         // charging stops before full (known)
  uint8_t percent = 100;        // where (known, limited, takes_percent)
  const char* source = "";      // whose firmware: "ThinkPad", "Framework", ... (static text)
};

// "85% - Charging": the charge and what the battery is doing (empty `out` when the charge is not known or there is no battery). False if memory
// ran out.
bool battery_charge_text(const TaskBattery& battery, String* out);

class IBatterySettings {
 public:
  // Reads the battery now (a few reads of the embedded controller: not on a path that must be quick).
  virtual TaskBattery status() = 0;
  virtual BatteryChargeLimit charge_limit() = 0;
  // Stops charging at `percent` (BatteryChargeLimit::minimum..100; 100 removes the limit; a firmware without percentages turns its limit on
  // for any value below 100) and keeps it for the next start. False when there is no limit, the value is out of range, or the firmware
  // did not take it.
  [[nodiscard]] virtual bool set_charge_limit(uint8_t percent) = 0;

 protected:
  constexpr IBatterySettings() = default;
  ~IBatterySettings() = default;
};

}  // namespace desktop
