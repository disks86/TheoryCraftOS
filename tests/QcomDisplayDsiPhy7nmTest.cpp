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

// The DSI 7 nm family PHY and PLL (DisplayMdpDpu.md 7.9, 15.4; DisplayMdpDpu.Algorithms.md 1.4, 1.5, 2.1) against register models
// of the three regions: the configuration table, the divider choice, the start values and generation tables, spread spectrum, the
// analog values of every generation, the PHY enable write order (D-PHY and C-PHY), the reference-generator request and its
// time-out, the PLL lock and its time-out with everything undone, the bonded master/slave pair, disable, the bias reference count,
// the continuous clock, and the save/restore across a power collapse that loses the registers.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhy7nm.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace cmn = dsi_reg::dsi_7nm_phy_cmn;
namespace ln = dsi_reg::dsi_7nm_phy;
namespace pll = dsi_reg::dsi_7nm_phy_pll;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr uint64_t kMHz = 1'000'000;

struct Phy {
  drivertest::EventLog log;
  RegisterModel cmn_regs;
  RegisterModel lane_regs;
  RegisterModel pll_regs;
  FakeDriverTime time{&log};
  Dsi7nmPhy phy;

  Phy(const char* config, uint8_t index, const char* prefix = "")
      : cmn_regs(std::string(prefix) + "cmn", 0x200, &log), lane_regs(std::string(prefix) + "lane", 0x280, &log),
        pll_regs(std::string(prefix) + "pll", 0x300, &log), phy(cmn_regs, lane_regs, pll_regs, time, *find_dsi_7nm_phy_config(config), index) {
    cmn_regs.define(cmn::kPhyStatus).reset_value(1).read_only();
    pll_regs.define(pll::kCommonStatusOne).reset_value(1).read_only();
  }
  // Power collapse: every register back to 0 (the status bits stay as the test set them).
  void collapse() {
    for (uint32_t o = 0; o < 0x200; o += 4)
      if (o != cmn::kPhyStatus) cmn_regs.poke(o, 0);
    for (uint32_t o = 0; o < 0x300; o += 4)
      if (o != pll::kCommonStatusOne) pll_regs.poke(o, 0);
  }
};

static Dsi7nmDividers dividers(const char* config, uint64_t byte, uint64_t pixel, bool cphy = false) {
  Dsi7nmDividers d{};
  CHECK(choose_dsi_7nm_dividers(*find_dsi_7nm_phy_config(config), byte, pixel, cphy, &d) == DsiPhyError::None);
  return d;
}

static void test_configs() {
  const Dsi7nmPhyConfig* c = find_dsi_7nm_phy_config("SM8150");
  CHECK(c != nullptr && c->generation == Dsi7nmGeneration::V4_0 && c->vco_min_hz == 1000 * kMHz && c->vco_max_hz == 3500 * kMHz);
  CHECK(dsi_7nm_phy_index(*c, 0xae96400) == 1 && dsi_7nm_phy_index(*c, 0xae94400) == 0 && dsi_7nm_phy_index(*c, 0xae95000) == -1);
  c = find_dsi_7nm_phy_config("kaanapali");
  CHECK(c != nullptr && c->generation == Dsi7nmGeneration::V7_2 && dsi_7nm_phy_index(*c, 0x9ac4000) == 1);
  c = find_dsi_7nm_phy_config("milos");
  CHECK(c != nullptr && c->generation == Dsi7nmGeneration::V5_2 && c->io_count == 1 && dsi_7nm_phy_index(*c, 0) == -1);
  CHECK(find_dsi_7nm_phy_config("sm8450")->generation == Dsi7nmGeneration::V4_3);
  CHECK(find_dsi_7nm_phy_config("sa8775p")->generation == Dsi7nmGeneration::V4_2);
  CHECK(find_dsi_7nm_phy_config("sc7280")->vco_min_hz == 600 * kMHz);
  CHECK(find_dsi_7nm_phy_config("sdm845") == nullptr && find_dsi_7nm_phy_config("") == nullptr);
}

