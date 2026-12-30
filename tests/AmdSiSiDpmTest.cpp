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

// Host test of the GFX6 discrete SMC state tables (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md 1.3 to 1.9, the SISLANDS layouts of
// SouthernSeaIslands.Smc.md section 2):
//   - the voltage-dependency, clock-combination and voltage-delta rules by hand at every boundary;
//   - the state adjustment by hand (battery clamps, the dependency-table clocks, board caps, several displays, UVD, VCE, Oland and Hainan),
//     and 20000 random states against a reference model written from the document's items 1 to 7;
//   - one level: the engine and memory PLL words with and without spread (both memory types, the bits outside the fields kept), mcFlags,
//     strobeMode, the DLL, the voltage, standard-VDDC (both CAC formats), VDDCI, phase-shedding and MVDD lookups, every failure;
//   - a state: flags, the MC slots, arbiter sets, watermarks with and without containment, bSP, aT, deep sleep, the 4.6 / 4.7 values;
//   - the arbiter sets, the whole SPLL table (entry 0 included) and its failures, ULV and its compatibility, the initial and ACPI states,
//     the state-table header, its soft-register and register writes, and the 3012 bytes decoded field by field;
//   - every buffer of the wrong size, every function on random facts and states under the sanitizers, threads building tables at once.
#include <stdio.h>
#include <string.h>
#include <random>
#include <thread>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSiDpm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmcLayouts.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

namespace hl = smc::si::SISLANDS_SMC_HW_PERFORMANCE_LEVEL;
namespace st = smc::si::SISLANDS_SMC_STATETABLE;
namespace pplib = amd_atom::pplib;
using Bytes = std::vector<uint8_t>;

uint32_t be32(const uint8_t* p, uint32_t at) {
  return (uint32_t{p[at]} << 24) | (uint32_t{p[at + 1]} << 16) | (uint32_t{p[at + 2]} << 8) | p[at + 3];
}
uint32_t be16(const uint8_t* p, uint32_t at) { return (uint32_t{p[at]} << 8) | p[at + 1]; }

// The video BIOS services from formulas; each can fail on its n-th call.
struct FakeBios final : IAmdSiCiPmBios {
  int fail_engine_at = -1, fail_memory_at = -1, fail_arbiter_at = -1;
  int engine_calls = 0, memory_calls = 0, arbiter_calls = 0;
  bool engine_ss = false, memory_ss = false;
  CiSpread engine_spread_value{30, 50}, memory_spread_value{40, 100};
  uint32_t ref_div = 1, post_div = 4;
  CiMemoryPll pll{0x123, 0x45, 2, 0x9A, 3, 1, 0x11, false};
  uint32_t last_vco = 0, last_nominal = 0;
  uint32_t last_arb_sclk = 0, last_arb_mclk = 0;

  bool engine_dividers(uint32_t, CiEngineDividers* out) override {
    if (engine_calls++ == fail_engine_at) return false;
    out->ref_div = ref_div;
    out->pll_post_div = post_div;
    return true;
  }
  bool memory_pll(uint32_t, bool, CiMemoryPll* out) override {
    if (memory_calls++ == fail_memory_at) return false;
    *out = pll;
    return true;
  }
  bool engine_spread(uint32_t vco, CiSpread* out) override {
    last_vco = vco;
    if (!engine_ss) return false;
    *out = engine_spread_value;
    return true;
  }
  bool memory_spread(uint32_t nominal, CiSpread* out) override {
    last_nominal = nominal;
    if (!memory_ss) return false;
    *out = memory_spread_value;
    return true;
  }
  bool arbiter_timing(uint32_t sclk, uint32_t mclk, CiArbTiming* out) override {
    if (arbiter_calls++ == fail_arbiter_at) return false;
    last_arb_sclk = sclk;
    last_arb_mclk = mclk;
    out->dram_timing = 0xA0000000u | sclk;
    out->dram_timing2 = 0xB0000000u | mclk;
    out->burst_time = 0xE5;   // only bits 4:0 are kept
    return true;
  }
};

void add_dep(CiDependencyTable* t, uint32_t clock, uint16_t mv) { t->entries[t->count++] = CiClockVoltage{clock, mv}; }

SiVoltageTable table_of(std::initializer_list<uint16_t> values, uint32_t mask) {
  SiVoltageTable t;
  uint32_t i = 0;
  for (uint16_t v : values) {
    t.entries[t.count++] = SiVoltageEntry{v, (i + 1) << 4};
    ++i;
  }
  t.mask_low = mask;
  return t;
}

// A Tahiti board: GPIO VDDC and VDDCI, GDDR5, 27 MHz references.
SiDpmFacts tahiti() {
  SiDpmFacts f;
  f.chip = Chip::Tahiti;
  f.device_id = 0x6798;
  f.vddc = table_of({800, 850, 900, 950, 1000, 1050, 1100, 1150, 1200}, 0x00F0);
  f.vddci = table_of({850, 900, 950, 1000, 1050}, 0x0700);
  f.mvdd = table_of({1350, 1500}, 0x1000);
  f.options.vddci_control = true;
  CiPowerPlay& pp = f.powerplay;
  add_dep(&pp.vddc_on_sclk, 30000, 850);
  add_dep(&pp.vddc_on_sclk, 50000, 950);
  add_dep(&pp.vddc_on_sclk, 92500, 1100);
  add_dep(&pp.vddc_on_sclk, 100000, 1150);
  add_dep(&pp.vddci_on_mclk, 15000, 850);
  add_dep(&pp.vddci_on_mclk, 137500, 1000);
  add_dep(&pp.vddc_on_mclk, 15000, 850);
  add_dep(&pp.vddc_on_mclk, 137500, 950);
  f.ac = SiClockVoltageLimits{100000, 137500, 1150, 1000};
  f.dc = SiClockVoltageLimits{50000, 80000, 950, 950};
  f.clocks.spll_func_cntl = 0xFFFFFFFFu;
  f.clocks.spll_func_cntl_2 = 0xF0000E00u;
  f.clocks.spll_func_cntl_3 = 0x0FFFFFFFu;
  f.clocks.spll_func_cntl_4 = 0x44444444u;
  f.clocks.spll_spread = 0x0000F00Eu;
  f.clocks.spll_spread_2 = 0xFC000000u;
  f.clocks.mpll_func_cntl = 0xFFFFFFFFu;
  f.clocks.mpll_func_cntl_1 = 0xFFFFFFFFu;
  f.clocks.mpll_func_cntl_2 = 0x22222222u;
  f.clocks.mpll_ad_func_cntl = 0xFFFFFFFFu;
  f.clocks.mpll_dq_func_cntl = 0xFFFFFFFFu;
  f.clocks.mclk_pwrmgt_cntl = 0x00030000u;
  f.clocks.dll_cntl = 0x03000000u;
  f.clocks.mpll_ss1 = 0xFC000000u;
  f.clocks.mpll_ss2 = 0xFFFFF000u;
  f.spll_reference_10khz = 2700;
  f.mpll_reference_10khz = 2700;
  f.memory = DpmMemoryType::Gddr5;
  f.mc_seq_misc0 = 0x50000001u;   // GDDR5, refresh code 1
  f.mc_seq_misc5 = 0x2;
  f.mc_seq_misc6 = 0x0;
  f.mc_seq_misc7 = 0x00040000u;   // strobe index threshold 4
  f.mc_arb_ramcfg = 2u << 3;      // NOOFROWS 2: 4096 rows
  f.stutter_threshold = 40000;
  f.bsp = 0x10, f.pbsp = 0x40, f.dsp = 0x10010, f.psp = 0x10040;
  f.boot.level_count = 1;
  f.boot.levels[0] = SiPowerLevel{30000, 15000, 900, 900, 0};
  f.boot_mvdd_mv = 1500;
  f.min_vddc_in_table = 850;
  f.max_vddc_in_table = 1150;
  f.thermal_protect = SiThermalProtect::Internal;
  return f;
}

