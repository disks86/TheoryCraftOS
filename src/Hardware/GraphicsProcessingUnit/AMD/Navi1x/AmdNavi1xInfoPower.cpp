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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xInfoPower.hpp"

namespace hardware::amd_navi1x {

namespace {

constexpr uint32_t kMhzTo10Khz = 100;

}  // namespace

int AmdNavi1xInfoPower::read_sensor(amd_core::InfoSensor sensor, uint32_t* value) {
  if (!power_.running()) [[unlikely]] return amd_core::info_err::kEinval;
  switch (sensor) {
    case amd_core::InfoSensor::kGpuTemp: {
      uint32_t millidegrees = 0;
      if (power_.read_sensor(amd_fw::MetricsSensor::EdgeTemperature, &millidegrees) != amd_fw::SmuStatus::Ok) [[unlikely]]
        return amd_core::info_err::kEinval;
      *value = millidegrees;
      return 0;
    }
    case amd_core::InfoSensor::kStablePstateSclk:
      if (chip_.chip == Chip::kCyanSkillfish) [[unlikely]] return amd_core::info_err::kEinval;   // no profiles (15.6)
      *value = kStandardGfxClockMhz * kMhzTo10Khz;
      return 0;
    case amd_core::InfoSensor::kStablePstateMclk:
      if (chip_.chip == Chip::kCyanSkillfish) [[unlikely]] return amd_core::info_err::kEinval;
      *value = kStandardMemClockMhz * kMhzTo10Khz;
      return 0;
    case amd_core::InfoSensor::kPeakPstateSclk: {
      const uint32_t mhz = peak_gfx_clock_mhz(chip_, pci_revision_);
      if (mhz == 0) [[unlikely]] return amd_core::info_err::kEinval;
      *value = mhz * kMhzTo10Khz;
      return 0;
    }
    case amd_core::InfoSensor::kPeakPstateMclk: {
      const uint32_t mhz = power_.dpm(DpmClock::kMem).highest();
      if (mhz == 0) [[unlikely]] return amd_core::info_err::kEinval;
      *value = mhz * kMhzTo10Khz;
      return 0;
    }
    default:
      // Current clocks, load, power and voltages: not exposed by the metrics reader (R8).
      return amd_core::info_err::kEinval;
  }
}

bool AmdNavi1xInfoPower::begin_gfx_access() {
  // The power layer sends DisallowGfxOff only while GFXOFF is on; otherwise it only counts the bracket.
  const amd_fw::SmuStatus status = power_.begin_gfx_access();
  return status == amd_fw::SmuStatus::Ok;
}

void AmdNavi1xInfoPower::end_gfx_access() { (void)power_.end_gfx_access(); }

}  // namespace hardware::amd_navi1x
