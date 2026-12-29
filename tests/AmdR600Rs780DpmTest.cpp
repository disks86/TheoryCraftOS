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

// The RS780/RS880 dynamic power management (R600R700/AmdR600Rs780Dpm, docs/Hardware/AMD/R600R700.Dpm.md section 6) against a register
// model of BAR 2 (SPLL_CHG_STATUS always set, an RLC that answers the clock-gating request, a log of GFX_MACRO_BYPASS_CNTL writes); the BIOS
// and the rest of the driver are FakeAmdR600DpmBios. Checked: the 6.1 table reading for both revisions and every rule that turns voltage
// control off, the 6.2 PWM ranges per device and mode, the activity targets, every register 6.2 programs, the 6.3 state change (UVD clocks
// before or after, forced voltage, forced feedback divider, divider limits, the vertical-blank select, the PWM follow or force, the
// bypass bracket), the display change, disable, the current-clock readout, the thermal interrupt, and the refusals (another engine, PWM
// values that do not fit, not initialised, already running, not running, zero clocks, no dividers, mismatched dividers, a feedback divider
// too large, UVD clocks that fail).
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeAmdR600Alloc.hpp"
#include "FakeAmdR600DpmBios.hpp"
#include "FakeAmdR600PowerPlay.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Rs780Dpm.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;
using namespace amd_r600_test;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

namespace fv = rs780_pm;
constexpr uint32_t kSclkRef = 2700;
constexpr uint32_t kProfile = 0x6FC;
// CG_SPLL_FUNC_CNTL at start: feedback 0x50 at bits 12:5, reference divider field 1, HILEN 1, LOLEN 1, SPLL_CHG_STATUS.
constexpr uint32_t kSpllFunc = (0x50u << 5) | (1u << 2) | (1u << 16) | (1u << 20) | (1u << 29);

struct Board {
  FakeDriverTime time;
  RegisterModel bar{"bar2", 0x10000};
  AmdR600Chip chip;
  AmdR600Mmio mmio;
  std::vector<uint32_t> bypass;   // GFX_MACRO_BYPASS_CNTL values written
  explicit Board(const AmdR600Chip& c) : chip(c), mmio(bar, chip, time) {
    bar.poke(fv::kCgSpllFuncCntl, kSpllFunc);
    bar.define(r6::kCgRlcReqAndRsp).on_write([this](uint64_t v) { if (v == 2) bar.poke(r6::kCgRlcReqAndRsp, 2 | (1u << 4)); });
    bar.define(fv::kGfxMacroBypassCntl).on_write([this](uint64_t v) { bypass.push_back(static_cast<uint32_t>(v)); });
  }
  uint32_t reg(uint32_t offset) const { return static_cast<uint32_t>(bar.peek(offset)); }
  uint32_t profile(uint32_t level) const { return reg(kProfile + 4 * (3 - level)); }
};

// Boot (replaced by the firmware-info clock 60000 and voltages high), a low-high state with UVD clocks, a low-only state.
PpTableSpec spec() {
  PpTableSpec s;
  s.rs780 = true;
  s.state_entry_size = 2;
  s.clocks = {
      {20000, 0, 50000, 1, 0},
      {20000, 0, 50000, 3, 0},
      {30000, 0, 70000, 1, 0},
  };
  s.non_clocks = {{dpm_class::kBoot, 0, 0, 0, 0}, {dpm_class::kSd, 0, 0, 0, 0}, {5, 0, 0, 0, 0}};
  s.states = {{0, {0}}, {1, {1}}, {2, {2}}};
  return s;
}

AmdR600Rs780Info pwm_info() {
  amd_atom::AtomLegacyIntegratedInfo in;
  in.crev = 2;
  in.v2.cycles_in_period = 0x0200;
  in.boot_nb_voltage = 0x90;
  in.max_nb_voltage = 0xA0;
  in.min_nb_voltage = 0x40;
  in.system_config = 0x4;
  in.boot_uma_clock_10khz = 40000;
  AmdR600Rs780Info info;
  CHECK(rs780_system_info(in, &info));
  return info;
}

struct Rig {
  Board board;
  FakeAmdR600Alloc alloc;
  PpOpened pp;
  AmdR600PowerTable table{alloc};
  FakeAmdR600DpmBios bios;
  FakeAmdR600DpmHost host;
  AmdR600Rs780Info info = pwm_info();
  AmdR600Rs780Config config;
  AmdR600Rs780Dpm* dpm = nullptr;

