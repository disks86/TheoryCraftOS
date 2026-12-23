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

// The DSI 10 nm PHY and PLL (DisplayMdpDpu.md 7.9, 15.5; DisplayMdpDpu.Algorithms.md 1.3, 2.2) against register models: the
// device-tree tuning and its rejections, the rate values, the enable write order on SDM845 and with MSM8998's old-timings quirk,
// the reference-generator time-out, the PLL set-rate, lock and its time-out, the bonded pair, disable, and save/restore.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhy10nm.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace cmn = dsi_reg::dsi_10nm_phy_cmn;
namespace ln = dsi_reg::dsi_10nm_phy;
namespace pll = dsi_reg::dsi_10nm_phy_pll;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr uint64_t kMHz = 1'000'000;

struct Phy {
  drivertest::EventLog log;
  RegisterModel cmn_regs, lane_regs, pll_regs;
  FakeDriverTime time{&log};
  Dsi10nmPhy phy;

  Phy(const char* config, const Dsi10nmTuning& tuning = Dsi10nmTuning{}, const char* prefix = "")
      : cmn_regs(std::string(prefix) + "cmn", 0x100, &log), lane_regs(std::string(prefix) + "lane", 0x280, &log),
        pll_regs(std::string(prefix) + "pll", 0x200, &log), phy(cmn_regs, lane_regs, pll_regs, time, *find_dsi_10nm_phy_config(config), tuning) {
    cmn_regs.define(cmn::kPhyStatus).reset_value(1).read_only();
    pll_regs.define(pll::kCommonStatusOne).reset_value(1).read_only();
  }
};

static Dsi7nmDividers dividers(uint64_t byte, uint64_t pixel) {
  Dsi7nmDividers d{};
  const Dsi10nmPhyConfig& c = *find_dsi_10nm_phy_config("sdm845");
  CHECK(choose_dsi_pll_dividers(c.vco_min_hz, c.vco_max_hz, byte, pixel, false, &d) == DsiPhyError::None);
  return d;
}

static Dsi10nmPhyRequest request_1500() {
  Dsi10nmPhyRequest r{};
  r.bit_hz = 1500 * kMHz;
  r.dividers = dividers(1500 * kMHz / 8, 250 * kMHz);
  return r;
}

static void test_configs_and_tuning() {
  const Dsi10nmPhyConfig* c = find_dsi_10nm_phy_config("MSM8998");
  CHECK(c != nullptr && c->old_timings && dsi_10nm_phy_index(*c, 0xc996400) == 1 && dsi_10nm_phy_index(*c, 0xae94400) == -1);
  c = find_dsi_10nm_phy_config("sdm845");
  CHECK(c != nullptr && !c->old_timings && c->vco_min_hz == 1000 * kMHz && c->vco_max_hz == 3500 * kMHz);
  CHECK(find_dsi_10nm_phy_config("sm8250") == nullptr && find_dsi_10nm_phy_config("") == nullptr);

  Dsi10nmTuning t{};
  const int32_t top[] = {-32, -1, 0, 1, 31};
  const int32_t bot[] = {5, 4, 3, 2, -2};
  CHECK(make_dsi_10nm_tuning(ArrayView<const int32_t>(top), ArrayView<const int32_t>(bot), 475, &t));
  CHECK(t.rescode_top[0] == 0x20 && t.rescode_top[1] == 0x3f && t.rescode_top[2] == 0 && t.rescode_top[4] == 0x1f);
  CHECK(t.rescode_bot[0] == 5 && t.rescode_bot[4] == 0x3e && t.vreg == 0x5c);
  CHECK(make_dsi_10nm_tuning({}, {}, 0, &t) && t.vreg == 0x59 && t.rescode_top[3] == 0 && t.rescode_bot[0] == 0);
  CHECK(make_dsi_10nm_tuning({}, {}, 375, &t) && t.vreg == 0x58);
  CHECK(make_dsi_10nm_tuning({}, {}, 500, &t) && t.vreg == 0x5d);
  // Rejected: a drive level between the steps, an offset out of range, the wrong lane count.
  t.vreg = 0x77;
  CHECK(!make_dsi_10nm_tuning({}, {}, 410, &t) && t.vreg == 0x77);
  const int32_t wide[] = {0, 0, 32, 0, 0};
  CHECK(!make_dsi_10nm_tuning(ArrayView<const int32_t>(wide), {}, 0, &t));
  const int32_t low[] = {0, 0, 0, 0, -33};
  CHECK(!make_dsi_10nm_tuning({}, ArrayView<const int32_t>(low), 0, &t));
  const int32_t four[] = {0, 0, 0, 0};
  CHECK(!make_dsi_10nm_tuning(ArrayView<const int32_t>(four), {}, 0, &t));
  CHECK(!make_dsi_10nm_tuning({}, {}, 0, nullptr));
}

