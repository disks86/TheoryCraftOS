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

// The R7xx (RV770, RV730, RV710, RV740) VDDC and MVDD tables: docs/Hardware/AMD/R600R700.Dpm.md section 7.2 (the tables, the VDDC lookup,
// MVDD by memory clock and the initial state's MVDD) and the voltage half of the 7.6 table header (SMIO pins by index, the voltage mask
// table, maxVDDCIndexInPPTable, the thermal protection type, the system and extra flags).
//
// The slots of the header's voltage mask table (VDDC 0, MVDD 1) are not in the document; they come from the reference (rv770_smc.h,
// RV770_SMC_VOLTAGEMASK_*) and are listed as a gap in the status file.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600DpmBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600SmcTable.hpp"

namespace hardware::amd_r600 {

inline constexpr uint32_t kRv770MaxVddcEntries = 32;
inline constexpr uint16_t kMvddHighValue = 0xFFFF, kMvddLowValue = 0;
inline constexpr uint8_t kMvddHighIndex = 1, kMvddLowIndex = 0;
inline constexpr uint32_t kMvddSplitFrequency = 30000;   // 10 kHz
inline constexpr uint32_t kVoltageMaskVddc = 0, kVoltageMaskMvdd = 1;
// ATOM_PP_PLATFORM_CAP_GOTO_BOOT_ON_ALERT / _DONT_WAIT_FOR_VBLANK_ON_ALERT (AtomBios.PowerPlay.md).
inline constexpr uint32_t kCapGotoBootOnAlert = 0x2000, kCapDontWaitForVblankOnAlert = 0x4000;

enum class AmdR600Rv770VoltageStatus : uint8_t {
  Ok,
  NoRange,        // ATOM gave no VDDC range or step, or a zero step, or a maximum below the minimum
  TooManySteps,   // more than 32 VDDC entries
  NoGpio,         // ATOM gave no GPIO setting for a voltage
  NotInTable,     // no VDDC entry at or above the voltage
};

struct AmdR600Rv770VddcEntry {
  uint16_t vddc = 0;     // mV
  uint8_t index = 0;     // SMC voltage index
  uint8_t high_smio = 0;
  uint32_t low_smio = 0;
};

// 7.6: what the header takes besides the tables.
enum class AmdR600Rv770Sensor : uint8_t { None, Internal, External };
struct AmdR600Rv770HeaderInputs {
  uint16_t max_vddc_in_table = 0;   // AmdR600PowerTable::max_vddc_in_table()
  uint32_t platform_caps = 0;
  AmdR600Rv770Sensor sensor = AmdR600Rv770Sensor::Internal;   // Internal also for the ADT7473 with internal sensor
  bool gddr5 = false;
};

class AmdR600Rv770Voltages {
 public:
  // 7.2 VDDC table (with voltage control). On failure the table is empty.
  [[nodiscard]] AmdR600Rv770VoltageStatus build_vddc(IAmdR600DpmBios& bios);
  // 7.2 MVDD: control only for GDDR3 memory; the high and low pins from ATOM. Without GDDR3 the control is off and Ok is returned;
  // NoGpio when ATOM has no pins for MVDD high or low (the control is then off too, and DPM can go on without it).
  [[nodiscard]] AmdR600Rv770VoltageStatus build_mvdd(IAmdR600DpmBios& bios, bool gddr3);
  void set_voltage_control(bool on) { voltage_control_ = on; }

  // 7.2 lookups.
  [[nodiscard]] AmdR600Rv770VoltageStatus vddc(uint16_t mv, AmdR600SmcVoltage* out) const;
  AmdR600SmcVoltage mvdd(uint32_t mclk_10khz) const;
  // The initial state: low when the saved S0_VID_LOWER_SMIO_CNTL, masked by the MVDD mask, matches the low pins.
  AmdR600SmcVoltage initial_mvdd(uint32_t saved_smio) const;

  // 7.6 header: the SMIO and mask fields, maxVDDCIndexInPPTable, the thermal type and the flags. NotInTable when no entry reaches the
  // table's largest VDDC (with voltage control).
  [[nodiscard]] AmdR600Rv770VoltageStatus fill_header(const AmdR600Rv770HeaderInputs& in, AmdR600SmcStateTable* table) const;

  bool voltage_control() const { return voltage_control_; }
  bool mvdd_control() const { return mvdd_control_; }
  uint32_t vddc_count() const { return vddc_count_; }
  const AmdR600Rv770VddcEntry& vddc_entry(uint32_t i) const { return vddc_table_[i < kRv770MaxVddcEntries ? i : 0]; }
  uint32_t vddc_mask() const { return vddc_mask_; }
  uint32_t mvdd_mask() const { return mvdd_mask_; }
  uint32_t mvdd_low_smio(uint8_t index) const { return mvdd_low_smio_[index & 1]; }

 private:
  AmdR600Rv770VddcEntry vddc_table_[kRv770MaxVddcEntries];
  uint32_t vddc_count_ = 0, vddc_mask_ = 0;
  uint32_t mvdd_low_smio_[2] = {}, mvdd_mask_ = 0;
  bool voltage_control_ = false, mvdd_control_ = false;
};

}  // namespace hardware::amd_r600
