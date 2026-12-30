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

// The SMC state tables of the GFX6 discrete parts (Tahiti, Pitcairn, Cape Verde, Oland, Hainan): docs/Hardware/AMD/SouthernSeaIslands.Dpm.md
// sections 1.3 to 1.9 over the SISLANDS layouts of SouthernSeaIslands.Smc.md section 2 (generated into AmdSiSmcLayouts.hpp):
//
//   - 1.3: the state adjustment of every requested state (the board caps and switching rules of AmdSiDpmLimits, then items 3 to 7: the
//     voltage order, the battery clamps, the dependency-table clocks, level 0, switching, the clock-combination rules, the voltage
//     dependencies with the driver's display-clock table, the VDDC / VDDCI delta and DC compatibility);
//   - 1.4: one performance level as SISLANDS_SMC_HW_PERFORMANCE_LEVEL (the engine-PLL words of AmdSiDpmLevels, the memory-PLL words with
//     the memory spread, mcFlags / strobeMode / DLL, the VDDC, standard VDDC, VDDCI, phase-shedding and MVDD lookups, MaxPoweredUpCU);
//   - 1.5: a state as SISLANDS_SMC_SWSTATE (flags, deep sleep, arbiter and MC register slots, display watermarks, bSP, aT), with the
//     power-containment and SQ-ramping values of AmdSiPowerTune (4.6 / 4.7) put in afterwards;
//   - 1.6: the arbiter sets (refresh rate, DynamicMemorySettings read back); 1.7: the SPLL table; 1.8: ULV; 1.9: the initial and ACPI states;
//   - the whole SISLANDS_SMC_STATETABLE (header fields, voltage SMIO patterns and masks, the initial, ACPI, ULV and driver states) with the
//     soft-register and register writes that go with it.
//
// Pure over the facts the caller gathered and the video BIOS services of IAmdSiCiPmBios (AmdSiAtomSiPmBios for GFX6 images); nothing here
// touches the hardware. Facts the hardware document leaves open were taken from the reference drivers and are listed in the status file
// (open-gap table): the AC limits, the arbiter / MC slot numbers of the ACPI and ULV states, the MVDD split frequency, the table header
// fields, the soft-register offsets and the driver-state level offset.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiCiDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDpmLevels.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDpmLimits.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiLeakage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPowerTune.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_si {

// SISLANDS_SMC_STATETABLE: the header and single states up to driverState (0x280), the driver state's 4-byte header, then its levels
// (dpmLevels[16] follow the header directly, so level i of the driver state is at 0x284 + 148 * i).
inline constexpr uint32_t kSiLevelBytes = 148;
inline constexpr uint32_t kSiSingleStateBytes = 152;
inline constexpr uint32_t kSiSwStateHeaderBytes = 4;
inline constexpr uint32_t kSiDriverStateOffset = 0x280;
inline constexpr uint32_t kSiDriverLevelsOffset = kSiDriverStateOffset + kSiSwStateHeaderBytes;
inline constexpr uint32_t kSiSmcStateLevels = 16;
inline constexpr uint32_t kSiStateTableBytes = kSiDriverLevelsOffset + kSiSmcStateLevels * kSiLevelBytes;   // 3012
inline constexpr uint32_t kSiArbSetBytes = 12;
inline constexpr uint32_t kSiArbTableBytes = 196;
inline constexpr uint32_t kSiSpllTableBytes = 2048;
inline constexpr uint32_t kSiMaxVoltageSteps = 32;   // lowSMIO[32] (SISLANDS_MAX_NO_VREG_STEPS)

// The arbiter sets and MC register slots (Dpm.md 1.1, 1.8, 1.9; the ACPI and ULV numbers from si_dpm.h).
inline constexpr uint8_t kSiArbInitial = 0, kSiArbAcpi = 1, kSiArbUlv = 2, kSiArbDriver = 3;
inline constexpr uint8_t kSiMcSlotInitial = 0, kSiMcSlotUlvState = 1, kSiMcSlotDriver = 3;
inline constexpr uint8_t kSiMcArbFreqF1 = 0x0B;   // MC_CG_ARB_FREQ_F1, into the arbiter table's first word bits 31:24 (1.6)

