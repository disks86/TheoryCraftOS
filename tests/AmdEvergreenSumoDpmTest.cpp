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

// Sumo/Palm hardware DPM of docs/Hardware/AMD/EvergreenNorthernIslands.md 15.7.3 and 15.7.5 against a register model: the rules
// written again here from the document (sleep dividers, asi, AT, the adjust rules for normal, battery, video, boost and thermal
// states), setup (the ACPI level), the enable order with every register value worked out by hand, the late enable (GIT, GRSD, the
// three power-gating steps of Sumo and Palm with their service requests, MGCG, the gating enables), the state change (levels, valid
// bits, voltage indices, sleep dividers, GNB slow, WL, BSP, AT, NB P-state 1, the alternative VDDNB notifications, the UVD clocks before
// or after with power gating around them, the boost level and TDP limits), disable, the thermal range, the current clock, and the
// failure paths (DPM already on, level 0 never reached, forced mode not taken, no divider, bad levels, a failed service request, UVD
// clocks failing, an empty thermal range), with a multi-thread case.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdEvergreenGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSumoDpm.hpp"

using namespace hardware::amd_evergreen;
using drivertest::FakeAmdEvergreenGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kSumo = 0x9640, kSumo2 = 0x9642, kPalm = 0x9802;
constexpr uint32_t kGfxIntReq = 0x120, kGfxIntStatus = 0x124;
constexpr uint32_t kCgSclkStatus = 0x604, kGeneralPwrmgt = 0x63C, kSclkPwrmgt = 0x644, kProfileIndex = 0x66C;
constexpr uint32_t kDpmCtrl = 0x684, kDpmCtrl2 = 0x688, kGcoor = 0x68C, kFtv = 0x690, kFfct0 = 0x694, kGit = 0x6D8;
constexpr uint32_t kDpmCtrl3 = 0x6E0, kSsp = 0x6E8, kAcpiCntl = 0x70C, kDpmCtrl4 = 0x71C, kDpmCtrl5 = 0x720, kDpmCtrl6 = 0x724;
constexpr uint32_t kAt0 = 0x728, kAt1 = 0x72C, kAt2 = 0x730, kThermalInt = 0x734, kAt3 = 0x738, kAt7 = 0x748, kBsp0 = 0x750;
constexpr uint32_t kCgVoltage = 0x770, kAcpiVoltage = 0x780, kDpmVoltage = 0x788, kPwrGating = 0x7AC;
constexpr uint32_t kLocal0 = 0x7D0, kLocal1 = 0x7D4, kDeepSleep = 0x818, kDeepSleep2 = 0x81C, kScratch2 = 0x824, kDpmCtrl11 = 0x830;
constexpr uint32_t kGbAddrConfig = 0x98F8;
// RCU.
constexpr uint32_t kRcuFw = 0x30C, kRcuSeq0 = 0x408, kRcuSeq1 = 0x40C, kRcuPg = 0x410, kRcuAltVddnb = 0x430, kRcuLclk = 0x434;
constexpr uint32_t kRcuPg2 = 0x4A0, kRcuPg3 = 0x4A4, kRcuPg4 = 0x4A8, kRcuPg5 = 0x504, kRcuBoostDisable = 0x508;
constexpr uint32_t kRcuTimer = 0x50C, kTdp01 = 0x514, kTdp23 = 0x518, kTdp47 = 0x51C, kTdpPg = 0x520, kGnbTdp = 0x540;
constexpr uint32_t kBoostMargin = 0x544, kThrottleMargin = 0x548;

constexpr uint32_t kXclk = 10000;   // 100 MHz

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

// The u/p helper written again from the document: ic = i x r / 100, bc = bits of ic >> b, u = (bc + 1) / 2, p = ic / 4^u.
void up(uint32_t i, uint32_t r, uint32_t b, uint32_t* p, uint32_t* u) {
  const uint64_t ic = uint64_t{i} * r / 100;
  uint64_t v = ic >> b;
  uint32_t bits = 0;
  while (v) {
    ++bits;
    v >>= 1;
  }
  *u = (bits + 1) / 2;
  *p = static_cast<uint32_t>(ic / (uint64_t{1} << (2 * *u)));
}

// The engine PLL: post divider = 160000 / clock, failing for one clock.
class FakePll final : public IAmdEvergreenEnginePll {
 public:
  bool engine_post_divider(uint32_t clock, uint32_t* divider) override {
    if (clock == fail_clock) return false;
    *divider = clock >= 160000 ? 1 : 160000 / clock;
    return true;
  }
  uint32_t fail_clock = ~0u;
};
uint32_t div_of(uint32_t clock) { return clock >= 160000 ? 1 : 160000 / clock; }

// The UVD clocks: records each call and CG_PWR_GATING_CNTL.DYN_PWR_DOWN_EN at the time.
class FakeUvd final : public hardware::amd_radeon::IAmdRadeonUvdClocks {
 public:
  explicit FakeUvd(FakeAmdEvergreenGpu& gpu) : gpu(gpu) {}
  bool set_uvd_clocks(uint32_t vclk, uint32_t dclk) override {
    calls.push_back({vclk, dclk, static_cast<uint32_t>(gpu.mmio.peek(kPwrGating) & 1), static_cast<uint32_t>(gpu.mmio.write_count())});
    return ok;
  }
  struct Call {
    uint32_t vclk, dclk, pg, writes_before;
  };
  FakeAmdEvergreenGpu& gpu;
  std::vector<Call> calls;
  bool ok = true;
};

// GFX_INT_REQ / GFX_INT_STATUS: every request latches, is acknowledged and done (unless `done` is off).
struct SumoSmu {
  explicit SumoSmu(FakeAmdEvergreenGpu& gpu) : gpu(gpu) {
    gpu.mmio.poke(kGfxIntStatus, 0x2);
    gpu.mmio.define(kGfxIntReq).on_write([this](uint64_t v) {
      if (v & 1) {
        requests.push_back(static_cast<uint32_t>((v >> 1) & 0xFF));
        rcu_pg_at_request.push_back(this->gpu.rcu.get(kRcuPg));
        this->gpu.mmio.poke(kGfxIntStatus, done ? 0x3u : 0x1u);
      }
    });
  }
  FakeAmdEvergreenGpu& gpu;
  bool done = true;
  std::vector<uint32_t> requests;
  std::vector<uint32_t> rcu_pg_at_request;
};

