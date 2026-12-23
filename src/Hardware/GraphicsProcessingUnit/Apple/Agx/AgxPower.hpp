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

// The power configuration of the AGX GPU node (Agx.md 15.2) and the quantities derived from it (8.5).
//
// The properties are read once at probe from the devicetree: the performance states of `operating-points-v2` (and on T602x of
// `apple,cs-opp` and `apple,afr-opp`), the power zones, the leakage coefficients and the `apple,*` controller parameters with their
// defaults. A required property that is missing or malformed fails with Invalid (EINVAL), as the reference driver does.
//
// Floating-point properties hold one 32-bit cell with the IEEE single bit pattern (see the status file: the document does not state the
// encoding); every float is carried as its bit pattern (the AArch64 kernel has no floating-point registers).
#pragma once
#include <stdint.h>
#include "AgxChip.hpp"
#include "AgxStatus.hpp"
#include "Hardware/Driver/Fdt.hpp"

namespace hardware::agx {

inline constexpr uint32_t kMaxPerfStates = 16;     // HwDataB frequencies[0x10]
inline constexpr uint32_t kMaxCsStates = 16, kMaxAfrStates = 8;   // HwDataBAuxPStates
inline constexpr uint32_t kMaxVoltages = 8;        // voltages[.][8]: one per cluster
inline constexpr uint32_t kMaxDieVoltages = 2;     // the CS and AFR rails: one per die
inline constexpr uint32_t kMaxPowerZones = 5;

struct AgxPerfState {
  uint64_t freq_hz = 0;
  uint32_t volt_mv[kMaxVoltages] = {};   // opp-microvolt / 1000, one per cluster (or die), padded with the first value
  uint32_t volt_count = 0;               // values the devicetree gave
  uint32_t power_mw = 0;                 // opp-microwatt / 1000 (0 for the CS and AFR rails)
};

struct AgxPowerZone {
  uint32_t target = 0, target_offset = 0, filter_tc = 0;
};

struct AgxPowerConfig {
  AgxPerfState perf_states[kMaxPerfStates];
  uint32_t perf_state_count = 0;
  bool has_csafr = false;   // T602x
  AgxPerfState cs_states[kMaxCsStates];
  uint32_t cs_state_count = 0;
  AgxPerfState afr_states[kMaxAfrStates];
  uint32_t afr_state_count = 0;
  uint32_t leak_coef_cs[kMaxDieVoltages] = {}, leak_coef_afr[kMaxDieVoltages] = {};   // F32 bits
  uint32_t csafr_min_sram_microvolt = 0;
  AgxPowerZone power_zones[kMaxPowerZones];
  uint32_t power_zone_count = 0;
  uint32_t core_leak_coef[kMaxVoltages] = {}, sram_leak_coef[kMaxVoltages] = {};   // F32 bits, one per maximum cluster

  uint32_t max_power_mw = 0, max_freq_mhz = 0;
  uint32_t perf_base_pstate = 1, perf_max_pstate = 0;
  uint32_t min_sram_microvolt = 0;

  // The scalar parameters of 15.2. F32 bits where the comment says so.
  uint32_t power_sample_period = 0;
  uint32_t avg_power_filter_tc_ms = 0, avg_power_ki_only = 0 /*F32*/, avg_power_kp = 0 /*F32*/, avg_power_min_duty_cycle = 0,
           avg_power_target_filter_tc = 0;
  uint32_t fast_die0_integral_gain = 0 /*F32*/, fast_die0_proportional_gain = 0 /*F32*/, fast_die0_prop_tgt_delta = 0, fast_die0_release_temp = 0;
  uint32_t fender_idle_off_delay_ms = 0, fw_early_wake_timeout_ms = 0, idle_off_delay_ms = 0, idle_off_standby_timer = 0;
  uint32_t perf_boost_ce_step = 0, perf_boost_min_util = 0, perf_filter_drop_threshold = 0, perf_filter_time_constant = 0,
           perf_filter_time_constant2 = 0, perf_integral_gain = 0 /*F32*/, perf_integral_gain2 = 0 /*F32*/, perf_integral_min_clamp = 0,
           perf_proportional_gain = 0 /*F32*/, perf_proportional_gain2 = 0 /*F32*/, perf_reset_iters = 0, perf_tgt_utilization = 0;
  uint32_t ppm_filter_time_constant_ms = 0, ppm_ki = 0 /*F32*/, ppm_kp = 0 /*F32*/;
  uint32_t pwr_filter_time_constant = 0, pwr_integral_gain = 0 /*F32*/, pwr_integral_min_clamp = 0, pwr_min_duty_cycle = 0,
           pwr_proportional_gain = 0 /*F32*/, pwr_sample_period_aic_clks = 0;
  int32_t se_engagement_criteria = 0;
  uint32_t se_filter_time_constant = 0, se_filter_time_constant_1 = 0, se_inactive_threshold = 0, se_ki = 0 /*F32*/, se_ki_1 = 0 /*F32*/,
           se_kp = 0 /*F32*/, se_kp_1 = 0 /*F32*/, se_reset_criteria = 0;
};

// The quantities of Agx.md 8.5. Integer divisions truncate; the 1 / x coefficients are F32 bits.
struct AgxDerivedPower {
  uint32_t period_ms = 0;
  uint32_t period_s = 0;                 // F32: period_ms / 1000
  uint32_t base_clock_khz = 24000;
  uint32_t clocks_per_period_coarse = 0;
  uint32_t v_clocks_per_period = 0;
  uint32_t base_ps = 0, max_ps = 0, base_ps_scaled = 0, max_ps_scaled = 0, boost_ps_count = 0;
  uint32_t ppm_filter_tc_periods = 0, ppm_filter_tc_ms_rounded = 0, ppm_filter_a = 0;
  uint32_t perf_filter_a = 0, perf_filter_a2 = 0;
  uint32_t avg_power_target_filter_a = 0;
  uint32_t avg_power_filter_tc_periods = 0, avg_power_filter_tc_ms_rounded = 0, avg_power_filter_a = 0;
  uint32_t pwr_filter_a = 0;
  uint32_t filter_a = 0, filter_1_a = 0;
};

// Reads the power configuration of the GPU node `gpu` (15.2) for chip `chip`. Invalid for a required property that is missing or
// malformed: an empty or missing performance-state table, a state whose opp-microvolt does not have one value per maximum cluster (per
// die for the CS and AFR rails), more states than InitData holds, power zones that are not triples or more than five, leakage
// coefficients that are not one per maximum cluster (per die), a base state past the last one, or a zero time constant or sample
// period (they are divisors in 8.5).
[[nodiscard]] Status agx_read_power_config(const driver::FdtReader& tree, driver::FdtNode gpu, const ChipConfig& chip, AgxPowerConfig* out,
                                           const char** failure);

// The quantities of 8.5 from a configuration agx_read_power_config() accepted.
AgxDerivedPower agx_derive_power(const AgxPowerConfig& power);

}  // namespace hardware::agx
