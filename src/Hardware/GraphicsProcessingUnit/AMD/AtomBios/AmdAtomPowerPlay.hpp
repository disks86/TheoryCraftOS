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

// The PowerPlay table of legacy images (docs/Hardware/AMD/AtomBios.md 15.4, 15.7; structures in AtomBios.PowerPlay.md):
//
//   - frev 1-3, the pre-PPLib power modes, walked with every rule of 15.4 (skips, voltage control, mode type, default state);
//   - frev 4-5 (PPLib) and 6 (state / clock-info / non-clock-info arrays): the header with its thermal controller (15.7) and platform caps,
//     states with their clock-info indices, the non-clock info, the chip-specific clock-info layouts, and the tables the POWERPLAYTABLE3-5
//     header and the extended header point to (fan table, clock/voltage dependency and limit tables, phase shedding, CAC leakage, SAMU and
//     ACP limits; the offsets of the VCE, UVD, PPM, PowerTune and VQ tables).
//
// Which clock-info layout a table uses is the chip's (R600, RS780, Evergreen, Sumo, SI, CI, KV, CZ), so the chip unit names it. Every offset,
// count and stride comes from the image and is checked against the table's declared size. On atomfirmware images powerplayinfo is the SMU's
// PPTable instead (FirmwarePspSmu).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomTableReader.hpp"