static void test_pll_values() {
  Dsi10nmPllValues v = compute_dsi_10nm_pll(1500 * kMHz);
  CHECK(v.decimal == 39 && v.frac == 16384 && v.prop_gain == 8 && v.clock_inverters == 0);
  CHECK(compute_dsi_10nm_pll(1099 * kMHz).clock_inverters == 8 && compute_dsi_10nm_pll(1100 * kMHz).clock_inverters == 0);
  CHECK(compute_dsi_10nm_pll(1900 * kMHz).prop_gain == 8 && compute_dsi_10nm_pll(1901 * kMHz).prop_gain == 10);
  CHECK(compute_dsi_10nm_pll(3000 * kMHz).prop_gain == 10 && compute_dsi_10nm_pll(3001 * kMHz).prop_gain == 12);
  // The tree: 80 Mb/s needs out divider 8 and bit divider 2 for a 1 GHz minimum (640 MHz is not enough).
  const Dsi7nmDividers d = dividers(10 * kMHz, 10 * kMHz);
  CHECK(d.vco_hz == 1280 * kMHz && d.out_div_log2 == 3 && d.bit_div == 2);
}

static void test_enable() {
  Dsi10nmTuning tuning{};
  const int32_t top[] = {1, 2, 3, 4, 5};
  CHECK(make_dsi_10nm_tuning(ArrayView<const int32_t>(top), {}, 0, &tuning));
  Phy p("sdm845", tuning);
  DsiPhyTiming t{};
  CHECK(p.phy.enable(request_1500(), &t) == DsiPhyError::None && p.phy.enabled() && !p.phy.prepared());
  CHECK(t.byte_intf_clk_div_2 && t.clk_pre <= 63);
  DsiPhyTiming ref{};
  CHECK(compute_dsi_phy_timing(DsiPhyTimingVersion::V3, 1500 * kMHz, 19'200'000, &ref) == DsiPhyTimingError::None);
  const auto u = [](int32_t v) { return static_cast<uint64_t>(v); };
  CHECK(p.cmn_regs.wrote_exactly({
      {cmn::kCtrl0, 0x60}, {cmn::kPllCntrl, 0}, {cmn::kRbufCtrl, 0}, {cmn::kGlblCtrl, 0x10}, {cmn::kVregCtrl, 0x59}, {cmn::kLaneCfg0, 0x21},
      {cmn::kLaneCfg1, 0x84}, {cmn::kTimingCtrl0, 0}, {cmn::kTimingCtrl1, u(ref.clk_zero)}, {cmn::kTimingCtrl2, u(ref.clk_prepare)},
      {cmn::kTimingCtrl3, u(ref.clk_trail)}, {cmn::kTimingCtrl4, u(ref.hs_exit)}, {cmn::kTimingCtrl5, u(ref.hs_zero)},
      {cmn::kTimingCtrl6, u(ref.hs_prepare)}, {cmn::kTimingCtrl7, u(ref.hs_trail)}, {cmn::kTimingCtrl8, u(ref.hs_rqst)},
      {cmn::kTimingCtrl9, 3}, {cmn::kTimingCtrl10, 4}, {cmn::kTimingCtrl11, 0}, {cmn::kCtrl0, 0x7f}, {cmn::kCtrl0, 0x7f},
      {cmn::kLaneCtrl0, 0x1f}, {cmn::kCtrl2, 0x40}, {cmn::kClkCfg1, 0},
      {cmn::kClkCfg0, 0x01}, {cmn::kClkCfg1, 0}, {cmn::kClkCfg0, 0x61}}));
  // The PLL at 1.5 GHz, then the out divider.
  CHECK(p.pll_regs.wrote_exactly({
      {pll::kCoreInputOverride, 0x12}, {pll::kDecimalDivStart1, 39}, {pll::kFracDivStartLow1, 0}, {pll::kFracDivStartMid1, 0x40},
      {pll::kFracDivStartHigh1, 0}, {pll::kPllLockdetRate1, 64}, {pll::kPllLockDelay, 6}, {pll::kCmode, 0x10}, {pll::kClockInverters, 0},
      {pll::kAnalogControlsOne, 0x80}, {pll::kAnalogControlsTwo, 3}, {pll::kAnalogControlsThree, 0}, {pll::kDsmDivider, 0},
      {pll::kFeedbackDivider, 0x4e}, {pll::kCalibrationSettings, 0x40}, {pll::kBandSelCalSettingsThree, 0xba},
      {pll::kFreqDetectSettingsOne, 0x0c}, {pll::kOutdiv, 0}, {pll::kCoreOverride, 0}, {pll::kPllDigitalTimersTwo, 8},
      {pll::kPllPropGainRate1, 8}, {pll::kPllBandSetRate1, 0xc0}, {pll::kPllIntGainIfiltBand1, 0xfa}, {pll::kPllFlIntGainPfiltBand1, 0x4c},
      {pll::kPllLockOverride, 0x80}, {pll::kPfilt, 0x29}, {pll::kIfilt, 0x3f}, {pll::kPllOutdivRate, 0}}));
  // Lanes: strengths, LPRX/PIN_SWAP, lane 0 LPRX = 3, the lane configuration with the rescode offsets, then the I/O freeze pulse.
  std::vector<RegisterModel::Write> lanes;
  for (uint32_t i = 0; i < 5; ++i) {
    lanes.push_back({i * 0x80 + ln::kLnLptxStrCtrl, 0x55});
    lanes.push_back({i * 0x80 + ln::kLnLprxCtrl, 0});
    lanes.push_back({i * 0x80 + ln::kLnPinSwap, 0});
    lanes.push_back({i * 0x80 + ln::kLnHstxStrCtrl, 0x88});
  }
  lanes.push_back({ln::kLnLprxCtrl, 3});
  const uint32_t dctrl[] = {0, 0, 0, 4, 1};
  for (uint32_t i = 0; i < 5; ++i) {
    lanes.push_back({i * 0x80 + ln::kLnCfg0, 0});
    lanes.push_back({i * 0x80 + ln::kLnCfg1, 0});
    lanes.push_back({i * 0x80 + ln::kLnCfg2, 0});
    lanes.push_back({i * 0x80 + ln::kLnCfg3, i == 4 ? 0x80u : 0u});
    lanes.push_back({i * 0x80 + ln::kLnOffsetTopCtrl, i + 1});
    lanes.push_back({i * 0x80 + ln::kLnOffsetBotCtrl, 0});
    lanes.push_back({i * 0x80 + ln::kLnTxDctrl, dctrl[i]});
  }
  lanes.push_back({3 * 0x80 + ln::kLnTxDctrl, 0x05});
  lanes.push_back({3 * 0x80 + ln::kLnTxDctrl, 0x04});
  CHECK(p.lane_regs.wrote_exactly(lanes));

  // MSM8998: lane 3 TX_DCTRL 0x02 and no pulse.
  Phy q("msm8998");
  CHECK(q.phy.enable(request_1500(), nullptr) == DsiPhyError::None);
  CHECK(q.lane_regs.writes_to(3 * 0x80 + ln::kLnTxDctrl) == std::vector<uint64_t>{0x02});
}