struct Board {
  explicit Board(uint16_t device = kSumo) : gpu(chip(device)), smu(gpu), uvd(gpu), dpm(gpu.hw, pll, uvd) {
    gpu.mmio.poke(kCgSclkStatus, 0x4);   // SCLK_OVERCLK_DETECT
    gpu.rcu.set(kRcuFw, 0x00010D00);
  }
  SumoDpmConfig config() {
    SumoDpmConfig c = sumo_default_config(gpu.chip.family(), 3);
    c.xclk_10khz = kXclk;
    c.boot.sclk_10khz = 20000;
    c.boot.vddc_index = 2;
    c.min_sclk_10khz = 10000;
    c.valid_sclk_10khz[0] = 8000, c.valid_sclk_10khz[1] = 12000, c.valid_sclk_10khz[2] = 40000;
    c.valid_sclk_count = 3;
    return c;
  }
  FakeAmdEvergreenGpu gpu;
  SumoSmu smu;
  FakePll pll;
  FakeUvd uvd;
  AmdEvergreenSumoDpm dpm;
};

SumoState make_state(std::initializer_list<uint32_t> clocks) {
  SumoState s;
  for (const uint32_t c : clocks) {
    SumoLevel& l = s.levels[s.count];
    l.sclk_10khz = c;
    l.vddc_index = static_cast<uint8_t>(s.count & 3);
    sumo_sleep_dividers(c, 10000, true, &l.ss_divider, &l.ds_divider);
    l.allow_gnb_slow = s.count != 0;
    l.tdp_limit = static_cast<uint16_t>(0x100 + s.count);
    ++s.count;
  }
  return s;
}

// ---- rules

void rules() {
  uint8_t ss = 9, ds = 9;
  // 30000 with the self-refresh minimum 10000: ss from 10000 -> 30000 / 2 = 15000 (id 1; / 4 = 7500 < 10000); ds from 800 -> id 5
  // (937); ds above ss + 1 -> 2; ss 1 != 2 stays.
  sumo_sleep_dividers(30000, 10000, true, &ss, &ds);
  CHECK(ss == 1 && ds == 2);
  // 30000 with no self-refresh minimum: ss = ds = 5 -> ss 4.
  sumo_sleep_dividers(30000, 0, true, &ss, &ds);
  CHECK(ss == 4 && ds == 5);
  // 1600: ss id 1 (800), ds id 1 -> equal, ss 1 not above 1 -> 1 / 1.
  sumo_sleep_dividers(1600, 0, true, &ss, &ds);
  CHECK(ss == 1 && ds == 1);
  // 15000 with the minimum 10000: ss 0 (15000 / 2 < 10000) -> both 0.
  sumo_sleep_dividers(15000, 10000, true, &ss, &ds);
  CHECK(ss == 0 && ds == 0);
  sumo_sleep_dividers(30000, 0, false, &ss, &ds);
  CHECK(ss == 0 && ds == 0);
  CHECK(sumo_asi(60000) == 109 && sumo_asi(0) == 0);
  // AT: m_a = 109 x 30000 / 100 = 32700; R = 32700 x 70 / 100 = 22890, L = 32700 x 20 / 100 = 6540 (level 1).
  CHECK(sumo_activity_threshold(109, 30000, 1) == (22890u | (6540u << 16)));
  // Level 0: L 0; level 4: R 100 %.
  CHECK(sumo_activity_threshold(109, 30000, 0) == 22890u);
  CHECK(sumo_activity_threshold(109, 60000, 4) == (65400u | (13080u << 16)));
  // Saturated at 16 bits.
  CHECK((sumo_activity_threshold(65535, 60000, 4) & 0xFFFF) == 0xFFFF);
  {
    const SumoDpmConfig palm = sumo_default_config(Family::Palm, 2);
    CHECK(!palm.gfx_power_gating && palm.no_gfx_power_gating_in_uvd);
    CHECK(!sumo_default_config(Family::Palm, 3).no_gfx_power_gating_in_uvd);
    const SumoDpmConfig sumo = sumo_default_config(Family::Sumo, 0);
    CHECK(sumo.gfx_power_gating && !sumo.no_gfx_power_gating_in_uvd && sumo.sclk_deep_sleep && sumo.htc_celsius == 203);
  }
  CHECK(std::string(sumo_dpm_status_name(SumoDpmStatus::NotForced)) == "forced mode not taken");
}

