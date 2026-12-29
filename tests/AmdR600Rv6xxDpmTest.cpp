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

// The RV6xx dynamic power management (R600R700/AmdR600Rv6xxDpm, docs/Hardware/AMD/R600R700.Dpm.md sections 4 and 5) against a register
// model of BAR 2 with the PCIe port and PCIe index pairs, a model of the CG sequencer (the current and target level are the lowest enabled
// level, or a level a test pins), SPLL_CHG_STATUS always set and an RLC that answers the clock-gating request; the BIOS and the rest of
// the driver are FakeAmdR600DpmBios. Checked: the 5.1 facts, every register 5.5 programs (with values worked out from the document's
// rules and the fake's dividers), the 5.6 state change in order (UVD clocks, transition steps, voltage stepping, PCIe gen 1, LVTM pulse,
// final levels), forced levels, the display gap, 5.9, the 5.8 set-up, the thermal range, the section 4 primitives, the 5.2 spread
// spectrum arithmetic, and the refusals (wrong engine, already running, not running, zero clocks, no dividers, no GPIO setting, a full
// step table, a field overflow, a sequencer that never moves, UVD clocks that fail).
#include <stdint.h>
#include <stdio.h>
#include <algorithm>
#include <map>
#include <string>
#include <vector>
#include "FakeAmdR600Alloc.hpp"
#include "FakeAmdR600DpmBios.hpp"
#include "FakeAmdR600PowerPlay.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Rv6xxDpm.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;
using namespace amd_r600_test;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

namespace pm = rv6xx_pm;
constexpr uint32_t kSclkRef = 2700, kMclkRef = 2700;
constexpr uint32_t kProfile = 0x6FC, kTargetCurrent = 0x70C;
constexpr uint32_t kSpeed = 0xA4, kLcCntl = 0xA0;
constexpr uint32_t kEverSent = 1u << 23;

struct Board {
  FakeDriverTime time;
  RegisterModel bar{"bar2", 0x10000};
  AmdR600Chip chip;
  AmdR600Mmio mmio;
  std::map<uint32_t, uint32_t> port, pcie;
  std::vector<std::pair<uint32_t, uint32_t>> port_writes;
  uint32_t port_index = 0, pcie_index = 0;
  int pinned = -1;   // a level the sequencer stays at (-1: the lowest enabled level)
  explicit Board(const AmdR600Chip& c) : chip(c), mmio(bar, chip, time) {
    bar.define(0x38).on_write([this](uint64_t v) { port_index = static_cast<uint32_t>(v); });
    bar.define(0x3C).on_read([this](uint64_t) { return uint64_t{port[port_index]}; }).on_write([this](uint64_t v) {
      port[port_index] = static_cast<uint32_t>(v);
      port_writes.push_back({port_index, static_cast<uint32_t>(v)});
    });
    bar.define(0x30).on_write([this](uint64_t v) { pcie_index = static_cast<uint32_t>(v); });
    bar.define(0x34).on_read([this](uint64_t) { return uint64_t{pcie[pcie_index]}; }).on_write([this](uint64_t v) {
      pcie[pcie_index] = static_cast<uint32_t>(v);
    });
    bar.define(kTargetCurrent).on_read([this](uint64_t v) {
      const uint32_t level = pinned >= 0 ? static_cast<uint32_t>(pinned) : lowest_enabled();
      return (v & ~uint64_t{0xF}) | level | (level << 2);
    });
    bar.poke(r6::kCgSpllFuncCntl, r6::kCgSpllFuncCntl_SpllChgStatus.mask());
    bar.define(r6::kCgRlcReqAndRsp).on_write([this](uint64_t v) { if (v == 2) bar.poke(r6::kCgRlcReqAndRsp, 2 | (1u << 4)); });
  }
  uint32_t profile(uint32_t level) const { return static_cast<uint32_t>(bar.peek(kProfile + 4 * (3 - level))); }
  bool enabled(uint32_t level) const { return (profile(level) & (1u << 10)) != 0; }
  uint32_t lowest_enabled() const {
    for (uint32_t l = 0; l < 3; ++l) if (enabled(l)) return l;
    return 0;
  }
  uint32_t reg(uint32_t offset) const { return static_cast<uint32_t>(bar.peek(offset)); }
};

// Boot (the firmware-info clocks 60000 / 70000 on every level), a performance state and a UVD state.
PpTableSpec spec(uint32_t caps = dpm_caps::kBackBias | dpm_caps::kStepVddc | dpm_caps::kAspmL0s | dpm_caps::kAspmL1 |
                                 dpm_caps::kTurnOffPllAspmL1) {
  PpTableSpec s;
  s.voltage_time = 1500;
  s.backbias_time = 200;
  s.platform_caps = caps;
  s.clocks = {
      {11000, 40000, 0, 1000, 0},
      {30000, 50000, 0, 1100, dpm_flags::kPcieGen2},
      {50000, 50000, 0, 1150, dpm_flags::kPcieGen2 | dpm_flags::kBackBias},
      {70000, 80000, 0, 0xFF01, dpm_flags::kPcieGen2},
      {40000, 45000, 0, 1100, dpm_flags::kBackBias},
  };
  s.non_clocks = {
      {dpm_class::kBoot | 1, 0, 0, 0, 0},
      {5, 0, 0, 0, 0},
      {dpm_class::kUvd, 0, 0, 0, 0},
  };
  s.states = {{0, {0, 1, 2}}, {1, {1, 2, 3}}, {2, {4, 4, 4}}};
  return s;
}