  // `boot_sclk`: the firmware-info default engine clock that replaces the boot state's clocks (20000: feedback 200 fits the 8-bit
  // STEP_0_SPLL_FB_DIV with the fake's dividers; 60000 does not).
  explicit Rig(uint16_t device = 0x9610, Family family = Family::RS780, const PpTableSpec& s = spec(), uint32_t boot_sclk = 20000)
      : board(AmdR600Chip::for_tests(family, device, true)) {
    if (!pp.open(s)) printf("PowerPlay table did not open\n");
    AmdR600PowerInputs in;
    in.default_sclk = boot_sclk;
    in.default_mclk = 40000;
    if (table.parse(board.chip, pp.powerplay, in) != AmdR600PowerStatus::Ok) printf("power table did not parse\n");
    config.sclk_reference_10khz = kSclkRef;
  }
  ~Rig() { delete dpm; }
  AmdR600Rs780Dpm& make() {
    delete dpm;
    dpm = new AmdR600Rs780Dpm(board.mmio, bios, host, table, info, config);
    return *dpm;
  }
  AmdR600Rs780Dpm& running(AmdR600Rs780Display d = {}) {
    AmdR600Rs780Dpm& r = make();
    CHECK(r.init() == AmdR600DpmStatus::Ok);
    CHECK(r.enable(d) == AmdR600DpmStatus::Ok);
    return r;
  }
};

// ---------------------------------------------------------------------------------------------------------------------------------------

void test_system_info() {
  {
    amd_atom::AtomLegacyIntegratedInfo in;
    in.crev = 1;
    in.v1.cycles_in_period = 0x8123;
    in.v1.starting_pwm_high_time = 0x77;
    in.max_nb_voltage = 0x99;
    in.min_nb_voltage = 0x22;
    in.v1.inter_nb_voltage_low = 0x30;
    in.v1.inter_nb_voltage_high = 0x60;
    in.v1.k8_memory_clock_mhz = 400;
    in.system_config = 0x4;   // revision 1 has no mode bit: ignored
    AmdR600Rs780Info info;
    CHECK(rs780_system_info(in, &info));
    CHECK(info.revision == 1 && info.cycles_in_period == 0x8123 && info.invert_pwm && info.boot_voltage == 0x77);
    CHECK(info.max_voltage == 0x99 && info.min_voltage == 0x22 && info.inter_voltage_low == 0x30 && info.inter_voltage_high == 0x60);
    CHECK(info.boot_mclk_10khz == 40000 && !info.pwm_voltage && info.voltage_control && info.gfx_clock_gating);
    in.min_nb_voltage = 0;   // GPIO mode: a zero minimum is allowed
    CHECK(rs780_system_info(in, &info) && info.voltage_control);
    in.min_nb_voltage = 0x9A;   // above the maximum
    CHECK(rs780_system_info(in, &info) && !info.voltage_control);
    in.min_nb_voltage = 0x10;
    in.v1.cycles_in_period = 0;
    CHECK(rs780_system_info(in, &info) && !info.voltage_control);
    in.v1.cycles_in_period = 0x100;
    in.max_nb_voltage = 0;
    in.min_nb_voltage = 0;
    CHECK(rs780_system_info(in, &info) && !info.voltage_control);
  }
  {
    AmdR600Rs780Info info = pwm_info();
    CHECK(info.revision == 2 && info.pwm_voltage && info.voltage_control && !info.invert_pwm);
    CHECK(info.boot_voltage == 0x90 && info.max_voltage == 0xA0 && info.min_voltage == 0x40 && info.boot_mclk_10khz == 40000);
    amd_atom::AtomLegacyIntegratedInfo in;
    in.crev = 2;
    in.v2.cycles_in_period = 0x0200;
    in.max_nb_voltage = 0xA0;
    in.min_nb_voltage = 0;
    in.system_config = 0x4;
    CHECK(rs780_system_info(in, &info) && !info.voltage_control);   // PWM mode needs a minimum
    in.system_config = 0;
    CHECK(rs780_system_info(in, &info) && info.voltage_control && !info.pwm_voltage);
  }
  for (uint8_t crev : {0, 3, 5, 6}) {
    amd_atom::AtomLegacyIntegratedInfo in;
    in.crev = crev;
    in.max_nb_voltage = 5;
    AmdR600Rs780Info info;
    info.max_voltage = 7;
    CHECK(!rs780_system_info(in, &info));
    CHECK(info.max_voltage == 0 && !info.voltage_control);
  }
}