void adjust() {
  Board b;
  SumoDpmConfig c = b.config();
  SumoRequest r;
  r.count = 3;
  r.levels[0].sclk_10khz = 5000;   // below the minimum: raised to 12000 (the first valid clock >= 10000)
  r.levels[1].sclk_10khz = 30000;
  r.levels[2].sclk_10khz = 60000;
  r.levels[2].vddc_index = 3;
  r.classification = 3;            // balanced
  r.vclk_10khz = 1, r.dclk_10khz = 2;
  SumoState s;
  CHECK(sumo_adjust_state(c, r, nullptr, &s) == SumoAdjustStatus::Ok);
  CHECK(s.count == 3 && s.levels[0].sclk_10khz == 12000 && s.levels[2].vddc_index == 3);
  CHECK(!s.force_nbps1 && !s.boost && !s.uvd && s.vclk_10khz == 1 && s.dclk_10khz == 2);
  // GNB slow on every level but the top.
  CHECK(s.levels[0].allow_gnb_slow && s.levels[1].allow_gnb_slow && !s.levels[2].allow_gnb_slow);
  // 12000 with minimum 10000: ss 0 -> 0 / 0. 30000: 1 / 2. 60000: ss 2 (15000), ds 5 -> 3.
  CHECK(s.levels[0].ss_divider == 0 && s.levels[0].ds_divider == 0);
  CHECK(s.levels[1].ss_divider == 1 && s.levels[1].ds_divider == 2);
  CHECK(s.levels[2].ss_divider == 2 && s.levels[2].ds_divider == 3);
  // No valid table: the minimum itself; a minimum above every entry: the last one.
  {
    SumoDpmConfig c2 = c;
    c2.valid_sclk_count = 0;
    CHECK(sumo_adjust_state(c2, r, nullptr, &s) == SumoAdjustStatus::Ok && s.levels[0].sclk_10khz == 10000);
    c2 = c;
    c2.min_sclk_10khz = 50000;
    CHECK(sumo_adjust_state(c2, r, nullptr, &s) == SumoAdjustStatus::Ok && s.levels[0].sclk_10khz == 40000);
  }
  // Battery, SD and HD: NB P-state 1 forced, GNB slow everywhere.
  for (const uint16_t cls : {uint16_t{1}, uint16_t{0x8003}, uint16_t{0x4003}}) {
    r.classification = cls;
    CHECK(sumo_adjust_state(c, r, nullptr, &s) == SumoAdjustStatus::Ok);
    CHECK(s.force_nbps1 && s.levels[0].allow_gnb_slow && s.levels[2].allow_gnb_slow);
  }
  // UVD and MVC: no GNB slow.
  r.classification = 0x0403;
  CHECK(sumo_adjust_state(c, r, nullptr, &s) == SumoAdjustStatus::Ok && s.uvd && !s.levels[0].allow_gnb_slow);
  r.classification = 3, r.classification2 = 0x4;
  CHECK(sumo_adjust_state(c, r, nullptr, &s) == SumoAdjustStatus::Ok && !s.uvd && !s.levels[1].allow_gnb_slow);
  r.classification2 = 0;
  // Performance: boost only when the board has it.
  r.classification = 5;
  CHECK(sumo_adjust_state(c, r, nullptr, &s) == SumoAdjustStatus::Ok && !s.boost);
  c.boost.enabled = true;
  CHECK(sumo_adjust_state(c, r, nullptr, &s) == SumoAdjustStatus::Ok && s.boost);
  // Thermal: level 0 at the current level 0 voltage, its clock capped at the current one; nothing else touched.
  {
    SumoRequest t;
    t.count = 1;
    t.levels[0].sclk_10khz = 50000;
    t.levels[0].vddc_index = 3;
    t.classification = 0x10 | 5;
    SumoState now = make_state({30000, 40000});
    now.levels[0].vddc_index = 1;
    CHECK(sumo_adjust_state(c, t, &now, &s) == SumoAdjustStatus::Ok);
    CHECK(s.count == 1 && s.levels[0].sclk_10khz == 30000 && s.levels[0].vddc_index == 1 && !s.boost && !s.force_nbps1);
    CHECK(s.levels[0].ss_divider == 1 && s.levels[0].ds_divider == 2);
    // Without a current state: the boot level (20000, index 2).
    CHECK(sumo_adjust_state(c, t, nullptr, &s) == SumoAdjustStatus::Ok && s.levels[0].sclk_10khz == 20000 && s.levels[0].vddc_index == 2);
  }
  // Bad requests.
  SumoRequest bad = r;
  bad.count = 0;
  CHECK(sumo_adjust_state(c, bad, nullptr, &s) == SumoAdjustStatus::BadLevels);
  bad.count = 6;
  CHECK(sumo_adjust_state(c, bad, nullptr, &s) == SumoAdjustStatus::BadLevels);
  bad = r;
  bad.levels[1].vddc_index = 4;
  CHECK(sumo_adjust_state(c, bad, nullptr, &s) == SumoAdjustStatus::BadLevels);
  bad = r;
  bad.levels[1].sclk_10khz = 0;
  CHECK(sumo_adjust_state(c, bad, nullptr, &s) == SumoAdjustStatus::BadLevels);
  bad = r;
  bad.levels[2].tdp_limit = 0x1000;
  CHECK(sumo_adjust_state(c, bad, nullptr, &s) == SumoAdjustStatus::BadLevels);
}

// ---- setup and enable

void setup() {
  {
    Board b;
    b.gpu.mmio.poke(kAcpiVoltage, 0x100 | 0x3);
    CHECK(b.dpm.setup(b.config()) == SumoDpmStatus::Ok);
    CHECK((b.gpu.mmio.peek(kAcpiCntl) & 0x7F) == div_of(20000));
    CHECK(b.gpu.mmio.peek(kAcpiVoltage) == 0x3);
    CHECK((b.gpu.mmio.peek(kGeneralPwrmgt) & 0x2) == 0x2);
    CHECK(b.dpm.firmware_version() == 0x00010D00);
    CHECK(b.dpm.current().count == 1 && b.dpm.current().levels[0].sclk_10khz == 20000);
  }
  {
    Board b;
    SumoDpmConfig c = b.config();
    b.pll.fail_clock = 20000;
    const uint64_t before = b.gpu.mmio.write_count();
    CHECK(b.dpm.setup(c) == SumoDpmStatus::NoDivider);
    CHECK(b.gpu.mmio.write_count() == before);
    c.boot.vddc_index = 4;
    CHECK(b.dpm.setup(c) == SumoDpmStatus::BadLevels);
    c = b.config();
    c.boost.enabled = true;   // a boost clock of 0
    CHECK(b.dpm.setup(c) == SumoDpmStatus::BadLevels);
    // A divider above the 7-bit field.
    b.pll.fail_clock = ~0u;
    c = b.config();
    c.boot.sclk_10khz = 1000;   // 160000 / 1000 = 160
    CHECK(b.dpm.setup(c) == SumoDpmStatus::NoDivider);
  }
}

