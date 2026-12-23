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

// The DSI 14 nm PHY and PLL (DisplayMdpDpu.md 15.6; DisplayMdpDpu.Algorithms.md 1.2, 2.3) against register models: the
// configuration rows, the divider tree, the rate values (expected numbers from an independent evaluation of the 2.3 formulas), the
// commit write order with the software reset, spread spectrum on and off, the per-lane timing writes of the version 2 generator,
// the use cases (CLKBUFLR_EN, BANDGAP, LDO VREG_CTRL, BITCLK_HS_SEL on a bonded DSI1), the master copying its post-dividers to the
// slave, the two-stage lock poll with its time-outs, disable, save/restore and the rejected requests that write nothing.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhy14nm.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace cmnr = dsi_reg::dsi_14nm_phy_cmn;
namespace lnr = dsi_reg::dsi_14nm_phy;
namespace pll = dsi_reg::dsi_14nm_phy_pll;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr uint64_t kMHz = 1'000'000;

struct Phy {
  drivertest::EventLog log;
  RegisterModel cmn{"cmn", 0x100, &log};
  RegisterModel lanes{"lane", 0x280, &log};
  RegisterModel pll_regs{"pll", 0x120, &log};
  FakeDriverTime time{&log};
  Dsi14nmPhy phy;

  explicit Phy(const char* config, uint8_t index = 0) : phy(cmn, lanes, pll_regs, time, *find_dsi_14nm_phy_config(config), index) {
    pll_regs.define(pll::kResetSmReadyStatus).reset_value(0x21).read_only();
  }
};

static Dsi14nmPhyRequest request_800() {
  Dsi14nmPhyRequest r{};
  r.bit_hz = 800 * kMHz;
  CHECK(choose_dsi_14nm_dividers(100 * kMHz, 100 * kMHz, &r.dividers) == DsiPhyError::None);
  return r;
}