namespace hardware::amd_atom {

// ---------------------------------------------------------------------------------------------------------------------------------------
// Pre-PPLib (frev 1-3)

inline constexpr uint32_t kMaxLegacyPowerModes = 8;   // ATOM_MAX_NUMBEROF_POWER_BLOCK

enum class AtomPowerStateType : uint8_t { None, PowerSave, Battery, Balanced, Performance, Default };
enum class AtomModeVoltage : uint8_t { None, Gpio, Vddc };

struct AtomLegacyPowerMode {
  uint32_t misc = 0, misc2 = 0;              // misc2 is 0 on V1
  uint32_t sclk_10khz = 0, mclk_10khz = 0;
  AtomModeVoltage voltage = AtomModeVoltage::None;
  uint8_t voltage_index = 0;                 // GPIO id (GPIO_Pin_LUT) or VDDC voltage id
  bool gpio_active_high = false;
  bool vddci_control = false;                // V3 with misc2 VDDCI_DYNAMIC_VOLTAGE_EN
  uint8_t vddci_index = 0;
  uint8_t panel_refresh_rate = 0, min_temperature = 0, max_temperature = 0, pcie_lanes = 0;
  AtomPowerStateType type = AtomPowerStateType::None;
  bool single_display_only = true;
  bool default_state = false;
  bool no_display_only = false;              // the first kept mode when it is not the default (15.4 rule 4)
};

struct AtomLegacyPowerPlay {
  uint8_t frev = 0, crev = 0;
  uint8_t layout = 0;                        // 1, 2 or 3: the mode entry layout used
  uint8_t thermal_controller = 0;            // ucOverdriveThermalController (0 none, 1 LM63, ...)
  uint8_t thermal_i2c_line = 0;
  uint8_t thermal_int_bitmap = 0;
  uint8_t thermal_i2c_address = 0;           // 7-bit (the table's 8-bit address >> 1)
  uint8_t count = 0;                         // modes kept
  uint8_t default_index = 0;
  AtomLegacyPowerMode modes[kMaxLegacyPowerModes];
};
// BadRevision unless frev 1-3; TableMalformed for an entry size that is neither 21 nor 22 or entries past the table.
[[nodiscard]] AtomError read_legacy_power_modes(const AmdAtomImage& image, AtomLegacyPowerPlay* power);

// ---------------------------------------------------------------------------------------------------------------------------------------
// PPLib (frev 4, 5, 6)

// ATOM_PPLIB_THERMALCONTROLLER (15.7).
struct AtomThermalController {
  uint8_t type = 0;            // ATOM_PP_THERMALCONTROLLER_*
  uint8_t i2c_line = 0;
  uint8_t i2c_address = 0;     // as stored
  uint8_t fan_parameters = 0;
  uint8_t fan_min_rpm = 0, fan_max_rpm = 0;   // in 100 RPM, as stored
  uint8_t flags = 0;
  bool has_fan() const { return (fan_parameters & 0x80) == 0; }                  // ATOM_PP_FANPARAMETERS_NOFAN
  uint8_t tach_pulses_per_revolution() const { return fan_parameters & 0x0F; }
};

struct AtomPplibNonClockInfo {
  uint16_t classification = 0, classification2 = 0;
  uint8_t min_temperature = 0, max_temperature = 0;
  uint32_t caps = 0;
  uint8_t required_power = 0;
  uint32_t vclk = 0, dclk = 0;   // 10 kHz; 0 when the entry is the 12-byte version 1
  bool boot() const { return (classification & 0x0008) != 0; }   // ATOM_PPLIB_CLASSIFICATION_BOOT
  uint8_t ui_class() const { return classification & 0x7; }
  bool single_display_only() const { return (caps & 0x1) != 0; }
  uint8_t pcie_lanes() const { return static_cast<uint8_t>(((caps & 0xF8) >> 3) + 1); }
};

enum class AtomPplibClockKind : uint8_t { R600, Rs780, Evergreen, Sumo, SouthernIslands, SeaIslands, Kaveri, Carrizo };
struct AtomPplibClockInfo {
  uint32_t sclk_10khz = 0, mclk_10khz = 0;   // low | high << 16
  uint32_t sclk_high_10khz = 0;              // RS780: the high engine clock (sclk_10khz is the low one)
  uint16_t vddc = 0, vddci = 0;
  uint32_t flags = 0;
  uint8_t pcie_gen = 0;
  uint16_t pcie_lanes = 0;                   // CI
  uint8_t vddc_index = 0;                    // Sumo, KV
  uint16_t tdp_limit = 0;                    // Sumo, KV
  uint8_t index = 0;                         // CZ
  uint8_t ht_max_width = 0, ht_min_width = 0;   // RS780
  uint16_t ht_link_freq = 0;                    // RS780
};

inline constexpr uint32_t kMaxPplibLevels = 255;
struct AtomPplibState {
  uint8_t non_clock_index = 0;
  uint8_t level_count = 0;
  uint8_t clock_indices[kMaxPplibLevels] = {};
};

struct AtomPplibHeader {
  uint8_t frev = 0, crev = 0;
  uint8_t header_version = 1;                // 1-5: which ATOM_PPLIB_POWERPLAYTABLE the usTableSize covers
  uint8_t data_revision = 0;
  uint8_t state_count = 0;
  uint8_t state_entry_size = 0, clock_info_size = 0, non_clock_size = 0;   // frev 4/5
  uint16_t state_array = 0, clock_info_array = 0, non_clock_info_array = 0;
  uint16_t backbias_time = 0, voltage_time = 0, table_size = 0;
  uint32_t platform_caps = 0;
  AtomThermalController thermal;
  uint16_t boot_clock_info = 0, boot_non_clock_info = 0;
  // POWERPLAYTABLE2+
  uint8_t custom_thermal_policy_count = 0;
  uint16_t custom_thermal_policy_array = 0;
  // 3+
  uint16_t format_id = 0, fan_table = 0, extended_header = 0;
  // 4+
  uint32_t golden_pp_id = 0, golden_revision = 0;
  uint16_t vddc_on_sclk = 0, vddci_on_mclk = 0, vddc_on_mclk = 0, max_on_dc = 0, phase_shed_limits = 0, mvdd_on_mclk = 0;
  // 5
  uint32_t tdp_limit = 0, near_tdp_limit = 0, sq_ramping_threshold = 0, cac_leakage = 0;
  uint16_t cac_leakage_table = 0, tdp_od_limit = 0, load_line_slope = 0;
  // frev 6: the array counts and the clock-info stride
  uint8_t clock_info_count = 0, clock_info_stride = 0, non_clock_count = 0, non_clock_stride = 0;
};

// The extended header (ATOM_PPLIB_EXTENDEDHEADER); an offset the header's usSize does not cover is 0.
struct AtomPplibExtendedHeader {
  uint16_t size = 0;
  uint32_t max_sclk_10khz = 0, max_mclk_10khz = 0;
  uint16_t vce = 0, uvd = 0, samu = 0, ppm = 0, acp = 0, power_tune = 0, sclk_vddgfx = 0, vq_budgeting = 0;
};

struct AtomFanTable {
  uint8_t format = 0;
  uint8_t t_hyst = 0;
  uint16_t t_min = 0, t_med = 0, t_high = 0, pwm_min = 0, pwm_med = 0, pwm_high = 0;
  uint16_t t_max = 0;                                   // format 2+
  uint8_t control_mode = 0;                             // format 3+
  uint16_t pwm_max = 0, output_sensitivity = 0;         // format 3+
  uint16_t rpm_max = 0;                                 // format 4+
  uint16_t current_low = 0, current_high = 0, rpm_low = 0, rpm_high = 0;   // format 5+
};

// A clock / voltage record of the dependency, limit, phase-shedding, SAMU and ACP tables.
struct AtomClockVoltageRecord {
  uint32_t clock_10khz = 0;   // dependency, SAMU, ACP: the clock; limit, phase shedding: the engine clock
  uint32_t mclk_10khz = 0;    // limit, phase shedding
  uint16_t voltage = 0;       // dependency, SAMU, ACP, phase shedding: the voltage; limit: VDDC
  uint16_t vddci = 0;         // limit
};
inline constexpr uint32_t kMaxClockVoltageRecords = 255;
enum class AtomPplibTableKind : uint8_t {
  VddcOnSclk, VddciOnMclk, VddcOnMclk, MvddOnMclk, SclkVddgfx,   // ATOM_PPLIB_Clock_Voltage_Dependency_Table
  MaxOnDc,                                                         // ATOM_PPLIB_Clock_Voltage_Limit_Table
  PhaseShedding,                                                   // ATOM_PPLIB_PhaseSheddingLimits_Table
  Samu, Acp,                                                       // revid byte, then the limit table
};
struct AtomClockVoltageTable {
  uint8_t count = 0;
  AtomClockVoltageRecord records[kMaxClockVoltageRecords];
};

// CAC leakage records: with ATOM_PP_PLATFORM_CAP_NEW_CAC_VOLTAGE three VDDC values, otherwise VDDC and a leakage value.
struct AtomCacLeakageTable {
  uint8_t count = 0;
  bool new_format = false;
  struct Record {
    uint16_t vddc = 0;
    uint32_t leakage = 0;
    uint16_t vddc1 = 0, vddc2 = 0, vddc3 = 0;
  } records[kMaxClockVoltageRecords];
};

// The multimedia and power-budget sub-tables the extended header points to (15.4). Each starts with a revision byte; the VCE and UVD tables
// then hold a clock array followed by tables that index into it, each with its own entry count.
inline constexpr uint32_t kMaxPplibEntries = 255;
struct AtomPplibVceTable {
  uint8_t revision = 0;
  uint8_t clock_count = 0;
  struct Clock { uint32_t evclk_10khz = 0, ecclk_10khz = 0; } clocks[kMaxPplibEntries];
  uint8_t limit_count = 0;
  // A limit names an entry of `clocks`; its clocks are copied in.
  struct Limit { uint16_t voltage = 0; uint8_t clock_index = 0; uint32_t evclk_10khz = 0, ecclk_10khz = 0; } limits[kMaxPplibEntries];
  uint8_t state_count = 0;
  // A VCE state: the VCE clock entry and ucClockInfoIndex as stored (the engine clock-info index together with the bits the chip unit
  // splits off, see the status file).
  struct State { uint8_t vce_clock_index = 0, clock_info_index = 0; uint32_t evclk_10khz = 0, ecclk_10khz = 0; } states[kMaxPplibEntries];
};
struct AtomPplibUvdTable {
  uint8_t revision = 0;
  uint8_t clock_count = 0;
  struct Clock { uint32_t vclk_10khz = 0, dclk_10khz = 0; } clocks[kMaxPplibEntries];
  uint8_t limit_count = 0;
  struct Limit { uint16_t voltage = 0; uint8_t clock_index = 0; uint32_t vclk_10khz = 0, dclk_10khz = 0; } limits[kMaxPplibEntries];
};
struct AtomPplibPowerTune {
  uint8_t revision = 0;
  uint16_t tdp = 0, configurable_tdp = 0, tdc = 0, battery_power_limit = 0, small_power_limit = 0, low_cac_leakage = 0, high_cac_leakage = 0;
  bool has_v1 = false;   // revision 1 or later: ATOM_PPLIB_POWERTUNE_Table_V1
  uint16_t maximum_power_delivery_limit = 0, tj_max = 0;
};
struct AtomPplibPpm {
  uint8_t revision = 0, ppm_design = 0;
  uint16_t cpu_core_number = 0;
  uint32_t platform_tdp = 0, small_ac_platform_tdp = 0, platform_tdc = 0, small_ac_platform_tdc = 0;
  uint32_t apu_tdp = 0, dgpu_tdp = 0, dgpu_ulv_power = 0, tj_max = 0;
};
struct AtomPplibVqBudgeting {
  uint8_t revision = 0;
  uint8_t count = 0;
  struct Record {
    uint32_t device_id = 0, sustainable_soc_power_limit_low = 0, sustainable_soc_power_limit_high = 0;
    uint32_t dclk = 0, eclk = 0, disp_sclk = 0;
    uint8_t disp_config = 0;
  } records[kMaxPplibEntries];
};

class AmdAtomPowerPlay {
 public:
  // Reads the header. BadRevision unless frev 4-6; TableMalformed when the header or a frev 6 array header leaves the table, or the strides
  // are zero.
  [[nodiscard]] AtomError open(const AmdAtomImage& image);
  const AtomPplibHeader& header() const { return header_; }