static void test_dividers() {
  // 1 Gb/s per lane: bit divider 1, out divider 1. The pixel clock 166.67 MHz is pll_bit / 6 and pll_by_2_bit / 3: a tie, pll_bit.
  Dsi7nmDividers d = dividers("7nm", 125 * kMHz, 166'666'667);
  CHECK(d.vco_hz == 1000 * kMHz && d.bit_div == 1 && d.out_div_log2 == 0 && d.byte_hz == 125 * kMHz);
  CHECK(d.dsiclk_sel == 0 && d.pixel_div == 6 && d.pixel_hz == 166'666'667);
  // 40 MHz needs 25 from pll_bit (above 15): pll_by_2_bit / 13.
  d = dividers("7nm", 125 * kMHz, 40 * kMHz);
  CHECK(d.dsiclk_sel == 1 && d.pixel_div == 13 && d.pixel_hz == 38'461'539);
  // 80 Mb/s: the out divider 8 brings the VCO to 640 MHz.
  d = dividers("7nm", 10 * kMHz, 10 * kMHz);
  CHECK(d.vco_hz == 640 * kMHz && d.out_div_log2 == 3 && d.bit_div == 1 && d.byte_hz == 10 * kMHz);
  // 40 Mb/s: out divider 8 is not enough (320 MHz), so bit divider 2.
  d = dividers("7nm", 5 * kMHz, 5 * kMHz);
  CHECK(d.vco_hz == 640 * kMHz && d.out_div_log2 == 3 && d.bit_div == 2 && d.byte_hz == 5 * kMHz);
  // SM8150's VCO starts at 1 GHz.
  d = dividers("sm8150", 100 * kMHz, 100 * kMHz);
  CHECK(d.vco_hz == 1600 * kMHz && d.out_div_log2 == 1);
  // C-PHY: bit clock 7 * byte, pixel from post_out_div = pll_out_div * 2 / 7.
  d = dividers("sm8750", 200 * kMHz, 100 * kMHz, true);
  CHECK(d.vco_hz == 1400 * kMHz && d.dsiclk_sel == 3 && d.pixel_div == 4 && d.pixel_hz == 100 * kMHz && d.byte_hz == 200 * kMHz);
  // What the tree cannot make.
  const Dsi7nmPhyConfig& c = *find_dsi_7nm_phy_config("7nm");
  CHECK(choose_dsi_7nm_dividers(c, 700 * kMHz, 100 * kMHz, false, &d) == DsiPhyError::BadArgument);     // 5.6 GHz bit clock
  CHECK(choose_dsi_7nm_dividers(c, 125 * kMHz, 2000 * kMHz, false, &d) == DsiPhyError::BadArgument);    // pixel above pll_bit
  CHECK(choose_dsi_7nm_dividers(c, 125 * kMHz, 10 * kMHz, false, &d) == DsiPhyError::BadArgument);      // 100 / 50 needed
  CHECK(choose_dsi_7nm_dividers(c, 0, 10 * kMHz, false, &d) == DsiPhyError::BadArgument);
  CHECK(choose_dsi_7nm_dividers(c, 125 * kMHz, 0, false, &d) == DsiPhyError::BadArgument);
  CHECK(choose_dsi_7nm_dividers(c, 125 * kMHz, 10 * kMHz, false, nullptr) == DsiPhyError::BadArgument);
  CHECK(choose_dsi_7nm_dividers(c, ~uint64_t{0} / 4, 10 * kMHz, false, &d) == DsiPhyError::BadArgument);   // 8 * byte wraps
  CHECK(choose_dsi_7nm_dividers(c, 1 * kMHz, 1 * kMHz, false, &d) == DsiPhyError::None && d.bit_div == 10);  // 8 MHz * 10 * 8
}

static void test_pll_values() {
  // 1 GHz: dec_x = 1e9 * 2^18 / 38.4e6 = 6826666 -> 26 and 10922.
  Dsi7nmPllValues v = compute_dsi_7nm_pll(Dsi7nmGeneration::V4_1, 1000 * kMHz);
  CHECK(v.decimal == 26 && v.frac == 10922 && v.clock_inverters == 0xa0 && v.analog_controls_five == 0x01 && v.vco_config == 0x08);
  CHECK(dsi_7nm_vco_from_registers(26, 10922) == 999'999'902);
  CHECK(dsi_7nm_vco_from_registers(39, 16384) == 1500 * kMHz);
  v = compute_dsi_7nm_pll(Dsi7nmGeneration::V4_1, 1500 * kMHz);
  CHECK(v.decimal == 39 && v.frac == 16384);
  // Clock inverters by generation and rate (limits inclusive for V4_x / V5_2, exclusive for V7_2).
  using G = Dsi7nmGeneration;
  CHECK(compute_dsi_7nm_pll(G::V4_0, 4000 * kMHz).clock_inverters == 0x28);
  CHECK(compute_dsi_7nm_pll(G::V4_1, 2500 * kMHz).clock_inverters == 0x20 && compute_dsi_7nm_pll(G::V4_1, 3020 * kMHz).clock_inverters == 0x00);
  CHECK(compute_dsi_7nm_pll(G::V4_1, 3021 * kMHz).clock_inverters == 0x40);
  CHECK(compute_dsi_7nm_pll(G::V4_2, 3500 * kMHz).clock_inverters == 0x00 && compute_dsi_7nm_pll(G::V4_3, 3501 * kMHz).clock_inverters == 0x40);
  CHECK(compute_dsi_7nm_pll(G::V5_2, 1300 * kMHz).clock_inverters == 0xa0 && compute_dsi_7nm_pll(G::V5_2, 4000 * kMHz).clock_inverters == 0x00);
  CHECK(compute_dsi_7nm_pll(G::V7_2, 600 * kMHz).clock_inverters == 0xa0 && compute_dsi_7nm_pll(G::V7_2, 650 * kMHz).clock_inverters == 0x20);
  CHECK(compute_dsi_7nm_pll(G::V7_2, 700 * kMHz).clock_inverters == 0xa0 && compute_dsi_7nm_pll(G::V7_2, 1300 * kMHz).clock_inverters == 0x20);
  CHECK(compute_dsi_7nm_pll(G::V7_2, 2500 * kMHz).clock_inverters == 0x00 && compute_dsi_7nm_pll(G::V7_2, 4000 * kMHz).clock_inverters == 0x40);
  CHECK(compute_dsi_7nm_pll(G::V7_2, 170 * kMHz).clock_inverters == 0x20 && compute_dsi_7nm_pll(G::V7_2, 330 * kMHz).clock_inverters == 0x20);
  // ANALOG_CONTROLS_FIVE_1 and VCO_CONFIG_1.
  CHECK(compute_dsi_7nm_pll(G::V4_0, 3200 * kMHz).analog_controls_five == 0x01 && compute_dsi_7nm_pll(G::V4_2, 3100 * kMHz).analog_controls_five == 0x03);
  CHECK(compute_dsi_7nm_pll(G::V4_1, 2000 * kMHz).vco_config == 0x01 && compute_dsi_7nm_pll(G::V4_1, 2990 * kMHz).vco_config == 0x00);
  CHECK(compute_dsi_7nm_pll(G::V4_2, 2000 * kMHz).vco_config == 0x00 && compute_dsi_7nm_pll(G::V4_3, 2990 * kMHz).vco_config == 0x01);
  CHECK(compute_dsi_7nm_pll(G::V5_2, 1556 * kMHz).vco_config == 0x08 && compute_dsi_7nm_pll(G::V7_2, 1557 * kMHz).vco_config == 0x01);
  CHECK(compute_dsi_7nm_pll(G::V4_0, 1000 * kMHz).vco_config == 0x00);
}

