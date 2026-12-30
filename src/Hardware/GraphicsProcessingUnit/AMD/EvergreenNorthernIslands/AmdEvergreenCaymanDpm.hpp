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

// The Cayman (Northern Islands) DPM of docs/Hardware/AMD/EvergreenNorthernIslands.md 15.7.2 with the structures of the Dpm companion
// section 3 and the CAC weights and clock-gating sequences of the PowerTables companion (sections 1 and 2).
//
// The SMC firmware runs up to sixteen performance levels of one software state. The host fills, in SMC SRAM (big-endian), the state
// table (initial, ACPI, ULV and driver states with the DPM2 power-containment parameters), the SPLL divider table (256 engine clocks
// in 512 x 10 kHz steps), the MC arbiter DRAM timing table (one set per level), the MC register table (AC timings per memory-clock
// range, from the VBIOS), the CAC table (leakage look-up table, window sizes) and the soft registers; programs the CAC weights of the
// hardware CAC manager; and tells the SMC which state to run. The ATOM work goes through IAmdEvergreenCypressAtom (the Cypress DPM's
// interface: engine and memory dividers, the internal spread-spectrum entries, DynamicMemorySettings).
//
// The pure parts (the rules of 15.7.2 and every byte image) are free functions that the tests check against the document;
// AmdEvergreenCaymanDpm runs the enable order, the switch order and the disable.
//
// Thread safety: every public call of AmdEvergreenCaymanDpm takes one mutex.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomVoltage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCypressDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPowerTables.hpp"