static void test_enable_failures() {
  {
    Phy p("sdm845");
    p.cmn_regs.poke(cmn::kPhyStatus, 0);
    CHECK(p.phy.enable(request_1500(), nullptr) == DsiPhyError::Timeout);
    CHECK(p.cmn_regs.write_count() == 0 && p.time.total_delay_us() >= 1000 && !p.phy.enabled());
  }
  Phy p("sdm845");
  Dsi10nmPhyRequest r = request_1500();
  r.bit_hz = 3000 * kMHz;   // v3 clk_pre above the host's 6 bits
  CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
  r = request_1500();
  r.bit_hz = 150 * kMHz;    // hs_rqst negative
  CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
  r = request_1500();
  r.dividers.vco_hz = 900 * kMHz;
  CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
  r = request_1500();
  r.dividers.dsiclk_sel = 3;   // no C-PHY here
  CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
  r = request_1500();
  r.usecase = DsiPhyUsecase::BondedMaster;
  CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
  r = request_1500();
  r.ssc.enable = true;
  r.ssc.frequency_hz = 0;
  CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
  CHECK(p.cmn_regs.write_count() == 0 && p.pll_regs.write_count() == 0 && p.lane_regs.write_count() == 0);
  CHECK(p.phy.prepare() == DsiPhyError::NotReady);
}

