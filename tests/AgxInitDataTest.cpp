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

// The power configuration of Agx.md 15.2 and 8.5 read from a real devicetree blob, and the InitData tree of 8.4 (7.2 steps 8 to 10) built for
// every accepted chip and firmware combination. Offsets checked here are typed in from the tables of Agx.Firmware.md, and float values are
// computed with the host's own single-precision arithmetic, so the unit's generated tables and soft-float are compared with an independent
// reading. Allocation failure at every index, missing and malformed properties, truncated property values.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAgxPowerTree.hpp"
#include "FdtBuilder.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxInitData.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxInitValues.hpp"

using namespace hardware;
using namespace hardware::agx;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t bits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}
template <class T>
T at(ByteView view, uint64_t offset) {
  T v;
  memcpy(&v, view.data() + offset, sizeof(T));
  return v;
}

struct NullTlb final : IAgxTlb {
  void invalidate_all() override {}
  void invalidate_asid(uint64_t) override {}
  void invalidate_page(uint64_t) override {}
  void invalidate_range(uint64_t) override {}
  void sync() override {}
};

void test_power_config() {
  const ChipConfig& chip = chip_config(Soc::T8103);
  Tree tree(options_for(Soc::T8103));
  AgxPowerConfig p;
  const char* failure = nullptr;
  CHECK(agx_read_power_config(tree.reader, tree.gpu, chip, &p, &failure) == Status::Ok);
  CHECK(p.perf_state_count == 3 && p.perf_states[2].freq_hz == 996000000ull && p.perf_states[1].volt_mv[0] == 500);
  CHECK(p.perf_states[0].volt_mv[7] == p.perf_states[0].volt_mv[0]);   // padded with the first value
  CHECK(p.max_power_mw == 5000 && p.max_freq_mhz == 996 && p.perf_max_pstate == 2 && p.perf_base_pstate == 1);
  CHECK(p.power_zone_count == 2 && p.power_zones[1].target == 6000 && p.power_zones[1].filter_tc == 40);
  // Defaults of 15.2 and an override.
  CHECK(p.idle_off_delay_ms == 3 && p.fender_idle_off_delay_ms == 40 && p.fw_early_wake_timeout_ms == 5 && p.perf_reset_iters == 6);
  CHECK(p.perf_integral_gain == bits(7.8956833f) && p.pwr_proportional_gain == bits(5.2831855f) && p.se_ki_1 == bits(-100.0f));
  CHECK(p.se_engagement_criteria == -1 && p.pwr_filter_time_constant == 313 && p.pwr_sample_period_aic_clks == 24000 * 8);
  CHECK(p.idle_off_standby_timer == chip.idle_off_standby_timer_default);
  // 8.5.
  const AgxDerivedPower d = agx_derive_power(p);
  CHECK(d.period_s == bits(8.0f / 1000.0f));
  CHECK(d.clocks_per_period_coarse == 192000 && d.v_clocks_per_period == 192000);
  CHECK(d.base_ps_scaled == 100 && d.max_ps_scaled == 200 && d.boost_ps_count == 1);
  CHECK(d.ppm_filter_tc_periods == 12 && d.ppm_filter_tc_ms_rounded == 96 && d.ppm_filter_a == bits(1.0f / 12.0f));
  CHECK(d.avg_power_filter_tc_periods == 125 && d.avg_power_filter_tc_ms_rounded == 1000 && d.avg_power_filter_a == bits(1.0f / 125.0f));
  CHECK(d.perf_filter_a == bits(1.0f / 5.0f) && d.perf_filter_a2 == bits(1.0f / 50.0f) && d.pwr_filter_a == bits(1.0f / 313.0f));
  CHECK(d.filter_a == bits(1.0f / 9.0f) && d.filter_1_a == bits(1.0f / 3.0f));

  // T602x reads the CS and AFR rails.
  const ChipConfig& t6022 = chip_config(Soc::T6022);
  Tree big(options_for(Soc::T6022));
  CHECK(agx_read_power_config(big.reader, big.gpu, t6022, &p, &failure) == Status::Ok);
  CHECK(p.has_csafr && p.cs_state_count == 4 && p.afr_state_count == 3 && p.cs_states[3].volt_mv[1] == 701);
  CHECK(p.leak_coef_afr[1] == bits(4.5f) && p.csafr_min_sram_microvolt == 790000);
}