static void test_ssc() {
  // round(19.2 MHz / 31.5 kHz) = 610, / 2 - 1 = 304, minus (305 mod 3) = 302; step = 10240000 * 4800 * 3 / 303 / 1e6 = 487.
  Dsi7nmSscValues s{};
  CHECK(compute_dsi_7nm_ssc(Dsi7nmSsc{true}, (uint64_t{39} << 18) + 16384, &s) && s.period == 302 && s.step_size == 487);
  Dsi7nmSsc bad{true};
  bad.frequency_hz = 0;
  CHECK(!compute_dsi_7nm_ssc(bad, 1, &s));
  bad.frequency_hz = 19'200'000;   // round = 1: no period
  CHECK(!compute_dsi_7nm_ssc(bad, 1, &s));
  bad = Dsi7nmSsc{true};
  bad.frequency_hz = 100;          // 96000 / 2: above 16 bits
  CHECK(!compute_dsi_7nm_ssc(bad, 1, &s));
  bad = Dsi7nmSsc{true};
  CHECK(!compute_dsi_7nm_ssc(bad, ~uint64_t{0} / 1000, &s));   // the step product wraps
  CHECK(!compute_dsi_7nm_ssc(Dsi7nmSsc{true}, 1, nullptr));
}

static void test_analog() {
  using G = Dsi7nmGeneration;
  Dsi7nmAnalog a = dsi_7nm_analog(G::V4_1, false, true, 0);
  CHECK(a.vreg_ctrl_0 == 0x53 && a.vreg_ctrl_1 == 0x5c && a.hstx_str_ctrl_0 == 0x88 && a.rescode_top == 0x3d && a.rescode_bot == 0x39 && a.lane_ctrl0 == 0x1f);
  a = dsi_7nm_analog(G::V4_1, false, false, 0);
  CHECK(a.vreg_ctrl_0 == 0x52 && a.rescode_top == 0x00 && a.rescode_bot == 0x3c);
  a = dsi_7nm_analog(G::V4_1, true, true, 0);
  CHECK(a.vreg_ctrl_0 == 0x51 && a.vreg_ctrl_1 == 0x55 && a.hstx_str_ctrl_0 == 0x88 && a.pemph_ctrl_0 == 0x11 && a.rescode_top == 0 &&
        a.rescode_bot == 0x3c && a.lane_ctrl0 == 0x17);
  a = dsi_7nm_analog(G::V4_0, false, true, 0);
  CHECK(a.vreg_ctrl_0 == 0x5b && a.str_swi_cal_sel == 0x03 && a.hstx_str_ctrl_0 == 0x66 && a.rescode_top == 0x03 && a.rescode_bot == 0x3c);
  a = dsi_7nm_analog(G::V4_0, false, false, 0);
  CHECK(a.vreg_ctrl_0 == 0x59 && a.str_swi_cal_sel == 0x00 && a.hstx_str_ctrl_0 == 0x88);
  a = dsi_7nm_analog(G::V4_0, true, false, 0);
  CHECK(a.vreg_ctrl_0 == 0x51 && a.str_swi_cal_sel == 0x03 && a.hstx_str_ctrl_0 == 0x66 && a.rescode_top == 0x03);
  a = dsi_7nm_analog(G::V4_2, false, false, 0);
  CHECK(a.rescode_top == 0x00 && a.rescode_bot == 0x39);
  a = dsi_7nm_analog(G::V4_2, true, false, 0);
  CHECK(a.rescode_top == 0x01 && a.rescode_bot == 0x3b);
  a = dsi_7nm_analog(G::V4_3, false, true, 0);
  CHECK(a.rescode_top == 0x3d && a.rescode_bot == 0x38);
  a = dsi_7nm_analog(G::V4_3, true, false, 0);
  CHECK(a.rescode_top == 0x01 && a.rescode_bot == 0x3b);
  a = dsi_7nm_analog(G::V5_2, false, false, 0);
  CHECK(a.vreg_ctrl_0 == 0x44 && a.vreg_ctrl_1 == 0x19 && a.rescode_top == 0x03 && a.rescode_bot == 0x3c);
  a = dsi_7nm_analog(G::V5_2, true, true, 1);
  CHECK(a.vreg_ctrl_0 == 0x45 && a.vreg_ctrl_1 == 0x41 && a.rescode_top == 0 && a.rescode_bot == 0);
  a = dsi_7nm_analog(G::V7_2, false, true, 0);
  CHECK(a.vreg_ctrl_0 == 0x56 && a.vreg_ctrl_1 == 0x19 && a.rescode_top == 0x3c && a.rescode_bot == 0x38);
  a = dsi_7nm_analog(G::V7_2, true, true, 0);
  CHECK(a.vreg_ctrl_0 == 0x57 && a.vreg_ctrl_1 == 0x41 && a.rescode_top == 0x3d && a.rescode_bot == 0x38);
  a = dsi_7nm_analog(G::V7_2, true, true, 1);
  CHECK(a.vreg_ctrl_0 == 0x44 && a.vreg_ctrl_1 == 0x42);
}