namespace hardware::amd_evergreen {

namespace ni_dpm {
inline constexpr uint32_t kMaxLevels = 16;                    // NISLANDS_MAX_SMC_PERFORMANCE_LEVELS_PER_SWSTATE
inline constexpr uint32_t kMaxThresholdLevels = 8;            // the activity thresholds take at most eight levels
inline constexpr uint32_t kSpllEntries = 256, kSpllStep = 512;   // SPLL table: sclk = i x 512 (10 kHz)
inline constexpr uint64_t kSpllFeedbackScale = 16834;         // 15.7.2: the driver's constant (16384 meant), the value it programs
inline constexpr uint8_t kArbInitial = 0, kArbAcpi = 1, kArbUlv = 2, kArbDriver = 3;   // MC arbiter table indices
inline constexpr uint8_t kMcFirstDriverSlot = 2;              // the MC register table's first driver-state set
inline constexpr uint32_t kMcRegisters = 32;                  // SMC_NISLANDS_MC_REGISTER_ARRAY_SIZE
inline constexpr uint32_t kMcSets = 20;                       // SMC_NISLANDS_MC_REGISTER_ARRAY_SET_COUNT
inline constexpr uint32_t kArbSets = 20;                      // SMC_NIslands_MCArbDramTimingRegisters.data
inline constexpr uint32_t kEdcThreshold = 40000, kEdcThreshold6707 = 55000;   // 10 kHz: strobe, EDC and RTT thresholds
inline constexpr uint16_t kEdcThresholdDevice = 0x6707;
inline constexpr uint32_t kMaxPulseSkip = 256;                // NISLANDS_DPM2_MAX_PULSE_SKIP
inline constexpr uint8_t kNearTdpDec = 10, kAboveSafeInc = 5, kBelowSafeInc = 20;
inline constexpr uint32_t kSafeLimitPercent = 80;             // safe power limit = 80 % of near TDP
inline constexpr uint32_t kMaxPsPercentTop = 90, kMaxPsPercentOther = 0;
inline constexpr uint32_t kBoostNumerator = 90, kBoostDenominator = 100;
inline constexpr uint32_t kSqMaxPower = 0x3FFF, kSqMinPower = 0x12, kSqMaxPowerDelta = 0x15, kSqStiSize = 0x1E, kSqLtiRatio = 0xF;
inline constexpr uint32_t kMcCacIndex = 0x9D4;                // MC_CG_CONFIG.INDEX: MC_ARB_CAC_CNTL (0x2750 >> 2) on every channel
inline constexpr uint32_t kLeakageTemperatures = 16, kLeakageVoltages = 16;   // SMC_NISLANDS_LKGE_LUT_NUM_OF_TEMP / _VOLT_ENTRIES
inline constexpr uint32_t kBifEntries = 4;                    // SMC_NISLANDS_BIF_LUT_NUM_OF_ENTRIES
inline constexpr uint32_t kLeakageAt = 516, kLeakageBt = 18, kLeakageAv = 51, kLeakageBv = 2957;   // the coefficients x 1000
inline constexpr uint32_t kLeakageStepMilliC = 8000;          // temperature columns at (i + 1) x 8 C
inline constexpr uint8_t kThermalNislands = 15;               // ATOM_PP_THERMALCONTROLLER_NISLANDS
inline constexpr uint32_t kMaxLeakageEntries = 32;
inline constexpr uint32_t kActivityHysteresis = 5;            // R600_AH_DFLT
inline constexpr uint32_t kUvdActivityHighSpeed = 2, kUvdActivityLowSpeed = 8;
}  // namespace ni_dpm

// ---------------------------------------------------------------------------------------------------------------------------------
// Board, state and the SMC structures as host values.

// One state of up to sixteen levels (each a CyLevel: engine and memory clock, VDDC, VDDCI, the clock info's flags).
struct NiState {
  uint32_t count = 0;
  CyLevel levels[ni_dpm::kMaxLevels];
  bool disallow_on_dc = false;       // ATOM_PPLIB_DISALLOW_ON_DC
  bool uvd = false;                  // a UVD state (btc_is_uvd_state): power containment and CAC stay off, UVD activity values
  uint32_t vclk_10khz = 0, dclk_10khz = 0;
};

// The PowerPlay CAC leakage table (ATOM_PPLIB_CAC_Leakage_Table): per VDDC table index the standardized VDDC and the leakage.
struct NiLeakageTable {
  uint32_t count = 0;
  struct Entry {
    uint16_t vddc = 0;
    uint32_t leakage = 0;
  } entries[ni_dpm::kMaxLeakageEntries];
};

// What the Cayman DPM is set up with, beyond the Cypress board facts (references, voltage tables, thermal controller, platform caps,
// response times, spread spectrum, ACPI state, VDDC range).
struct NiBoard {
  CyBoard base;
  // PowerPlay header 5 (AtomBios.PowerPlay): TDP and near-TDP limits (W), the SQ ramping threshold (10 kHz), the leakage current, the
  // overdrive TDP limit (percent).
  uint32_t tdp_limit = 0, near_tdp_limit = 0, sq_ramping_threshold = 0, cac_leakage = 0;
  uint16_t tdp_od_limit = 0;
  uint32_t tdp_adjustment = 0;       // the user's TDP percentage (0 .. tdp_od_limit)
  bool tdp_adjust_up = false;        // its polarity (the reference always passes "down")
  NiLeakageTable leakage;            // empty: the simplified leakage table cannot be built (CAC and power containment off)
  bool driver_calculated_leakage = false;   // the 15.7.2 formula instead of the PowerPlay table (off, as in the reference driver)
  int32_t leakage_min_temperature_millic = 0;
  // The VBIOS memory-clock table (VRAM_Info 2.1); null: no dynamic AC timing. It must outlive the engine's use.
  const amd_atom::AtomMcRegisterTable* vbios_mc = nullptr;
  bool gfx_clock_gating = true, mg_clock_gating = true, light_sleep = false;
  bool dynamic_pcie_gen2 = true;
  bool uvd_high_speed = true;        // smu_uvd_hs: the UVD activity spacing (2 instead of 8)
  uint32_t stutter_threshold_10khz = 0;   // mclk_stutter_mode_threshold: 0 on Cayman (stutter off)
  // Power containment, CAC and SQ ramping: on when the CAC weight set says so (enable_power_containment_by_default) and not turned off
  // here.
  bool allow_power_containment = true;
};

struct NiDpm2Level {
  uint8_t max_ps = 0, near_tdp_dec = 0, above_safe_inc = 0, below_safe_inc = 0;
};
struct NiSmcLevel {
  uint8_t arb = 0, ac_index = 0, display_watermark = 0, gen2_pcie = 0, strobe_mode = 0, mc_flags = 0;
  uint32_t at = 0, bsp = 0;
  // NISLANDS_SMC_SCLK_VALUE
  uint32_t spll_func_cntl = 0, spll_func_cntl_2 = 0, spll_func_cntl_3 = 0, spll_func_cntl_4 = 0, spll_ss = 0, spll_ss_2 = 0, sclk = 0;
  // NISLANDS_SMC_MCLK_VALUE (vMPLL_FUNC_CNTL, _1, _2 are not used by the Cayman SMC: written 0)
  uint32_t mpll_ad = 0, mpll_ad_2 = 0, mpll_dq = 0, mpll_dq_2 = 0, mclk_pwrmgt = 0, dll_cntl = 0, mpll_ss1 = 0, mpll_ss2 = 0, mclk = 0;
  CySmcVoltage vddc, mvdd, vddci, std_vddc;
  uint8_t state_flags = 0, arb_refresh = 0;
  uint32_t sq_power_throttle = 0, sq_power_throttle_2 = 0;
  NiDpm2Level dpm2;
};
struct NiSmcSwState {
  uint8_t flags = 0;
  uint8_t count = 0;
  NiSmcLevel levels[ni_dpm::kMaxLevels];
};
struct NiDpm2Params {
  uint32_t tdp = 0, near_tdp = 0, safe = 0, boost = 0;   // already scaled for the SMC
};
struct NiSmcStateTable {
  uint8_t thermal_protect_type = 0, system_flags = 0, max_vddc_index = 0, extra_flags = 0;
  uint8_t high_smio[cy_dpm::kMaxVoltageSteps] = {};
  uint32_t low_smio[cy_dpm::kMaxVoltageSteps] = {};
  uint8_t high_mask[4] = {};
  uint32_t low_mask[4] = {};
  NiDpm2Params dpm2;
  NiSmcLevel initial, acpi, ulv;     // the SWSTATE_SINGLE states (level count 1)
  uint8_t initial_flags = 0, acpi_flags = 0, ulv_flags = 0;
  NiSmcSwState driver;
};

// The byte images (big-endian, the layout of smc_layout). False when `out` is not exactly the structure's size.
[[nodiscard]] bool ni_serialize_level(const NiSmcLevel& level, ByteView out);              // 148 bytes
[[nodiscard]] bool ni_serialize_driver_state(const NiSmcSwState& state, ByteView out);     // 4 + 16 x 148 = 2372 bytes
[[nodiscard]] bool ni_serialize_table(const NiSmcStateTable& table, ByteView out);          // 3028 bytes
[[nodiscard]] bool ni_serialize_dpm2_params(const NiDpm2Params& params, ByteView out);      // 16 bytes

// ---------------------------------------------------------------------------------------------------------------------------------
// The rules of 15.7.2.

// PowerTables section 2: XT for 0x6700-0x6703 and 0x6718, LE for 0x6704 and 0x6706-0x6709, PRO otherwise.
const power_tables::CacWeights& ni_cac_weights(uint16_t device_id);
// The strobe, EDC (read and write) and RTT threshold: 55000 for device 0x6707, else 40000 (10 kHz).
uint32_t ni_edc_threshold(uint16_t device_id);
// The level's strobeMode byte (GDDR5): at or below the threshold the strobe ratio | NISLANDS_SMC_STROBE_ENABLE, else the non-strobe
// ratio (the Barts-and-later bounds of cy_mclk_frequency_ratio).
uint8_t ni_strobe_mode(uint32_t mclk_10khz, uint32_t threshold_10khz);
// The engine PLL feedback divider: sclk x reference divider x post divider x 16834 / reference (0 for a zero reference).
uint32_t ni_spll_feedback_divider(uint32_t sclk_10khz, uint32_t reference_divider, uint32_t post_divider, uint32_t reference_10khz);
// One SPLL table entry from a level's SCLK register values: freq = ((fb_div & ~0x1FFF) >> 1) | p_div << 25, ss = (CLK_V >> 6) |
// CLK_S << 20. False when a field does not fit its part of the entry.
[[nodiscard]] bool ni_spll_entry(uint32_t spll_func_cntl, uint32_t spll_func_cntl_3, uint32_t spll_ss, uint32_t spll_ss_2, uint32_t* freq,
                                 uint32_t* ss);
// The R600 activity-threshold helper: for the target activity t, hysteresis h and the engine clocks fh > fl, the thresholds (tl, th).
// False for a zero clock or fl > fh.
[[nodiscard]] bool ni_calculate_at(uint32_t t, uint32_t h, uint32_t fh, uint32_t fl, uint32_t* tl, uint32_t* th);
// The aT words of a state's levels with the BSP and high-BSP period values (one level: CG_R 0xFFFF, CG_L 0). With UVD the targets are
// 1000 x (i x (2 or 8) + 2), else 1000 x (i + 1); a pair the helper refuses gets (i + 1) x 1000 -/+ 50 x 5. False for nine or more
// levels.
[[nodiscard]] bool ni_thresholds(const NiState& state, uint32_t bsp, uint32_t high_bsp, bool uvd, bool uvd_high_speed,
                                 uint32_t at[ni_dpm::kMaxLevels]);
// TDP and near TDP after the user's percentage (polarity up: tdp x (100 + a) / 100 and near + (new - old); down: the reverse). False when
// the adjustment is above the overdrive limit.
[[nodiscard]] bool ni_adjusted_tdp_limits(uint32_t tdp, uint32_t near_tdp, uint16_t od_limit, uint32_t adjustment, bool up,
                                          uint32_t* tdp_out, uint32_t* near_out);
// near x V_med^2 x 90 / (V_high^2 x 100); 0 when V_high is 0 or the result does not fit 32 bits.
uint32_t ni_power_boost_limit(uint32_t near_tdp, uint16_t std_vddc_medium, uint16_t std_vddc_high);
// CG_CAC_CTRL.TID_CNT x ((10^9 / xclk) / 10000); 0 for a zero xclk.
uint32_t ni_power_scaling_factor(uint32_t cg_cac_ctrl, uint32_t xclk_10khz);
// (power x factor) << 2, in the 32-bit arithmetic of the SMC parameters.
inline uint32_t ni_scale_power(uint32_t power, uint32_t factor) { return (power * factor) << 2; }
// The DPM2 values of a state's levels (15.7.2 "Power containment"); `boost` sets the power-boost flag on every level but the top one.
// False when a level's clock is below the previous one or a minimum engine clock comes out 0.
[[nodiscard]] bool ni_dpm2_levels(const NiState& state, bool uvd_active, bool boost, NiSmcSwState* out);
// SQ power ramping: levels at or above the threshold get the ramping values, the others every field at its maximum (also all levels when
// ramping is off).
void ni_sq_ramping(const NiState& state, uint32_t threshold_10khz, bool enabled, NiSmcSwState* out);
// The standardized VDDC of a voltage index: the CAC leakage table's VDDC at that index, else the voltage itself.
uint16_t ni_std_vddc(const NiLeakageTable& leakage, const CySmcVoltage& vddc);

// 32.32 fixed point exp(x) for x in [-20, 20] (outside: false).
[[nodiscard]] bool ni_fixed_exp(int64_t x_q32, int64_t* out_q32);
// The 15.7.2 leakage formula in mW-scale integer units of the reference: I x a_t e^(b_t T) x a_v e^(b_v V) x V with V in mV, T in
// millidegrees C and I the PowerPlay leakage current (all /1000 inside), result x 1000 truncated. False when the computation leaves the
// fixed-point range.
[[nodiscard]] bool ni_leakage_formula(uint16_t vddc_mv, int32_t temperature_millic, uint32_t i_leakage, uint32_t* out);

// The SMC CAC table (PP_NIslands_CACTABLES) as host values.
struct NiCacTable {
  uint32_t bif_lut[ni_dpm::kBifEntries] = {};
  uint32_t leakage_lut[ni_dpm::kLeakageTemperatures][ni_dpm::kLeakageVoltages] = {};
  uint32_t pwr_const = 0, dc_cac = 0, bif_cac = 0;
  uint8_t allow_overflow = 0, mc_write_weight = 0, mc_read_weight = 0, num_win_tdp = 0, l2_num_win_tdp = 0, lts_truncate_n = 0;
};
// The leakage look-up table: simplified (the PowerPlay leakage of each voltage index scaled for the SMC, the same in every temperature
// column; columns past the table get the largest) or driver-calculated (the formula at each VDDC step and temperature (i + 1) x 8 C,
// not below the minimum temperature, scaled and / 1000). False when the simplified table has no entry or a formula value leaves the
// range.
[[nodiscard]] bool ni_leakage_lut(const NiBoard& board, const CyVoltageTable& vddc, uint32_t scaling_factor, NiCacTable* table);
[[nodiscard]] bool ni_serialize_cac_table(const NiCacTable& table, ByteView out);   // 1152 bytes

// The MC register table (Dpm companion section 3): each register with its _LP shadow as s0, the derived EMRS/MRS after MC_SEQ_MISC1 and
// MRS1 after MC_SEQ_RESERVE_M, at most 32 in all; the valid mask over adjacent ranges.
struct NiMcRegisterTable {
  uint32_t last = 0;
  struct Address {
    uint16_t s0 = 0, s1 = 0;
  } addresses[ni_dpm::kMcRegisters];
  uint32_t entry_count = 0;
  struct Entry {
    uint32_t mclk_max = 0;
    uint32_t data[ni_dpm::kMcRegisters] = {};
  } entries[amd_atom::kMaxMcRanges];
  uint32_t valid = 0;
};
enum class NiMcStatus : uint8_t { Ok, NoRanges, TooManyRanges, TooManyRegisters };
const char* ni_mc_status_name(NiMcStatus status);
uint16_t ni_lp_shadow(uint16_t dword_index);
[[nodiscard]] NiMcStatus ni_mc_table(const amd_atom::AtomMcRegisterTable& vbios, uint32_t pmg_cmd_emrs, uint32_t pmg_cmd_mrs,
                                     uint32_t pmg_cmd_mrs1, bool gddr5, NiMcRegisterTable* out);
// The entry whose range holds `mclk` (the last when above every range).
uint32_t ni_mc_entry_for(const NiMcRegisterTable& table, uint32_t mclk_10khz);
// One 128-byte set: the valid registers of the entry packed in order.
[[nodiscard]] bool ni_serialize_mc_set(const NiMcRegisterTable& table, uint32_t entry, ByteView out);
// The 2692-byte table: the count of valid registers, their address pairs, set 0 the boot state's low level's entry, set 1 entry 0,
// sets 2.. the entries of the boot state's levels.
[[nodiscard]] bool ni_serialize_mc_table(const NiMcRegisterTable& table, const NiState& boot, ByteView out);

// ---------------------------------------------------------------------------------------------------------------------------------
// The engine.

enum class NiDpmStatus : uint8_t {
  Ok,
  NotSetUp,
  NotCayman,
  AlreadyEnabled,
  NotEnabled,
  BadVoltageTable,
  BadState,        // no level, more than sixteen, a clock of 0, a voltage the table cannot hold, levels out of order
  NoDivider,
  SmcFirmware,
  NoTables,        // the firmware header lacks a table this DPM needs
  SramFailed,
  SmcFailed,
  SmcBusy,
  SpllTable,       // an SPLL table entry does not fit (or its dividers failed)
  NoScalingFactor, // power containment with CG_CAC_CTRL.TID_CNT or xclk 0
  BadTdp,          // the TDP adjustment is above the overdrive limit
};
const char* ni_dpm_status_name(NiDpmStatus status);

class AmdEvergreenCaymanDpm {
 public:
  AmdEvergreenCaymanDpm(AmdEvergreenHardware& hw, AmdEvergreenSmc& smc, AmdEvergreenSmcSram& sram, IAmdEvergreenCypressAtom& atom)
      : hw_(hw), smc_(smc), sram_(sram), atom_(atom) {}
  AmdEvergreenCaymanDpm(const AmdEvergreenCaymanDpm&) = delete;
  AmdEvergreenCaymanDpm& operator=(const AmdEvergreenCaymanDpm&) = delete;