void enable() {
  Board b;
  b.gpu.mmio.poke(kDpmCtrl, 0x80808080);        // levels 0-3 valid from the firmware
  b.gpu.mmio.poke(kDpmCtrl2, 0x80808080);       // 4-7
  b.gpu.mmio.poke(kDpmCtrl4, 0xF00000FF);
  b.gpu.mmio.poke(kCgVoltage, 0x8);             // CG_VOLTAGE_EN
  b.gpu.mmio.poke(kDpmCtrl3, 0x10000);          // GNB_THERMTHRO set: cleared with the TTT
  b.gpu.mmio.poke(kDeepSleep, 0x8 | 0xFFF0);    // R_DIS, HS
  b.gpu.mmio.poke(kDeepSleep2, 0xFFFFFFFF);
  CHECK(b.dpm.setup(b.config()) == SumoDpmStatus::Ok);
  b.gpu.mmio.clear_log();
  CHECK(b.dpm.enable() == SumoDpmStatus::Ok);
  CHECK(b.dpm.enabled());
  // Level 0: the boot divider (still valid), the voltage index 2, levels 1-7 invalid.
  CHECK(b.gpu.mmio.peek(kDpmCtrl) == (0x80u | div_of(20000)));
  CHECK(b.gpu.mmio.peek(kDpmCtrl2) == 0);
  CHECK((b.gpu.mmio.peek(kDpmVoltage) & 0x3) == 2 && (b.gpu.mmio.peek(kDpmVoltage) & 0x10000) != 0);
  CHECK((b.gpu.mmio.peek(kDpmCtrl4) & 0xFF) == 0);
  // BSP of the boot clock: asi = 6553500 / 20000 = 327 -> u/p(327, 10000, 16).
  uint32_t p = 0, u = 0;
  up(327, kXclk, 16, &p, &u);
  CHECK(b.gpu.mmio.peek(kBsp0) == (p | (u << 16)));
  // TP.
  CHECK(b.gpu.mmio.peek(kFfct0) == (0x48u | (0x48u << 10)));
  for (uint32_t i = 1; i < 15; ++i) CHECK(b.gpu.mmio.peek(kFfct0 + i * 4) == (0x44u | (0x44u << 10)));
  // The activity monitor reset before TP and the boot AT, released after; FIR_FORCE_TREND_SEL cleared (automatic).
  CHECK(b.gpu.mmio.wrote_in_order({{kSclkPwrmgt, 0x10}, {kFfct0, 0x48}, {kAt0, 0xFFFF}, {kSclkPwrmgt, 0}}));
  CHECK(b.gpu.mmio.peek(kAt0) == 0xFFFF);
  // TTP: u/p(1000, xclk, 16) into TT_TP 18:3 and TT_TU 26:19; TTT 203 + 49.
  up(1000, kXclk, 16, &p, &u);
  CHECK((b.gpu.mmio.peek(kDpmCtrl5) & ~7u) == ((p << 3) | (u << 19)) && (b.gpu.mmio.peek(kDpmCtrl5) & 7u) == 0);
  const uint32_t ctrl3 = static_cast<uint32_t>(b.gpu.mmio.peek(kDpmCtrl3));
  CHECK(((ctrl3 >> 8) & 0xFF) == 252 && (ctrl3 & 0x10000) == 0);
  // DC timeout: u/p(100000, xclk, 14) into DC_HDC 27:14 and DC_HU 31:28.
  up(100000, kXclk, 14, &p, &u);
  CHECK((b.gpu.mmio.peek(kDpmCtrl4) & 0xFFFFC000u) == ((p << 14) | (u << 28)));
  // Voltage scaling on, SSTP, VC, CNB override, DPM on.
  CHECK((b.gpu.mmio.peek(kCgVoltage) & 0x8) == 0);
  up(8, kXclk, 16, &p, &u);
  CHECK(b.gpu.mmio.peek(kSsp) == (p | (u << 16)));
  CHECK(b.gpu.mmio.peek(kFtv) == 0x30033);
  CHECK((ctrl3 & (1u << 17)) != 0 && (ctrl3 & (1u << 18)) != 0);
  // DPM started after the VC and before deep sleep.
  CHECK(b.gpu.mmio.wrote_in_order({{kFtv, 0x30033}, {kDpmCtrl3, ctrl3}, {kDeepSleep2, 0xFF0}}));
  // Deep sleep: R_DIS off, HS 1; DEEP_SLEEP_CNTL2 = INOUT_C bits only.
  CHECK((b.gpu.mmio.peek(kDeepSleep) & 0xFFF8) == 0x10);
  CHECK(b.gpu.mmio.peek(kDeepSleep2) == 0xFF0);
  // No boost: no service request.
  CHECK(b.smu.requests.empty());
  // Already enabled.
  CHECK(b.dpm.enable() == SumoDpmStatus::AlreadyEnabled);
  CHECK(b.gpu.mmio.violations().empty());
}

void enable_failures() {
  {
    // Level 0 never reached: the sequence still ends (deep sleep written), NotEntered reported.
    Board b;
    b.gpu.mmio.poke(kProfileIndex, 1u << 15);
    CHECK(b.dpm.setup(b.config()) == SumoDpmStatus::Ok);
    CHECK(b.dpm.enable() == SumoDpmStatus::NotEntered);
    CHECK(b.gpu.mmio.writes_to(kDeepSleep2).size() == 1 && b.gpu.time.total_delay_us() >= 100000);
    CHECK(b.dpm.enabled());
  }
  {
    // Boost: the timer and service 20.
    Board b;
    b.gpu.rcu.set(kRcuLclk, 2u << 4);   // prescaler 2
    SumoDpmConfig c = b.config();
    c.boost = {true, 70000, 3, 0x123, 0x456, 0x789, 11, 22};
    CHECK(b.dpm.setup(c) == SumoDpmStatus::Ok);
    CHECK(b.dpm.enable() == SumoDpmStatus::Ok);
    // period = 100 x (10000 / 100 / 16) = 600.
    CHECK(b.gpu.rcu.get(kRcuTimer) == ((600u << 16) | (2u << 4)));
    CHECK(b.gpu.rcu.get(kBoostMargin) == 11 && b.gpu.rcu.get(kThrottleMargin) == 22);
    CHECK(b.gpu.rcu.get(kGnbTdp) == 0x789 && b.gpu.rcu.get(kTdpPg) == 0x456);
    CHECK(b.smu.requests == std::vector<uint32_t>{20});
  }
  {
    Board b;
    SumoDpmConfig c = b.config();
    c.boost = {true, 70000, 3, 0x123, 0x456, 0x789, 11, 22};
    b.smu.done = false;
    CHECK(b.dpm.setup(c) == SumoDpmStatus::Ok);
    CHECK(b.dpm.enable() == SumoDpmStatus::SmuFailed);
  }
  {
    // A boot clock without a divider at enable: nothing written.
    Board b;
    CHECK(b.dpm.setup(b.config()) == SumoDpmStatus::Ok);
    b.pll.fail_clock = 20000;
    const uint64_t before = b.gpu.mmio.write_count();
    CHECK(b.dpm.enable() == SumoDpmStatus::NoDivider && b.gpu.mmio.write_count() == before && !b.dpm.enabled());
  }
  {
    // No auto throttle, no deep sleep: TTP/TTT and deep sleep untouched.
    Board b;
    SumoDpmConfig c = b.config();
    c.auto_thermal_throttle = false;
    c.sclk_deep_sleep = false;
    CHECK(b.dpm.setup(c) == SumoDpmStatus::Ok);
    CHECK(b.dpm.enable() == SumoDpmStatus::Ok);
    CHECK(b.gpu.mmio.writes_to(kDpmCtrl5).size() == 1);   // only the boot-up level field
    CHECK(b.gpu.mmio.writes_to(kDeepSleep2).empty());
  }
}