static Dsi7nmPhyRequest request_1g(const char* config = "7nm") {
  Dsi7nmPhyRequest r{};
  r.bit_hz = 1000 * kMHz;
  r.dividers = dividers(config, 125 * kMHz, 166'666'667);
  return r;
}

// The PLL writes of the set-rate at 1 GHz on V4_1 (2.1 steps 2 and 3).
static std::vector<RegisterModel::Write> pll_1g_writes() {
  return {{pll::kCoreInputOverride, 0x12}, {pll::kDecimalDivStart1, 26}, {pll::kFracDivStartLow1, 10922 & 0xff},
          {pll::kFracDivStartMid1, 10922 >> 8}, {pll::kFracDivStartHigh1, 0}, {pll::kPllLockdetRate1, 0x40}, {pll::kPllLockDelay, 0x06},
          {pll::kCmode1, 0x10}, {pll::kClockInverters1, 0xa0}, {pll::kAnalogControlsFive1, 0x01}, {pll::kVcoConfig1, 0x08},
          {pll::kAnalogControlsFive, 0x01}, {pll::kAnalogControlsTwo, 0x03}, {pll::kAnalogControlsThree, 0x00}, {pll::kDsmDivider, 0x00},
          {pll::kFeedbackDivider, 0x4e}, {pll::kCalibrationSettings, 0x40}, {pll::kBandSelCalSettingsThree, 0xba},
          {pll::kFreqDetectSettingsOne, 0x0c}, {pll::kOutdiv, 0x00}, {pll::kCoreOverride, 0x00}, {pll::kPllDigitalTimersTwo, 0x08},
          {pll::kPllPropGainRate1, 0x0a}, {pll::kPllBandSelRate1, 0xc0}, {pll::kPllIntGainIfiltBand1, 0x84}, {pll::kPllIntGainIfiltBand1, 0x82},
          {pll::kPllFlIntGainPfiltBand1, 0x4c}, {pll::kPllLockOverride, 0x80}, {pll::kPfilt, 0x29}, {pll::kPfilt, 0x2f}, {pll::kIfilt, 0x2a},
          {pll::kIfilt, 0x3f}, {pll::kPerfOptimize, 0x22}, {pll::kPllOutdivRate, 0}};
}