void test_power_config_failures() {
  const ChipConfig& chip = chip_config(Soc::T6022);
  const char* required[] = {"operating-points-v2", "apple,cs-opp", "apple,afr-opp", "apple,cs-leak-coef", "apple,afr-leak-coef",
                            "apple,csafr-min-sram-microvolt", "apple,core-leak-coef", "apple,sram-leak-coef", "apple,power-sample-period",
                            "apple,min-sram-microvolt", "apple,avg-power-filter-tc-ms", "apple,avg-power-ki-only", "apple,avg-power-kp",
                            "apple,avg-power-min-duty-cycle", "apple,avg-power-target-filter-tc", "apple,fast-die0-integral-gain",
                            "apple,fast-die0-proportional-gain", "apple,perf-filter-drop-threshold", "apple,perf-filter-time-constant",
                            "apple,perf-filter-time-constant2", "apple,perf-integral-gain2", "apple,perf-integral-min-clamp",
                            "apple,perf-proportional-gain2", "apple,perf-tgt-utilization", "apple,ppm-filter-time-constant-ms", "apple,ppm-ki",
                            "apple,ppm-kp", "apple,pwr-min-duty-cycle"};
  for (const char* name : required) {
    TreeOptions o = options_for(Soc::T6022);
    o.omit = name;
    Tree tree(o);
    AgxPowerConfig p;
    const char* failure = nullptr;
    const Status status = agx_read_power_config(tree.reader, tree.gpu, chip, &p, &failure);
    if (status != Status::Invalid) printf("missing %s accepted\n", name);
    CHECK(status == Status::Invalid && failure != nullptr);
    // Every property cut by one cell is refused too (a single-cell property becomes empty).
    o.omit.clear();
    o.truncate = name;
    Tree cut(o);
    const Status truncated = agx_read_power_config(cut.reader, cut.gpu, chip, &p, &failure);
    if (truncated != Status::Invalid) printf("truncated %s accepted\n", name);
    CHECK(truncated == Status::Invalid);
  }
  const ChipConfig& small = chip_config(Soc::T8103);
  struct Case {
    const char* what;
    TreeOptions o;
  };
  std::vector<Case> cases;
  TreeOptions base = options_for(Soc::T8103);
  {
    TreeOptions o = base;
    o.states = 0;
    cases.push_back({"empty table", o});
  }
  {
    TreeOptions o = base;
    o.states = kMaxPerfStates + 1;
    cases.push_back({"too many states", o});
  }
  {
    TreeOptions o = base;
    o.voltages = 2;
    cases.push_back({"a voltage per cluster", o});
  }
  {
    TreeOptions o = base;
    o.zones = {1, 2, 3, 4};
    cases.push_back({"zones not triples", o});
  }
  {
    TreeOptions o = base;
    o.zones = std::vector<uint32_t>(18, 7);
    cases.push_back({"six zones", o});
  }
  {
    TreeOptions o = base;
    o.zones = {1, 2, 0};
    cases.push_back({"zero zone time constant", o});
  }
  {
    TreeOptions o = base;
    o.states = 1;   // the default base state 1 is past the last state
    cases.push_back({"base past the last state", o});
  }
  for (const Case& c : cases) {
    Tree tree(c.o);
    AgxPowerConfig p;
    const char* failure = nullptr;
    const Status status = agx_read_power_config(tree.reader, tree.gpu, small, &p, &failure);
    if (status != Status::Invalid) printf("case accepted: %s\n", c.what);
    CHECK(status == Status::Invalid);
  }
}

struct Rig {
  DmaArena arena{256ull << 20};
  NullTlb tlb;
  driver::DmaBuffer pagetables;
  AgxFirmwareSpace space{arena, tlb, 42};
  Rig() {
    if (!pagetables.allocate(arena, 0x8000, 0x4000)) abort();
    if (space.initialize(pagetables.view(), pagetables.bus()) != Status::Ok) abort();
  }
};