  // ni_dpm_setup_asic: the board kept, the clock registers saved (CG_SPLL_FUNC_CNTL .. _4, the spread registers, the MPLL registers),
  // GDDR5 and the PCIe gen 2 status read, ACPI power management on.
  void setup(const NiBoard& board, amd_radeon::IAmdRadeonUvdClocks* uvd);

  // The 15.7.2 enable order with `boot` as the initial state.
  [[nodiscard]] NiDpmStatus enable(const AmdEvergreenFirmware& firmware, const NiState& boot);
  // The internal sensor's thermal range (90 .. 120 C) and EnableThermalInterrupt.
  [[nodiscard]] NiDpmStatus late_enable();
  // VC cleared, thermal protection off, power containment and CAC off, spread spectrum off, the thermal auto-throttle source off,
  // dynamic PCIe gen 2 off, clock gating off, DPM stopped, ResetToDefaults, the SMC stopped after the line-buffer sync, the arbiter back
  // on set F0.
  void disable();
  bool enabled() const;

  // The 15.7.2 switch order.
  [[nodiscard]] NiDpmStatus set_state(const NiState& state);
  [[nodiscard]] NiDpmStatus force_level(CyForcedLevel level);
  [[nodiscard]] NiDpmStatus display_changed(uint32_t active_crtc_mask);

