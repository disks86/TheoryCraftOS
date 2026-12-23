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

// The bandwidth model of docs/Hardware/AMD/DisplayCore.Dml.md (DisplayCore.md 11.6): the DRAM bandwidth from UCLK (2.3), the DCN 4.0.1
// QoS bounding box (2.2), the latencies (3), the extra latency (4), the display watermarks of every model (5), their conversion into
// HUBBUB nanoseconds and DML2.1 register values (6.1, 6.2), the p-state keep-out (6.3), the active latency hiding and its margins (8.1),
// the memory clock-change classification of DML2 and DML2.1 (8.2, 8.3), the SubVP MALL lines (8.4) and the DCN 6.0 nominal vblank
// (10). The writeback watermarks of 7 are in AmdDisplayDwb.hpp and FAMS2 (9) in AmdDisplayFams2.hpp.
//
// Integer arithmetic only (the kernel has no floating point): times are signed picoseconds (AmdDmlPs; a model value can go negative,
// as a margin does), clocks in kHz, bandwidths in MB/s (bytes per microsecond) and ratios in thousandths. Every function is pure.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHubbub.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

using AmdDmlPs = int64_t;
inline constexpr AmdDmlPs kAmdDmlPsPerUs = 1'000'000;
inline constexpr AmdDmlPs kAmdDmlPsPerNs = 1'000;
inline constexpr uint32_t kAmdDmlUnity = 1000;   // a ratio of 1.0 in thousandths

// ---------------------------------------------------------------------------------------------------------------- 1. model versions

enum class AmdDmlModel : uint8_t {
  Dcn20,       // DML1 DCN 2.0 and 2.0.1 (UrgentLatencyPixelDataOnly, the last-pixel-of-line term)
  Dcn21,       // DML1 DCN 2.1
  Dcn30,       // DML1 DCN 3.0.x (the "final" DRAM latency, the swath-transfer floor on stutter enter+exit)
  Dcn31,       // DML1 DCN 3.1.x (adds Z8)
  Dcn32Dml1,   // DML1 DCN 3.2 variant (adds USR and FCLK)
  Dml2,        // DML2: DCN 3.2 (when chosen), 3.5, 3.5.1, 3.6
  Dml21Dcn4,   // DML2.1 core dcn4: DCN 4.0.1, 4.2, 4.2.1
  Dml21Dcn6,   // DML2.1 core dcn6: DCN 6.0
};
// Section 1. DCN 3.2 and 3.2.1 run DML1 or DML2 (`dcn32_dml2` picks). False for DCE and DCN 1.0 ("dcn_calcs", not covered).
[[nodiscard]] bool amd_dml_model(AmdDisplayVersion version, bool dcn32_dml2, AmdDmlModel* model);
[[nodiscard]] constexpr bool amd_dml_is_dml21(AmdDmlModel m) { return m == AmdDmlModel::Dml21Dcn4 || m == AmdDmlModel::Dml21Dcn6; }

// The QoS type: Legacy (DML1, DML2 and DML2.1's older type), Dcn4x (DCN 4.x) and Utm (DCN 6.0, which is also dcn4x for the formulas).
enum class AmdDmlQos : uint8_t { Legacy, Dcn4x, Utm };

// ---------------------------------------------------------------------------------------------------------------- 2. inputs

// 2.3: one entry of the `alt_clock_bw_conversion` table.
struct AmdDmlAltBandwidth {
  uint32_t min_uclk_khz = 0;
  uint64_t bandwidth_mbps = 0;   // before derating
};
struct AmdDmlDram {
  uint32_t channels = 0, channel_bytes = 0, transactions_per_clock = 0;
  ArrayView<const AmdDmlAltBandwidth> alt;   // empty: the product rule
};
// 2.3: UCLK (kHz) x channels x width x transactions / 1000, or the first alt entry whose minimum UCLK is at or above the clock.
// False for a zero product (without a table) or a clock above every table entry.
[[nodiscard]] bool amd_dml_dram_bandwidth(const AmdDmlDram& dram, uint32_t uclk_khz, uint64_t* mbps);
// The inverse of the product rule, rounded up to whole kHz. False for a zero product.
[[nodiscard]] bool amd_dml_dram_uclk_khz(const AmdDmlDram& dram, uint64_t mbps, uint32_t* uclk_khz);