// ---- late enable

void late_enable() {
  for (const uint16_t device : {kSumo, kPalm}) {
    Board b(device);
    SumoDpmConfig c = b.config();
    c.gfx_power_gating = true;   // on Palm too, to see its sequence
    const bool palm = device == kPalm;
    CHECK(b.dpm.late_enable() == SumoDpmStatus::NotEnabled);
    CHECK(b.dpm.setup(c) == SumoDpmStatus::Ok);
    CHECK(b.dpm.enable() == SumoDpmStatus::Ok);
    b.gpu.rcu.set(kRcuPg, 0xFFFFFFFF);
    b.gpu.mmio.poke(kLocal0, 0xFFFFFFFF);
    b.gpu.mmio.poke(kLocal1, 0xFFFFFFFF);
    b.gpu.mmio.clear_log();
    CHECK(b.dpm.late_enable() == SumoDpmStatus::Ok);
    uint32_t p = 0, u = 0;
    up(19, kXclk, 16, &p, &u);
    CHECK((b.gpu.mmio.peek(kGit) & 0xFFFF) == p);
    up(1, kXclk, 14, &p, &u);
    CHECK(b.gpu.mmio.peek(kGcoor) == (64u | (p << 9) | (u << 23)));
    CHECK(b.gpu.mmio.peek(kScratch2) == 0x01B60A17);
    up(100, kXclk, 16, &p, &u);
    CHECK((b.gpu.mmio.peek(kPwrGating) & 0x0FFFFF00u) == ((p << 8) | (u << 24)));
    up(1, kXclk, 16, &p, &u);
    CHECK((b.gpu.mmio.peek(kCgVoltage) & 0x0FFFFF00u) == ((p << 8) | (u << 24)));
    CHECK(b.gpu.rcu.get(kRcuSeq0) == (palm ? 0x10103210u : 0x76543210u));
    CHECK(b.gpu.rcu.get(kRcuSeq1) == (palm ? 0x10101010u : 0xFEDCBA98u));
    // Three PG-init requests, after the PGS 1, 4 and 5 steps.
    CHECK(b.smu.requests == (std::vector<uint32_t>{1, 1, 1}));
    CHECK(b.smu.rcu_pg_at_request.size() == 3);
    const uint32_t pcp = palm ? 0x7700u : 0xF00u;   // Palm: 0x77 at bit 8 (bits 14:12 set beyond the field); Sumo keeps the old 0xF
    const uint32_t keep = 0xFFFFFFFFu & ~(0x6u | (0x1Fu << 3) | (0xFu << 28)) & ~0xF00u;   // RSVD, PCV, PGS and PCP replaced
    const auto pg = [&](uint32_t pcv, uint32_t pgs) { return (keep | pcp | (pcv << 3) | (pgs << 28) | 1u); };
    CHECK(b.smu.rcu_pg_at_request[0] == pg(palm ? 4 : 16, 1));
    CHECK(b.smu.rcu_pg_at_request[1] == pg(palm ? 4 : 16, 4));
    CHECK(b.smu.rcu_pg_at_request[2] == pg(palm ? 4 : 11, 5));
    CHECK(b.gpu.rcu.get(kRcuPg2) == ((palm ? 113u : 113u) | (50u << 16)));
    CHECK(b.gpu.rcu.get(kRcuPg3) == ((palm ? 22u : 50u) | (50u << 16)));
    CHECK(b.gpu.rcu.get(kRcuPg4) == (palm ? (10u | (4u << 16)) : (50u | (50u << 16))));
    CHECK(b.gpu.rcu.get(kRcuPg5) == (palm ? 0xA02u : 0u));
    // MGCG on: the owned bits 0; graphics CG and PG on.
    CHECK(b.gpu.mmio.peek(kLocal0) == ~0xE5BFFFFFu && b.gpu.mmio.peek(kLocal1) == ~0xEFFF07FFu);
    CHECK((b.gpu.mmio.peek(kSclkPwrmgt) & 0x80) != 0 && (b.gpu.mmio.peek(kPwrGating) & 1) != 0);
  }
  {
    // Palm's step-1 values before the step-4 overwrite: MPPU 247 and DPPU 10 at the first request.
    Board b(kPalm);
    SumoDpmConfig c = b.config();
    c.gfx_power_gating = true;
    std::vector<uint32_t> pg2_at, pg3_at;
    b.gpu.mmio.define(kGfxIntReq).on_write([&](uint64_t v) {
      if (v & 1) {
        pg2_at.push_back(b.gpu.rcu.get(kRcuPg2));
        pg3_at.push_back(b.gpu.rcu.get(kRcuPg3));
        b.gpu.mmio.poke(kGfxIntStatus, 0x3);
      }
    });
    CHECK(b.dpm.setup(c) == SumoDpmStatus::Ok);
    CHECK(b.dpm.enable() == SumoDpmStatus::Ok);
    CHECK(b.dpm.late_enable() == SumoDpmStatus::Ok);
    CHECK(pg2_at == (std::vector<uint32_t>{247u | (50u << 16), 113u | (50u << 16), 113u | (50u << 16)}));
    CHECK(pg3_at == (std::vector<uint32_t>{10u | (50u << 16), 16u | (50u << 16), 22u | (50u << 16)}));
  }
  {
    // Palm by default: no power gating, no requests.
    Board b(kPalm);
    CHECK(b.dpm.setup(b.config()) == SumoDpmStatus::Ok);
    CHECK(b.dpm.enable() == SumoDpmStatus::Ok);
    CHECK(b.dpm.late_enable() == SumoDpmStatus::Ok);
    CHECK(b.smu.requests.empty() && (b.gpu.mmio.peek(kPwrGating) & 1) == 0 && b.gpu.rcu.writes(kRcuSeq0) == 0);
  }
  {
    // A request that never completes: SmuFailed, the enables still written.
    Board b(kSumo2);
    b.smu.done = false;
    CHECK(b.dpm.setup(b.config()) == SumoDpmStatus::Ok);
    CHECK(b.dpm.enable() == SumoDpmStatus::Ok);
    CHECK(b.dpm.late_enable() == SumoDpmStatus::SmuFailed);
    CHECK(b.smu.requests.size() == 3 && (b.gpu.mmio.peek(kPwrGating) & 1) != 0);
  }
}