void test_ranges_and_targets() {
  AmdR600Rs780Info info = pwm_info();
  AmdR600Rs780PwmRanges r = rs780_pwm_ranges(0x9614, info);
  CHECK(r.fb_div[0] == 0x8B && r.fb_div[1] == 0x8C && r.fb_div[2] == 0xB5);
  CHECK(r.pwm[0] == 0x40 && r.pwm[1] == 0x40 && r.pwm[2] == 0xA0 && r.pwm[3] == 0xA0);
  for (uint16_t d : {uint16_t{0x9714}, uint16_t{0x9715}}) {
    r = rs780_pwm_ranges(d, info);
    CHECK(r.fb_div[0] == 0x8D && r.fb_div[1] == 0x8E && r.fb_div[2] == 0xBA);
  }
  r = rs780_pwm_ranges(0x9610, info);
  CHECK(r.fb_div[0] == 0x37 && r.fb_div[1] == 0x4B && r.fb_div[2] == 0x8B);
  info.pwm_voltage = false;
  r = rs780_pwm_ranges(0x9610, info);
  CHECK(r.pwm[0] == 0x1A && r.pwm[1] == 0x1A && r.pwm[2] == 0 && r.pwm[3] == 0);
  info.invert_pwm = true;
  r = rs780_pwm_ranges(0x9610, info);
  CHECK(r.pwm[0] == 0 && r.pwm[1] == 0 && r.pwm[2] == 0x1A && r.pwm[3] == 0x1A);

  AmdR600Rs780Targets t = rs780_targets(60);
  CHECK(t.target == 500000 && t.cb[0] == 83333 && t.cb[1] == 166666 && t.cb[2] == 500000 && t.cb[3] == 833333);
  t = rs780_targets(0);
  CHECK(t.target == 500000);
  t = rs780_targets(75);
  CHECK(t.target == 400000 && t.cb[0] == 66666 && t.cb[3] == 666666);

  info = pwm_info();
  CHECK(rs780_pwm_of(AmdR600Rs780Voltage::Low, info) == 0x40);
  CHECK(rs780_pwm_of(AmdR600Rs780Voltage::High, info) == 0xA0);
  CHECK(rs780_pwm_of(AmdR600Rs780Voltage::Unknown, info) == 0xA0);
}

void test_init() {
  {
    Rig r;
    AmdR600Rs780Dpm& d = r.make();
    CHECK(d.enable({}) == AmdR600DpmStatus::NotInitialised);
    CHECK(d.disable() == AmdR600DpmStatus::NotRunning);
    CHECK(d.init() == AmdR600DpmStatus::Ok && d.initialised() && !d.running());
    CHECK(d.current().boot() && d.current().sclk_low == 20000 && d.current().sclk_high == 20000);
  }
  {
    PpTableSpec s;
    s.clocks = {{11000, 40000, 0, 1000, 0}};
    s.non_clocks = {{dpm_class::kBoot, 0, 0, 0, 0}};
    s.states = {{0, {0, 0, 0}}};
    Rig r(0x94C1, Family::RV610, s);
    CHECK(r.make().init() == AmdR600DpmStatus::WrongEngine);
  }
  {
    Rig r;
    r.info.max_voltage = 0x1000;
    CHECK(r.make().init() == AmdR600DpmStatus::FieldOverflow);
    r.info.voltage_control = false;   // the values are not used then
    CHECK(r.make().init() == AmdR600DpmStatus::Ok);
  }
}