// 2.2: the DCN 4.0.1 "dcn4x" QoS parameters (dml2_socbb_dcn401). Cycle counts per UCLK DPM level 0..7.
inline constexpr uint32_t kAmdDmlDcn4UclkLevels = 8;
struct AmdDmlDcn4xQos {
  uint32_t df_response_fclk, max_round_trip_fclk, mall_overhead_fclk, meta_trip_adder_fclk, average_transport_fclk;
  uint32_t umc_urgent_ramp_margin, umc_max_margin, umc_average_margin, fabric_max_margin, fabric_average_margin;   // percent
  uint32_t urgent_ramp_uclk[kAmdDmlDcn4UclkLevels];
  uint32_t trip_to_memory_uclk[kAmdDmlDcn4UclkLevels];   // also the meta trip and the maximum latency when not urgent
  uint32_t max_latency_urgent_uclk[kAmdDmlDcn4UclkLevels];   // also the average latency when urgent
  uint32_t average_latency_nonurgent_uclk[kAmdDmlDcn4UclkLevels];
};
// Usable percent of the ideal bandwidth.
struct AmdDmlDerate {
  uint8_t dram, fabric, dcfclk;
};
struct AmdDmlDcn401Bb {
  AmdDmlDcn4xQos qos;
  AmdDmlDerate system_active_urgent, mall_prefetch_urgent, mall_prefetch_average, system_idle_average;
  uint32_t writeback_latency_us, dram_clock_change_us, stutter_enter_exit_us, stutter_exit_us;
  uint32_t return_bus_bytes, fabric_return_bytes, max_outstanding_requests;
  uint32_t dram_channels, dram_channel_bytes, dram_transactions;
  uint32_t dchub_refclk_khz, mall_mb, mcache_count, mcache_bytes, mcache_line_bytes, max_fclk_for_uclk_dpm_khz;
};
inline constexpr AmdDmlDcn401Bb kAmdDmlDcn401Bb = {
    {300, 350, 50, 36, 260, 50, 30, 20, 20, 10,
     {472, 546, 564, 613, 632, 665, 689, 716},
     {827, 848, 853, 869, 874, 885, 895, 902},
     {72, 146, 164, 213, 232, 265, 289, 316},
     {117, 133, 136, 149, 153, 161, 167, 174}},
    {22, 76, 100}, {40, 83, 100}, {30, 62, 83}, {70, 83, 100},
    0, 400, 54, 41,
    64, 64, 512,
    16, 2, 16,
    50'000, 64, 8, 2048, 32, 1'250'000,
};
// The "variant A" table: average transport 257 cycles, writeback 12 us, MALL prefetch average DRAM derate 33 %.
inline constexpr AmdDmlDcn401Bb kAmdDmlDcn401BbVariantA = [] {
  AmdDmlDcn401Bb bb = kAmdDmlDcn401Bb;
  bb.qos.average_transport_fclk = 257;
  bb.writeback_latency_us = 12;
  bb.mall_prefetch_average.dram = 33;
  return bb;
}();
inline constexpr AmdDmlDerate kAmdDmlDcn401VariantAPerDpm = {17, 57, 75};
// 2.2: the G6 temperature-read blackout for a UCLK without a bounding-box value: the entry of the highest UCLK not above the clock
// (below the first entry, its 23 us, the largest).
[[nodiscard]] AmdDmlPs amd_dml_dcn4_g6_temp_read_blackout(uint32_t uclk_khz);

// ---------------------------------------------------------------------------------------------------------------- 3. latencies

