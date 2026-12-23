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
// KGSL's GMU thermal mitigation (docs/Hardware/Qualcomm/AdrenoGmu.Hfi.md section 8, AdrenoGmu.md section 15.9): the junction-temperature profile
// of the A830 and A840, the THERM_TBL message (id 9) with its sensor mask, the FEATURE_CTRL(THERMAL) that precedes it, and the secure-world
// request that switches the temperature sensors between their default and their long measurement period.
//
// Linux sends none of this. The GMU instance sends the table when it follows KGSL and the platform enables GMU thermal mitigation, after HFI is
// up (HWSCHED start, Hfi.md 9.1 step 6, or after the startup sequence of section 10.11). Not locked: the GMU instance serializes the channel.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfiChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSecureWorld.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_gmu {

// The thermal profile (Hfi.md section 8). Temperatures in deci-degrees C, the hysteresis in microseconds, levels in percent of the clock.
struct ThermalProfile {
  static constexpr uint32_t kMaxLevels = 3;
  uint16_t feature_enable;
  uint16_t feature_revision;
  uint32_t junction_limit;
  uint32_t trigger_upper, trigger_lower, margin_upper, margin_lower;
  uint32_t throttle_hysteresis_us;
  uint32_t level_count;
  uint32_t level[kMaxLevels];
  // Temperature sensors: per enabled slice, and in the unslice.
  uint8_t sensors_per_slice;
  uint8_t sensors_unslice;
};

// KGSL's profile for the chip: A830 (gen8_0_x: 2 sensors per slice) and A840 (gen8_2_x: 3 per slice), both with 2 in the unslice; null for every
// other chip (KGSL enables GMU thermal mitigation on no other chip the catalog has).
const ThermalProfile* kgsl_thermal_profile(const ChipInfo& chip);

// The THERM_TBL message version.
inline constexpr uint32_t kThermalTableVersion = 1;
// The payload has the version and 15 profile dwords.
inline constexpr uint32_t kThermalTableDwords = 16;

// The sensor enable mask `(1 << n) - 1`, n = sensors per slice x enabled slices + sensors in the unslice. Empty when n is 32 or more (the mask
// cannot hold it; KGSL refuses the table), or when the profile has more levels than the message holds.
[[nodiscard]] Optional<uint32_t> thermal_sensor_mask(const ThermalProfile& profile, uint32_t enabled_slices);
// THERM_TBL (message 9): version 1, then dwords 0-14 of the profile (Hfi.md section 8). False when thermal_sensor_mask() is empty.
[[nodiscard]] bool build_thermal_table(const ThermalProfile& profile, uint32_t enabled_slices, HfiPayload* out);

struct ThermalReport {
  HfiResult result = HfiResult::Ok;
  bool sent = false;                        // the feature and the table were acknowledged
  uint32_t failed_message = 0xffffffffu;    // kHfiFeatureCtrl or kHfiThermTable when one failed
  uint32_t sensor_mask = 0;
};
// FEATURE_CTRL(THERMAL, 1, 0), then THERM_TBL, each waiting for its acknowledgement. `slice_mask` is the A8xx slice mask (read_slice_mask()); its
// population count is the number of enabled slices. A chip without a profile sends nothing (result Ok, sent false); a sensor count the mask
// cannot hold is BadMessage before anything is sent.
[[nodiscard]] ThermalReport send_thermal_mitigation(AdrenoGmuHfiChannel& channel, const ChipInfo& chip, uint32_t slice_mask);

// The temperature-sensor period request for chips with a dynamic sensor period (section 15.9): TSENSE_EN | TSENSE_MEASURE_DEFAULT_DISABLE asks
// the secure world for the long measurement period, TSENSE_EN alone restores the default.
uint32_t tsense_period_request(bool default_period);
// Sends that request. NotSupported without a secure world (the period cannot be changed by the host).
[[nodiscard]] SecureStatus set_tsense_period(IAdrenoGmuSecureWorld* secure, bool default_period);

}  // namespace hardware::adreno_gmu
