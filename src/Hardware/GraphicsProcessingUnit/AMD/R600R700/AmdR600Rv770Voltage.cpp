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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Rv770Voltage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600PowerStates.hpp"

namespace hardware::amd_r600 {

AmdR600Rv770VoltageStatus AmdR600Rv770Voltages::build_vddc(IAmdR600DpmBios& bios) {
  vddc_count_ = 0;
  vddc_mask_ = 0;
  voltage_control_ = false;
  uint16_t min = 0, max = 0, step = 0;
  if (!bios.voltage_range(AmdR600VoltageType::Vddc, &min, &max) || !bios.voltage_step(AmdR600VoltageType::Vddc, &step)) [[unlikely]] {
    return AmdR600Rv770VoltageStatus::NoRange;
  }
  if (step == 0 || max < min) [[unlikely]] return AmdR600Rv770VoltageStatus::NoRange;
  const uint32_t steps = (uint32_t{max} - min) / step + 1;
  if (steps > kRv770MaxVddcEntries) [[unlikely]] return AmdR600Rv770VoltageStatus::TooManySteps;
  AmdR600Rv770VddcEntry table[kRv770MaxVddcEntries];
  uint32_t mask = 0;
  uint8_t index = 0;
  for (uint32_t i = 0; i < steps; ++i) {
    AmdR600Rv770VddcEntry& e = table[i];
    e.vddc = static_cast<uint16_t>(min + i * step);
    AmdR600VoltageGpio gpio;
    if (!bios.voltage_gpio(AmdR600VoltageType::Vddc, e.vddc, &gpio)) [[unlikely]] return AmdR600Rv770VoltageStatus::NoGpio;
    e.low_smio = static_cast<uint32_t>(gpio.value & gpio.mask);
    e.high_smio = 0;
    mask = static_cast<uint32_t>(gpio.mask);
    if (i > 0) index = static_cast<uint8_t>(index + (e.low_smio != table[i - 1].low_smio || e.high_smio != table[i - 1].high_smio));
    e.index = index;
  }
  for (uint32_t i = 0; i < steps; ++i) vddc_table_[i] = table[i];
  vddc_count_ = steps;
  vddc_mask_ = mask;
  voltage_control_ = true;
  return AmdR600Rv770VoltageStatus::Ok;
}

AmdR600Rv770VoltageStatus AmdR600Rv770Voltages::build_mvdd(IAmdR600DpmBios& bios, bool gddr3) {
  mvdd_control_ = false;
  mvdd_mask_ = 0;
  mvdd_low_smio_[0] = mvdd_low_smio_[1] = 0;
  if (!gddr3) return AmdR600Rv770VoltageStatus::Ok;
  AmdR600VoltageGpio high, low;
  // No pins for either value: NoGpio, and MVDD stays uncontrolled (the caller may go on; every level then asks for MVDD high).
  if (!bios.voltage_gpio(AmdR600VoltageType::Mvddc, kMvddHighValue, &high) || !bios.voltage_gpio(AmdR600VoltageType::Mvddc, kMvddLowValue, &low))
      [[unlikely]] {
    return AmdR600Rv770VoltageStatus::NoGpio;
  }
  mvdd_mask_ = static_cast<uint32_t>(high.mask);
  mvdd_low_smio_[kMvddHighIndex] = static_cast<uint32_t>(high.value & high.mask);
  mvdd_low_smio_[kMvddLowIndex] = static_cast<uint32_t>(low.value & low.mask);
  mvdd_control_ = true;
  return AmdR600Rv770VoltageStatus::Ok;
}

AmdR600Rv770VoltageStatus AmdR600Rv770Voltages::vddc(uint16_t mv, AmdR600SmcVoltage* out) const {
  *out = AmdR600SmcVoltage();
  if (!voltage_control_) return AmdR600Rv770VoltageStatus::Ok;
  for (uint32_t i = 0; i < vddc_count_; ++i) {
    if (vddc_table_[i].vddc >= mv) {
      out->index = vddc_table_[i].index;
      out->value = mv;
      return AmdR600Rv770VoltageStatus::Ok;
    }
  }
  return AmdR600Rv770VoltageStatus::NotInTable;
}

AmdR600SmcVoltage AmdR600Rv770Voltages::mvdd(uint32_t mclk_10khz) const {
  AmdR600SmcVoltage v;
  const bool low = mvdd_control_ && mclk_10khz <= kMvddSplitFrequency;
  v.index = low ? kMvddLowIndex : kMvddHighIndex;
  v.value = low ? kMvddLowValue : kMvddHighValue;
  return v;
}

AmdR600SmcVoltage AmdR600Rv770Voltages::initial_mvdd(uint32_t saved_smio) const {
  AmdR600SmcVoltage v;
  const bool low = mvdd_control_ && (saved_smio & mvdd_mask_) == mvdd_low_smio_[kMvddLowIndex];
  v.index = low ? kMvddLowIndex : kMvddHighIndex;
  v.value = low ? kMvddLowValue : kMvddHighValue;
  return v;
}

AmdR600Rv770VoltageStatus AmdR600Rv770Voltages::fill_header(const AmdR600Rv770HeaderInputs& in, AmdR600SmcStateTable* table) const {
  AmdR600SmcStateTable& t = *table;
  for (uint32_t i = 0; i < kSmcSmioEntries; ++i) {
    t.low_smio[i] = 0;
    t.high_smio[i] = 0;
  }
  for (uint32_t i = 0; i < 4; ++i) {
    t.low_mask[i] = 0;
    t.high_mask[i] = 0;
  }
  t.max_vddc_index = 0;
  if (voltage_control_) {
    for (uint32_t i = 0; i < vddc_count_; ++i) {
      const AmdR600Rv770VddcEntry& e = vddc_table_[i];
      t.high_smio[e.index] = e.high_smio;
      t.low_smio[e.index] |= e.low_smio;
    }
    t.high_mask[kVoltageMaskVddc] = 0;
    t.low_mask[kVoltageMaskVddc] = vddc_mask_;
    bool found = false;
    for (uint32_t i = 0; i < vddc_count_ && !found; ++i) {
      if (vddc_table_[i].vddc >= in.max_vddc_in_table) {
        t.max_vddc_index = vddc_table_[i].index;
        found = true;
      }
    }
    if (!found) [[unlikely]] return AmdR600Rv770VoltageStatus::NotInTable;
  }
  if (mvdd_control_) {
    t.low_smio[kMvddHighIndex] |= mvdd_low_smio_[kMvddHighIndex];
    t.low_smio[kMvddLowIndex] |= mvdd_low_smio_[kMvddLowIndex];
    t.high_mask[kVoltageMaskMvdd] = 0;
    t.low_mask[kVoltageMaskMvdd] = mvdd_mask_;
  }
  t.thermal_protect_type = in.sensor == AmdR600Rv770Sensor::Internal   ? smc_table::kThermalInternal
                           : in.sensor == AmdR600Rv770Sensor::External ? smc_table::kThermalExternal
                                                                       : smc_table::kThermalNone;
  t.system_flags = 0;
  t.extra_flags = 0;
  if ((in.platform_caps & dpm_caps::kHardwareDc) != 0) {
    t.system_flags |= smc_table::kSystemGpioDc;
    if ((in.platform_caps & kCapDontWaitForVblankOnAlert) != 0) t.extra_flags |= smc_table::kExtraDontWaitForVblank;
    if ((in.platform_caps & kCapGotoBootOnAlert) != 0) t.extra_flags |= smc_table::kExtraGotoInitialOnAlert;
  }
  if ((in.platform_caps & dpm_caps::kStepVddc) != 0) t.system_flags |= smc_table::kSystemStepVddc;
  if (in.gddr5) t.system_flags |= smc_table::kSystemGddr5;
  return AmdR600Rv770VoltageStatus::Ok;
}

}  // namespace hardware::amd_r600