// Dpm.md 1.1.
inline constexpr uint32_t kSiMclkSclkRatio = 4;
inline constexpr uint32_t kSiSclkMclkDelta = 15000;
inline constexpr uint16_t kSiVddcVddciDelta = 200;
inline constexpr uint32_t kSiDeepSleepSclk = 1350, kSiMinDeepSleepSclk = 1350;
inline constexpr uint32_t kSiUlvControl = 0x1F007550, kSiUlvParameter = 0x00040035, kSiUlvVoltageChangeDelay = 1687;
inline constexpr uint32_t kSiMvddSplitFrequency = 30000;   // si_get_mvdd_configuration
inline constexpr uint32_t kSiBackbiasResponseDefault = 1000;   // R600_BACKBIASRESPONSETIME_DFLT
inline constexpr uint8_t kSiStateFlagDeepSleepBypass = 0x40, kSiStateFlagDeepSleepThrottle = 0x20;
inline constexpr uint8_t kSiSwStateFlagDc = 0x01, kSiSwStateFlagUvd = 0x02, kSiSwStateFlagPcieX1 = 0x08;
inline constexpr uint8_t kSiNoForcedPcieGen = 0xFF;

// Soft registers (offsets in SMC_SIslands_SoftRegisters) the table build and its state changes write.
namespace si_soft {
inline constexpr uint32_t kWatermarkThreshold = 0x78;
inline constexpr uint32_t kPhaseSheddingDelay = 0x88;
inline constexpr uint32_t kUlvVoltChangeDelay = 0x8C;
inline constexpr uint32_t kNonUlvPcieLinkWidth = 0xF4;
inline constexpr uint32_t kVrHotGpio = 0x100;
inline constexpr uint32_t kSviReworkPlatType = 0x118;
inline constexpr uint32_t kSviReworkGpioIdSvd = 0x11C;
inline constexpr uint32_t kSviReworkGpioIdSvc = 0x120;
}  // namespace si_soft

// The display-clock voltage dependency the driver adds (Dpm.md 1.1): 0 -> 0 mV, 36000 -> 720, 54000 -> 810, 72000 -> 900.
inline constexpr uint32_t kSiDispclkEntries = 4;
inline constexpr CiClockVoltage kSiDispclkDependency[kSiDispclkEntries] = {{0, 0}, {36000, 720}, {54000, 810}, {72000, 900}};

enum class SiDpmStatus : uint8_t {
  Ok,
  NotGfx6,        // not a GFX6 discrete chip
  BadState,       // a state with no level or more than kSiMaxPerformanceLevels
  BadVoltage,     // a voltage above every entry of its voltage table, or an empty table where one is needed
  NoLevels,       // the standard VDDC needs the VDDC-on-engine-clock table and it is empty
  BadClock,       // a reference clock of 0, a memory clock at 0 where the PLL needs one
  NoDivider,      // the video BIOS gave no engine dividers or memory-PLL parameters for a clock
  DoesNotFit,     // a divider, spread value or field beyond its width
  BadSpread,      // a spread entry with a rate of 0, or one that gives CLK_S / CLKS = 0
  NoArbiterTiming,// DynamicMemorySettings failed, or the refresh rate does not fit
  BadBuffer,      // an output view of the wrong size
};
const char* si_dpm_status_name(SiDpmStatus status);

// ---------------------------------------------------------------------------------------------------------------------------------------
// Inputs

struct SiVoltageEntry {
  uint16_t value_mv = 0;
  uint32_t smio_low = 0;   // GPIO: the pin pattern of this voltage
};
struct SiVoltageTable {
  uint32_t count = 0;
  SiVoltageEntry entries[kSiMaxVoltageSteps];
  uint32_t mask_low = 0;
  uint32_t phase_delay = 0;   // the phase-shedding LUT's delay (soft register phase_shedding_delay)
};
// si_trim_voltage_table_to_fit_state_table: the `steps` highest entries kept, in order.
void si_trim_voltage_table(SiVoltageTable* table, uint32_t steps);
// si_get_svi2_voltage_table: the voltages of a dependency table in order, no pins, trimmed to kSiMaxVoltageSteps.
SiVoltageTable si_svi2_voltage_table(const CiDependencyTable& dependency);

