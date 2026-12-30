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

// What the INFO query's SENSOR and the device-information clocks read from the running DPM (docs/Hardware/AMD/SouthernSeaIslands.md
// 15.4, the dpm / SENSOR row of the status file): whether DPM runs, the clocks of the level the SMC runs now, and the temperature. Every
// call may come from any thread; implementations take their own locks.
#pragma once
#include <stdint.h>

namespace hardware::amd_si {

class IAmdSiDpmSensors {
 public:
  virtual ~IAmdSiDpmSensors() = default;
  virtual bool dpm_running() = 0;
  // The engine and memory clock (10 kHz) of the level the SMC reports as current; 0 for both when it names a level the state does not
  // have (the reference drivers' answer). False while DPM is off.
  [[nodiscard]] virtual bool current_clocks(uint32_t* sclk_10khz, uint32_t* mclk_10khz) = 0;
  // The GPU temperature (millidegrees C). False when it cannot be read; the INFO query reports a negative one as 0.
  [[nodiscard]] virtual bool temperature(int32_t* millicelsius) = 0;
};

}  // namespace hardware::amd_si
