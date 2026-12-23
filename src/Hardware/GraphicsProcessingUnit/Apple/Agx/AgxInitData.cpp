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

#include "AgxInitData.hpp"
#include "AgxChannel.hpp"
#include "AgxFloat.hpp"
#include "AgxInitValues.hpp"
#include "AgxVm.hpp"
#include "Utility/StringView.hpp"

namespace hardware::agx {

namespace I = fw::initdata;
using init::Kind;
using init::Quantity;

uint32_t gpu_core_code(const char* core) {
  struct Code {
    const char* name;
    uint32_t code;
  };
  static constexpr Code kCodes[] = {{"G13G", 11}, {"G13S", 12}, {"G13C", 13}, {"G14G", 15}, {"G14S", 16}, {"G14C", 17}, {"G14D", 18}};
  if (core == nullptr) [[unlikely]] return 0;
  const StringView name(core);
  for (const Code& code : kCodes)
    if (name.equals(code.name)) return code.code;
  return 0;
}

namespace {

constexpr uint32_t bit(fw::Combination c) { return 1u << static_cast<uint8_t>(c); }
constexpr bool version_at_least_13_0b4(fw::Combination c) { return c != fw::Combination::G13_V12_3 && c != fw::Combination::G14_V12_4; }

// A quantity's value: an integer, or the bit pattern of a single.
struct Number {
  int64_t integer = 0;
  uint32_t bits = 0;
  bool is_float = false;
  static Number of(int64_t value) { return Number{value, 0, false}; }
  static Number single(uint32_t bits) { return Number{0, bits, true}; }
};

struct Context {
  const AgxInitInputs& in;
  const AgxDerivedPower& d;
  uint32_t level = 0;   // UatLevelInfo: the level being written
};

constexpr uint32_t kLevelShift[3] = {36, 25, 14};
constexpr uint32_t kLevelEntries[3] = {8, 2048, 2048};
constexpr uint32_t kF32_0_95 = 0x3F733333;

Number quantity(Quantity q, const Context& x) {
  const ChipConfig& cfg = *x.in.chip;
  const AgxPowerConfig& p = x.in.power;
  const AgxDerivedPower& d = x.d;
  const GpuIdentity& id = x.in.identity;
  switch (q) {
    case Quantity::cfg_shared1_a4: return Number::of(cfg.shared1_a4);
    case Quantity::cfg_shared2_unk_508: return Number::of(cfg.shared2_unk_508);
    case Quantity::v_clocks_per_period: return Number::of(d.v_clocks_per_period);
    case Quantity::base_ps_scaled: return Number::of(d.base_ps_scaled);
    case Quantity::max_ps_scaled: return Number::of(d.max_ps_scaled);
    case Quantity::one_minus_pwr_filter_a: return Number::single(f32::one_minus(d.pwr_filter_a));
    case Quantity::pwr_filter_a: return Number::single(d.pwr_filter_a);
    case Quantity::pwr_pwr_integral_gain: return Number::single(p.pwr_integral_gain);
    case Quantity::pwr_pwr_integral_min_clamp: return Number::of(p.pwr_integral_min_clamp);
    case Quantity::pwr_max_power_mw: return Number::of(p.max_power_mw);
    case Quantity::pwr_pwr_proportional_gain: return Number::single(p.pwr_proportional_gain);
    case Quantity::negative_max_ps_scaled_over_pwr_max_power_mw:
      return Number::single(f32::div(f32::negate(f32::from_int(d.max_ps_scaled)), f32::from_int(p.max_power_mw)));
    case Quantity::pwr_pwr_min_duty_cycle_minus_max_ps_scaled: return Number::of(int64_t{p.pwr_min_duty_cycle} - d.max_ps_scaled);
    case Quantity::ppm_filter_tc_periods_times_n4: return Number::of(int64_t{d.ppm_filter_tc_periods} * 4);
    case Quantity::one_minus_ppm_filter_a: return Number::single(f32::one_minus(d.ppm_filter_a));
    case Quantity::ppm_filter_a: return Number::single(d.ppm_filter_a);
    case Quantity::pwr_ppm_ki_times_period_s: return Number::single(f32::mul(p.ppm_ki, d.period_s));
    case Quantity::pwr_ppm_kp: return Number::single(p.ppm_kp);
    case Quantity::pwr_pwr_min_duty_cycle: return Number::of(p.pwr_min_duty_cycle);
    case Quantity::pwr_ppm_filter_time_constant_ms: return Number::of(p.ppm_filter_time_constant_ms);
    case Quantity::ppm_filter_tc_ms_rounded_times_base_clock_khz: return Number::of(int64_t{d.ppm_filter_tc_ms_rounded} * d.base_clock_khz);
    case Quantity::pwr_perf_tgt_utilization: return Number::of(p.perf_tgt_utilization);
    case Quantity::pwr_perf_boost_min_util: return Number::of(p.perf_boost_min_util);
    case Quantity::pwr_perf_boost_ce_step: return Number::of(p.perf_boost_ce_step);
    case Quantity::pwr_perf_reset_iters: return Number::of(p.perf_reset_iters);
    case Quantity::pwr_perf_filter_drop_threshold: return Number::of(p.perf_filter_drop_threshold);
    case Quantity::one_minus_perf_filter_a: return Number::single(f32::one_minus(d.perf_filter_a));
    case Quantity::one_minus_perf_filter_a2: return Number::single(f32::one_minus(d.perf_filter_a2));
    case Quantity::perf_filter_a: return Number::single(d.perf_filter_a);
    case Quantity::perf_filter_a2: return Number::single(d.perf_filter_a2);
    case Quantity::pwr_perf_integral_gain: return Number::single(p.perf_integral_gain);
    case Quantity::pwr_perf_integral_gain2: return Number::single(p.perf_integral_gain2);
    case Quantity::pwr_perf_integral_min_clamp: return Number::of(p.perf_integral_min_clamp);
    case Quantity::pwr_perf_proportional_gain: return Number::single(p.perf_proportional_gain);
    case Quantity::pwr_perf_proportional_gain2: return Number::single(p.perf_proportional_gain2);
    case Quantity::boost_ps_count_over_n0_95: return Number::single(f32::div(f32::from_int(d.boost_ps_count), kF32_0_95));
    case Quantity::pwr_max_freq_mhz: return Number::of(p.max_freq_mhz);
    case Quantity::cfg_fast_sensor_mask_n0: return Number::of(static_cast<int64_t>(cfg.fast_sensor_mask[0]));
    case Quantity::cfg_fast_sensor_mask_n1: return Number::of(static_cast<int64_t>(cfg.fast_sensor_mask[1]));
    case Quantity::n100_times_pwr_fast_die0_release_temp: return Number::of(int64_t{100} * p.fast_die0_release_temp);
    case Quantity::cfg_da_unk_87c: return Number::of(cfg.da_unk_87c);
    case Quantity::pwr_fast_die0_integral_gain_times_period_s: return Number::single(f32::mul(p.fast_die0_integral_gain, d.period_s));
    case Quantity::pwr_fast_die0_proportional_gain: return Number::single(p.fast_die0_proportional_gain);
    case Quantity::n100_times_pwr_fast_die0_prop_tgt_delta: return Number::of(int64_t{100} * p.fast_die0_prop_tgt_delta);
    case Quantity::cfg_da_unk_8cc: return Number::of(cfg.da_unk_8cc);
    case Quantity::pwr_power_zones_len: return Number::of(p.power_zone_count);
    case Quantity::one_minus_avg_power_target_filter_a: return Number::single(f32::one_minus(d.avg_power_target_filter_a));
    case Quantity::avg_power_target_filter_a: return Number::single(d.avg_power_target_filter_a);
    case Quantity::n4_times_pwr_avg_power_target_filter_tc: return Number::of(int64_t{4} * p.avg_power_target_filter_tc);
    case Quantity::period_ms_times_pwr_avg_power_target_filter_tc: return Number::of(int64_t{d.period_ms} * p.avg_power_target_filter_tc);
    case Quantity::period_ms_times_pwr_avg_power_target_filter_tc_times_base_clock_khz:
      return Number::of(int64_t{d.period_ms} * p.avg_power_target_filter_tc * d.base_clock_khz);
    case Quantity::n4_times_avg_power_filter_tc_periods: return Number::of(int64_t{4} * d.avg_power_filter_tc_periods);
    case Quantity::one_minus_avg_power_filter_a: return Number::single(f32::one_minus(d.avg_power_filter_a));
    case Quantity::avg_power_filter_a: return Number::single(d.avg_power_filter_a);
    case Quantity::pwr_avg_power_ki_only_times_period_s: return Number::single(f32::mul(p.avg_power_ki_only, d.period_s));
    case Quantity::pwr_avg_power_kp: return Number::single(p.avg_power_kp);
    case Quantity::pwr_avg_power_min_duty_cycle: return Number::of(p.avg_power_min_duty_cycle);
    case Quantity::pwr_avg_power_filter_tc_ms: return Number::of(p.avg_power_filter_tc_ms);
    case Quantity::avg_power_filter_tc_ms_rounded_times_base_clock_khz: return Number::of(int64_t{d.avg_power_filter_tc_ms_rounded} * d.base_clock_khz);
    case Quantity::cfg_da_unk_e24: return Number::of(cfg.da_unk_e24);
    case Quantity::cfg_fast_sensor_mask_alt_n0: return Number::of(static_cast<int64_t>(cfg.fast_sensor_mask_alt[0]));
    case Quantity::cfg_fast_sensor_mask_alt_n1: return Number::of(static_cast<int64_t>(cfg.fast_sensor_mask_alt[1]));
    case Quantity::cfg_fast_die0_sensor_present: return Number::of(cfg.fast_die0_sensor_present);
    case Quantity::pwr_se_inactive_threshold: return Number::of(p.se_inactive_threshold);
    case Quantity::pwr_se_engagement_criteria: return Number::of(p.se_engagement_criteria);
    case Quantity::pwr_se_reset_criteria: return Number::of(p.se_reset_criteria);
    case Quantity::one_minus_filter_a: return Number::single(f32::one_minus(d.filter_a));
    case Quantity::one_minus_filter_1_a: return Number::single(f32::one_minus(d.filter_1_a));
    case Quantity::filter_a: return Number::single(d.filter_a);
    case Quantity::filter_1_a: return Number::single(d.filter_1_a);
    case Quantity::pwr_se_ki_times_period_s: return Number::single(f32::mul(p.se_ki, d.period_s));
    case Quantity::pwr_se_ki_1_times_period_s: return Number::single(f32::mul(p.se_ki_1, d.period_s));
    case Quantity::pwr_se_kp: return Number::single(p.se_kp);
    case Quantity::pwr_se_kp_1: return Number::single(p.se_kp_1);
    case Quantity::pwr_se_filter_time_constant_times_period_ms: return Number::of(int64_t{p.se_filter_time_constant} * d.period_ms);
    case Quantity::pwr_se_filter_time_constant_1_times_period_ms: return Number::of(int64_t{p.se_filter_time_constant_1} * d.period_ms);
    case Quantity::pwr_se_filter_time_constant_times_clocks_per_period_coarse:
      return Number::of(int64_t{p.se_filter_time_constant} * d.clocks_per_period_coarse);
    case Quantity::pwr_se_filter_time_constant_1_times_clocks_per_period_coarse:
      return Number::of(int64_t{p.se_filter_time_constant_1} * d.clocks_per_period_coarse);
    case Quantity::mmu_IOVA_UNK_PAGE: return Number::of(static_cast<int64_t>(vm::kReservedPage));
    case Quantity::gpu_IOVA_KERN_TIMESTAMP_RANGE_start: return Number::of(static_cast<int64_t>(fwspace::kTimestampBase));
    case Quantity::cfg_chip_id: return Number::of(chip_info(cfg.soc).chip_id);
    case Quantity::cfg_db_unk_454: return Number::of(cfg.db_unk_454);
    case Quantity::cfg_base_clock_hz_over_n1000: return Number::of(cfg.base_clock_hz / 1000);
    case Quantity::dyncfg_pwr_power_sample_period: return Number::of(p.power_sample_period);
    case Quantity::cfg_db_unk_4e0: return Number::of(cfg.db_unk_4e0);
    case Quantity::cfg_db_unk_534: return Number::of(cfg.db_unk_534);
    case Quantity::dyncfg_id_num_frags_times_dyncfg_id_num_clusters: return Number::of(int64_t{id.frags_per_cluster} * id.clusters);
    case Quantity::dyncfg_uat_ttb_base: return Number::of(static_cast<int64_t>(x.in.ttb_base));
    case Quantity::cfg_gpu_core: return Number::of(gpu_core_code(cfg.gpu_core));
    case Quantity::dyncfg_id_gpu_rev_id: return Number::of(id.firmware_revision);
    case Quantity::dyncfg_id_num_cores_times_dyncfg_id_num_clusters: return Number::of(int64_t{id.cores_per_cluster} * id.clusters);
    case Quantity::dyncfg_pwr_perf_states_len_minus_n1: return Number::of(int64_t{p.perf_state_count} - 1);
    case Quantity::dyncfg_pwr_perf_states_len: return Number::of(p.perf_state_count);
    case Quantity::dyncfg_pwr_min_sram_microvolt_over_n1000: return Number::of(p.min_sram_microvolt / 1000);
    case Quantity::cfg_db_unk_ab8: return Number::of(cfg.db_unk_ab8);
    case Quantity::cfg_db_unk_abc: return Number::of(cfg.db_unk_abc);
    case Quantity::cfg_db_unk_b30: return Number::of(cfg.db_unk_b30);
    case Quantity::cfg_global_unk_54: return Number::of(cfg.global_unk_54);
    case Quantity::avg_power_filter_tc_periods: return Number::of(d.avg_power_filter_tc_periods);
    case Quantity::pwr_avg_power_target_filter_tc: return Number::of(p.avg_power_target_filter_tc);
    case Quantity::pwr_idle_off_standby_timer: return Number::of(p.idle_off_standby_timer);
    case Quantity::cfg_unk_hws2_24: return Number::of(cfg.unk_hws2_24);
    case Quantity::module_parameters_fault_control_value: return Number::of(x.in.fault_control);
    case Quantity::pwr_idle_off_delay_ms: return Number::of(p.idle_off_delay_ms);
    case Quantity::pwr_fender_idle_off_delay_ms: return Number::of(p.fender_idle_off_delay_ms);
    case Quantity::pwr_fw_early_wake_timeout_ms: return Number::of(p.fw_early_wake_timeout_ms);
    case Quantity::gpu_IOVA_KERN_GPU_BUFMGR_LOW: return Number::of(static_cast<int64_t>(fwspace::kBufferManagerLower));
    case Quantity::gpu_IOVA_KERN_GPU_BUFMGR_HIGH: return Number::of(static_cast<int64_t>(fwspace::kBufferManagerUpper));
    case Quantity::index_shift: return Number::of(kLevelShift[x.level % 3]);
    case Quantity::num_entries: return Number::of(kLevelEntries[x.level % 3]);
    case Quantity::one_shl_cfg_uat_oas_minus_n1_and_not_mmu_UAT_PGMSK: return Number::of(static_cast<int64_t>(uat::output_mask(cfg.uat_oas)));
    case Quantity::num_entries_minus_n1_shl_index_shift:
      return Number::of(static_cast<int64_t>(uint64_t{kLevelEntries[x.level % 3] - 1} << kLevelShift[x.level % 3]));
    case Quantity::Count: break;
  }
  return Number::of(0);
}

// Writes one table of section 12 into `view`. Rows of other combinations are passed over; Computed rows are the caller's.
void apply(AgxFwView& view, ArrayView<const init::Value> table, const Context& x, const uint64_t* objects) {
  const uint32_t mine = bit(view.combination());
  for (const init::Value& value : table) {
    if ((value.combinations & mine) == 0 || value.kind == Kind::Zero || value.kind == Kind::Computed) continue;
    const fw::Field& field = *value.field;
    switch (value.kind) {
      case Kind::Integer:
      case Kind::Float: view.set(field, value.literal); break;
      case Kind::Array:
        for (uint32_t i = 0; i < value.literal; ++i) view.set_element(field, i, init::kArrayPool[value.id + i]);
        break;
      case Kind::Fill:
        for (uint32_t i = 0; i < value.id; ++i) view.set_element(field, i, value.literal);
        break;
      case Kind::Quantity: {
        const Number n = quantity(static_cast<Quantity>(value.id), x);
        if (value.float_field) {
          view.set(field, n.is_float ? n.bits : f32::from_int(n.integer));
        } else if (n.is_float) [[unlikely]] {
          view.set(field, ~uint64_t{0});   // a float into an integer field: a table error, fails the view
        } else {
          view.set_integer(field, n.integer);
        }
        break;
      }
      case Kind::Object: view.set(field, objects[value.id]); break;
      case Kind::Zero:
      case Kind::Computed: break;
    }
  }
}

// --- the driver steps of 8.4

void write_shared1(AgxFwView v, const ChipConfig& cfg, AgxFwView& parent) {
  for (uint32_t i = 0; i < 16; ++i) v.set_integer(I::HwDataShared1::table, cfg.shared1_tab[i], i);
  v.set(I::HwDataShared1::unk_a4, cfg.shared1_a4);
  parent.absorb(v);
}

void write_curve(AgxFwView curve, uint32_t unk_0, uint32_t unk_4, const uint32_t* t1, uint32_t t1_count, const uint32_t* t2, uint32_t t2_count,
                 const uint32_t (*t3)[kMaxPerfStates], uint32_t t3_rows, uint32_t t3_count) {
  using C = I::HwDataShared2Curve;
  curve.set(C::unk_0, unk_0);
  curve.set(C::unk_4, unk_4);
  const uint32_t entries = C::t1.elements(curve.combination());   // 16
  for (uint32_t i = 0; i < entries; ++i) {
    curve.set_element(C::t1, i, (i < t1_count ? t1[i] : t1[0]) & 0xFFFF);
    curve.set_element(C::t2, i, (i < t2_count ? t2[i] : t2[0]) & 0xFFFF);
  }
  const uint32_t rows = C::t3.elements(curve.combination()) / entries;   // 8 rows of 16
  for (uint32_t row = 0; row < rows; ++row)
    for (uint32_t i = 0; i < entries; ++i)
      curve.set_element(C::t3, row * entries + i, row < t3_rows && i < t3_count ? t3[row][i] : 0x3FFFFFF);
}

[[nodiscard]] Status write_shared2(AgxFwView v, const ChipConfig& cfg, const AgxPowerConfig& power, uint32_t* curve2_t1, uint32_t* curve2_t1_count,
                                   AgxFwView& parent) {
  using S = I::HwDataShared2;
  for (uint32_t i = 0; i < 10; ++i) v.set_integer(S::table, cfg.shared2_tab[i], i);
  for (uint32_t i = 0; i < 16; ++i) v.set_element(S::unk_28, i, 0xFF);
  v.set(S::unk_508, cfg.shared2_unk_508);
  *curve2_t1_count = 0;
  const Shared2Curves& curves = cfg.shared2_curves;
  if (curves.present) {
    if (power.perf_state_count > curves.count || curves.count == 0) [[unlikely]] return Status::Invalid;
    uint32_t t1[kMaxPerfStates] = {};
    uint32_t t3[3][kMaxPerfStates] = {};
    for (uint32_t i = 0; i < power.perf_state_count; ++i) {
      const AgxPerfState& state = power.perf_states[i];
      const uint64_t coef = curves.t3_coefs[i];
      if (coef == 0) {
        t1[i] = 0xFFFF;
        for (uint32_t j = 0; j < 3; ++j) t3[j][i] = 0x3FFFFFF;
        continue;
      }
      uint64_t v_max = 0;
      for (uint32_t k = 0; k < state.volt_count; ++k) v_max = state.volt_mv[k] > v_max ? state.volt_mv[k] : v_max;
      const uint64_t f_khz = state.freq_hz / 1000;
      if (f_khz == 0 || v_max == 0) [[unlikely]] return Status::Invalid;
      const uint64_t t1_value = 1000000000ull * curves.t1_coef / (f_khz * v_max);
      if (t1_value > 0xFFFF) [[unlikely]] return Status::Range;
      t1[i] = static_cast<uint32_t>(t1_value);
      for (uint32_t j = 0; j < 3; ++j) {
        uint64_t numerator = 0;
        if (__builtin_mul_overflow(coef, uint64_t{1000000100}, &numerator) ||
            __builtin_mul_overflow(numerator, uint64_t{curves.t3_scales[j]}, &numerator)) [[unlikely]]
          return Status::Range;
        const uint64_t value = numerator / (f_khz * v_max * 6);
        if (value > 0x7FFFFFFF) [[unlikely]] return Status::Range;
        t3[j][i] = static_cast<uint32_t>(value);
      }
    }
    AgxFwView g14 = v.sub<I::HwDataShared2G14>(S::g14);
    g14.set(I::HwDataShared2G14::unk_14, 0x06000000);
    const uint32_t one_t1[1] = {0xFFFF}, one_t2[1] = {0x0F07};
    write_curve(g14.sub<I::HwDataShared2Curve>(I::HwDataShared2G14::curve1), 0, 0x20000000, one_t1, 1, one_t2, 1, nullptr, 0, 0);
    AgxFwView curve2 = g14.sub<I::HwDataShared2Curve>(I::HwDataShared2G14::curve2);
    write_curve(curve2, 7, 0x80000000, t1, power.perf_state_count, curves.t2, curves.count, t3, 3, power.perf_state_count);
    g14.absorb(curve2);
    v.absorb(g14);
    for (uint32_t i = 0; i < power.perf_state_count; ++i) curve2_t1[i] = t1[i];
    *curve2_t1_count = power.perf_state_count;
  }
  parent.absorb(v);
  return Status::Ok;
}

void write_shared3(AgxFwView v, const ChipConfig& cfg, AgxFwView& parent) {
  using S = I::HwDataShared3;
  if (cfg.has_shared3_tab) {
    v.set(S::unk_0, 1);
    v.set(S::unk_4, 500);
    v.set(S::unk_8, cfg.shared3_unk);
    for (uint32_t i = 0; i < 16; ++i) v.set_integer(S::table, cfg.shared3_tab[i], i);
    v.set(S::unk_4c, 1);
  }
  parent.absorb(v);
}

// unk_coef_a1/a2 or b1/b2: one row of the chip's table per present cluster, into both copies.
void write_coefficients(AgxFwView& v, const fw::Field& first, const fw::Field& second, const CoefficientTable& table, uint32_t clusters) {
  const uint32_t per_row = first.elements(v.combination()) / 8;   // MAX_CORES_PER_CLUSTER
  for (uint32_t row = 0; row < clusters && row < table.rows && row < 8; ++row)
    for (uint32_t column = 0; column < table.columns && column < per_row; ++column) {
      v.set_element(first, row * per_row + column, table.bits[row][column]);
      v.set_element(second, row * per_row + column, table.bits[row][column]);
    }
}

}  // namespace

// --- allocation

Status AgxInitData::allocate(AgxKernelHeap heap, uint64_t bytes, Object* out) {
  AgxAllocation allocation;
  const Status status = space_.allocate(heap, bytes, AgxHeap::kGranule, &allocation);
  if (status != Status::Ok) [[unlikely]] return status;
  out->gpu = allocation.gpu;
  out->cpu = allocation.cpu;
  out->heap = heap;
  return Status::Ok;
}

Status AgxInitData::allocate_channel(AgxKernelHeap state_heap, uint64_t state_bytes, AgxKernelHeap ring_heap, uint32_t message_bytes, uint32_t count,
                                     AgxChannelMemory* out) {
  out->state_heap = state_heap;
  out->ring_heap = ring_heap;
  out->message_bytes = message_bytes;
  out->count = count;
  Status status = space_.allocate(state_heap, state_bytes, AgxHeap::kGranule, &out->state);
  if (status != Status::Ok) [[unlikely]] return status;
  return space_.allocate(ring_heap, uint64_t{message_bytes} * count, AgxHeap::kGranule, &out->ring);
}

void AgxInitData::free_one(AgxKernelHeap heap, AgxAllocation& allocation) {
  if (allocation.valid()) (void)space_.free(heap, allocation.gpu);
  allocation = AgxAllocation();
}

Status AgxInitData::allocate_all(const AgxInitInputs& inputs) {
  const fw::Combination c = combination_;
  using O = init::Object;
  struct Plan {
    uint32_t object;
    AgxKernelHeap heap;
    uint64_t bytes;
  };
  const bool g14x = c == fw::Combination::G14X_V13_5;
  const Plan plans[] = {
      {static_cast<uint32_t>(O::stats_vtx), AgxKernelHeap::Private, I::GpuGlobalStatsVtx::kLayout.bytes(c)},
      {static_cast<uint32_t>(O::stats_frag), AgxKernelHeap::Private, I::GpuGlobalStatsFrag::kLayout.bytes(c)},
      {static_cast<uint32_t>(O::stats_comp), AgxKernelHeap::Private, I::GpuStatsComp::kLayout.bytes(c)},
      {static_cast<uint32_t>(O::hwdata_a), AgxKernelHeap::Private, I::HwDataA::kLayout.bytes(c)},
      {static_cast<uint32_t>(O::unkptr_190), AgxKernelHeap::Private, 0x80},
      {static_cast<uint32_t>(O::unkptr_198), AgxKernelHeap::Private, 0xc0},
      {static_cast<uint32_t>(O::hwdata_b), AgxKernelHeap::Private, I::HwDataB::kLayout.bytes(c)},
      {static_cast<uint32_t>(O::unkptr_1b8), AgxKernelHeap::Private, 0x1000},
      {static_cast<uint32_t>(O::unkptr_1c0), AgxKernelHeap::Private, g14x ? 0u : 0x300u},
      {static_cast<uint32_t>(O::unkptr_1c8), AgxKernelHeap::Private, g14x ? 0u : 0x1000u},
      {static_cast<uint32_t>(O::unk_buf), AgxKernelHeap::SharedReadOnly, 0x4000},
      {static_cast<uint32_t>(O::runtime_pointers), AgxKernelHeap::Private, I::RuntimePointers::kLayout.bytes(c)},
      {static_cast<uint32_t>(O::globals), AgxKernelHeap::Private, I::Globals::kLayout.bytes(c)},
      {static_cast<uint32_t>(O::fw_status), AgxKernelHeap::Shared, I::FwStatus::kLayout.bytes(c)},
      {kInitDataObject, AgxKernelHeap::Private, I::InitData::kLayout.bytes(c)},
  };
  static_assert(static_cast<uint32_t>(init::Object::Count) == kInitDataObject, "the InitData object follows the generated objects");
  for (const Plan& plan : plans) {
    if (plan.bytes == 0) continue;
    const Status status = allocate(plan.heap, plan.bytes, &objects_[plan.object]);
    if (status != Status::Ok) [[unlikely]] return status;
  }

  // The channels of 10.9. State structures are shared (both sides write an index in them); see the status file.
  const FirmwareLayout layout = inputs.layout;
  for (uint32_t priority = 0; priority < kPriorities; ++priority)
    for (uint32_t pipe = 0; pipe < kPipeTypes; ++pipe) {
      const Status status = allocate_channel(AgxKernelHeap::Shared, channel::kStateBytes, AgxKernelHeap::Private, run_work_queue_message_bytes(layout),
                                             channel::kPipeMessages, &pipes_[priority][pipe]);
      if (status != Status::Ok) [[unlikely]] return status;
    }
  struct RingPlan {
    Ring ring;
    uint64_t state_bytes;
    AgxKernelHeap ring_heap;
    uint32_t message_bytes, count;
  };
  const RingPlan rings[] = {
      {Ring::DeviceControl, channel::kStateBytes, AgxKernelHeap::Private, device_control_message_bytes(layout), channel::kDeviceControlMessages},
      {Ring::FwCtl, channel::kFwCtlStateBytes, AgxKernelHeap::Shared, channel::kFwCtlMessageBytes, channel::kFwCtlMessages},
      {Ring::Event, channel::kStateBytes, AgxKernelHeap::Shared, channel::kEventMessageBytes, channel::kEventMessages},
      {Ring::FirmwareLog, uint64_t{channel::kStateBytes} * channel::kFirmwareLogSubrings, AgxKernelHeap::Shared, channel::kFirmwareLogMessageBytes,
       channel::kFirmwareLogSubrings * channel::kFirmwareLogMessages},
      {Ring::KernelTrace, channel::kStateBytes, AgxKernelHeap::Shared, channel::kKernelTraceMessageBytes, channel::kKernelTraceMessages},
      {Ring::Statistics, channel::kStateBytes, AgxKernelHeap::Shared, statistics_message_bytes(layout), channel::kStatisticsMessages},
  };
  for (const RingPlan& plan : rings) {
    const Status status = allocate_channel(AgxKernelHeap::Shared, plan.state_bytes, plan.ring_heap, plan.message_bytes, plan.count,
                                           &rings_[static_cast<uint32_t>(plan.ring)]);
    if (status != Status::Ok) [[unlikely]] return status;
  }
  return space_.allocate(AgxKernelHeap::Shared, uint64_t{channel::kFirmwareLogPayloadBytes} * channel::kFirmwareLogSubrings * channel::kFirmwareLogMessages,
                         AgxHeap::kGranule, &fwlog_payload_);
}

AgxFwView AgxInitData::view(uint32_t object, const fw::Layout& layout) {
  if (object >= kObjectCount || objects_[object].gpu == 0) [[unlikely]] {
    AgxFwView failed(ByteView(), layout, combination_);
    return failed;
  }
  return AgxFwView(objects_[object].cpu, layout, combination_);
}

AgxFwView AgxInitData::initdata() { return view(kInitDataObject, I::InitData::kLayout); }
AgxFwView AgxInitData::runtime_pointers() { return view(static_cast<uint32_t>(init::Object::runtime_pointers), I::RuntimePointers::kLayout); }
AgxFwView AgxInitData::globals() { return view(static_cast<uint32_t>(init::Object::globals), I::Globals::kLayout); }
AgxFwView AgxInitData::fw_status() { return view(static_cast<uint32_t>(init::Object::fw_status), I::FwStatus::kLayout); }
AgxFwView AgxInitData::hwdata_a() { return view(static_cast<uint32_t>(init::Object::hwdata_a), I::HwDataA::kLayout); }
AgxFwView AgxInitData::hwdata_b() { return view(static_cast<uint32_t>(init::Object::hwdata_b), I::HwDataB::kLayout); }

// --- step 10: the I/O windows and the SRAM

Status AgxInitData::map_io(const AgxInitInputs& inputs, AgxFwView& b) {
  const ChipConfig& cfg = *inputs.chip;
  const fw::Combination c = combination_;
  const uint32_t slots = I::HwDataB::io_mappings.elements(c);
  if (slots != io_mapping_entries(inputs.layout)) [[unlikely]] return Status::Invalid;
  constexpr uint64_t kDieStride = 0x2000000000ull;
  for (uint32_t i = 0; i < cfg.io_mapping_count; ++i) {
    const IoMapping& m = cfg.io_mappings[i];
    if (m.size == 0 || m.count == 0) continue;
    if (m.slot >= slots || io_window_count_ == kMaxIoWindows) [[unlikely]] return Status::Invalid;
    const uint32_t dies = m.per_die ? cfg.num_dies : 1;
    uint64_t copies[16] = {};
    const uint32_t n = dies * m.count;
    if (dies == 0 || n > 16) [[unlikely]] return Status::Invalid;
    for (uint32_t die = 0; die < dies; ++die)
      for (uint32_t k = 0; k < m.count; ++k) copies[die * m.count + k] = m.base + die * kDieStride + uint64_t{k} * m.stride;
    uint64_t va = 0;
    const Status status = space_.map_mmio_copies(ArrayView<const uint64_t>(copies, n), m.size, m.writable, &va);
    if (status != Status::Ok) [[unlikely]] return status;
    io_windows_[io_window_count_++] = IoWindow{m.slot, va, uint64_t{m.size} * n};
    AgxFwView entry = b.sub<I::IOMapping>(I::HwDataB::io_mappings, m.slot);
    entry.set(I::IOMapping::phys_addr, m.base);
    entry.set(I::IOMapping::virt_addr, va);
    entry.set(I::IOMapping::total_size, uint64_t{m.size} * n);
    entry.set(I::IOMapping::element_size, m.size);
    entry.set(I::IOMapping::readwrite, m.writable ? 1 : 0);
    b.absorb(entry);
  }
  if (version_at_least_13_0b4(c) && cfg.sram_size != 0) {
    uint64_t va = 0;
    const Status status = space_.map_mmio(cfg.sram_base, cfg.sram_size, true, &va);
    if (status != Status::Ok) [[unlikely]] return status;
    sram_va_ = va;
    b.set(I::HwDataB::sgx_sram_ptr, va);
  }
  return Status::Ok;
}

// --- the tree

Status AgxInitData::write_all(const AgxInitInputs& inputs) {
  const ChipConfig& cfg = *inputs.chip;
  const AgxPowerConfig& power = inputs.power;
  const AgxDerivedPower derived = agx_derive_power(power);
  const Context x{inputs, derived, 0};
  const fw::Combination c = combination_;
  uint64_t addresses[kObjectCount] = {};
  for (uint32_t i = 0; i < kObjectCount; ++i) addresses[i] = objects_[i].gpu;

  // HwDataA.
  AgxFwView a = hwdata_a();
  apply(a, init::kHwDataA, x, addresses);
  using A = I::HwDataA;
  for (uint32_t i = 0; i < power.perf_state_count; ++i) a.set_element(A::sram_k, i, cfg.sram_k_bits);
  for (uint32_t i = 0; i < power.power_zone_count; ++i) {
    const AgxPowerZone& zone = power.power_zones[i];
    AgxFwView z = a.sub<I::PowerZone>(A::power_zones, i);
    const uint32_t filter_a = f32::reciprocal(zone.filter_tc);
    z.set(I::PowerZone::target, zone.target);
    z.set_integer(I::PowerZone::target_off, int64_t{zone.target} - zone.target_offset);
    z.set(I::PowerZone::filter_tc_x4, uint64_t{4} * zone.filter_tc);
    z.set(I::PowerZone::filter_tc_xperiod, uint64_t{derived.period_ms} * zone.filter_tc);
    z.set(I::PowerZone::filter_a, filter_a);
    z.set(I::PowerZone::filter_a_neg, f32::one_minus(filter_a));
    if (z.has(I::PowerZone::unk_10)) z.set(I::PowerZone::unk_10, 1320000000);
    a.absorb(z);
  }
  const uint32_t clusters = cfg.max_num_clusters;
  for (uint32_t i = 0; i < clusters; ++i) {
    a.set_element(A::core_leak_coef, i, power.core_leak_coef[i]);
    a.set_element(A::sram_leak_coef, i, power.sram_leak_coef[i]);
  }
  if (a.has(A::aux_leak_coef) && power.has_csafr) {
    AgxFwView aux = a.sub<I::AuxLeakCoef>(A::aux_leak_coef);
    for (uint32_t die = 0; die < cfg.num_dies; ++die) {
      // As the reference driver writes them (Agx.md 8.4): the AFR coefficients into the CS fields and the other way round.
      aux.set_element(I::AuxLeakCoef::cs_1, die, power.leak_coef_afr[die]);
      aux.set_element(I::AuxLeakCoef::cs_2, die, power.leak_coef_afr[die]);
      aux.set_element(I::AuxLeakCoef::afr_1, die, power.leak_coef_cs[die]);
      aux.set_element(I::AuxLeakCoef::afr_2, die, power.leak_coef_cs[die]);
    }
    a.absorb(aux);
  }
  write_coefficients(a, A::unk_coef_a1, A::unk_coef_a2, cfg.unk_coef_a, inputs.identity.clusters);
  write_coefficients(a, A::unk_coef_b1, A::unk_coef_b2, cfg.unk_coef_b, inputs.identity.clusters);
  // T81xxData: T8103 and T8112 before 13.3 (8.4); zero elsewhere.
  if ((cfg.soc == Soc::T8103 || cfg.soc == Soc::T8112) && !version_at_least_13_0b4(c)) {
    AgxFwView t = a.sub<I::T81xxData>(A::t81xx_data);
    t.set(I::T81xxData::unk_d8c, 0x80000000u);
    t.set(I::T81xxData::unk_d90, 4);
    t.set(I::T81xxData::unk_d9c, 0x3F19999A);   // 0.6
    t.set(I::T81xxData::unk_da4, 0x3ECCCCCD);   // 0.4
    t.set(I::T81xxData::unk_dac, 0x3EC562E1);   // 0.38552
    t.set(I::T81xxData::unk_db8, 0x47800000);   // 65536.0
    t.set(I::T81xxData::unk_dbc, 0x4158F5C3);   // 13.56
    t.set(I::T81xxData::max_pstate_scaled, uint64_t{100} * power.perf_max_pstate);
    a.absorb(t);
  }
  if (a.has(A::unk_e10_0)) {
    AgxFwView extra = a.sub<I::HwDataA130Extra>(A::unk_e10_0);
    apply(extra, init::kHwDataA130Extra, x, addresses);
    a.absorb(extra);
  }
  uint32_t curve2_t1[kMaxPerfStates] = {}, curve2_count = 0;
  write_shared1(a.sub<I::HwDataShared1>(A::hws1), cfg, a);
  Status status = write_shared2(a.sub<I::HwDataShared2>(A::hws2), cfg, power, curve2_t1, &curve2_count, a);
  if (status != Status::Ok) [[unlikely]] return status;
  write_shared3(a.sub<I::HwDataShared3>(A::hws3), cfg, a);
  if (c == fw::Combination::G14X_V13_5 && a.has(A::unk_hws2))
    for (uint32_t i = 0; i < curve2_count; ++i) a.set_element(A::unk_hws2, i, curve2_t1[i] == 0xFFFF ? 0 : curve2_t1[i] / 2);
  if (!a.ok()) [[unlikely]] return Status::Invalid;

  // HwDataB.
  AgxFwView b = hwdata_b();
  apply(b, init::kHwDataB, x, addresses);
  using B = I::HwDataB;
  const uint32_t min_sram_mv = power.min_sram_microvolt / 1000;
  const uint32_t voltage_columns = B::voltages.elements(c) / kMaxPerfStates;   // 8
  const uint64_t base_freq = power.perf_states[power.perf_base_pstate].freq_hz, max_freq = power.perf_states[power.perf_max_pstate].freq_hz;
  for (uint32_t i = 0; i < power.perf_state_count; ++i) {
    const AgxPerfState& state = power.perf_states[i];
    b.set_element(B::frequencies, i, state.freq_hz / 1000000);
    for (uint32_t j = 0; j < voltage_columns && j < kMaxVoltages; ++j) {
      const uint32_t volt = state.volt_mv[j];
      b.set_element(B::voltages, i * voltage_columns + j, volt);
      b.set_element(B::voltages_sram, i * voltage_columns + j, volt > min_sram_mv ? volt : min_sram_mv);
    }
    b.set_element(B::sram_k, i, cfg.sram_k_bits);
    b.set_element(B::rel_max_powers, i, uint64_t{state.power_mw} * 100 / power.max_power_mw);
    uint64_t boost = 0;
    if (i > power.perf_base_pstate) {
      const uint64_t step = (max_freq - base_freq) / 100;
      if (step == 0 || state.freq_hz < base_freq) [[unlikely]] return Status::Invalid;
      boost = (state.freq_hz - base_freq) / step;
    }
    b.set_element(B::rel_boost_freqs, i, boost);
  }
  if (b.has(B::unk_arr_0))
    for (uint32_t i = 0; i < 16; ++i) b.set_element(B::unk_arr_0, i, i);
  if (b.has(B::aux_ps) && power.has_csafr) {
    using P = I::HwDataBAuxPStates;
    AgxFwView aux = b.sub<P>(B::aux_ps);
    const uint32_t min_csafr_mv = power.csafr_min_sram_microvolt / 1000;
    aux.set(P::cs_max_pstate, power.cs_state_count - 1);
    for (uint32_t i = 0; i < power.cs_state_count; ++i) {
      aux.set_element(P::cs_frequencies, i, power.cs_states[i].freq_hz / 1000000);
      for (uint32_t die = 0; die < kMaxDieVoltages; ++die) {
        const uint32_t volt = power.cs_states[i].volt_mv[die];
        aux.set_element(P::cs_voltages, i * kMaxDieVoltages + die, volt);
        aux.set_element(P::cs_voltages_sram, i * kMaxDieVoltages + die, volt > min_csafr_mv ? volt : min_csafr_mv);
      }
    }
    aux.set(P::afr_max_pstate, power.afr_state_count - 1);
    for (uint32_t i = 0; i < power.afr_state_count; ++i) {
      aux.set_element(P::afr_frequencies, i, power.afr_states[i].freq_hz / 1000000);
      for (uint32_t die = 0; die < kMaxDieVoltages; ++die) {
        const uint32_t volt = power.afr_states[i].volt_mv[die];
        aux.set_element(P::afr_voltages, i * kMaxDieVoltages + die, volt);
        aux.set_element(P::afr_voltages_sram, i * kMaxDieVoltages + die, volt > min_csafr_mv ? volt : min_csafr_mv);
      }
    }
    b.absorb(aux);
  }
  status = map_io(inputs, b);
  if (status != Status::Ok) [[unlikely]] return status;
  if (!b.ok()) [[unlikely]] return Status::Invalid;

  // Globals.
  AgxFwView g = globals();
  apply(g, init::kGlobals, x, addresses);
  using G = I::Globals;
  for (uint32_t i = 0; i < power.power_zone_count; ++i) {
    const AgxPowerZone& zone = power.power_zones[i];
    AgxFwView z = g.sub<I::PowerZoneGlobal>(G::power_zones, i);
    z.set(I::PowerZoneGlobal::target, zone.target);
    z.set_integer(I::PowerZoneGlobal::target_off, int64_t{zone.target} - zone.target_offset);
    z.set(I::PowerZoneGlobal::filter_tc, zone.filter_tc);
    g.absorb(z);
  }
  write_shared1(g.sub<I::HwDataShared1>(G::hws1), cfg, g);
  uint32_t unused[kMaxPerfStates] = {}, unused_count = 0;
  status = write_shared2(g.sub<I::HwDataShared2>(G::hws2), cfg, power, unused, &unused_count, g);
  if (status != Status::Ok) [[unlikely]] return status;
  write_shared3(g.sub<I::HwDataShared3>(G::hws3), cfg, g);
  if (g.has(G::unk_hws2_4) && cfg.has_unk_hws2_4)
    for (uint32_t i = 0; i < 8; ++i) g.set_element(G::unk_hws2_4, i, cfg.unk_hws2_4_bits[i]);
  if (cfg.global_tab_count != 0) {
    for (uint32_t i = 0; i < cfg.global_tab_count; ++i) g.set_element(G::unk_118ec, i, cfg.global_tab[i]);
    g.set(G::unk_118e8, 1);
  }
  if (!g.ok()) [[unlikely]] return Status::Invalid;

  // The statistics (12.7: all zero) need no writes. RuntimePointers: the table, the scratch area and the channel descriptors (step 9).
  AgxFwView r = runtime_pointers();
  apply(r, init::kRuntimePointers, x, addresses);
  using R = I::RuntimePointers;
  AgxFwView scratch = r.sub<I::RuntimeScratch>(R::gpu_scratch);
  apply(scratch, init::kRuntimeScratch, x, addresses);
  r.absorb(scratch);
  auto descriptor = [&](AgxFwView& parent, const fw::Field& field, uint32_t index, const AgxChannelMemory& memory) {
    AgxFwView ring = parent.sub<I::ChannelRing>(field, index);
    ring.set(I::ChannelRing::state, memory.state.gpu);
    ring.set(I::ChannelRing::ring, memory.ring.gpu);
    parent.absorb(ring);
  };
  for (uint32_t priority = 0; priority < kPriorities; ++priority) {
    AgxFwView pipes = r.sub<I::PipeChannels>(R::pipes, priority);
    descriptor(pipes, I::PipeChannels::vtx, 0, pipes_[priority][0]);
    descriptor(pipes, I::PipeChannels::frag, 0, pipes_[priority][1]);
    descriptor(pipes, I::PipeChannels::comp, 0, pipes_[priority][2]);
    r.absorb(pipes);
  }
  descriptor(r, R::device_control, 0, ring(Ring::DeviceControl));
  descriptor(r, R::event, 0, ring(Ring::Event));
  descriptor(r, R::fw_log, 0, ring(Ring::FirmwareLog));
  descriptor(r, R::ktrace, 0, ring(Ring::KernelTrace));
  descriptor(r, R::stats, 0, ring(Ring::Statistics));
  r.set(R::fwlog_buf, fwlog_payload_.gpu);
  if (!r.ok()) [[unlikely]] return Status::Invalid;

  // FwStatus: the FwCtl ring (the halt flags start at zero).
  AgxFwView s = fw_status();
  descriptor(s, I::FwStatus::fwctl_channel, 0, ring(Ring::FwCtl));
  if (!s.ok()) [[unlikely]] return Status::Invalid;

  // InitData with the UAT geometry.
  AgxFwView root = initdata();
  apply(root, init::kInitData, x, addresses);
  for (uint32_t level = 0; level < 3; ++level) {
    AgxFwView info = root.sub<I::UatLevelInfo>(I::InitData::uat_level_info, level);
    const Context at_level{inputs, derived, level};
    apply(info, init::kUatLevelInfo, at_level, addresses);
    root.absorb(info);
  }
  if (!root.ok()) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

Status AgxInitData::build(const AgxInitInputs& inputs) {
  if (built_ || inputs.chip == nullptr || !space_.ready()) [[unlikely]] return Status::Invalid;
  const ChipConfig& cfg = *inputs.chip;
  // The layout must be one the chip accepts (8.1).
  const bool g14x_chip = cfg.soc == Soc::T6020 || cfg.soc == Soc::T6021 || cfg.soc == Soc::T6022;
  const bool g14_chip = cfg.soc == Soc::T8112;
  const GpuLayout gpu = g14x_chip ? GpuLayout::G14X : g14_chip ? GpuLayout::G14 : GpuLayout::G13;
  const FirmwareVersion v = inputs.layout.version;
  const bool accepted = inputs.layout.gpu == gpu && (v == FirmwareVersion::V13_5 || (v == FirmwareVersion::V12_3 && gpu == GpuLayout::G13) ||
                                                     (v == FirmwareVersion::V12_4 && gpu == GpuLayout::G14));
  if (!accepted || inputs.power.perf_state_count == 0 || inputs.power.max_power_mw == 0) [[unlikely]] return Status::Invalid;
  combination_ = combination_of(inputs.layout);
  Status status = allocate_all(inputs);
  if (status == Status::Ok) status = space_.map_buffer_manager_control();
  if (status == Status::Ok) buffer_manager_mapped_ = true;
  if (status == Status::Ok) status = write_all(inputs);
  if (status != Status::Ok) [[unlikely]] {
    built_ = true;   // so that release() takes everything back
    release();
    return status;
  }
  built_ = true;
  return Status::Ok;
}

void AgxInitData::release() {
  if (!built_) return;
  for (uint32_t i = 0; i < io_window_count_; ++i) (void)space_.unmap_mmio(io_windows_[i].va);
  io_window_count_ = 0;
  if (sram_va_ != 0) (void)space_.unmap_mmio(sram_va_);
  sram_va_ = 0;
  if (buffer_manager_mapped_) (void)space_.unmap_buffer_manager_control();
  buffer_manager_mapped_ = false;
  for (Object& object : objects_) {
    if (object.gpu != 0) (void)space_.free(object.heap, object.gpu);
    object = Object();
  }
  for (auto& priority : pipes_)
    for (AgxChannelMemory& memory : priority) {
      free_one(memory.state_heap, memory.state);
      free_one(memory.ring_heap, memory.ring);
    }
  for (AgxChannelMemory& memory : rings_) {
    free_one(memory.state_heap, memory.state);
    free_one(memory.ring_heap, memory.ring);
  }
  free_one(AgxKernelHeap::Shared, fwlog_payload_);
  built_ = false;
}

}  // namespace hardware::agx