struct AmdDmlLatencies {
  AmdDmlPs urgent = 0, trip_to_memory = 0, meta_trip_to_memory = 0;
  AmdDmlPs max_urgent = 0, df_response = 0;   // dcn4x and UTM only
};
// 3.1 / 3.2 legacy: the largest of the three urgent latencies (DCN 2.0: pixel data only), plus, with the adjustment, the fabric
// component x (reference / FCLK - 1); trip and meta trip equal it. False for a zero FCLK with the adjustment.
struct AmdDmlLegacyLatencyInputs {
  bool dcn20 = false;
  AmdDmlPs pixel_only = 0, pixel_mixed_with_vm = 0, vm_only = 0;
  bool adjustment = false;
  AmdDmlPs adjustment_fclk_component = 0;
  uint32_t adjustment_fclk_reference_khz = 0, fclk_khz = 0;
};
[[nodiscard]] bool amd_dml_legacy_latencies(const AmdDmlLegacyLatencyInputs& in, AmdDmlLatencies* out);
// 3.1 to 3.3 dcn4x from the QoS cycles at `uclk_level` (MaxUrgentLatency at `min_clock_index`). False for a zero clock or a level
// out of range.
struct AmdDmlDcn4xLatencyInputs {
  const AmdDmlDcn4xQos* qos = &kAmdDmlDcn401Bb.qos;
  uint32_t uclk_level = 0, min_clock_index = 0;
  uint32_t fclk_khz = 0, uclk_khz = 0;
};
[[nodiscard]] bool amd_dml_dcn4x_latencies(const AmdDmlDcn4xLatencyInputs& in, AmdDmlLatencies* out);
// 3.4: the chosen UTM SoC operating point (picoseconds as the table holds them).
struct AmdDmlUtmSop {
  AmdDmlPs urgent_ramp = 0, trip = 0, meta_trip = 0, max_urgent = 0, df_response = 0;
  uint64_t min_available_urgent_bw_mbps = 0, min_available_nominal_bw_mbps = 0;
};
[[nodiscard]] AmdDmlLatencies amd_dml_utm_latencies(const AmdDmlUtmSop& sop);
// 3.4: min(the SOP's bandwidth, DCFCLK x derate % / 100 x return bus width).
[[nodiscard]] uint64_t amd_dml_utm_bandwidth(uint64_t sop_mbps, uint32_t dcfclk_khz, uint32_t derate_percent, uint32_t return_bus_bytes);

// ---------------------------------------------------------------------------------------------------------------- 4. extra latency

// One surface's share of the extra bytes.
struct AmdDmlSurfaceRequest {
  uint32_t dpps = 1;
  bool dcc = false;
  uint32_t lut3d_bytes = 0;   // DML2.1: the 3D-LUT bytes per group when the surface fetches one
};
// 4.2: the HostVM levels that are not cached: 0 without both GPUVM and HostVM; the maximum for a minimum page below 2 KB, one fewer
// below 1 MB, two fewer otherwise (never below 0).
[[nodiscard]] uint32_t amd_dml_hostvm_dynamic_levels(bool gpuvm, bool hostvm, uint32_t max_noncached_levels, uint64_t min_page_bytes);

// 4.1 DCN 2.0.
struct AmdDmlDcn20ExtraInputs {
  uint32_t round_trip_ping_cycles = 0, dcfclk_khz = 0;
  uint64_t out_of_order_return_per_channel_bytes = 0;
  uint32_t channels = 0;
  uint64_t return_bw_mbps = 0;
  uint32_t pixel_chunk_kb = 0, meta_chunk_kb = 0;
  ArrayView<const AmdDmlSurfaceRequest> surfaces;
  bool gpuvm = false;
  uint64_t pte_group_bytes = 0;
};
// UrgentExtraLatency. False for a zero clock or bandwidth.
[[nodiscard]] bool amd_dml_dcn20_urgent_extra_latency(const AmdDmlDcn20ExtraInputs& in, AmdDmlPs* out);
// One luma or chroma channel of a plane for LastPixelOfLineExtraWatermark (chroma: its own, already halved, width and ratios).
struct AmdDmlDcn20LineChannel {
  uint32_t swath_width = 0, swath_height = 0, bytes_per_pixel = 0;
  uint64_t read_bandwidth = 0;   // the plane's read bandwidth, in the unit of total_read_bandwidth
  uint32_t dpps = 1, h_ratio_milli = kAmdDmlUnity, v_ratio_milli = kAmdDmlUnity;
  uint32_t pixel_clock_khz = 0;
  uint32_t scaler_throughput_milli = kAmdDmlUnity, dppclk_khz = 0;   // used when the vertical ratio is above 1
};
// The largest data-fabric minus display-pipe line delivery time; 0 when the fabric is faster everywhere. False for a zero divisor.
[[nodiscard]] bool amd_dml_dcn20_last_pixel_of_line(ArrayView<const AmdDmlDcn20LineChannel> channels, uint64_t total_read_bandwidth,
                                                    uint64_t return_bw_mbps, AmdDmlPs* out);