struct Rig {
  Board board;
  FakeAmdR600Alloc alloc;
  PpOpened pp;
  AmdR600PowerTable table{alloc};
  FakeAmdR600DpmBios bios;
  FakeAmdR600DpmHost host;
  AmdR600Rv6xxConfig config;
  AmdR600Rv6xxDpm* dpm = nullptr;
  std::vector<uint8_t> storage;

  explicit Rig(Family family = Family::RV610, uint16_t device = 0x94C1, const PpTableSpec& s = spec(), bool pcie = true)
      : board(AmdR600Chip::for_tests(family, device, false, !pcie, pcie)) {
    if (!pp.open(s)) printf("PowerPlay table did not open\n");
    AmdR600PowerInputs in;
    in.default_sclk = 60000;
    in.default_mclk = 70000;
    in.default_vddc = 1200;
    in.max_vddc = 1250;
    if (table.parse(board.chip, pp.powerplay, in) != AmdR600PowerStatus::Ok) printf("power table did not parse\n");
    config.sclk_reference_10khz = kSclkRef;
    config.mclk_reference_10khz = kMclkRef;
  }
  ~Rig() { delete dpm; }
  AmdR600Rv6xxDpm& make() {
    delete dpm;
    dpm = new AmdR600Rv6xxDpm(board.mmio, bios, host, table, config);
    return *dpm;
  }
  AmdR600Rv6xxDpm& running() {
    AmdR600Rv6xxDpm& d = make();
    CHECK(d.init() == AmdR600DpmStatus::Ok);
    CHECK(d.enable() == AmdR600DpmStatus::Ok);
    return d;
  }
};

// The step entry of engine clock c with the fake's dividers (post divider 4) and the unit's reference divider.
AmdR600StepEntry step_of(uint32_t clock, uint32_t ref_div, uint32_t scale) {
  AmdR600EngineDividers d;
  d.ref_div = 1;
  d.fb_div = clock / 100;
  d.post_div_high = d.post_div_low = 1;
  d.post_div_enabled = true;
  AmdR600StepContext c;
  c.ref_div = ref_div;
  c.reference_10khz = kSclkRef;
  c.fb_scale = scale;
  AmdR600StepEntry e;
  CHECK(encode_sclk_step(sclk_pair(clock, d), c, &e));
  return e;
}

uint32_t mpll_entry(uint32_t mclk) { return 2u | ((mclk / 100) << 8) | (1u << 20) | (1u << 28); }

// ---------------------------------------------------------------------------------------------------------------------------------------

void test_init() {
  {
    Rig r;
    AmdR600Rv6xxDpm& d = r.make();
    CHECK(!d.initialised());
    CHECK(d.enable() == AmdR600DpmStatus::NotInitialised);
    CHECK(d.init() == AmdR600DpmStatus::Ok && d.initialised());
    CHECK(d.sclk_ref_div() == 2 && d.mclk_ref_div() == 2);   // ATOM's ref_div 1, + 1
    CHECK(d.fb_scale() == 0);                                  // RV610
    CHECK(d.voltage_control() && d.step_vddc() && !d.engine_spread_spectrum() && !d.memory_spread_spectrum());
    CHECK(d.current().boot() && d.current().levels[0].sclk == 60000);
  }
  {
    Rig r(Family::RV670, 0x9501);
    r.bios.fail_engine = true;
    r.bios.fail_memory = true;
    r.bios.memory_ss = r.bios.engine_ss = true;
    r.bios.gpio_controlled = false;
    AmdR600Rv6xxDpm& d = r.make();
    CHECK(d.init() == AmdR600DpmStatus::Ok);
    CHECK(d.sclk_ref_div() == 4 && d.mclk_ref_div() == 4 && d.fb_scale() == 1);
    CHECK(!d.voltage_control() && !d.step_vddc());
    CHECK(d.memory_spread_spectrum() && !d.engine_spread_spectrum());   // engine SS only on request
    r.config.engine_spread_spectrum = true;
    AmdR600Rv6xxDpm& e = r.make();
    CHECK(e.init() == AmdR600DpmStatus::Ok && e.engine_spread_spectrum());
  }
  for (Family f : {Family::RV630, Family::RV620, Family::RV635}) {
    Rig r(f, 0x9580);
    CHECK(r.make().init() == AmdR600DpmStatus::Ok && r.dpm->fb_scale() == (f == Family::RV630 ? 0u : 1u));
  }
  {
    Rig r;
    r.bios.fail_step = true;
    CHECK(r.make().init() == AmdR600DpmStatus::Ok && !r.dpm->step_vddc());   // STEPVDDC needs the regulator step
    Rig n(Family::RV610, 0x94C1, spec(0));
    CHECK(n.make().init() == AmdR600DpmStatus::Ok && !n.dpm->step_vddc());
  }
  {
    // Not an RV6xx: the RV770 chip with an RV770 table, and an RV610 chip with no reference clock.
    Rig r7(Family::RV770, 0x9440);
    CHECK(r7.make().init() == AmdR600DpmStatus::WrongEngine);
    Rig z;
    z.config.sclk_reference_10khz = 0;
    CHECK(z.make().init() == AmdR600DpmStatus::FieldOverflow);
  }
  CHECK(dpm_status_name(AmdR600DpmStatus::Timeout)[0] != 0 && dpm_status_name(static_cast<AmdR600DpmStatus>(99))[0] == 'u');
}