  // What the last enable / switch built.
  NiSmcStateTable table() const;
  NiMcRegisterTable mc_table() const;
  NiMcStatus mc_status() const;
  bool dynamic_ac_timing() const;
  bool power_containment() const;   // power containment is configured (it may be off for a UVD state)
  bool cac() const;
  bool sq_ramping() const;
  bool power_containment_active() const;   // TDPClampingActive was answered
  bool cac_active() const;                 // EnableCac was answered
  uint32_t scaling_factor() const;
  NiState current() const;

 private:
  [[nodiscard]] NiDpmStatus sclk_value(uint32_t sclk, NiSmcLevel* level);
  [[nodiscard]] NiDpmStatus mclk_value(uint32_t mclk, bool strobe, bool dll_on, NiSmcLevel* level);
  [[nodiscard]] NiDpmStatus level_value(const CyLevel& in, bool uvd, NiSmcLevel* out);
  [[nodiscard]] NiDpmStatus state_value(const NiState& state, NiSmcSwState* out, uint32_t* boost);
  [[nodiscard]] NiDpmStatus initial_state(const NiState& boot);
  [[nodiscard]] NiDpmStatus acpi_state();
  [[nodiscard]] NiDpmStatus spll_table();
  [[nodiscard]] NiDpmStatus arb_timings(const NiState& state, uint8_t first_set);
  [[nodiscard]] bool cac_tables();
  void cac_manager();
  [[nodiscard]] NiDpmStatus tdp_limits(const NiState& state);
  [[nodiscard]] uint32_t boost_limit(const NiState& state, uint32_t near_tdp) const;
  void copy_arb_set(uint8_t from, uint8_t to);
  [[nodiscard]] bool mc_registers();
  void program_response_times();
  void clock_gating(bool enable);
  void spread_spectrum(bool on);
  void dynamic_pcie_gen2(bool on);
  [[nodiscard]] bool power_containment_on(const NiState& state, bool on);
  [[nodiscard]] bool smc_cac_on(const NiState& state, bool on);
  void stop_smc();
  [[nodiscard]] bool soft_register(uint32_t offset, uint32_t value);
  [[nodiscard]] bool message(uint8_t id);
  [[nodiscard]] bool message(uint8_t id, uint32_t parameter);
  [[nodiscard]] bool restrict_levels();
  void set_uvd(const NiState& state);
  void update(uint32_t reg, uint32_t mask, uint32_t value);
  uint32_t read(uint32_t reg);
  void write(uint32_t reg, uint32_t value);
  [[nodiscard]] NiDpmStatus enable_locked(const AmdEvergreenFirmware& firmware, const NiState& boot);
  [[nodiscard]] NiDpmStatus set_state_locked(const NiState& state);