// 4.2 (DCN 2.1 to 3.6) and 4.3 (DML2.1).
struct AmdDmlExtraInputs {
  uint32_t round_trip_ping_cycles = 0;
  uint32_t arb_to_ret_cycles = 102;   // 7 + 95 (DML1, DML2, DCN 4); the DCN 6 core leaves it 0 (Dml.md 11 quirk 10)
  uint32_t dcfclk_khz = 0, fclk_khz = 0;
  uint64_t return_bw_mbps = 0, reordering_bytes = 0;
  uint32_t pixel_chunk_kb = 0, meta_chunk_kb = 0;
  ArrayView<const AmdDmlSurfaceRequest> surfaces;
  bool gpuvm = false;
  uint32_t dpte_group_bytes = 0, hostvm_dynamic_levels = 0;
  uint32_t hostvm_inefficiency_milli = kAmdDmlUnity, prefetch_hostvm_inefficiency_milli = kAmdDmlUnity;
  // DML2.1
  uint32_t rob_kb = 0, max_outstanding_requests = 0, largest_request_bytes = 0;
  bool max_outstanding_when_urgent_expected = true;
  bool hostvm_mode1 = false;            // HostVM on in HostVM mode 1: two more trips to memory
  AmdDmlPs trip_to_memory = 0;
};
struct AmdDmlExtraLatency {
  AmdDmlPs extra = 0, extra_sr = 0, extra_prefetch = 0;   // DML1/DML2: all three equal ExtraLatency
};
// 4.2. False for a zero clock or bandwidth.
[[nodiscard]] bool amd_dml_extra_latency(const AmdDmlExtraInputs& in, AmdDmlExtraLatency* out);
// 4.3 for the QoS type. False for a zero clock or bandwidth (FCLK only with the legacy type).
[[nodiscard]] bool amd_dml21_extra_latency(const AmdDmlExtraInputs& in, AmdDmlQos qos, AmdDmlExtraLatency* out);

// ---------------------------------------------------------------------------------------------------------------- 5. watermarks

struct AmdDmlWatermarkInputs {
  AmdDmlModel model = AmdDmlModel::Dml2;
  AmdDmlQos qos = AmdDmlQos::Legacy;
  AmdDmlLatencies latency;
  AmdDmlExtraLatency extra;
  AmdDmlPs dcn20_last_pixel = 0, dcn20_urgent_extra = 0;   // DCN 2.0 (4.1)
  AmdDmlPs dram_clock_change = 0;      // the latency (DML1/DML2; DCN 3.0: the "final" one) or blackout (DML2.1)
  AmdDmlPs fclk_change = 0;            // DCN 3.2+
  AmdDmlPs sr_exit = 0, sr_enter_plus_exit = 0;
  AmdDmlPs z8_exit = 0, z8_enter_plus_exit = 0;   // DCN 3.1+
  AmdDmlPs usr_retraining = 0, smn = 0;           // DCN 3.2+
  AmdDmlPs sr_exit_low_power = 0, sr_enter_plus_exit_low_power = 0;   // DCN 6.0
  AmdDmlPs g6_temp_read = 0;                      // DCN 4.x (2.2 when the bounding box gives none)
  AmdDmlPs g7_ppt = 0, g7_temp_read = 0;          // DCN 6.0
  AmdDmlPs dcn30_stutter_swath_transfer = 0;      // DCN 3.0: the stutter-critical plane's swath transfer time
  uint32_t dcfclk_deep_sleep_khz = 0;
};
// The watermarks of section 5 (a watermark the model lacks is 0).
struct AmdDmlWatermarks {
  AmdDmlPs urgent = 0, usr = 0, dram_change = 0, fclk_change = 0;
  AmdDmlPs sr_exit = 0, sr_enter_exit = 0, z8_exit = 0, z8_enter_exit = 0;
  AmdDmlPs temp_read_ppt = 0, sr_exit_low_power = 0, sr_enter_exit_low_power = 0;
};
// False for a zero deep-sleep DCFCLK.
[[nodiscard]] bool amd_dml_watermarks(const AmdDmlWatermarkInputs& in, AmdDmlWatermarks* out);

// ---------------------------------------------------------------------------------------------------------------- 6. register values

// 6.1: the HUBBUB set in nanoseconds (AmdDisplayHubbub::set_watermarks converts with ns x reference MHz / 1000 and its field clamp):
// urgent, PTE/meta urgent = trip to memory, SR enter = enter+exit, SR exit, DRAM (UCLK) change, FCLK change, USR, and the trip-to-memory
// cycles from the urgent latency. A watermark whose field `registers` lacks is left 0 (set_watermarks refuses any other value there);
// negative values become 0.
[[nodiscard]] AmdDisplayWatermarks amd_dml_watermark_set(const AmdDmlWatermarks& wm, const AmdDmlLatencies& latency,
                                                         const AmdDisplayRegisterMap& registers);