static void test_enable_dphy() {
  Phy p("7nm", 0);
  DsiPhyTiming t{};
  CHECK(p.phy.enable(request_1g(), &t) == DsiPhyError::None);
  CHECK(p.phy.enabled() && !p.phy.prepared() && p.phy.bias_users() == 1);
  CHECK(t.clk_pre == 31 && t.clk_post == 24 && t.byte_intf_clk_div_2);
  // 15.4 steps 3 to 10 and the dividers, nothing else (V4_1 has no reference generator request; the revision is not 0x2x).
  CHECK(p.cmn_regs.wrote_exactly({
      {cmn::kCtrl0, 0x60}, {cmn::kPllCntrl, 0}, {cmn::kRbufCtrl, 0}, {cmn::kLaneCfg0, 0x21}, {cmn::kLaneCfg1, 0x84},
      {cmn::kVregCtrl0, 0x53}, {cmn::kVregCtrl1, 0x5c}, {cmn::kCtrl3, 0}, {cmn::kGlblStrSwiCalSelCtrl, 0}, {cmn::kGlblHstxStrCtrl0, 0x88},
      {cmn::kGlblPemphCtrl0, 0}, {cmn::kGlblRescodeOffsetTopCtrl, 0x3d}, {cmn::kGlblRescodeOffsetBotCtrl, 0x39}, {cmn::kGlblLptxStrCtrl, 0x55},
      {cmn::kCtrl0, 0x7f}, {cmn::kLaneCtrl0, 0x1f}, {cmn::kCtrl2, 0x40}, {cmn::kClkCfg1, 0},
      {cmn::kTimingCtrl0, 0}, {cmn::kTimingCtrl1, 34}, {cmn::kTimingCtrl2, 8}, {cmn::kTimingCtrl3, 10}, {cmn::kTimingCtrl4, 37},
      {cmn::kTimingCtrl5, 35}, {cmn::kTimingCtrl6, 9}, {cmn::kTimingCtrl7, 9}, {cmn::kTimingCtrl8, 6}, {cmn::kTimingCtrl9, 2},
      {cmn::kTimingCtrl10, 4}, {cmn::kTimingCtrl11, 0}, {cmn::kTimingCtrl12, 31}, {cmn::kTimingCtrl13, 24}, {cmn::kLaneCtrl1, 0},
      {cmn::kClkCfg0, 0x01}, {cmn::kClkCfg1, 0}, {cmn::kClkCfg0, 0x61}}));
  CHECK(p.pll_regs.wrote_exactly(pll_1g_writes()));
  // Step 9: LPRX/PIN_SWAP per lane, lane 0 LPRX = 3, then the lane configuration.
  std::vector<RegisterModel::Write> lanes;
  for (uint32_t i = 0; i < 5; ++i) lanes.push_back({i * 0x80 + ln::kLnLprxCtrl, 0}), lanes.push_back({i * 0x80 + ln::kLnPinSwap, 0});
  lanes.push_back({ln::kLnLprxCtrl, 3});
  const uint32_t dctrl[] = {0x40, 0x40, 0x40, 0x46, 0x41};
  for (uint32_t i = 0; i < 5; ++i) {
    lanes.push_back({i * 0x80 + ln::kLnCfg0, 0});
    lanes.push_back({i * 0x80 + ln::kLnCfg1, 0});
    lanes.push_back({i * 0x80 + ln::kLnCfg2, i == 4 ? 0x8au : 0x0au});
    lanes.push_back({i * 0x80 + ln::kLnTxDctrl, dctrl[i]});
  }
  CHECK(p.lane_regs.wrote_exactly(lanes));
  CHECK(p.time.total_delay_us() == 0);   // the bias was already on (the PHY's own user): no 250 ns waits

  // The continuous clock (step 10) and back.
  p.cmn_regs.clear_log();
  p.phy.set_continuous_clock(true);
  p.phy.set_continuous_clock(false);
  CHECK(p.cmn_regs.wrote_exactly({{cmn::kLaneCtrl1, 0x60}, {cmn::kLaneCtrl1, 0}}));
}

static void test_enable_variants() {
  // V5_2: the reference generator request with its 500 us wait first, CTRL_4 = 4; high rate values.
  {
    Phy p("sm8550", 0);
    Dsi7nmPhyRequest r{};
    r.bit_hz = 2000 * kMHz;
    r.dividers = dividers("sm8550", 250 * kMHz, 250 * kMHz);
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::None);
    CHECK(p.log.in_order({"cmn w 0x1ac 0x1", "delay 500", "cmn r 0x140 0x1", "cmn w 0x24 0x60"}));
    CHECK(p.cmn_regs.wrote_in_order({{cmn::kRbufCtrl, 0}, {cmn::kCtrl4, 0x04}, {cmn::kLaneCfg0, 0x21}, {cmn::kVregCtrl0, 0x44},
                                     {cmn::kVregCtrl1, 0x19}, {cmn::kGlblRescodeOffsetTopCtrl, 0x03}, {cmn::kGlblRescodeOffsetBotCtrl, 0x3c}}));
    CHECK(p.cmn_regs.read_count(cmn::kRevisionId0) == 0);
  }
  // V4_1 with a 0x2x revision also writes CTRL_4; V4_0 uses its own TX_DCTRL values and IFILT 0x22 without PERF_OPTIMIZE.
  {
    Phy p("sc7280", 0);
    p.cmn_regs.poke(cmn::kRevisionId0, 0x21);
    CHECK(p.phy.enable(request_1g("sc7280"), nullptr) == DsiPhyError::None);
    CHECK(p.cmn_regs.writes_to(cmn::kCtrl4) == std::vector<uint64_t>{0x04});
  }
  {
    Phy p("sm8150", 0);
    Dsi7nmPhyRequest r = request_1g("sm8150");
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::None);
    CHECK(p.cmn_regs.writes_to(cmn::kCtrl4).empty());
    CHECK(p.lane_regs.writes_to(3 * 0x80 + ln::kLnTxDctrl) == std::vector<uint64_t>{0x04});
    CHECK(p.lane_regs.writes_to(4 * 0x80 + ln::kLnTxDctrl) == std::vector<uint64_t>{0x01});
    CHECK(p.pll_regs.writes_to(pll::kIfilt) == (std::vector<uint64_t>{0x2a, 0x22}));
    CHECK(p.pll_regs.writes_to(pll::kPerfOptimize).empty());
    CHECK(p.pll_regs.writes_to(pll::kClockInverters1) == std::vector<uint64_t>{0x28});
  }
}