void test_enable_registers() {
  Rig r;
  r.bios.upper_pins = {1150};
  AmdR600Rv6xxDpm& d = r.running();
  Board& b = r.board;
  CHECK(d.running());
  // Steps 1-3.
  const uint32_t gp = b.reg(r6::kGeneralPwrmgt);
  CHECK((gp & r6::kGeneralPwrmgt_GlobalPwrmgtEn.mask()) && (gp & pm::kGeneralPwrmgt_BackbiasPadEn.mask()) &&
        (gp & pm::kGeneralPwrmgt_BackbiasDpmCntl.mask()) && !(gp & pm::kGeneralPwrmgt_DynSpreadSpectrumEn.mask()) &&
        !(gp & r6::kGeneralPwrmgt_ThermalProtectionDis.mask()) && (gp & r6::kGeneralPwrmgt_EnableGen2pcie.mask()));
  // Step 4: lock time 100 x memory reference divider 2.
  CHECK(b.reg(r6::kMpllTime) == (200u | (150u << 16)));
  // Step 5: 10000 us at 27 MHz = 270000 cycles; bit length of 270000 >> 16 (4) is 3, unit 2, period 270000 / 16 = 16875.
  CHECK(b.reg(r6::kCgBsp) == (16875u | (2u << 16)) && d.bsp() == 16875);
  // Step 6.
  CHECK(b.reg(r6::kCgGit) == 0x200 && b.reg(r6::kCgTpc) == 0x200 && b.reg(r6::kCgSsp) == 0xC8 && b.reg(r6::kCgFcT) == 0x400);
  CHECK(b.reg(r6::kCgVddc3dOor) == (0x100u | (7u << 9)) && b.reg(r6::kCgCtxCgtt3dR) == (0x20u | (0x40u << 9)));
  CHECK(b.reg(r6::kCgFfct_0) == (0x24u | (0x24u << 10)) && b.reg(r6::kCgFfct_0 + 4 * 14) == (0x22u | (0x22u << 10)));
  CHECK((b.reg(r6::kSclkPwrmgtCntl) & r6::kSclkPwrmgtCntl_FirForceTrendSel.mask()) == 0);
  // VID_RT: 1500 us -> 40500 cycles / 64 = 632; back-bias 200 us -> 5400 / 64 = 84, (84 + 31) >> 5 = 3; SSTU 3.
  CHECK(b.reg(pm::kVidRt) == (632u | (3u << 13) | (3u << 16) | (3u << 24)));
  CHECK((b.reg(pm::kSpllCntlMode) & pm::kSpllCntlMode_SpllDivSync.mask()) != 0);
  // Steps 7 and 8.
  CHECK(b.reg(pm::kCgDisplayGapCntl) == ((0x3FFFu << 4) | (7u << 20) | (3u << 24) | (3u << 26)));
  CHECK((b.reg(r6::kMclkPwrmgtCntl) & r6::kMclkPwrmgtCntl_UseDisplayGap.mask()) != 0);
  CHECK(((b.reg(kTargetCurrent) >> 4) & 3) == kDpmLevelMedium);
  // Step 9: the boot state runs 60000 on every level, so each of the two step lists is the clock twice (entries 0, 1, 2).
  const AmdR600StepEntry boot = step_of(60000, 2, 0);
  for (uint32_t i = 0; i < 3; ++i) CHECK(b.reg(sclk_step_part1(i)) == boot.part1 && b.reg(sclk_step_part2(i)) == boot.part2);
  CHECK(b.reg(sclk_step_part2(3)) == 0);
  CHECK(d.levels().sclk_index[0] == 0 && d.levels().sclk_index[1] == 1 && d.levels().sclk_index[2] == 2);
  // Memory entries all equal (the boot fix): every level shares the high entry. The voltages stay the BIOS's (1000, 1100, 1150), so
  // each level has its own voltage entry.
  for (uint32_t e = 0; e < 4; ++e) CHECK(b.reg(pm::kMpllFreqLevel_0 + 4 * e) == mpll_entry(70000));
  for (uint32_t l = 0; l < 3; ++l) {
    const uint32_t p = b.profile(l);
    CHECK((p & 3) == l && ((p >> 2) & 3) == 2 && ((p >> 4) & 0x1F) == d.levels().sclk_index[l]);
    CHECK(((p >> 11) & 1) == (l == kDpmLevelHigh ? 1u : 0u));   // watermark high only for the high level
    CHECK(((p >> 12) & 1) == (l == 0 ? 0u : 1u));               // clock entries 1 and 2 ask for gen 2, entry 0 does not
    CHECK(b.enabled(l));
  }
  // Pin 32 of the 1150 mV setting lands in the high level's upper field (slot 1, bits 5:3).
  CHECK(((b.reg(pm::kVidUpperGpioCntl) >> 3) & 7) == 1);
  // The voltage of the boot state (1000 on level 0 after the boot fix keeps the BIOS VDDC on RV6xx).
  CHECK(b.reg(r6::kCtxswVidLowerGpioCntl + 4 * 3) == 1000u / 25);
  CHECK(b.reg(r6::kLowerGpioEnable) == 0xFF && b.reg(r6::kUpperGpioEnable) == 1);
  // Memory timing: the DRAM timings for the high clock, and the ratios.
  CHECK(r.bios.dram_sclk.size() == 1 && r.bios.dram_sclk[0] == 60000);
  CHECK(b.reg(pm::kSqmRatio) == 0x40404040u);
  // Step 10.
  CHECK(b.reg(r6::kCgFtv) == 0xC003);
  // Step 11: digital thermal source, sequencer started (both PWRMGT_OFF bits clear again, bypass toggled twice).
  CHECK((b.reg(pm::kCgThermalCtrl) & 7) == 2);
  CHECK((b.reg(r6::kSclkPwrmgtCntl) & 1) == 0 && (b.reg(r6::kMclkPwrmgtCntl) & 1) == 0);
  std::vector<uint64_t> bypass;
  for (uint64_t v : b.bar.writes_to(r6::kCgSpllFuncCntl)) bypass.push_back((v >> 25) & 1);
  CHECK(bypass == (std::vector<uint64_t>{1, 0, 1, 0}));
  CHECK(d.timeouts() == 0);
  // Steps 12 and 13.
  CHECK(b.bar.writes_to(r6::kGpiopadMask).size() == 1 && b.bar.writes_to(r6::kGpiopadEn).size() == 1);
  CHECK(((b.port[kSpeed] >> 12) & 3) == 1);
  CHECK((b.reg(r6::kSclkPwrmgtCntl) & r6::kSclkPwrmgtCntl_DynGfxClkOffEn.mask()) != 0);
  // Step 1 again.
  AmdR600Rv6xxDpm second(b.mmio, r.bios, r.host, r.table, r.config);
  CHECK(second.init() == AmdR600DpmStatus::Ok && second.enable() == AmdR600DpmStatus::AlreadyRunning);
}

