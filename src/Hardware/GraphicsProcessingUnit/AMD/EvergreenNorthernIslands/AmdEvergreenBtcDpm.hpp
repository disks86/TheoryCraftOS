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

// The BTC (Barts, Turks, Caicos) additions to the Cypress DPM, docs/Hardware/AMD/EvergreenNorthernIslands.md 15.7.1, with the tables of
// EvergreenNorthernIslands.PowerTables.md sections 1 and 3 (generated into AmdEvergreenPowerTables.hpp):
//
//   - btc_adjust_state: the eight adjust rules of a requested state (DC clamp, memory-clock switching, the clock blacklist and the
//     engine-clock grid, monotonic levels, the clock ratio and delta limits, the voltage dependency tables with the display-clock table,
//     the VDDC-VDDCI delta, DC compatibility and the PCIe gen 2 voltage rule);
//   - btc_mc_table: the MC register table from the VBIOS memory-clock table (AtomBios.md 15.6) with the _LP shadows, the derived
//     MC_SEQ_MISC1 / MC_SEQ_RESERVE_M entries and the valid mask;
//   - the stutter rules (the Lombok boards, MC_PMG_AUTO_CFG), the ULV register values, the activity thresholds of a UVD state;
//   - btc_cg_sequences / btc_apply_sequence: the clock-gating register sequences (read-modify-write).
//
// The engine (AmdEvergreenCypressDpm) runs these in the BTC enable order and power-state switch; everything here is a pure function or a
// plain register sequence, so the tests check them against the document directly.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomVoltage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCypressDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPowerTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_evergreen {

namespace btc_dpm {
inline constexpr uint32_t kRatioLimit = 4, kRatioLimitCayman = 3;    // memory-to-engine clock ratio
inline constexpr uint32_t kDeltaTurks = 15000, kDeltaBartsCaicos = 10000, kDeltaCayman = 12500;   // engine-minus-memory delta (10 kHz)
inline constexpr uint16_t kVddcVddciDelta = 200;                     // mV
inline constexpr uint16_t kPcieGen2MinVddc = 900;                    // mV: levels below lose the PCIe gen 2 flag
inline constexpr uint32_t kVblankGddr5Us = 450, kVblankOtherUs = 100;   // memory-clock switching needs at least this vertical blank
inline constexpr uint32_t kUlvControl = 0x1450, kUlvParameter = 0x00040035;   // CG_ULV_CONTROL, CG_ULV_PARAMETER
inline constexpr uint32_t kStutterThresholdLombok = 30000;           // 10 kHz
inline constexpr uint32_t kPmgAutoCfgEnabled = 0x200, kPmgAutoCfgKeep = 0xFFFFFC0B, kPmgAutoCfgSet = 0x204;
inline constexpr uint16_t kClass2Ulv = 0x0002;                       // ATOM_PPLIB_CLASSIFICATION2_ULV
inline constexpr uint16_t kClass2Mvc = 0x0004;                       // ATOM_PPLIB_CLASSIFICATION2_MVC
inline constexpr uint32_t kMaxDependencyEntries = 32;
inline constexpr uint32_t kMaxVbiosMcRegisters = amd_atom::kMaxMcRegisters + 3;   // the VBIOS list and the three derived entries
inline constexpr uint32_t kMrsNotGddr5 = 0x100;                  // OR-ed into a derived MRS value on non-GDDR5 memory
}  // namespace btc_dpm

// 15.7.1 switch: the activity parameters (CyActivity: RLP, RMP, LHP, LMP) of a state: the R7xx defaults for a state that is not a UVD
// state; a UVD state gets 20/50/50/20 with UVD high-speed (smu_uvd_hs), 10/100/100/10 without.
CyActivity btc_activity(bool uvd_state, bool uvd_high_speed);

// A clock / voltage dependency table (clock ascending as the PowerPlay table gives it).
struct BtcDependencyTable {
  uint32_t count = 0;
  struct Entry {
    uint32_t clock_10khz = 0;
    uint16_t mv = 0;
  } entries[btc_dpm::kMaxDependencyEntries];
};
// The display-clock tables of 15.7.1: BTC {0/0, 36000/800, 54000/800, 72000/800}, Cayman {0/0, 36000/720, 54000/810, 72000/900}.
BtcDependencyTable btc_dispclk_dependency();
BtcDependencyTable ni_dispclk_dependency();

struct BtcLimits {
  uint32_t sclk_10khz = 0, mclk_10khz = 0;
  uint16_t vddc = 0, vddci = 0;
};

