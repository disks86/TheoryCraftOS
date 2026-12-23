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
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuThermal.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFuses.hpp"

namespace hardware::adreno_gmu {
namespace {

// KGSL's values for gen8_0_x and gen8_2_x (Hfi.md section 8): Tj 90.0 C, trigger 113.0 / 1.0 C, margins 3.0 / 2.0 C, 250 us, 50/37/20 %.
constexpr ThermalProfile profile(uint8_t per_slice) {
  return ThermalProfile{1, 1, 900, 1130, 10, 30, 20, 250, 3, {50, 37, 20}, per_slice, 2};
}
constexpr ThermalProfile kA830Profile = profile(2);
constexpr ThermalProfile kA840Profile = profile(3);

}  // namespace

const ThermalProfile* kgsl_thermal_profile(const ChipInfo& chip) {
  switch (chip.chip) {
    case Chip::A830: return &kA830Profile;
    case Chip::A840: return &kA840Profile;
    default: return nullptr;
  }
}

Optional<uint32_t> thermal_sensor_mask(const ThermalProfile& profile, uint32_t enabled_slices) {
  if (profile.level_count > ThermalProfile::kMaxLevels) [[unlikely]] return {};
  // Both factors are at most 255 and the slice count at most 32 (a 32-bit mask), so the products cannot wrap.
  if (enabled_slices > 32) [[unlikely]] return {};
  const uint32_t sensors = uint32_t{profile.sensors_per_slice} * enabled_slices + profile.sensors_unslice;
  if (sensors >= 32) [[unlikely]] return {};
  return (1u << sensors) - 1;
}

bool build_thermal_table(const ThermalProfile& profile, uint32_t enabled_slices, HfiPayload* out) {
  out->clear();
  const Optional<uint32_t> mask = thermal_sensor_mask(profile, enabled_slices);
  if (!mask.has_value()) [[unlikely]] return false;
  const uint32_t words[kThermalTableDwords] = {
      kThermalTableVersion,
      uint32_t{profile.feature_enable} | (uint32_t{profile.feature_revision} << 16),
      mask.value(),
      profile.junction_limit,
      0, 0,   // skin sensor address and limit: unused
      1,      // one sensor configuration
      profile.trigger_upper, profile.trigger_lower, profile.margin_upper, profile.margin_lower,
      profile.throttle_hysteresis_us,
      profile.level_count,
      profile.level[0], profile.level[1], profile.level[2],
  };
  for (uint32_t word : words) {
    if (!out->push(word)) [[unlikely]] return false;
  }
  return true;
}

ThermalReport send_thermal_mitigation(AdrenoGmuHfiChannel& channel, const ChipInfo& chip, uint32_t slice_mask) {
  ThermalReport report;
  const ThermalProfile* profile = kgsl_thermal_profile(chip);
  if (!profile) return report;
  const uint32_t slices = static_cast<uint32_t>(__builtin_popcount(slice_mask));
  HfiPayload table;
  if (!build_thermal_table(*profile, slices, &table)) [[unlikely]] {
    report.result = HfiResult::BadMessage;
    report.failed_message = kHfiThermTable;
    return report;
  }
  report.sensor_mask = table.word[2];
  HfiPayload feature;
  if (!build_feature_ctrl(kFeatureThermal, 1, 0, &feature)) [[unlikely]] {
    report.result = HfiResult::BadMessage;
    report.failed_message = kHfiFeatureCtrl;
    return report;
  }
  report.result = channel.send(kHfiFeatureCtrl, feature);
  if (report.result != HfiResult::Ok) [[unlikely]] {
    report.failed_message = kHfiFeatureCtrl;
    return report;
  }
  report.result = channel.send(kHfiThermTable, table);
  if (report.result != HfiResult::Ok) [[unlikely]] {
    report.failed_message = kHfiThermTable;
    return report;
  }
  report.sent = true;
  return report;
}

uint32_t tsense_period_request(bool default_period) {
  return kGpuInitTsenseEnable | (default_period ? 0u : kGpuInitTsenseMeasureDefaultDisable);
}

SecureStatus set_tsense_period(IAdrenoGmuSecureWorld* secure, bool default_period) {
  if (!secure || !secure->present()) [[unlikely]] return SecureStatus::NotSupported;
  return secure->gpu_init_registers(tsense_period_request(default_period));
}

}  // namespace hardware::adreno_gmu