// ---- state change

void set_state() {
  Board b;
  b.gpu.mmio.poke(kDpmCtrl, 0x80808080);
  b.gpu.mmio.poke(kDpmCtrl2, 0x80808080);
  CHECK(b.dpm.set_state(make_state({30000})) == SumoDpmStatus::NotEnabled);
  CHECK(b.dpm.setup(b.config()) == SumoDpmStatus::Ok);
  CHECK(b.dpm.enable() == SumoDpmStatus::Ok);
  CHECK(b.dpm.late_enable() == SumoDpmStatus::Ok);
  // Four levels.
  SumoState four = make_state({20000, 30000, 40000, 60000});
  four.vclk_10khz = 100, four.dclk_10khz = 200;
  b.gpu.mmio.clear_log();
  const size_t uvd_before = b.uvd.calls.size();
  CHECK(b.dpm.set_state(four) == SumoDpmStatus::Ok);
  // The top clock rises (20000 -> 60000): the UVD clocks after the engine, with power gating off around them and on again.
  CHECK(b.uvd.calls.size() == uvd_before + 1 && b.uvd.calls.back().vclk == 100 && b.uvd.calls.back().dclk == 200);
  CHECK(b.uvd.calls.back().pg == 0 && (b.gpu.mmio.peek(kPwrGating) & 1) != 0);
  CHECK(b.gpu.mmio.peek(kDpmCtrl) ==
        (0x80808080u | div_of(20000) | (div_of(30000) << 8) | (div_of(40000) << 16) | (div_of(60000) << 24)));
  CHECK(b.gpu.mmio.peek(kDpmCtrl2) == 0);
  CHECK((b.gpu.mmio.peek(kDpmVoltage) & 0xFF) == (0u | (1u << 2) | (2u << 4) | (3u << 6)));
  // Sleep dividers (minimum 10000): 20000 -> ss 1, ds 4 -> 2; 30000 -> 1/2; 40000 -> ss 2, ds 5 -> 3; 60000 -> 2/3.
  uint32_t ss = 0, ds = 0;
  const uint8_t ss_ids[4] = {1, 1, 2, 2}, ds_ids[4] = {2, 2, 3, 3};
  for (uint32_t i = 0; i < 4; ++i) {
    ss |= uint32_t{ss_ids[i]} << (i * 3);
    ds |= uint32_t{ds_ids[i]} << (i * 3);
  }
  CHECK((b.gpu.mmio.peek(kDpmCtrl11) & 0xFFF) == ss && (b.gpu.mmio.peek(kDpmCtrl6) & 0xFFF) == ds);
  CHECK((b.gpu.mmio.peek(kDeepSleep) & 0x80000000u) != 0);
  // GNB slow: levels 1-3 (bits 24-26), not 0.
  CHECK(((b.gpu.mmio.peek(kDpmCtrl3) >> 23) & 0xF) == 0xE);
  // WL: the top level's bit.
  CHECK((b.gpu.mmio.peek(kDpmCtrl4) & 0xFF) == 0x8);
  // BSP and AT from asi = 6553500 / 60000 = 109.
  uint32_t p = 0, u = 0;
  up(109, kXclk, 16, &p, &u);
  for (uint32_t i = 0; i < 4; ++i) CHECK(b.gpu.mmio.peek(kBsp0 + i * 4) == (p | (u << 16)));
  CHECK(b.gpu.mmio.peek(kAt0) == sumo_activity_threshold(109, 20000, 0));
  CHECK(b.gpu.mmio.peek(kAt1) == sumo_activity_threshold(109, 30000, 1));
  CHECK(b.gpu.mmio.peek(kAt2) == sumo_activity_threshold(109, 40000, 2));
  CHECK(b.gpu.mmio.peek(kAt3) == sumo_activity_threshold(109, 60000, 3));
  CHECK(b.gpu.mmio.peek(kThermalInt) == 0);   // the AT gap at 0x734 is not touched
  // The forced sequence: force level 0, force mode on, then the levels, then off, on, off.
  const uint32_t final3 = static_cast<uint32_t>(b.gpu.mmio.peek(kDpmCtrl3));
  CHECK((final3 & 0xF) == 0);   // forced level 0, forced mode off
  {
    const std::vector<uint64_t> w = b.gpu.mmio.writes_to(kDpmCtrl3);
    std::vector<uint32_t> force_bits;
    for (const uint64_t v : w) force_bits.push_back(static_cast<uint32_t>(v >> 3) & 1);
    // force level write (en 0), en 1, ... GNB slow writes ..., NB force, en 0, en 1, en 0.
    CHECK(force_bits.size() >= 6 && force_bits[1] == 1 && force_bits[force_bits.size() - 1] == 0 &&
          force_bits[force_bits.size() - 2] == 1 && force_bits[force_bits.size() - 3] == 0);
  }
  CHECK(b.dpm.current().count == 4);

  // Two levels with NB P-state 1: levels 2 and 3 made invalid, the UVD clocks before (top falls), the notification after (Sumo, new
  // firmware): power saving and force NB P-state 1.
  SumoState two = make_state({20000, 30000});
  two.force_nbps1 = true;
  two.vclk_10khz = 5, two.dclk_10khz = 6;
  const uint64_t writes_before = b.gpu.mmio.write_count();
  CHECK(b.dpm.set_state(two) == SumoDpmStatus::Ok);
  CHECK(b.uvd.calls.back().vclk == 5 && b.uvd.calls.back().writes_before - writes_before < 4);   // before the levels
  CHECK((b.gpu.mmio.peek(kDpmCtrl) & 0x80808080u) == 0x8080u);
  CHECK((b.gpu.mmio.peek(kDpmCtrl3) & 0x80000000u) != 0);
  CHECK(b.gpu.rcu.get(kRcuAltVddnb) == 3 && b.smu.requests.back() == 27);
  CHECK((b.gpu.mmio.peek(kDpmCtrl4) & 0xFF) == 0x2);
  // Back to no NB P-state 1: the notification (0) goes first.
  SumoState one = make_state({30000});
  one.vclk_10khz = 5, one.dclk_10khz = 6;   // no UVD change
  const size_t uvd_calls = b.uvd.calls.size();
  CHECK(b.dpm.set_state(one) == SumoDpmStatus::Ok);
  CHECK(b.uvd.calls.size() == uvd_calls);
  CHECK(b.gpu.rcu.get(kRcuAltVddnb) == 0 && (b.gpu.mmio.peek(kDpmCtrl3) & 0x80000000u) == 0);
  // A level without dividers clears ENABLE_DS.
  SumoState slow = make_state({15000});
  CHECK(slow.levels[0].ss_divider == 0);
  CHECK(b.dpm.set_state(slow) == SumoDpmStatus::Ok);
  CHECK((b.gpu.mmio.peek(kDeepSleep) & 0x80000000u) == 0);
  CHECK(b.gpu.mmio.violations().empty());
}