// µs x reference MHz, truncated (and 0 for a negative value, saturated at 32 bits): ps x kHz / 10^9.
[[nodiscard]] uint32_t amd_dml_refcycles(AmdDmlPs value, uint32_t refclk_khz);
// 6.2 DML2.1: the register values the core writes. refcyc_per_trip_to_mem comes from the urgent latency (Dml.md 11 quirk 1).
struct AmdDml21Registers {
  uint32_t fclk_pstate, sr_enter, sr_exit, sr_enter_z8, sr_exit_z8, temp_read_or_ppt, uclk_pstate, urgent, usr;
  uint32_t refcyc_per_trip_to_mem, refcyc_per_meta_trip_to_mem;
  uint32_t frac_urg_bw_flip, frac_urg_bw_nom, frac_urg_bw_mall;   // fraction x 1000 (MALL: DCN 4 only)
  uint32_t sr_enter_low_power, sr_exit_low_power, ppt;            // DCN 6.0
};
struct AmdDmlUrgentFractions {
  uint32_t flip_milli = 0, nominal_milli = 0, mall_milli = 0;   // the model's fractions of urgent bandwidth, x 1000
};
// False for a model that is not DML2.1 or a zero reference clock.
[[nodiscard]] bool amd_dml21_registers(AmdDmlModel model, const AmdDmlWatermarks& wm, const AmdDmlLatencies& latency,
                                       const AmdDmlUrgentFractions& fractions, uint32_t refclk_khz, AmdDml21Registers* out);
// 6.3: the p-state keep-out start in lines: ceil(DRAM clock-change watermark / line time), at most v_total - 1. False for a zero timing.
[[nodiscard]] bool amd_dml_pstate_keepout_lines(AmdDmlPs dram_watermark, uint32_t h_total, uint32_t v_total, uint32_t pixel_clock_khz,
                                                uint32_t* lines);
// The line time h_total / pixel clock in ps (0 for a zero clock).
[[nodiscard]] AmdDmlPs amd_dml_line_time(uint32_t h_total, uint32_t pixel_clock_khz);
// a x b / c (c > 0) without overflowing the intermediate product, saturated at the AmdDmlPs range.
[[nodiscard]] AmdDmlPs amd_dml_scale(AmdDmlPs a, uint64_t b, uint64_t c);
// ceil(time / line time) for a positive time, 0 otherwise, computed without the rounding of the line time.
[[nodiscard]] uint32_t amd_dml_lines_ceil(AmdDmlPs time, uint32_t h_total, uint32_t pixel_clock_khz);
[[nodiscard]] uint32_t amd_dml_lines_floor(AmdDmlPs time, uint32_t h_total, uint32_t pixel_clock_khz);

// ---------------------------------------------------------------------------------------------------------------- 8. latency hiding

struct AmdDmlHidingChannel {
  uint32_t swath_width = 0, swath_height = 0, bytes_per_pixel = 0;
  uint32_t det_bytes = 0;
  uint32_t h_ratio_milli = kAmdDmlUnity, v_ratio_milli = kAmdDmlUnity, v_taps = 1;
};
struct AmdDmlHidingPlane {
  AmdDmlHidingChannel luma, chroma;
  bool has_chroma = false;
  uint32_t h_total = 0, pixel_clock_khz = 0, dpps = 1;
  uint32_t dst_x_after_scaler = 0, dst_y_after_scaler = 0;
};
struct AmdDmlHidingInputs {
  ArrayView<const AmdDmlHidingPlane> planes;
  uint32_t max_lb_lines = 0, lb_bits = 0;
  uint32_t lb_bits_per_pixel = 57;   // DML2.1; DML1/DML2 pass the plane's value
  bool unbounded_requesting = false;
  uint32_t compbuf_kb = 0;
};
// 8.1 steps 1 to 7 for plane `index`: the smaller of the luma and chroma hiding times. False for an index out of range or a zero
// width, ratio, clock or bytes per pixel.
[[nodiscard]] bool amd_dml_active_hiding(const AmdDmlHidingInputs& in, uint32_t index, AmdDmlPs* hiding);

// 8.1 margins. The writeback margins (hiding - writeback DRAM / FCLK watermark, 7.2) apply when `writeback` is set.
struct AmdDmlMarginInputs {
  AmdDmlModel model = AmdDmlModel::Dml2;
  AmdDmlPs hiding = 0;
  AmdDmlPs dram_clock_change_latency = 0;
  bool phantom = false;
  bool writeback = false;
  AmdDmlPs writeback_dram_margin = 0, writeback_fclk_margin = 0;
};
struct AmdDmlMargins {
  AmdDmlPs dram = 0, fclk = 0, usr = 0, temp_read = 0;
  AmdDmlPs max_active_dram_latency = 0;   // DRAM margin + the DRAM clock-change latency (0 for a phantom pipe)
};
// DML2 also subtracts the urgent watermark and crosses the writeback margins (Dml.md 11 quirk 4); DML2.1 adds the temperature read.
[[nodiscard]] AmdDmlMargins amd_dml_active_margins(const AmdDmlMarginInputs& in, const AmdDmlWatermarks& wm);

