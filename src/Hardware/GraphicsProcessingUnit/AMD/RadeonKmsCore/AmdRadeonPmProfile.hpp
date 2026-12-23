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

// The power profiles of the "profile" power-management method (docs/Hardware/AMD/RadeonKmsCore.md 15.2): the per-family profile tables
// built from the BIOS power states, and which entry applies for the user's profile, the power source and the number of active CRTCs.
// Pure functions: the clock change itself is the family's (15.2 "Changing clocks").
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_radeon {

enum class PmStateType : uint8_t { Default, Battery, Performance, Other };
// One BIOS power state, as the family's power-table parser found it.
struct PmPowerState {
  PmStateType type = PmStateType::Other;
  uint32_t clock_modes = 1;
};

// The seven profiles (the driver's PM_PROFILE_*_IDX order).
enum class PmProfileIndex : uint8_t { Default, LowSh, MidSh, HighSh, LowMh, MidMh, HighMh };
inline constexpr uint32_t kPmProfileCount = 7;

// A profile: the power state and clock mode with displays on, and with all CRTCs off.
struct PmProfileEntry {
  uint32_t on_state = 0, on_mode = 0;
  uint32_t off_state = 0, off_mode = 0;
};
struct PmProfiles {
  PmProfileEntry entries[kPmProfileCount];
  const PmProfileEntry& operator[](PmProfileIndex i) const { return entries[static_cast<uint32_t>(i)]; }
};

// Which init_profile table a family uses.
enum class PmProfileTable : uint8_t { R100, R420, Rs780, R600, Btc, Sumo };
PmProfileTable pm_profile_table(const AmdRadeonChip& chip);

// The n-th state of `type` (B(n), P(n)), or the default state when there is none.
uint32_t pm_state_of_type(ArrayView<const PmPowerState> states, PmStateType type, uint32_t instance, uint32_t default_state);

// 15.2: the profile table for the chip and its power states. False when there are no states or the default index is outside them.
// A state the table names but the BIOS lacks becomes the default state, and a clock mode past the state's last becomes its last.
[[nodiscard]] bool pm_init_profiles(const AmdRadeonChip& chip, ArrayView<const PmPowerState> states, uint32_t default_state,
                                    PmProfiles* out);

// The user's choice (sysfs power_profile).
enum class PmProfileChoice : uint8_t { Default, Auto, Low, Mid, High };
// "auto" is high on mains power and mid on battery; single head (SH) with at most one active CRTC, multi head (MH) with more.
PmProfileIndex pm_profile_index(PmProfileChoice choice, bool on_ac, uint32_t active_crtcs);
// The state and clock mode to run: the "displays off" pair with no active CRTC.
void pm_profile_target(const PmProfiles& profiles, PmProfileIndex index, uint32_t active_crtcs, uint32_t* state, uint32_t* mode);

// 15.3: the hwmon fan PWM value (0 to 255) of the family's fan speed in percent (percent * 255 / 100; above 100 reads as 100).
uint32_t fan_pwm_from_percent(uint32_t percent);
// 15.3: the fan speed in percent for a hwmon PWM value (value * 100 / 255). False for a value above 255, which hwmon cannot express.
[[nodiscard]] bool fan_percent_from_pwm(uint32_t pwm, uint32_t* percent);

}  // namespace hardware::amd_radeon