static void test_enable_cphy() {
  Phy p("sm8750", 1);
  Dsi7nmPhyRequest r{};
  r.cphy = true;
  r.bit_hz = 1400 * kMHz;   // symbol rate 7 * 200 MHz
  r.dividers = dividers("sm8750", 200 * kMHz, 100 * kMHz, true);
  DsiPhyTiming t{};
  CHECK(p.phy.enable(r, &t) == DsiPhyError::None);
  CHECK(p.cmn_regs.wrote_in_order({{cmn::kLaneCfg1, 0x84}, {cmn::kGlblCtrl, 0x40}, {cmn::kVregCtrl0, 0x44}, {cmn::kVregCtrl1, 0x42},
                                   {cmn::kGlblPemphCtrl0, 0x11}, {cmn::kGlblPemphCtrl1, 1}, {cmn::kGlblRescodeOffsetTopCtrl, 0x3d},
                                   {cmn::kGlblRescodeOffsetBotCtrl, 0x38}, {cmn::kCtrl0, 0x7f}, {cmn::kLaneCtrl0, 0x17}}));
  CHECK(p.cmn_regs.writes_to(cmn::kCtrl2).empty());
  // C-PHY timing layout: CTRL_0, then 4 .. 11; 1 .. 3, 12, 13 untouched.
  CHECK(p.cmn_regs.wrote_in_order({{cmn::kTimingCtrl0, 0}, {cmn::kTimingCtrl4, uint64_t(t.hs_exit)}, {cmn::kTimingCtrl5, uint64_t(t.clk_pre)},
                                   {cmn::kTimingCtrl6, uint64_t(t.clk_prepare)}, {cmn::kTimingCtrl7, uint64_t(t.clk_post)},
                                   {cmn::kTimingCtrl8, uint64_t(t.hs_rqst)}, {cmn::kTimingCtrl9, 2}, {cmn::kTimingCtrl10, 4}, {cmn::kTimingCtrl11, 0}}));
  CHECK(p.cmn_regs.writes_to(cmn::kTimingCtrl1).empty() && p.cmn_regs.writes_to(cmn::kTimingCtrl12).empty());
  CHECK(p.pll_regs.writes_to(pll::kCmode1) == std::vector<uint64_t>{0x00});
  CHECK((p.cmn_regs.peek(cmn::kClkCfg1) & 3) == 3 && (p.cmn_regs.peek(cmn::kClkCfg0) >> 4) == 4);
  // C-PHY wants DSICLK_SEL 3, D-PHY 0 or 1.
  Phy q("sm8750", 0);
  r.dividers.dsiclk_sel = 0;
  CHECK(q.phy.enable(r, nullptr) == DsiPhyError::BadArgument && q.cmn_regs.write_count() == 0);
}

static void test_enable_failures() {
  // The reference generator never comes up: SPARE10 is withdrawn, nothing else written.
  {
    Phy p("sm8450", 0);
    p.cmn_regs.poke(cmn::kPhyStatus, 0);
    CHECK(p.phy.enable(request_1g("sm8450"), nullptr) == DsiPhyError::Timeout);
    CHECK(p.cmn_regs.wrote_exactly({{cmn::kGlblDigtopSpare10, 1}, {cmn::kGlblDigtopSpare10, 0}}));
    CHECK(p.time.total_delay_us() >= 500 + 1000 && !p.phy.enabled());
    CHECK(p.pll_regs.write_count() == 0 && p.lane_regs.write_count() == 0);
  }
  // Below 160 Mb/s the v4 hs_rqst is negative: it fits no register, and nothing is written.
  {
    Phy p("7nm", 0);
    Dsi7nmPhyRequest r = request_1g();
    r.bit_hz = 150 * kMHz;
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
    CHECK(p.cmn_regs.write_count() == 0);
  }
  // Bad dividers, no rate, a master without its slave, an escape clock of 0.
  {
    Phy p("7nm", 0);
    Dsi7nmPhyRequest r = request_1g();
    r.dividers.vco_hz = 500 * kMHz;
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
    r = request_1g();
    r.dividers.pixel_div = 0;
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
    r = request_1g();
    r.bit_hz = 0;
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
    r = request_1g();
    r.usecase = DsiPhyUsecase::BondedMaster;
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
    r = request_1g();
    r.escape_hz = 0;
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
    r = request_1g();
    r.ssc.enable = true;
    r.ssc.frequency_hz = 0;
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);   // (a spread the registers cannot hold is refused up front)
    CHECK(!p.phy.enabled() && p.cmn_regs.write_count() == 0 && p.pll_regs.write_count() == 0 && p.lane_regs.write_count() == 0);
    // A PLL operation on a PHY that is not on.
    CHECK(p.phy.prepare() == DsiPhyError::NotReady);
    CHECK(p.cmn_regs.write_count() == 0 && p.pll_regs.write_count() == 0);
  }
}