void test_enable_registers() {
  Rig r(0x9614);
  r.board.bar.poke(fv::kCgIntgfxMisc, 0xFFF00200);
  AmdR600Rs780Dpm& d = r.running({1, 75});
  const Board& b = r.board;
  CHECK(d.running() && d.display().crtc == 1 && d.display().refresh_hz == 75);
  // Step 2: the BIOS power-saving bits 31:20 cleared, the rest kept.
  CHECK(b.reg(fv::kCgIntgfxMisc) == 0x200);
  // Step 4.
  CHECK(b.reg(r6::kCgBsp) == (0x41EBu | (2u << 16)));
  CHECK(b.reg(r6::kCgRt) == 0 && b.reg(r6::kCgLt) == 0);
  CHECK(r6::kCgGit_CgGicst.take(b.reg(r6::kCgGit)) == 0x200);
  for (uint32_t i = 0; i < 15; ++i) CHECK(b.reg(r6::kCgFfct_0 + 4 * i) == 0);
  CHECK((b.reg(r6::kSclkPwrmgtCntl) & (1u << 8)) == 0);
  CHECK(r6::kCgTpc_Tpcc.take(b.reg(r6::kCgTpc)) == 0x200 && r6::kCgTpc_Tpu.take(b.reg(r6::kCgTpc)) == 0);
  CHECK(r6::kCgSsp_CgSst.take(b.reg(r6::kCgSsp)) == 0xC8 && r6::kCgSsp_CgSstu.take(b.reg(r6::kCgSsp)) == 0);
  CHECK(r6::kCgFcT_FcT.take(b.reg(r6::kCgFcT)) == 0x400 && r6::kCgFcT_FcTu.take(b.reg(r6::kCgFcT)) == 0);
  CHECK(b.reg(r6::kCgVddc3dOor) == (0x100u | (7u << 9)));
  CHECK(b.reg(r6::kCgCtxCgtt3dR) == (0x20u | (0x40u << 9)));
  CHECK(b.reg(r6::kVidRt) == (1000u | (3u << 13) | (3u << 16)));
  // Step 5: ref 1, fb 200, post 0x11, post divider enabled, step time 0xC8, no pulse skipping, valid; 1..19 invalid; MPLL off.
  CHECK(b.reg(0x648) == (0x11u | (200u << 8) | (1u << 16) | (0xC8u << 19)));
  CHECK(b.reg(0x64C) == ((1u << 9) | (1u << 31)));
  for (uint32_t i = 1; i < 20; ++i) CHECK((b.reg(0x64C + 8 * i) & (1u << 31)) == 0);
  CHECK((b.reg(r6::kMclkPwrmgtCntl) & 1u) != 0);
  CHECK(b.reg(r6::kLowerGpioEnable) == 0 && b.reg(r6::kUpperGpioEnable) == 0);
  // Step 6.
  CHECK(b.profile(kDpmLevelLow) == ((1u << 10) | (1u << 11)));
  CHECK(b.profile(kDpmLevelMedium) == (1u << 11) && b.profile(kDpmLevelHigh) == (1u << 11));
  CHECK((b.profile(kDpmLevelCtxsw) & (1u << 10)) == 0);
  CHECK(((b.reg(0x70C) >> 4) & 3) == kDpmLevelLow);
  CHECK(b.reg(r6::kCgFtv) == 0x0303000F);
  // Step 7: running, only the engine clock back to DPM.
  CHECK((b.reg(r6::kGeneralPwrmgt) & 1u) != 0);
  CHECK((b.reg(r6::kSclkPwrmgtCntl) & 1u) == 0 && (b.reg(r6::kMclkPwrmgtCntl) & 1u) != 0);
  // Step 8.
  CHECK(b.reg(fv::kFvthrotSlowClkFeedbackDivReg1) == ((1u << 12) | 110u));
  // Step 9: 0x50 from bits 12:5 (bits 9:2 would give 0x41).
  const uint32_t fb1 = b.reg(fv::kFvthrotFbdivReg1);
  CHECK(fv::kFvthrotFbdivReg1_StartingFeedbackDiv.take(fb1) == 0x50 && (fb1 & (1u << 24)) != 0);
  CHECK(fv::kFvthrotFbdivReg2_ForcedFeedbackDiv.take(b.reg(fv::kFvthrotFbdivReg2)) == 0x50);
  // Step 10 (PWM mode, device 0x9614).
  const uint32_t pwm0 = b.reg(fv::kFvthrotPwmCtrlReg0);
  CHECK(fv::kFvthrotPwmCtrlReg0_StartingPwmHightime.take(pwm0) == 0xA0);
  CHECK(fv::kFvthrotPwmCtrlReg0_NumberOfCyclesInPeriod.take(pwm0) == 0x200);
  CHECK((pwm0 & (1u << 24)) != 0 && (pwm0 & (1u << 25)) == 0);
  CHECK(b.reg(fv::kFvthrotPwmCtrlReg1) == (0x40u | (0xA0u << 12)));
  CHECK(b.reg(fv::kFvthrotPwmUsReg0) == 0x2001 && b.reg(fv::kFvthrotPwmUsReg1) == 0x4003);
  CHECK(b.reg(fv::kFvthrotPwmDsReg0) == 0x2001 && b.reg(fv::kFvthrotPwmDsReg1) == 0x4003);
  CHECK(fv::kFvthrotPwmFeedbackDivReg1_Range0PwmFeedbackDiv.take(b.reg(fv::kFvthrotPwmFeedbackDivReg1)) == 0x8B);
  CHECK(b.reg(fv::kFvthrotPwmFeedbackDivReg2) == (0x8Cu | (0xB5u << 12)));
  CHECK(b.reg(fv::kFvthrotPwmFeedbackDivReg3) == (0x40u | (0x40u << 12)));
  CHECK(b.reg(fv::kFvthrotPwmFeedbackDivReg4) == (0xA0u | (0xA0u << 12)));
  // Steps 11, 12 and 15: voltage and clock scaling on, MINIMUM_CIP 0xF, divisor 0, auto trend.
  const uint32_t cntl = b.reg(fv::kFvthrotCntrlReg);
  CHECK(cntl == ((1u << 31) | (1u << 27) | (1u << 28) | (0xFu << 1)));
  CHECK(fv::kFvthrotFbdivReg2_FbDivTimerVal.take(b.reg(fv::kFvthrotFbdivReg2)) == 0x2710);
  // Step 13.
  for (uint32_t i = 0; i < 5; ++i) CHECK(b.reg(fv::kFvthrotUtc0 + 4 * i) == 0x04010040 && b.reg(fv::kFvthrotDtc0 + 4 * i) == 0x04010040);
  // Step 14 at 75 Hz.
  CHECK(b.reg(fv::kFvthrotTargetReg) == 400000 && b.reg(fv::kFvthrotCb1) == 66666 && b.reg(fv::kFvthrotCb2) == 133333 &&
        b.reg(fv::kFvthrotCb3) == 400000 && b.reg(fv::kFvthrotCb4) == 666666);
  // Step 16.
  CHECK(b.reg(fv::kFvthrotFbUsReg0) == 0x1001 && b.reg(fv::kFvthrotFbUsReg1) == 0x2002 && b.reg(fv::kFvthrotFbDsReg0) == 0x4001 &&
        b.reg(fv::kFvthrotFbDsReg1) == 0x00020010);
  CHECK(fv::kFvthrotFbdivReg1_MaxFeedbackStep.take(fb1) == 1);
  // Step 17.
  CHECK((b.reg(r6::kSclkPwrmgtCntl) & (1u << 10)) != 0);
  CHECK(d.enable({}) == AmdR600DpmStatus::AlreadyRunning);
}