AgxInitInputs inputs_for(Soc soc, FirmwareLayout layout, AgxPowerConfig* power) {
  const ChipConfig& chip = chip_config(soc);
  Tree tree(options_for(soc));
  const char* failure = nullptr;
  if (agx_read_power_config(tree.reader, tree.gpu, chip, power, &failure) != Status::Ok) abort();
  AgxInitInputs in;
  in.chip = &chip;
  in.layout = layout;
  in.power = *power;
  in.ttb_base = 0x10000000ull;
  in.identity.generation = static_cast<uint32_t>(chip.gpu_gen);
  in.identity.g14x = layout.gpu == GpuLayout::G14X;
  in.identity.clusters = chip.max_num_clusters;
  in.identity.cores_per_cluster = chip.max_num_cores;
  in.identity.frags_per_cluster = chip.max_num_cores;
  in.identity.firmware_revision = 5;
  return in;
}

struct Combo {
  Soc soc;
  FirmwareLayout layout;
};
constexpr Combo kCombos[] = {
    {Soc::T8103, {GpuLayout::G13, FirmwareVersion::V12_3}}, {Soc::T8103, {GpuLayout::G13, FirmwareVersion::V13_5}},
    {Soc::T8112, {GpuLayout::G14, FirmwareVersion::V12_4}}, {Soc::T8112, {GpuLayout::G14, FirmwareVersion::V13_5}},
    {Soc::T6000, {GpuLayout::G13, FirmwareVersion::V13_5}}, {Soc::T6022, {GpuLayout::G14X, FirmwareVersion::V13_5}},
};