struct SiPowerLevel {
  uint32_t sclk_10khz = 0, mclk_10khz = 0;
  uint16_t vddc_mv = 0, vddci_mv = 0;
  uint8_t pcie_gen = 0;   // 0 = 2.5, 1 = 5 GT/s (gen2PCIE)
};
struct SiPowerState {
  uint32_t level_count = 0;
  SiPowerLevel levels[kSiMaxPerformanceLevels];
  uint16_t classification = 0, classification2 = 0;
  uint32_t vclk_10khz = 0, dclk_10khz = 0;    // the UVD clocks of the state
  bool dc_compatible = false;                  // set by si_adjust_state
  // The VCE state while encoding (rps->vce_active): its clocks raise level 0, its voltage the levels' VDDC.
  bool vce_active = false;
  uint32_t vce_sclk_10khz = 0, vce_mclk_10khz = 0, evclk_10khz = 0, ecclk_10khz = 0;
  bool has_video() const { return vclk_10khz != 0 || dclk_10khz != 0; }
};

struct SiClockVoltageLimits {
  uint32_t sclk_10khz = 0, mclk_10khz = 0;
  uint16_t vddc_mv = 0, vddci_mv = 0;
};

// The VCE clock-voltage limits of the PowerPlay VCE table (evclk, ecclk, voltage).
struct SiVceLimit {
  uint32_t evclk_10khz = 0, ecclk_10khz = 0;
  uint16_t voltage_mv = 0;
};
// si_get_vce_clock_voltage: 0 without VCE clocks or limits; the first limit covering both clocks, else the last; then the lower of it and the
// highest leakage voltage (si_vce_min_vddc).
uint16_t si_vce_voltage(ArrayView<const SiVceLimit> limits, uint32_t evclk_10khz, uint32_t ecclk_10khz, const LeakageList& leakage);

enum class SiThermalProtect : uint8_t { Internal = 0x00, External = 0x01, None = 0xFF };

struct SiDpmOptions {
  bool sclk_spread = false, mclk_spread = false;   // the ASIC spread table has engine / memory entries
  bool svi2 = false;                  // VDDC over SVI2 (otherwise a GPIO LUT)
  bool vddci_control = false;         // VDDCI by a GPIO LUT: levels carry a VDDCI lookup
  bool mvdd_control = false;          // MVDD by a GPIO LUT
  bool phase_shed_control = false;    // the phase-shedding LUT, valid against the limits (si_resolve_phase_shedding)
  bool dynamic_ac_timing = true;      // the MC register table was prepared (4.10)
  bool sclk_deep_sleep = true;
  bool power_containment = false;     // AmdSiPowerTune's containment switch (it decides the display watermarks of 1.5)
  bool ulv = false;                   // ULV allowed (radeon and amdgpu keep it off: "disable for A0 tahiti")
  bool smu_uvd_handshake = false;     // eg_pi->smu_uvd_hs (off on GFX6)
  uint8_t forced_pcie_gen = kSiNoForcedPcieGen;
};