void test_enable_variants() {
  {
    Rig r;
    r.info.pwm_voltage = false;
    r.info.invert_pwm = true;
    r.info.cycles_in_period = 0x8200;
    CHECK(r.running().running());
    const Board& b = r.board;
    CHECK((b.reg(fv::kFvthrotPwmCtrlReg0) & (1u << 25)) != 0);
    CHECK(fv::kFvthrotPwmCtrlReg0_NumberOfCyclesInPeriod.take(b.reg(fv::kFvthrotPwmCtrlReg0)) == 0x200);
    CHECK(b.reg(fv::kFvthrotPwmFeedbackDivReg1) == 0x37 && b.reg(fv::kFvthrotPwmFeedbackDivReg2) == (0x4Bu | (0x8Bu << 12)));
    CHECK(b.reg(fv::kFvthrotPwmFeedbackDivReg3) == 0 && b.reg(fv::kFvthrotPwmFeedbackDivReg4) == (0x1Au | (0x1Au << 12)));
  }
  {
    Rig r;
    r.info.voltage_control = false;
    r.board.bar.poke(fv::kFvthrotPwmCtrlReg1, 0x1234);
    CHECK(r.running().running());
    CHECK(r.board.reg(fv::kFvthrotPwmCtrlReg1) == 0x1234 && r.board.reg(fv::kFvthrotPwmCtrlReg0) == 0);
    CHECK((r.board.reg(fv::kFvthrotCntrlReg) & (1u << 31)) == 0 && (r.board.reg(fv::kFvthrotCntrlReg) & (3u << 27)) == (3u << 27));
    // Refresh rate 0 means 60 Hz.
    CHECK(r.dpm->display().refresh_hz == 60 && r.board.reg(fv::kFvthrotTargetReg) == 500000);
  }
  {
    Rig r;
    r.bios.fail_engine = true;
    AmdR600Rs780Dpm& d = r.make();
    CHECK(d.init() == AmdR600DpmStatus::Ok);
    CHECK(d.enable({}) == AmdR600DpmStatus::NoDividers && !d.running());
    CHECK((r.board.reg(r6::kGeneralPwrmgt) & 1u) == 0);
  }
  {
    Rig r(0x9610, Family::RS780, spec(), 60000);   // feedback 600 does not fit 8 bits
    AmdR600Rs780Dpm& d = r.make();
    CHECK(d.init() == AmdR600DpmStatus::Ok);
    CHECK(d.enable({}) == AmdR600DpmStatus::FieldOverflow && !d.running());
  }
  {
    Rig r;
    r.board.bar.poke(r6::kGeneralPwrmgt, 1);
    AmdR600Rs780Dpm& d = r.make();
    CHECK(d.init() == AmdR600DpmStatus::Ok);
    CHECK(d.enable({}) == AmdR600DpmStatus::AlreadyRunning);
    CHECK(r.board.reg(r6::kCgBsp) == 0);   // refused before the parameters
  }
}

