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
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDml.hpp"

namespace hardware::amd_display {

namespace {

using M = AmdDmlModel;
using V = AmdDisplayVersion;
using Fd = AmdDisplayField;

constexpr uint64_t kPsPerSecondPerKhz = 1'000'000'000;   // cycles / kHz = ms; x 10^9 = ps
constexpr uint64_t kPsPerUsPerMbps = 1'000'000;          // bytes / (bytes per us) = us; x 10^6 = ps
constexpr uint64_t kSaturated = ~uint64_t{0};
constexpr AmdDmlPs kPsMax = 0x7FFF'FFFF'FFFF'FFFF;

// a x b / c (c > 0) without overflowing the product where the quotient fits; saturated where even the quotient does not.
uint64_t mul_div(uint64_t a, uint64_t b, uint64_t c) {
  uint64_t product = 0;
  if (!__builtin_mul_overflow(a, b, &product)) return product / c;
  // a x b / c = (a / c) x b + (a % c) x b / c
  uint64_t result = 0;
  if (__builtin_mul_overflow(a / c, b, &result)) [[unlikely]] return kSaturated;
  const uint64_t r = a % c;
  uint64_t tail = 0;
  if (__builtin_mul_overflow(r, b, &tail)) {
    // r x b / c = r x (b / c) + r x (b % c) / c, the second term truncated on its own (at most one unit low)
    uint64_t whole = 0, part = 0;
    if (__builtin_mul_overflow(r, b / c, &whole) || __builtin_mul_overflow(r, b % c, &part)) [[unlikely]] return kSaturated;
    tail = whole + part / c;
  } else {
    tail /= c;
  }
  if (__builtin_add_overflow(result, tail, &result)) [[unlikely]] return kSaturated;
  return result;
}
AmdDmlPs to_ps(uint64_t value) { return value > uint64_t(kPsMax) ? kPsMax : AmdDmlPs(value); }
// cycles of a clock (kHz) in ps, scaled by (100 + margin) %.
AmdDmlPs cycles_ps(uint64_t cycles, uint32_t khz, uint32_t margin_percent = 0) {
  return to_ps(mul_div(cycles * (100u + margin_percent), kPsPerSecondPerKhz, uint64_t(khz) * 100u));
}
// bytes at a bandwidth in MB/s, in ps.
AmdDmlPs bytes_ps(uint64_t bytes, uint64_t mbps) { return to_ps(mul_div(bytes, kPsPerUsPerMbps, mbps)); }
AmdDmlPs max_ps(AmdDmlPs a, AmdDmlPs b) { return a > b ? a : b; }
AmdDmlPs min_ps(AmdDmlPs a, AmdDmlPs b) { return a < b ? a : b; }
// a x b / c for signed a (c > 0, b >= 0).
AmdDmlPs scale(AmdDmlPs a, uint64_t b, uint64_t c) {
  const uint64_t magnitude = mul_div(uint64_t(a < 0 ? -a : a), b, c);
  const AmdDmlPs value = to_ps(magnitude);
  return a < 0 ? -value : value;
}
uint32_t saturate32(uint64_t value) { return value > 0xFFFF'FFFFu ? 0xFFFF'FFFFu : uint32_t(value); }
uint32_t ns_of(AmdDmlPs ps) { return ps <= 0 ? 0 : saturate32(uint64_t(ps) / uint64_t(kAmdDmlPsPerNs)); }
// ten cycles of the deep-sleep DCFCLK.
AmdDmlPs ten_deep_sleep_cycles(uint32_t khz) { return cycles_ps(10, khz); }

// The surfaces' DPP counts: all and those with DCC.
void count_dpps(ArrayView<const AmdDmlSurfaceRequest> surfaces, uint64_t* active, uint64_t* dcc) {
  uint64_t all = 0, with_dcc = 0;
  for (const AmdDmlSurfaceRequest& s : surfaces) {
    all += s.dpps;
    with_dcc += s.dcc ? s.dpps : 0;
  }
  *active = all;
  *dcc = with_dcc;
}
// NumberOfDPP x dpte_group_bytes x (1 + 8 x levels) x inefficiency for every surface.
uint64_t vm_bytes(const AmdDmlExtraInputs& in, uint32_t inefficiency_milli) {
  if (!in.gpuvm) return 0;
  uint64_t total = 0;
  for (const AmdDmlSurfaceRequest& s : in.surfaces)
    total += mul_div(uint64_t(s.dpps) * in.dpte_group_bytes * (1u + 8u * in.hostvm_dynamic_levels), inefficiency_milli, kAmdDmlUnity);
  return total;
}
// 4.3 Tarb's bytes.
uint64_t tarb_bytes(const AmdDmlExtraInputs& in, uint32_t inefficiency_milli) {
  uint64_t total = 0;
  for (const AmdDmlSurfaceRequest& s : in.surfaces) {
    total += uint64_t(s.dpps) * in.pixel_chunk_kb * 1024u;
    total += s.dcc ? uint64_t(in.meta_chunk_kb) * 1024u : 0;
    total += s.lut3d_bytes;
  }
  return total + vm_bytes(in, inefficiency_milli);
}

constexpr bool has_z8(M m) { return m != M::Dcn20 && m != M::Dcn21 && m != M::Dcn30; }
constexpr bool has_dcn32_terms(M m) { return m == M::Dcn32Dml1 || m == M::Dml2 || amd_dml_is_dml21(m); }

// The G6 temperature-read table of 2.2 (UCLK MHz at or above, us).
struct G6Entry {
  uint32_t uclk_mhz, blackout_us;
};
constexpr G6Entry kG6Table[] = {{96, 23}, {435, 10}, {521, 10}, {731, 8}, {822, 8}, {962, 5}, {1069, 5}, {1187, 5}};

}  // namespace

// ---------------------------------------------------------------------------------------------------------------- 1, 2

bool amd_dml_model(AmdDisplayVersion version, bool dcn32_dml2, AmdDmlModel* model) {
  switch (version) {
    case V::Dcn20: case V::Dcn201: *model = M::Dcn20; return true;
    case V::Dcn21: *model = M::Dcn21; return true;
    case V::Dcn30: case V::Dcn301: case V::Dcn302: case V::Dcn303: *model = M::Dcn30; return true;
    case V::Dcn31: case V::Dcn314: case V::Dcn315: case V::Dcn316: *model = M::Dcn31; return true;
    case V::Dcn32: case V::Dcn321: *model = dcn32_dml2 ? M::Dml2 : M::Dcn32Dml1; return true;
    case V::Dcn35: case V::Dcn351: case V::Dcn36: *model = M::Dml2; return true;
    case V::Dcn401: case V::Dcn42: case V::Dcn421: *model = M::Dml21Dcn4; return true;
    case V::Dcn60: *model = M::Dml21Dcn6; return true;
    default: return false;
  }
}

bool amd_dml_dram_bandwidth(const AmdDmlDram& dram, uint32_t uclk_khz, uint64_t* mbps) {
  if (dram.alt.size() != 0) {
    for (const AmdDmlAltBandwidth& entry : dram.alt) {
      if (entry.min_uclk_khz >= uclk_khz) {
        *mbps = entry.bandwidth_mbps;
        return true;
      }
    }
    return false;
  }
  const uint64_t product = uint64_t(dram.channels) * dram.channel_bytes * dram.transactions_per_clock;
  if (product == 0) [[unlikely]] return false;
  *mbps = uint64_t(uclk_khz) * product / 1000u;
  return true;
}

bool amd_dml_dram_uclk_khz(const AmdDmlDram& dram, uint64_t mbps, uint32_t* uclk_khz) {
  const uint64_t product = uint64_t(dram.channels) * dram.channel_bytes * dram.transactions_per_clock;
  if (product == 0) [[unlikely]] return false;
  *uclk_khz = saturate32((mul_div(mbps, 1000u, 1u) + product - 1) / product);
  return true;
}

AmdDmlPs amd_dml_dcn4_g6_temp_read_blackout(uint32_t uclk_khz) {
  uint32_t us = kG6Table[0].blackout_us;
  for (const G6Entry& e : kG6Table) us = uint64_t(e.uclk_mhz) * 1000u <= uclk_khz ? e.blackout_us : us;
  return AmdDmlPs(us) * kAmdDmlPsPerUs;
}

// ---------------------------------------------------------------------------------------------------------------- 3

bool amd_dml_legacy_latencies(const AmdDmlLegacyLatencyInputs& in, AmdDmlLatencies* out) {
  AmdDmlPs urgent = in.dcn20 ? in.pixel_only : max_ps(in.pixel_only, max_ps(in.pixel_mixed_with_vm, in.vm_only));
  if (in.adjustment) {
    if (in.fclk_khz == 0) [[unlikely]] return false;
    // component x (reference / FCLK - 1) = component x (reference - FCLK) / FCLK; negative when FCLK is above the reference.
    const int64_t difference = int64_t(in.adjustment_fclk_reference_khz) - int64_t(in.fclk_khz);
    const AmdDmlPs term = scale(in.adjustment_fclk_component, uint64_t(difference < 0 ? -difference : difference), in.fclk_khz);
    urgent += difference < 0 ? -term : term;
  }
  *out = {};
  out->urgent = urgent;
  out->trip_to_memory = urgent;
  out->meta_trip_to_memory = urgent;
  return true;
}

bool amd_dml_dcn4x_latencies(const AmdDmlDcn4xLatencyInputs& in, AmdDmlLatencies* out) {
  if (in.qos == nullptr || in.fclk_khz == 0 || in.uclk_khz == 0) [[unlikely]] return false;
  if (in.uclk_level >= kAmdDmlDcn4UclkLevels || in.min_clock_index >= kAmdDmlDcn4UclkLevels) [[unlikely]] return false;
  const AmdDmlDcn4xQos& q = *in.qos;
  const AmdDmlPs round_trip = cycles_ps(q.max_round_trip_fclk, in.fclk_khz, q.fabric_max_margin);
  const AmdDmlPs mall = cycles_ps(q.mall_overhead_fclk, in.fclk_khz);
  *out = {};
  out->urgent = cycles_ps(uint64_t(q.df_response_fclk) + q.mall_overhead_fclk, in.fclk_khz) + round_trip +
                cycles_ps(q.urgent_ramp_uclk[in.uclk_level], in.uclk_khz, q.umc_urgent_ramp_margin);
  out->trip_to_memory = max_ps(mall + round_trip + cycles_ps(q.trip_to_memory_uclk[in.uclk_level], in.uclk_khz, q.umc_max_margin), out->urgent);
  out->meta_trip_to_memory = cycles_ps(q.meta_trip_adder_fclk, in.fclk_khz, q.fabric_max_margin) +
                             cycles_ps(q.trip_to_memory_uclk[in.uclk_level], in.uclk_khz, q.umc_max_margin);
  out->max_urgent = cycles_ps(q.max_latency_urgent_uclk[in.min_clock_index], in.uclk_khz, q.umc_max_margin) + mall + round_trip;
  out->df_response = cycles_ps(q.df_response_fclk, in.fclk_khz);
  return true;
}

AmdDmlLatencies amd_dml_utm_latencies(const AmdDmlUtmSop& sop) {
  AmdDmlLatencies out;
  out.urgent = sop.urgent_ramp;
  out.trip_to_memory = max_ps(sop.urgent_ramp, sop.trip);
  out.meta_trip_to_memory = sop.meta_trip;
  out.max_urgent = sop.max_urgent;
  out.df_response = sop.df_response;
  return out;
}

uint64_t amd_dml_utm_bandwidth(uint64_t sop_mbps, uint32_t dcfclk_khz, uint32_t derate_percent, uint32_t return_bus_bytes) {
  const uint64_t dcfclk_mbps = uint64_t(dcfclk_khz) * derate_percent * return_bus_bytes / 100'000u;
  return sop_mbps < dcfclk_mbps ? sop_mbps : dcfclk_mbps;
}

// ---------------------------------------------------------------------------------------------------------------- 4

uint32_t amd_dml_hostvm_dynamic_levels(bool gpuvm, bool hostvm, uint32_t max_noncached_levels, uint64_t min_page_bytes) {
  if (!(gpuvm && hostvm)) return 0;
  uint32_t fewer = 2;
  fewer = min_page_bytes < (1u << 20) ? 1 : fewer;
  fewer = min_page_bytes < 2048 ? 0 : fewer;
  return max_noncached_levels > fewer ? max_noncached_levels - fewer : 0;
}

bool amd_dml_dcn20_urgent_extra_latency(const AmdDmlDcn20ExtraInputs& in, AmdDmlPs* out) {
  if (in.dcfclk_khz == 0 || in.return_bw_mbps == 0) [[unlikely]] return false;
  uint64_t active = 0, dcc = 0;
  count_dpps(in.surfaces, &active, &dcc);
  const AmdDmlPs round_trip = cycles_ps(uint64_t(in.round_trip_ping_cycles) + 32u, in.dcfclk_khz) +
                              bytes_ps(in.out_of_order_return_per_channel_bytes * in.channels, in.return_bw_mbps);
  AmdDmlPs extra = round_trip + bytes_ps((active * in.pixel_chunk_kb + dcc * in.meta_chunk_kb) * 1024u, in.return_bw_mbps);
  if (in.gpuvm) extra += bytes_ps(active * in.pte_group_bytes, in.return_bw_mbps);
  *out = extra;
  return true;
}

bool amd_dml_dcn20_last_pixel_of_line(ArrayView<const AmdDmlDcn20LineChannel> channels, uint64_t total_read_bandwidth,
                                      uint64_t return_bw_mbps, AmdDmlPs* out) {
  if (return_bw_mbps == 0) [[unlikely]] return false;
  AmdDmlPs largest = 0;
  for (const AmdDmlDcn20LineChannel& c : channels) {
    if (c.read_bandwidth == 0 || c.pixel_clock_khz == 0 || c.h_ratio_milli == 0) [[unlikely]] return false;
    // fabric: width x height x bytes / (ReturnBW x plane / total)
    const uint64_t bytes = uint64_t(c.swath_width) * c.swath_height * c.bytes_per_pixel;
    const AmdDmlPs fabric = to_ps(mul_div(mul_div(bytes, total_read_bandwidth, c.read_bandwidth), kPsPerUsPerMbps, return_bw_mbps));
    AmdDmlPs pipe = 0;
    if (c.v_ratio_milli > kAmdDmlUnity) {
      if (c.scaler_throughput_milli == 0 || c.dppclk_khz == 0) [[unlikely]] return false;
      // width / throughput / DPPCLK
      pipe = to_ps(mul_div(uint64_t(c.swath_width) * kAmdDmlUnity, kPsPerSecondPerKhz, uint64_t(c.scaler_throughput_milli) * c.dppclk_khz));
    } else {
      // width x DPPs / h ratio / pixel clock
      pipe = to_ps(mul_div(uint64_t(c.swath_width) * c.dpps * kAmdDmlUnity, kPsPerSecondPerKhz, uint64_t(c.h_ratio_milli) * c.pixel_clock_khz));
    }
    largest = max_ps(largest, fabric - pipe);
  }
  *out = largest;
  return true;
}

bool amd_dml_extra_latency(const AmdDmlExtraInputs& in, AmdDmlExtraLatency* out) {
  if (in.dcfclk_khz == 0 || in.return_bw_mbps == 0) [[unlikely]] return false;
  uint64_t active = 0, dcc = 0;
  count_dpps(in.surfaces, &active, &dcc);
  const uint64_t bytes = in.reordering_bytes + (active * in.pixel_chunk_kb + dcc * in.meta_chunk_kb) * 1024u +
                         vm_bytes(in, in.hostvm_inefficiency_milli);
  const AmdDmlPs extra = cycles_ps(uint64_t(in.round_trip_ping_cycles) + in.arb_to_ret_cycles, in.dcfclk_khz) + bytes_ps(bytes, in.return_bw_mbps);
  out->extra = extra;
  out->extra_sr = extra;
  out->extra_prefetch = extra;
  return true;
}

bool amd_dml21_extra_latency(const AmdDmlExtraInputs& in, AmdDmlQos qos, AmdDmlExtraLatency* out) {
  if (in.dcfclk_khz == 0 || in.return_bw_mbps == 0) [[unlikely]] return false;
  AmdDmlPs extra = 0, extra_sr = 0;
  if (qos == AmdDmlQos::Legacy) {
    if (in.fclk_khz == 0) [[unlikely]] return false;
    extra = cycles_ps(in.arb_to_ret_cycles, in.dcfclk_khz) + cycles_ps(in.round_trip_ping_cycles, in.fclk_khz) +
            bytes_ps(in.reordering_bytes, in.return_bw_mbps);
    extra_sr = extra;
  } else {
    extra_sr = cycles_ps(in.arb_to_ret_cycles, in.dcfclk_khz);
    extra = extra_sr;
    if (in.max_outstanding_when_urgent_expected) {
      // (ROB - outstanding x largest request) / ReturnBW; signed: a ROB smaller than the outstanding bytes shortens it.
      const int64_t rob = int64_t(in.rob_kb) * 1024;
      const int64_t outstanding = int64_t(in.max_outstanding_requests) * in.largest_request_bytes;
      const int64_t difference = rob - outstanding;
      const AmdDmlPs term = bytes_ps(uint64_t(difference < 0 ? -difference : difference), in.return_bw_mbps);
      extra += difference < 0 ? -term : term;
    }
  }
  extra += in.hostvm_mode1 ? 2 * in.trip_to_memory : 0;
  out->extra_prefetch = extra + bytes_ps(tarb_bytes(in, in.prefetch_hostvm_inefficiency_milli), in.return_bw_mbps);
  const AmdDmlPs tarb = bytes_ps(tarb_bytes(in, in.hostvm_inefficiency_milli), in.return_bw_mbps);
  out->extra = extra + tarb;
  out->extra_sr = extra_sr + tarb;
  return true;
}

// ---------------------------------------------------------------------------------------------------------------- 5

bool amd_dml_watermarks(const AmdDmlWatermarkInputs& in, AmdDmlWatermarks* out) {
  if (in.dcfclk_deep_sleep_khz == 0) [[unlikely]] return false;
  const AmdDmlPs deep_sleep = ten_deep_sleep_cycles(in.dcfclk_deep_sleep_khz);
  const AmdDmlPs ul = in.latency.urgent;
  AmdDmlWatermarks w;
  if (in.model == M::Dcn20) {
    const AmdDmlPs tail = in.dcn20_last_pixel + in.dcn20_urgent_extra;
    w.urgent = ul + tail;
    w.dram_change = in.dram_clock_change + w.urgent;
    w.sr_exit = in.sr_exit + tail + deep_sleep;
    w.sr_enter_exit = in.sr_enter_plus_exit + tail;
    *out = w;
    return true;
  }
  if (!amd_dml_is_dml21(in.model)) {
    const AmdDmlPs el = in.extra.extra;
    w.urgent = ul + el;
    w.dram_change = in.dram_clock_change + w.urgent;
    w.sr_exit = in.sr_exit + el + deep_sleep;
    w.sr_enter_exit = in.sr_enter_plus_exit + el + deep_sleep;
    if (in.model == M::Dcn30) w.sr_enter_exit = max_ps(w.sr_enter_exit, in.dcn30_stutter_swath_transfer);
    if (has_z8(in.model)) {
      w.z8_exit = in.z8_exit + el + deep_sleep;
      w.z8_enter_exit = in.z8_enter_plus_exit + el + deep_sleep;
    }
    if (has_dcn32_terms(in.model)) {
      w.usr = ul + el + in.usr_retraining + in.smn;
      w.fclk_change = in.fclk_change + w.urgent;
    }
    *out = w;
    return true;
  }
  // DML2.1
  const AmdDmlPs el = in.extra.extra, sr = in.extra.extra_sr;
  const bool dcn6 = in.model == M::Dml21Dcn6;
  // dcn4x QoS (always on DCN 6.0): the stutter and Z8 watermarks also wait for the worst urgent latency and the DF response.
  const AmdDmlPs qos_tail = (dcn6 || in.qos != AmdDmlQos::Legacy) ? in.latency.max_urgent + in.latency.df_response : 0;
  w.urgent = ul + el;
  w.usr = ul + el + in.usr_retraining + in.smn;
  w.dram_change = in.dram_clock_change + w.urgent;
  w.fclk_change = in.fclk_change + w.urgent;
  w.sr_exit = in.sr_exit + sr + deep_sleep + qos_tail;
  w.sr_enter_exit = in.sr_enter_plus_exit + sr + deep_sleep + qos_tail;
  w.z8_exit = in.z8_exit + sr + deep_sleep + qos_tail;
  w.z8_enter_exit = in.z8_enter_plus_exit + sr + deep_sleep + qos_tail;
  w.temp_read_ppt = (dcn6 ? max_ps(in.g7_ppt, in.g7_temp_read) : in.g6_temp_read) + w.urgent;
  if (dcn6) {
    w.sr_exit_low_power = in.sr_exit_low_power + sr + deep_sleep + qos_tail;
    w.sr_enter_exit_low_power = in.sr_enter_plus_exit_low_power + sr + deep_sleep + qos_tail;
  }
  *out = w;
  return true;
}

// ---------------------------------------------------------------------------------------------------------------- 6

AmdDisplayWatermarks amd_dml_watermark_set(const AmdDmlWatermarks& wm, const AmdDmlLatencies& latency, const AmdDisplayRegisterMap& registers) {
  AmdDisplayWatermarks w;
  const auto keep = [&registers](Fd field, AmdDmlPs value) { return registers.has_field(field) ? ns_of(value) : 0u; };
  w.urgent_ns = keep(Fd::DchubbubWmDataUrgency_DchubbubArbDataUrgencyWatermarkL, wm.urgent);
  w.pte_meta_urgent_ns = keep(Fd::DchubbubWmPteMetaUrgency_DchubbubArbPteMetaUrgencyWatermarkL, latency.trip_to_memory);
  w.sr_enter_ns = keep(Fd::DchubbubWmSrEnter_DchubbubArbAllowSrEnterWatermarkL, wm.sr_enter_exit);
  w.sr_exit_ns = keep(Fd::DchubbubWmSrExit_DchubbubArbAllowSrExitWatermarkL, wm.sr_exit);
  const bool uclk = registers.has_field(Fd::DchubbubWmUclkPstateChange_DchubbubArbUclkPstateChangeWatermarkL);
  w.dram_clock_change_ns = keep(uclk ? Fd::DchubbubWmUclkPstateChange_DchubbubArbUclkPstateChangeWatermarkL
                                     : Fd::DchubbubWmDramClkChange_DchubbubArbAllowDramClkChangeWatermarkL,
                                wm.dram_change);
  w.fclk_pstate_change_ns = keep(Fd::DchubbubWmFclkPstateChange_DchubbubArbFclkPstateChangeWatermarkL, wm.fclk_change);
  w.usr_retraining_ns = keep(Fd::DchubbubWmUsrRetraining_DchubbubArbUsrRetrainingWatermarkL, wm.usr);
  w.refcyc_per_trip_to_memory_ns = keep(Fd::DchubbubWmRefcycPerTripToMemory_DchubbubArbRefcycPerTripToMemoryL, latency.urgent);
  return w;
}

uint32_t amd_dml_refcycles(AmdDmlPs value, uint32_t refclk_khz) {
  if (value <= 0) return 0;
  return saturate32(mul_div(uint64_t(value), refclk_khz, kPsPerSecondPerKhz));
}

bool amd_dml21_registers(AmdDmlModel model, const AmdDmlWatermarks& wm, const AmdDmlLatencies& latency, const AmdDmlUrgentFractions& fractions,
                         uint32_t refclk_khz, AmdDml21Registers* out) {
  if (!amd_dml_is_dml21(model) || refclk_khz == 0) [[unlikely]] return false;
  const bool dcn6 = model == M::Dml21Dcn6;
  AmdDml21Registers r = {};
  r.fclk_pstate = amd_dml_refcycles(wm.fclk_change, refclk_khz);
  r.sr_enter = amd_dml_refcycles(wm.sr_enter_exit, refclk_khz);
  r.sr_exit = amd_dml_refcycles(wm.sr_exit, refclk_khz);
  r.sr_enter_z8 = amd_dml_refcycles(wm.z8_enter_exit, refclk_khz);
  r.sr_exit_z8 = amd_dml_refcycles(wm.z8_exit, refclk_khz);
  r.temp_read_or_ppt = amd_dml_refcycles(wm.temp_read_ppt, refclk_khz);
  r.uclk_pstate = amd_dml_refcycles(wm.dram_change, refclk_khz);
  r.urgent = amd_dml_refcycles(wm.urgent, refclk_khz);
  r.usr = amd_dml_refcycles(wm.usr, refclk_khz);
  r.refcyc_per_trip_to_mem = amd_dml_refcycles(latency.urgent, refclk_khz);   // quirk 1: the urgent latency, not the trip
  r.refcyc_per_meta_trip_to_mem = amd_dml_refcycles(latency.meta_trip_to_memory, refclk_khz);
  r.frac_urg_bw_flip = fractions.flip_milli;
  r.frac_urg_bw_nom = fractions.nominal_milli;
  r.frac_urg_bw_mall = dcn6 ? 0 : fractions.mall_milli;
  if (dcn6) {
    r.sr_enter_low_power = amd_dml_refcycles(wm.sr_enter_exit_low_power, refclk_khz);
    r.sr_exit_low_power = amd_dml_refcycles(wm.sr_exit_low_power, refclk_khz);
    r.ppt = r.temp_read_or_ppt;
  }
  *out = r;
  return true;
}

AmdDmlPs amd_dml_scale(AmdDmlPs a, uint64_t b, uint64_t c) { return c == 0 ? 0 : scale(a, b, c); }

AmdDmlPs amd_dml_line_time(uint32_t h_total, uint32_t pixel_clock_khz) {
  if (pixel_clock_khz == 0) [[unlikely]] return 0;
  return to_ps(mul_div(h_total, kPsPerSecondPerKhz, pixel_clock_khz));
}

uint32_t amd_dml_lines_ceil(AmdDmlPs time, uint32_t h_total, uint32_t pixel_clock_khz) {
  if (time <= 0 || h_total == 0) return 0;
  // time / (h_total x 10^9 / kHz) = time x kHz / (h_total x 10^9)
  const uint64_t divisor = uint64_t(h_total) * kPsPerSecondPerKhz;
  uint64_t numerator = 0;
  if (__builtin_mul_overflow(uint64_t(time), uint64_t(pixel_clock_khz), &numerator)) [[unlikely]] {
    return saturate32(mul_div(uint64_t(time), pixel_clock_khz, divisor) + 1);
  }
  return saturate32(numerator / divisor + (numerator % divisor != 0));
}

uint32_t amd_dml_lines_floor(AmdDmlPs time, uint32_t h_total, uint32_t pixel_clock_khz) {
  if (time <= 0 || h_total == 0) return 0;
  return saturate32(mul_div(uint64_t(time), pixel_clock_khz, uint64_t(h_total) * kPsPerSecondPerKhz));
}

bool amd_dml_pstate_keepout_lines(AmdDmlPs dram_watermark, uint32_t h_total, uint32_t v_total, uint32_t pixel_clock_khz, uint32_t* lines) {
  if (h_total == 0 || v_total == 0 || pixel_clock_khz == 0) [[unlikely]] return false;
  const uint32_t needed = amd_dml_lines_ceil(dram_watermark, h_total, pixel_clock_khz);
  *lines = needed < v_total - 1 ? needed : v_total - 1;
  return true;
}

// ---------------------------------------------------------------------------------------------------------------- 8

namespace {

// swath width x bytes x v ratio / line time x DPPs, in a unit common to all channels (bytes x pixel kHz / h_total, x 1000).
uint64_t channel_bandwidth(const AmdDmlHidingChannel& c, const AmdDmlHidingPlane& p) {
  return mul_div(uint64_t(c.swath_width) * c.bytes_per_pixel * c.v_ratio_milli * p.dpps, p.pixel_clock_khz, p.h_total);
}

bool channel_valid(const AmdDmlHidingChannel& c) {
  return c.swath_width != 0 && c.swath_height != 0 && c.bytes_per_pixel != 0 && c.h_ratio_milli != 0 && c.v_ratio_milli != 0 && c.v_taps != 0;
}

AmdDmlPs channel_hiding(const AmdDmlHidingInputs& in, const AmdDmlHidingPlane& p, const AmdDmlHidingChannel& c, uint64_t total_bandwidth,
                        AmdDmlPs line_time) {
  // 1. line-buffer lines: min(max lines, floor(LB bits / bits per pixel / (swath width / max(h ratio, 1)))) - (v taps - 1)
  const uint32_t h_ratio = c.h_ratio_milli > kAmdDmlUnity ? c.h_ratio_milli : kAmdDmlUnity;
  const uint64_t fit = mul_div(in.lb_bits, h_ratio, uint64_t(in.lb_bits_per_pixel) * c.swath_width * kAmdDmlUnity);
  const int64_t lb_lines = int64_t(fit < in.max_lb_lines ? fit : in.max_lb_lines) - int64_t(c.v_taps - 1);
  // 2. lines / v ratio x line time
  const AmdDmlPs lb_hiding = scale(line_time, uint64_t(lb_lines < 0 ? -lb_lines : lb_lines) * kAmdDmlUnity, c.v_ratio_milli);
  const AmdDmlPs lb_time = lb_lines < 0 ? -lb_hiding : lb_hiding;
  // 3. effective DET: plus the plane's share of the compressed buffer with unbounded requesting
  uint64_t det = c.det_bytes;
  if (in.unbounded_requesting && total_bandwidth != 0) det += mul_div(uint64_t(in.compbuf_kb) * 1024u, channel_bandwidth(c, p), total_bandwidth);
  // 4. lines in DET, rounded down to the swath height; 5. their time
  uint64_t det_lines = det / c.bytes_per_pixel / c.swath_width;
  det_lines -= det_lines % c.swath_height;
  const AmdDmlPs det_time = scale(line_time, det_lines * kAmdDmlUnity, c.v_ratio_milli);
  // 6. minus the after-scaler delay, and with several surfaces (1 - 1 / surfaces) x swath height x line time / v ratio
  AmdDmlPs hiding = lb_time + det_time - scale(line_time, p.dst_x_after_scaler, p.h_total) - AmdDmlPs(p.dst_y_after_scaler) * line_time;
  const uint64_t surfaces = in.planes.size();
  if (surfaces > 1) hiding -= scale(line_time, (surfaces - 1) * c.swath_height * kAmdDmlUnity, surfaces * c.v_ratio_milli);
  return hiding;
}

}  // namespace

bool amd_dml_active_hiding(const AmdDmlHidingInputs& in, uint32_t index, AmdDmlPs* hiding) {
  if (index >= in.planes.size() || in.lb_bits_per_pixel == 0) [[unlikely]] return false;
  uint64_t total = 0;
  for (const AmdDmlHidingPlane& p : in.planes) {
    if (p.h_total == 0 || p.pixel_clock_khz == 0 || !channel_valid(p.luma) || (p.has_chroma && !channel_valid(p.chroma))) [[unlikely]] return false;
    total += channel_bandwidth(p.luma, p) + (p.has_chroma ? channel_bandwidth(p.chroma, p) : 0);
  }
  const AmdDmlHidingPlane& p = in.planes[index];
  const AmdDmlPs line_time = amd_dml_line_time(p.h_total, p.pixel_clock_khz);
  AmdDmlPs result = channel_hiding(in, p, p.luma, total, line_time);
  if (p.has_chroma) result = min_ps(result, channel_hiding(in, p, p.chroma, total, line_time));
  *hiding = result;
  return true;
}

AmdDmlMargins amd_dml_active_margins(const AmdDmlMarginInputs& in, const AmdDmlWatermarks& wm) {
  AmdDmlMargins m;
  const bool dml2 = in.model == M::Dml2;
  const AmdDmlPs extra = dml2 ? wm.urgent : 0;   // quirk 4
  m.dram = in.hiding - wm.dram_change - extra;
  m.fclk = in.hiding - wm.fclk_change - extra;
  m.usr = in.hiding - wm.usr - extra;
  m.temp_read = amd_dml_is_dml21(in.model) ? in.hiding - wm.temp_read_ppt : 0;
  if (in.writeback) {
    // DML2 takes the minimum of the DRAM margin with the writeback FCLK margin and the other way round (quirk 4).
    m.dram = min_ps(m.dram, dml2 ? in.writeback_fclk_margin : in.writeback_dram_margin);
    m.fclk = min_ps(m.fclk, dml2 ? in.writeback_dram_margin : in.writeback_fclk_margin);
  }
  m.max_active_dram_latency = in.phantom ? 0 : m.dram + in.dram_clock_change_latency;
  return m;
}

AmdDml2Pstate amd_dml2_pstate(ArrayView<const AmdDml2PstatePlane> planes, uint32_t prefetch_mode, bool synchronized_drr) {
  AmdDml2Pstate result;
  // FCLK: planes with a negative margin need vblank.
  uint32_t fclk_fail = 0;
  bool fclk_unsync = false, fclk_drr = false;
  for (const AmdDml2PstatePlane& p : planes) {
    const bool fails = p.fclk_margin < 0;
    fclk_fail += fails;
    fclk_unsync |= fails && !p.synchronized;
    fclk_drr |= fails && p.drr;
  }
  if (fclk_fail == 0) result.fclk = AmdDmlPstate::VActive;
  else if (prefetch_mode > 1 || (fclk_fail > 1 && (fclk_unsync || fclk_drr))) result.fclk = AmdDmlPstate::Unsupported;
  else result.fclk = AmdDmlPstate::VBlank;
  // DRAM: the method from the MALL use, then the planes that fail it.
  for (const AmdDml2PstatePlane& p : planes) {
    if (p.mall == AmdDmlMallUse::SubViewport) result.method = AmdDmlMallUse::SubViewport;
    else if (p.mall == AmdDmlMallUse::FullFrame && result.method == AmdDmlMallUse::None) result.method = AmdDmlMallUse::FullFrame;
  }
  uint32_t fail = 0;
  bool unsync = false, drr = false;
  for (const AmdDml2PstatePlane& p : planes) {
    const bool fails = result.method == AmdDmlMallUse::None ? p.dram_margin < 0 : p.mall != result.method;
    fail += fails;
    unsync |= fails && !p.synchronized;
    drr |= fails && p.drr;
  }
  if (fail == 0) result.dram = AmdDmlPstate::VActive;
  else if (drr) result.dram = (fail == 1 && synchronized_drr) ? AmdDmlPstate::VBlankDrr : AmdDmlPstate::Unsupported;
  else if (fail == 1 || !unsync) result.dram = prefetch_mode > 1 ? AmdDmlPstate::Unsupported : AmdDmlPstate::VBlank;
  else result.dram = AmdDmlPstate::Unsupported;
  return result;
}

AmdDml21Pstate amd_dml21_fclk_pstate(const AmdDml21PstatePlane& plane, AmdDmlPs fclk_blackout) {
  if (plane.fclk_margin > 0) return AmdDml21Pstate::VActive;
  return plane.reserved_vblank >= fclk_blackout ? AmdDml21Pstate::VBlank : AmdDml21Pstate::Unsupported;
}

AmdDml21Pstate amd_dml21_uclk_pstate(const AmdDml21PstatePlane& plane, AmdDmlPs dram_blackout, bool all_streams_blanked) {
  const bool active = plane.dram_margin > 0;
  const bool blank = plane.reserved_vblank >= dram_blackout;
  switch (plane.strategy) {
    case AmdDmlUclkStrategy::Auto:
      if (all_streams_blanked || (active && blank)) return AmdDml21Pstate::VBlankAndVActive;
      if (active) return AmdDml21Pstate::VActive;
      return blank ? AmdDml21Pstate::VBlank : AmdDml21Pstate::Unsupported;
    case AmdDmlUclkStrategy::VActive: return active ? AmdDml21Pstate::VActive : AmdDml21Pstate::Unsupported;
    case AmdDmlUclkStrategy::VBlank: return blank ? AmdDml21Pstate::VBlank : AmdDml21Pstate::Unsupported;
    case AmdDmlUclkStrategy::Drr: return AmdDml21Pstate::Drr;
    case AmdDmlUclkStrategy::MallSubViewport: return AmdDml21Pstate::MallSubViewport;
    case AmdDmlUclkStrategy::MallFullFrame: return AmdDml21Pstate::MallFullFrame;
  }
  return AmdDml21Pstate::Unsupported;
}

bool amd_dml21_z8_supported(ArrayView<const AmdDml21Z8Plane> planes, AmdDmlPs z8_enter_plus_exit, AmdDmlPs z8_enter_exit_watermark) {
  bool supported = true;
  for (const AmdDml21Z8Plane& p : planes) {
    const bool hidden = p.reserved_vblank > z8_enter_plus_exit || p.hiding - z8_enter_exit_watermark > 0;
    supported &= p.phantom || hidden;
  }
  return supported;
}

bool amd_dml_subvp_lines_in_mall(const AmdDmlSubVpInputs& in, uint32_t* lines) {
  if (in.h_total == 0 || in.pixel_clock_khz == 0 || in.luma.swath_height == 0 || (in.has_chroma && in.chroma.swath_height == 0)) [[unlikely]]
    return false;
  const uint32_t dst_y_pstate = amd_dml_lines_ceil(in.dram_clock_change_latency + in.urgent_latency, in.h_total, in.pixel_clock_khz);
  const auto channel = [dst_y_pstate](const AmdDmlSubVpChannel& c) {
    // source lines: dst_y x v ratio rounded up to the swath height
    const uint64_t source = (uint64_t(dst_y_pstate) * c.v_ratio_milli + kAmdDmlUnity - 1) / kAmdDmlUnity;
    const uint64_t pstate_lines = (source + c.swath_height - 1) / c.swath_height * c.swath_height;
    const uint64_t ahead = c.det_lines - c.det_lines % c.swath_height + c.lb_hiding_lines;
    return pstate_lines + ahead + c.meta_row_height;
  };
  uint64_t needed = channel(in.luma);
  if (in.has_chroma) {
    const uint64_t chroma = channel(in.chroma) * ((in.dml21 && in.yuv420) ? 2u : 1u);
    needed = chroma > needed ? chroma : needed;
  }
  *lines = saturate32(needed);
  return true;
}

// ---------------------------------------------------------------------------------------------------------------- 10

bool amd_dml_dcn6_vblank_nom(uint32_t h_total, uint32_t v_total, uint32_t v_active, uint32_t back_porch_lines, uint32_t pixel_clock_khz,
                             bool adaptive_sync_or_replay, uint32_t* lines) {
  if (h_total == 0 || pixel_clock_khz == 0 || v_active > v_total) [[unlikely]] return false;
  const uint32_t available = v_total - v_active;
  // 668 us x 1000 / line time in ns, truncated
  const uint32_t nominal = amd_dml_lines_floor(AmdDmlPs(kAmdDmlDcn6VblankNomUs) * kAmdDmlPsPerUs, h_total, pixel_clock_khz);
  uint32_t result = nominal < available ? nominal : available;
  if (adaptive_sync_or_replay && result < back_porch_lines + 2) result = back_porch_lines + 2;
  *lines = result;
  return true;
}

}  // namespace hardware::amd_display