void test_enable_gen2_support_and_ss() {
  Rig r;
  r.board.port[kSpeed] = kEverSent;
  r.bios.memory_ss = true;
  r.bios.engine_ss = true;
  r.config.engine_spread_spectrum = true;
  r.running();
  CHECK((r.board.port[kSpeed] & 1) == 1);   // LC_GEN2_EN: the other side has sent gen 2
  CHECK((r.board.reg(r6::kGeneralPwrmgt) & pm::kGeneralPwrmgt_DynSpreadSpectrumEn.mask()) != 0);
  // Memory SS: every level runs 70000 (fb 700, ref_div 1): VCO = 2700 x 700 / 2 = 945000, per reference 1350; fb 700.
  AmdR600SsValues m;
  CHECK(rv6xx_spread_spectrum(945000, 1350, r.bios.ss, 0, &m));
  const uint32_t mss = r.board.reg(pm::kCgMpllSpreadSpectrum);
  CHECK((mss & 1) == 1 && ((mss >> 3) & 0xFF) == m.clk_s && ((mss >> 11) & 0x7FF) == m.clk_v);
  // Engine SS on each level: fb 600 -> VCO 810000.
  AmdR600SsValues e;
  CHECK(rv6xx_spread_spectrum(810000, 1350, r.bios.ss, 0, &e));
  for (uint32_t l = 0; l < 3; ++l) {
    const uint32_t v = r.board.reg(pm::kCgSpllSpreadSpectrumLow + 4 * l);
    CHECK((v & 1) == 1 && ((v >> 3) & 0xFF) == e.clk_s && ((v >> 11) & 0x7FF) == e.clk_v);
  }
  CHECK(std::find(r.bios.ss_lookups.begin(), r.bios.ss_lookups.end(), 945000u) != r.bios.ss_lookups.end());
}

void test_enable_failures() {
  {
    Rig r;
    r.bios.fail_gpio = true;
    AmdR600Rv6xxDpm& d = r.make();
    CHECK(d.init() == AmdR600DpmStatus::Ok);
    r.board.bar.clear_log();
    CHECK(d.enable() == AmdR600DpmStatus::NoVoltageGpio && !d.running());
    CHECK(r.board.bar.writes().empty());   // refused before the first write
  }
  {
    Rig r;
    AmdR600Rv6xxDpm& d = r.make();
    CHECK(d.init() == AmdR600DpmStatus::Ok);
    r.bios.fail_engine = true;
    CHECK(d.enable() == AmdR600DpmStatus::NoDividers && !d.running());
  }
  {
    Rig r;
    AmdR600Rv6xxDpm& d = r.make();
    CHECK(d.init() == AmdR600DpmStatus::Ok);
    r.bios.fail_memory = true;
    CHECK(d.enable() == AmdR600DpmStatus::NoDividers);
  }
  {
    Rig r;
    AmdR600Rv6xxDpm& d = r.make();
    CHECK(d.init() == AmdR600DpmStatus::Ok);
    r.bios.fail_dram = true;
    CHECK(d.enable() == AmdR600DpmStatus::BiosFailed);
  }
  {
    // The feedback divider of 60000 x 4 x 2 / 270 does not fit 8 bits with a 10x smaller reference.
    Rig r;
    r.config.sclk_reference_10khz = 270;
    AmdR600Rv6xxDpm& d = r.make();
    CHECK(d.init() == AmdR600DpmStatus::Ok);
    CHECK(d.enable() == AmdR600DpmStatus::FieldOverflow);
  }
  {
    // A voltage response time whose count does not fit VID_CRT.
    PpTableSpec s = spec();
    s.voltage_time = 60000;
    Rig r(Family::RV610, 0x94C1, s);
    AmdR600Rv6xxDpm& d = r.make();
    CHECK(d.init() == AmdR600DpmStatus::Ok && d.enable() == AmdR600DpmStatus::FieldOverflow);
  }
}