static void test_prepare() {
  Phy p("7nm", 0);
  CHECK(p.phy.enable(request_1g(), nullptr) == DsiPhyError::None);
  p.cmn_regs.clear_log();
  p.pll_regs.clear_log();
  CHECK(p.phy.prepare() == DsiPhyError::None && p.phy.prepared() && p.phy.bias_users() == 2);
  CHECK(p.cmn_regs.wrote_exactly({{cmn::kPllCntrl, 1}, {cmn::kGlblDigtopSpare4, 1}, {cmn::kGlblDigtopSpare4, 0}, {cmn::kCtrl3, 0x04},
                                  {cmn::kClkCfg1, 0x30}, {cmn::kRbufCtrl, 1}}));
  CHECK(p.pll_regs.write_count() == 0);
  p.cmn_regs.clear_log();
  p.phy.unprepare();
  CHECK(p.cmn_regs.wrote_exactly({{cmn::kClkCfg1, 0x10}, {cmn::kPllCntrl, 0}, {cmn::kRbufCtrl, 0}}));
  CHECK(!p.phy.prepared() && p.phy.bias_users() == 1);
  p.cmn_regs.clear_log();
  p.phy.unprepare();   // twice: nothing
  CHECK(p.cmn_regs.write_count() == 0);

  // The lock never comes: PLL_CNTRL off again, the bias count back, the 5 ms spent in 100 us steps.
  p.pll_regs.poke(pll::kCommonStatusOne, 0);
  const uint64_t before = p.time.total_delay_us();
  CHECK(p.phy.prepare() == DsiPhyError::Timeout && !p.phy.prepared() && p.phy.bias_users() == 1);
  CHECK(p.time.total_delay_us() - before >= 5000);
  CHECK(p.cmn_regs.wrote_exactly({{cmn::kPllCntrl, 1}, {cmn::kPllCntrl, 0}}));
}

static void test_bias_alone() {
  // Without the PHY's own user the set-rate switches the bias on and off around its writes, 250 ns each way (1 us here).
  Phy p("7nm", 0);
  CHECK(p.phy.set_rate(request_1g().dividers, false, Dsi7nmSsc{}) == DsiPhyError::None);
  CHECK(p.log.in_order({"cmn r 0x24 0x0", "cmn w 0x24 0x20", "pll w 0x28 0xc0", "delay 1", "pll w 0xbc 0x12"}));
  CHECK(p.log.in_order({"pll w 0x260 0x22", "cmn r 0x24 0x20", "cmn w 0x24 0x0", "pll w 0x28 0x0", "delay 1", "pll r 0x154 0x0"}));
  CHECK(p.phy.bias_users() == 0);
  // Spread spectrum: the registers after the frequency-independent ones, before the bias goes off.
  p.pll_regs.clear_log();
  Dsi7nmSsc ssc{true};
  ssc.center = true;
  Dsi7nmDividers d = dividers("7nm", 1500 * kMHz / 8, 125 * kMHz);
  CHECK(p.phy.set_rate(d, false, ssc) == DsiPhyError::None);
  CHECK(p.pll_regs.wrote_in_order({{pll::kPerfOptimize, 0x22}, {pll::kSscStepsizeLow1, 487 & 0xff}, {pll::kSscStepsizeHigh1, 487 >> 8},
                                   {pll::kSscDivPerLow1, 302 & 0xff}, {pll::kSscDivPerHigh1, 302 >> 8}, {pll::kSscAdjperLow1, 2},
                                   {pll::kSscAdjperHigh1, 0}, {pll::kSscControl, 3}, {pll::kSystemMuxes, 0}}));
  // Bad dividers are refused before anything is written.
  p.pll_regs.clear_log();
  d.bit_div = 16;
  CHECK(p.phy.set_rate(d, false, Dsi7nmSsc{}) == DsiPhyError::BadArgument && p.pll_regs.write_count() == 0);
}

static void test_bonded() {
  drivertest::EventLog shared;
  Phy master("sm8750", 0, "m.");
  Phy slave("sm8750", 1, "s.");
  master.phy.set_slave(&slave.phy);
  Dsi7nmPhyRequest r = request_1g("sm8750");
  r.usecase = DsiPhyUsecase::BondedMaster;
  Dsi7nmPhyRequest rs = r;
  rs.usecase = DsiPhyUsecase::BondedSlave;
  rs.dividers = Dsi7nmDividers{};   // ignored on the slave
  CHECK(slave.phy.enable(rs, nullptr) == DsiPhyError::None);
  CHECK(master.phy.enable(r, nullptr) == DsiPhyError::None);
  // Slave: BITCLK_SEL = 1 (external PLL), no PLL programming of its own but the master's PERF_OPTIMIZE.
  CHECK(slave.cmn_regs.writes_to(cmn::kClkCfg1) == std::vector<uint64_t>{0x4});
  CHECK(slave.pll_regs.wrote_exactly({{pll::kPerfOptimize, 0x22}}));
  CHECK(slave.cmn_regs.writes_to(cmn::kCtrl5).empty());
  // Master: CTRL_5 = 7 on V7_2, BITCLK_SEL 0.
  CHECK(master.cmn_regs.wrote_in_order({{cmn::kCtrl2, 0x40}, {cmn::kCtrl5, 0x07}, {cmn::kClkCfg1, 0}}));
  CHECK(slave.phy.prepare() == DsiPhyError::NotReady);
  // Prepare acts on both: the slave gets the digital reset, the global clock and the resync FIFO.
  slave.cmn_regs.clear_log();
  CHECK(master.phy.prepare() == DsiPhyError::None);
  CHECK(slave.cmn_regs.wrote_exactly({{cmn::kGlblDigtopSpare4, 1}, {cmn::kGlblDigtopSpare4, 0}, {cmn::kCtrl3, 0x04}, {cmn::kClkCfg1, 0x34},
                                      {cmn::kRbufCtrl, 1}}));
  CHECK(slave.phy.bias_users() == 2 && master.phy.bias_users() == 2);
  slave.cmn_regs.clear_log();
  master.phy.unprepare();
  CHECK(slave.cmn_regs.wrote_exactly({{cmn::kClkCfg1, 0x14}, {cmn::kPllCntrl, 0}, {cmn::kRbufCtrl, 0}}));
  CHECK(slave.phy.bias_users() == 1 && master.phy.bias_users() == 1);
  // A lock time-out also gives the slave's bias back.
  master.pll_regs.poke(pll::kCommonStatusOne, 0);
  CHECK(master.phy.prepare() == DsiPhyError::Timeout && slave.phy.bias_users() == 1);
}