// The facts one GFX6 card's tables are built from: gathered once when DPM starts.
struct SiDpmFacts {
  Chip chip = Chip::Tahiti;
  uint16_t device_id = 0;
  uint8_t revision = 0;
  DpmRules rules = DpmRules::Radeon;
  CiPowerPlay powerplay;                 // the dependency tables, phase shedding, CAC leakage, platform caps (leakage patched, 4.9)
  SiClockVoltageLimits ac, dc;           // si_clock_voltage_limits
  SiVoltageTable vddc, vddci, mvdd, phase;
  SiDpmOptions options;
  CiClockRegisters clocks;               // the clock registers as read when the driver started
  uint32_t spll_reference_10khz = 0, mpll_reference_10khz = 0;
  DpmMemoryType memory = DpmMemoryType::Gddr5;
  uint32_t mc_seq_misc0 = 0, mc_seq_misc5 = 0, mc_seq_misc6 = 0, mc_seq_misc7 = 0, mc_arb_ramcfg = 0;
  uint32_t stutter_threshold = 0;        // mclk_stutter_threshold()
  uint32_t max_cu = 0;                   // si_max_cu()
  uint32_t bsp = 0, pbsp = 0, dsp = 0, psp = 0;   // AmdSiDpmTiming's calculate_u_and_p results and CG_BSP words
  // The boot state (its level 0 patched with the BIOS boot clocks and voltages) and its PCIe generation.
  SiPowerState boot;
  uint16_t boot_mvdd_mv = 0;
  uint8_t boot_pcie_gen = 0;
  uint8_t system_gen_mask = 0x1;         // kCiSystemGen*
  // The PowerPlay ACPI state's level (0 when the table has none) and its PCIe generation.
  uint16_t acpi_vddc_mv = 0, acpi_vddci_mv = 0;
  uint8_t acpi_pcie_gen = 0;
  uint16_t min_vddc_in_table = 0, max_vddc_in_table = 0;   // over every level of every PowerPlay state
  // ULV: the level of a state classed ULV (its first level), and whether the BIOS asks for one lane.
  bool ulv_present = false;
  SiPowerLevel ulv;
  bool ulv_one_lane = false;
  // The table header.
  SiThermalProtect thermal_protect = SiThermalProtect::None;
  uint16_t backbias_response_time = kSiBackbiasResponseDefault;   // the PowerPlay usBackbiasTime, the default when 0
  uint8_t svd_gpio_id = 0, svc_gpio_id = 0;   // SVI2 (VOLTAGE_OBJECT_INFO)
  uint32_t pcie_lanes = 16;                    // the current link width (ULV's non_ulv_pcie_link_width)
};

// The AC limits are the levels of the PowerPlay performance-class state (its last level; si_parse_pplib_clock_info keeps overwriting them),
// the DC limits the table's MaxOnDc (powerplay.dc_max_*), replaced by the AC ones when its engine or memory clock is 0.
void si_clock_voltage_limits(const SiPowerState& performance, const CiPowerPlay& powerplay, SiClockVoltageLimits* ac, SiClockVoltageLimits* dc);
// si_validate_phase_shedding_tables, run when the facts are built: phase shedding stays on only when the LUT has 2^n entries for its n mask
// bits and the limits table 2^n - 1.
void si_resolve_phase_shedding(SiDpmFacts* facts);

// ---------------------------------------------------------------------------------------------------------------------------------------
// 1.3

struct SiAdjustInputs {
  bool ac_power = true;
  DpmDisplayConfig display;
  uint32_t current_dispclk_10khz = 0;
  uint16_t vce_min_vddc_mv = 0;   // si_vce_voltage of the state's VCE clocks
};
// btc_apply_voltage_dependency_rules: the first entry whose clock is at least `clock` raises the voltage to its own, capped at `max`; past
// the last entry the voltage is raised to `max`. An empty table changes nothing.
void si_apply_voltage_dependency(ArrayView<const CiClockVoltage> table, uint32_t clock, uint16_t max_mv, uint16_t* voltage);
// btc_adjust_clock_combinations: with a memory clock above the engine clock, a ratio above 4 raises the engine clock to ceil(mclk / 4) capped
// at the limit; with the engine clock above, a difference above 15000 raises the memory clock to sclk - 15000 capped at the limit.
void si_adjust_clock_combination(const SiClockVoltageLimits& limits, SiPowerLevel* level);
// btc_apply_voltage_delta_rules: VDDCI (or VDDC) raised to the table entry at or above the other minus 200 mV, capped at the limit.
void si_apply_voltage_delta(const SiVoltageTable& vddc_table, const SiVoltageTable& vddci_table, uint16_t max_vddc, uint16_t max_vddci,
                            uint16_t* vddc, uint16_t* vddci);