void test_set_state() {
  Rig r;
  AmdR600Rv6xxDpm& d = r.running();
  Board& b = r.board;
  const AmdR600PowerState perf = r.table.state(1);   // 30000/50000/1100, 50000/50000/1150 (back-bias), 70000/80000/1250
  CHECK(perf.levels[2].vddc == 1250);
  b.bar.clear_log();
  b.port_writes.clear();
  const uint64_t delay_before = b.time.total_delay_us();
  CHECK(d.set_state(perf) == AmdR600DpmStatus::Ok);
  CHECK(d.current().levels[0].sclk == 30000);
  // Final levels: low 30000, medium 50000, high 70000; the step lists low->medium from entry 0 and medium->high from the medium entry.
  AmdR600SclkPair lo{120000, 4}, me{200000, 4}, hi{280000, 4};
  AmdR600StepList a, c;
  CHECK(generate_sclk_steps(lo, me, 0, &a) && generate_sclk_steps(me, hi, a.last_entry(), &c));
  CHECK(d.levels().sclk_index[1] == a.last_entry() && d.levels().sclk_index[2] == c.last_entry());
  CHECK(b.reg(sclk_step_part1(0)) == step_of(30000, 2, 0).part1 && b.reg(sclk_step_part1(c.last_entry())) == step_of(70000, 2, 0).part1);
  // Memory: low 50000 = medium 50000 -> low and medium share the medium entry; medium != high.
  CHECK(d.levels().mclk_index[0] == 1 && d.levels().mclk_index[1] == 1 && d.levels().mclk_index[2] == 2);
  CHECK(b.reg(pm::kMpllFreqLevel_0 + 4) == mpll_entry(50000) && b.reg(pm::kMpllFreqLevel_0 + 8) == mpll_entry(80000));
  CHECK(b.reg(pm::kMpllFreqLevel_0 + 12) == mpll_entry(80000));   // CTXSW back to the high clock
  // Voltage: three different voltages, no sharing; medium has back-bias.
  CHECK(d.levels().vddc_index[0] == 0 && d.levels().vddc_index[1] == 1 && d.levels().vddc_index[2] == 2);
  CHECK(b.reg(r6::kCtxswVidLowerGpioCntl + 4 * 3) == 1100u / 25 && b.reg(r6::kCtxswVidLowerGpioCntl + 4 * 2) == 1150u / 25 &&
        b.reg(r6::kCtxswVidLowerGpioCntl + 4 * 1) == 1250u / 25);
  CHECK((b.reg(pm::kVidUpperGpioCntl) & pm::kVidUpperGpioCntl_MediumBackbiasValue.mask()) != 0 &&
        (b.reg(pm::kVidUpperGpioCntl) & pm::kVidUpperGpioCntl_LowBackbiasValue.mask()) == 0);
  // Voltage stepping (STEPVDDC): the CTXSW entry goes from the old low VDDC 1000 to 1100 in 25 mV steps: 1025, 1050, 1075, 1100,
  // each followed by the response time rounded up to 2 ms, and once more after.
  std::vector<uint64_t> ctxsw = b.bar.writes_to(r6::kCtxswVidLowerGpioCntl);
  // (Step 14 then puts the CTXSW entry back at the high VDDC.)
  CHECK(ctxsw == (std::vector<uint64_t>{1000 / 25, 1025 / 25, 1050 / 25, 1075 / 25, 1100 / 25, 1250 / 25}));
  CHECK(b.time.total_delay_us() - delay_before >= 5 * 2000);
  // SW_GPIO_INDEX = CTXSW; VOLT_PWRMGT_EN set again at the end.
  CHECK(((b.reg(r6::kGeneralPwrmgt) >> 6) & 3) == 3 && (b.reg(r6::kGeneralPwrmgt) & r6::kGeneralPwrmgt_VoltPwrmgtEn.mask()) != 0);
  // PCIe: the old low level (boot level 0) has no gen 2, the new one has: gen 1 forced (GEN2_EN cleared, INITIATE pulsed).
  bool initiated = false;
  for (const auto& w : b.port_writes) if (w.first == kSpeed && (w.second & (1u << 7))) initiated = true;
  CHECK(initiated && (b.port[kSpeed] & (1u << 7)) == 0);
  // LVTM pulse on DCE2 (RV610): set, then cleared.
  CHECK(b.bar.writes_to(pm::kLvtmaDataSynchronization) == (std::vector<uint64_t>{1u << 8, 0}));
  CHECK(b.bar.writes_to(pm::kDce3LvtmaDataSynchronization).empty());
  // Levels: all three enabled, thresholds programmed, CG_FTV back.
  CHECK(b.enabled(0) && b.enabled(1) && b.enabled(2) && b.reg(r6::kCgFtv) == 0xC003);
  const AmdR600ActivityThresholds t = rv6xx_activity_thresholds(30000, 50000, 70000);
  CHECK(b.reg(r6::kCgRt) == t.cg_rt(d.bsp()) && b.reg(r6::kCgLt) == t.cg_lt(d.bsp()));
  // The thresholds were 0xFFFF during the switch.
  const std::vector<uint64_t> rt = b.bar.writes_to(r6::kCgRt);
  CHECK(rt.size() == 2 && rt[0] == 0xFFFFFFFFu);
  // No UVD change: no UVD clock call.
  CHECK(r.host.events.empty());
  // Down again: the voltage steps down after the switch (1100 -> 1000).
  b.bar.clear_log();
  CHECK(d.set_state(r.table.boot_state()) == AmdR600DpmStatus::Ok);
  // The CTXSW entry holds the higher of the two (1100) through the switch, steps down to 1000 after it, then takes the high VDDC.
  ctxsw = b.bar.writes_to(r6::kCtxswVidLowerGpioCntl);
  CHECK(ctxsw == (std::vector<uint64_t>{1100 / 25, 1075 / 25, 1050 / 25, 1025 / 25, 1000 / 25, 1150 / 25}));
}