  // The number of states, and state `index` (frev 4/5: ucStateEntrySize - 1 clock indices; frev 6: ucNumDPMLevels of them).
  uint32_t state_count() const;
  [[nodiscard]] AtomError state(uint32_t index, AtomPplibState* state) const;
  [[nodiscard]] AtomError non_clock_info(uint8_t index, AtomPplibNonClockInfo* info) const;
  [[nodiscard]] AtomError clock_info(uint8_t index, AtomPplibClockKind kind, AtomPplibClockInfo* info) const;

  [[nodiscard]] AtomError extended_header(AtomPplibExtendedHeader* ext) const;   // TableMissing when the header has none
  [[nodiscard]] AtomError fan_table(AtomFanTable* fan) const;                     // TableMissing when the header has none
  // TableMissing when the header revision or the extended header does not carry the table (or its offset is 0). The structure is about
  // 3.3 KB: keep it off small stacks.
  [[nodiscard]] AtomError clock_voltage_table(AtomPplibTableKind kind, AtomClockVoltageTable* table) const;
  [[nodiscard]] AtomError cac_leakage_table(AtomCacLeakageTable* table) const;
  // The extended-header sub-tables. TableMissing when the header has no extended header, or the extended header has no offset for the
  // table (usSize too small, or 0); TableMalformed when an entry leaves the PowerPlay table or (VCE, UVD) indexes past the clock array.
  // The VCE/UVD/VQ structures are several KB: keep them off small stacks.
  [[nodiscard]] AtomError vce_table(AtomPplibVceTable* table) const;
  [[nodiscard]] AtomError uvd_table(AtomPplibUvdTable* table) const;
  [[nodiscard]] AtomError power_tune_table(AtomPplibPowerTune* table) const;
  [[nodiscard]] AtomError ppm_table(AtomPplibPpm* table) const;
  [[nodiscard]] AtomError vq_budgeting_table(AtomPplibVqBudgeting* table) const;

 private:
  [[nodiscard]] AtomError state_v6_offset(uint32_t index, uint32_t* offset) const;
  // The reader at the extended-header offset `which` selects; TableMissing as above.
  [[nodiscard]] AtomError ext_table(uint16_t AtomPplibExtendedHeader::*which, AtomTableReader* reader) const;
  const AmdAtomImage* image_ = nullptr;
  AtomTable table_;
  AtomPplibHeader header_;
};

// 15.4 last rule: the one default state radeon builds when no format gave any state: the FirmwareInfo default engine and memory clocks, no
// voltage control, 16 PCIe lanes.
struct AtomDefaultPowerState {
  uint32_t sclk_10khz = 0, mclk_10khz = 0;
  uint8_t pcie_lanes = 16;
  AtomModeVoltage voltage = AtomModeVoltage::None;
};
[[nodiscard]] AtomError default_power_state(const AtomFirmwareInfo& info, AtomDefaultPowerState* state);

}  // namespace hardware::amd_atom