SiPowerState state_of(std::initializer_list<SiPowerLevel> levels) {
  SiPowerState s;
  for (const SiPowerLevel& l : levels) s.levels[s.level_count++] = l;
  return s;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

void test_rules() {
  const CiClockVoltage dep[] = {{30000, 850}, {50000, 950}};
  uint16_t v = 800;
  si_apply_voltage_dependency(dep, 30000, 1100, &v);
  CHECK_EQ(v, 850);   // the entry at the clock
  v = 900;
  si_apply_voltage_dependency(dep, 30000, 1100, &v);
  CHECK_EQ(v, 900);   // already above: unchanged
  v = 800;
  si_apply_voltage_dependency(dep, 30001, 900, &v);
  CHECK_EQ(v, 900);   // the next entry, capped at the limit
  v = 800;
  si_apply_voltage_dependency(dep, 50001, 1100, &v);
  CHECK_EQ(v, 1100);  // past the table: the limit
  v = 1200;
  si_apply_voltage_dependency(dep, 50001, 1100, &v);
  CHECK_EQ(v, 1200);  // past the table, already above the limit: kept
  v = 700;
  si_apply_voltage_dependency(ArrayView<const CiClockVoltage>(), 99999, 1100, &v);
  CHECK_EQ(v, 700);

  const SiClockVoltageLimits lim{90000, 120000, 1150, 1000};
  SiPowerLevel pl{30000, 120000, 0, 0, 0};   // ratio 4: unchanged
  si_adjust_clock_combination(lim, &pl);
  CHECK_EQ(pl.sclk_10khz, 30000);
  pl = SiPowerLevel{29999, 120000, 0, 0, 0};   // ratio ceil(4.0001) = 5: sclk = 30000
  si_adjust_clock_combination(lim, &pl);
  CHECK_EQ(pl.sclk_10khz, 30000);
  pl = SiPowerLevel{10000, 400000, 0, 0, 0};   // wants 100000, capped at 90000
  si_adjust_clock_combination(lim, &pl);
  CHECK_EQ(pl.sclk_10khz, 90000);
  pl = SiPowerLevel{90000, 75000, 0, 0, 0};    // delta 15000: unchanged
  si_adjust_clock_combination(lim, &pl);
  CHECK_EQ(pl.mclk_10khz, 75000);
  pl = SiPowerLevel{90000, 74999, 0, 0, 0};    // delta 15001: mclk 75000
  si_adjust_clock_combination(lim, &pl);
  CHECK_EQ(pl.mclk_10khz, 75000);
  pl = SiPowerLevel{200000, 10000, 0, 0, 0};   // wants 185000, capped at 120000
  si_adjust_clock_combination(lim, &pl);
  CHECK_EQ(pl.mclk_10khz, 120000);
  pl = SiPowerLevel{0, 10000, 0, 0, 0};
  si_adjust_clock_combination(lim, &pl);
  CHECK_EQ(pl.mclk_10khz, 10000);

  const SiVoltageTable vddc = table_of({800, 900, 1000, 1100}, 0);
  const SiVoltageTable vddci = table_of({850, 950, 1050}, 0);
  uint16_t c = 1100, ci = 850;   // 250 apart: VDDCI to the entry at or above 900 = 950
  si_apply_voltage_delta(vddc, vddci, 1150, 1000, &c, &ci);
  CHECK_EQ(c, 1100);
  CHECK_EQ(ci, 950);
  c = 1050, ci = 850;   // 200 apart: unchanged
  si_apply_voltage_delta(vddc, vddci, 1150, 1000, &c, &ci);
  CHECK_EQ(ci, 850);
  c = 1300, ci = 850;   // wants the entry at or above 1100: none, so the last (1050), capped at 1000
  si_apply_voltage_delta(vddc, vddci, 1150, 1000, &c, &ci);
  CHECK_EQ(ci, 1000);
  c = 800, ci = 1050;   // VDDC raised to the entry at or above 850 = 900
  si_apply_voltage_delta(vddc, vddci, 1150, 1000, &c, &ci);
  CHECK_EQ(c, 900);
  c = 0, ci = 1050;
  si_apply_voltage_delta(vddc, vddci, 1150, 1000, &c, &ci);
  CHECK_EQ(c, 0);
  c = 800, ci = 1050;   // an empty table: unchanged
  si_apply_voltage_delta(SiVoltageTable(), vddci, 1150, 1000, &c, &ci);
  CHECK_EQ(c, 800);

  // Voltage table helpers.
  SiVoltageTable big;
  for (uint32_t i = 0; i < 32; ++i) big.entries[big.count++] = SiVoltageEntry{static_cast<uint16_t>(700 + 10 * i), i};
  si_trim_voltage_table(&big, 8);
  CHECK_EQ(big.count, 8);
  CHECK_EQ(big.entries[0].value_mv, 940);
  CHECK_EQ(big.entries[7].value_mv, 1010);
  CHECK_EQ(big.entries[8].value_mv, 0);
  si_trim_voltage_table(&big, 16);
  CHECK_EQ(big.count, 8);
  CiDependencyTable dep2;
  add_dep(&dep2, 1, 810);
  add_dep(&dep2, 2, 820);
  const SiVoltageTable svi2 = si_svi2_voltage_table(dep2);
  CHECK_EQ(svi2.count, 2);
  CHECK_EQ(svi2.entries[1].value_mv, 820);
  CHECK_EQ(svi2.entries[1].smio_low, 0);

  // VCE voltage.
  LeakageList leak;
  const SiVceLimit vce[] = {{20000, 30000, 900}, {40000, 50000, 1000}};
  CHECK_EQ(si_vce_voltage(vce, 0, 0, leak), 0);
  CHECK_EQ(si_vce_voltage(ArrayView<const SiVceLimit>(), 1, 1, leak), 0);
  CHECK_EQ(si_vce_voltage(vce, 20000, 30000, leak), 900);
  CHECK_EQ(si_vce_voltage(vce, 20001, 30000, leak), 1000);
  CHECK_EQ(si_vce_voltage(vce, 90000, 90000, leak), 1000);   // no match: the highest
  leak.keep(0xFF01, 950);
  CHECK_EQ(si_vce_voltage(vce, 90000, 90000, leak), 950);   // the lower of it and the highest leakage voltage

  // AC / DC limits.
  CiPowerPlay pp;
  SiClockVoltageLimits ac, dc;
  const SiPowerState perf = state_of({{30000, 15000, 900, 900, 0}, {100000, 137500, 1150, 1000, 1}});
  si_clock_voltage_limits(perf, pp, &ac, &dc);
  CHECK_EQ(ac.sclk_10khz, 100000);
  CHECK_EQ(ac.mclk_10khz, 137500);
  CHECK_EQ(ac.vddc_mv, 1150);
  CHECK_EQ(ac.vddci_mv, 1000);
  CHECK_EQ(dc.sclk_10khz, 100000);   // no MaxOnDc: the AC limits
  pp.dc_max_sclk_10khz = 50000;
  pp.dc_max_mclk_10khz = 80000;
  pp.dc_max_vddc = 950;
  pp.dc_max_vddci = 900;
  si_clock_voltage_limits(perf, pp, &ac, &dc);
  CHECK_EQ(dc.sclk_10khz, 50000);
  CHECK_EQ(dc.vddci_mv, 900);
  pp.dc_max_mclk_10khz = 0;
  si_clock_voltage_limits(perf, pp, &ac, &dc);
  CHECK_EQ(dc.sclk_10khz, 100000);

  // Phase shedding validation.
  SiDpmFacts f = tahiti();
  f.options.phase_shed_control = true;
  f.phase = table_of({1, 2, 3, 4}, 0x3);   // 2 bits, 4 entries
  f.powerplay.phase_count = 3;
  si_resolve_phase_shedding(&f);
  CHECK(f.options.phase_shed_control);
  f.powerplay.phase_count = 4;
  si_resolve_phase_shedding(&f);
  CHECK(!f.options.phase_shed_control);
  f.options.phase_shed_control = true;
  f.powerplay.phase_count = 3;
  f.phase.mask_low = 0x7;   // 3 bits need 8 entries
  si_resolve_phase_shedding(&f);
  CHECK(!f.options.phase_shed_control);
  f.options.phase_shed_control = true;
  f.phase.mask_low = 0;
  si_resolve_phase_shedding(&f);
  CHECK(!f.options.phase_shed_control);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The reference model of 1.3, written from the document's items in their order.

SiPowerState reference_adjust(const SiPowerState& requested, const SiDpmFacts& f, const SiAdjustInputs& in) {
  SiPowerState s = requested;
  const uint32_t n = s.level_count;
  SiPowerLevel* L = s.levels;
  uint32_t cap_s = 0, cap_m = 0;
  if (f.chip == Chip::Oland && (f.revision == 0xC7 || f.revision == 0x80 || f.revision == 0x81 || f.revision == 0x83 || f.revision == 0x87 ||
                                f.device_id == 0x6604 || f.device_id == 0x6605)) {
    cap_s = 75000;
  }
  const bool video = s.vclk_10khz != 0 || s.dclk_10khz != 0;
  bool no_m = in.display.active_displays > 1 || in.display.high_pixel_clock_displays > 0 || in.display.vblank_too_short || video;
  bool no_s = video || (f.chip == Chip::Oland && in.display.high_pixel_clock_displays > 1);
  const SiClockVoltageLimits lim = in.ac_power ? f.ac : f.dc;
  for (int i = static_cast<int>(n) - 2; i >= 0; --i) L[i].vddc_mv = std::min(L[i].vddc_mv, L[i + 1].vddc_mv);
  if (!in.ac_power) {
    for (uint32_t i = 0; i < n; ++i) {
      L[i].sclk_10khz = std::min(L[i].sclk_10khz, lim.sclk_10khz);
      L[i].mclk_10khz = std::min(L[i].mclk_10khz, lim.mclk_10khz);
      L[i].vddc_mv = std::min(L[i].vddc_mv, lim.vddc_mv);
      L[i].vddci_mv = std::min(L[i].vddci_mv, lim.vddci_mv);
    }
  }
  auto top_clock = [](const CiDependencyTable& t) {
    uint32_t c = 0;
    for (uint32_t i = 0; i < t.count; ++i) c = std::max(c, t.entries[i].clock_10khz);
    return c;
  };
  const uint32_t ms = top_clock(f.powerplay.vddc_on_sclk), mi = top_clock(f.powerplay.vddci_on_mclk), mc = top_clock(f.powerplay.vddc_on_mclk);
  for (uint32_t i = 0; i < n; ++i) {
    if (ms) L[i].sclk_10khz = std::min(L[i].sclk_10khz, ms);
    if (mi) L[i].mclk_10khz = std::min(L[i].mclk_10khz, mi);
    if (mc) L[i].mclk_10khz = std::min(L[i].mclk_10khz, mc);
    if (cap_m) L[i].mclk_10khz = std::min(L[i].mclk_10khz, cap_m);
    if (cap_s) L[i].sclk_10khz = std::min(L[i].sclk_10khz, cap_s);
  }
  SiPowerLevel low = L[0];
  if (no_m) low.mclk_10khz = L[n - 1].mclk_10khz, low.vddci_mv = L[n - 1].vddci_mv;
  if (no_s) low.sclk_10khz = L[n - 1].sclk_10khz, low.vddc_mv = L[n - 1].vddc_mv;
  if (s.vce_active) {
    low.sclk_10khz = std::max(low.sclk_10khz, s.vce_sclk_10khz);
    low.mclk_10khz = std::max(low.mclk_10khz, s.vce_mclk_10khz);
  }
  L[0].sclk_10khz = low.sclk_10khz, L[0].mclk_10khz = low.mclk_10khz, L[0].vddc_mv = low.vddc_mv, L[0].vddci_mv = low.vddci_mv;
  if (no_s) {
    uint32_t m = 0;
    for (uint32_t i = 0; i < n; ++i) m = std::max(m, L[i].sclk_10khz);
    for (uint32_t i = 0; i < n; ++i) L[i].sclk_10khz = m, L[i].vddc_mv = low.vddc_mv;
  } else {
    for (uint32_t i = 1; i < n; ++i) {
      L[i].sclk_10khz = std::max(L[i].sclk_10khz, L[i - 1].sclk_10khz);
      L[i].vddc_mv = std::max(L[i].vddc_mv, L[i - 1].vddc_mv);
    }
  }
  if (no_m) {
    uint32_t m = 0;
    for (uint32_t i = 0; i < n; ++i) m = std::max(m, L[i].mclk_10khz);
    for (uint32_t i = 0; i < n; ++i) L[i].mclk_10khz = m, L[i].vddci_mv = low.vddci_mv;
  } else {
    for (uint32_t i = 1; i < n; ++i) {
      L[i].mclk_10khz = std::max(L[i].mclk_10khz, L[i - 1].mclk_10khz);
      L[i].vddci_mv = std::max(L[i].vddci_mv, L[i - 1].vddci_mv);
    }
  }
  for (uint32_t i = 0; i < n; ++i) {
    uint32_t& sc = L[i].sclk_10khz;
    uint32_t& mk = L[i].mclk_10khz;
    if (sc == 0 || mk == 0 || sc == mk) continue;
    if (mk > sc) {
      if ((uint64_t{mk} + sc - 1) / sc > 4) sc = std::min<uint32_t>((mk + 3) / 4, lim.sclk_10khz);
    } else if (sc - mk > 15000) {
      mk = std::min<uint32_t>(sc - 15000, lim.mclk_10khz);
    }
  }
  auto dep = [](const CiClockVoltage* e, uint32_t count, uint32_t clock, uint16_t max, uint16_t* v) {
    if (count == 0) return;
    for (uint32_t i = 0; i < count; ++i) {
      if (clock <= e[i].clock_10khz) {
        if (*v < e[i].voltage_mv) *v = std::min(e[i].voltage_mv, max);
        return;
      }
    }
    *v = std::max(*v, max);
  };
  for (uint32_t i = 0; i < n; ++i) {
    L[i].vddc_mv = std::max(L[i].vddc_mv, in.vce_min_vddc_mv);
    dep(f.powerplay.vddc_on_sclk.entries, f.powerplay.vddc_on_sclk.count, L[i].sclk_10khz, lim.vddc_mv, &L[i].vddc_mv);
    dep(f.powerplay.vddci_on_mclk.entries, f.powerplay.vddci_on_mclk.count, L[i].mclk_10khz, lim.vddci_mv, &L[i].vddci_mv);
    dep(f.powerplay.vddc_on_mclk.entries, f.powerplay.vddc_on_mclk.count, L[i].mclk_10khz, lim.vddc_mv, &L[i].vddc_mv);
    dep(kSiDispclkDependency, 4, in.current_dispclk_10khz, lim.vddc_mv, &L[i].vddc_mv);
  }
  auto nearest = [](const SiVoltageTable& t, uint32_t v, uint16_t* out) {
    if (t.count == 0) return false;
    for (uint32_t i = 0; i < t.count; ++i) {
      if (v <= t.entries[i].value_mv) return *out = t.entries[i].value_mv, true;
    }
    return *out = t.entries[t.count - 1].value_mv, true;
  };
  s.dc_compatible = true;
  for (uint32_t i = 0; i < n; ++i) {
    uint16_t& c = L[i].vddc_mv;
    uint16_t& ci = L[i].vddci_mv;
    uint16_t found;
    if (c != 0 && ci != 0) {
      if (c > ci && c - ci > 200 && nearest(f.vddci, c - 200, &found)) ci = std::min(found, lim.vddci_mv);
      if (ci >= c && ci - c > 200 && nearest(f.vddc, ci - 200, &found)) c = std::min(found, lim.vddc_mv);
    }
    if (c > f.dc.vddc_mv) s.dc_compatible = false;
  }
  return s;
}

void check_same(const SiPowerState& a, const SiPowerState& b, int line) {
  bool same = a.level_count == b.level_count && a.dc_compatible == b.dc_compatible;
  for (uint32_t i = 0; same && i < a.level_count; ++i) {
    same = a.levels[i].sclk_10khz == b.levels[i].sclk_10khz && a.levels[i].mclk_10khz == b.levels[i].mclk_10khz &&
           a.levels[i].vddc_mv == b.levels[i].vddc_mv && a.levels[i].vddci_mv == b.levels[i].vddci_mv && a.levels[i].pcie_gen == b.levels[i].pcie_gen;
  }
  if (!same) {
    printf("FAILED line %d: adjusted state differs from the reference\n", line);
    ++g_failed;
  }
}

void test_adjust() {
  const SiDpmFacts f = tahiti();
  SiAdjustInputs in;
  in.display.active_displays = 1;
  SiPowerState out;
  // Three levels on AC with one display: VDDC non-increasing from the top (1200 > 1100 lowered), the engine clock above the VDDC table
  // capped at 100000, the memory clock at 137500.
  const SiPowerState req = state_of({{30000, 15000, 1200, 850, 0}, {50000, 120000, 950, 900, 1}, {110000, 150000, 1100, 1000, 1}});
  CHECK(si_adjust_state(req, f, in, &out) == SiDpmStatus::Ok);
  CHECK_EQ(out.levels[2].sclk_10khz, 100000);
  CHECK_EQ(out.levels[2].mclk_10khz, 137500);
  // Level 0: VDDC 1200 lowered to level 1's 950 by item 3; the dependency tables want 850 (sclk) and 850 (mclk 15000).
  CHECK_EQ(out.levels[0].vddc_mv, 950);
  CHECK_EQ(out.levels[0].sclk_10khz, 30000);
  CHECK_EQ(out.levels[0].mclk_10khz, 15000);
  // Level 1: mclk 120000 / sclk 50000 = ratio 3: unchanged; VDDC: non-decreasing 950, VDDC-on-mclk 137500 wants 950.
  CHECK_EQ(out.levels[1].vddc_mv, 950);
  CHECK_EQ(out.levels[1].vddci_mv, 1000);   // VDDCI-on-mclk entry 137500 wants 1000
  // Level 2: VDDC-on-sclk at 100000 wants 1150.
  CHECK_EQ(out.levels[2].vddc_mv, 1150);
  CHECK(!out.dc_compatible);   // 1150 > the DC 950
  check_same(out, reference_adjust(req, f, in), __LINE__);

  // On battery: every level clamped to the DC limits.
  in.ac_power = false;
  CHECK(si_adjust_state(req, f, in, &out) == SiDpmStatus::Ok);
  CHECK_EQ(out.levels[2].sclk_10khz, 50000);
  CHECK_EQ(out.levels[2].mclk_10khz, 80000);
  CHECK_EQ(out.levels[2].vddc_mv, 950);
  check_same(out, reference_adjust(req, f, in), __LINE__);
  in.ac_power = true;

  // Two displays: no memory-clock switching, every level at the top memory clock with level 0's... the top's VDDCI.
  in.display.active_displays = 2;
  CHECK(si_adjust_state(req, f, in, &out) == SiDpmStatus::Ok);
  for (uint32_t i = 0; i < 3; ++i) CHECK_EQ(out.levels[i].mclk_10khz, 137500);
  check_same(out, reference_adjust(req, f, in), __LINE__);
  in.display.active_displays = 1;

  // UVD: neither switches; every level at the top engine clock and its VDDC.
  SiPowerState video = req;
  video.vclk_10khz = 53300;
  video.dclk_10khz = 40000;
  CHECK(si_adjust_state(video, f, in, &out) == SiDpmStatus::Ok);
  for (uint32_t i = 0; i < 3; ++i) {
    CHECK_EQ(out.levels[i].sclk_10khz, 100000);
    CHECK_EQ(out.levels[i].vddc_mv, 1150);
  }
  check_same(out, reference_adjust(video, f, in), __LINE__);

  // VCE: level 0 at least the VCE clocks, every VDDC at least the VCE minimum.
  SiPowerState vce = req;
  vce.vce_active = true;
  vce.vce_sclk_10khz = 60000;
  vce.vce_mclk_10khz = 50000;
  in.vce_min_vddc_mv = 1050;
  CHECK(si_adjust_state(vce, f, in, &out) == SiDpmStatus::Ok);
  CHECK_EQ(out.levels[0].sclk_10khz, 60000);
  CHECK_EQ(out.levels[0].mclk_10khz, 50000);
  CHECK_EQ(out.levels[1].sclk_10khz, 60000);   // non-decreasing upwards
  for (uint32_t i = 0; i < 3; ++i) CHECK(out.levels[i].vddc_mv >= 1050);
  check_same(out, reference_adjust(vce, f, in), __LINE__);
  in.vce_min_vddc_mv = 0;

  // The display clock: 54001 wants the 72000 entry, 900 mV.
  const SiPowerState low = state_of({{30000, 15000, 800, 850, 0}});
  in.current_dispclk_10khz = 54001;
  CHECK(si_adjust_state(low, f, in, &out) == SiDpmStatus::Ok);
  CHECK_EQ(out.levels[0].vddc_mv, 900);
  CHECK(out.dc_compatible);
  check_same(out, reference_adjust(low, f, in), __LINE__);
  in.current_dispclk_10khz = 72001;   // past the table: the limit
  CHECK(si_adjust_state(low, f, in, &out) == SiDpmStatus::Ok);
  CHECK_EQ(out.levels[0].vddc_mv, 1150);
  in.current_dispclk_10khz = 0;

  // Oland board cap 75000 and its two-high-pixel-clock rule.
  SiDpmFacts oland = tahiti();
  oland.chip = Chip::Oland;
  oland.device_id = 0x6604;
  CHECK(si_adjust_state(req, oland, in, &out) == SiDpmStatus::Ok);
  CHECK_EQ(out.levels[2].sclk_10khz, 75000);
  check_same(out, reference_adjust(req, oland, in), __LINE__);
  in.display.high_pixel_clock_displays = 2;
  CHECK(si_adjust_state(req, oland, in, &out) == SiDpmStatus::Ok);
  for (uint32_t i = 0; i < 3; ++i) CHECK_EQ(out.levels[i].sclk_10khz, 75000);
  check_same(out, reference_adjust(req, oland, in), __LINE__);
  in.display.high_pixel_clock_displays = 0;

  // Refusals.
  CHECK(si_adjust_state(SiPowerState(), f, in, &out) == SiDpmStatus::BadState);
  SiPowerState six = req;
  six.level_count = 6;
  CHECK(si_adjust_state(six, f, in, &out) == SiDpmStatus::BadState);
  SiDpmFacts bonaire = tahiti();
  bonaire.chip = Chip::Bonaire;
  CHECK(si_adjust_state(req, bonaire, in, &out) == SiDpmStatus::NotGfx6);

  // 20000 random states, facts and display configurations against the reference.
  std::mt19937 rng(42);
  auto r = [&rng](uint32_t lo, uint32_t hi) { return std::uniform_int_distribution<uint32_t>(lo, hi)(rng); };
  for (int iteration = 0; iteration < 20000; ++iteration) {
    SiDpmFacts rf = tahiti();
    rf.chip = r(0, 3) == 0 ? Chip::Oland : (r(0, 3) == 0 ? Chip::Pitcairn : Chip::Tahiti);
    rf.device_id = r(0, 1) ? 0x6604 : 0x6610;
    rf.revision = static_cast<uint8_t>(r(0, 1) ? 0x87 : 0x00);
    rf.ac = SiClockVoltageLimits{r(1, 120000), r(1, 160000), static_cast<uint16_t>(r(700, 1300)), static_cast<uint16_t>(r(700, 1300))};
    rf.dc = SiClockVoltageLimits{r(1, 120000), r(1, 160000), static_cast<uint16_t>(r(700, 1300)), static_cast<uint16_t>(r(700, 1300))};
    for (CiDependencyTable* t : {&rf.powerplay.vddc_on_sclk, &rf.powerplay.vddci_on_mclk, &rf.powerplay.vddc_on_mclk}) {
      t->count = 0;
      const uint32_t count = r(0, 6);
      uint32_t clock = 0;
      for (uint32_t i = 0; i < count; ++i) {
        clock += r(1, 30000);
        add_dep(t, clock, static_cast<uint16_t>(r(700, 1300)));
      }
    }
    if (r(0, 4) == 0) rf.vddci.count = 0;
    SiPowerState s;
    s.level_count = r(1, 5);
    for (uint32_t i = 0; i < s.level_count; ++i) {
      s.levels[i] = SiPowerLevel{r(0, 150000), r(0, 170000), static_cast<uint16_t>(r(0, 1400)), static_cast<uint16_t>(r(0, 1400)),
                                 static_cast<uint8_t>(r(0, 1))};
    }
    if (r(0, 5) == 0) s.vclk_10khz = r(0, 1) * 50000, s.dclk_10khz = r(0, 1) * 40000;
    if (r(0, 5) == 0) s.vce_active = true, s.vce_sclk_10khz = r(0, 100000), s.vce_mclk_10khz = r(0, 100000);
    SiAdjustInputs ri;
    ri.ac_power = r(0, 3) != 0;
    ri.display.active_displays = r(0, 3);
    ri.display.high_pixel_clock_displays = r(0, 2);
    ri.display.vblank_too_short = r(0, 4) == 0;
    ri.current_dispclk_10khz = r(0, 80000);
    ri.vce_min_vddc_mv = static_cast<uint16_t>(r(0, 1) ? 0 : r(700, 1200));
    SiPowerState got;
    CHECK(si_adjust_state(s, rf, ri, &got) == SiDpmStatus::Ok);
    check_same(got, reference_adjust(s, rf, ri), __LINE__);
    if (g_failed > 20) return;
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------

void test_level() {
  SiDpmFacts f = tahiti();
  FakeBios bios;
  SiLevelContext ctx;
  ctx.active_crtcs = 1;
  ctx.dpg_pipe_stutter_control = 1;
  SiSmcLevel l;
  // 300 MHz engine, 1500 MHz memory (non-strobe GDDR5), 900 mV.
  const SiPowerLevel pl{30000, 150000, 900, 900, 1};
  CHECK(si_convert_level(f, ctx, pl, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(l.gen2pcie, 1);
  // fbdiv = 30000 * 2 * 4 * 16384 / 2700 = 1456355.
  CHECK_EQ(l.sclk.func_cntl, (0xFFFFFFFFu & ~((0x3Fu << 4) | (0x7Fu << 20))) | (1u << 4) | (4u << 20));
  CHECK_EQ(l.sclk.func_cntl_2, 0xF0000E02u);
  CHECK_EQ(l.sclk.func_cntl_3, (0x0FFFFFFFu & ~0x03FFFFFFu) | 1456355u | (1u << 28));
  CHECK_EQ(l.sclk.func_cntl_4, 0x44444444u);
  CHECK_EQ(l.sclk.spread, 0x0000F00Eu);   // no spread: unchanged
  CHECK_EQ(l.sclk_value, 30000);
  CHECK_EQ(l.mc_flags, 0x03);   // EDC read and write above 40000, no stutter above the threshold
  CHECK_EQ(l.strobe_mode, 15);   // non-strobe GDDR5 above 135000: index 15, no strobe bit
  // MPLL words: BWCTRL 0x9A, CLKF 0x123, CLKFRAC 0x45, VCO_MODE 2, YCLK_POST_DIV 3, YCLK_SEL 1, DLL_SPEED 0x11, DLL off (non-strobe GDDR5).
  CHECK_EQ(l.mclk.mpll_func_cntl, (0xFFFFFFFFu & ~(0xFFu << 20)) | (0x9Au << 20));
  CHECK_EQ(l.mclk.mpll_func_cntl_1, (0xFFFFFFFFu & ~((0xFFFu << 16) | (0xFFFu << 4) | 0x3u)) | (0x123u << 16) | (0x45u << 4) | 2u);
  CHECK_EQ(l.mclk.mpll_func_cntl_2, 0x22222222u);
  CHECK_EQ(l.mclk.mpll_ad_func_cntl, (0xFFFFFFFFu & ~0x7u) | 3u);
  CHECK_EQ(l.mclk.mpll_dq_func_cntl, (0xFFFFFFFFu & ~(0x7u | 0x10u)) | 3u | 0x10u);
  CHECK_EQ(l.mclk.mclk_pwrmgt_cntl, 0x00030000u | 0x11u);
  CHECK_EQ(l.mclk.dll_cntl, 0x03000000u);
  CHECK_EQ(l.mclk.mpll_ss1, 0xFC000000u);
  CHECK_EQ(l.mclk_value, 150000);
  CHECK_EQ(l.vddc.value, 900);
  CHECK_EQ(l.vddc.index, 2);
  CHECK_EQ(l.std_vddc.value, 900);   // no CAC table: the VDDC itself
  CHECK_EQ(l.std_vddc.index, 2);
  CHECK_EQ(l.vddci.value, 900);
  CHECK_EQ(l.vddci.index, 1);
  CHECK_EQ(l.mvdd.value, 0);   // no MVDD control
  CHECK_EQ(l.max_powered_up_cu, 0);

  // Strobe mode GDDR5 at 400 MHz with stutter: index (40000 - 10000) / 2500 = 12 >= MISC7's 4: the DLL from MISC5 bit 1 (on).
  const SiPowerLevel strobe{30000, 40000, 900, 900, 0};
  CHECK(si_convert_level(f, ctx, strobe, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(l.strobe_mode, 0x10 | 12);
  CHECK_EQ(l.mc_flags, 0x08);   // stutter; EDC only above 40000
  CHECK_EQ(l.mclk.mclk_pwrmgt_cntl, 0x00030000u | 0x11u | 0x300u);
  ctx.uvd_active = true;
  CHECK(si_convert_level(f, ctx, strobe, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(l.mc_flags, 0);   // no stutter while UVD runs
  ctx.uvd_active = false;
  ctx.active_crtcs = 3;
  CHECK(si_convert_level(f, ctx, strobe, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(l.mc_flags, 0);
  ctx.active_crtcs = 1;

  // DDR3: the DQ word unchanged, the DLL from MISC5, no EDC.
  SiDpmFacts ddr3 = tahiti();
  ddr3.memory = DpmMemoryType::Ddr3;
  CHECK(si_convert_level(ddr3, ctx, pl, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(l.mclk.mpll_dq_func_cntl, 0xFFFFFFFFu);
  CHECK_EQ(l.mc_flags, 0);
  CHECK_EQ(l.mclk.mclk_pwrmgt_cntl & 0x300u, 0x300u);

  // Engine spread: vco = 30000 * 4; clk_s = 2700 * 5 / (2 * 30) = 225; clk_v = 4 * 50 * 1456355 / (225 * 10000) = 129.
  f.options.sclk_spread = true;
  bios.engine_ss = true;
  CHECK(si_convert_level(f, ctx, pl, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(bios.last_vco, 120000);
  CHECK_EQ(l.sclk.spread, (0x0000F00Eu & ~0xFFF1u) | (225u << 4) | 1u);
  CHECK_EQ(l.sclk.spread_2, 0xFC000000u | 129u);
  // Memory spread: nominal = 150000 * 4 = 600000; t = (600000 / 2700)^2 = 222^2 = 49284; clks = 2700 * 5 / 40 = 337;
  // clkv = ((131 * 100 * 40 / 100) * 49284) / 600000 = 5240 * 49284 / 600000 = 430.
  f.options.mclk_spread = true;
  bios.memory_ss = true;
  CHECK(si_convert_level(f, ctx, pl, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(bios.last_nominal, 600000);
  CHECK_EQ(l.mclk.mpll_ss1, 0xFC000000u | 430u);
  CHECK_EQ(l.mclk.mpll_ss2, 0xFFFFF000u | 337u);
  CHECK(si_convert_level(ddr3, ctx, pl, bios, &l) == SiDpmStatus::Ok);   // DDR3 without the spread option: words unchanged
  CHECK_EQ(l.mclk.mpll_ss1, 0xFC000000u);
  ddr3.options.mclk_spread = true;
  CHECK(si_convert_level(ddr3, ctx, pl, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(bios.last_nominal, 300000);
  // Spread failures.
  bios.memory_spread_value.rate = 0;
  CHECK(si_convert_level(f, ctx, pl, bios, &l) == SiDpmStatus::BadSpread);
  bios.memory_spread_value.rate = 60000;   // clks = 13500 / 60000 = 0
  CHECK(si_convert_level(f, ctx, pl, bios, &l) == SiDpmStatus::BadSpread);
  bios.memory_spread_value = CiSpread{1, 0xFFFF};   // clks = 13500 > 12 bits
  CHECK(si_convert_level(f, ctx, pl, bios, &l) == SiDpmStatus::DoesNotFit);
  bios.memory_spread_value = CiSpread{40, 100};
  bios.engine_spread_value.rate = 0;
  CHECK(si_convert_level(f, ctx, pl, bios, &l) == SiDpmStatus::BadSpread);
  bios.engine_spread_value.rate = 30;
  SiDpmFacts noref = f;
  noref.mpll_reference_10khz = 0;
  CHECK(si_convert_level(noref, ctx, pl, bios, &l) == SiDpmStatus::BadClock);
  noref = f;
  noref.spll_reference_10khz = 0;
  CHECK(si_convert_level(noref, ctx, pl, bios, &l) == SiDpmStatus::BadClock);

  // MVDD: 1350 at or below 300 MHz, 1500 above.
  SiDpmFacts mvdd = tahiti();
  mvdd.options.mvdd_control = true;
  CHECK(si_convert_level(mvdd, ctx, SiPowerLevel{30000, 30000, 900, 900, 0}, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(l.mvdd.value, 1350);
  CHECK_EQ(l.mvdd.index, 0);
  CHECK(si_convert_level(mvdd, ctx, SiPowerLevel{30000, 30001, 900, 900, 0}, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(l.mvdd.value, 1500);
  CHECK_EQ(l.mvdd.index, 1);

  // Standard VDDC, old CAC format: the leakage entry at the VDDC index.
  SiDpmFacts cac = tahiti();
  cac.powerplay.cac_count = 3;
  cac.powerplay.cac[0].vddc = 801, cac.powerplay.cac[1].vddc = 802, cac.powerplay.cac[2].vddc = 803;
  cac.powerplay.cac[0].vddc1 = 901, cac.powerplay.cac[1].vddc1 = 902, cac.powerplay.cac[2].vddc1 = 903;
  CHECK(si_convert_level(cac, ctx, SiPowerLevel{30000, 15000, 850, 900, 0}, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(l.std_vddc.value, 802);   // VDDC index 1
  CHECK_EQ(l.std_vddc.index, 1);
  CHECK(si_convert_level(cac, ctx, SiPowerLevel{30000, 15000, 1000, 900, 0}, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(l.std_vddc.value, 1000);   // index 4 past the leakage table: the VDDC itself
  // New CAC voltage: the VDDC found in the VDDC-on-sclk table (850 at index 0; 900 not there, so the first entry above, 950 at index 1).
  cac.powerplay.platform_caps |= pplib::ATOM_PP_PLATFORM_CAP_NEW_CAC_VOLTAGE;
  cac.powerplay.cac_three_voltages = true;
  CHECK(si_convert_level(cac, ctx, SiPowerLevel{30000, 15000, 850, 900, 0}, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(l.std_vddc.value, 901);
  CHECK(si_convert_level(cac, ctx, SiPowerLevel{30000, 15000, 900, 900, 0}, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(l.std_vddc.value, 902);
  CHECK(si_convert_level(cac, ctx, SiPowerLevel{30000, 15000, 1150, 900, 0}, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(l.std_vddc.value, 903);   // index 3 past the 3 leakage entries: the last
  CHECK(si_convert_level(cac, ctx, SiPowerLevel{30000, 15000, 1200, 900, 0}, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(l.std_vddc.value, 1200);   // above every VDDC-on-sclk entry: the VDDC
  cac.powerplay.vddc_on_sclk.count = 0;
  CHECK(si_convert_level(cac, ctx, SiPowerLevel{30000, 15000, 850, 900, 0}, bios, &l) == SiDpmStatus::NoLevels);

  // Phase shedding: the first limit covering voltage and both clocks, the count when none does.
  SiDpmFacts phase = tahiti();
  phase.options.phase_shed_control = true;
  phase.powerplay.phase_count = 2;
  phase.powerplay.phase[0] = CiPhaseShedding{900, 50000, 100000};
  phase.powerplay.phase[1] = CiPhaseShedding{1100, 100000, 150000};
  CHECK(si_convert_level(phase, ctx, SiPowerLevel{30000, 100000, 900, 900, 0}, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(l.vddc.phase_settings, 0);
  CHECK(si_convert_level(phase, ctx, SiPowerLevel{30000, 100001, 900, 900, 0}, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(l.vddc.phase_settings, 1);
  CHECK(si_convert_level(phase, ctx, SiPowerLevel{30000, 150001, 900, 900, 0}, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(l.vddc.phase_settings, 2);
  CHECK_EQ(l.std_vddc.phase_settings, 0);

  // Forced PCIe generation, max CU.
  SiDpmFacts forced = tahiti();
  forced.options.forced_pcie_gen = 0;
  forced.max_cu = 8;
  CHECK(si_convert_level(forced, ctx, pl, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(l.gen2pcie, 0);
  CHECK_EQ(l.max_powered_up_cu, 8);

  // Failures: each BIOS service, a voltage above its table, fields beyond their widths.
  const SiDpmFacts plain = tahiti();
  FakeBios b2;
  b2.fail_engine_at = 0;
  CHECK(si_convert_level(plain, ctx, pl, b2, &l) == SiDpmStatus::NoDivider);
  b2 = FakeBios();
  b2.fail_memory_at = 0;
  CHECK(si_convert_level(plain, ctx, pl, b2, &l) == SiDpmStatus::NoDivider);
  b2 = FakeBios();
  b2.post_div = 0;
  CHECK(si_convert_level(plain, ctx, pl, b2, &l) == SiDpmStatus::NoDivider);
  b2.post_div = 128;
  CHECK(si_convert_level(plain, ctx, pl, b2, &l) == SiDpmStatus::DoesNotFit);
  b2 = FakeBios();
  b2.ref_div = 64;
  CHECK(si_convert_level(plain, ctx, pl, b2, &l) == SiDpmStatus::DoesNotFit);
  b2 = FakeBios();
  b2.ref_div = 0, b2.post_div = 127;   // fbdiv = 150000 * 1 * 127 * 16384 / 2700 > 26 bits
  CHECK(si_convert_level(plain, ctx, SiPowerLevel{150000, 150000, 900, 900, 0}, b2, &l) == SiDpmStatus::DoesNotFit);
  const CiMemoryPll good = FakeBios().pll;
  for (int field = 0; field < 7; ++field) {
    b2 = FakeBios();
    b2.pll = good;
    switch (field) {
      case 0: b2.pll.bwcntl = 0x100; break;
      case 1: b2.pll.clkf = 0x1000; break;
      case 2: b2.pll.clkfrac = 0x1000; break;
      case 3: b2.pll.vco_mode = 4; break;
      case 4: b2.pll.post_div = 8; break;
      case 5: b2.pll.yclk_sel = 2; break;
      default: b2.pll.dll_speed = 0x20; break;
    }
    CHECK(si_convert_level(plain, ctx, pl, b2, &l) == SiDpmStatus::DoesNotFit);
  }
  CHECK(si_convert_level(plain, ctx, SiPowerLevel{30000, 15000, 1201, 900, 0}, bios, &l) == SiDpmStatus::BadVoltage);
  CHECK(si_convert_level(plain, ctx, SiPowerLevel{30000, 15000, 900, 1051, 0}, bios, &l) == SiDpmStatus::BadVoltage);
  CHECK(si_convert_level(plain, ctx, SiPowerLevel{30000, 0, 900, 900, 0}, bios, &l) == SiDpmStatus::BadClock);
  SiDpmFacts novddci = tahiti();
  novddci.options.vddci_control = false;
  CHECK(si_convert_level(novddci, ctx, SiPowerLevel{30000, 15000, 900, 1051, 0}, bios, &l) == SiDpmStatus::Ok);
  CHECK_EQ(l.vddci.value, 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------------

void test_encode_level() {
  SiSmcLevel l;
  l.ac_index = 3, l.display_watermark = 1, l.gen2pcie = 1, l.strobe_mode = 0x1C, l.mc_flags = 0x0B;
  l.at = 0x11223344, l.bsp = 0x55667788;
  l.sclk = SpllWords{0x01010101, 0x02020202, 0x03030303, 0x04040404, 0x05050505, 0x06060606};
  l.sclk_value = 0x07070707;
  l.mclk = SiMclkWords{0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18};
  l.mclk_value = 0x19;
  l.vddc = SiSmcVoltage{0x0384, 2, 1};
  l.mvdd = SiSmcVoltage{0x05DC, 1, 0};
  l.vddci = SiSmcVoltage{0x03E8, 3, 0};
  l.std_vddc = SiSmcVoltage{0x0385, 2, 0};
  l.state_flags = 0x40, l.arb_refresh_state = 4;
  l.sq_throttle = 0xAABBCCDD, l.sq_throttle_2 = 0x01020304, l.max_powered_up_cu = 10;
  l.dpm2 = SiDpm2Level{9, 10, 5, 20, 0x1234};
  uint8_t b[kSiLevelBytes];
  memset(b, 0xEE, sizeof(b));
  CHECK(si_encode_level(l, ByteView(b)) == SiDpmStatus::Ok);
  CHECK_EQ(b[hl::kACIndex], 3);
  CHECK_EQ(b[hl::kDisplayWatermark], 1);
  CHECK_EQ(b[hl::kGen2PCIE], 1);
  CHECK_EQ(b[hl::kUVDWatermark], 0);
  CHECK_EQ(b[hl::kVCEWatermark], 0);
  CHECK_EQ(b[hl::kStrobeMode], 0x1C);
  CHECK_EQ(b[hl::kMcFlags], 0x0B);
  CHECK_EQ(b[hl::kPadding], 0);
  CHECK_EQ(be32(b, hl::kAT), 0x11223344);
  CHECK_EQ(be32(b, hl::kBSP), 0x55667788);
  for (uint32_t i = 0; i < 7; ++i) CHECK_EQ(be32(b, hl::kSclk + 4 * i), 0x01010101u * (i + 1));
  for (uint32_t i = 0; i < 10; ++i) CHECK_EQ(be32(b, hl::kMclk + 4 * i), 0x10 + i);
  CHECK_EQ(be16(b, hl::kVddc), 0x0384);
  CHECK_EQ(b[hl::kVddc + 2], 2);
  CHECK_EQ(b[hl::kVddc + 3], 1);
  CHECK_EQ(be16(b, hl::kMvdd), 0x05DC);
  CHECK_EQ(b[hl::kMvdd + 2], 1);
  CHECK_EQ(be16(b, hl::kVddci), 0x03E8);
  CHECK_EQ(b[hl::kVddci + 2], 3);
  CHECK_EQ(be16(b, hl::kStd_vddc), 0x0385);
  CHECK_EQ(b[hl::kHysteresisUp], 0);
  CHECK_EQ(b[hl::kHysteresisDown], 0);
  CHECK_EQ(b[hl::kStateFlags], 0x40);
  CHECK_EQ(b[hl::kArbRefreshState], 4);
  CHECK_EQ(be32(b, hl::kSQPowerThrottle), 0xAABBCCDD);
  CHECK_EQ(be32(b, hl::kSQPowerThrottle_2), 0x01020304);
  CHECK_EQ(be32(b, hl::kMaxPoweredUpCU), 10);
  CHECK_EQ(be32(b, hl::kHigh_temp_vddc), 0);
  CHECK_EQ(be32(b, hl::kLow_temp_vddc), 0);
  CHECK_EQ(be32(b, hl::kReserved), 0);
  CHECK_EQ(be32(b, hl::kReserved + 4), 0);
  CHECK_EQ(b[hl::kDpm2 + 0], 9);    // MaxPS
  CHECK_EQ(b[hl::kDpm2 + 5], 10);   // NearTDPDec
  CHECK_EQ(b[hl::kDpm2 + 6], 5);
  CHECK_EQ(b[hl::kDpm2 + 7], 20);
  CHECK_EQ(be16(b, hl::kDpm2 + 0xA), 0x1234);
  CHECK(si_encode_level(l, ByteView(b, kSiLevelBytes - 1)) == SiDpmStatus::BadBuffer);
  // States.
  SiSmcState s;
  s.flags = 0x03;
  s.level_count = 2;
  s.levels[0] = l;
  s.levels[1] = l;
  s.levels[1].ac_index = 4;
  CHECK_EQ(si_state_bytes(2), 300);
  Bytes out(300, 0xEE);
  CHECK(si_encode_state(s, ByteView(out.data(), out.size())) == SiDpmStatus::Ok);
  CHECK_EQ(out[0], 0x03);
  CHECK_EQ(out[1], 2);
  CHECK_EQ(out[2], 0);
  CHECK_EQ(out[3], 0);
  CHECK_EQ(out[4 + 148 + hl::kACIndex], 4);
  CHECK(si_encode_state(s, ByteView(out.data(), 299)) == SiDpmStatus::BadBuffer);
  s.level_count = 0;
  CHECK(si_encode_state(s, ByteView(out.data(), 4)) == SiDpmStatus::BadState);
  s.level_count = 6;
  CHECK(si_encode_state(s, ByteView(out.data(), out.size())) == SiDpmStatus::BadState);
}

void test_state() {
  SiDpmFacts f = tahiti();
  FakeBios bios;
  SiLevelContext ctx;
  ctx.active_crtcs = 1;
  ctx.dpg_pipe_stutter_control = 1;
  SiPowerState s = state_of({{30000, 15000, 900, 850, 0}, {50000, 40000, 950, 900, 1}, {80000, 120000, 1100, 1000, 1}});
  s.dc_compatible = true;
  SiSmcState out;
  uint32_t threshold = 0;
  CHECK(si_convert_state(f, ctx, s, bios, &out, &threshold) == SiDpmStatus::Ok);
  CHECK_EQ(out.level_count, 3);
  CHECK_EQ(out.flags, kSiSwStateFlagDc);
  CHECK_EQ(threshold, 80000 / 512);
  for (uint32_t i = 0; i < 3; ++i) {
    CHECK_EQ(out.levels[i].ac_index, 3 + i);
    CHECK_EQ(out.levels[i].arb_refresh_state, 3 + i);
    CHECK_EQ(out.levels[i].bsp, i == 2 ? f.psp : f.dsp);
    CHECK_EQ(out.levels[i].display_watermark, i < 2 ? 0 : 1);
    CHECK_EQ(out.levels[i].state_flags, i == 0 ? kSiStateFlagDeepSleepBypass : 0);
    CHECK_EQ(out.levels[i].sclk_value, s.levels[i].sclk_10khz);
    CHECK_EQ(out.levels[i].sq_throttle, kSiSqThrottleOff);
  }
  CHECK_EQ(out.levels[1].mc_flags, kMcFlagStutter);   // 40000 with one display and stutter on
  // aT: pair 0 gives level 0's CG_R (bsp) and level 1's CG_L (bsp, not the last pair); pair 1 level 1's CG_R and level 2's CG_L (pbsp).
  const AtResult at0 = pair_thresholds(0, 30000, 50000);
  const AtResult at1 = pair_thresholds(1, 50000, 80000);
  CHECK(at0.calculated && at1.calculated);
  CHECK_EQ(out.levels[0].at, at0.tl * 0x10 / 20000);
  CHECK_EQ(out.levels[1].at, (at1.tl * 0x10 / 20000) | ((at0.th * 0x10 / 20000) << 16));
  CHECK_EQ(out.levels[2].at, 0xFFFFu | ((at1.th * 0x40 / 20000) << 16));
  // Power containment: watermark high from the top clock.
  f.options.power_containment = true;
  CHECK(si_convert_state(f, ctx, s, bios, &out, &threshold) == SiDpmStatus::Ok);
  CHECK_EQ(out.levels[0].display_watermark, 0);
  CHECK_EQ(out.levels[1].display_watermark, 0);
  CHECK_EQ(out.levels[2].display_watermark, 1);
  // No dynamic AC timing: slot 0; no deep sleep: no flags.
  f.options.dynamic_ac_timing = false;
  f.options.sclk_deep_sleep = false;
  CHECK(si_convert_state(f, ctx, s, bios, &out, &threshold) == SiDpmStatus::Ok);
  for (uint32_t i = 0; i < 3; ++i) CHECK_EQ(out.levels[i].ac_index, 0);
  CHECK_EQ(out.levels[0].state_flags, 0);
  // Video: no stutter on any level, the UVD flag only with the SMU handshake.
  SiPowerState video = s;
  video.vclk_10khz = 53300;
  video.dclk_10khz = 40000;
  video.dc_compatible = false;
  CHECK(si_convert_state(f, ctx, video, bios, &out, &threshold) == SiDpmStatus::Ok);
  CHECK_EQ(out.flags, 0);
  CHECK_EQ(out.levels[1].mc_flags, 0);
  f.options.smu_uvd_handshake = true;
  CHECK(si_convert_state(f, ctx, video, bios, &out, &threshold) == SiDpmStatus::Ok);
  CHECK_EQ(out.flags, kSiSwStateFlagUvd);
  video.dclk_10khz = 0;   // one video clock alone does not count as UVD running
  CHECK(si_convert_state(f, ctx, video, bios, &out, &threshold) == SiDpmStatus::Ok);
  CHECK_EQ(out.flags, 0);
  CHECK_EQ(out.levels[1].mc_flags, kMcFlagStutter);
  // One level: aT = CG_R 0xFFFF.
  const SiPowerState one = state_of({{30000, 15000, 900, 850, 0}});
  CHECK(si_convert_state(f, ctx, one, bios, &out, &threshold) == SiDpmStatus::Ok);
  CHECK_EQ(out.levels[0].at, 0xFFFF);
  CHECK_EQ(out.levels[0].bsp, f.psp);
  // The 4.6 / 4.7 values.
  SiLevelClocks clocks[kSiMaxPerformanceLevels];
  CHECK(si_convert_state(f, ctx, s, bios, &out, &threshold) == SiDpmStatus::Ok);
  si_level_clocks(out, clocks);
  CHECK_EQ(clocks[2].sclk_10khz, 80000);
  CHECK_EQ(clocks[2].std_vddc_mv, 1100);
  const SiDpm2Level dpm2[3] = {{1, 2, 3, 4, 5}, {6, 7, 8, 9, 10}, {11, 12, 13, 14, 15}};
  const SiSqThrottle sq[3] = {{1, 2}, {3, 4}, {5, 6}};
  si_apply_level_values(&out, dpm2, sq);
  CHECK_EQ(out.levels[2].dpm2.max_ps, 11);
  CHECK_EQ(out.levels[1].sq_throttle_2, 4);
  si_apply_level_values(&out, ArrayView<const SiDpm2Level>(dpm2, 2), sq);   // too short: nothing changes
  CHECK_EQ(out.levels[2].dpm2.max_ps, 11);
  // Failures: a level failing stops the state; refusals.
  FakeBios b2;
  b2.fail_engine_at = 2;
  CHECK(si_convert_state(f, ctx, s, b2, &out, &threshold) == SiDpmStatus::NoDivider);
  CHECK(si_convert_state(f, ctx, SiPowerState(), bios, &out, &threshold) == SiDpmStatus::BadState);
  SiDpmFacts ci = tahiti();
  ci.chip = Chip::Hawaii;
  CHECK(si_convert_state(ci, ctx, s, bios, &out, &threshold) == SiDpmStatus::NotGfx6);
}

void test_arbiter_spll() {
  const SiDpmFacts f = tahiti();
  FakeBios bios;
  SiArbSet set;
  // refresh = ((30000 * 10) * 16 / 4096 - 32) / 64 = (1171 - 32) / 64 = 17.
  CHECK(si_arbiter_set(f, 30000, 15000, bios, &set) == SiDpmStatus::Ok);
  CHECK_EQ(set.refresh_rate, 17);
  CHECK_EQ(set.dram_timing, 0xA0000000u | 30000);
  CHECK_EQ(set.dram_timing2, 0xB0000000u | 15000);
  CHECK_EQ(set.burst_time, 0x05);
  uint8_t b[kSiArbSetBytes];
  memset(b, 0xEE, sizeof(b));
  CHECK(si_encode_arbiter_set(set, ByteView(b)) == SiDpmStatus::Ok);
  CHECK_EQ(be32(b, 0), 0xA0000000u | 30000);
  CHECK_EQ(be32(b, 4), 0xB0000000u | 15000);
  CHECK_EQ(b[8], 17);
  CHECK_EQ(b[9], 5);
  CHECK_EQ(b[10], 0);
  CHECK_EQ(b[11], 0);
  CHECK(si_encode_arbiter_set(set, ByteView(b, 11)) == SiDpmStatus::BadBuffer);
  CHECK_EQ(si_arbiter_set_address(0x1000, 3), 0x1000 + 4 + 36);
  CHECK_EQ(si_arbiter_index_word(0x0A123456u), 0x0B123456u);
  bios.fail_arbiter_at = 1;
  CHECK(si_arbiter_set(f, 30000, 15000, bios, &set) == SiDpmStatus::NoArbiterTiming);
  CHECK(si_arbiter_set(f, 1, 15000, bios, &set) == SiDpmStatus::NoArbiterTiming);   // refresh below 0

  // The SPLL table: 256 entries for 0, 512, ..., with the engine spread.
  SiDpmFacts ss = tahiti();
  ss.options.sclk_spread = true;
  FakeBios sb;
  sb.engine_ss = true;
  sb.ref_div = 0;
  sb.post_div = 2;
  Bytes table(kSiSpllTableBytes, 0xEE);
  CHECK(si_build_spll_table(ss, sb, ByteView(table.data(), table.size())) == SiDpmStatus::Ok);
  CHECK_EQ(sb.engine_calls, 256);
  for (uint32_t i = 0; i < kSpllTableEntries; ++i) {
    const uint32_t sclk = i * kSpllTableStep;
    const uint64_t fbdiv = uint64_t{sclk} * 1 * 2 * 16384 / 2700;
    const uint32_t clk_s = 2700 * 5 / 30;
    const uint64_t clk_v = 4 * 50 * fbdiv / (uint64_t{clk_s} * 10000);
    CHECK_EQ(be32(table.data(), i * 4), ((fbdiv & ~0x1FFFull) >> 1) | (2u << 25));
    CHECK_EQ(be32(table.data(), 1024 + i * 4), (clk_v >> 6) | (uint64_t{clk_s} << 20));
  }
  CHECK_EQ(be32(table.data(), 0), 2u << 25);   // entry 0: fbdiv 0
  // A failure anywhere leaves the buffer untouched.
  for (int at : {0, 100, 255}) {
    FakeBios fb;
    fb.fail_engine_at = at;
    Bytes t2(kSiSpllTableBytes, 0xEE);
    CHECK(si_build_spll_table(ss, fb, ByteView(t2.data(), t2.size())) == SiDpmStatus::NoDivider);
    CHECK(t2 == Bytes(kSiSpllTableBytes, 0xEE));
  }
  FakeBios wide;
  wide.post_div = 127;
  wide.ref_div = 0;   // fbdiv of the top entry = 130560 * 127 * 16384 / 2700 > 26 bits
  CHECK(si_build_spll_table(f, wide, ByteView(table.data(), table.size())) == SiDpmStatus::DoesNotFit);
  CHECK(si_build_spll_table(f, bios, ByteView(table.data(), table.size() - 1)) == SiDpmStatus::BadBuffer);
}

void test_states() {
  SiDpmFacts f = tahiti();
  f.options.mvdd_control = true;
  FakeBios bios;
  SiSmcState init;
  CHECK(si_initial_state(f, &init) == SiDpmStatus::Ok);
  CHECK_EQ(init.level_count, 1);
  CHECK_EQ(init.flags, kSiSwStateFlagDc);
  const SiSmcLevel& l = init.levels[0];
  CHECK_EQ(l.sclk.func_cntl, 0xFFFFFFFFu);    // exactly as read
  CHECK_EQ(l.sclk.func_cntl_2, 0xF0000E00u);
  CHECK_EQ(l.sclk.spread_2, 0xFC000000u);
  CHECK_EQ(l.mclk.mclk_pwrmgt_cntl, 0x00030000u);
  CHECK_EQ(l.mclk.mpll_ss2, 0xFFFFF000u);
  CHECK_EQ(l.sclk_value, 30000);
  CHECK_EQ(l.mclk_value, 15000);
  CHECK_EQ(l.arb_refresh_state, 0);
  CHECK_EQ(l.ac_index, 0);
  CHECK_EQ(l.vddc.value, 900);
  CHECK_EQ(l.vddc.index, 2);
  CHECK_EQ(l.std_vddc.value, 900);
  CHECK_EQ(l.vddci.value, 900);
  CHECK_EQ(l.mvdd.value, 1500);   // the BIOS boot MVDD
  CHECK_EQ(l.mvdd.index, 1);
  CHECK_EQ(l.at, 0xFFFF);
  CHECK_EQ(l.bsp, f.dsp);
  CHECK_EQ(l.gen2pcie, 0);
  CHECK_EQ(l.strobe_mode, 0x10 | 2);   // 15000: (15000 - 10000) / 2500
  CHECK_EQ(l.mc_flags, 0);              // not above the EDC threshold
  CHECK_EQ(l.sq_throttle, 0x3FFF3FFFu);
  CHECK_EQ(l.sq_throttle_2, 0x7BFF3FFFu);
  CHECK_EQ(l.dpm2.max_ps, 0);
  SiDpmFacts fast = f;
  fast.boot.levels[0].mclk_10khz = 40001;
  fast.boot_pcie_gen = 1;
  CHECK(si_initial_state(fast, &init) == SiDpmStatus::Ok);
  CHECK_EQ(init.levels[0].mc_flags, 0x03);
  CHECK_EQ(init.levels[0].gen2pcie, 1);
  SiDpmFacts nb = f;
  nb.boot.level_count = 0;
  CHECK(si_initial_state(nb, &init) == SiDpmStatus::BadState);
  CHECK(si_initial_state(f, &init) == SiDpmStatus::Ok);

  // ACPI: no BIOS ACPI level: the lowest VDDC of the table, gen 1, MVDD for 0, the DLL / mux changes.
  SiSmcState acpi;
  CHECK(si_acpi_state(f, init, &acpi) == SiDpmStatus::Ok);
  const SiSmcLevel& a = acpi.levels[0];
  CHECK_EQ(acpi.flags, 0);
  CHECK_EQ(a.vddc.value, 850);
  CHECK_EQ(a.vddc.index, 1);
  CHECK_EQ(a.gen2pcie, 0);
  CHECK_EQ(a.mclk.mclk_pwrmgt_cntl, 0x00030000u);   // resets set, PDNB clear
  CHECK_EQ(a.mclk.dll_cntl, 0);                     // bypasses cleared
  CHECK_EQ(a.sclk.func_cntl_2, 0xF0000E04u);         // SCLK_MUX_SEL 4
  CHECK_EQ(a.sclk.spread, 0x0000F00Eu);              // as read
  CHECK_EQ(a.sclk_value, 0);
  CHECK_EQ(a.mclk_value, 0);
  CHECK_EQ(a.mvdd.value, 1350);
  CHECK_EQ(a.vddci.value, 900);   // the initial state's
  // With a BIOS ACPI level.
  SiDpmFacts bios_acpi = f;
  bios_acpi.acpi_vddc_mv = 1000;
  bios_acpi.acpi_vddci_mv = 1000;
  bios_acpi.acpi_pcie_gen = 1;
  bios_acpi.options.phase_shed_control = true;
  bios_acpi.powerplay.phase_count = 1;
  bios_acpi.powerplay.phase[0] = CiPhaseShedding{900, 1, 1};
  CHECK(si_acpi_state(bios_acpi, init, &acpi) == SiDpmStatus::Ok);
  CHECK_EQ(acpi.levels[0].vddc.value, 1000);
  CHECK_EQ(acpi.levels[0].gen2pcie, 1);
  CHECK_EQ(acpi.levels[0].vddci.value, 1000);
  CHECK_EQ(acpi.levels[0].vddc.phase_settings, 1);   // 1000 mV above the only limit
  SiSmcState two = init;
  two.level_count = 2;
  CHECK(si_acpi_state(f, two, &acpi) == SiDpmStatus::BadState);

  // ULV.
  SiDpmFacts u = f;
  u.ulv_present = true;
  u.ulv = SiPowerLevel{30000, 15000, 850, 850, 0};
  u.ulv_one_lane = true;
  SiLevelContext ctx;
  SiSmcState ulv;
  CHECK(si_ulv_state(u, ctx, bios, &ulv) == SiDpmStatus::Ok);
  CHECK_EQ(ulv.level_count, 1);
  CHECK_EQ(ulv.flags, kSiSwStateFlagPcieX1 | kSiSwStateFlagDc);
  CHECK_EQ(ulv.levels[0].arb_refresh_state, kSiArbUlv);
  CHECK_EQ(ulv.levels[0].ac_index, 1);
  CHECK_EQ(ulv.levels[0].state_flags, kSiStateFlagDeepSleepBypass);
  CHECK_EQ(ulv.levels[0].std_vddc.value, 850);
  CHECK_EQ(ulv.levels[0].std_vddc.index, ulv.levels[0].vddc.index);
  SiPowerState st1 = state_of({{30000, 15000, 900, 900, 0}, {50000, 40000, 900, 900, 0}});
  // The display clock's dependency: the first entry at or above it (0 -> 0 mV, 1 -> 720, 36001 -> 810, 54001 -> 900), none past 72000.
  CHECK(si_ulv_compatible(u, st1, 0));
  CHECK(si_ulv_compatible(u, st1, 1));
  CHECK(si_ulv_compatible(u, st1, 54000));
  CHECK(!si_ulv_compatible(u, st1, 54001));
  CHECK(si_ulv_compatible(u, st1, 72001));
  u.ulv.vddc_mv = 900;
  CHECK(si_ulv_compatible(u, st1, 72000));
  st1.levels[0].mclk_10khz = 15001;
  CHECK(!si_ulv_compatible(u, st1, 1));
  st1.levels[0].mclk_10khz = 15000;
  st1.vclk_10khz = 1;
  CHECK(!si_ulv_compatible(u, st1, 1));
  CHECK(!si_ulv_compatible(u, SiPowerState(), 1));
}

void test_table() {
  SiDpmFacts f = tahiti();
  f.options.mvdd_control = true;
  f.options.phase_shed_control = true;
  f.phase = table_of({1, 2}, 0x8000);
  f.phase.phase_delay = 7;
  f.powerplay.phase_count = 1;
  f.powerplay.phase[0] = CiPhaseShedding{1100, 100000, 150000};
  f.powerplay.platform_caps = pplib::ATOM_PP_PLATFORM_CAP_HARDWAREDC | pplib::ATOM_PP_PLATFORM_CAP_REGULATOR_HOT |
                              pplib::ATOM_PP_PLATFORM_CAP_STEPVDDC | pplib::ATOM_PP_PLATFORM_CAP_REVERT_GPIO5_POLARITY |
                              pplib::ATOM_PP_PLATFORM_CAP_VRHOT_GPIO_CONFIGURABLE;
  f.backbias_response_time = 0x1234;
  FakeBios bios;
  SiLevelContext ctx;
  SiStateTable t;
  CHECK(si_build_state_table(f, ctx, bios, &t) == SiDpmStatus::Ok);
  CHECK_EQ(t.thermal_protect_type, 0);
  CHECK_EQ(t.system_flags, 0x01 | 0x10 | 0x02 | 0x04 | 0x40);
  CHECK_EQ(t.extra_flags, 0x02);
  CHECK_EQ(t.max_vddc_index, 7);   // the first VDDC at or above 1150
  // SMIO: the patterns of VDDC (i + 1) << 4, VDDCI, MVDD and phase ORed per slot.
  CHECK_EQ(t.low_smio[0], 0x10u);
  CHECK_EQ(t.low_smio[1], 0x20u);
  CHECK_EQ(t.low_smio[5], 0x60u);
  CHECK_EQ(t.low_smio[8], 0x90u);
  CHECK_EQ(t.voltage_mask[0], 0x00F0);
  CHECK_EQ(t.voltage_mask[1], 0x1000);
  CHECK_EQ(t.voltage_mask[2], 0x0700);
  CHECK_EQ(t.phase_mask[3], 0x8000);
  CHECK_EQ(t.soft_count, 2);
  CHECK_EQ(t.soft[0].offset, si_soft::kPhaseSheddingDelay);
  CHECK_EQ(t.soft[0].value, 7);
  CHECK_EQ(t.soft[1].offset, si_soft::kVrHotGpio);
  CHECK_EQ(t.soft[1].value, 0x1234);
  CHECK(!t.ulv_used);
  CHECK_EQ(t.register_count, 0);
  CHECK_EQ(t.ulv.levels[0].sclk_value, t.initial.levels[0].sclk_value);
  CHECK_EQ(t.driver.level_count, 1);
  CHECK_EQ(t.arb_initial.dram_timing, 0xA0000000u | 30000);
  CHECK_EQ(bios.last_arb_mclk, 15000);
  // The Pitcairn boards 0x6818 / 0x6819 get no regulator-hot flag; SVI2 has no SMIO patterns but the GPIO ids.
  SiDpmFacts p = f;
  p.device_id = 0x6819;
  p.options.svi2 = true;
  p.svc_gpio_id = 3;
  p.svd_gpio_id = 4;
  p.powerplay.platform_caps = pplib::ATOM_PP_PLATFORM_CAP_REGULATOR_HOT;
  p.memory = DpmMemoryType::Ddr3;
  p.thermal_protect = SiThermalProtect::None;
  SiStateTable t2;
  CHECK(si_build_state_table(p, ctx, bios, &t2) == SiDpmStatus::Ok);
  CHECK_EQ(t2.system_flags, 0);
  CHECK_EQ(t2.thermal_protect_type, 0xFF);
  CHECK_EQ(t2.low_smio[0], 0);
  CHECK_EQ(t2.voltage_mask[0], 0);
  CHECK_EQ(t2.soft_count, 3);
  CHECK_EQ(t2.soft[0].offset, si_soft::kSviReworkGpioIdSvc);
  CHECK_EQ(t2.soft[0].value, 3);
  CHECK_EQ(t2.soft[1].offset, si_soft::kSviReworkGpioIdSvd);
  CHECK_EQ(t2.soft[1].value, 4);
  CHECK_EQ(t2.soft[2].offset, si_soft::kSviReworkPlatType);
  CHECK_EQ(t2.soft[2].value, 2);
  // ULV allowed: its state, arbiter set 2, the soft registers and CG_ULV_*.
  SiDpmFacts u = tahiti();
  u.options.ulv = true;
  u.ulv_present = true;
  u.ulv = SiPowerLevel{20000, 15000, 850, 850, 0};
  u.pcie_lanes = 8;
  CHECK(si_build_state_table(u, ctx, bios, &t2) == SiDpmStatus::Ok);
  CHECK(t2.ulv_used);
  CHECK_EQ(t2.ulv.levels[0].arb_refresh_state, kSiArbUlv);
  CHECK_EQ(t2.arb_ulv.dram_timing, 0xA0000000u | 20000);
  CHECK_EQ(t2.register_count, 2);
  CHECK_EQ(t2.registers[0].offset, 0x878);
  CHECK_EQ(t2.registers[0].value, 0x1F007550);
  CHECK_EQ(t2.registers[1].offset, 0x87C);
  CHECK_EQ(t2.registers[1].value, 0x00040035);
  CHECK_EQ(t2.soft_count, 2);
  CHECK_EQ(t2.soft[0].offset, si_soft::kUlvVoltChangeDelay);
  CHECK_EQ(t2.soft[0].value, 1687);
  CHECK_EQ(t2.soft[1].offset, si_soft::kNonUlvPcieLinkWidth);
  CHECK_EQ(t2.soft[1].value, 8);
  u.ulv.vddc_mv = 0;   // no ULV VDDC: not used
  CHECK(si_build_state_table(u, ctx, bios, &t2) == SiDpmStatus::Ok);
  CHECK(!t2.ulv_used);
  u.ulv.vddc_mv = 850;
  u.options.ulv = false;   // the drivers' default
  CHECK(si_build_state_table(u, ctx, bios, &t2) == SiDpmStatus::Ok);
  CHECK(!t2.ulv_used);
  // Failures.
  FakeBios fb;
  fb.fail_arbiter_at = 0;
  CHECK(si_build_state_table(f, ctx, fb, &t2) == SiDpmStatus::NoArbiterTiming);
  u.options.ulv = true;
  fb = FakeBios();
  fb.fail_arbiter_at = 1;   // ULV's arbiter set
  CHECK(si_build_state_table(u, ctx, fb, &t2) == SiDpmStatus::NoArbiterTiming);
  fb = FakeBios();
  fb.fail_engine_at = 0;    // ULV's level
  CHECK(si_build_state_table(u, ctx, fb, &t2) == SiDpmStatus::NoDivider);
  SiDpmFacts bad = f;
  bad.vddc.count = 33;
  CHECK(si_build_state_table(bad, ctx, bios, &t2) == SiDpmStatus::BadVoltage);
  bad = f;
  bad.chip = Chip::Kaveri;
  CHECK(si_build_state_table(bad, ctx, bios, &t2) == SiDpmStatus::NotGfx6);

  // The 3012 bytes.
  Bytes b(kSiStateTableBytes, 0xEE);
  CHECK(si_encode_state_table(t, ByteView(b.data(), b.size())) == SiDpmStatus::Ok);
  CHECK_EQ(b[st::kThermalProtectType], 0);
  CHECK_EQ(b[st::kSystemFlags], t.system_flags);
  CHECK_EQ(b[st::kMaxVDDCIndexInPPTable], 7);
  CHECK_EQ(b[st::kExtraFlags], 0x02);
  for (uint32_t i = 0; i < 32; ++i) CHECK_EQ(be32(b.data(), st::kLowSMIO + 4 * i), t.low_smio[i]);
  CHECK_EQ(be32(b.data(), st::kVoltageMaskTable), 0x00F0);
  CHECK_EQ(be32(b.data(), st::kVoltageMaskTable + 4), 0x1000);
  CHECK_EQ(be32(b.data(), st::kVoltageMaskTable + 8), 0x0700);
  CHECK_EQ(be32(b.data(), st::kPhaseMaskTable + 12), 0x8000);
  for (uint32_t i = 0; i < 20; ++i) CHECK_EQ(b[st::kDpm2Params + i], 0);
  CHECK_EQ(b[st::kInitialState], kSiSwStateFlagDc);
  CHECK_EQ(b[st::kInitialState + 1], 1);
  CHECK_EQ(be32(b.data(), st::kInitialState + 4 + hl::kSclk + 0x18), 30000);
  CHECK_EQ(b[st::kACPIState], 0);
  CHECK_EQ(be32(b.data(), st::kACPIState + 4 + hl::kSclk + 0x18), 0);
  CHECK_EQ(b[st::kULVState + 1], 1);
  CHECK_EQ(b[kSiDriverStateOffset + 1], 1);
  CHECK_EQ(be32(b.data(), kSiDriverLevelsOffset + hl::kSclk + 0x18), 30000);
  for (uint32_t i = kSiDriverLevelsOffset + kSiLevelBytes; i < kSiStateTableBytes; ++i) {
    if (b[i] != 0) {
      CHECK_EQ(i, 0);
      break;
    }
  }
  // The encoded single states equal si_encode_state of each.
  for (const auto& [state, at] : {std::pair<const SiSmcState*, uint32_t>{&t.initial, st::kInitialState}, {&t.acpi, st::kACPIState},
                                  {&t.ulv, st::kULVState}}) {
    uint8_t single[kSiSingleStateBytes];
    CHECK(si_encode_state(*state, ByteView(single)) == SiDpmStatus::Ok);
    CHECK(memcmp(single, b.data() + at, sizeof(single)) == 0);
  }
  CHECK(si_encode_state_table(t, ByteView(b.data(), b.size() - 1)) == SiDpmStatus::BadBuffer);
  SiStateTable broken = t;
  broken.acpi.level_count = 2;
  CHECK(si_encode_state_table(broken, ByteView(b.data(), b.size())) == SiDpmStatus::BadState);
  // A driver state of three converted levels.
  SiPowerState s = state_of({{30000, 15000, 900, 850, 0}, {50000, 40000, 950, 900, 1}, {80000, 120000, 1100, 1000, 1}});
  uint32_t threshold;
  CHECK(si_convert_state(f, ctx, s, bios, &t.driver, &threshold) == SiDpmStatus::Ok);
  CHECK(si_encode_state_table(t, ByteView(b.data(), b.size())) == SiDpmStatus::Ok);
  CHECK_EQ(b[kSiDriverStateOffset + 1], 3);
  CHECK_EQ(be32(b.data(), kSiDriverLevelsOffset + 2 * kSiLevelBytes + hl::kSclk + 0x18), 80000);

  // The video BIOS adapter without an interpreter: every service that runs a command table refuses; the spreads find no table.
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  amd_atom::AmdAtomImage image;
  AmdSiAtomSiPmBios atom(nullptr, image, access, 0);
  CiEngineDividers d;
  CiMemoryPll m;
  CiSpread spread;
  CiArbTiming arb;
  CHECK(!atom.engine_dividers(30000, &d));
  CHECK(!atom.memory_pll(30000, false, &m));
  CHECK(!atom.engine_spread(30000, &spread));
  CHECK(!atom.memory_spread(30000, &spread));
  CHECK(!atom.arbiter_timing(30000, 15000, &arb));
}

// Random facts and states through every builder: no sanitizer report, and the invariants hold.
void test_random() {
  std::mt19937 rng(7);
  auto r = [&rng](uint32_t lo, uint32_t hi) { return std::uniform_int_distribution<uint32_t>(lo, hi)(rng); };
  for (int iteration = 0; iteration < 5000; ++iteration) {
    SiDpmFacts f = tahiti();
    f.vddc.count = r(0, 32);
    for (uint32_t i = 0; i < f.vddc.count; ++i) f.vddc.entries[i] = SiVoltageEntry{static_cast<uint16_t>(700 + 20 * i), r(0, 0xFF)};
    f.vddci.count = r(0, 32);
    for (uint32_t i = 0; i < f.vddci.count; ++i) f.vddci.entries[i] = SiVoltageEntry{static_cast<uint16_t>(800 + 15 * i), r(0, 0xFF)};
    f.mvdd.count = r(0, 4);
    for (uint32_t i = 0; i < f.mvdd.count; ++i) f.mvdd.entries[i] = SiVoltageEntry{static_cast<uint16_t>(1300 + 100 * i), 0};
    f.options.mvdd_control = r(0, 1);
    f.options.vddci_control = r(0, 1);
    f.options.phase_shed_control = r(0, 1);
    f.options.sclk_spread = r(0, 1);
    f.options.mclk_spread = r(0, 1);
    f.options.svi2 = r(0, 1);
    f.options.ulv = r(0, 1);
    f.ulv_present = r(0, 1);
    f.ulv = SiPowerLevel{r(0, 50000), r(1, 50000), static_cast<uint16_t>(r(0, 1400)), static_cast<uint16_t>(r(0, 1400)), 0};
    f.powerplay.phase_count = r(0, 16);
    for (uint32_t i = 0; i < f.powerplay.phase_count; ++i) f.powerplay.phase[i] = CiPhaseShedding{static_cast<uint16_t>(r(0, 1400)), r(0, 1u << 20), r(0, 1u << 20)};
    f.powerplay.cac_count = r(0, 16);
    f.powerplay.cac_three_voltages = r(0, 1);
    if (r(0, 1)) f.powerplay.platform_caps |= pplib::ATOM_PP_PLATFORM_CAP_NEW_CAC_VOLTAGE;
    if (r(0, 5) == 0) f.powerplay.vddc_on_sclk.count = 0;
    f.memory = r(0, 1) ? DpmMemoryType::Gddr5 : DpmMemoryType::Ddr3;
    f.boot.levels[0] = SiPowerLevel{r(0, 100000), r(0, 150000), static_cast<uint16_t>(r(0, 1400)), static_cast<uint16_t>(r(0, 1400)), 0};
    f.acpi_vddc_mv = static_cast<uint16_t>(r(0, 1) ? 0 : r(0, 1400));
    FakeBios bios;
    bios.engine_ss = r(0, 1);
    bios.memory_ss = r(0, 1);
    bios.ref_div = r(0, 70);
    bios.post_div = r(0, 130);
    bios.engine_spread_value = CiSpread{r(0, 100), r(0, 0xFFFF)};
    bios.memory_spread_value = CiSpread{r(0, 100), r(0, 0xFFFF)};
    bios.pll = CiMemoryPll{r(0, 0x1FF), r(0, 0x1FFF), r(0, 0x1FFF), r(0, 4), r(0, 8), r(0, 2), r(0, 0x20), r(0, 1) != 0};
    bios.fail_engine_at = static_cast<int>(r(0, 300)) - 30;
    bios.fail_memory_at = static_cast<int>(r(0, 10)) - 3;
    bios.fail_arbiter_at = static_cast<int>(r(0, 6)) - 3;
    SiLevelContext ctx;
    ctx.active_crtcs = r(0, 6);
    ctx.dpg_pipe_stutter_control = r(0, 1);
    SiPowerState s;
    s.level_count = r(0, 6);
    for (uint32_t i = 0; i < s.level_count && i < kSiMaxPerformanceLevels; ++i) {
      s.levels[i] = SiPowerLevel{r(0, 150000), r(0, 170000), static_cast<uint16_t>(r(0, 1400)), static_cast<uint16_t>(r(0, 1400)), static_cast<uint8_t>(r(0, 2))};
    }
    SiAdjustInputs in;
    in.display.active_displays = r(0, 3);
    SiPowerState adjusted;
    const SiDpmStatus a = si_adjust_state(s, f, in, &adjusted);
    CHECK((a == SiDpmStatus::Ok) == (s.level_count >= 1 && s.level_count <= 5));
    const SiPowerState& converted = a == SiDpmStatus::Ok ? adjusted : s;
    SiSmcState smc;
    uint32_t threshold = 0;
    const SiDpmStatus c = si_convert_state(f, ctx, converted, bios, &smc, &threshold);
    CHECK(c != SiDpmStatus::Ok || a == SiDpmStatus::Ok);
    if (c == SiDpmStatus::Ok) {
      CHECK(smc.level_count == converted.level_count);
      for (uint32_t i = 0; i < smc.level_count; ++i) {
        CHECK(smc.levels[i].vddc.index < f.vddc.count);
        CHECK(smc.levels[i].vddc.value >= converted.levels[i].vddc_mv);
        CHECK(smc.levels[i].arb_refresh_state == 3 + i);
      }
      Bytes out(si_state_bytes(smc.level_count));
      CHECK(si_encode_state(smc, ByteView(out.data(), out.size())) == SiDpmStatus::Ok);
    }
    SiStateTable t;
    if (si_build_state_table(f, ctx, bios, &t) == SiDpmStatus::Ok) {
      Bytes out(kSiStateTableBytes);
      CHECK(si_encode_state_table(t, ByteView(out.data(), out.size())) == SiDpmStatus::Ok);
    }
    Bytes spll(kSiSpllTableBytes);
    (void)si_build_spll_table(f, bios, ByteView(spll.data(), spll.size()));
  }
}

// Several threads build tables from the same facts at once (the builders are pure: each thread's result must equal the single-thread one).
void test_threads() {
  const SiDpmFacts f = tahiti();
  SiLevelContext ctx;
  FakeBios base;
  SiStateTable expected;
  CHECK(si_build_state_table(f, ctx, base, &expected) == SiDpmStatus::Ok);
  Bytes want(kSiStateTableBytes);
  CHECK(si_encode_state_table(expected, ByteView(want.data(), want.size())) == SiDpmStatus::Ok);
  std::vector<std::thread> threads;
  int mismatches[4] = {};
  for (int i = 0; i < 4; ++i) {
    threads.emplace_back([&, i] {
      for (int k = 0; k < 200; ++k) {
        FakeBios bios;
        SiStateTable t;
        Bytes got(kSiStateTableBytes);
        if (si_build_state_table(f, ctx, bios, &t) != SiDpmStatus::Ok || si_encode_state_table(t, ByteView(got.data(), got.size())) != SiDpmStatus::Ok ||
            got != want) {
          ++mismatches[i];
        }
      }
    });
  }
  for (std::thread& t : threads) t.join();
  for (int m : mismatches) CHECK_EQ(m, 0);
}

}  // namespace

int main() {
  test_rules();
  test_adjust();
  test_level();
  test_encode_level();
  test_state();
  test_arbiter_spll();
  test_states();
  test_table();
  test_random();
  test_threads();
  CHECK(strcmp(si_dpm_status_name(SiDpmStatus::BadSpread), "unknown") != 0);
  if (g_failed) {
    printf("AmdSiSiDpmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiSiDpmTest: all passed\n");
  return 0;
}