void test_set_state_dce3_and_uvd() {
  Rig r(Family::RV620, 0x95C0);
  AmdR600Rv6xxDpm& d = r.running();
  AmdR600PowerState uvd = r.table.state(2);   // 40000 / 45000, UVD defaults 40000 / 30000; lowers the high clock (60000 -> 40000)
  CHECK(uvd.vclk == 40000 && uvd.dclk == 30000);
  r.board.bar.clear_log();
  CHECK(d.set_state(uvd) == AmdR600DpmStatus::Ok);
  CHECK(r.board.bar.writes_to(pm::kDce3LvtmaDataSynchronization) == (std::vector<uint64_t>{1u << 8, 0}));
  CHECK(r.host.events == (std::vector<std::string>{"uvd 40000 30000"}));
  // Back to the boot state: the high clock rises, the UVD clocks go after the switch, and fail.
  r.host.fail_uvd = true;
  CHECK(d.set_state(r.table.boot_state()) == AmdR600DpmStatus::UvdClocks && d.current().boot());
  // Lowering again with failing UVD clocks: refused before anything changes.
  r.board.bar.clear_log();
  CHECK(d.set_state(uvd) == AmdR600DpmStatus::UvdClocks && d.current().boot() && r.board.bar.writes().empty());
}

void test_set_state_failures() {
  {
    Rig r;
    AmdR600Rv6xxDpm& d = r.make();
    CHECK(d.init() == AmdR600DpmStatus::Ok);
    CHECK(d.set_state(r.table.state(1)) == AmdR600DpmStatus::NotRunning);
    CHECK(d.force_level(AmdR600ForcedLevel::High) == AmdR600DpmStatus::NotRunning);
    CHECK(d.disable() == AmdR600DpmStatus::NotRunning);
  }
  {
    Rig r;
    AmdR600Rv6xxDpm& d = r.running();
    AmdR600PowerState zero = r.table.state(1);
    zero.levels[2].mclk = 0;
    CHECK(d.set_state(zero) == AmdR600DpmStatus::BadState);
    r.board.pinned = kDpmLevelHigh;                                         // the sequencer never reaches the low level
    CHECK(d.set_state(r.table.state(1)) == AmdR600DpmStatus::Timeout && d.current().boot());
    r.board.pinned = -1;
    r.bios.fail_gpio = true;
    CHECK(d.set_state(r.table.state(1)) == AmdR600DpmStatus::NoVoltageGpio);
    r.bios.fail_gpio = false;
    r.bios.fail_step = true;
    CHECK(d.set_state(r.table.state(1)) == AmdR600DpmStatus::BiosFailed);
  }
  {
    // A transition that needs more than 20 engine steps: 1000 to 70000 (VCO 4000 to 280000) at 20 % per step.
    PpTableSpec s = spec();
    s.clocks[0].sclk = 1000;
    Rig r(Family::RV610, 0x94C1, s);
    AmdR600Rv6xxDpm& d = r.running();
    AmdR600PowerState far = r.table.state(1);
    far.levels[0].sclk = 1000;
    CHECK(d.set_state(far) == AmdR600DpmStatus::StepTableFull);
  }
}

void test_force_and_display() {
  Rig r;
  AmdR600Rv6xxDpm& d = r.running();
  Board& b = r.board;
  CHECK(d.force_level(AmdR600ForcedLevel::High) == AmdR600DpmStatus::Ok && d.forced() == AmdR600ForcedLevel::High);
  CHECK(!b.enabled(0) && !b.enabled(1) && b.enabled(2));
  CHECK(d.force_level(AmdR600ForcedLevel::Low) == AmdR600DpmStatus::Ok);
  CHECK(b.enabled(0) && !b.enabled(1) && !b.enabled(2));
  CHECK(d.force_level(AmdR600ForcedLevel::Auto) == AmdR600DpmStatus::Ok);
  CHECK(b.enabled(0) && b.enabled(1) && b.enabled(2) && b.reg(r6::kCgFtv) == 0xC003);
  // A state change clears the restriction.
  CHECK(d.force_level(AmdR600ForcedLevel::Low) == AmdR600DpmStatus::Ok);
  CHECK(d.set_state(r.table.state(1)) == AmdR600DpmStatus::Ok && d.forced() == AmdR600ForcedLevel::Auto && b.enabled(2));
  // Display gap.
  const auto mchg = [&] { return (b.reg(pm::kCgDisplayGapCntl) >> 24) & 0xF; };
  d.display_configuration(0);
  CHECK(mchg() == (3u | (3u << 2)));
  d.display_configuration(1);
  CHECK(mchg() == (1u | (3u << 2)));
  d.display_configuration(2);
  CHECK(mchg() == (3u | (1u << 2)));
  d.display_configuration(3);
  CHECK(mchg() == (1u | (3u << 2)));
  CHECK(((b.reg(pm::kCgDisplayGapCntl) >> 4) & 0x3FFF) == 0x3FFF);   // the rest kept
}