static void test_prepare() {
  Phy p("sdm845");
  CHECK(p.phy.enable(request_1500(), nullptr) == DsiPhyError::None);
  p.cmn_regs.clear_log();
  p.pll_regs.clear_log();
  p.log.clear();
  CHECK(p.phy.prepare() == DsiPhyError::None && p.phy.prepared());
  // Bias (CTRL_0 bit 5, SYSTEM_MUXES 0xc0, 250 ns), the set-rate again, PLL_CNTRL, the lock, CLK_EN, RBUF.
  CHECK(p.log.in_order({"cmn r 0x24 0x7f", "cmn w 0x24 0x7f", "pll w 0x24 0xc0", "delay 1", "pll w 0xa8 0x12", "pll w 0x80 0x3f",
                        "cmn w 0x38 0x1", "pll r 0x1a0 0x1", "cmn r 0x14 0x0", "cmn w 0x14 0x20", "cmn w 0x1c 0x1"}));
  CHECK(p.pll_regs.writes_to(pll::kDecimalDivStart1) == std::vector<uint64_t>{39});
  p.cmn_regs.clear_log();
  p.pll_regs.clear_log();
  p.phy.unprepare();
  CHECK(p.cmn_regs.wrote_exactly({{cmn::kClkCfg1, 0}, {cmn::kPllCntrl, 0}, {cmn::kRbufCtrl, 0}, {cmn::kCtrl0, 0x5f}}));
  CHECK(p.pll_regs.wrote_exactly({{pll::kSystemMuxes, 0}}) && !p.phy.prepared());
  // The lock never comes.
  p.pll_regs.poke(pll::kCommonStatusOne, 0);
  p.cmn_regs.clear_log();
  CHECK(p.phy.prepare() == DsiPhyError::Timeout && !p.phy.prepared());
  CHECK(p.cmn_regs.wrote_in_order({{cmn::kPllCntrl, 1}, {cmn::kPllCntrl, 0}, {cmn::kCtrl0, 0x5f}}));
}