void set_state_boost() {
  Board b;
  SumoDpmConfig c = b.config();
  c.boost = {true, 70000, 3, 0x123, 0x456, 0x789, 11, 22};
  CHECK(b.dpm.setup(c) == SumoDpmStatus::Ok);
  CHECK(b.dpm.enable() == SumoDpmStatus::Ok);
  b.gpu.rcu.set(kRcuBoostDisable, 0xF0);
  std::vector<uint32_t> boost_disable;
  SumoState s = make_state({20000, 40000});
  s.boost = true;
  CHECK(b.dpm.set_state(s) == SumoDpmStatus::Ok);
  // Level 7: the boost clock and voltage; its TDP limit in the low half of TdpLimit47; levels 0/1 in TdpLimit01.
  CHECK(((b.gpu.mmio.peek(kDpmCtrl2) >> 24) & 0x7F) == div_of(70000));
  CHECK(((b.gpu.mmio.peek(kDpmVoltage) >> 14) & 3) == 3);
  CHECK((b.gpu.rcu.get(kTdp47) & 0xFFF) == 0x123);
  CHECK(b.gpu.rcu.get(kTdp01) == ((0x100u << 16) | 0x101u));
  CHECK((b.gpu.mmio.peek(kDpmCtrl4) & 0xFF) == (0x2u | 0x80u));
  // BSP and AT from the boost clock: asi = 6553500 / 70000 = 93; level 7 with the top level's ratios.
  uint32_t p = 0, u = 0;
  up(93, kXclk, 16, &p, &u);
  CHECK(b.gpu.mmio.peek(kBsp0 + 7 * 4) == (p | (u << 16)) && b.gpu.mmio.peek(kBsp0 + 4) == (p | (u << 16)));
  CHECK(b.gpu.mmio.peek(kAt7) == sumo_activity_threshold(93, 70000, 1));
  // Boost off before the change, on after.
  CHECK(b.gpu.rcu.get(kRcuBoostDisable) == 0xF0);
  // The current clock: level 7 -> the boost clock; level 1 -> 40000; an unused level -> 0.
  b.gpu.mmio.poke(kProfileIndex, 7u << 15);
  CHECK(b.dpm.current_sclk() == 70000);
  b.gpu.mmio.poke(kProfileIndex, 1u << 15);
  CHECK(b.dpm.current_sclk() == 40000);
  b.gpu.mmio.poke(kProfileIndex, 3u << 15);
  CHECK(b.dpm.current_sclk() == 0);
  b.gpu.mmio.poke(kProfileIndex, 0);
  // A state without boost: boost stays disabled.
  CHECK(b.dpm.set_state(make_state({20000})) == SumoDpmStatus::Ok);
  CHECK((b.gpu.rcu.get(kRcuBoostDisable) & 1) == 1);
  b.gpu.mmio.poke(kProfileIndex, 7u << 15);
  CHECK(b.dpm.current_sclk() == 0);
  // The boost clock without a divider: refused, nothing written.
  b.pll.fail_clock = 70000;
  const uint64_t before = b.gpu.mmio.write_count();
  CHECK(b.dpm.set_state(s) == SumoDpmStatus::NoDivider && b.gpu.mmio.write_count() == before);
}

void set_state_failures() {
  Board b;
  CHECK(b.dpm.setup(b.config()) == SumoDpmStatus::Ok);
  CHECK(b.dpm.enable() == SumoDpmStatus::Ok);
  const uint64_t before = b.gpu.mmio.write_count();
  SumoState s = make_state({20000, 30000});
  b.pll.fail_clock = 30000;
  CHECK(b.dpm.set_state(s) == SumoDpmStatus::NoDivider);
  b.pll.fail_clock = ~0u;
  SumoState bad = s;
  bad.count = 0;
  CHECK(b.dpm.set_state(bad) == SumoDpmStatus::BadLevels);
  bad.count = 6;
  CHECK(b.dpm.set_state(bad) == SumoDpmStatus::BadLevels);
  bad = s;
  bad.levels[1].vddc_index = 5;
  CHECK(b.dpm.set_state(bad) == SumoDpmStatus::BadLevels);
  CHECK(b.gpu.mmio.write_count() == before && b.dpm.current().count == 1);
  // Forced mode never detected.
  b.gpu.mmio.poke(kCgSclkStatus, 0);
  CHECK(b.dpm.set_state(s) == SumoDpmStatus::NotForced);
  CHECK(b.dpm.current().count == 2);
  b.gpu.mmio.poke(kCgSclkStatus, 4);
  // Level 0 not reached.
  b.gpu.mmio.poke(kProfileIndex, 1u << 9);
  CHECK(b.dpm.set_state(s) == SumoDpmStatus::NotEntered);
  b.gpu.mmio.poke(kProfileIndex, 0);
  // UVD clocks failing: the state is still changed.
  b.uvd.ok = false;
  SumoState v = make_state({20000, 40000});
  v.vclk_10khz = 7;
  CHECK(b.dpm.set_state(v) == SumoDpmStatus::UvdClocksFailed);
  CHECK(b.dpm.current().levels[1].sclk_10khz == 40000);
}

