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

// The initial value of every InitData field the AGX driver sets: docs/Hardware/Apple/Agx.Firmware.md section 12, generated from it by
// generate_initvalues.py beside this file (do not edit). Fields not listed are zero. AgxInitData.cpp applies the tables and computes the
// quantities (Agx.md 8.5) and the structures of Agx.md 8.4 that the document gives as driver steps.
#pragma once
#include <stdint.h>
#include "AgxFirmwareLayouts.hpp"

namespace hardware::agx::init {

enum class Kind : uint8_t {
  Zero,       // 0: nothing to write (the structure is zeroed first)
  Integer,    // `literal`
  Float,      // `literal` is the IEEE single bit pattern
  Array,      // kArrayPool[id .. id + literal), one per element
  Fill,       // `literal` in each of the first `id` elements
  Quantity,   // the Quantity `id`
  Object,     // the GPU address of the Object `id`
  Computed,   // a structure or value AgxInitData.cpp builds itself
};

enum class Quantity : uint16_t {
  cfg_shared1_a4,   // cfg.shared1_a4
  cfg_shared2_unk_508,   // cfg.shared2_unk_508
  v_clocks_per_period,   // v_clocks_per_period
  base_ps_scaled,   // base_ps_scaled
  max_ps_scaled,   // max_ps_scaled
  one_minus_pwr_filter_a,   // 1.0 - pwr_filter_a
  pwr_filter_a,   // pwr_filter_a
  pwr_pwr_integral_gain,   // pwr.pwr_integral_gain
  pwr_pwr_integral_min_clamp,   // pwr.pwr_integral_min_clamp
  pwr_max_power_mw,   // pwr.max_power_mw
  pwr_pwr_proportional_gain,   // pwr.pwr_proportional_gain
  negative_max_ps_scaled_over_pwr_max_power_mw,   // -max_ps_scaled / pwr.max_power_mw
  pwr_pwr_min_duty_cycle_minus_max_ps_scaled,   // pwr.pwr_min_duty_cycle - max_ps_scaled
  ppm_filter_tc_periods_times_n4,   // ppm_filter_tc_periods * 4
  one_minus_ppm_filter_a,   // 1.0 - ppm_filter_a
  ppm_filter_a,   // ppm_filter_a
  pwr_ppm_ki_times_period_s,   // pwr.ppm_ki * period_s
  pwr_ppm_kp,   // pwr.ppm_kp
  pwr_pwr_min_duty_cycle,   // pwr.pwr_min_duty_cycle
  pwr_ppm_filter_time_constant_ms,   // pwr.ppm_filter_time_constant_ms
  ppm_filter_tc_ms_rounded_times_base_clock_khz,   // ppm_filter_tc_ms_rounded * base_clock_khz
  pwr_perf_tgt_utilization,   // pwr.perf_tgt_utilization
  pwr_perf_boost_min_util,   // pwr.perf_boost_min_util
  pwr_perf_boost_ce_step,   // pwr.perf_boost_ce_step
  pwr_perf_reset_iters,   // pwr.perf_reset_iters
  pwr_perf_filter_drop_threshold,   // pwr.perf_filter_drop_threshold
  one_minus_perf_filter_a,   // 1.0 - perf_filter_a
  one_minus_perf_filter_a2,   // 1.0 - perf_filter_a2
  perf_filter_a,   // perf_filter_a
  perf_filter_a2,   // perf_filter_a2
  pwr_perf_integral_gain,   // pwr.perf_integral_gain
  pwr_perf_integral_gain2,   // pwr.perf_integral_gain2
  pwr_perf_integral_min_clamp,   // pwr.perf_integral_min_clamp
  pwr_perf_proportional_gain,   // pwr.perf_proportional_gain
  pwr_perf_proportional_gain2,   // pwr.perf_proportional_gain2
  boost_ps_count_over_n0_95,   // boost_ps_count / 0.95
  pwr_max_freq_mhz,   // pwr.max_freq_mhz
  cfg_fast_sensor_mask_n0,   // cfg.fast_sensor_mask[0]
  cfg_fast_sensor_mask_n1,   // cfg.fast_sensor_mask[1]
  n100_times_pwr_fast_die0_release_temp,   // 100 * pwr.fast_die0_release_temp
  cfg_da_unk_87c,   // cfg.da.unk_87c
  pwr_fast_die0_integral_gain_times_period_s,   // pwr.fast_die0_integral_gain * period_s
  pwr_fast_die0_proportional_gain,   // pwr.fast_die0_proportional_gain
  n100_times_pwr_fast_die0_prop_tgt_delta,   // 100 * pwr.fast_die0_prop_tgt_delta
  cfg_da_unk_8cc,   // cfg.da.unk_8cc
  pwr_power_zones_len,   // pwr.power_zones.len()
  one_minus_avg_power_target_filter_a,   // 1.0 - avg_power_target_filter_a
  avg_power_target_filter_a,   // avg_power_target_filter_a
  n4_times_pwr_avg_power_target_filter_tc,   // 4 * pwr.avg_power_target_filter_tc
  period_ms_times_pwr_avg_power_target_filter_tc,   // period_ms * pwr.avg_power_target_filter_tc
  period_ms_times_pwr_avg_power_target_filter_tc_times_base_clock_khz,   // period_ms * pwr.avg_power_target_filter_tc * base_clock_khz
  n4_times_avg_power_filter_tc_periods,   // 4 * avg_power_filter_tc_periods
  one_minus_avg_power_filter_a,   // 1.0 - avg_power_filter_a
  avg_power_filter_a,   // avg_power_filter_a
  pwr_avg_power_ki_only_times_period_s,   // pwr.avg_power_ki_only * period_s
  pwr_avg_power_kp,   // pwr.avg_power_kp
  pwr_avg_power_min_duty_cycle,   // pwr.avg_power_min_duty_cycle
  pwr_avg_power_filter_tc_ms,   // pwr.avg_power_filter_tc_ms
  avg_power_filter_tc_ms_rounded_times_base_clock_khz,   // avg_power_filter_tc_ms_rounded * base_clock_khz
  cfg_da_unk_e24,   // cfg.da.unk_e24
  cfg_fast_sensor_mask_alt_n0,   // cfg.fast_sensor_mask_alt[0]
  cfg_fast_sensor_mask_alt_n1,   // cfg.fast_sensor_mask_alt[1]
  cfg_fast_die0_sensor_present,   // cfg.fast_die0_sensor_present
  pwr_se_inactive_threshold,   // pwr.se_inactive_threshold
  pwr_se_engagement_criteria,   // pwr.se_engagement_criteria
  pwr_se_reset_criteria,   // pwr.se_reset_criteria
  one_minus_filter_a,   // 1.0 - filter_a
  one_minus_filter_1_a,   // 1.0 - filter_1_a
  filter_a,   // filter_a
  filter_1_a,   // filter_1_a
  pwr_se_ki_times_period_s,   // pwr.se_ki * period_s
  pwr_se_ki_1_times_period_s,   // pwr.se_ki_1 * period_s
  pwr_se_kp,   // pwr.se_kp
  pwr_se_kp_1,   // pwr.se_kp_1
  pwr_se_filter_time_constant_times_period_ms,   // pwr.se_filter_time_constant * period_ms
  pwr_se_filter_time_constant_1_times_period_ms,   // pwr.se_filter_time_constant_1 * period_ms
  pwr_se_filter_time_constant_times_clocks_per_period_coarse,   // (pwr.se_filter_time_constant * clocks_per_period_coarse)
  pwr_se_filter_time_constant_1_times_clocks_per_period_coarse,   // (pwr .se_filter_time_constant_1 * clocks_per_period_coarse)
  mmu_IOVA_UNK_PAGE,   // mmu::IOVA_UNK_PAGE
  gpu_IOVA_KERN_TIMESTAMP_RANGE_start,   // gpu::IOVA_KERN_TIMESTAMP_RANGE.start
  cfg_chip_id,   // cfg.chip_id
  cfg_db_unk_454,   // cfg.db.unk_454
  cfg_base_clock_hz_over_n1000,   // cfg.base_clock_hz / 1000
  dyncfg_pwr_power_sample_period,   // dyncfg.pwr.power_sample_period
  cfg_db_unk_4e0,   // cfg.db.unk_4e0
  cfg_db_unk_534,   // cfg.db.unk_534
  dyncfg_id_num_frags_times_dyncfg_id_num_clusters,   // dyncfg.id.num_frags * dyncfg.id.num_clusters
  dyncfg_uat_ttb_base,   // dyncfg.uat_ttb_base
  cfg_gpu_core,   // cfg.gpu_core
  dyncfg_id_gpu_rev_id,   // dyncfg.id.gpu_rev_id
  dyncfg_id_num_cores_times_dyncfg_id_num_clusters,   // dyncfg.id.num_cores * dyncfg.id.num_clusters
  dyncfg_pwr_perf_states_len_minus_n1,   // dyncfg.pwr.perf_states.len() - 1
  dyncfg_pwr_perf_states_len,   // dyncfg.pwr.perf_states.len()
  dyncfg_pwr_min_sram_microvolt_over_n1000,   // dyncfg.pwr.min_sram_microvolt / 1000
  cfg_db_unk_ab8,   // cfg.db.unk_ab8
  cfg_db_unk_abc,   // cfg.db.unk_abc
  cfg_db_unk_b30,   // cfg.db.unk_b30
  cfg_global_unk_54,   // cfg.global_unk_54
  avg_power_filter_tc_periods,   // avg_power_filter_tc_periods
  pwr_avg_power_target_filter_tc,   // pwr.avg_power_target_filter_tc
  pwr_idle_off_standby_timer,   // pwr.idle_off_standby_timer
  cfg_unk_hws2_24,   // cfg.unk_hws2_24
  module_parameters_fault_control_value,   // module_parameters::fault_control.value()
  pwr_idle_off_delay_ms,   // pwr.idle_off_delay_ms
  pwr_fender_idle_off_delay_ms,   // pwr.fender_idle_off_delay_ms
  pwr_fw_early_wake_timeout_ms,   // pwr.fw_early_wake_timeout_ms
  gpu_IOVA_KERN_GPU_BUFMGR_LOW,   // gpu::IOVA_KERN_GPU_BUFMGR_LOW
  gpu_IOVA_KERN_GPU_BUFMGR_HIGH,   // gpu::IOVA_KERN_GPU_BUFMGR_HIGH
  index_shift,   // index_shift
  num_entries,   // num_entries
  one_shl_cfg_uat_oas_minus_n1_and_not_mmu_UAT_PGMSK,   // ((1u64 << cfg.uat_oas) - 1) & !(mmu::UAT_PGMSK)
  num_entries_minus_n1_shl_index_shift,   // ((num_entries - 1) << index_shift)
  Count,
};

enum class Object : uint8_t {
  stats_vtx,
  stats_frag,
  stats_comp,
  hwdata_a,
  unkptr_190,
  unkptr_198,
  hwdata_b,
  unkptr_1b8,
  unkptr_1c0,
  unkptr_1c8,
  unk_buf,
  runtime_pointers,
  globals,
  fw_status,
  Count,
};

struct Value {
  const fw::Field* field;
  uint8_t combinations;   // bit c: the row applies to fw::Combination c
  Kind kind;
  bool float_field;       // the field (or its elements) is an F32
  uint16_t id;
  uint64_t literal;
};

inline constexpr uint64_t kArrayPool[] = {0x0, 0x3, 0x7, 0x7, 0x0, 0xF, 0x3F, 0x3F, 0x6BA0, 0x1F28, 0x601, 0xB0, 0xB390, 0x70F8, 0x601, 0xB0};

inline constexpr Value kHwDataShared1[] = {
    {&fw::initdata::HwDataShared1::unk_a4, 0x1F, Kind::Quantity, false, 0, 0x0ULL},   // = `cfg.shared1_a4`
};

inline constexpr Value kHwDataShared2[] = {
    {&fw::initdata::HwDataShared2::unk_28, 0x1F, Kind::Fill, false, 16, 0xFFULL},   // = `Array::new([0xff; 16])`
    {&fw::initdata::HwDataShared2::g14, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::HwDataShared2::unk_508, 0x1F, Kind::Quantity, false, 1, 0x0ULL},   // = `cfg.shared2_unk_508`
};

inline constexpr Value kHwDataA[] = {
    {&fw::initdata::HwDataA::clocks_per_period, 0x1F, Kind::Quantity, false, 2, 0x0ULL},   // = `v_clocks_per_period`
    {&fw::initdata::HwDataA::clocks_per_period_2, 0x1C, Kind::Quantity, false, 2, 0x0ULL},   // = `v_clocks_per_period`
    {&fw::initdata::HwDataA::pwr_status, 0x1F, Kind::Integer, false, 0, 0x4ULL},   // 4
    {&fw::initdata::HwDataA::unk_10, 0x1F, Kind::Float, true, 0, 0x3F800000ULL},   // 1.0
    {&fw::initdata::HwDataA::actual_pstate, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::HwDataA::tgt_pstate, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::HwDataA::base_pstate_scaled, 0x1F, Kind::Quantity, false, 3, 0x0ULL},   // = `base_ps_scaled`
    {&fw::initdata::HwDataA::unk_40, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::HwDataA::max_pstate_scaled, 0x1F, Kind::Quantity, false, 4, 0x0ULL},   // = `max_ps_scaled`
    {&fw::initdata::HwDataA::min_pstate_scaled, 0x1F, Kind::Integer, false, 0, 0x64ULL},   // 100
    {&fw::initdata::HwDataA::unk_64c, 0x1F, Kind::Integer, false, 0, 0x271ULL},   // 625
    {&fw::initdata::HwDataA::pwr_filter_a_neg, 0x1F, Kind::Quantity, true, 5, 0x0ULL},   // = `1.0 - pwr_filter_a`
    {&fw::initdata::HwDataA::pwr_filter_a, 0x1F, Kind::Quantity, true, 6, 0x0ULL},   // = `pwr_filter_a`
    {&fw::initdata::HwDataA::pwr_integral_gain, 0x1F, Kind::Quantity, true, 7, 0x0ULL},   // = `pwr.pwr_integral_gain`
    {&fw::initdata::HwDataA::pwr_integral_min_clamp, 0x1F, Kind::Quantity, true, 8, 0x0ULL},   // = `pwr.pwr_integral_min_clamp`
    {&fw::initdata::HwDataA::max_power_1, 0x1F, Kind::Quantity, true, 9, 0x0ULL},   // = `pwr.max_power_mw`
    {&fw::initdata::HwDataA::pwr_proportional_gain, 0x1F, Kind::Quantity, true, 10, 0x0ULL},   // = `pwr.pwr_proportional_gain`
    {&fw::initdata::HwDataA::pwr_pstate_related_k, 0x1F, Kind::Quantity, true, 11, 0x0ULL},   // = `-max_ps_scaled / pwr.max_power_mw`
    {&fw::initdata::HwDataA::pwr_pstate_max_dc_offset, 0x1F, Kind::Quantity, false, 12, 0x0ULL},   // = `pwr.pwr_min_duty_cycle - max_ps_scaled`
    {&fw::initdata::HwDataA::max_pstate_scaled_2, 0x1F, Kind::Quantity, false, 4, 0x0ULL},   // = `max_ps_scaled`
    {&fw::initdata::HwDataA::max_power_2, 0x1F, Kind::Quantity, false, 9, 0x0ULL},   // = `pwr.max_power_mw`
    {&fw::initdata::HwDataA::max_pstate_scaled_3, 0x1F, Kind::Quantity, false, 4, 0x0ULL},   // = `max_ps_scaled`
    {&fw::initdata::HwDataA::ppm_filter_tc_periods_x4, 0x1F, Kind::Quantity, false, 13, 0x0ULL},   // = `ppm_filter_tc_periods * 4`
    {&fw::initdata::HwDataA::ppm_filter_a_neg, 0x1F, Kind::Quantity, true, 14, 0x0ULL},   // = `1.0 - ppm_filter_a`
    {&fw::initdata::HwDataA::ppm_filter_a, 0x1F, Kind::Quantity, true, 15, 0x0ULL},   // = `ppm_filter_a`
    {&fw::initdata::HwDataA::ppm_ki_dt, 0x1F, Kind::Quantity, true, 16, 0x0ULL},   // = `pwr.ppm_ki * period_s`
    {&fw::initdata::HwDataA::unk_6fc, 0x1F, Kind::Float, true, 0, 0x47800000ULL},   // 65536.0
    {&fw::initdata::HwDataA::ppm_kp, 0x1F, Kind::Quantity, true, 17, 0x0ULL},   // = `pwr.ppm_kp`
    {&fw::initdata::HwDataA::pwr_min_duty_cycle, 0x1F, Kind::Quantity, false, 18, 0x0ULL},   // = `pwr.pwr_min_duty_cycle`
    {&fw::initdata::HwDataA::max_pstate_scaled_4, 0x1F, Kind::Quantity, false, 4, 0x0ULL},   // = `max_ps_scaled`
    {&fw::initdata::HwDataA::unk_71c, 0x1F, Kind::Float, true, 0, 0x0ULL},   // 0.0
    {&fw::initdata::HwDataA::max_power_3, 0x1F, Kind::Quantity, false, 9, 0x0ULL},   // = `pwr.max_power_mw`
    {&fw::initdata::HwDataA::cur_power_mw_2, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0x0
    {&fw::initdata::HwDataA::ppm_filter_tc_ms, 0x1F, Kind::Quantity, false, 19, 0x0ULL},   // = `pwr.ppm_filter_time_constant_ms`
    {&fw::initdata::HwDataA::ppm_filter_tc_clks, 0x1C, Kind::Quantity, false, 20, 0x0ULL},   // = `ppm_filter_tc_ms_rounded * base_clock_khz`
    {&fw::initdata::HwDataA::perf_tgt_utilization, 0x1F, Kind::Quantity, false, 21, 0x0ULL},   // = `pwr.perf_tgt_utilization`
    {&fw::initdata::HwDataA::perf_boost_min_util, 0x1F, Kind::Quantity, false, 22, 0x0ULL},   // = `pwr.perf_boost_min_util`
    {&fw::initdata::HwDataA::perf_boost_ce_step, 0x1F, Kind::Quantity, false, 23, 0x0ULL},   // = `pwr.perf_boost_ce_step`
    {&fw::initdata::HwDataA::perf_reset_iters, 0x1F, Kind::Quantity, false, 24, 0x0ULL},   // = `pwr.perf_reset_iters`
    {&fw::initdata::HwDataA::unk_774, 0x1F, Kind::Integer, false, 0, 0x6ULL},   // 6
    {&fw::initdata::HwDataA::unk_778, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::HwDataA::perf_filter_drop_threshold, 0x1F, Kind::Quantity, false, 25, 0x0ULL},   // = `pwr.perf_filter_drop_threshold`
    {&fw::initdata::HwDataA::perf_filter_a_neg, 0x1F, Kind::Quantity, true, 26, 0x0ULL},   // = `1.0 - perf_filter_a`
    {&fw::initdata::HwDataA::perf_filter_a2_neg, 0x1F, Kind::Quantity, true, 27, 0x0ULL},   // = `1.0 - perf_filter_a2`
    {&fw::initdata::HwDataA::perf_filter_a, 0x1F, Kind::Quantity, true, 28, 0x0ULL},   // = `perf_filter_a`
    {&fw::initdata::HwDataA::perf_filter_a2, 0x1F, Kind::Quantity, true, 29, 0x0ULL},   // = `perf_filter_a2`
    {&fw::initdata::HwDataA::perf_ki, 0x1F, Kind::Quantity, true, 30, 0x0ULL},   // = `pwr.perf_integral_gain`
    {&fw::initdata::HwDataA::perf_ki2, 0x1F, Kind::Quantity, true, 31, 0x0ULL},   // = `pwr.perf_integral_gain2`
    {&fw::initdata::HwDataA::perf_integral_min_clamp, 0x1F, Kind::Quantity, true, 32, 0x0ULL},   // = `pwr.perf_integral_min_clamp`
    {&fw::initdata::HwDataA::unk_79c, 0x1F, Kind::Float, true, 0, 0x42BE0000ULL},   // 95.0
    {&fw::initdata::HwDataA::perf_kp, 0x1F, Kind::Quantity, true, 33, 0x0ULL},   // = `pwr.perf_proportional_gain`
    {&fw::initdata::HwDataA::perf_kp2, 0x1F, Kind::Quantity, true, 34, 0x0ULL},   // = `pwr.perf_proportional_gain2`
    {&fw::initdata::HwDataA::boost_state_unk_k, 0x1F, Kind::Quantity, true, 35, 0x0ULL},   // = `boost_ps_count / 0.95`
    {&fw::initdata::HwDataA::base_pstate_scaled_2, 0x1F, Kind::Quantity, false, 3, 0x0ULL},   // = `base_ps_scaled`
    {&fw::initdata::HwDataA::max_pstate_scaled_5, 0x1F, Kind::Quantity, false, 4, 0x0ULL},   // = `max_ps_scaled`
    {&fw::initdata::HwDataA::base_pstate_scaled_3, 0x1F, Kind::Quantity, false, 3, 0x0ULL},   // = `base_ps_scaled`
    {&fw::initdata::HwDataA::perf_tgt_utilization_2, 0x1F, Kind::Quantity, false, 21, 0x0ULL},   // = `pwr.perf_tgt_utilization`
    {&fw::initdata::HwDataA::base_pstate_scaled_4, 0x1F, Kind::Quantity, false, 3, 0x0ULL},   // = `base_ps_scaled`
    {&fw::initdata::HwDataA::unk_7fc, 0x1F, Kind::Float, true, 0, 0x47800000ULL},   // 65536.0
    {&fw::initdata::HwDataA::pwr_min_duty_cycle_2, 0x1F, Kind::Quantity, true, 18, 0x0ULL},   // = `pwr.pwr_min_duty_cycle`
    {&fw::initdata::HwDataA::max_pstate_scaled_6, 0x1F, Kind::Quantity, true, 4, 0x0ULL},   // = `max_ps_scaled`
    {&fw::initdata::HwDataA::max_freq_mhz, 0x1F, Kind::Quantity, false, 36, 0x0ULL},   // = `pwr.max_freq_mhz`
    {&fw::initdata::HwDataA::pwr_min_duty_cycle_3, 0x1F, Kind::Quantity, false, 18, 0x0ULL},   // = `pwr.pwr_min_duty_cycle`
    {&fw::initdata::HwDataA::min_pstate_scaled_4, 0x1F, Kind::Float, true, 0, 0x42C80000ULL},   // 100.0
    {&fw::initdata::HwDataA::max_pstate_scaled_7, 0x1F, Kind::Quantity, false, 4, 0x0ULL},   // = `max_ps_scaled`
    {&fw::initdata::HwDataA::unk_alpha_neg, 0x1F, Kind::Float, true, 0, 0x3F4CCCCDULL},   // 0.8
    {&fw::initdata::HwDataA::unk_alpha, 0x1F, Kind::Float, true, 0, 0x3E4CCCCDULL},   // 0.2
    {&fw::initdata::HwDataA::fast_die0_sensor_mask, 0x1F, Kind::Quantity, false, 37, 0x0ULL},   // = `cfg.fast_sensor_mask[0]`
    {&fw::initdata::HwDataA::fast_die1_sensor_mask, 0x10, Kind::Quantity, false, 38, 0x0ULL},   // = `cfg.fast_sensor_mask[1]`
    {&fw::initdata::HwDataA::fast_die0_release_temp_cc, 0x1F, Kind::Quantity, false, 39, 0x0ULL},   // = `100 * pwr.fast_die0_release_temp`
    {&fw::initdata::HwDataA::unk_87c, 0x1F, Kind::Quantity, false, 40, 0x0ULL},   // = `cfg.da.unk_87c`
    {&fw::initdata::HwDataA::unk_880, 0x1F, Kind::Integer, false, 0, 0x4ULL},   // 0x4
    {&fw::initdata::HwDataA::unk_894, 0x1F, Kind::Float, true, 0, 0x3F800000ULL},   // 1.0
    {&fw::initdata::HwDataA::fast_die0_ki_dt, 0x1F, Kind::Quantity, true, 41, 0x0ULL},   // = `pwr.fast_die0_integral_gain * period_s`
    {&fw::initdata::HwDataA::unk_8a8, 0x1F, Kind::Float, true, 0, 0x47800000ULL},   // 65536.0
    {&fw::initdata::HwDataA::fast_die0_kp, 0x1F, Kind::Quantity, true, 42, 0x0ULL},   // = `pwr.fast_die0_proportional_gain`
    {&fw::initdata::HwDataA::pwr_min_duty_cycle_4, 0x1F, Kind::Quantity, false, 18, 0x0ULL},   // = `pwr.pwr_min_duty_cycle`
    {&fw::initdata::HwDataA::max_pstate_scaled_8, 0x1F, Kind::Quantity, false, 4, 0x0ULL},   // = `max_ps_scaled`
    {&fw::initdata::HwDataA::max_pstate_scaled_9, 0x1F, Kind::Quantity, false, 4, 0x0ULL},   // = `max_ps_scaled`
    {&fw::initdata::HwDataA::fast_die0_prop_tgt_delta, 0x1F, Kind::Quantity, false, 43, 0x0ULL},   // = `100 * pwr.fast_die0_prop_tgt_delta`
    {&fw::initdata::HwDataA::unk_8cc, 0x1F, Kind::Quantity, false, 44, 0x0ULL},   // = `cfg.da.unk_8cc`
    {&fw::initdata::HwDataA::max_pstate_scaled_10, 0x1F, Kind::Quantity, false, 4, 0x0ULL},   // = `max_ps_scaled`
    {&fw::initdata::HwDataA::max_pstate_scaled_11, 0x1F, Kind::Quantity, false, 4, 0x0ULL},   // = `max_ps_scaled`
    {&fw::initdata::HwDataA::unk_c2c, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::HwDataA::power_zone_count, 0x1F, Kind::Quantity, false, 45, 0x0ULL},   // = `pwr.power_zones.len()`
    {&fw::initdata::HwDataA::max_power_4, 0x1F, Kind::Quantity, false, 9, 0x0ULL},   // = `pwr.max_power_mw`
    {&fw::initdata::HwDataA::max_power_5, 0x1F, Kind::Quantity, false, 9, 0x0ULL},   // = `pwr.max_power_mw`
    {&fw::initdata::HwDataA::max_power_6, 0x1F, Kind::Quantity, false, 9, 0x0ULL},   // = `pwr.max_power_mw`
    {&fw::initdata::HwDataA::avg_power_target_filter_a_neg, 0x1F, Kind::Quantity, true, 46, 0x0ULL},   // = `1.0 - avg_power_target_filter_a`
    {&fw::initdata::HwDataA::avg_power_target_filter_a, 0x1F, Kind::Quantity, true, 47, 0x0ULL},   // = `avg_power_target_filter_a`
    {&fw::initdata::HwDataA::avg_power_target_filter_tc_x4, 0x1F, Kind::Quantity, false, 48, 0x0ULL},   // = `4 * pwr.avg_power_target_filter_tc`
    {&fw::initdata::HwDataA::avg_power_target_filter_tc_xperiod, 0x1F, Kind::Quantity, false, 49, 0x0ULL},   // = `period_ms * pwr.avg_power_target_filter_tc`
    {&fw::initdata::HwDataA::avg_power_target_filter_tc_clks, 0x1C, Kind::Quantity, false, 50, 0x0ULL},   // = `period_ms * pwr.avg_power_target_filter_tc * base_clock_khz`
    {&fw::initdata::HwDataA::avg_power_filter_tc_periods_x4, 0x1F, Kind::Quantity, false, 51, 0x0ULL},   // = `4 * avg_power_filter_tc_periods`
    {&fw::initdata::HwDataA::avg_power_filter_a_neg, 0x1F, Kind::Quantity, true, 52, 0x0ULL},   // = `1.0 - avg_power_filter_a`
    {&fw::initdata::HwDataA::avg_power_filter_a, 0x1F, Kind::Quantity, true, 53, 0x0ULL},   // = `avg_power_filter_a`
    {&fw::initdata::HwDataA::avg_power_ki_dt, 0x1F, Kind::Quantity, true, 54, 0x0ULL},   // = `pwr.avg_power_ki_only * period_s`
    {&fw::initdata::HwDataA::unk_d20, 0x1F, Kind::Float, true, 0, 0x47800000ULL},   // 65536.0
    {&fw::initdata::HwDataA::avg_power_kp, 0x1F, Kind::Quantity, true, 55, 0x0ULL},   // = `pwr.avg_power_kp`
    {&fw::initdata::HwDataA::avg_power_min_duty_cycle, 0x1F, Kind::Quantity, false, 56, 0x0ULL},   // = `pwr.avg_power_min_duty_cycle`
    {&fw::initdata::HwDataA::max_pstate_scaled_12, 0x1F, Kind::Quantity, false, 4, 0x0ULL},   // = `max_ps_scaled`
    {&fw::initdata::HwDataA::max_pstate_scaled_13, 0x1F, Kind::Quantity, false, 4, 0x0ULL},   // = `max_ps_scaled`
    {&fw::initdata::HwDataA::max_power_7, 0x1F, Kind::Quantity, true, 9, 0x0ULL},   // = `pwr.max_power_mw`
    {&fw::initdata::HwDataA::max_power_8, 0x1F, Kind::Quantity, false, 9, 0x0ULL},   // = `pwr.max_power_mw`
    {&fw::initdata::HwDataA::avg_power_filter_tc_ms, 0x1F, Kind::Quantity, false, 57, 0x0ULL},   // = `pwr.avg_power_filter_tc_ms`
    {&fw::initdata::HwDataA::avg_power_filter_tc_clks, 0x1C, Kind::Quantity, false, 58, 0x0ULL},   // = `avg_power_filter_tc_ms_rounded * base_clock_khz`
    {&fw::initdata::HwDataA::max_pstate_scaled_14, 0x1F, Kind::Quantity, false, 4, 0x0ULL},   // = `max_ps_scaled`
    {&fw::initdata::HwDataA::t81xx_data, 0x1F, Kind::Computed, false, 0, 0x0ULL},   // structure computed by the driver's `t81xx_data` step (Agx.md section 8.4)
    {&fw::initdata::HwDataA::unk_e10_0, 0x1C, Kind::Computed, false, 0, 0x0ULL},   // structure, see its own table
    {&fw::initdata::HwDataA::fast_die0_sensor_mask_2, 0x1F, Kind::Quantity, false, 37, 0x0ULL},   // = `cfg.fast_sensor_mask[0]`
    {&fw::initdata::HwDataA::fast_die1_sensor_mask_2, 0x10, Kind::Quantity, false, 38, 0x0ULL},   // = `cfg.fast_sensor_mask[1]`
    {&fw::initdata::HwDataA::unk_e24, 0x1F, Kind::Quantity, false, 59, 0x0ULL},   // = `cfg.da.unk_e24`
    {&fw::initdata::HwDataA::unk_e28, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::HwDataA::fast_die0_sensor_mask_alt, 0x1F, Kind::Quantity, false, 60, 0x0ULL},   // = `cfg.fast_sensor_mask_alt[0]`
    {&fw::initdata::HwDataA::fast_die1_sensor_mask_alt, 0x10, Kind::Quantity, false, 61, 0x0ULL},   // = `cfg.fast_sensor_mask_alt[1]`
    {&fw::initdata::HwDataA::fast_die0_sensor_present, 0x03, Kind::Quantity, false, 62, 0x0ULL},   // = `cfg.fast_die0_sensor_present`
    {&fw::initdata::HwDataA::unk_163c, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::HwDataA::unk_3644, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::HwDataA::hws1, 0x1F, Kind::Computed, false, 0, 0x0ULL},   // structure computed by the driver's `hw_shared1` step (Agx.md section 8.4)
    {&fw::initdata::HwDataA::hws2, 0x1F, Kind::Computed, false, 0, 0x0ULL},   // structure computed by the driver's `hw_shared2` step (Agx.md section 8.4)
    {&fw::initdata::HwDataA::hws3, 0x1F, Kind::Computed, false, 0, 0x0ULL},   // structure computed by the driver's `hw_shared3` step (Agx.md section 8.4)
    {&fw::initdata::HwDataA::unk_3ce8, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 1
};

inline constexpr Value kHwDataA130Extra[] = {
    {&fw::initdata::HwDataA130Extra::unk_38, 0x1F, Kind::Integer, false, 0, 0x4ULL},   // 4
    {&fw::initdata::HwDataA130Extra::unk_3c, 0x1F, Kind::Integer, false, 0, 0x1F40ULL},   // 8000
    {&fw::initdata::HwDataA130Extra::gpu_se_inactive_threshold, 0x1F, Kind::Quantity, false, 63, 0x0ULL},   // = `pwr.se_inactive_threshold`
    {&fw::initdata::HwDataA130Extra::gpu_se_engagement_criteria, 0x1F, Kind::Quantity, false, 64, 0x0ULL},   // = `pwr.se_engagement_criteria`
    {&fw::initdata::HwDataA130Extra::gpu_se_reset_criteria, 0x1F, Kind::Quantity, false, 65, 0x0ULL},   // = `pwr.se_reset_criteria`
    {&fw::initdata::HwDataA130Extra::unk_54, 0x1F, Kind::Integer, false, 0, 0x32ULL},   // 50
    {&fw::initdata::HwDataA130Extra::unk_58, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 0x1
    {&fw::initdata::HwDataA130Extra::gpu_se_filter_a_neg, 0x1F, Kind::Quantity, true, 66, 0x0ULL},   // = `1.0 - filter_a`
    {&fw::initdata::HwDataA130Extra::gpu_se_filter_1_a_neg, 0x1F, Kind::Quantity, true, 67, 0x0ULL},   // = `1.0 - filter_1_a`
    {&fw::initdata::HwDataA130Extra::gpu_se_filter_a, 0x1F, Kind::Quantity, true, 68, 0x0ULL},   // = `filter_a`
    {&fw::initdata::HwDataA130Extra::gpu_se_filter_1_a, 0x1F, Kind::Quantity, true, 69, 0x0ULL},   // = `filter_1_a`
    {&fw::initdata::HwDataA130Extra::gpu_se_ki_dt, 0x1F, Kind::Quantity, true, 70, 0x0ULL},   // = `pwr.se_ki * period_s`
    {&fw::initdata::HwDataA130Extra::gpu_se_ki_1_dt, 0x1F, Kind::Quantity, true, 71, 0x0ULL},   // = `pwr.se_ki_1 * period_s`
    {&fw::initdata::HwDataA130Extra::unk_7c, 0x1F, Kind::Float, true, 0, 0x47800000ULL},   // 65536.0
    {&fw::initdata::HwDataA130Extra::gpu_se_kp, 0x1F, Kind::Quantity, true, 72, 0x0ULL},   // = `pwr.se_kp`
    {&fw::initdata::HwDataA130Extra::gpu_se_kp_1, 0x1F, Kind::Quantity, true, 73, 0x0ULL},   // = `pwr.se_kp_1`
    {&fw::initdata::HwDataA130Extra::unk_8c, 0x1C, Kind::Integer, false, 0, 0x64ULL},   // 100
    {&fw::initdata::HwDataA130Extra::unk_8c, 0x03, Kind::Integer, false, 0, 0x28ULL},   // 40
    {&fw::initdata::HwDataA130Extra::max_pstate_scaled_1, 0x1F, Kind::Quantity, false, 4, 0x0ULL},   // = `max_ps_scaled`
    {&fw::initdata::HwDataA130Extra::unk_9c, 0x1F, Kind::Float, true, 0, 0x45FA0000ULL},   // 8000.0
    {&fw::initdata::HwDataA130Extra::unk_a0, 0x1F, Kind::Integer, false, 0, 0x578ULL},   // 1400
    {&fw::initdata::HwDataA130Extra::gpu_se_filter_time_constant_ms, 0x1F, Kind::Quantity, false, 74, 0x0ULL},   // = `pwr.se_filter_time_constant * period_ms`
    {&fw::initdata::HwDataA130Extra::gpu_se_filter_time_constant_1_ms, 0x1F, Kind::Quantity, false, 75, 0x0ULL},   // = `pwr.se_filter_time_constant_1 * period_ms`
    {&fw::initdata::HwDataA130Extra::gpu_se_filter_time_constant_clks, 0x1F, Kind::Quantity, false, 76, 0x0ULL},   // = `(pwr.se_filter_time_constant * clocks_per_period_coarse) `
    {&fw::initdata::HwDataA130Extra::gpu_se_filter_time_constant_1_clks, 0x1F, Kind::Quantity, false, 77, 0x0ULL},   // = `(pwr .se_filter_time_constant_1 * clocks_per_period_coarse) `
    {&fw::initdata::HwDataA130Extra::unk_c4, 0x1F, Kind::Float, true, 0, 0x47800000ULL},   // 65536.0
    {&fw::initdata::HwDataA130Extra::unk_114, 0x1F, Kind::Float, true, 0, 0x47800000ULL},   // 65536.0
    {&fw::initdata::HwDataA130Extra::unk_124, 0x1F, Kind::Integer, false, 0, 0x28ULL},   // 40
    {&fw::initdata::HwDataA130Extra::max_pstate_scaled_2, 0x1F, Kind::Quantity, false, 4, 0x0ULL},   // = `max_ps_scaled`
};

inline constexpr Value kHwDataB[] = {
    {&fw::initdata::HwDataB::unk_0, 0x03, Kind::Integer, false, 0, 0x1300000000ULL},   // 0x1300000000
    {&fw::initdata::HwDataB::unk_8, 0x1F, Kind::Integer, false, 0, 0x1400000000ULL},   // 0x1400000000
    {&fw::initdata::HwDataB::unk_10, 0x03, Kind::Integer, false, 0, 0x100000000ULL},   // 0x100000000
    {&fw::initdata::HwDataB::unk_18, 0x1F, Kind::Integer, false, 0, 0xFFC00000ULL},   // 0xffc00000
    {&fw::initdata::HwDataB::unk_20, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::HwDataB::unk_28, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::HwDataB::unk_30, 0x1F, Kind::Quantity, false, 78, 0x0ULL},   // = `mmu::IOVA_UNK_PAGE`
    {&fw::initdata::HwDataB::timestamp_area_base, 0x1F, Kind::Quantity, false, 79, 0x0ULL},   // = `gpu::IOVA_KERN_TIMESTAMP_RANGE.start`
    {&fw::initdata::HwDataB::chip_id, 0x1F, Kind::Quantity, false, 80, 0x0ULL},   // = `cfg.chip_id`
    {&fw::initdata::HwDataB::unk_454, 0x1F, Kind::Quantity, false, 81, 0x0ULL},   // = `cfg.db.unk_454`
    {&fw::initdata::HwDataB::unk_458, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 0x1
    {&fw::initdata::HwDataB::unk_460, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 0x1
    {&fw::initdata::HwDataB::unk_464, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 0x1
    {&fw::initdata::HwDataB::unk_468, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 0x1
    {&fw::initdata::HwDataB::unk_47c, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 0x1
    {&fw::initdata::HwDataB::unk_484, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 0x1
    {&fw::initdata::HwDataB::unk_48c, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 0x1
    {&fw::initdata::HwDataB::base_clock_khz, 0x1F, Kind::Quantity, false, 82, 0x0ULL},   // = `cfg.base_clock_hz / 1000`
    {&fw::initdata::HwDataB::power_sample_period, 0x1F, Kind::Quantity, false, 83, 0x0ULL},   // = `dyncfg.pwr.power_sample_period`
    {&fw::initdata::HwDataB::unk_49c, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 0x1
    {&fw::initdata::HwDataB::unk_4a0, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 0x1
    {&fw::initdata::HwDataB::unk_4a4, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 0x1
    {&fw::initdata::HwDataB::unk_4c0, 0x1F, Kind::Integer, false, 0, 0x1FULL},   // 0x1f
    {&fw::initdata::HwDataB::unk_4e0, 0x1F, Kind::Quantity, false, 84, 0x0ULL},   // = `cfg.db.unk_4e0`
    {&fw::initdata::HwDataB::unk_4f0, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 0x1
    {&fw::initdata::HwDataB::unk_4f4, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 0x1
    {&fw::initdata::HwDataB::unk_504, 0x1F, Kind::Integer, false, 0, 0x31ULL},   // 0x31
    {&fw::initdata::HwDataB::unk_524, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 0x1
    {&fw::initdata::HwDataB::unk_534, 0x1F, Kind::Quantity, false, 85, 0x0ULL},   // = `cfg.db.unk_534`
    {&fw::initdata::HwDataB::num_frags, 0x1F, Kind::Quantity, false, 86, 0x0ULL},   // = `dyncfg.id.num_frags * dyncfg.id.num_clusters`
    {&fw::initdata::HwDataB::unk_554, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 0x1
    {&fw::initdata::HwDataB::uat_ttb_base, 0x1F, Kind::Quantity, false, 87, 0x0ULL},   // = `dyncfg.uat_ttb_base`
    {&fw::initdata::HwDataB::gpu_core_id, 0x1F, Kind::Quantity, false, 88, 0x0ULL},   // = `cfg.gpu_core`
    {&fw::initdata::HwDataB::gpu_rev_id, 0x1F, Kind::Quantity, false, 89, 0x0ULL},   // = `dyncfg.id.gpu_rev_id`
    {&fw::initdata::HwDataB::num_cores, 0x1F, Kind::Quantity, false, 90, 0x0ULL},   // = `dyncfg.id.num_cores * dyncfg.id.num_clusters`
    {&fw::initdata::HwDataB::max_pstate, 0x1F, Kind::Quantity, false, 91, 0x0ULL},   // = `dyncfg.pwr.perf_states.len() - 1`
    {&fw::initdata::HwDataB::num_pstates, 0x03, Kind::Quantity, false, 92, 0x0ULL},   // = `dyncfg.pwr.perf_states.len()`
    {&fw::initdata::HwDataB::min_sram_volt, 0x03, Kind::Quantity, false, 93, 0x0ULL},   // = `dyncfg.pwr.min_sram_microvolt / 1000`
    {&fw::initdata::HwDataB::unk_ab8, 0x03, Kind::Quantity, false, 94, 0x0ULL},   // = `cfg.db.unk_ab8`
    {&fw::initdata::HwDataB::unk_abc, 0x03, Kind::Quantity, false, 95, 0x0ULL},   // = `cfg.db.unk_abc`
    {&fw::initdata::HwDataB::unk_ac0, 0x03, Kind::Integer, false, 0, 0x1020ULL},   // 0x1020
    {&fw::initdata::HwDataB::unk_ae4, 0x1C, Kind::Array, false, 0, 0x4ULL},   // [0x0, 0x3, 0x7, 0x7]
    {&fw::initdata::HwDataB::unk_ae4, 0x03, Kind::Array, false, 4, 0x4ULL},   // [0x0, 0xf, 0x3f, 0x3f]
    {&fw::initdata::HwDataB::unk_b10, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 0x1
    {&fw::initdata::HwDataB::timer_offset, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::HwDataB::unk_b24, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 0x1
    {&fw::initdata::HwDataB::unk_b28, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 0x1
    {&fw::initdata::HwDataB::unk_b2c, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 0x1
    {&fw::initdata::HwDataB::unk_b30, 0x1F, Kind::Quantity, false, 96, 0x0ULL},   // = `cfg.db.unk_b30`
    {&fw::initdata::HwDataB::unk_b38_0, 0x1C, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::HwDataB::unk_b38_4, 0x1C, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::HwDataB::unk_b38, 0x1F, Kind::Fill, false, 12, 0xFFFFFFFFULL},   // = `Array::new([0xffffffff; 12])`
    {&fw::initdata::HwDataB::unk_c3c, 0x00, Kind::Integer, false, 0, 0x19ULL},   // 0x19
    {&fw::initdata::HwDataB::unk_c3c, 0x1C, Kind::Integer, false, 0, 0x1AULL},   // 0x1a
};

inline constexpr Value kGlobals[] = {
    {&fw::initdata::Globals::ktrace_enable, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::Globals::unk_24_0, 0x1C, Kind::Integer, false, 0, 0xBB8ULL},   // 3000
    {&fw::initdata::Globals::unk_24, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::Globals::debug, 0x1C, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::Globals::unk_28, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::Globals::unk_2c_0, 0x10, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::Globals::unk_2c_0, 0x0C, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::Globals::unk_2c, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::Globals::unk_30, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::Globals::unk_34, 0x1F, Kind::Integer, false, 0, 0x78ULL},   // 120
    {&fw::initdata::Globals::unk_54, 0x1F, Kind::Quantity, false, 97, 0x0ULL},   // = `cfg.global_unk_54`
    {&fw::initdata::Globals::unk_56, 0x1F, Kind::Integer, false, 0, 0x28ULL},   // 40
    {&fw::initdata::Globals::unk_58, 0x1F, Kind::Integer, false, 0, 0xFFFFULL},   // 0xffff
    {&fw::initdata::Globals::unk_5e, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::Globals::unk_66, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::Globals::unk_8900, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::Globals::pending_submissions, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::Globals::max_power, 0x1F, Kind::Quantity, false, 9, 0x0ULL},   // = `pwr.max_power_mw`
    {&fw::initdata::Globals::max_pstate_scaled, 0x1F, Kind::Quantity, false, 4, 0x0ULL},   // = `max_ps_scaled`
    {&fw::initdata::Globals::max_pstate_scaled_2, 0x1F, Kind::Quantity, false, 4, 0x0ULL},   // = `max_ps_scaled`
    {&fw::initdata::Globals::max_pstate_scaled_3, 0x1F, Kind::Quantity, false, 4, 0x0ULL},   // = `max_ps_scaled`
    {&fw::initdata::Globals::power_zone_count, 0x1F, Kind::Quantity, false, 45, 0x0ULL},   // = `pwr.power_zones.len()`
    {&fw::initdata::Globals::avg_power_filter_tc_periods, 0x1F, Kind::Quantity, false, 98, 0x0ULL},   // = `avg_power_filter_tc_periods`
    {&fw::initdata::Globals::avg_power_ki_dt, 0x1F, Kind::Quantity, true, 54, 0x0ULL},   // = `pwr.avg_power_ki_only * period_s`
    {&fw::initdata::Globals::avg_power_kp, 0x1F, Kind::Quantity, true, 55, 0x0ULL},   // = `pwr.avg_power_kp`
    {&fw::initdata::Globals::avg_power_min_duty_cycle, 0x1F, Kind::Quantity, false, 56, 0x0ULL},   // = `pwr.avg_power_min_duty_cycle`
    {&fw::initdata::Globals::avg_power_target_filter_tc, 0x1F, Kind::Quantity, false, 99, 0x0ULL},   // = `pwr.avg_power_target_filter_tc`
    {&fw::initdata::Globals::unk_89bc, 0x1F, Kind::Quantity, false, 44, 0x0ULL},   // = `cfg.da.unk_8cc`
    {&fw::initdata::Globals::fast_die0_release_temp, 0x1F, Kind::Quantity, false, 39, 0x0ULL},   // = `100 * pwr.fast_die0_release_temp`
    {&fw::initdata::Globals::unk_89c4, 0x1F, Kind::Quantity, false, 40, 0x0ULL},   // = `cfg.da.unk_87c`
    {&fw::initdata::Globals::fast_die0_prop_tgt_delta, 0x1F, Kind::Quantity, false, 43, 0x0ULL},   // = `100 * pwr.fast_die0_prop_tgt_delta`
    {&fw::initdata::Globals::fast_die0_kp, 0x1F, Kind::Quantity, true, 42, 0x0ULL},   // = `pwr.fast_die0_proportional_gain`
    {&fw::initdata::Globals::fast_die0_ki_dt, 0x1F, Kind::Quantity, true, 41, 0x0ULL},   // = `pwr.fast_die0_integral_gain * period_s`
    {&fw::initdata::Globals::unk_89e0, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::Globals::max_power_2, 0x1F, Kind::Quantity, false, 9, 0x0ULL},   // = `pwr.max_power_mw`
    {&fw::initdata::Globals::ppm_kp, 0x1F, Kind::Quantity, true, 17, 0x0ULL},   // = `pwr.ppm_kp`
    {&fw::initdata::Globals::ppm_ki_dt, 0x1F, Kind::Quantity, true, 16, 0x0ULL},   // = `pwr.ppm_ki * period_s`
    {&fw::initdata::Globals::unk_89f4_8, 0x1C, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::Globals::unk_89f4, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::Globals::hws1, 0x1F, Kind::Computed, false, 0, 0x0ULL},   // structure computed by the driver's `hw_shared1` step (Agx.md section 8.4)
    {&fw::initdata::Globals::hws2, 0x1F, Kind::Computed, false, 0, 0x0ULL},   // structure computed by the driver's `hw_shared2` step (Agx.md section 8.4)
    {&fw::initdata::Globals::hws3, 0x1F, Kind::Computed, false, 0, 0x0ULL},   // structure computed by the driver's `hw_shared3` step (Agx.md section 8.4)
    {&fw::initdata::Globals::idle_off_standby_timer, 0x1C, Kind::Quantity, false, 100, 0x0ULL},   // = `pwr.idle_off_standby_timer`
    {&fw::initdata::Globals::unk_hws2_4, 0x1C, Kind::Computed, true, 0, 0x0ULL},   // = `cfg.unk_hws2_4.map(Array::new).unwrap_or_default()`
    {&fw::initdata::Globals::unk_hws2_24, 0x1C, Kind::Quantity, false, 101, 0x0ULL},   // = `cfg.unk_hws2_24`
    {&fw::initdata::Globals::unk_900c, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::Globals::unk_9010_0, 0x1C, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::Globals::unk_903c, 0x1C, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::Globals::unk_903c, 0x03, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::Globals::fault_control, 0x1F, Kind::Quantity, false, 102, 0x0ULL},   // = `module_parameters::fault_control.value()`
    {&fw::initdata::Globals::do_init, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::Globals::progress_check_interval_3d, 0x1F, Kind::Integer, false, 0, 0x28ULL},   // 40
    {&fw::initdata::Globals::progress_check_interval_ta, 0x1F, Kind::Integer, false, 0, 0xAULL},   // 10
    {&fw::initdata::Globals::progress_check_interval_cl, 0x1F, Kind::Integer, false, 0, 0xFAULL},   // 250
    {&fw::initdata::Globals::unk_1102c_0, 0x1C, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::Globals::unk_1102c_4, 0x1C, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::Globals::unk_1102c_8, 0x1C, Kind::Integer, false, 0, 0x64ULL},   // 100
    {&fw::initdata::Globals::unk_1102c_c, 0x1C, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::Globals::idle_off_delay_ms, 0x1F, Kind::Quantity, false, 103, 0x0ULL},   // = `pwr.idle_off_delay_ms`
    {&fw::initdata::Globals::fender_idle_off_delay_ms, 0x1F, Kind::Quantity, false, 104, 0x0ULL},   // = `pwr.fender_idle_off_delay_ms`
    {&fw::initdata::Globals::fw_early_wake_timeout_ms, 0x1F, Kind::Quantity, false, 105, 0x0ULL},   // = `pwr.fw_early_wake_timeout_ms`
    {&fw::initdata::Globals::cl_context_switch_timeout_ms, 0x1F, Kind::Integer, false, 0, 0x28ULL},   // 40
    {&fw::initdata::Globals::cl_kill_timeout_ms, 0x1C, Kind::Integer, false, 0, 0x32ULL},   // 50
    {&fw::initdata::Globals::unk_11edc, 0x1C, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::Globals::unk_11efc, 0x1C, Kind::Zero, false, 0, 0x0ULL},   // 0
};

inline constexpr Value kGpuGlobalStatsFrag[] = {
    {&fw::initdata::GpuGlobalStatsFrag::total_cmds, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::GpuGlobalStatsFrag::unk_4, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::GpuGlobalStatsFrag::stats, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
};

inline constexpr Value kRuntimePointers[] = {
    {&fw::initdata::RuntimePointers::pipes, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::RuntimePointers::device_control, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::RuntimePointers::event, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::RuntimePointers::fw_log, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::RuntimePointers::ktrace, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::RuntimePointers::stats, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::RuntimePointers::stats_vtx, 0x1F, Kind::Object, false, 0, 0x0ULL},   // GPU address of the `stats.vtx` object
    {&fw::initdata::RuntimePointers::stats_frag, 0x1F, Kind::Object, false, 1, 0x0ULL},   // GPU address of the `stats.frag` object
    {&fw::initdata::RuntimePointers::stats_comp, 0x1F, Kind::Object, false, 2, 0x0ULL},   // GPU address of the `stats.comp` object
    {&fw::initdata::RuntimePointers::hwdata_a, 0x1F, Kind::Object, false, 3, 0x0ULL},   // GPU address of the `hwdata_a` object
    {&fw::initdata::RuntimePointers::unkptr_190, 0x1F, Kind::Object, false, 4, 0x0ULL},   // GPU address of the `unkptr_190` object
    {&fw::initdata::RuntimePointers::unkptr_198, 0x1F, Kind::Object, false, 5, 0x0ULL},   // GPU address of the `unkptr_198` object
    {&fw::initdata::RuntimePointers::hwdata_b, 0x1F, Kind::Object, false, 6, 0x0ULL},   // GPU address of the `hwdata_b` object
    {&fw::initdata::RuntimePointers::hwdata_b_2, 0x1F, Kind::Object, false, 6, 0x0ULL},   // GPU address of the `hwdata_b` object
    {&fw::initdata::RuntimePointers::fwlog_buf, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // = `None`
    {&fw::initdata::RuntimePointers::unkptr_1b8, 0x1F, Kind::Object, false, 7, 0x0ULL},   // GPU address of the `unkptr_1b8` object
    {&fw::initdata::RuntimePointers::unkptr_1c0, 0x0F, Kind::Object, false, 8, 0x0ULL},   // GPU address of the `unkptr_1c0` object
    {&fw::initdata::RuntimePointers::unkptr_1c8, 0x0F, Kind::Object, false, 9, 0x0ULL},   // GPU address of the `unkptr_1c8` object
    {&fw::initdata::RuntimePointers::buffer_mgr_ctl_gpu_addr, 0x1F, Kind::Quantity, false, 106, 0x0ULL},   // = `gpu::IOVA_KERN_GPU_BUFMGR_LOW`
    {&fw::initdata::RuntimePointers::buffer_mgr_ctl_fw_addr, 0x1F, Kind::Quantity, false, 107, 0x0ULL},   // = `gpu::IOVA_KERN_GPU_BUFMGR_HIGH`
    {&fw::initdata::RuntimePointers::reserved_pad0, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::RuntimePointers::unk_160, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::RuntimePointers::unk_168, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::RuntimePointers::unk_1d0, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::RuntimePointers::unk_1d4, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::RuntimePointers::unk_1d8, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::RuntimePointers::reserved_pad1, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::RuntimePointers::gpu_scratch, 0x1F, Kind::Computed, false, 0, 0x0ULL},   // = `raw::RuntimeScratch::ver { unk_6b38: 0xff, ..Default::default() }`
};

inline constexpr Value kRuntimeScratch[] = {
    {&fw::initdata::RuntimeScratch::unk_6b38, 0x1F, Kind::Integer, false, 0, 0xFFULL},   // 0xff
};

inline constexpr Value kUatLevelInfo[] = {
    {&fw::initdata::UatLevelInfo::index_shift, 0x1F, Kind::Quantity, false, 108, 0x0ULL},   // = `index_shift`
    {&fw::initdata::UatLevelInfo::unk_1, 0x1F, Kind::Integer, false, 0, 0xEULL},   // 14
    {&fw::initdata::UatLevelInfo::unk_2, 0x1F, Kind::Integer, false, 0, 0xEULL},   // 14
    {&fw::initdata::UatLevelInfo::unk_3, 0x1F, Kind::Integer, false, 0, 0x8ULL},   // 8
    {&fw::initdata::UatLevelInfo::unk_4, 0x1F, Kind::Integer, false, 0, 0x4000ULL},   // 0x4000
    {&fw::initdata::UatLevelInfo::num_entries, 0x1F, Kind::Quantity, false, 109, 0x0ULL},   // = `num_entries`
    {&fw::initdata::UatLevelInfo::unk_8, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::UatLevelInfo::unk_10, 0x1F, Kind::Quantity, false, 110, 0x0ULL},   // = `((1u64 << cfg.uat_oas) - 1) & !(mmu::UAT_PGMSK)`
    {&fw::initdata::UatLevelInfo::index_mask, 0x1F, Kind::Quantity, false, 111, 0x0ULL},   // = `((num_entries - 1) << index_shift)`
};

inline constexpr Value kInitData[] = {
    {&fw::initdata::InitData::ver_info, 0x0C, Kind::Array, false, 8, 0x4ULL},   // [0x6ba0, 0x1f28, 0x601, 0xb0]
    {&fw::initdata::InitData::ver_info, 0x10, Kind::Array, false, 12, 0x4ULL},   // [0xb390, 0x70f8, 0x601, 0xb0]
    {&fw::initdata::InitData::unk_buf, 0x1F, Kind::Object, false, 10, 0x0ULL},   // GPU address of the `unk_buf` object
    {&fw::initdata::InitData::unk_8, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::InitData::unk_c, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::InitData::runtime_pointers, 0x1F, Kind::Object, false, 11, 0x0ULL},   // GPU address of the `runtime_pointers` object
    {&fw::initdata::InitData::globals, 0x1F, Kind::Object, false, 12, 0x0ULL},   // GPU address of the `globals` object
    {&fw::initdata::InitData::fw_status, 0x1F, Kind::Object, false, 13, 0x0ULL},   // GPU address of the `fw_status` object
    {&fw::initdata::InitData::uat_page_size, 0x1F, Kind::Integer, false, 0, 0x4000ULL},   // 0x4000
    {&fw::initdata::InitData::uat_page_bits, 0x1F, Kind::Integer, false, 0, 0xEULL},   // 14
    {&fw::initdata::InitData::uat_num_levels, 0x1F, Kind::Integer, false, 0, 0x3ULL},   // 3
    {&fw::initdata::InitData::uat_level_info, 0x1F, Kind::Computed, false, 0, 0x0ULL},   // level 0: shift 36, 8 entries; level 1: shift 25, 2048 entries; level 2: shift 14, 2048 entries
    {&fw::initdata::InitData::reserved_pad0, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::InitData::host_mapped_fw_allocations, 0x1F, Kind::Integer, false, 0, 0x1ULL},   // 1
    {&fw::initdata::InitData::unk_ac, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::InitData::unk_b0, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::InitData::unk_b4, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
    {&fw::initdata::InitData::unk_b8, 0x1F, Kind::Zero, false, 0, 0x0ULL},   // 0
};

}  // namespace hardware::agx::init