  AmdEvergreenHardware& hw_;
  AmdEvergreenSmc& smc_;
  AmdEvergreenSmcSram& sram_;
  IAmdEvergreenCypressAtom& atom_;
  amd_radeon::IAmdRadeonUvdClocks* uvd_ = nullptr;
  mutable kernel::Mutex lock_;
  bool set_up_ = false, enabled_ = false;
  NiBoard board_;
  struct Clocks {
    uint32_t spll_func_cntl = 0, spll_func_cntl_2 = 0, spll_func_cntl_3 = 0, spll_func_cntl_4 = 0, spll_ss = 0, spll_ss_2 = 0;
    uint32_t mpll_ad = 0, mpll_ad_2 = 0, mpll_dq = 0, mpll_dq_2 = 0, mclk_pwrmgt = 0, dll_cntl = 0, mpll_ss1 = 0, mpll_ss2 = 0;
  } clocks_;
  bool gddr5_ = false, pcie_gen2_ = false, boot_in_gen2_ = false;
  uint32_t xclk_ = 0, edc_threshold_ = 0;
  uint32_t bsp_ = 0, high_bsp_ = 0, dsp_ = 0, psp_ = 0;
  bool vddc_control_ = false, vddci_control_ = false;
  bool dynamic_ac_timing_ = false;
  bool power_containment_ = false, cac_ = false, sq_ramping_ = false, long_term_average_ = false;
  bool pc_active_ = false, cac_active_ = false;
  bool uvd_active_ = false;
  uint32_t scaling_factor_ = 0;
  NiMcStatus mc_status_ = NiMcStatus::NoRanges;
  uint16_t state_table_ = 0, soft_registers_ = 0, mc_register_table_ = 0, arb_table_ = 0, cac_table_ = 0, spll_table_ = 0;
  const power_tables::CacWeights* weights_ = nullptr;
  NiSmcStateTable table_;
  NiSmcSwState pending_;
  NiMcRegisterTable mc_;
  NiCacTable cac_table_values_;
  NiState boot_, current_;
  // Image buffers (kept here rather than on the stack: the largest is 3 KB).
  uint8_t image_[smc_layout::nislands_smc_statetable::kSize];
  uint8_t mc_image_[smc_layout::smc_nislands_mcregisters::kSize];
};

}  // namespace hardware::amd_evergreen