AmdR600PowerState igp_state(uint32_t low, uint32_t high, AmdR600Rs780Voltage vmin, AmdR600Rs780Voltage vmax, uint32_t vclk = 0,
                            uint32_t dclk = 0) {
  AmdR600PowerState s;
  s.sclk_low = low;
  s.sclk_high = high;
  s.min_voltage = vmin;
  s.max_voltage = vmax;
  s.vclk = vclk;
  s.dclk = dclk;
  s.level_count = 1;
  return s;
}

void test_set_state() {
  Rig r;
  AmdR600Rs780Dpm& d = r.running();
  Board& b = r.board;
  using V = AmdR600Rs780Voltage;
  // Boot 20000/20000 high/high -> 20000/50000 low..high, UVD clocks: the high clock rises, so UVD after.
  b.bypass.clear();
  const AmdR600PowerState a = igp_state(20000, 50000, V::Low, V::High, 53300, 40000);
  CHECK(d.set_state(a, {1, 60}) == AmdR600DpmStatus::Ok);
  // Force voltage skipped (boot fixed at high), force divider skipped (boot low == high); limits written, force cleared.
  CHECK(b.reg(fv::kFvthrotFbdivReg0) == (200u | (500u << 12)));
  CHECK((b.reg(fv::kFvthrotFbdivReg1) & (1u << 24)) == 0);
  CHECK(fv::kFvthrotFbdivReg2_ForcedFeedbackDiv.take(b.reg(fv::kFvthrotFbdivReg2)) == 0x50);
  CHECK((b.reg(fv::kCgIntgfxMisc) & (1u << 9)) != 0);   // CRTC 1
  CHECK((b.reg(fv::kFvthrotCntrlReg) & (3u << 27)) == (3u << 27));
  // Step 5: PWM follows the divider.
  CHECK((b.reg(fv::kFvthrotPwmFeedbackDivReg1) & (1u << 12)) != 0);
  CHECK((b.reg(fv::kFvthrotPwmCtrlReg0) & (1u << 24)) == 0);
  CHECK(b.bypass.size() == 2 && b.bypass[0] == 1 && b.bypass[1] == 0);
  CHECK(r.host.events.size() == 1 && r.host.events[0] == "uvd 53300 40000");
  CHECK(d.current().sclk_high == 50000);

  // -> 30000/40000 low/low without UVD: the high clock falls, so UVD first; voltage forced to the maximum, then forced to the minimum.
  b.bypass.clear();
  r.host.events.clear();
  const uint64_t before = b.time.total_delay_us();
  const AmdR600PowerState c = igp_state(30000, 40000, V::Low, V::Low);
  CHECK(d.set_state(c, {0, 60}) == AmdR600DpmStatus::Ok);
  CHECK(r.host.events.size() == 1 && r.host.events[0] == "uvd 0 0");
  CHECK(b.time.total_delay_us() - before >= 5000 + 100 + 100);
  // Force divider ran: the new high clock's 400.
  CHECK(fv::kFvthrotFbdivReg2_ForcedFeedbackDiv.take(b.reg(fv::kFvthrotFbdivReg2)) == 400);
  CHECK(fv::kFvthrotFbdivReg1_StartingFeedbackDiv.take(b.reg(fv::kFvthrotFbdivReg1)) == 400);
  CHECK(b.reg(fv::kFvthrotFbdivReg0) == (300u | (400u << 12)));
  CHECK((b.reg(fv::kFvthrotFbdivReg1) & (1u << 24)) == 0);
  CHECK((b.reg(fv::kCgIntgfxMisc) & (1u << 9)) == 0);   // CRTC 0
  // Equal voltages below the maximum: forced to the minimum PWM, range feedback off (from the forced maximum).
  const uint32_t pwm0 = b.reg(fv::kFvthrotPwmCtrlReg0);
  CHECK(fv::kFvthrotPwmCtrlReg0_StartingPwmHightime.take(pwm0) == 0x40 && (pwm0 & (1u << 24)) != 0);
  CHECK((b.reg(fv::kFvthrotPwmFeedbackDivReg1) & (1u << 12)) == 0);
  // Three bypass brackets: force voltage, force divider, the state's voltage.
  CHECK(b.bypass.size() == 6);
  for (size_t i = 0; i < b.bypass.size(); ++i) CHECK(b.bypass[i] == (i % 2 == 0 ? 1u : 0u));

  // -> the same clocks, fixed high: nothing about clocks; voltage forced to the maximum, step 5 skipped.
  b.bypass.clear();
  const uint32_t limits = b.reg(fv::kFvthrotFbdivReg0);
  CHECK(d.set_state(igp_state(30000, 40000, V::High, V::High), {0, 60}) == AmdR600DpmStatus::Ok);
  CHECK(b.reg(fv::kFvthrotFbdivReg0) == limits);
  CHECK(fv::kFvthrotPwmCtrlReg0_StartingPwmHightime.take(b.reg(fv::kFvthrotPwmCtrlReg0)) == 0xA0);
  CHECK(b.bypass.size() == 2);
  // -> from fixed high: the forced voltage is skipped.
  b.bypass.clear();
  CHECK(d.set_state(igp_state(30000, 40000, V::Low, V::High), {0, 60}) == AmdR600DpmStatus::Ok);
  CHECK(b.bypass.size() == 2 && (b.reg(fv::kFvthrotPwmFeedbackDivReg1) & (1u << 12)) != 0);
  // Equal low and high: no clock scaling turned on (the previous on stays), no limit change since high is not above low.
  b.bar.poke(fv::kFvthrotCntrlReg, 0);
  CHECK(d.set_state(igp_state(35000, 35000, V::Unknown, V::Unknown), {0, 60}) == AmdR600DpmStatus::Ok);
  CHECK((b.reg(fv::kFvthrotCntrlReg) & (3u << 27)) == 0);
  CHECK((b.reg(fv::kFvthrotFbdivReg1) & (1u << 24)) != 0);   // forced divider kept
  CHECK(b.reg(fv::kFvthrotFbdivReg0) == limits);
}