void test_build() {
  for (const Combo& combo : kCombos) {
    Rig rig;
    AgxPowerConfig power;
    const AgxInitInputs in = inputs_for(combo.soc, combo.layout, &power);
    const ChipConfig& chip = *in.chip;
    const bool v13 = combo.layout.version == FirmwareVersion::V13_5;
    const bool g14x = combo.layout.gpu == GpuLayout::G14X;
    AgxInitData data(rig.space);
    CHECK(data.build(in) == Status::Ok);
    CHECK(data.build(in) == Status::Invalid);   // once

    // InitData (Agx.Firmware.md 10.30, 12.11).
    const ByteView root = rig.space.cpu_view(AgxKernelHeap::Private, data.initdata_gpu(), v13 ? 0xbc : 0xb4);
    CHECK(!root.empty());
    const uint32_t s = v13 ? 8 : 0;   // the 13.5 layouts start with the version words
    if (v13) {
      CHECK(at<uint16_t>(root, 0) == (g14x ? 0xb390 : 0x6ba0) && at<uint16_t>(root, 2) == (g14x ? 0x70f8 : 0x1f28));
      CHECK(at<uint16_t>(root, 4) == 0x601 && at<uint16_t>(root, 6) == 0xb0);
    }
    const uint64_t runtime = at<uint64_t>(root, 0x10 + s), globals = at<uint64_t>(root, 0x18 + s), status = at<uint64_t>(root, 0x20 + s);
    CHECK(runtime == data.object_gpu(static_cast<uint32_t>(init::Object::runtime_pointers)));
    CHECK(globals == data.object_gpu(static_cast<uint32_t>(init::Object::globals)));
    CHECK(status == data.object_gpu(static_cast<uint32_t>(init::Object::fw_status)));
    CHECK(at<uint16_t>(root, 0x28 + s) == 0x4000 && at<uint8_t>(root, 0x2a + s) == 14 && at<uint8_t>(root, 0x2b + s) == 3);
    const uint32_t shifts[3] = {36, 25, 14}, entries[3] = {8, 2048, 2048};
    for (uint32_t level = 0; level < 3; ++level) {
      const uint64_t li = 0x2c + s + level * 0x20;
      CHECK(at<uint8_t>(root, li + 3) == shifts[level] && at<uint16_t>(root, li + 4) == entries[level]);
      CHECK(at<uint8_t>(root, li + 0) == 8 && at<uint8_t>(root, li + 1) == 14 && at<uint8_t>(root, li + 2) == 14 && at<uint16_t>(root, li + 6) == 0x4000);
      CHECK(at<uint64_t>(root, li + 8) == 1 && at<uint64_t>(root, li + 0x10) == (((uint64_t{1} << chip.uat_oas) - 1) & ~uint64_t{0x3FFF}));
      CHECK(at<uint64_t>(root, li + 0x18) == (uint64_t{entries[level] - 1} << shifts[level]));
    }
    CHECK(at<uint32_t>(root, 0xa0 + s) == 1);   // host_mapped_fw_allocations
    const uint64_t unk_buf = at<uint64_t>(root, s);
    CHECK(unk_buf == data.object_gpu(static_cast<uint32_t>(init::Object::unk_buf)) && unk_buf >= fwspace::kSharedReadOnlyBase && unk_buf < fwspace::kGpuBase);

    // RuntimePointers (10.24, 12.8): ring descriptors, HwDataA/B, the buffer-manager control page, the scratch byte.
    const ByteView rp = rig.space.cpu_view(AgxKernelHeap::Private, runtime, g14x ? 0xb3b0 : 0x6bc0);
    CHECK(!rp.empty());
    for (uint32_t priority = 0; priority < 4; ++priority)
      for (uint32_t pipe = 0; pipe < 3; ++pipe) {
        const AgxChannelMemory& m = data.pipe(priority, pipe);
        CHECK(at<uint64_t>(rp, priority * 0x30 + pipe * 0x10) == m.state.gpu && at<uint64_t>(rp, priority * 0x30 + pipe * 0x10 + 8) == m.ring.gpu);
        CHECK(m.count == 0x100 && m.message_bytes == run_work_queue_message_bytes(combo.layout) && m.ring.gpu < fwspace::kGpuReadOnlyBase);
      }
    CHECK(at<uint64_t>(rp, 0xc0) == data.ring(AgxInitData::Ring::DeviceControl).state.gpu);
    CHECK(at<uint64_t>(rp, 0xd0) == data.ring(AgxInitData::Ring::Event).state.gpu);
    CHECK(at<uint64_t>(rp, 0xe0) == data.ring(AgxInitData::Ring::FirmwareLog).state.gpu);
    CHECK(data.ring(AgxInitData::Ring::FirmwareLog).count == 6 * 0x100);
    CHECK(at<uint64_t>(rp, 0x188) == data.object_gpu(static_cast<uint32_t>(init::Object::hwdata_a)));
    const uint64_t hwdata_b = data.object_gpu(static_cast<uint32_t>(init::Object::hwdata_b));
    CHECK(at<uint64_t>(rp, 0x1a0) == hwdata_b && at<uint64_t>(rp, 0x1a8) == hwdata_b);
    CHECK(at<uint64_t>(rp, 0x1b0) == data.firmware_log_payload().gpu);
    CHECK((at<uint64_t>(rp, 0x1c0) != 0) == !g14x && (at<uint64_t>(rp, 0x1c8) != 0) == !g14x);
    const uint64_t bufmgr = g14x ? 0x204 : 0x214;   // buffer_mgr_ctl_gpu_addr, then buffer_mgr_ctl_fw_addr
    CHECK(at<uint64_t>(rp, bufmgr) == 0x2000000000ull && at<uint64_t>(rp, bufmgr + 8) == 0xffffffaeffff0000ull);
    CHECK(at<uint32_t>(rp, (g14x ? 0x270 : 0x280) + (g14x ? 0xb0b8 : 0x68b8)) == 0xff);
    CHECK(rig.space.translate(0x2000000000ull).has_value() && rig.space.translate(0xffffffaeffff0000ull).has_value());

    // FwStatus: the FwCtl ring.
    const ByteView fs = rig.space.cpu_view(AgxKernelHeap::Shared, status, 0x80);
    CHECK(at<uint64_t>(fs, 0) == data.ring(AgxInitData::Ring::FwCtl).state.gpu && at<uint64_t>(fs, 8) == data.ring(AgxInitData::Ring::FwCtl).ring.gpu);

    // HwDataA (12.3): literals, quantities and the steps of 8.4 through the checked view.
    AgxFwView a = data.hwdata_a();
    namespace I = fw::initdata;
    const AgxDerivedPower d = agx_derive_power(power);
    CHECK(a.get(I::HwDataA::pwr_status) == 4 && a.get(I::HwDataA::unk_10) == bits(1.0f) && a.get(I::HwDataA::unk_64c) == 625);
    CHECK(a.get(I::HwDataA::clocks_per_period) == d.clocks_per_period_coarse && a.get(I::HwDataA::max_pstate_scaled) == d.max_ps_scaled && d.max_ps_scaled == 200);
    CHECK(a.get(I::HwDataA::pwr_filter_a) == bits(1.0f / 313.0f) && a.get(I::HwDataA::pwr_filter_a_neg) == bits(1.0f - 1.0f / 313.0f));
    CHECK(a.get(I::HwDataA::ppm_ki_dt) == bits(91.5f * (8.0f / 1000.0f)));
    CHECK(a.get(I::HwDataA::pwr_pstate_related_k) == bits(-200.0f / 5000.0f));
    CHECK(static_cast<int32_t>(a.get(I::HwDataA::pwr_pstate_max_dc_offset)) == 40 - 200);
    CHECK(a.get(I::HwDataA::boost_state_unk_k) == bits(1.0f / 0.95f));
    CHECK(a.get(I::HwDataA::pwr_integral_min_clamp) == bits(0.0f) && a.get(I::HwDataA::max_power_1) == bits(5000.0f));
    CHECK(a.get(I::HwDataA::min_pstate_scaled_4) == bits(100.0f) && a.get(I::HwDataA::fast_die0_release_temp_cc) == 8000);
    CHECK(a.get(I::HwDataA::power_zone_count) == 2 && a.get(I::HwDataA::sram_k, 2) == chip.sram_k_bits && a.get(I::HwDataA::sram_k, 3) == 0);
    AgxFwView zone = a.sub<I::PowerZone>(I::HwDataA::power_zones, 1);
    CHECK(zone.get(I::PowerZone::target) == 6000 && zone.get(I::PowerZone::target_off) == 5500 && zone.get(I::PowerZone::filter_tc_x4) == 160);
    CHECK(zone.get(I::PowerZone::filter_tc_xperiod) == 320 && zone.get(I::PowerZone::filter_a) == bits(1.0f / 40.0f));
    if (zone.has(I::PowerZone::unk_10)) CHECK(zone.get(I::PowerZone::unk_10) == 1320000000);
    CHECK(a.get(I::HwDataA::core_leak_coef, 0) == bits(6.0f));
    AgxFwView hws1 = a.sub<I::HwDataShared1>(I::HwDataA::hws1);
    CHECK(static_cast<int32_t>(hws1.get(I::HwDataShared1::table, 3)) == chip.shared1_tab[3] && hws1.get(I::HwDataShared1::unk_a4) == chip.shared1_a4);
    AgxFwView hws2 = a.sub<I::HwDataShared2>(I::HwDataA::hws2);
    CHECK(hws2.get(I::HwDataShared2::unk_28, 15) == 0xff && hws2.get(I::HwDataShared2::unk_508) == chip.shared2_unk_508);
    if (chip.shared2_curves.present) {
      AgxFwView g14 = hws2.sub<I::HwDataShared2G14>(I::HwDataShared2::g14);
      AgxFwView c1 = g14.sub<I::HwDataShared2Curve>(I::HwDataShared2G14::curve1);
      AgxFwView c2 = g14.sub<I::HwDataShared2Curve>(I::HwDataShared2G14::curve2);
      CHECK(g14.get(I::HwDataShared2G14::unk_14) == 0x06000000);
      CHECK(c1.get(I::HwDataShared2Curve::unk_4) == 0x20000000 && c1.get(I::HwDataShared2Curve::t1, 9) == 0xffff && c1.get(I::HwDataShared2Curve::t2, 3) == 0x0f07);
      CHECK(c1.get(I::HwDataShared2Curve::t3, 0) == 0x3ffffff);
      CHECK(c2.get(I::HwDataShared2Curve::unk_0) == 7 && c2.get(I::HwDataShared2Curve::unk_4) == 0x80000000);
      for (uint32_t i = 0; i < 3; ++i) {
        const AgxPerfState& st = power.perf_states[i];
        uint64_t v_max = 0;
        for (uint32_t k = 0; k < st.volt_count; ++k) v_max = st.volt_mv[k] > v_max ? st.volt_mv[k] : v_max;
        const uint64_t fk = st.freq_hz / 1000, coef = chip.shared2_curves.t3_coefs[i];
        const uint64_t t1 = coef == 0 ? 0xffff : 1000000000ull * chip.shared2_curves.t1_coef / (fk * v_max);
        CHECK(c2.get(I::HwDataShared2Curve::t1, i) == t1);
        const uint64_t t3 = coef == 0 ? 0x3ffffff : coef * 1000000100ull * chip.shared2_curves.t3_scales[1] / (fk * v_max * 6);
        CHECK(c2.get(I::HwDataShared2Curve::t3, 16 + i) == t3);
        if (g14x && a.has(I::HwDataA::unk_hws2)) CHECK(a.get(I::HwDataA::unk_hws2, i) == (t1 == 0xffff ? 0 : t1 / 2));
      }
      CHECK(c2.get(I::HwDataShared2Curve::t1, 10) == c2.get(I::HwDataShared2Curve::t1, 0));   // unused entries repeat the first
      CHECK(c2.get(I::HwDataShared2Curve::t3, 3 * 16) == 0x3ffffff);
    }
    AgxFwView hws3 = a.sub<I::HwDataShared3>(I::HwDataA::hws3);
    CHECK(hws3.get(I::HwDataShared3::unk_4) == (chip.has_shared3_tab ? 500u : 0u) && hws3.get(I::HwDataShared3::unk_4c) == (chip.has_shared3_tab ? 1u : 0u));
    AgxFwView t81 = a.sub<I::T81xxData>(I::HwDataA::t81xx_data);
    const bool t81xx = (combo.soc == Soc::T8103 || combo.soc == Soc::T8112) && !v13;
    CHECK(t81.get(I::T81xxData::unk_d8c) == (t81xx ? 0x80000000u : 0u) && t81.get(I::T81xxData::unk_dbc) == (t81xx ? bits(13.56f) : 0u));
    CHECK(t81.get(I::T81xxData::max_pstate_scaled) == (t81xx ? 200u : 0u));
    if (v13) {
      AgxFwView extra = a.sub<I::HwDataA130Extra>(I::HwDataA::unk_e10_0);
      CHECK(extra.get(I::HwDataA130Extra::unk_3c) == 8000 && extra.get(I::HwDataA130Extra::unk_8c) == 100);
      CHECK(extra.get(I::HwDataA130Extra::gpu_se_filter_a) == bits(1.0f / 9.0f) && extra.get(I::HwDataA130Extra::gpu_se_ki_dt) == bits(-50.0f * 0.008f));
      CHECK(extra.get(I::HwDataA130Extra::gpu_se_engagement_criteria) == 0xffffffffu);
      CHECK(extra.get(I::HwDataA130Extra::gpu_se_filter_time_constant_clks) == 9u * 192000u);
    }
    if (chip.has_csafr && a.has(I::HwDataA::aux_leak_coef)) {
      AgxFwView aux = a.sub<I::AuxLeakCoef>(I::HwDataA::aux_leak_coef);
      CHECK(aux.get(I::AuxLeakCoef::cs_1, 1) == bits(4.5f) && aux.get(I::AuxLeakCoef::afr_2, 0) == bits(1.5f));
    }
    CHECK(a.ok());

    // HwDataB (12.5, 8.4).
    AgxFwView b = data.hwdata_b();
    CHECK(b.get(I::HwDataB::chip_id) == chip_info(combo.soc).chip_id && b.get(I::HwDataB::uat_ttb_base) == 0x10000000ull);
    CHECK(b.get(I::HwDataB::unk_30) == 0x7fffff8000ull && b.get(I::HwDataB::timestamp_area_base) == 0xffffffae10000000ull);
    CHECK(b.get(I::HwDataB::base_clock_khz) == 24000 && b.get(I::HwDataB::max_pstate) == 2 && b.get(I::HwDataB::gpu_rev_id) == 5);
    CHECK(b.get(I::HwDataB::gpu_core_id) == gpu_core_code(chip.gpu_core) && b.get(I::HwDataB::gpu_core_id) >= 11);
    CHECK(b.get(I::HwDataB::num_cores) == uint64_t{chip.max_num_cores} * chip.max_num_clusters);
    CHECK(b.get(I::HwDataB::frequencies, 1) == 696 && b.get(I::HwDataB::voltages, 8 * 2 + 0) == 600);
    CHECK(b.get(I::HwDataB::voltages_sram, 0) == 850 && b.get(I::HwDataB::voltages_sram, 8 * 2) == 850);   // max(voltage, min sram)
    CHECK(b.get(I::HwDataB::rel_max_powers, 0) == 20 && b.get(I::HwDataB::rel_max_powers, 2) == 100);
    CHECK(b.get(I::HwDataB::rel_boost_freqs, 1) == 0 && b.get(I::HwDataB::rel_boost_freqs, 2) == 100);
    CHECK(b.get(I::HwDataB::unk_b38, 11) == 0xffffffffu);
    CHECK(b.get(I::HwDataB::unk_ae4, 1) == (v13 ? 3u : 0xfu));
    if (b.has(I::HwDataB::unk_arr_0)) CHECK(b.get(I::HwDataB::unk_arr_0, 15) == 15 && b.get(I::HwDataB::unk_arr_0, 16) == 0);
    if (b.has(I::HwDataB::unk_c3c)) CHECK(b.get(I::HwDataB::unk_c3c) == 0x1a);
    if (chip.has_csafr) {
      AgxFwView aux = b.sub<I::HwDataBAuxPStates>(I::HwDataB::aux_ps);
      CHECK(aux.get(I::HwDataBAuxPStates::cs_max_pstate) == 3 && aux.get(I::HwDataBAuxPStates::afr_frequencies, 2) == 996);
      CHECK(aux.get(I::HwDataBAuxPStates::cs_voltages, 3 * 2 + 1) == 701 && aux.get(I::HwDataBAuxPStates::cs_voltages_sram, 0) == 790);
    }
    // Step 10: every non-empty I/O slot mapped and recorded at its index.
    uint32_t windows = 0;
    for (uint32_t i = 0; i < chip.io_mapping_count; ++i) {
      const IoMapping& m = chip.io_mappings[i];
      if (m.size == 0 || m.count == 0) continue;
      AgxFwView e = b.sub<I::IOMapping>(I::HwDataB::io_mappings, m.slot);
      const uint32_t copies = (m.per_die ? chip.num_dies : 1) * m.count;
      CHECK(e.get(I::IOMapping::phys_addr) == m.base && e.get(I::IOMapping::element_size) == m.size);
      CHECK(e.get(I::IOMapping::total_size) == uint64_t{m.size} * copies && e.get(I::IOMapping::readwrite) == (m.writable ? 1u : 0u));
      const uint64_t va = e.get(I::IOMapping::virt_addr);
      CHECK(va >= fwspace::kMmioBase && va < fwspace::kMmioEnd && (va & 0x3FFF) == (m.base & 0x3FFF));
      const Optional<uint64_t> pa = rig.space.translate(va);
      CHECK(pa.has_value() && pa.value() == m.base);
      uint64_t entry = 0;
      CHECK(rig.space.entry_for(va, &entry) && ((entry >> 2) & 7) == uat::kAttrDevice && ((entry >> 54) & 1) == (m.writable ? 1u : 0u));
      if (copies > 1) {
        const uint64_t last = m.base + (m.per_die ? (chip.num_dies - 1) * 0x2000000000ull : 0) + (uint64_t{m.count} - 1) * m.stride;
        const uint64_t rounded = ((m.base + m.size + 0x3FFF) & ~uint64_t{0x3FFF}) - (m.base & ~uint64_t{0x3FFF});
        const Optional<uint64_t> last_pa = rig.space.translate((va & ~uint64_t{0x3FFF}) + (copies - 1) * rounded + (last & 0x3FFF));
        CHECK(last_pa.has_value() && last_pa.value() == last);
      }
      ++windows;
    }
    CHECK(windows == data.io_window_count());
    if (v13 && chip.sram_size != 0) {
      CHECK(b.get(I::HwDataB::sgx_sram_ptr) == data.sram_va() && rig.space.translate(data.sram_va()).value_or(0) == chip.sram_base);
    } else if (b.has(I::HwDataB::sgx_sram_ptr)) {
      CHECK(b.get(I::HwDataB::sgx_sram_ptr) == 0);
    }
    CHECK(b.ok());

    // Globals (12.6).
    AgxFwView g = data.globals();
    CHECK(g.get(I::Globals::fault_control) == 0xb && g.get(I::Globals::do_init) == 1 && g.get(I::Globals::idle_off_delay_ms) == 3);
    CHECK(g.get(I::Globals::progress_check_interval_cl) == 250 && g.get(I::Globals::unk_58) == 0xffff && g.get(I::Globals::unk_54) == chip.global_unk_54);
    CHECK(g.get(I::Globals::avg_power_ki_dt) == bits(0.6375f * 0.008f) && g.get(I::Globals::max_power) == 5000);
    CHECK(g.get(I::Globals::unk_903c) == (v13 ? 1u : 0u));
    if (g.has(I::Globals::unk_2c_0)) CHECK(g.get(I::Globals::unk_2c_0) == (g14x ? 1u : 0u));
    AgxFwView gz = g.sub<I::PowerZoneGlobal>(I::Globals::power_zones, 0);
    CHECK(gz.get(I::PowerZoneGlobal::target) == 5000 && gz.get(I::PowerZoneGlobal::target_off) == 4000 && gz.get(I::PowerZoneGlobal::filter_tc) == 50);
    if (chip.global_tab_count != 0) CHECK(g.get(I::Globals::unk_118e8) == 1 && g.get(I::Globals::unk_118ec, 1) == chip.global_tab[1]);
    if (g.has(I::Globals::unk_hws2_4) && chip.has_unk_hws2_4) CHECK(g.get(I::Globals::unk_hws2_4, 0) == chip.unk_hws2_4_bits[0]);
    CHECK(g.ok());

    data.release();
    CHECK(!data.built() && data.io_window_count() == 0);
    CHECK(!rig.space.translate(0x2000000000ull).has_value());
  }
}