static void test_configs() {
  const Dsi14nmPhyConfig* c = find_dsi_14nm_phy_config("MSM8996");
  CHECK(c != nullptr && dsi_14nm_phy_index(*c, 0x996400) == 1 && c->supply_load_ua == 17'000);
  c = find_dsi_14nm_phy_config("sdm660");
  CHECK(c != nullptr && dsi_14nm_phy_index(*c, 0xc994400) == 0 && c->supply_load_ua == 73'400);
  c = find_dsi_14nm_phy_config("sm6125");
  CHECK(c != nullptr && c == find_dsi_14nm_phy_config("qcm2290") && c->supply == nullptr && c->io_count == 1);
  CHECK(dsi_14nm_phy_index(*c, 0x5e94400) == 0 && dsi_14nm_phy_index(*c, 0) == -1);
  c = find_dsi_14nm_phy_config("sm6150");
  CHECK(c != nullptr && StringView(c->supply) == StringView("vdda") && c->supply_load_ua == 36'000);
  CHECK(find_dsi_14nm_phy_config("msm8953") != nullptr && find_dsi_14nm_phy_config("sdm845") == nullptr && find_dsi_14nm_phy_config("") == nullptr);
}

static void test_dividers() {
  Dsi14nmDividers d{};
  CHECK(choose_dsi_14nm_dividers(100 * kMHz, 100 * kMHz, &d) == DsiPhyError::None);
  CHECK(d.vco_hz == 1600 * kMHz && d.n1 == 2 && d.n2 == 4 && d.byte_hz == 100 * kMHz && d.pixel_hz == 100 * kMHz);
  CHECK(choose_dsi_14nm_dividers(250 * kMHz, 300 * kMHz, &d) == DsiPhyError::None);   // 2 GHz, N1 1, parent 1 GHz, N2 4
  CHECK(d.vco_hz == 2000 * kMHz && d.n1 == 1 && d.n2 == 4 && d.pixel_hz == 250 * kMHz);
  CHECK(choose_dsi_14nm_dividers(11 * kMHz, 10 * kMHz, &d) == DsiPhyError::None);    // N1 15: 1.32 GHz
  CHECK(d.vco_hz == 1320 * kMHz && d.n1 == 15 && d.n2 == 5);
  CHECK(choose_dsi_14nm_dividers(10 * kMHz, 10 * kMHz, &d) == DsiPhyError::BadArgument);   // 15 * 80 MHz: below 1.3 GHz
  CHECK(choose_dsi_14nm_dividers(326 * kMHz, 300 * kMHz, &d) == DsiPhyError::BadArgument); // 2.608 GHz
  CHECK(choose_dsi_14nm_dividers(100 * kMHz, 20 * kMHz, &d) == DsiPhyError::BadArgument);  // N2 20
  CHECK(choose_dsi_14nm_dividers(100 * kMHz, 500 * kMHz, &d) == DsiPhyError::BadArgument); // above the parent
  CHECK(choose_dsi_14nm_dividers(0, 1, &d) == DsiPhyError::BadArgument && choose_dsi_14nm_dividers(1, 0, &d) == DsiPhyError::BadArgument);
  CHECK(choose_dsi_14nm_dividers(100 * kMHz, 100 * kMHz, nullptr) == DsiPhyError::BadArgument);
}

static void test_pll_values() {
  const Dsi14nmSsc ssc{};
  Dsi14nmPllValues v{};
  CHECK(compute_dsi_14nm_pll(1600 * kMHz, ssc, &v));
  CHECK(v.dec_start == 83 && v.div_frac_start == 349525 && v.plllock_cmp == 2133 && v.plllock_cnt == 1);
  CHECK(v.vco_div_ref == 94 && v.kvco_div_ref == 95 && v.vco_count == 800 && v.kvco_count == 60);
  CHECK(v.ssc_period == 304 && v.ssc_step_size == 54434);
  CHECK(compute_dsi_14nm_pll(2000 * kMHz, ssc, &v) && v.dec_start == 104 && v.div_frac_start == 174762 && v.plllock_cmp == 2666);
  CHECK(v.vco_count == 1000 && v.kvco_count == 40 && v.ssc_step_size == 2507);
  CHECK(compute_dsi_14nm_pll(2400 * kMHz, ssc, &v) && v.dec_start == 125 && v.div_frac_start == 0 && v.plllock_cmp == 3200);
  CHECK(v.kvco_count == 25 && v.ssc_step_size == 16116);
  CHECK(compute_dsi_14nm_pll(2600 * kMHz, ssc, &v) && v.dec_start == 135 && v.div_frac_start == 436906 && v.kvco_count == 0);
  CHECK(compute_dsi_14nm_pll(1300 * kMHz, ssc, &v) && v.plllock_cmp == 1733 && v.kvco_count == 0 && v.ssc_step_size == 44228);
  // The KVCO slope limits.
  CHECK(dsi_14nm_kvco_slope(1300 * kMHz) == 0 && dsi_14nm_kvco_slope(1300 * kMHz + 1) == 600 && dsi_14nm_kvco_slope(1800 * kMHz) == 600);
  CHECK(dsi_14nm_kvco_slope(1800 * kMHz + 1) == 400 && dsi_14nm_kvco_slope(2300 * kMHz) == 0 && dsi_14nm_kvco_slope(2300 * kMHz + 1) == 280);
  CHECK(dsi_14nm_kvco_slope(2600 * kMHz) == 0);
  // Read back.
  CHECK(dsi_14nm_vco_from_registers(83, 349525) / 1000 == 1600 * kMHz / 1000 - 1);   // 1 599 999 981 Hz
  CHECK(dsi_14nm_vco_from_registers(125, 0) == 2400 * kMHz);
  // Out of range or bad spread spectrum.
  CHECK(!compute_dsi_14nm_pll(1299 * kMHz, ssc, &v) && !compute_dsi_14nm_pll(2601 * kMHz, ssc, &v) && !compute_dsi_14nm_pll(1600 * kMHz, ssc, nullptr));
  Dsi14nmSsc bad{};
  bad.frequency_hz = 499;
  CHECK(!compute_dsi_14nm_pll(1600 * kMHz, bad, &v));
  bad = {};
  bad.adjust_period = 0x400;
  CHECK(!compute_dsi_14nm_pll(1600 * kMHz, bad, &v));
  bad.enable = false;   // ignored when off
  CHECK(compute_dsi_14nm_pll(1600 * kMHz, bad, &v) && v.ssc_period == 0 && v.ssc_step_size == 0);
}

static std::vector<RegisterModel::Write> pll_1600_writes() {
  return {{pll::kClkbuflrEn, 1},     {pll::kSysclkEnReset, 0},  {pll::kTxclkEn, 1},        {pll::kResetsmCntrl, 48},  {pll::kResetsmCntrl2, 32},
          {pll::kResetsmCntrl5, 5},  {pll::kVcoDivRef1, 94},    {pll::kVcoDivRef2, 0},     {pll::kKvcoDivRef1, 95},   {pll::kKvcoDivRef2, 0},
          {pll::kPllMisc1, 16},      {pll::kIeTrim, 4},         {pll::kIpTrim, 4},         {pll::kCpSetCur, 9},       {pll::kPllIcpcset, 0},
          {pll::kPllIcpmset, 0},     {pll::kPllIcpSet, 0x24},   {pll::kPllLpf1, 0x1b},     {pll::kIptatTrim, 7},      {pll::kPllCrctrl, 0x12},
          {pll::kDecStart, 83},      {pll::kDivFracStart1, 349525 & 0xff}, {pll::kDivFracStart2, (349525 >> 8) & 0xff},
          {pll::kDivFracStart3, 349525 >> 16}, {pll::kPlllockCmp1, 2133 & 0xff}, {pll::kPlllockCmp2, 2133 >> 8}, {pll::kPlllockCmp3, 0},
          {pll::kPlllockCmpEn, 2},   {pll::kVcoCount1, 800 & 0xff}, {pll::kVcoCount2, 800 >> 8}, {pll::kKvcoCount1, 60}, {pll::kKvcoCount2, 0},
          {pll::kPllLpf2Postdiv, 3}, {pll::kSscAdjPer1, 37},    {pll::kSscAdjPer2, 0},     {pll::kSscPer1, 304 & 0xff}, {pll::kSscPer2, 304 >> 8},
          {pll::kSscStepSize1, 54434 & 0xff}, {pll::kSscStepSize2, 54434 >> 8}, {pll::kSscEnCenter, 1}};
}

static void test_enable() {
  Phy p("msm8996");
  DsiPhyTiming t{};
  CHECK(p.phy.enable(request_800(), &t) == DsiPhyError::None && p.phy.enabled());
  DsiPhyTiming ref{};
  CHECK(compute_dsi_phy_timing(DsiPhyTimingVersion::V2, 800 * kMHz, 19'200'000, &ref) == DsiPhyTimingError::None);
  CHECK(t.clk_pre == ref.clk_pre && t.clk_post == ref.clk_post && t.clk_pre_inc_by_2 == ref.clk_pre_inc_by_2);
  // Lanes: setup values, then the lane's timing, data lanes with the hs_* values and the clock lane with the clk_* ones.
  std::vector<RegisterModel::Write> lanes;
  const auto u = [](int32_t v) { return static_cast<uint64_t>(v) & 0xff; };
  for (uint32_t i = 0; i < 5; ++i) {
    const bool ck = i == 4;
    const uint32_t b = i * 0x80;
    for (const RegisterModel::Write& w : std::vector<RegisterModel::Write>{
             {b + lnr::kLnVregCntrl, 0x1d}, {b + lnr::kLnStrengthCtrl0, 0xff}, {b + lnr::kLnStrengthCtrl1, ck ? 0u : 6u},
             {b + lnr::kLnCfg3, ck ? 0x8fu : 0x0fu}, {b + lnr::kLnCfg2, 0x10}, {b + lnr::kLnTestDatapath, 0}, {b + lnr::kLnTestStr, 0x88},
             {b + lnr::kLnTimingCtrl4, u(ref.hs_exit)}, {b + lnr::kLnTimingCtrl5, u(ck ? ref.clk_zero : ref.hs_zero)},
             {b + lnr::kLnTimingCtrl6, u(ck ? ref.clk_prepare : ref.hs_prepare)}, {b + lnr::kLnTimingCtrl7, u(ck ? ref.clk_trail : ref.hs_trail)},
             {b + lnr::kLnTimingCtrl8, u(ck ? ref.hs_rqst_ckln : ref.hs_rqst)},
             {b + lnr::kLnCfg0, static_cast<uint64_t>(ck ? ref.hs_prep_dly_ckln : ref.hs_prep_dly) << 6}, {b + lnr::kLnCfg1, 0},
             {b + lnr::kLnTimingCtrl9, 3}, {b + lnr::kLnTimingCtrl10, 4}, {b + lnr::kLnTimingCtrl11, 0xa0}})
      lanes.push_back(w);
  }
  CHECK(p.lanes.wrote_exactly(lanes));
  // 800 Mb/s: prepare delays 0 (above 100 / 120 MHz).
  CHECK(ref.hs_prep_dly == 0 && ref.hs_prep_dly_ckln == 0);
  // The common block: enable steps, then the PLL commit with its software reset, then the post-dividers N1 2, N2 4.
  CHECK(p.cmn.wrote_exactly({{cmnr::kLdoCntrl, 0x1c}, {cmnr::kGlblTestCtrl, 1}, {cmnr::kPllCntrl, 0}, {cmnr::kCtrl1, 0x80}, {cmnr::kCtrl1, 0},
                             {cmnr::kGlblTestCtrl, 1}, {cmnr::kCtrl0, 0xff}, {cmnr::kLdoCntrl, 0x3c}, {cmnr::kPllCntrl, 0}, {cmnr::kCtrl1, 0x20},
                             {cmnr::kCtrl1, 0}, {cmnr::kClkCfg1, 1}, {cmnr::kCtrl0, 0xff}, {cmnr::kClkCfg0, 0x42}}));
  CHECK(p.log.in_order({"cmn w 0x20 0x80", "delay 100", "cmn w 0x20 0x0"}));
  CHECK(p.log.in_order({"cmn w 0x20 0x20", "delay 10", "cmn w 0x20 0x0"}));
  CHECK(p.log.in_order({"pll w 0xc4 0x12", "cmn w 0x48 0x0", "cmn w 0x20 0x20"}));   // common block before the reset
  CHECK(p.pll_regs.wrote_exactly(pll_1600_writes()));

  p.cmn.clear_log();
  p.phy.disable();
  CHECK(p.cmn.wrote_exactly({{cmnr::kGlblTestCtrl, 0}, {cmnr::kCtrl0, 0}}) && !p.phy.enabled());
  CHECK(p.phy.prepare() == DsiPhyError::NotReady);
}

static void test_usecases() {
  // Bonded pair: the master's LDO gets VREG_CTRL 32, CLKBUFLR_EN 3, and its post-dividers go to the slave as well; the slave (DSI1)
  // sets BITCLK_HS_SEL, CLKBUFLR_EN 0 and BANDGAP 3 and programs no rate.
  Phy m("sdm660", 0), s("sdm660", 1);
  m.phy.set_slave(&s.phy);
  Dsi14nmPhyRequest r = request_800();
  r.usecase = DsiPhyUsecase::BondedSlave;
  CHECK(s.phy.enable(r, nullptr) == DsiPhyError::None);
  CHECK(s.cmn.writes_to(cmnr::kLdoCntrl) == std::vector<uint64_t>{0x3c});
  CHECK(s.cmn.writes_to(cmnr::kGlblTestCtrl) == (std::vector<uint64_t>{1, 1 | cmnr::kGlblTestCtrlBitclkHsSel}));
  CHECK(s.pll_regs.wrote_exactly({{pll::kClkbuflrEn, 0}, {pll::kPllBandgap, 3}}));
  CHECK(s.phy.prepare() == DsiPhyError::NotReady);
  CHECK(s.phy.set_rate(request_800().dividers, Dsi14nmSsc{}) == DsiPhyError::NotReady);
  s.cmn.clear_log();
  r.usecase = DsiPhyUsecase::BondedMaster;
  CHECK(m.phy.enable(r, nullptr) == DsiPhyError::None);
  CHECK(m.cmn.writes_to(cmnr::kLdoCntrl) == (std::vector<uint64_t>{0x3c, 0x3c}));
  CHECK(m.cmn.writes_to(cmnr::kGlblTestCtrl) == (std::vector<uint64_t>{1, 1}));
  CHECK(m.pll_regs.writes_to(pll::kClkbuflrEn) == std::vector<uint64_t>{3});
  CHECK(s.cmn.wrote_exactly({{cmnr::kClkCfg0, 0x42}}));
  // A master without its slave is rejected and writes nothing.
  Phy lone("msm8953");
  CHECK(lone.phy.enable(r, nullptr) == DsiPhyError::BadArgument && lone.cmn.write_count() == 0);
  // DSI1 standalone: BITCLK_HS_SEL clear.
  Phy one("msm8953", 1);
  CHECK(one.phy.enable(request_800(), nullptr) == DsiPhyError::None);
  CHECK(one.cmn.writes_to(cmnr::kGlblTestCtrl) == (std::vector<uint64_t>{1, 1}));
  // CMN_CLK_CFG0 keeps its other bits.
  Phy keep("sm6150");
  keep.cmn.poke(cmnr::kClkCfg0, 0x300);
  CHECK(keep.phy.enable(request_800(), nullptr) == DsiPhyError::None && keep.cmn.peek(cmnr::kClkCfg0) == 0x342);
}

static void test_timing_variants() {
  // 100 Mb/s: the version 2 prepare delays 3 (clock lane) and 1 (data lanes) land in LN_CFG0 [7:6].
  Phy p("msm8996");
  Dsi14nmPhyRequest r{};
  r.bit_hz = 100 * kMHz;
  CHECK(choose_dsi_14nm_dividers(12'500'000, 12'500'000, &r.dividers) == DsiPhyError::None);
  DsiPhyTiming ref{};
  CHECK(compute_dsi_phy_timing(DsiPhyTimingVersion::V2, 100 * kMHz, 19'200'000, &ref) == DsiPhyTimingError::None);
  CHECK(ref.hs_prep_dly == 1 && ref.hs_prep_dly_ckln == 3);
  const DsiPhyError e = p.phy.enable(r, nullptr);
  if (e == DsiPhyError::None) {
    CHECK(p.lanes.writes_to(0 * 0x80 + lnr::kLnCfg0) == std::vector<uint64_t>{0x40});
    CHECK(p.lanes.writes_to(4 * 0x80 + lnr::kLnCfg0) == std::vector<uint64_t>{0xc0});
  } else {
    // A rate whose counts do not fit (negative hs_rqst) is rejected without a write.
    CHECK(e == DsiPhyError::BadArgument && (ref.hs_rqst < 0 || ref.hs_rqst_ckln < 0) && p.lanes.write_count() == 0);
  }
  // Spread spectrum off: SSC_EN_CENTER 0, no SSC period or step.
  Phy q("msm8996");
  Dsi14nmPhyRequest nossc = request_800();
  nossc.ssc.enable = false;
  CHECK(q.phy.enable(nossc, nullptr) == DsiPhyError::None);
  CHECK(q.pll_regs.writes_to(pll::kSscEnCenter) == std::vector<uint64_t>{0} && q.pll_regs.writes_to(pll::kSscPer1).empty());
  // Centre spread.
  Phy c("msm8996");
  Dsi14nmPhyRequest centre = request_800();
  centre.ssc.center = true;
  CHECK(c.phy.enable(centre, nullptr) == DsiPhyError::None && c.pll_regs.writes_to(pll::kSscEnCenter) == std::vector<uint64_t>{3});
}

static void test_rejected() {
  Phy p("msm8996");
  Dsi14nmPhyRequest r = request_800();
  r.bit_hz = 0;
  CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
  r = request_800();
  r.dividers.n1 = 0;
  CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
  r = request_800();
  r.dividers.n2 = 16;
  CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
  r = request_800();
  r.dividers.vco_hz = 1200 * kMHz;
  CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
  r = request_800();
  r.ssc.frequency_hz = 100;
  CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
  r = request_800();
  r.bit_hz = 4000 * kMHz;   // clk_pre far above 63 even halved, or counts above a byte
  CHECK(p.phy.enable(r, nullptr) != DsiPhyError::None);
  CHECK(p.cmn.write_count() == 0 && p.lanes.write_count() == 0 && p.pll_regs.write_count() == 0 && !p.phy.enabled());
  CHECK(p.phy.set_rate(request_800().dividers, Dsi14nmSsc{}) == DsiPhyError::NotReady && p.phy.restore_state() == DsiPhyError::NotReady);
}

static void test_lock() {
  Phy p("msm8996");
  CHECK(p.phy.enable(request_800(), nullptr) == DsiPhyError::None);
  p.cmn.clear_log();
  p.pll_regs.clear_log();
  p.log.clear();
  CHECK(p.phy.prepare() == DsiPhyError::None && p.phy.prepared());
  CHECK(p.pll_regs.wrote_exactly({{pll::kVrefCfg1, 0x10}}) && p.cmn.wrote_exactly({{cmnr::kPllCntrl, 1}}));
  CHECK(p.log.in_order({"pll w 0x5c 0x10", "cmn w 0x48 0x1", "pll r 0xcc 0x21", "pll r 0xcc 0x21"}));
  CHECK(p.phy.prepare() == DsiPhyError::None && p.pll_regs.read_count(pll::kResetSmReadyStatus) == 2);   // already prepared
  p.cmn.clear_log();
  p.phy.unprepare();
  CHECK(p.cmn.wrote_exactly({{cmnr::kPllCntrl, 0}}) && !p.phy.prepared());

  // Locks on the fourth read, ready on the second after it: 3 + 1 waits of 1 ms.
  int reads = 0;
  p.pll_regs.define(pll::kResetSmReadyStatus).on_read([&](uint64_t) -> uint64_t {
    ++reads;
    return reads < 4 ? 0 : reads < 6 ? 0x20 : 0x21;
  });
  p.cmn.clear_log();
  const uint64_t before = p.time.total_delay_us();
  CHECK(p.phy.prepare() == DsiPhyError::None && reads == 6 && p.time.total_delay_us() - before == 4000);
  p.phy.unprepare();

  // Never locks: 15 reads 1 ms apart, then the PLL is stopped again.
  reads = -1000;
  p.cmn.clear_log();
  CHECK(p.phy.prepare() == DsiPhyError::Timeout && !p.phy.prepared() && reads == -1000 + 15);
  CHECK(p.cmn.wrote_exactly({{cmnr::kPllCntrl, 1}, {cmnr::kPllCntrl, 0}}));
  // Locks but never ready: 15 + 15 reads.
  p.pll_regs.define(pll::kResetSmReadyStatus).on_read([&](uint64_t) -> uint64_t { ++reads; return 0x20; });
  reads = 0;
  CHECK(p.phy.prepare() == DsiPhyError::Timeout && reads == 1 + 15);
}

static void test_save_restore() {
  Phy p("msm8996");
  CHECK(p.phy.enable(request_800(), nullptr) == DsiPhyError::None);
  // The post-dividers were changed behind the driver's back (a clock framework rate change): save reads them.
  p.cmn.poke(cmnr::kClkCfg0, 0x51);
  p.phy.save_state();
  CHECK(p.phy.saved_dividers().n1 == 1 && p.phy.saved_dividers().n2 == 5);
  // Power collapse: everything reads 0; save keeps what it had.
  for (uint32_t o = 0; o < 0x100; o += 4) p.cmn.poke(o, 0);
  for (uint32_t o = 0; o < 0x120; o += 4)
    if (o != pll::kResetSmReadyStatus) p.pll_regs.poke(o, 0);
  p.phy.save_state();
  CHECK(p.phy.saved_dividers().n1 == 1 && p.phy.saved_dividers().n2 == 5);
  p.pll_regs.clear_log();
  p.cmn.clear_log();
  CHECK(p.phy.restore_state() == DsiPhyError::None);
  std::vector<RegisterModel::Write> expect = pll_1600_writes();
  expect.erase(expect.begin());   // CLKBUFLR_EN belongs to the PHY enable
  CHECK(p.pll_regs.wrote_exactly(expect));
  CHECK(p.cmn.peek(cmnr::kClkCfg0) == 0x51 && p.cmn.peek(cmnr::kCtrl0) == 0xff);
  // A bad set-rate writes nothing.
  Dsi14nmDividers d = request_800().dividers;
  d.n1 = 16;
  p.pll_regs.clear_log();
  CHECK(p.phy.set_rate(d, Dsi14nmSsc{}) == DsiPhyError::BadArgument && p.pll_regs.write_count() == 0);
}

int main() {
  test_configs();
  test_dividers();
  test_pll_values();
  test_enable();
  test_usecases();
  test_timing_variants();
  test_rejected();
  test_lock();
  test_save_restore();
  if (g_failed) {
    printf("QcomDisplayDsiPhy14nmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayDsiPhy14nmTest: all passed\n");
  return 0;
}
