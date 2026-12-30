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

// The BIOS power states of docs/Hardware/AMD/EvergreenNorthernIslands.md 15.7 ("Profile method"), read from the ATOM PowerPlay table
// (AtomBios.md 15.4) through the AtomBios unit's parser: every PPLib state (frev 4, 5 and 6) with its clock modes (one per DPM level, the
// Evergreen clock-info layout on the discrete chips, the Sumo layout on Palm, Sumo, Sumo2 and Aruba), its type for the profile tables of
// RadeonKmsCore (AmdRadeonPmProfile), and the default (boot) state. With no usable table the one state of AtomBios.md 15.4's last rule is
// built from the FirmwareInfo default clocks.
//
// Pure: no hardware is touched. The table is an untrusted image; every read goes through the AtomBios unit's bounds-checked reader, and
// states or modes past this table's capacity are counted, not stored.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPmProfile.hpp"

namespace hardware::amd_evergreen {

namespace power_state {
inline constexpr uint32_t kMaxStates = 32;
inline constexpr uint32_t kMaxModes = 8;
// 15.7: a voltage with these bits all set is a flag (a leakage or virtual voltage id), not millivolts.
inline constexpr uint16_t kVoltageFlagMask = 0xFF00;
// ATOM_PPLIB_CLASSIFICATION_* (AtomBios.PowerPlay companion).
inline constexpr uint16_t kClassUiMask = 0x0007, kClassUiBattery = 1, kClassUiBalanced = 3, kClassUiPerformance = 5;
inline constexpr uint16_t kClassBoot = 0x0008, kClass3dPerformance = 0x0100;
inline constexpr uint16_t kClassAcpi = 0x1000;
inline constexpr uint16_t kClassThermal = 0x0010, kClassUvd = 0x0400, kClassHd2 = 0x2000, kClassHd = 0x4000, kClassSd = 0x8000;
// ATOM_PPLIB_SINGLE_DISPLAY_ONLY and ATOM_PPLIB_DISALLOW_ON_DC of ulCapsAndSettings.
inline constexpr uint32_t kCapsSingleDisplayOnly = 0x1, kCapsDisallowOnDc = 0x4000;
// ATOM_PPLIB_R600_FLAGS_* of an Evergreen clock info's ulFlags.
inline constexpr uint32_t kFlagPcieGen2 = 0x1, kFlagBackbias = 0x4;
// ATOM_PP_PLATFORM_CAP_* of the PPLib header's ulPlatformCaps.
inline constexpr uint32_t kPlatformBackbias = 0x1, kPlatformHardwareDc = 0x20, kPlatformStepVddc = 0x80, kPlatformRegulatorHot = 0x10000;
// ATOM_PP_THERMALCONTROLLER_* of the header's thermal controller.
inline constexpr uint8_t kThermalNone = 0, kThermalEvergreen = 12, kThermalEmc2103WithInternal = 0x8D;
}  // namespace power_state

inline bool voltage_is_flag(uint16_t mv) { return (mv & power_state::kVoltageFlagMask) == power_state::kVoltageFlagMask; }

// One clock mode (a DPM level of the PowerPlay state). Clocks in 10 kHz, voltages in mV (or a flag value, voltage_is_flag).
struct PowerClockMode {
  uint32_t sclk_10khz = 0, mclk_10khz = 0;
  uint16_t vddc = 0, vddci = 0;     // 0: no voltage control for this mode
  uint32_t flags = 0;               // the clock info's ulFlags
  uint8_t vddc_index = 0;           // IGP (Sumo layout): the 2-bit voltage index
  uint16_t tdp_limit = 0;           // IGP (Sumo layout): the level's TDP limit
};

struct PowerState {
  amd_radeon::PmStateType type = amd_radeon::PmStateType::Other;
  bool boot = false;
  bool single_display_only = false;
  uint16_t classification = 0, classification2 = 0;
  uint32_t caps = 0;                // the non-clock info's ulCapsAndSettings
  uint32_t vclk_10khz = 0, dclk_10khz = 0;   // the non-clock info's UVD clocks (ulVCLK, ulDCLK; 0 in a version 1 entry)
  uint32_t mode_count = 0;
  PowerClockMode modes[power_state::kMaxModes];
};

enum class PowerTableSource : uint8_t {
  PowerPlay,        // the PPLib table gave at least one state
  FirmwareDefault,  // no PowerPlay table (or one without a usable state): the single default state
  Legacy,           // a pre-PPLib table (frev 1-3, the R5xx/R6xx formats): the single default state is used instead
  Malformed,        // the PPLib table could not be read: the single default state
};
const char* power_table_source_name(PowerTableSource source);

struct PowerStateTable {
  PowerTableSource source = PowerTableSource::FirmwareDefault;
  uint32_t count = 0;
  uint32_t default_state = 0;
  uint32_t dropped_states = 0, dropped_modes = 0;   // beyond kMaxStates / kMaxModes
  // The default clocks and voltages: on Barts, Turks, Caicos and Cayman the boot state's first mode (these chips post without MC
  // firmware, so the boot clocks are the strobe-mode ones); elsewhere the FirmwareInfo clocks and no voltage.
  uint32_t default_sclk_10khz = 0, default_mclk_10khz = 0;
  uint16_t default_vddc = 0, default_vddci = 0;
  // The PPLib header (0 without a PowerPlay table): platform caps, the voltage and back-bias response times (us), the thermal controller.
  uint32_t platform_caps = 0;
  uint16_t voltage_time_us = 0, backbias_time_us = 0;
  uint8_t thermal_controller = power_state::kThermalNone;
  PowerState states[power_state::kMaxStates];

  // RadeonKmsCore's view (type and clock-mode count of each state) for pm_init_profiles.
  uint32_t profile_states(ArrayView<amd_radeon::PmPowerState> out) const;
};

// The FirmwareInfo default clocks (10 kHz), the fallback state's clocks.
struct PowerDefaults {
  uint32_t sclk_10khz = 0, mclk_10khz = 0;
};

// Fills `out` from the image's PowerPlay table. Always leaves at least one state (the fallback); the result says where they came from.
PowerTableSource read_power_states(const amd_atom::AmdAtomImage& image, const AmdEvergreenChip& chip, const PowerDefaults& defaults,
                                   PowerStateTable* out);

}  // namespace hardware::amd_evergreen