void test_out_of_memory() {
  for (const Combo& combo : {kCombos[0], kCombos[5]}) {
    Rig rig;
    AgxPowerConfig power;
    const AgxInitInputs in = inputs_for(combo.soc, combo.layout, &power);
    const uint64_t device = rig.arena.live_device_allocations(), heap = rig.arena.live_heap_allocations();
    uint32_t n = 0;
    for (;; ++n) {
      rig.arena.fail_after(n);
      AgxInitData data(rig.space);
      const Status status = data.build(in);
      rig.arena.clear_failures();
      if (status == Status::Ok) break;
      CHECK(status == Status::OutOfMemory);
      CHECK(!data.built() && !rig.space.translate(0x2000000000ull).has_value());
      if (n > 400) break;
    }
    if (n < 5 || n > 400) printf("build needed %u allocations\n", n);
    CHECK(n >= 5 && n <= 400);   // heap chunks, page tables and the buffer-manager page
    // The heaps keep their chunks for reuse; a second tree fits in them.
    AgxInitData again(rig.space);
    CHECK(again.build(in) == Status::Ok);
    again.release();
    rig.space.shutdown();
    CHECK(rig.arena.live_device_allocations() <= device && rig.arena.live_heap_allocations() <= heap);
  }
}

void test_refused_inputs() {
  Rig rig;
  AgxPowerConfig power;
  AgxInitInputs in = inputs_for(Soc::T8103, {GpuLayout::G13, FirmwareVersion::V12_3}, &power);
  AgxInitData data(rig.space);
  AgxInitInputs wrong = in;
  wrong.layout = {GpuLayout::G14, FirmwareVersion::V12_4};   // not a T8103 layout
  CHECK(data.build(wrong) == Status::Invalid);
  wrong = in;
  wrong.chip = nullptr;
  CHECK(data.build(wrong) == Status::Invalid);
  wrong = in;
  wrong.power.perf_state_count = 0;
  CHECK(data.build(wrong) == Status::Invalid);
  wrong = in;
  wrong.identity.firmware_revision = 0x1000;   // does not fit gpu_rev_id? (u32: it does) -> accepted
  CHECK(data.build(wrong) == Status::Ok);
  data.release();
  // A curve chip with more states than its curve table: Invalid, nothing left behind.
  AgxPowerConfig big;
  AgxInitInputs t8112 = inputs_for(Soc::T8112, {GpuLayout::G14, FirmwareVersion::V12_4}, &big);
  t8112.power.perf_state_count = chip_config(Soc::T8112).shared2_curves.count + 1;
  for (uint32_t i = 3; i < t8112.power.perf_state_count; ++i) t8112.power.perf_states[i] = t8112.power.perf_states[2];
  t8112.power.perf_max_pstate = t8112.power.perf_state_count - 1;
  if (t8112.power.perf_state_count <= kMaxPerfStates) {
    CHECK(data.build(t8112) == Status::Invalid);
    CHECK(!data.built() && !rig.space.translate(0x2000000000ull).has_value());
  }
  CHECK(gpu_core_code("G13G") == 11 && gpu_core_code("G14D") == 18 && gpu_core_code("G99") == 0 && gpu_core_code(nullptr) == 0);
}

}  // namespace

int main() {
  test_power_config();
  test_power_config_failures();
  test_build();
  test_out_of_memory();
  test_refused_inputs();
  if (g_failed) {
    printf("AgxInitDataTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxInitDataTest: all passed\n");
  return 0;
}