static void test_bonded() {
  Phy master("sdm845", Dsi10nmTuning{}, "m.");
  Phy slave("sdm845", Dsi10nmTuning{}, "s.");
  master.phy.set_slave(&slave.phy);
  Dsi10nmPhyRequest r = request_1500();
  r.usecase = DsiPhyUsecase::BondedMaster;
  Dsi10nmPhyRequest rs{};
  rs.bit_hz = r.bit_hz;
  rs.usecase = DsiPhyUsecase::BondedSlave;
  CHECK(slave.phy.enable(rs, nullptr) == DsiPhyError::None);
  CHECK(master.phy.enable(r, nullptr) == DsiPhyError::None);
  CHECK(slave.cmn_regs.writes_to(cmn::kClkCfg1) == std::vector<uint64_t>{0x4} && slave.pll_regs.write_count() == 0);
  CHECK(slave.phy.prepare() == DsiPhyError::NotReady);
  slave.cmn_regs.clear_log();
  slave.pll_regs.clear_log();
  CHECK(master.phy.prepare() == DsiPhyError::None);
  CHECK(slave.cmn_regs.wrote_exactly({{cmn::kCtrl0, 0x7f}, {cmn::kClkCfg1, 0x24}, {cmn::kRbufCtrl, 1}}));
  CHECK(slave.pll_regs.wrote_exactly({{pll::kSystemMuxes, 0xc0}}));
  slave.cmn_regs.clear_log();
  master.phy.unprepare();
  CHECK(slave.cmn_regs.wrote_exactly({{cmn::kClkCfg1, 0x4}, {cmn::kRbufCtrl, 0}, {cmn::kCtrl0, 0x5f}}));
}

static void test_disable_and_state() {
  Phy p("sdm845");
  CHECK(p.phy.restore_state() == DsiPhyError::NotReady);
  CHECK(p.phy.enable(request_1500(), nullptr) == DsiPhyError::None);
  p.phy.save_state();
  p.cmn_regs.clear_log();
  p.lane_regs.clear_log();
  p.phy.disable();
  CHECK(p.lane_regs.wrote_exactly({{ln::kLnLprxCtrl, 0}}));
  CHECK(p.cmn_regs.wrote_exactly({{cmn::kCtrl0, 0x60}, {cmn::kLaneCtrl0, 0}, {cmn::kCtrl0, 0}}) && !p.phy.enabled());
  // Power collapse, then restore: the dividers and the 1.5 GHz set-rate come back.
  for (uint32_t o = 0; o < 0x100; o += 4)
    if (o != cmn::kPhyStatus) p.cmn_regs.poke(o, 0);
  for (uint32_t o = 0; o < 0x200; o += 4)
    if (o != pll::kCommonStatusOne) p.pll_regs.poke(o, 0);
  p.pll_regs.clear_log();
  CHECK(p.phy.restore_state() == DsiPhyError::None);
  CHECK(p.cmn_regs.peek(cmn::kClkCfg0) == 0x61 && p.pll_regs.writes_to(pll::kFracDivStartMid1) == std::vector<uint64_t>{0x40});
  CHECK(p.log.in_order({"cmn w 0x10 0x61", "pll w 0xa8 0x12"}));
  // Bad dividers to set_rate write nothing.
  p.pll_regs.clear_log();
  Dsi7nmDividers d = request_1500().dividers;
  d.pixel_div = 16;
  CHECK(p.phy.set_rate(d, Dsi7nmSsc{}) == DsiPhyError::BadArgument && p.pll_regs.write_count() == 0);
  // Spread spectrum after the frequency-independent registers.
  d = request_1500().dividers;
  CHECK(p.phy.set_rate(d, Dsi7nmSsc{true}) == DsiPhyError::None);
  CHECK(p.pll_regs.wrote_in_order({{pll::kIfilt, 0x3f}, {pll::kSscStepsizeLow1, 487 & 0xff}, {pll::kSscStepsizeHigh1, 1},
                                   {pll::kSscDivPerLow1, 302 & 0xff}, {pll::kSscDivPerHigh1, 1}, {pll::kSscDivAdjperLow1, 2},
                                   {pll::kSscDivAdjperHigh1, 0}, {pll::kSscControl, 2}}));
  // A firmware PLL that was never set and is off: nothing usable to restore.
  Phy z("sdm845");
  z.phy.save_state();
  CHECK(z.phy.restore_state() == DsiPhyError::BadArgument);
}

int main() {
  test_configs_and_tuning();
  test_pll_values();
  test_enable();
  test_enable_failures();
  test_prepare();
  test_bonded();
  test_disable_and_state();
  if (g_failed) {
    printf("QcomDisplayDsiPhy10nmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayDsiPhy10nmTest: all passed\n");
  return 0;
}
