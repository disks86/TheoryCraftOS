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

// The bandwidth model of DisplayCore.Dml.md sections 2 to 8 and 10 (AmdDisplayDml): every formula against values worked out by hand from
// the document, the failure paths (zero clocks and bandwidths, out-of-range levels), and the hand-over to HUBBUB through a register model.
#include <stdint.h>
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDml.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHubbub.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using M = AmdDmlModel;
using V = AmdDisplayVersion;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;

constexpr AmdDmlPs us(int64_t v) { return v * kAmdDmlPsPerUs; }
constexpr AmdDmlPs ns(int64_t v) { return v * kAmdDmlPsPerNs; }

void test_model() {
  AmdDmlModel m = M::Dcn20;
  CHECK(amd_dml_model(V::Dcn201, false, &m) && m == M::Dcn20);
  CHECK(amd_dml_model(V::Dcn21, false, &m) && m == M::Dcn21);
  CHECK(amd_dml_model(V::Dcn303, false, &m) && m == M::Dcn30);
  CHECK(amd_dml_model(V::Dcn316, false, &m) && m == M::Dcn31);
  CHECK(amd_dml_model(V::Dcn32, false, &m) && m == M::Dcn32Dml1);
  CHECK(amd_dml_model(V::Dcn321, true, &m) && m == M::Dml2);
  CHECK(amd_dml_model(V::Dcn36, false, &m) && m == M::Dml2);
  CHECK(amd_dml_model(V::Dcn421, false, &m) && m == M::Dml21Dcn4);
  CHECK(amd_dml_model(V::Dcn60, false, &m) && m == M::Dml21Dcn6);
  CHECK(!amd_dml_model(V::Dcn10, false, &m));   // dcn_calcs
  CHECK(!amd_dml_model(V::Dce120, false, &m));
}