// si_apply_state_adjust_rules over a copy of `requested`. BadState for a state with no level or more than kSiMaxPerformanceLevels.
[[nodiscard]] SiDpmStatus si_adjust_state(const SiPowerState& requested, const SiDpmFacts& facts, const SiAdjustInputs& in, SiPowerState* out);

// ---------------------------------------------------------------------------------------------------------------------------------------
// 1.4 to 1.9: the SMC structures

struct SiMclkWords {
  uint32_t mpll_func_cntl = 0, mpll_func_cntl_1 = 0, mpll_func_cntl_2 = 0, mpll_ad_func_cntl = 0, mpll_dq_func_cntl = 0;
  uint32_t mclk_pwrmgt_cntl = 0, dll_cntl = 0, mpll_ss1 = 0, mpll_ss2 = 0;
};
struct SiSmcVoltage {
  uint16_t value = 0;
  uint8_t index = 0;
  uint8_t phase_settings = 0;
};
struct SiSmcLevel {
  uint8_t ac_index = 0, display_watermark = 0, gen2pcie = 0, strobe_mode = 0, mc_flags = 0;
  uint32_t at = 0, bsp = 0;
  SpllWords sclk;
  uint32_t sclk_value = 0;
  SiMclkWords mclk;
  uint32_t mclk_value = 0;
  SiSmcVoltage vddc, mvdd, vddci, std_vddc;
  uint8_t state_flags = 0, arb_refresh_state = 0;
  uint32_t sq_throttle = kSiSqThrottleOff, sq_throttle_2 = kSiSqThrottle2Off;
  uint32_t max_powered_up_cu = 0;
  SiDpm2Level dpm2;
};
struct SiSmcState {
  uint8_t flags = 0;
  uint8_t level_count = 0;
  SiSmcLevel levels[kSiMaxPerformanceLevels];
};
// 148 bytes, big-endian (high_temp_vddc, low_temp_vddc, the watermarks of UVD / VCE, hysteresis and reserved 0).
[[nodiscard]] SiDpmStatus si_encode_level(const SiSmcLevel& level, ByteView out);
// SISLANDS_SMC_SWSTATE: the header and level_count levels (4 + 148 * n bytes); SWSTATE_SINGLE is the same with one level (152 bytes).
uint32_t si_state_bytes(uint32_t levels);
[[nodiscard]] SiDpmStatus si_encode_state(const SiSmcState& state, ByteView out);

// The per-change facts the level conversion reads (1.4 step 3).
struct SiLevelContext {
  uint32_t active_crtcs = 0;
  uint32_t dpg_pipe_stutter_control = 0;   // as read
  bool uvd_active = false;                 // the state being converted has video clocks
};

// si_populate_voltage_value: the first entry at or above `mv`. False (`out` untouched) past the last entry.
[[nodiscard]] bool si_voltage_value(const SiVoltageTable& table, uint16_t mv, SiSmcVoltage* out);
// si_get_std_voltage_value (1.4 step 7): the leakage reference for a looked-up VDDC. NoLevels when the "new CAC voltage" lookup has no
// VDDC-on-engine-clock table.
[[nodiscard]] SiDpmStatus si_std_vddc(const CiPowerPlay& powerplay, const SiSmcVoltage& vddc, uint16_t* std_mv);
// si_populate_phase_shedding_value: the index of the first limit covering the voltage and both clocks, the limit count when none does.
uint8_t si_phase_shedding_index(const CiPowerPlay& powerplay, uint16_t mv, uint32_t sclk_10khz, uint32_t mclk_10khz);
// si_populate_mvdd_value: entry 0 at or below the split frequency, else the last; untouched without MVDD control.
void si_mvdd_value(const SiDpmFacts& facts, uint32_t mclk_10khz, SiSmcVoltage* out);
// 1.4 step 2 through the video BIOS's engine dividers and spread (the SPLL table's engine clock 0 included).
[[nodiscard]] SiDpmStatus si_sclk_value(const SiDpmFacts& facts, uint32_t sclk_10khz, IAmdSiCiPmBios& bios, SclkParams* out);
// 1.4 step 6.
[[nodiscard]] SiDpmStatus si_mclk_value(const SiDpmFacts& facts, uint32_t mclk_10khz, bool strobe, bool dll_on, IAmdSiCiPmBios& bios,
                                        SiMclkWords* out);
