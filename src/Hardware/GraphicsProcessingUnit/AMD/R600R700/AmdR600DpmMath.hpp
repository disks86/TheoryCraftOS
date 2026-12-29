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

// The arithmetic of the RV6xx / RS780 DPM programming (docs/Hardware/AMD/R600R700.Dpm.md sections 3, 4, 5.2, 5.4 and 5.7): the
// driver's default tuning constants, the activity sample period, the delay counts, the activity thresholds, the trend coefficients,
// the engine-clock stepping table and the memory-timing ratios. Everything here is a pure function of its inputs: the sequences that
// write the results (5.5 enable, 5.6 state change, 5.9 disable) take these values and touch the registers.
//
// Clocks are in 10 kHz units, times in microseconds. Arithmetic is done in 64 bits; a result that does not fit its register field is
// refused (false) instead of being cut by the field mask, so a wrong divider can never reach the PLL.
#pragma once
#include <stdint.h>

namespace hardware::amd_r600 {

// Section 3.
namespace dpm_default {
inline constexpr uint32_t kR600Asi = 10000;                 // activity sample interval, RV6xx (us)
inline constexpr uint32_t kRs780Bsp = 0x41EB, kRs780Bsu = 2;
inline constexpr uint32_t kHysteresis = 5;                  // R600_AH_DFLT, percent
inline constexpr uint32_t kR600Rlp = 25, kR600Rmp = 65, kR600Lhp = 40, kR600Lmp = 15;
inline constexpr uint32_t kRv770Rlp = 10, kRv770Rmp = 25, kRv770Lhp = 25, kRv770Lmp = 10;
inline constexpr uint32_t kTrendAuto = 0;
inline constexpr uint32_t kTrendCoefficient0 = 0x24, kTrendCoefficient = 0x22;
inline constexpr uint32_t kTrendCoefficients = 15;
inline constexpr uint32_t kR600Vrc = 0x0000C003, kRv770Vrc = 0x003F, kRs780CgFtv = 0x0303000F;
inline constexpr uint32_t kResponseTime = 1000;
inline constexpr uint32_t kVoltageResponseUnit = 3;          // R600_VRU_DFLT
inline constexpr uint32_t kSpllStepTime = 0x1000, kSpllStepUnit = 3;
inline constexpr uint32_t kTpu = 0, kTpc = 0x200;
inline constexpr uint32_t kSstu = 0, kSst = 0xC8;
inline constexpr uint32_t kGicst = 0x200;
inline constexpr uint32_t kFct = 0x400, kFctu = 0;
inline constexpr uint32_t kCtxCgtt3dRphc = 0x20, kCtxCgtt3dRsdc = 0x40;
inline constexpr uint32_t kVddc3dOorPhc = 0x100, kVddc3dOorSdc = 7, kVddc3dOorSu = 0;
inline constexpr uint32_t kMpllLockTime = 100, kMpllResetTime = 150;
inline constexpr uint32_t kVcoStepPercent = 20, kEndingVcoStepPercent = 5;
inline constexpr uint32_t kReferenceDivider = 4;
inline constexpr uint32_t kRv770Asi = 1000, kRv770Hasi = 200000;
inline constexpr uint32_t kRv770MgcgttLocal0 = 0x00100000, kRv7xxMgcgttLocal0 = 0;
inline constexpr uint32_t kRv770MgcgttLocal1 = 0xFFFF0000;   // written as value & 0xFFFFCFFF
inline constexpr uint32_t kRv770MgcgCgtsSmCtrl = 0x55940000;
inline constexpr uint32_t kTempRangeMin = 90000, kTempRangeMax = 120000;   // milli-degrees C
inline constexpr uint32_t kEngineSteps = 20, kMemoryEntries = 4, kVoltageEntries = 4;
}  // namespace dpm_default

// Section 4: the CG_BSP period value and unit from a sample interval (us) and the reference clock. False for a zero reference or
// an interval so long that the unit would not fit BSU (4 bits).
struct AmdR600DpmPeriod {
  uint32_t bsp = 0, bsu = 0;
  uint32_t register_value() const;   // CG_BSP
};
[[nodiscard]] bool dpm_period(uint32_t interval_us, uint32_t reference_10khz, AmdR600DpmPeriod* out);

// Section 4: a threshold percentage in CG_RT / CG_LT units for period value `bsp` (p x BSP / 200).
uint32_t dpm_threshold_units(uint32_t percent, uint32_t bsp);

// Section 4: a delay of `t_us` at the reference clock in steps of 4^unit cycles.
uint64_t dpm_delay_count(uint32_t t_us, uint32_t reference_10khz, uint32_t unit);
// Section 4 / 5.5 step 6: VID_RT with VID_CRTU = 3, VID_CRT from the voltage response time, BRT from the back-bias response time (the
// count + 0x1F, shifted right by 5). False when either value does not fit its field.
[[nodiscard]] bool dpm_vid_rt(uint32_t voltage_response_us, uint32_t backbias_response_us, uint32_t reference_10khz, uint32_t* out);

// Section 3 / 4: CG_FFCT_i (i < 15) with the default up and down trend coefficients.
uint32_t dpm_trend_coefficient(uint32_t index);

// Section 5.7: the activity thresholds (percent) of the RV6xx levels from their engine clocks. lp[0] = 0 and rp[2] = 100; the other
// values come from the pair formula and are clamped to 0..100 (the reference stores them in a byte; see the status file). A pair whose
// denominator is 0 leaves its two values 0.
struct AmdR600ActivityThresholds {
  int32_t lp[3] = {}, rp[3] = {};
  // CG_RT (low to medium rp[0], medium to high rp[1]) and CG_LT (high to medium lp[2], medium to low lp[1]) in units of `bsp`.
  uint32_t cg_rt(uint32_t bsp) const;
  uint32_t cg_lt(uint32_t bsp) const;
};
AmdR600ActivityThresholds rv6xx_activity_thresholds(uint32_t sclk_low, uint32_t sclk_medium, uint32_t sclk_high);
// Dpm 7.5: the same pair formula with the R7xx defaults (RLP 10, RMP 25, LHP 25, LMP 10): lp[1]/rp[0] from (low, medium) with LMP/RLP,
// lp[2]/rp[1] from (medium, high) with LHP/RMP, lp[0] = 0, rp[2] = 100.
AmdR600ActivityThresholds rv770_activity_thresholds(uint32_t sclk_low, uint32_t sclk_medium, uint32_t sclk_high);

// Section 5.2: what ATOM's COMPUTE_ENGINE_PLL_PARAM returns for one engine clock.
struct AmdR600EngineDividers {
  uint32_t ref_div = 0, fb_div = 0;
  uint32_t post_div_high = 0, post_div_low = 0;   // nibbles
  bool post_div_enabled = false;
};
// A VCO frequency and a post divider.
struct AmdR600SclkPair {
  uint32_t vco = 0, post_div = 1;
  bool operator==(const AmdR600SclkPair& o) const { return vco == o.vco && post_div == o.post_div; }
};
// Section 5.2 steps 1-2: the pair of engine clock `clock`.
AmdR600SclkPair sclk_pair(uint32_t clock, const AmdR600EngineDividers& dividers);

// The fixed inputs of step encoding: the engine PLL reference divider of 5.1, the reference clock and the feedback divider scale
// (1 from RV670 on, else 0).
struct AmdR600StepContext {
  uint32_t ref_div = dpm_default::kReferenceDivider;
  uint32_t reference_10khz = 0;
  uint32_t fb_scale = 0;
};
struct AmdR600StepEntry {
  uint32_t part1 = 0, part2 = 0;   // SCLK_FREQ_SETTING_STEP_i_PART1 / PART2
};
// Section 5.2 steps 3-6. False when the reference clock is 0 or a field (feedback 8 bits, reference divider 1-8, post divider up to
// 32, step time 13 bits) cannot hold the value.
[[nodiscard]] bool encode_sclk_step(const AmdR600SclkPair& pair, const AmdR600StepContext& context, AmdR600StepEntry* out);
// Section 5.2: the step-time count (step time 0x1000 x reference divider in steps of 4^3 reference cycles, rounded up).
uint32_t sclk_step_time(uint32_t ref_div);
// The engine step register offsets of entry i (< 20).
constexpr uint32_t sclk_step_part1(uint32_t i) { return 0x648 + 8 * i; }
constexpr uint32_t sclk_step_part2(uint32_t i) { return 0x64C + 8 * i; }

// Section 5.2 "Generating the steps": the pairs written from clock pair `from` to `to`, starting at entry `start`. `pairs[k]` goes to
// entry start + k; the last one is the entry of the level that runs `to`. False when the walk would need more than the 20 entries.
struct AmdR600StepList {
  uint32_t start = 0, count = 0;
  AmdR600SclkPair pairs[dpm_default::kEngineSteps];
  uint32_t last_entry() const { return start + count - 1; }
};
[[nodiscard]] bool generate_sclk_steps(const AmdR600SclkPair& from, const AmdR600SclkPair& to, uint32_t start, AmdR600StepList* out);
// Section 5.2: the STEP_0_SPLL_ENTRY_VALID entries cleared when entries i and j are kept (i + 1 to j - 1).
struct AmdR600StepRange {
  uint32_t first = 0, count = 0;
};
AmdR600StepRange sclk_steps_to_invalidate(uint32_t i, uint32_t j);

// Section 5.4: the memory-timing values of a state. `sclk` are the engine clocks of low, medium and high.
struct AmdR600MemoryTiming {
  uint32_t high_clock = 0;   // the engine clock ATOM's SetEngineDramTimings is given
  uint32_t sqm_ratio = 0;    // SQM_RATIO
  uint32_t refresh_rate = 0; // ARB_RFSH_RATE
};
// False when an engine clock is 0 or a ratio does not fit its 8-bit field.
[[nodiscard]] bool rv6xx_memory_timing(const uint32_t (&sclk)[3], uint32_t ramcfg, uint32_t mc_seq_reserve_m, AmdR600MemoryTiming* out);
// Section 5.4: the refresh value for engine clock `sclk`, saturated to 0..0xFF.
uint32_t rv6xx_refresh_value(uint32_t sclk, uint32_t ramcfg, uint32_t mc_seq_reserve_m);

// Dpm 5.6 step 8 (round_to_true_voltage of the reference): at or below the minimum the minimum, at or above the maximum the maximum,
// else the minimum plus whole steps (rounded down). False for a zero step or an empty range.
[[nodiscard]] bool round_voltage(uint16_t nominal, uint16_t min_mv, uint16_t max_mv, uint16_t step, uint16_t* out);

}  // namespace hardware::amd_r600