// 8.2 DML2.
enum class AmdDmlMallUse : uint8_t { None, FullFrame, SubViewport };
enum class AmdDmlPstate : uint8_t { VActive, VBlank, VBlankDrr, Unsupported };
struct AmdDml2PstatePlane {
  AmdDmlPs dram_margin = 0, fclk_margin = 0;
  bool synchronized = false;   // its timing is synchronised with the other planes'
  bool drr = false;
  AmdDmlMallUse mall = AmdDmlMallUse::None;
};
struct AmdDml2Pstate {
  AmdDmlPstate fclk = AmdDmlPstate::VActive, dram = AmdDmlPstate::VActive;
  AmdDmlMallUse method = AmdDmlMallUse::None;   // the "with MALL full frame / sub-viewport" suffix (method 1 / 2)
};
[[nodiscard]] AmdDml2Pstate amd_dml2_pstate(ArrayView<const AmdDml2PstatePlane> planes, uint32_t prefetch_mode, bool synchronized_drr);

// 8.3 DML2.1, per plane.
enum class AmdDmlUclkStrategy : uint8_t { Auto, VActive, VBlank, Drr, MallSubViewport, MallFullFrame };
enum class AmdDml21Pstate : uint8_t { VActive, VBlank, VBlankAndVActive, Drr, MallSubViewport, MallFullFrame, Unsupported };
struct AmdDml21PstatePlane {
  AmdDmlPs dram_margin = 0, fclk_margin = 0, reserved_vblank = 0;
  AmdDmlUclkStrategy strategy = AmdDmlUclkStrategy::Auto;
};
[[nodiscard]] AmdDml21Pstate amd_dml21_fclk_pstate(const AmdDml21PstatePlane& plane, AmdDmlPs fclk_blackout);
[[nodiscard]] AmdDml21Pstate amd_dml21_uclk_pstate(const AmdDml21PstatePlane& plane, AmdDmlPs dram_blackout, bool all_streams_blanked);
struct AmdDml21Z8Plane {
  AmdDmlPs reserved_vblank = 0, hiding = 0;
  bool phantom = false;
};
// Z8 stutter is unsupported if a non-phantom plane has neither reserved vblank > Z8 enter+exit nor hiding - Z8 enter+exit watermark > 0.
[[nodiscard]] bool amd_dml21_z8_supported(ArrayView<const AmdDml21Z8Plane> planes, AmdDmlPs z8_enter_plus_exit, AmdDmlPs z8_enter_exit_watermark);

// 8.4: SubViewportLinesNeededInMALL.
struct AmdDmlSubVpChannel {
  uint32_t swath_height = 0, det_lines = 0, lb_hiding_lines = 0, meta_row_height = 0;
  uint32_t v_ratio_milli = kAmdDmlUnity;
};
struct AmdDmlSubVpInputs {
  AmdDmlPs dram_clock_change_latency = 0, urgent_latency = 0;
  uint32_t h_total = 0, pixel_clock_khz = 0;
  AmdDmlSubVpChannel luma, chroma;
  bool has_chroma = false, yuv420 = false;
  bool dml21 = false;   // DML2.1 counts a 4:2:0 chroma twice
};
// False for a zero timing or swath height.
[[nodiscard]] bool amd_dml_subvp_lines_in_mall(const AmdDmlSubVpInputs& in, uint32_t* lines);

// ---------------------------------------------------------------------------------------------------------------- 10. DCN 6.0

// vblank_nom (lines) = min(v_total - v_active, 668 us / line time), raised to the back porch + 2 for adaptive sync or Panel Replay.
// False for a zero timing or v_active above v_total.
inline constexpr uint32_t kAmdDmlDcn6VblankNomUs = 668;
[[nodiscard]] bool amd_dml_dcn6_vblank_nom(uint32_t h_total, uint32_t v_total, uint32_t v_active, uint32_t back_porch_lines,
                                           uint32_t pixel_clock_khz, bool adaptive_sync_or_replay, uint32_t* lines);

}  // namespace hardware::amd_display