void test_dram_bandwidth() {
  AmdDmlDram dram{16, 2, 16, {}};
  uint64_t mbps = 0;
  uint32_t khz = 0;
  CHECK(amd_dml_dram_bandwidth(dram, 1'000'000, &mbps) && mbps == 512'000);
  CHECK(amd_dml_dram_uclk_khz(dram, 512'000, &khz) && khz == 1'000'000);
  CHECK(amd_dml_dram_uclk_khz(dram, 512'001, &khz) && khz == 1'000'002);   // rounded up
  const AmdDmlAltBandwidth table[] = {{500'000, 100}, {1'000'000, 200}};
  dram.alt = ArrayView<const AmdDmlAltBandwidth>(table, 2);
  CHECK(amd_dml_dram_bandwidth(dram, 600'000, &mbps) && mbps == 200);
  CHECK(amd_dml_dram_bandwidth(dram, 500'000, &mbps) && mbps == 100);
  CHECK(!amd_dml_dram_bandwidth(dram, 1'200'000, &mbps));   // above every entry
  const AmdDmlDram none{0, 2, 16, {}};
  CHECK(!amd_dml_dram_bandwidth(none, 1'000'000, &mbps));
  CHECK(!amd_dml_dram_uclk_khz(none, 1, &khz));
}

void test_dcn401_box() {
  CHECK(kAmdDmlDcn401Bb.qos.urgent_ramp_uclk[7] == 716);
  CHECK(kAmdDmlDcn401Bb.qos.trip_to_memory_uclk[0] == 827);
  CHECK(kAmdDmlDcn401Bb.qos.average_latency_nonurgent_uclk[3] == 149);
  CHECK(kAmdDmlDcn401Bb.system_active_urgent.dram == 22 && kAmdDmlDcn401Bb.mall_prefetch_average.dram == 30);
  CHECK(kAmdDmlDcn401BbVariantA.qos.average_transport_fclk == 257 && kAmdDmlDcn401BbVariantA.writeback_latency_us == 12);
  CHECK(kAmdDmlDcn401BbVariantA.mall_prefetch_average.dram == 33 && kAmdDmlDcn401BbVariantA.qos.df_response_fclk == 300);
  CHECK(amd_dml_dcn4_g6_temp_read_blackout(1'000'000) == us(5));   // 962 MHz entry
  CHECK(amd_dml_dcn4_g6_temp_read_blackout(435'000) == us(10));    // at the entry
  CHECK(amd_dml_dcn4_g6_temp_read_blackout(434'999) == us(23));
  CHECK(amd_dml_dcn4_g6_temp_read_blackout(731'000) == us(8));
  CHECK(amd_dml_dcn4_g6_temp_read_blackout(50'000) == us(23));     // below the table
}

void test_latencies() {
  AmdDmlLatencies l;
  AmdDmlLegacyLatencyInputs legacy;
  legacy.pixel_only = us(5);
  legacy.pixel_mixed_with_vm = us(6);
  legacy.vm_only = us(4);
  CHECK(amd_dml_legacy_latencies(legacy, &l) && l.urgent == us(6) && l.trip_to_memory == us(6) && l.meta_trip_to_memory == us(6));
  legacy.dcn20 = true;
  CHECK(amd_dml_legacy_latencies(legacy, &l) && l.urgent == us(5));
  legacy.dcn20 = false;
  legacy.adjustment = true;
  legacy.adjustment_fclk_component = us(1);
  legacy.adjustment_fclk_reference_khz = 1'000'000;
  legacy.fclk_khz = 500'000;
  CHECK(amd_dml_legacy_latencies(legacy, &l) && l.urgent == us(7));   // 1 x (1000 / 500 - 1)
  legacy.fclk_khz = 2'000'000;
  CHECK(amd_dml_legacy_latencies(legacy, &l) && l.urgent == us(6) - ns(500));   // 1 x (0.5 - 1)
  legacy.fclk_khz = 0;
  CHECK(!amd_dml_legacy_latencies(legacy, &l));

  AmdDmlDcn4xLatencyInputs d;
  d.fclk_khz = 1'000'000;
  d.uclk_khz = 500'000;
  CHECK(amd_dml_dcn4x_latencies(d, &l));
  CHECK(l.urgent == 2'186'000);               // (300 + 50) / 1000 + 350 / 1000 x 1.2 + 472 / 500 x 1.5 us
  CHECK(l.trip_to_memory == 2'620'200);       // 50 / 1000 + 0.42 + 827 / 500 x 1.3
  CHECK(l.meta_trip_to_memory == 2'193'400);  // 36 / 1000 x 1.2 + 827 / 500 x 1.3
  CHECK(l.max_urgent == 657'200);             // 72 / 500 x 1.3 + 0.05 + 0.42
  CHECK(l.df_response == 300'000);
  d.uclk_level = 7;
  d.min_clock_index = 7;
  CHECK(amd_dml_dcn4x_latencies(d, &l) && l.urgent == 350'000 + 420'000 + 2'148'000 && l.max_urgent == 821'600 + 470'000);
  d.uclk_level = 8;
  CHECK(!amd_dml_dcn4x_latencies(d, &l));
  d.uclk_level = 0;
  d.fclk_khz = 0;
  CHECK(!amd_dml_dcn4x_latencies(d, &l));
  d.fclk_khz = 1'000'000;
  d.qos = nullptr;
  CHECK(!amd_dml_dcn4x_latencies(d, &l));

  // DCN 6.0: the SOP's values, the trip at least the urgent ramp (the example table of Dml.md 10, SOP 0)
  AmdDmlUtmSop sop;
  sop.urgent_ramp = 9'865'636;
  sop.trip = 9'000'000;
  sop.meta_trip = 11'227'505;
  sop.max_urgent = 2'531'615;
  sop.df_response = 1'000'000;
  l = amd_dml_utm_latencies(sop);
  CHECK(l.urgent == 9'865'636 && l.trip_to_memory == 9'865'636 && l.meta_trip_to_memory == 11'227'505 && l.max_urgent == 2'531'615 &&
        l.df_response == 1'000'000);
  CHECK(amd_dml_utm_bandwidth(1'000'000, 1'000'000, 75, 64) == 48'000);   // 1000 MHz x 0.75 x 64 bytes
  CHECK(amd_dml_utm_bandwidth(40'000, 1'000'000, 75, 64) == 40'000);
}

void test_extra_latency() {
  CHECK(amd_dml_hostvm_dynamic_levels(true, true, 4, 4096) == 3);
  CHECK(amd_dml_hostvm_dynamic_levels(true, true, 4, 512) == 4);
  CHECK(amd_dml_hostvm_dynamic_levels(true, true, 4, 2u << 20) == 2);
  CHECK(amd_dml_hostvm_dynamic_levels(true, true, 1, 2u << 20) == 0);
  CHECK(amd_dml_hostvm_dynamic_levels(true, false, 4, 512) == 0);

  const AmdDmlSurfaceRequest surface[] = {{2, true, 0}};
  AmdDmlExtraInputs in;
  in.round_trip_ping_cycles = 100;
  in.dcfclk_khz = 500'000;
  in.return_bw_mbps = 76'800;
  in.reordering_bytes = 1024;
  in.pixel_chunk_kb = 8;
  in.meta_chunk_kb = 2;
  in.surfaces = ArrayView<const AmdDmlSurfaceRequest>(surface, 1);
  in.gpuvm = true;
  in.dpte_group_bytes = 2048;
  in.hostvm_dynamic_levels = 1;
  in.hostvm_inefficiency_milli = 1500;
  AmdDmlExtraLatency e;
  // 202 cycles / 500 MHz + (1024 + 20 KiB + 2 x 2048 x 9 x 1.5) / 76800
  CHECK(amd_dml_extra_latency(in, &e) && e.extra == 1'404'000 && e.extra_sr == e.extra && e.extra_prefetch == e.extra);
  in.dcfclk_khz = 0;
  CHECK(!amd_dml_extra_latency(in, &e));
  in.dcfclk_khz = 500'000;
  in.return_bw_mbps = 0;
  CHECK(!amd_dml_extra_latency(in, &e));

  // DCN 2.0: (132 / 600 MHz) + 4096 x 8 / 32768 + (8 + 2) KiB / 32768 + 2048 / 32768
  const AmdDmlSurfaceRequest one[] = {{1, true, 0}};
  AmdDmlDcn20ExtraInputs d20;
  d20.round_trip_ping_cycles = 100;
  d20.dcfclk_khz = 600'000;
  d20.out_of_order_return_per_channel_bytes = 4096;
  d20.channels = 8;
  d20.return_bw_mbps = 32'768;
  d20.pixel_chunk_kb = 8;
  d20.meta_chunk_kb = 2;
  d20.surfaces = ArrayView<const AmdDmlSurfaceRequest>(one, 1);
  d20.gpuvm = true;
  d20.pte_group_bytes = 2048;
  AmdDmlPs urgent_extra = 0;
  CHECK(amd_dml_dcn20_urgent_extra_latency(d20, &urgent_extra) && urgent_extra == 1'595'000);
  d20.return_bw_mbps = 0;
  CHECK(!amd_dml_dcn20_urgent_extra_latency(d20, &urgent_extra));
}

void test_dml21_extra_latency() {
  const AmdDmlSurfaceRequest surfaces[] = {{1, true, 4096}, {2, false, 0}};
  AmdDmlExtraInputs in;
  in.arb_to_ret_cycles = 102;
  in.dcfclk_khz = 1'000'000;
  in.fclk_khz = 2'000'000;
  in.round_trip_ping_cycles = 200;
  in.return_bw_mbps = 65'536;
  in.reordering_bytes = 65'536;
  in.pixel_chunk_kb = 8;
  in.meta_chunk_kb = 2;
  in.surfaces = ArrayView<const AmdDmlSurfaceRequest>(surfaces, 2);
  in.rob_kb = 192;
  in.max_outstanding_requests = 512;
  in.largest_request_bytes = 256;
  // Tarb bytes: 8 KiB + 2 KiB + 4096 + 2 x 8 KiB = 30720 -> 0.46875 us
  AmdDmlExtraLatency e;
  CHECK(amd_dml21_extra_latency(in, AmdDmlQos::Dcn4x, &e));
  // sr = 102 / 1000 MHz = 0.102 us; extra = sr + (196608 - 131072) / 65536 = sr + 1 us; then both + Tarb
  CHECK(e.extra_sr == 102'000 + 468'750);
  CHECK(e.extra == 102'000 + 1'000'000 + 468'750);
  CHECK(e.extra_prefetch == e.extra);
  in.max_outstanding_when_urgent_expected = false;
  CHECK(amd_dml21_extra_latency(in, AmdDmlQos::Dcn4x, &e) && e.extra == 570'750);
  in.max_outstanding_when_urgent_expected = true;
  // DCN 6: the arbiter-to-return term is 0 (quirk 10)
  in.arb_to_ret_cycles = 0;
  CHECK(amd_dml21_extra_latency(in, AmdDmlQos::Utm, &e) && e.extra_sr == 468'750);
  in.arb_to_ret_cycles = 102;
  // HostVM mode 1 adds two trips to the extra latency but not to the stutter one
  in.hostvm_mode1 = true;
  in.trip_to_memory = us(2);
  CHECK(amd_dml21_extra_latency(in, AmdDmlQos::Dcn4x, &e) && e.extra == 1'570'750 + us(4) && e.extra_sr == 570'750);
  in.hostvm_mode1 = false;
  // GPUVM bytes with a separate prefetch inefficiency
  in.gpuvm = true;
  in.dpte_group_bytes = 1024;
  in.hostvm_inefficiency_milli = 1000;
  in.prefetch_hostvm_inefficiency_milli = 2000;
  // VM bytes: 1 x 1024 + 2 x 1024 = 3072 (x2 = 6144 for the prefetch variant)
  CHECK(amd_dml21_extra_latency(in, AmdDmlQos::Dcn4x, &e));
  CHECK(e.extra == 1'102'000 + 515'625);          // (30720 + 3072) / 65536
  CHECK(e.extra_prefetch == 1'102'000 + 562'500); // (30720 + 6144) / 65536
  in.gpuvm = false;
  // Legacy QoS: 102 / 1000 MHz + 200 / 2000 MHz + 65536 / 65536
  CHECK(amd_dml21_extra_latency(in, AmdDmlQos::Legacy, &e) && e.extra_sr == 102'000 + 100'000 + 1'000'000 + 468'750 &&
        e.extra == e.extra_sr);
  in.fclk_khz = 0;
  CHECK(!amd_dml21_extra_latency(in, AmdDmlQos::Legacy, &e));
  CHECK(amd_dml21_extra_latency(in, AmdDmlQos::Dcn4x, &e));   // FCLK is not used there
}

void test_last_pixel() {
  AmdDmlDcn20LineChannel c[2];
  c[0].swath_width = 1920;
  c[0].swath_height = 8;
  c[0].bytes_per_pixel = 4;
  c[0].read_bandwidth = 100;
  c[0].pixel_clock_khz = 148'500;
  AmdDmlPs out = -1;
  // fabric 61440 x 2 / 12288 = 10 us; pipe 1920 / 148.5 MHz = 12.93 us: nothing extra
  CHECK(amd_dml_dcn20_last_pixel_of_line(ArrayView<const AmdDmlDcn20LineChannel>(c, 1), 200, 12'288, &out) && out == 0);
  CHECK(amd_dml_dcn20_last_pixel_of_line(ArrayView<const AmdDmlDcn20LineChannel>(c, 1), 200, 6'144, &out) && out == 20'000'000 - 12'929'292);
  c[1].swath_width = 960;
  c[1].swath_height = 4;
  c[1].bytes_per_pixel = 2;
  c[1].read_bandwidth = 50;
  c[1].pixel_clock_khz = 148'500;
  c[1].v_ratio_milli = 2000;
  c[1].scaler_throughput_milli = 2000;
  c[1].dppclk_khz = 300'000;
  // chroma: fabric 7680 x 4 / 6144 = 5 us, pipe 960 / 2 / 300 MHz = 1.6 us: 3.4 us, below the luma 7.07 us
  CHECK(amd_dml_dcn20_last_pixel_of_line(ArrayView<const AmdDmlDcn20LineChannel>(c, 2), 200, 6'144, &out) && out == 7'070'708);
  c[1].dppclk_khz = 0;
  CHECK(!amd_dml_dcn20_last_pixel_of_line(ArrayView<const AmdDmlDcn20LineChannel>(c, 2), 200, 6'144, &out));
  CHECK(!amd_dml_dcn20_last_pixel_of_line(ArrayView<const AmdDmlDcn20LineChannel>(c, 1), 200, 0, &out));
}

AmdDmlWatermarkInputs common_inputs(M model) {
  AmdDmlWatermarkInputs in;
  in.model = model;
  in.latency.urgent = us(2);
  in.latency.max_urgent = ns(600);
  in.latency.df_response = ns(300);
  in.extra.extra = us(1);
  in.extra.extra_sr = ns(200);
  in.dram_clock_change = us(10);
  in.fclk_change = us(5);
  in.sr_exit = us(3);
  in.sr_enter_plus_exit = us(4);
  in.z8_exit = us(6);
  in.z8_enter_plus_exit = us(7);
  in.usr_retraining = us(1);
  in.smn = ns(500);
  in.dcfclk_deep_sleep_khz = 400'000;   // ten cycles: 25 ns
  return in;
}

void test_watermarks() {
  AmdDmlWatermarks w;
  AmdDmlWatermarkInputs in = common_inputs(M::Dml2);
  CHECK(amd_dml_watermarks(in, &w));
  CHECK(w.urgent == us(3) && w.usr == ns(4500) && w.dram_change == us(13) && w.fclk_change == us(8));
  CHECK(w.sr_exit == ns(4025) && w.sr_enter_exit == ns(5025) && w.z8_exit == ns(7025) && w.z8_enter_exit == ns(8025));
  CHECK(w.temp_read_ppt == 0 && w.sr_exit_low_power == 0);

  in.model = M::Dcn21;   // no Z8, USR or FCLK
  CHECK(amd_dml_watermarks(in, &w) && w.z8_exit == 0 && w.usr == 0 && w.fclk_change == 0 && w.sr_enter_exit == ns(5025));
  in.model = M::Dcn31;
  CHECK(amd_dml_watermarks(in, &w) && w.z8_exit == ns(7025) && w.usr == 0);
  in.model = M::Dcn30;
  in.dcn30_stutter_swath_transfer = us(9);
  CHECK(amd_dml_watermarks(in, &w) && w.sr_enter_exit == us(9) && w.z8_exit == 0);
  in.dcn30_stutter_swath_transfer = us(1);
  CHECK(amd_dml_watermarks(in, &w) && w.sr_enter_exit == ns(5025));

  in.model = M::Dcn20;
  in.dcn20_last_pixel = ns(500);
  in.dcn20_urgent_extra = us(1);
  CHECK(amd_dml_watermarks(in, &w));
  CHECK(w.urgent == ns(3500) && w.dram_change == ns(13500) && w.sr_exit == ns(4525) && w.sr_enter_exit == ns(5500) && w.fclk_change == 0);

  in = common_inputs(M::Dml21Dcn4);
  in.qos = AmdDmlQos::Dcn4x;
  in.g6_temp_read = us(5);
  CHECK(amd_dml_watermarks(in, &w));
  CHECK(w.urgent == us(3) && w.dram_change == us(13) && w.temp_read_ppt == us(8));
  CHECK(w.sr_exit == ns(3000 + 200 + 25 + 900) && w.z8_enter_exit == ns(7000 + 200 + 25 + 900));
  in.qos = AmdDmlQos::Legacy;
  CHECK(amd_dml_watermarks(in, &w) && w.sr_exit == ns(3225) && w.sr_exit_low_power == 0);

  in = common_inputs(M::Dml21Dcn6);
  in.qos = AmdDmlQos::Utm;
  in.g7_ppt = us(4);
  in.g7_temp_read = us(6);
  in.g6_temp_read = us(50);   // not used on DCN 6
  in.sr_exit_low_power = us(10);
  in.sr_enter_plus_exit_low_power = us(12);
  CHECK(amd_dml_watermarks(in, &w));
  CHECK(w.temp_read_ppt == us(9) && w.sr_exit_low_power == ns(11'125) && w.sr_enter_exit_low_power == ns(13'125) && w.sr_exit == ns(4125));

  in.dcfclk_deep_sleep_khz = 0;
  CHECK(!amd_dml_watermarks(in, &w));
}

struct Rig {
  RegisterModel mmio{"dcn", 0x1000000};
  FakeDriverTime time;
  AmdDisplayRegisterMap map;
  AmdDisplayHubbub hubbub;
  explicit Rig(AmdDisplayIdentity id)
      : map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), hubbub(map, time, id.version) {}
  uint32_t get(Fd f, uint32_t instance = 0) const {
    uint64_t offset = 0;
    if (!map.offset(kAmdDisplayFieldRegister[uint32_t(f)], instance, &offset)) return ~0u;
    return map.field(f).take(uint32_t(mmio.peek(offset)));
  }
};

void test_register_values() {
  AmdDmlWatermarkInputs in = common_inputs(M::Dml2);
  AmdDmlWatermarks w;
  CHECK(amd_dml_watermarks(in, &w));
  AmdDmlLatencies l;
  l.urgent = us(2);
  l.trip_to_memory = ns(2500);
  l.meta_trip_to_memory = ns(2193);

  // DCN 3.2: every watermark has its field; set A in ns, then through HUBBUB at 100 MHz
  Rig dcn32(amd_display_identify_by_ip(3, 2, 0, 0, 0, 0));
  const AmdDisplayWatermarks set = amd_dml_watermark_set(w, l, dcn32.map);
  // DCN 3.2 has no PTE/meta urgency watermark (the companion lists none): left 0
  CHECK(set.urgent_ns == 3000 && set.pte_meta_urgent_ns == 0 && set.sr_enter_ns == 5025 && set.sr_exit_ns == 4025);
  CHECK(set.dram_clock_change_ns == 13000 && set.fclk_pstate_change_ns == 8000 && set.usr_retraining_ns == 4500);
  CHECK(set.refcyc_per_trip_to_memory_ns == 2000);
  CHECK(dcn32.hubbub.set_watermarks(ArrayView<const AmdDisplayWatermarks>(&set, 1), 100'000) == S::Ok);
  CHECK(dcn32.get(Fd::DchubbubWmDataUrgency_DchubbubArbDataUrgencyWatermarkL, 0) == 300);
  CHECK(dcn32.get(Fd::DchubbubWmUclkPstateChange_DchubbubArbUclkPstateChangeWatermarkL, 0) == 1300);

  // DCN 2.0: no FCLK, USR or trip fields, so those stay 0 and HUBBUB accepts the set
  Rig dcn20(amd_display_identify_by_ip(2, 0, 0, 0, 0, 0));
  const AmdDisplayWatermarks old = amd_dml_watermark_set(w, l, dcn20.map);
  CHECK(old.fclk_pstate_change_ns == 0 && old.usr_retraining_ns == 0 && old.urgent_ns == 3000 && old.dram_clock_change_ns == 13000);
  CHECK(old.pte_meta_urgent_ns == 2500 && old.refcyc_per_trip_to_memory_ns == 0);
  CHECK(dcn20.hubbub.set_watermarks(ArrayView<const AmdDisplayWatermarks>(&old, 1), 100'000) == S::Ok);
  CHECK(dcn20.get(Fd::DchubbubWmDramClkChange_DchubbubArbAllowDramClkChangeWatermarkL, 0) == 1300);

  // Negative values become 0
  AmdDmlWatermarks negative = w;
  negative.urgent = -5;
  CHECK(amd_dml_watermark_set(negative, l, dcn32.map).urgent_ns == 0);

  // DML2.1 register values at 100 MHz: urgent-latency trip (quirk 1)
  CHECK(amd_dml_refcycles(us(3), 100'000) == 300);
  CHECK(amd_dml_refcycles(-1, 100'000) == 0);
  CHECK(amd_dml_refcycles(0x7FFF'FFFF'FFFF'FFFF, 100'000) == 0xFFFF'FFFFu);
  in = common_inputs(M::Dml21Dcn6);
  in.g7_ppt = us(4);
  in.g7_temp_read = us(6);
  in.sr_exit_low_power = us(10);
  in.sr_enter_plus_exit_low_power = us(12);
  CHECK(amd_dml_watermarks(in, &w));
  AmdDml21Registers r;
  const AmdDmlUrgentFractions fractions{250, 500, 750};
  CHECK(amd_dml21_registers(M::Dml21Dcn6, w, l, fractions, 100'000, &r));
  CHECK(r.urgent == 300 && r.uclk_pstate == 1300 && r.fclk_pstate == 800 && r.refcyc_per_trip_to_mem == 200 && r.refcyc_per_meta_trip_to_mem == 219);
  CHECK(r.temp_read_or_ppt == 900 && r.ppt == 900 && r.sr_exit_low_power == 1112 && r.sr_enter_low_power == 1312);
  CHECK(r.frac_urg_bw_flip == 250 && r.frac_urg_bw_nom == 500 && r.frac_urg_bw_mall == 0);
  CHECK(amd_dml21_registers(M::Dml21Dcn4, w, l, fractions, 100'000, &r) && r.frac_urg_bw_mall == 750 && r.ppt == 0 && r.sr_exit_low_power == 0);
  CHECK(!amd_dml21_registers(M::Dml2, w, l, fractions, 100'000, &r));
  CHECK(!amd_dml21_registers(M::Dml21Dcn4, w, l, fractions, 0, &r));
}

void test_keepout_and_lines() {
  uint32_t lines = 0;
  // 1080p60: line time 2200 / 148.5 MHz = 14.81 us
  CHECK(amd_dml_line_time(2200, 148'500) == 14'814'814);
  CHECK(amd_dml_pstate_keepout_lines(us(13), 2200, 1125, 148'500, &lines) && lines == 1);
  CHECK(amd_dml_pstate_keepout_lines(us(100), 2200, 1125, 148'500, &lines) && lines == 7);
  CHECK(amd_dml_pstate_keepout_lines(us(100), 2200, 5, 148'500, &lines) && lines == 4);   // at most v_total - 1
  CHECK(!amd_dml_pstate_keepout_lines(us(100), 2200, 1125, 0, &lines));
  CHECK(amd_dml_lines_ceil(us(400), 2200, 148'500) == 27);    // exactly 27 lines
  CHECK(amd_dml_lines_ceil(us(400) + 1, 2200, 148'500) == 28);
  CHECK(amd_dml_lines_ceil(-5, 2200, 148'500) == 0);
  CHECK(amd_dml_lines_floor(us(100'000), 2200, 148'500) == 6750);
  CHECK(amd_dml_scale(-10, 3, 2) == -15 && amd_dml_scale(5, 3, 0) == 0);
}

AmdDmlHidingPlane hd_plane() {
  AmdDmlHidingPlane p;
  p.luma.swath_width = 1920;
  p.luma.swath_height = 16;
  p.luma.bytes_per_pixel = 4;
  p.luma.det_bytes = 196'608;
  p.h_total = 2200;
  p.pixel_clock_khz = 148'500;
  return p;
}

void test_hiding() {
  const AmdDmlPs line = 14'814'814;
  AmdDmlHidingPlane planes[2] = {hd_plane(), hd_plane()};
  AmdDmlHidingInputs in;
  in.planes = ArrayView<const AmdDmlHidingPlane>(planes, 1);
  in.max_lb_lines = 32;
  in.lb_bits = 937'536;
  AmdDmlPs hiding = 0;
  // LB: floor(937536 / 57 / 1920) = 8 lines; DET: 196608 / 4 / 1920 = 25 -> 16 lines (swath 16)
  CHECK(amd_dml_active_hiding(in, 0, &hiding) && hiding == 24 * line);
  // two surfaces: minus (1 - 1/2) x 16 lines
  in.planes = ArrayView<const AmdDmlHidingPlane>(planes, 2);
  CHECK(amd_dml_active_hiding(in, 1, &hiding) && hiding == 16 * line);
  // unbounded requesting: the whole 256 KiB compressed buffer for one plane -> 59 -> 48 DET lines
  in.planes = ArrayView<const AmdDmlHidingPlane>(planes, 1);
  in.unbounded_requesting = true;
  in.compbuf_kb = 256;
  CHECK(amd_dml_active_hiding(in, 0, &hiding) && hiding == 56 * line);
  // two planes share it by bandwidth: 128 KiB each -> 42 -> 32 lines, minus the 8-line surfaces term
  in.planes = ArrayView<const AmdDmlHidingPlane>(planes, 2);
  CHECK(amd_dml_active_hiding(in, 0, &hiding) && hiding == 32 * line);
  in.unbounded_requesting = false;
  // the after-scaler delay: half a line and one line
  planes[0].dst_x_after_scaler = 1100;
  planes[0].dst_y_after_scaler = 1;
  in.planes = ArrayView<const AmdDmlHidingPlane>(planes, 1);
  CHECK(amd_dml_active_hiding(in, 0, &hiding) && hiding == 24 * line - 7'407'407 - line);
  planes[0].dst_x_after_scaler = 0;
  planes[0].dst_y_after_scaler = 0;
  // vertical taps eat line-buffer lines; a downscale (v ratio 2) halves both times
  planes[0].luma.v_taps = 4;
  CHECK(amd_dml_active_hiding(in, 0, &hiding) && hiding == 21 * line);
  planes[0].luma.v_taps = 1;
  planes[0].luma.v_ratio_milli = 2000;
  CHECK(amd_dml_active_hiding(in, 0, &hiding) && hiding == 12 * line);
  planes[0].luma.v_ratio_milli = 1000;
  // chroma limits it: 8 bytes per pixel halves the DET lines (12 -> 8 with swath 8)
  planes[0].has_chroma = true;
  planes[0].chroma = planes[0].luma;
  planes[0].chroma.bytes_per_pixel = 8;
  planes[0].chroma.swath_height = 8;
  CHECK(amd_dml_active_hiding(in, 0, &hiding) && hiding == 16 * line);
  // failures
  CHECK(!amd_dml_active_hiding(in, 1, &hiding));
  planes[0].chroma.bytes_per_pixel = 0;
  CHECK(!amd_dml_active_hiding(in, 0, &hiding));
  planes[0].chroma.bytes_per_pixel = 8;
  planes[0].pixel_clock_khz = 0;
  CHECK(!amd_dml_active_hiding(in, 0, &hiding));
  planes[0].pixel_clock_khz = 148'500;
  in.lb_bits_per_pixel = 0;
  CHECK(!amd_dml_active_hiding(in, 0, &hiding));
}

void test_margins() {
  AmdDmlWatermarks w;
  w.urgent = us(3);
  w.dram_change = us(13);
  w.fclk_change = us(8);
  w.usr = ns(4500);
  w.temp_read_ppt = us(9);
  AmdDmlMarginInputs in;
  in.model = M::Dml21Dcn4;
  in.hiding = us(100);
  in.dram_clock_change_latency = us(10);
  AmdDmlMargins m = amd_dml_active_margins(in, w);
  CHECK(m.dram == us(87) && m.fclk == us(92) && m.usr == ns(95'500) && m.temp_read == us(91) && m.max_active_dram_latency == us(97));
  in.model = M::Dml2;   // quirk 4: the urgent watermark again
  m = amd_dml_active_margins(in, w);
  CHECK(m.dram == us(84) && m.fclk == us(89) && m.temp_read == 0);
  in.writeback = true;
  in.writeback_dram_margin = us(50);
  in.writeback_fclk_margin = us(60);
  m = amd_dml_active_margins(in, w);
  CHECK(m.dram == us(60) && m.fclk == us(50));   // crossed
  in.model = M::Dcn31;
  m = amd_dml_active_margins(in, w);
  CHECK(m.dram == us(50) && m.fclk == us(60));
  in.phantom = true;
  CHECK(amd_dml_active_margins(in, w).max_active_dram_latency == 0);
}

void test_classification() {
  AmdDml2PstatePlane p[2];
  p[0].dram_margin = p[1].dram_margin = us(10);
  p[0].fclk_margin = p[1].fclk_margin = us(10);
  AmdDml2Pstate r = amd_dml2_pstate(ArrayView<const AmdDml2PstatePlane>(p, 2), 0, false);
  CHECK(r.fclk == AmdDmlPstate::VActive && r.dram == AmdDmlPstate::VActive && r.method == AmdDmlMallUse::None);
  p[0].fclk_margin = -1;
  p[0].dram_margin = -1;
  r = amd_dml2_pstate(ArrayView<const AmdDml2PstatePlane>(p, 2), 0, false);
  CHECK(r.fclk == AmdDmlPstate::VBlank && r.dram == AmdDmlPstate::VBlank);
  r = amd_dml2_pstate(ArrayView<const AmdDml2PstatePlane>(p, 2), 2, false);
  CHECK(r.fclk == AmdDmlPstate::Unsupported && r.dram == AmdDmlPstate::Unsupported);
  p[1].fclk_margin = -1;
  p[1].dram_margin = -1;
  r = amd_dml2_pstate(ArrayView<const AmdDml2PstatePlane>(p, 2), 0, false);
  CHECK(r.fclk == AmdDmlPstate::Unsupported && r.dram == AmdDmlPstate::Unsupported);   // two unsynchronised
  p[0].synchronized = p[1].synchronized = true;
  r = amd_dml2_pstate(ArrayView<const AmdDml2PstatePlane>(p, 2), 0, false);
  CHECK(r.fclk == AmdDmlPstate::VBlank && r.dram == AmdDmlPstate::VBlank);
  // DRR
  p[1].dram_margin = us(10);
  p[1].fclk_margin = us(10);
  p[0].drr = true;
  CHECK(amd_dml2_pstate(ArrayView<const AmdDml2PstatePlane>(p, 2), 0, true).dram == AmdDmlPstate::VBlankDrr);
  CHECK(amd_dml2_pstate(ArrayView<const AmdDml2PstatePlane>(p, 2), 0, false).dram == AmdDmlPstate::Unsupported);
  p[0].drr = false;
  // MALL full frame on one plane: method 1, the other plane fails it
  p[0].mall = AmdDmlMallUse::FullFrame;
  r = amd_dml2_pstate(ArrayView<const AmdDml2PstatePlane>(p, 2), 0, false);
  CHECK(r.method == AmdDmlMallUse::FullFrame && r.dram == AmdDmlPstate::VBlank);
  p[1].mall = AmdDmlMallUse::FullFrame;
  CHECK(amd_dml2_pstate(ArrayView<const AmdDml2PstatePlane>(p, 2), 0, false).dram == AmdDmlPstate::VActive);
  p[1].mall = AmdDmlMallUse::SubViewport;
  r = amd_dml2_pstate(ArrayView<const AmdDml2PstatePlane>(p, 2), 0, false);
  CHECK(r.method == AmdDmlMallUse::SubViewport && r.dram == AmdDmlPstate::VBlank);

  // DML2.1
  AmdDml21PstatePlane q;
  q.dram_margin = us(5);
  q.reserved_vblank = us(500);
  CHECK(amd_dml21_uclk_pstate(q, us(400), false) == AmdDml21Pstate::VBlankAndVActive);
  q.reserved_vblank = us(100);
  CHECK(amd_dml21_uclk_pstate(q, us(400), false) == AmdDml21Pstate::VActive);
  CHECK(amd_dml21_uclk_pstate(q, us(400), true) == AmdDml21Pstate::VBlankAndVActive);
  q.dram_margin = -1;
  CHECK(amd_dml21_uclk_pstate(q, us(400), false) == AmdDml21Pstate::Unsupported);
  q.reserved_vblank = us(400);
  CHECK(amd_dml21_uclk_pstate(q, us(400), false) == AmdDml21Pstate::VBlank);
  q.strategy = AmdDmlUclkStrategy::VActive;
  CHECK(amd_dml21_uclk_pstate(q, us(400), false) == AmdDml21Pstate::Unsupported);
  q.strategy = AmdDmlUclkStrategy::VBlank;
  CHECK(amd_dml21_uclk_pstate(q, us(400), false) == AmdDml21Pstate::VBlank);
  q.strategy = AmdDmlUclkStrategy::Drr;
  CHECK(amd_dml21_uclk_pstate(q, us(400), false) == AmdDml21Pstate::Drr);
  q.strategy = AmdDmlUclkStrategy::MallSubViewport;
  CHECK(amd_dml21_uclk_pstate(q, us(400), false) == AmdDml21Pstate::MallSubViewport);
  q.strategy = AmdDmlUclkStrategy::MallFullFrame;
  CHECK(amd_dml21_uclk_pstate(q, us(400), false) == AmdDml21Pstate::MallFullFrame);
  q.fclk_margin = 1;
  CHECK(amd_dml21_fclk_pstate(q, us(500)) == AmdDml21Pstate::VActive);
  q.fclk_margin = 0;
  CHECK(amd_dml21_fclk_pstate(q, us(400)) == AmdDml21Pstate::VBlank);
  CHECK(amd_dml21_fclk_pstate(q, us(401)) == AmdDml21Pstate::Unsupported);

  AmdDml21Z8Plane z[2];
  z[0].reserved_vblank = us(1);
  z[0].hiding = us(5);
  z[1].reserved_vblank = us(10);
  CHECK(!amd_dml21_z8_supported(ArrayView<const AmdDml21Z8Plane>(z, 2), us(2), us(6)));
  CHECK(amd_dml21_z8_supported(ArrayView<const AmdDml21Z8Plane>(z, 2), us(2), us(4)));   // hiding covers it
  z[0].phantom = true;
  CHECK(amd_dml21_z8_supported(ArrayView<const AmdDml21Z8Plane>(z, 2), us(2), us(6)));
}

void test_subvp_lines() {
  AmdDmlSubVpInputs in;
  in.dram_clock_change_latency = us(10);
  in.urgent_latency = us(2);   // 12 us: one line
  in.h_total = 2200;
  in.pixel_clock_khz = 148'500;
  in.luma = {16, 40, 8, 0, 1000};
  uint32_t lines = 0;
  CHECK(amd_dml_subvp_lines_in_mall(in, &lines) && lines == 16 + 32 + 8);
  in.has_chroma = true;
  in.yuv420 = true;
  in.chroma = {8, 20, 4, 8, 2000};   // 2 source lines -> 8, ahead 16 + 4, meta 8 = 36
  CHECK(amd_dml_subvp_lines_in_mall(in, &lines) && lines == 56);
  in.dml21 = true;   // the 4:2:0 chroma twice
  CHECK(amd_dml_subvp_lines_in_mall(in, &lines) && lines == 72);
  in.chroma.swath_height = 0;
  CHECK(!amd_dml_subvp_lines_in_mall(in, &lines));
  in.chroma.swath_height = 8;
  in.pixel_clock_khz = 0;
  CHECK(!amd_dml_subvp_lines_in_mall(in, &lines));
}

void test_vblank_nom() {
  uint32_t lines = 0;
  CHECK(amd_dml_dcn6_vblank_nom(2200, 1125, 1080, 36, 148'500, false, &lines) && lines == 45);   // 668 us / 14.81 us
  CHECK(amd_dml_dcn6_vblank_nom(2200, 1110, 1080, 20, 148'500, false, &lines) && lines == 30);   // available vblank
  CHECK(amd_dml_dcn6_vblank_nom(2200, 1110, 1080, 36, 148'500, true, &lines) && lines == 38);    // back porch + 2
  CHECK(amd_dml_dcn6_vblank_nom(2200, 1125, 1080, 36, 148'500, true, &lines) && lines == 45);
  CHECK(!amd_dml_dcn6_vblank_nom(2200, 1000, 1080, 36, 148'500, false, &lines));
  CHECK(!amd_dml_dcn6_vblank_nom(2200, 1125, 1080, 36, 0, false, &lines));
}

}  // namespace

int main() {
  test_model();
  test_dram_bandwidth();
  test_dcn401_box();
  test_latencies();
  test_extra_latency();
  test_dml21_extra_latency();
  test_last_pixel();
  test_watermarks();
  test_register_values();
  test_keepout_and_lines();
  test_hiding();
  test_margins();
  test_classification();
  test_subvp_lines();
  test_vblank_nom();
  if (g_failed != 0) {
    printf("AmdDisplayDmlTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayDmlTest: passed\n");
  return 0;
}