struct BtcAdjustInput {
  uint32_t delta_limit = btc_dpm::kDeltaBartsCaicos;   // btc_delta_limit(family)
  uint32_t ratio_limit = btc_dpm::kRatioLimit;         // btc_ratio_limit(family)
  bool on_dc = false;
  uint32_t active_crtcs = 0;         // the number of CRTCs scanning out
  uint32_t vblank_us = 0xFFFFFFFF;   // the shortest vertical blank of them (no CRTC: unlimited)
  bool gddr5 = false;
  BtcLimits ac;                      // the AC maxima
  bool dc_limits = false;            // the PowerPlay table has the DC limit table
  BtcLimits dc;
  const BtcDependencyTable* vddc_on_sclk = nullptr;
  const BtcDependencyTable* vddci_on_mclk = nullptr;
  const BtcDependencyTable* vddc_on_mclk = nullptr;
  const BtcDependencyTable* vddc_on_dispclk = nullptr;
  uint32_t dispclk_10khz = 0;
  const CyVoltageTable* vddc_table = nullptr;    // the board's VDDC and VDDCI steps (rule 7); null or empty: the target itself
  const CyVoltageTable* vddci_table = nullptr;
};
struct BtcAdjustResult {
  bool mclk_switching = true;
  bool dc_compatible = true;
};

// The engine-minus-memory clock delta of the chip (Turks 15000, Barts and Caicos 10000, Cayman 12500) and the memory-to-engine clock
// ratio limit (Cayman 3, the others 4).
uint32_t btc_delta_limit(const AmdEvergreenChip& chip);
uint32_t btc_ratio_limit(const AmdEvergreenChip& chip);
// PowerTables section 3: the first grid value at or above `request` in the table's order, `max` when none is or the value is above it.
uint32_t btc_valid_sclk(uint32_t max_sclk, uint32_t request);
// Rule 3: while (sclk, mclk) is blacklisted and sclk is below the maximum, sclk becomes the grid value at or above sclk + 1.
void btc_skip_blacklist(uint32_t max_sclk, uint32_t mclk, uint32_t* sclk);
// Rule 6: the dependency table raises `mv` (capped at `max_mv` when that is not 0).
void btc_apply_dependency(const BtcDependencyTable* table, uint32_t clock_10khz, uint16_t max_mv, uint16_t* mv);
// Whether a PowerPlay state is a UVD state (its classification or the MVC class 2 bit).
bool btc_is_uvd_state(uint16_t classification, uint16_t classification2);
// Rules 1-8 on `state` (low, medium, high). The state's flags lose PCIe gen 2 on levels below 900 mV.
BtcAdjustResult btc_adjust_state(const BtcAdjustInput& in, CyState* state);
// The same rules on `count` levels (Cayman, 15.7.2: up to sixteen): level 0 is the low level, the last one the high level; rule 4 makes
// every level at least the one before it. A count of 0 changes nothing.
BtcAdjustResult btc_adjust_levels(const BtcAdjustInput& in, ArrayView<CyLevel> levels);

// Stutter (15.7.1): the Lombok device IDs and the memory-clock threshold; MC_PMG_AUTO_CFG's new value (false: leave it alone).
bool btc_is_lombok(uint16_t device_id);
uint32_t btc_stutter_threshold(uint16_t device_id);
[[nodiscard]] bool btc_pmg_auto_cfg(uint32_t current, bool gddr5, uint32_t stutter_threshold, uint32_t* out);

// The MC register table from the VBIOS (AtomBios.md 15.6): each register with its _LP shadow (where one exists, else itself) as the SMC
// address, the derived EMRS/MRS entries after MC_SEQ_MISC1 and the MRS1 entry after MC_SEQ_RESERVE_M (from the current register values
// in `in`), the valid mask over adjacent ranges, then only the valid registers kept (at most 16, the SMC set).
struct BtcMcInputs {
  uint32_t pmg_cmd_emrs = 0, pmg_cmd_mrs = 0, pmg_cmd_mrs1 = 0;   // MC_PMG_CMD_EMRS / _MRS / _MRS1 as they read now
  bool gddr5 = false;
};
const char* btc_mc_status_name(BtcMcStatus status);
uint16_t btc_lp_shadow(uint16_t dword_index);   // the _LP shadow's dword index, or the index itself
[[nodiscard]] BtcMcStatus btc_mc_table(const amd_atom::AtomMcRegisterTable& vbios, const BtcMcInputs& in, CyMcRegisterTable* out);

// The clock-gating sequences of a chip (PowerTables section 1). Empty views for a chip without them.
struct BtcCgSequences {
  ArrayView<const power_tables::CgEntry> cgcg_default, cgcg_enable, cgcg_disable;
  ArrayView<const power_tables::CgEntry> mgcg_default, mgcg_enable, mgcg_disable;
  ArrayView<const power_tables::CgEntry> sysls_default, sysls_enable, sysls_disable;
};
BtcCgSequences btc_cg_sequences(const AmdEvergreenChip& chip);
// Each entry as a read-modify-write of the MMIO register (a full mask writes without reading).
void btc_apply_sequence(driver::IRegisterSpace& mmio, ArrayView<const power_tables::CgEntry> sequence);

}  // namespace hardware::amd_evergreen