static void test_disable() {
  Phy p("sm8450", 0);
  CHECK(p.phy.enable(request_1g("sm8450"), nullptr) == DsiPhyError::None);
  CHECK(p.phy.prepare() == DsiPhyError::None);
  p.cmn_regs.clear_log();
  p.lane_regs.clear_log();
  p.log.clear();
  p.phy.disable();
  CHECK(p.lane_regs.wrote_exactly({{ln::kLnLprxCtrl, 0}}));
  CHECK(p.cmn_regs.wrote_exactly({{cmn::kGlblDigtopSpare10, 0}, {cmn::kCtrl0, 0x60}, {cmn::kLaneCtrl0, 0}, {cmn::kCtrl0, 0}}));
  CHECK(p.log.in_order({"cmn w 0x1ac 0x0", "delay 2", "cmn r 0x24 0x7f", "cmn w 0x24 0x60"}));
  CHECK(!p.phy.enabled() && !p.phy.prepared() && p.phy.bias_users() == 0);
  // V4_1 has no SPARE10 step.
  Phy q("7nm", 0);
  CHECK(q.phy.enable(request_1g(), nullptr) == DsiPhyError::None);
  q.cmn_regs.clear_log();
  q.phy.disable();
  CHECK(q.cmn_regs.writes_to(cmn::kGlblDigtopSpare10).empty() && q.time.total_delay_us() == 0);
}

static void test_save_restore() {
  Phy p("7nm", 0);
  CHECK(p.phy.restore_state() == DsiPhyError::NotReady);
  Dsi7nmPhyRequest r = request_1g();
  r.dividers = dividers("7nm", 125 * kMHz, 40 * kMHz);   // pll_by_2_bit / 13
  CHECK(p.phy.enable(r, nullptr) == DsiPhyError::None);
  p.phy.save_state();
  CHECK(p.phy.bias_users() == 1);
  p.collapse();
  p.pll_regs.clear_log();
  p.cmn_regs.clear_log();
  CHECK(p.phy.restore_state() == DsiPhyError::None);
  // The dividers first, then the set-rate at the saved 1 GHz.
  CHECK(p.pll_regs.writes_to(pll::kDecimalDivStart1) == std::vector<uint64_t>{26});
  CHECK(p.cmn_regs.peek(cmn::kClkCfg0) == 0xd1 && (p.cmn_regs.peek(cmn::kClkCfg1) & 3) == 1 && (p.pll_regs.peek(pll::kPllOutdivRate) & 3) == 0);
  CHECK(p.log.in_order({"cmn w 0x10 0xd1", "pll w 0xbc 0x12"}));

  // A PHY whose PLL the firmware set: the state comes from the registers (VCO from the start values).
  Phy f("7nm", 0);
  f.pll_regs.poke(pll::kDecimalDivStart1, 39);
  f.pll_regs.poke(pll::kFracDivStartMid1, 0x40);
  f.pll_regs.poke(pll::kPllOutdivRate, 1);
  f.cmn_regs.poke(cmn::kClkCfg0, 0x52);
  f.phy.save_state();
  f.pll_regs.clear_log();
  CHECK(f.phy.restore_state() == DsiPhyError::None);
  CHECK(f.pll_regs.writes_to(pll::kDecimalDivStart1) == std::vector<uint64_t>{39});
  CHECK(f.pll_regs.writes_to(pll::kFracDivStartMid1) == std::vector<uint64_t>{0x40});
  // A PLL the firmware left off saves nothing usable.
  Phy z("7nm", 0);
  z.phy.save_state();
  CHECK(z.phy.restore_state() == DsiPhyError::BadArgument);
}

int main() {
  test_configs();
  test_dividers();
  test_pll_values();
  test_ssc();
  test_analog();
  test_enable_dphy();
  test_enable_variants();
  test_enable_cphy();
  test_enable_failures();
  test_prepare();
  test_bias_alone();
  test_bonded();
  test_disable();
  test_save_restore();
  if (g_failed) {
    printf("QcomDisplayDsiPhy7nmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayDsiPhy7nmTest: all passed\n");
  return 0;
}