// 1.4 (si_convert_power_level_to_smc): every field but aT, bSP, the watermark, the slots, the flags and the 4.6 / 4.7 values.
[[nodiscard]] SiDpmStatus si_convert_level(const SiDpmFacts& facts, const SiLevelContext& ctx, const SiPowerLevel& level, IAmdSiCiPmBios& bios,
                                           SiSmcLevel* out);
// 1.5 (si_convert_power_state_to_smc), the state already adjusted: the flags, the levels, deep sleep, arbiter set 3 + i, the MC slot (3 + i
// with dynamic AC timing, else 0), the watermarks, bSP and aT; the containment and SQ values stay "off" until si_apply_level_values.
// `watermark_threshold` gets the soft register's value (top engine clock / 512).
[[nodiscard]] SiDpmStatus si_convert_state(const SiDpmFacts& facts, const SiLevelContext& ctx, const SiPowerState& state, IAmdSiCiPmBios& bios,
                                           SiSmcState* out, uint32_t* watermark_threshold);
// The levels as AmdSiPowerTune::level_values takes them (engine clock and standard VDDC).
void si_level_clocks(const SiSmcState& state, ArrayView<SiLevelClocks> out);
// The 4.6 / 4.7 values into the converted levels (views of level_count entries; shorter views change nothing).
void si_apply_level_values(SiSmcState* state, ArrayView<const SiDpm2Level> dpm2, ArrayView<const SiSqThrottle> sq);

// 1.6: one arbiter set.
struct SiArbSet {
  uint32_t dram_timing = 0, dram_timing2 = 0;
  uint8_t refresh_rate = 0, burst_time = 0;
};
[[nodiscard]] SiDpmStatus si_arbiter_set(const SiDpmFacts& facts, uint32_t sclk_10khz, uint32_t mclk_10khz, IAmdSiCiPmBios& bios, SiArbSet* out);
[[nodiscard]] SiDpmStatus si_encode_arbiter_set(const SiArbSet& set, ByteView out);
// The SMC RAM address of arbiter set `index` in the table at `table_start`.
constexpr uint32_t si_arbiter_set_address(uint32_t table_start, uint32_t index) { return table_start + 4 + index * kSiArbSetBytes; }
// si_init_arb_table_index: the table's first word with MC_CG_ARB_FREQ_F1 in bits 31:24.
constexpr uint32_t si_arbiter_index_word(uint32_t word) { return (word & 0x00FFFFFFu) | (uint32_t{kSiMcArbFreqF1} << 24); }

// 1.7: the 2048-byte SMC_SISLANDS_SPLL_DIV_TABLE, big-endian. A failure (nothing written) turns power containment off (the caller's).
[[nodiscard]] SiDpmStatus si_build_spll_table(const SiDpmFacts& facts, IAmdSiCiPmBios& bios, ByteView out);

// 1.8: whether a converted state may use ULV (si_is_state_ulv_compatible).
bool si_ulv_compatible(const SiDpmFacts& facts, const SiPowerState& state, uint32_t current_dispclk_10khz);
// 1.8: the ULV state (one level).
[[nodiscard]] SiDpmStatus si_ulv_state(const SiDpmFacts& facts, const SiLevelContext& ctx, IAmdSiCiPmBios& bios, SiSmcState* out);
// 1.9.
[[nodiscard]] SiDpmStatus si_initial_state(const SiDpmFacts& facts, SiSmcState* out);
[[nodiscard]] SiDpmStatus si_acpi_state(const SiDpmFacts& facts, const SiSmcState& initial, SiSmcState* out);