void test_set_state_refusals() {
  using V = AmdR600Rs780Voltage;
  {
    Rig r;
    AmdR600Rs780Dpm& d = r.make();
    CHECK(d.init() == AmdR600DpmStatus::Ok);
    CHECK(d.set_state(igp_state(20000, 30000, V::Low, V::High), {}) == AmdR600DpmStatus::NotRunning);
  }
  {
    Rig r;
    AmdR600Rs780Dpm& d = r.running();
    CHECK(d.set_state(igp_state(0, 30000, V::Low, V::High), {}) == AmdR600DpmStatus::BadState);
    CHECK(d.set_state(igp_state(20000, 0, V::Low, V::High), {}) == AmdR600DpmStatus::BadState);
    r.bios.fail_engine = true;
    CHECK(d.set_state(igp_state(20000, 30000, V::Low, V::High), {}) == AmdR600DpmStatus::NoDividers);
    CHECK(d.current().sclk_high == 20000);
    r.bios.fail_engine = false;
    r.bios.odd_ref_div_clock = 30000;
    CHECK(d.set_state(igp_state(20000, 30000, V::Low, V::High), {}) == AmdR600DpmStatus::DividerMismatch);
    r.bios.odd_ref_div_clock = 0;
    CHECK(d.set_state(igp_state(20000, 500000, V::Low, V::High), {}) == AmdR600DpmStatus::FieldOverflow);
    CHECK(d.current().sclk_high == 20000);
  }
  {
    Rig r;
    AmdR600Rs780Dpm& d = r.running();
    r.host.fail_uvd = true;
    // Rising: the clocks are changed, then the UVD clocks fail.
    CHECK(d.set_state(igp_state(20000, 30000, V::Low, V::High, 100, 200), {}) == AmdR600DpmStatus::UvdClocks);
    CHECK(r.board.reg(fv::kFvthrotFbdivReg0) == (200u | (300u << 12)));
    // Falling: refused before anything.
    const uint32_t limits = r.board.reg(fv::kFvthrotFbdivReg0);
    CHECK(d.set_state(igp_state(20000, 25000, V::Low, V::High, 300, 400), {}) == AmdR600DpmStatus::UvdClocks);
    CHECK(r.board.reg(fv::kFvthrotFbdivReg0) == limits);
  }
}