void test_disable() {
  Rig r;
  AmdR600Rv6xxDpm& d = r.running();
  Board& b = r.board;
  r.bios.set_voltages.clear();
  b.bar.clear_log();
  CHECK(d.disable() == AmdR600DpmStatus::Ok && !d.running());
  const uint32_t gp = b.reg(r6::kGeneralPwrmgt);
  CHECK((gp & 1) == 0 && (gp & (pm::kGeneralPwrmgt_BackbiasPadEn.mask() | pm::kGeneralPwrmgt_BackbiasDpmCntl.mask() |
                                pm::kGeneralPwrmgt_BackbiasValue.mask() | pm::kGeneralPwrmgt_DynSpreadSpectrumEn.mask() |
                                r6::kGeneralPwrmgt_EnableGen2pcie.mask())) == 0);
  CHECK((b.reg(r6::kSclkPwrmgtCntl) & 1) == 1 && (b.reg(r6::kMclkPwrmgtCntl) & 1) == 1);
  CHECK((b.reg(r6::kMclkPwrmgtCntl) & r6::kMclkPwrmgtCntl_UseDisplayGap.mask()) == 0);
  CHECK((b.reg(r6::kSclkPwrmgtCntl) & r6::kSclkPwrmgtCntl_DynGfxClkOffEn.mask()) == 0);
  CHECK(b.bar.writes_to(r6::kCgRlcReqAndRsp) == (std::vector<uint64_t>{2, 0}) && b.bar.writes_to(r6::kGrbmPwrCntl) == (std::vector<uint64_t>{1}));
  CHECK(r.bios.set_voltages == (std::vector<uint32_t>{1000}));
  CHECK(!r.host.events.empty() && r.host.events.back() == "thermal off");
  CHECK(b.enabled(0) && !b.enabled(1) && !b.enabled(2));
  CHECK(((b.port[kSpeed] >> 12) & 3) == 0);   // BIF dynamic gen 2 off
  CHECK(d.disable() == AmdR600DpmStatus::NotRunning);
  // Enable again after disable works.
  CHECK(d.enable() == AmdR600DpmStatus::Ok);
  // Failures that disable reports but goes through with.
  r.bios.fail_set_voltage = true;
  b.pinned = kDpmLevelHigh;
  CHECK(d.disable() == AmdR600DpmStatus::Timeout && !d.running() && (b.reg(r6::kGeneralPwrmgt) & 1) == 0);
  b.pinned = -1;
  CHECK(d.enable() == AmdR600DpmStatus::Ok);
  CHECK(d.disable() == AmdR600DpmStatus::BiosFailed && !d.running());
}

void test_setup_and_thermal() {
  {
    Rig r;
    AmdR600Rv6xxDpm& d = r.make();
    CHECK(d.init() == AmdR600DpmStatus::Ok);
    d.setup_asic();
    CHECK((r.board.reg(r6::kGeneralPwrmgt) & r6::kGeneralPwrmgt_StaticPmEn.mask()) != 0);
    // L0s 3, then L1 4, then PLL off 8 (the last write wins the L1 field); the L1 disable bits cleared.
    const uint32_t lc = r.board.port[kLcCntl];
    CHECK(((lc >> 8) & 0xF) == 3 && ((lc >> 12) & 0xF) == 8 && (lc & ((1u << 16) | (1u << 24))) == 0);
    CHECK(r.board.pcie[pm::kPciePCntl] == ((1u << 3) | (1u << 12)));
    d.enable_thermal_interrupt();
    CHECK(((r.board.reg(r6::kCgThermalInt) >> 8) & 0xFF) == 120 && ((r.board.reg(r6::kCgThermalInt) >> 16) & 0xFF) == 90);
    CHECK(((r.board.reg(r6::kCgThermalCtrl) >> 12) & 0xFF) == 120 && r.host.events == (std::vector<std::string>{"thermal on"}));
  }
  {
    Rig r(Family::RV610, 0x94C1, spec(0));
    r.board.port[kLcCntl] = (1u << 16) | (1u << 24);
    AmdR600Rv6xxDpm& d = r.make();
    CHECK(d.init() == AmdR600DpmStatus::Ok);
    d.setup_asic();   // no ASPM capability: only ACPI power management
    CHECK(r.board.port[kLcCntl] == ((1u << 16) | (1u << 24)) && r.board.pcie.empty());
  }
  {
    Rig r(Family::RV610, 0x94C1, spec(), false);   // AGP
    r.config.thermal = AmdR600ThermalSource::External;
    AmdR600Rv6xxDpm& d = r.make();
    CHECK(d.init() == AmdR600DpmStatus::Ok);
    d.setup_asic();
    CHECK(r.board.port_writes.empty());
    d.enable_thermal_interrupt();   // no internal sensor: no range, no interrupt
    CHECK(r.host.events.empty());
    CHECK(d.enable() == AmdR600DpmStatus::Ok);
    CHECK((r.board.reg(pm::kCgThermalCtrl) & 7) == 1 && r.board.port_writes.empty());   // external source; no PCIe link on AGP
  }
  {
    Rig r;
    r.config.thermal = AmdR600ThermalSource::None;
    CHECK(r.running().running());
    CHECK((r.board.reg(r6::kGeneralPwrmgt) & r6::kGeneralPwrmgt_ThermalProtectionDis.mask()) != 0);
    Rig both;
    both.config.thermal = AmdR600ThermalSource::InternalAndExternal;
    CHECK(both.running().running() && (both.board.reg(pm::kCgThermalCtrl) & 7) == 4);
  }
  {
    // The range clamps to 0..255 degrees.
    Board b(AmdR600Chip::for_tests(Family::RV610, 0x94C1));
    dpm_cg::thermal_range(b.mmio, -5000, 400000);
    CHECK(((b.reg(r6::kCgThermalInt) >> 8) & 0xFF) == 255 && ((b.reg(r6::kCgThermalInt) >> 16) & 0xFF) == 0);
  }
}