// A soft register (byte offset) or register write that goes with the table.
struct SiTableWrite {
  uint32_t offset = 0;
  uint32_t value = 0;
};
inline constexpr uint32_t kSiMaxTableWrites = 8;
struct SiStateTable {
  uint8_t thermal_protect_type = 0, system_flags = 0, max_vddc_index = 0, extra_flags = 0;
  uint32_t low_smio[kSiMaxVoltageSteps] = {};
  uint32_t voltage_mask[4] = {}, phase_mask[4] = {};   // SISLANDS_SMC_VOLTAGEMASK_VDDC, MVDD, VDDCI, VDDC_PHASE_SHEDDING
  SiSmcState initial, acpi, ulv, driver;
  bool ulv_used = false;              // the ULV state was built (else it is a copy of the initial state)
  SiArbSet arb_initial, arb_ulv;      // arbiter sets 0 (the boot state's level 0) and 2 (ULV, when used)
  uint32_t soft_count = 0;
  SiTableWrite soft[kSiMaxTableWrites];   // soft registers, in the order the drivers write them
  uint32_t register_count = 0;
  SiTableWrite registers[2];              // CG_ULV_CONTROL / CG_ULV_PARAMETER when ULV is used
};
// si_init_smc_table without the uploads: the header (thermal protection, system and extra flags, the SMIO patterns and masks, the maximum VDDC
// index), the initial and ACPI states, the driver state (a copy of the initial state), the arbiter set of the boot state, ULV and its arbiter
// set when the options allow it, and the soft-register and register writes. `ctx` is the display state at start.
[[nodiscard]] SiDpmStatus si_build_state_table(const SiDpmFacts& facts, const SiLevelContext& ctx, IAmdSiCiPmBios& bios, SiStateTable* out);
// The 3012-byte SISLANDS_SMC_STATETABLE, big-endian (dpm2Params left 0: AmdSiPowerTune writes them).
[[nodiscard]] SiDpmStatus si_encode_state_table(const SiStateTable& table, ByteView out);

// ---------------------------------------------------------------------------------------------------------------------------------------
// The video BIOS services of GFX6 images: ComputeMemoryEnginePLL crev 3 / 5 for the engine dividers (ref_div and the post divider; the
// feedback divider is computed by 1.4 step 2), the rest as on GFX7 (ComputeMemoryClockParam, the internal spread table,
// DynamicMemorySettings with the MC_ARB registers read back, the same offsets on GFX6).
class AmdSiAtomSiPmBios final : public IAmdSiCiPmBios {
 public:
  AmdSiAtomSiPmBios(amd_atom::AmdAtomInterpreter* interpreter, const amd_atom::AmdAtomImage& image, AmdSiRegisterAccess& access,
                    uint32_t firmware_capability)
      : interpreter_(interpreter), image_(image), common_(interpreter, image, access, firmware_capability) {}
  [[nodiscard]] bool engine_dividers(uint32_t sclk_10khz, CiEngineDividers* out) override;
  [[nodiscard]] bool memory_pll(uint32_t mclk_10khz, bool strobe, CiMemoryPll* out) override { return common_.memory_pll(mclk_10khz, strobe, out); }
  [[nodiscard]] bool engine_spread(uint32_t vco_10khz, CiSpread* out) override { return common_.engine_spread(vco_10khz, out); }
  [[nodiscard]] bool memory_spread(uint32_t nominal_10khz, CiSpread* out) override { return common_.memory_spread(nominal_10khz, out); }
  [[nodiscard]] bool arbiter_timing(uint32_t sclk_10khz, uint32_t mclk_10khz, CiArbTiming* out) override {
    return common_.arbiter_timing(sclk_10khz, mclk_10khz, out);
  }

 private:
  amd_atom::AmdAtomInterpreter* interpreter_;
  const amd_atom::AmdAtomImage& image_;
  AmdSiAtomCiPmBios common_;
};

}  // namespace hardware::amd_si