void uvd_power_gating() {
  // Palm with HW_REV < 3 and power gating forced on: a UVD state leaves graphics power gating off after the UVD clocks.
  Board b(kPalm);
  SumoDpmConfig c = sumo_default_config(Family::Palm, 2);
  c.xclk_10khz = kXclk;
  c.boot.sclk_10khz = 20000;
  c.gfx_power_gating = true;
  CHECK(b.dpm.setup(c) == SumoDpmStatus::Ok);
  CHECK(b.dpm.enable() == SumoDpmStatus::Ok);
  CHECK(b.dpm.late_enable() == SumoDpmStatus::Ok);
  SumoState s = make_state({20000, 40000});
  s.uvd = true;
  s.vclk_10khz = 1;
  CHECK(b.dpm.set_state(s) == SumoDpmStatus::Ok);
  CHECK((b.gpu.mmio.peek(kPwrGating) & 1) == 0);
  // Palm never sends the alternative VDDNB notification.
  SumoState n = make_state({20000});
  n.force_nbps1 = true;
  n.vclk_10khz = 1;
  const size_t requests = b.smu.requests.size();
  CHECK(b.dpm.set_state(n) == SumoDpmStatus::Ok && b.smu.requests.size() == requests);
  // A non-UVD state turns it on again.
  SumoState m = make_state({20000});
  CHECK(b.dpm.set_state(m) == SumoDpmStatus::Ok && (b.gpu.mmio.peek(kPwrGating) & 1) == 1);
}

void disable() {
  Board b;
  CHECK(b.dpm.setup(b.config()) == SumoDpmStatus::Ok);
  CHECK(b.dpm.disable() == SumoDpmStatus::NotEnabled);
  CHECK(b.dpm.enable() == SumoDpmStatus::Ok);
  CHECK(b.dpm.late_enable() == SumoDpmStatus::Ok);
  CHECK(b.dpm.set_state(make_state({20000, 40000})) == SumoDpmStatus::Ok);
  b.gpu.mmio.clear_log();
  CHECK(b.dpm.disable() == SumoDpmStatus::Ok);
  CHECK(!b.dpm.enabled());
  // CG off (with the force-on pulse and the posting read), PG off, MGCG off values, deep sleep off, VC 0, DPM off, voltage scaling off.
  CHECK((b.gpu.mmio.peek(kSclkPwrmgt) & 0x180) == 0 && (b.gpu.mmio.peek(kPwrGating) & 1) == 0);
  CHECK(b.gpu.mmio.read_count(kGbAddrConfig) >= 2);
  CHECK((b.gpu.mmio.peek(kLocal0) & 0xE5BFFFFFu) == 0xE5BFFFFFu && (b.gpu.mmio.peek(kLocal1) & 0xEFFF07FFu) == (0xFFFFCFFFu & 0xEFFF07FFu));
  CHECK((b.gpu.mmio.peek(kDeepSleep) & 0x80000000u) == 0 && b.gpu.mmio.peek(kFtv) == 0);
  CHECK((b.gpu.mmio.peek(kDpmCtrl3) & (1u << 18)) == 0);
  CHECK((b.gpu.mmio.peek(kCgVoltage) & 0x8) != 0 && (b.gpu.mmio.peek(kDpmVoltage) & 0x10000) == 0);
  CHECK(b.gpu.mmio.wrote_in_order({{kFtv, 0}, {kDpmCtrl3, b.gpu.mmio.peek(kDpmCtrl3)}, {kCgVoltage, b.gpu.mmio.peek(kCgVoltage)}}));
  CHECK(b.dpm.current().count == 1 && b.dpm.current().levels[0].sclk_10khz == 20000);
  // Enable again after a disable (resume).
  CHECK(b.dpm.enable() == SumoDpmStatus::Ok);
  // Level 0 not reached at disable: reported, DPM still stopped.
  b.gpu.mmio.poke(kProfileIndex, 1u << 15);
  CHECK(b.dpm.disable() == SumoDpmStatus::NotEntered && (b.gpu.mmio.peek(kDpmCtrl3) & (1u << 18)) == 0);
}

void thermal() {
  Board b;
  b.gpu.mmio.poke(kThermalInt, 0x03000000);
  CHECK(b.dpm.set_thermal_range(0, 90000) == SumoDpmStatus::Ok);
  CHECK(b.gpu.mmio.peek(kThermalInt) == (0x03000000u | (139u << 8) | (49u << 16)));
  // Clamped to 0 .. 255 degrees: 255 + 49 = 304 keeps its low byte (48).
  CHECK(b.dpm.set_thermal_range(-40000, 300000) == SumoDpmStatus::Ok);
  CHECK(b.gpu.mmio.peek(kThermalInt) == (0x03000000u | ((304u & 0xFF) << 8) | (49u << 16)));
  CHECK(b.dpm.set_thermal_range(20000, 60000) == SumoDpmStatus::Ok);
  CHECK(b.gpu.mmio.peek(kThermalInt) == (0x03000000u | (109u << 8) | (69u << 16)));
  const uint64_t before = b.gpu.mmio.write_count();
  CHECK(b.dpm.set_thermal_range(60000, 20000) == SumoDpmStatus::BadThermalRange && b.gpu.mmio.write_count() == before);
}

void threads() {
  Board b;
  CHECK(b.dpm.setup(b.config()) == SumoDpmStatus::Ok);
  CHECK(b.dpm.enable() == SumoDpmStatus::Ok);
  std::atomic<bool> stop{false};
  std::atomic<int> bad{0};
  std::thread reader([&] {
    while (!stop.load()) {
      const SumoState s = b.dpm.current();
      if (s.count == 0 || s.count > 3) bad.fetch_add(1);
      const uint32_t clk = b.dpm.current_sclk();
      if (clk != 0 && clk != 20000 && clk != 30000) bad.fetch_add(1);
    }
  });
  std::thread writer([&] {
    for (int i = 0; i < 200; ++i) {
      if (b.dpm.set_state(i % 2 ? make_state({20000, 30000, 30000}) : make_state({20000})) != SumoDpmStatus::Ok) bad.fetch_add(1);
    }
  });
  writer.join();
  stop = true;
  reader.join();
  CHECK(bad.load() == 0);
}

}  // namespace

int main() {
  rules();
  adjust();
  setup();
  enable();
  enable_failures();
  late_enable();
  set_state();
  set_state_boost();
  set_state_failures();
  uvd_power_gating();
  disable();
  thermal();
  threads();
  if (g_failed) {
    printf("AmdEvergreenSumoDpmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenSumoDpmTest: all passed\n");
  return 0;
}