void test_primitives() {
  Board b(AmdR600Chip::for_tests(Family::RV610, 0x94C1));
  // Voltage pins: entry 1 (slot 2): low 32 pins in 0x718 + 8, pins 32-34 at bits 8:6.
  dpm_cg::voltage_pins(b.mmio, 1, 0x500000001ull);
  CHECK(b.reg(r6::kCtxswVidLowerGpioCntl + 8) == 1 && b.reg(pm::kVidUpperGpioCntl) == (5u << 6));
  dpm_cg::voltage_pins(b.mmio, 3, 0x700000000ull);
  CHECK(b.reg(pm::kVidUpperGpioCntl) == ((5u << 6) | 7u));
  dpm_cg::voltage_pin_mask(b.mmio, 0x3000000F0ull);
  CHECK(b.reg(r6::kLowerGpioEnable) == 0xF0 && b.reg(r6::kUpperGpioEnable) == 3);
  b.bar.poke(r6::kGpiopadMask, 0xFFF);
  b.bar.poke(r6::kGpiopadEn, 0xFF0);
  b.bar.poke(r6::kGpiopadA, 0x0F0);
  dpm_cg::release_static_pins(b.mmio, 0x0F0);
  CHECK(b.reg(r6::kGpiopadMask) == 0xF0F && b.reg(r6::kGpiopadEn) == 0xF00 && b.reg(r6::kGpiopadA) == 0);
  // Level fields.
  dpm_cg::level_sclk_index(b.mmio, kDpmLevelMedium, 19);
  dpm_cg::level_mclk_index(b.mmio, kDpmLevelMedium, 3);
  dpm_cg::level_voltage_index(b.mmio, kDpmLevelMedium, 2);
  dpm_cg::level_pcie_gen2(b.mmio, kDpmLevelMedium, true);
  dpm_cg::level_enable(b.mmio, kDpmLevelMedium, true);
  CHECK(b.reg(0x6FC + 8) == ((19u << 4) | (3u << 2) | 2u | (1u << 12) | (1u << 10)));
  CHECK(dpm_cg::level_pcie_gen2(b.mmio, kDpmLevelMedium) && dpm_cg::level_enabled(b.mmio, kDpmLevelMedium));
  dpm_cg::invalidate_steps(b.mmio, sclk_steps_to_invalidate(0, 3));
  b.bar.poke(sclk_step_part2(3), 1u << 31);
  CHECK(b.bar.writes_to(sclk_step_part2(1)).size() == 1 && b.bar.writes_to(sclk_step_part2(3)).empty());
  // A CRTC that is on: the sequencer start waits for its vertical blank; one that never blanks counts a timeout.
  b.bar.poke(0x6080, 1);
  b.bar.poke(0x609C, 1);
  CHECK(dpm_cg::start_sequencer(b.mmio, false) == 0 && (b.reg(r6::kMclkPwrmgtCntl) & 1) == 1);   // RS780 form leaves the memory clock
  b.bar.poke(0x609C, 0);
  b.bar.poke(r6::kCgSpllFuncCntl, 0);
  CHECK(dpm_cg::start_sequencer(b.mmio, true) == 5);   // vertical blank and the four SPLL changes
  // Clock gating with an RLC that never answers.
  Board quiet(AmdR600Chip::for_tests(Family::RV610, 0x94C1));
  quiet.bar.define(r6::kCgRlcReqAndRsp);
  quiet.bar.define(r6::kCgRlcReqAndRsp).on_write([](uint64_t) {});
  CHECK(!dpm_cg::gfx_clock_gating_off(quiet.mmio));
}

void test_levels_and_arithmetic() {
  AmdR600PowerState s;
  s.levels[0] = {10000, 40000, 0, 900, 0};
  s.levels[1] = {20000, 40000, dpm_flags::kBackBias, 900, 0};
  s.levels[2] = {30000, 40000, dpm_flags::kBackBias, 900, 0};
  AmdR600Rv6xxLevels h = rv6xx_levels(s);
  CHECK(h.mclk_index[0] == 2 && h.mclk_index[1] == 2 && h.mclk_index[2] == 2);
  CHECK(h.vddc_index[2] == 2 && h.vddc_index[1] == 2 && h.vddc_index[0] == 0);   // back-bias differs at low
  CHECK(h.backbias[1] && !h.backbias[0] && h.mclk_entries[3] == 40000 && h.vddc_entries[3] == 900);
  s.levels[1].vddc = 950;
  h = rv6xx_levels(s);
  CHECK(h.vddc_index[1] == 1 && h.vddc_index[0] == 0);
  s.levels[0].mclk = 30000;
  s.levels[2].mclk = 50000;
  h = rv6xx_levels(s);
  CHECK(h.mclk_index[0] == 0 && h.mclk_index[1] == 1);
  // 5.2 VCO and spread spectrum.
  CHECK(rv6xx_vco(2700, 701, 1, 0) == 945000 && rv6xx_vco(2700, 700, 1, 1) == 1890000 && rv6xx_vco(2700, 700, 1, 40) == 0);
  AmdR600SsValues v;
  // clk_v = 250 x 30 x 4 x 700^2 / (5375 x (9450000 / 4096 = 2307)) = 14700000000 / 12400125 = 1185; clk_s = (13500 / 60 - 1) / 4 = 56.
  CHECK(rv6xx_spread_spectrum(945000, 1350, AmdR600SpreadSpectrum{250, 30}, 0, &v) && v.clk_v == 1185 && v.clk_s == 56);
  CHECK(!rv6xx_spread_spectrum(945000, 0, AmdR600SpreadSpectrum{250, 30}, 0, &v) && v.clk_v == 0);
  CHECK(!rv6xx_spread_spectrum(945000, 1350, AmdR600SpreadSpectrum{250, 0}, 0, &v));
  CHECK(!rv6xx_spread_spectrum(945000, 1350, AmdR600SpreadSpectrum{60000, 30}, 0, &v));   // CLKV overflows 11 bits
  CHECK(!rv6xx_spread_spectrum(945000, 1350, AmdR600SpreadSpectrum{250, 30}, 13, &v));
}

}  // namespace

int main() {
  test_init();
  test_enable_registers();
  test_enable_gen2_support_and_ss();
  test_enable_failures();
  test_set_state();
  test_set_state_dce3_and_uvd();
  test_set_state_failures();
  test_force_and_display();
  test_disable();
  test_setup_and_thermal();
  test_primitives();
  test_levels_and_arithmetic();
  if (g_failed) {
    printf("AmdR600Rv6xxDpmTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdR600Rv6xxDpmTest: all passed\n");
  return 0;
}