void test_display_disable_clock() {
  Rig r;
  AmdR600Rs780Dpm& d = r.running();
  Board& b = r.board;
  d.display_configuration({1, 50});
  CHECK(d.display().crtc == 1 && b.reg(fv::kFvthrotTargetReg) == 600000 && b.reg(fv::kFvthrotCb4) == 1000000);
  d.display_configuration({0, 0});
  CHECK(b.reg(fv::kFvthrotTargetReg) == 500000);

  d.enable_thermal_interrupt();
  CHECK(r.host.events.size() == 1 && r.host.events[0] == "thermal on");
  CHECK(r6::kCgThermalInt_DigThermInth.take(b.reg(r6::kCgThermalInt)) == 120 && r6::kCgThermalInt_DigThermIntl.take(b.reg(r6::kCgThermalInt)) == 90);

  b.bar.poke(fv::kFvthrotStatusReg0, 500);
  CHECK(d.current_engine_clock() == 2700u * 500 / (4 * 2));
  b.bar.poke(fv::kFvthrotStatusReg0, 0);
  CHECK(d.current_engine_clock() == 0);

  CHECK(d.disable() == AmdR600DpmStatus::Ok && !d.running());
  CHECK((b.reg(r6::kGeneralPwrmgt) & 1u) == 0);
  CHECK((b.reg(fv::kFvthrotCntrlReg) & ((1u << 27) | (1u << 28) | (1u << 31))) == 0);
  CHECK((b.reg(r6::kSclkPwrmgtCntl) & (1u << 10)) == 0 && b.reg(r6::kGrbmPwrCntl) == 1);
  CHECK(r.host.events.back() == "thermal off");
  CHECK(d.disable() == AmdR600DpmStatus::NotRunning);

  // An external sensor only: no thermal interrupt.
  Rig e;
  e.config.thermal = AmdR600ThermalSource::External;
  e.running().enable_thermal_interrupt();
  CHECK(e.host.events.empty());
  // An RLC that never answers: disable still stops, reports the timeout.
  Rig t;
  AmdR600Rs780Dpm& td = t.running();
  t.board.bar.define(r6::kCgRlcReqAndRsp).on_write([](uint64_t) {});
  CHECK(td.disable() == AmdR600DpmStatus::Timeout && !td.running());
  CHECK((t.board.reg(r6::kGeneralPwrmgt) & 1u) == 0);
}

}  // namespace

int main() {
  test_system_info();
  test_ranges_and_targets();
  test_init();
  test_enable_registers();
  test_enable_variants();
  test_set_state();
  test_set_state_refusals();
  test_display_disable_clock();
  if (g_failed != 0) {
    printf("AmdR600Rs780DpmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600Rs780DpmTest: passed\n");
  return 0;
}
