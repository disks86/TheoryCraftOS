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

#include "AgxPower.hpp"
#include "AgxFloat.hpp"

namespace hardware::agx {

using driver::FdtNode;
using driver::FdtReader;

namespace {

// One scalar property of 15.2: where it goes, whether it is required, and its default (F32 bits for a float property).
struct ScalarProperty {
  const char* name;
  uint32_t AgxPowerConfig::*field;
  bool required;
  uint32_t fallback;
};

constexpr ScalarProperty kScalars[] = {
    {"apple,power-sample-period", &AgxPowerConfig::power_sample_period, true, 0},
    {"apple,perf-base-pstate", &AgxPowerConfig::perf_base_pstate, false, 1},
    {"apple,min-sram-microvolt", &AgxPowerConfig::min_sram_microvolt, true, 0},
    {"apple,avg-power-filter-tc-ms", &AgxPowerConfig::avg_power_filter_tc_ms, true, 0},
    {"apple,avg-power-ki-only", &AgxPowerConfig::avg_power_ki_only, true, 0},
    {"apple,avg-power-kp", &AgxPowerConfig::avg_power_kp, true, 0},
    {"apple,avg-power-min-duty-cycle", &AgxPowerConfig::avg_power_min_duty_cycle, true, 0},
    {"apple,avg-power-target-filter-tc", &AgxPowerConfig::avg_power_target_filter_tc, true, 0},
    {"apple,fast-die0-integral-gain", &AgxPowerConfig::fast_die0_integral_gain, true, 0},
    {"apple,fast-die0-proportional-gain", &AgxPowerConfig::fast_die0_proportional_gain, true, 0},
    {"apple,fast-die0-prop-tgt-delta", &AgxPowerConfig::fast_die0_prop_tgt_delta, false, 0},
    {"apple,fast-die0-release-temp", &AgxPowerConfig::fast_die0_release_temp, false, 80},
    {"apple,fender-idle-off-delay-ms", &AgxPowerConfig::fender_idle_off_delay_ms, false, 40},
    {"apple,fw-early-wake-timeout-ms", &AgxPowerConfig::fw_early_wake_timeout_ms, false, 5},
    {"apple,idle-off-delay-ms", &AgxPowerConfig::idle_off_delay_ms, false, 2},
    {"apple,perf-boost-ce-step", &AgxPowerConfig::perf_boost_ce_step, false, 25},
    {"apple,perf-boost-min-util", &AgxPowerConfig::perf_boost_min_util, false, 100},
    {"apple,perf-filter-drop-threshold", &AgxPowerConfig::perf_filter_drop_threshold, true, 0},
    {"apple,perf-filter-time-constant", &AgxPowerConfig::perf_filter_time_constant, true, 0},
    {"apple,perf-filter-time-constant2", &AgxPowerConfig::perf_filter_time_constant2, true, 0},
    {"apple,perf-integral-gain", &AgxPowerConfig::perf_integral_gain, false, 0x40FCA970},       // 7.8956833
    {"apple,perf-integral-gain2", &AgxPowerConfig::perf_integral_gain2, true, 0},
    {"apple,perf-integral-min-clamp", &AgxPowerConfig::perf_integral_min_clamp, true, 0},
    {"apple,perf-proportional-gain", &AgxPowerConfig::perf_proportional_gain, false, 0x416B53D1},   // 14.707963
    {"apple,perf-proportional-gain2", &AgxPowerConfig::perf_proportional_gain2, true, 0},
    {"apple,perf-reset-iters", &AgxPowerConfig::perf_reset_iters, false, 6},
    {"apple,perf-tgt-utilization", &AgxPowerConfig::perf_tgt_utilization, true, 0},
    {"apple,ppm-filter-time-constant-ms", &AgxPowerConfig::ppm_filter_time_constant_ms, true, 0},
    {"apple,ppm-ki", &AgxPowerConfig::ppm_ki, true, 0},
    {"apple,ppm-kp", &AgxPowerConfig::ppm_kp, true, 0},
    {"apple,pwr-filter-time-constant", &AgxPowerConfig::pwr_filter_time_constant, false, 313},
    {"apple,pwr-integral-gain", &AgxPowerConfig::pwr_integral_gain, false, 0x3CA59586},      // 0.0202129
    {"apple,pwr-integral-min-clamp", &AgxPowerConfig::pwr_integral_min_clamp, false, 0},
    {"apple,pwr-min-duty-cycle", &AgxPowerConfig::pwr_min_duty_cycle, true, 0},
    {"apple,pwr-proportional-gain", &AgxPowerConfig::pwr_proportional_gain, false, 0x40A90FDB},  // 5.2831855
    {"apple,se-filter-time-constant", &AgxPowerConfig::se_filter_time_constant, false, 9},
    {"apple,se-filter-time-constant-1", &AgxPowerConfig::se_filter_time_constant_1, false, 3},
    {"apple,se-inactive-threshold", &AgxPowerConfig::se_inactive_threshold, false, 2500},
    {"apple,se-ki", &AgxPowerConfig::se_ki, false, 0xC2480000},       // -50.0
    {"apple,se-ki-1", &AgxPowerConfig::se_ki_1, false, 0xC2C80000},   // -100.0
    {"apple,se-kp", &AgxPowerConfig::se_kp, false, 0xC0A00000},       // -5.0
    {"apple,se-kp-1", &AgxPowerConfig::se_kp_1, false, 0xC1200000},   // -10.0
    {"apple,se-reset-criteria", &AgxPowerConfig::se_reset_criteria, false, 50},
};

// A property of exactly one cell. Absent: `fallback` unless required (false then); present with another length: false.
[[nodiscard]] bool read_cell(const FdtReader& tree, FdtNode node, const char* name, bool required, uint32_t fallback, uint32_t* out) {
  ConstByteView value;
  if (!tree.property(node, name, &value)) {
    *out = fallback;
    return !required;
  }
  if (value.size() != 4) [[unlikely]] return false;
  return FdtReader::cell(value, 0, out);
}

// A list of `count` cells; false unless the property has exactly that many.
[[nodiscard]] bool read_cells(const FdtReader& tree, FdtNode node, const char* name, uint32_t count, uint32_t* out) {
  ConstByteView value;
  if (!tree.property(node, name, &value) || value.size() != uint64_t{count} * 4) [[unlikely]] return false;
  for (uint32_t i = 0; i < count; ++i)
    if (!FdtReader::cell(value, i, &out[i])) [[unlikely]] return false;
  return true;
}

// An OPP table (`operating-points-v2` style): the node `property` points to, one state per child in tree order. `voltages`: the number of
// opp-microvolt values each state must have; `with_power`: opp-microwatt is required.
[[nodiscard]] bool read_opp_table(const FdtReader& tree, FdtNode gpu, const char* property, uint32_t voltages, bool with_power, AgxPerfState* states,
                                  uint32_t capacity, uint32_t* count) {
  uint32_t phandle = 0;
  if (!read_cell(tree, gpu, property, true, 0, &phandle) || phandle == 0) [[unlikely]] return false;
  const FdtNode table = tree.by_phandle(phandle);
  if (!table.valid()) [[unlikely]] return false;
  uint32_t n = 0;
  for (FdtNode opp = tree.first_child(table); opp.valid(); opp = tree.next_sibling(opp)) {
    if (n == capacity) [[unlikely]] return false;
    AgxPerfState& state = states[n];
    ConstByteView hz;
    if (!tree.property(opp, "opp-hz", &hz)) [[unlikely]] return false;
    if (hz.size() == 8) {
      if (!FdtReader::cells(hz, 0, 2, &state.freq_hz)) [[unlikely]] return false;
    } else if (hz.size() == 4) {
      uint32_t low = 0;
      if (!FdtReader::cell(hz, 0, &low)) [[unlikely]] return false;
      state.freq_hz = low;
    } else [[unlikely]] {
      return false;
    }
    uint32_t microvolts[kMaxVoltages] = {};
    if (voltages == 0 || voltages > kMaxVoltages || !read_cells(tree, opp, "opp-microvolt", voltages, microvolts)) [[unlikely]] return false;
    state.volt_count = voltages;
    for (uint32_t i = 0; i < kMaxVoltages; ++i) state.volt_mv[i] = (i < voltages ? microvolts[i] : microvolts[0]) / 1000;
    state.power_mw = 0;
    if (with_power) {
      uint32_t microwatts = 0;
      if (!read_cell(tree, opp, "opp-microwatt", true, 0, &microwatts)) [[unlikely]] return false;
      state.power_mw = microwatts / 1000;
    }
    ++n;
  }
  if (n == 0) [[unlikely]] return false;
  *count = n;
  return true;
}

}  // namespace

Status agx_read_power_config(const FdtReader& tree, FdtNode gpu, const ChipConfig& chip, AgxPowerConfig* out, const char** failure) {
  AgxPowerConfig config;
  const char* what = "operating-points-v2";
  auto fail = [&](const char* item) {
    if (failure) *failure = item;
    return Status::Invalid;
  };
  if (!read_opp_table(tree, gpu, "operating-points-v2", chip.max_num_clusters, true, config.perf_states, kMaxPerfStates, &config.perf_state_count))
      [[unlikely]]
    return fail(what);

  if (chip.has_csafr) {
    config.has_csafr = true;
    if (chip.num_dies == 0 || chip.num_dies > kMaxDieVoltages) [[unlikely]] return fail("num_dies");
    if (!read_opp_table(tree, gpu, "apple,cs-opp", chip.num_dies, false, config.cs_states, kMaxCsStates, &config.cs_state_count)) [[unlikely]]
      return fail("apple,cs-opp");
    if (!read_opp_table(tree, gpu, "apple,afr-opp", chip.num_dies, false, config.afr_states, kMaxAfrStates, &config.afr_state_count)) [[unlikely]]
      return fail("apple,afr-opp");
    if (!read_cells(tree, gpu, "apple,cs-leak-coef", chip.num_dies, config.leak_coef_cs)) [[unlikely]] return fail("apple,cs-leak-coef");
    if (!read_cells(tree, gpu, "apple,afr-leak-coef", chip.num_dies, config.leak_coef_afr)) [[unlikely]] return fail("apple,afr-leak-coef");
    if (!read_cell(tree, gpu, "apple,csafr-min-sram-microvolt", true, 0, &config.csafr_min_sram_microvolt)) [[unlikely]]
      return fail("apple,csafr-min-sram-microvolt");
  }

  // Power zones: (target, offset, filter time constant) triples, at most five.
  ConstByteView zones;
  if (tree.property(gpu, "apple,power-zones", &zones)) {
    const uint64_t cells = zones.size() / 4;
    if (zones.size() % 12 != 0 || cells > 3 * kMaxPowerZones) [[unlikely]] return fail("apple,power-zones");
    config.power_zone_count = static_cast<uint32_t>(cells / 3);
    for (uint32_t i = 0; i < config.power_zone_count; ++i) {
      AgxPowerZone& zone = config.power_zones[i];
      if (!FdtReader::cell(zones, 3 * i, &zone.target) || !FdtReader::cell(zones, 3 * i + 1, &zone.target_offset) ||
          !FdtReader::cell(zones, 3 * i + 2, &zone.filter_tc)) [[unlikely]]
        return fail("apple,power-zones");
    }
  }

  if (chip.max_num_clusters == 0 || chip.max_num_clusters > kMaxVoltages) [[unlikely]] return fail("max_num_clusters");
  if (!read_cells(tree, gpu, "apple,core-leak-coef", chip.max_num_clusters, config.core_leak_coef)) [[unlikely]] return fail("apple,core-leak-coef");
  if (!read_cells(tree, gpu, "apple,sram-leak-coef", chip.max_num_clusters, config.sram_leak_coef)) [[unlikely]] return fail("apple,sram-leak-coef");

  for (const ScalarProperty& property : kScalars)
    if (!read_cell(tree, gpu, property.name, property.required, property.fallback, &(config.*property.field))) [[unlikely]] return fail(property.name);
  if (!read_cell(tree, gpu, "apple,idleoff-standby-timer", false, chip.idle_off_standby_timer_default, &config.idle_off_standby_timer)) [[unlikely]]
    return fail("apple,idleoff-standby-timer");
  uint32_t engagement = 0;
  if (!read_cell(tree, gpu, "apple,se-engagement-criteria", false, 0xFFFFFFFFu, &engagement)) [[unlikely]] return fail("apple,se-engagement-criteria");
  config.se_engagement_criteria = static_cast<int32_t>(engagement);
  if (!read_cell(tree, gpu, "apple,pwr-sample-period-aic-clks", false, 24000 * config.power_sample_period, &config.pwr_sample_period_aic_clks))
      [[unlikely]]
    return fail("apple,pwr-sample-period-aic-clks");

  // Divisors of 8.5 and the state indices.
  if (config.power_sample_period == 0) [[unlikely]] return fail("apple,power-sample-period");
  if (config.ppm_filter_time_constant_ms / config.power_sample_period == 0) [[unlikely]] return fail("apple,ppm-filter-time-constant-ms");
  if (config.avg_power_filter_tc_ms / config.power_sample_period == 0) [[unlikely]] return fail("apple,avg-power-filter-tc-ms");
  if (config.perf_filter_time_constant == 0) [[unlikely]] return fail("apple,perf-filter-time-constant");
  if (config.perf_filter_time_constant2 == 0) [[unlikely]] return fail("apple,perf-filter-time-constant2");
  if (config.avg_power_target_filter_tc == 0) [[unlikely]] return fail("apple,avg-power-target-filter-tc");
  if (config.pwr_filter_time_constant == 0) [[unlikely]] return fail("apple,pwr-filter-time-constant");
  if (config.se_filter_time_constant == 0) [[unlikely]] return fail("apple,se-filter-time-constant");
  if (config.se_filter_time_constant_1 == 0) [[unlikely]] return fail("apple,se-filter-time-constant-1");
  for (uint32_t i = 0; i < config.power_zone_count; ++i)
    if (config.power_zones[i].filter_tc == 0) [[unlikely]] return fail("apple,power-zones");

  config.perf_max_pstate = config.perf_state_count - 1;
  if (config.perf_base_pstate > config.perf_max_pstate) [[unlikely]] return fail("apple,perf-base-pstate");
  for (uint32_t i = 0; i < config.perf_state_count; ++i) {
    const AgxPerfState& state = config.perf_states[i];
    const uint64_t mhz = state.freq_hz / 1000000;
    if (mhz > 0xFFFFFFFFu) [[unlikely]] return fail(what);
    if (state.power_mw > config.max_power_mw) config.max_power_mw = state.power_mw;
    if (mhz > config.max_freq_mhz) config.max_freq_mhz = static_cast<uint32_t>(mhz);
  }
  if (config.max_power_mw == 0) [[unlikely]] return fail("opp-microwatt");   // a divisor of the relative powers (8.4)
  *out = config;
  return Status::Ok;
}

AgxDerivedPower agx_derive_power(const AgxPowerConfig& power) {
  AgxDerivedPower d;
  d.period_ms = power.power_sample_period;
  d.period_s = f32::div(f32::from_int(d.period_ms), f32::from_int(1000));
  d.base_clock_khz = 24000;
  d.clocks_per_period_coarse = d.base_clock_khz * d.period_ms;
  d.v_clocks_per_period = power.pwr_sample_period_aic_clks;
  d.base_ps = power.perf_base_pstate;
  d.max_ps = power.perf_max_pstate;
  d.base_ps_scaled = 100 * d.base_ps;
  d.max_ps_scaled = 100 * d.max_ps;
  d.boost_ps_count = d.max_ps - d.base_ps;
  d.ppm_filter_tc_periods = power.ppm_filter_time_constant_ms / d.period_ms;
  d.ppm_filter_tc_ms_rounded = d.ppm_filter_tc_periods * d.period_ms;
  d.ppm_filter_a = f32::reciprocal(d.ppm_filter_tc_periods);
  d.perf_filter_a = f32::reciprocal(power.perf_filter_time_constant);
  d.perf_filter_a2 = f32::reciprocal(power.perf_filter_time_constant2);
  d.avg_power_target_filter_a = f32::reciprocal(power.avg_power_target_filter_tc);
  d.avg_power_filter_tc_periods = power.avg_power_filter_tc_ms / d.period_ms;
  d.avg_power_filter_tc_ms_rounded = d.avg_power_filter_tc_periods * d.period_ms;
  d.avg_power_filter_a = f32::reciprocal(d.avg_power_filter_tc_periods);
  d.pwr_filter_a = f32::reciprocal(power.pwr_filter_time_constant);
  d.filter_a = f32::reciprocal(power.se_filter_time_constant);
  d.filter_1_a = f32::reciprocal(power.se_filter_time_constant_1);
  return d;
}

}  // namespace hardware::agx
