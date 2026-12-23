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

// The DSI 28 nm PHY and PLL (DisplayMdpDpu.md 15.6; DisplayMdpDpu.Algorithms.md 1.1, 2.4) against register models: the variant
// table, the divider tree, the loop-filter table and the fractional / integer feedback values, the PLL write order (with the LP
// 1 ms wait), the HPM, 8226 and LP lock sequences with their retries and time-outs, the PHY enable in DCDC and LDO regulator mode,
// the BITCLK_HS_SEL rule of a bonded DSI1, disable and the restore after a power collapse.
#include <stdio.h>
#include <initializer_list>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhy28nm.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace phyr = dsi_reg::dsi_28nm_phy;
namespace reg = dsi_reg::dsi_28nm_phy_regulator;
namespace pll = dsi_reg::dsi_28nm_phy_pll;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr uint64_t kMHz = 1'000'000;

struct Phy {
  drivertest::EventLog log;
  RegisterModel phy_regs{"phy", 0x200, &log};
  RegisterModel reg_regs{"reg", 0x20, &log};
  RegisterModel pll_regs{"pll", 0x100, &log};
  FakeDriverTime time{&log};
  Dsi28nmPhy phy;

  explicit Phy(const char* config, uint8_t index = 0) : phy(phy_regs, reg_regs, pll_regs, time, *find_dsi_28nm_phy_config(config), index) {
    pll_regs.define(pll::kStatus).reset_value(1).read_only();
  }
};

static Dsi28nmPhyRequest request_800() {
  Dsi28nmPhyRequest r{};
  r.bit_hz = 800 * kMHz;
  CHECK(choose_dsi_28nm_dividers(100 * kMHz, 100 * kMHz, &r.dividers) == DsiPhyError::None);
  return r;
}

static void test_configs() {
  const Dsi28nmPhyConfig* c = find_dsi_28nm_phy_config("HPM");
  CHECK(c != nullptr && c->variant == Dsi28nmVariant::Hpm && dsi_28nm_phy_index(*c, 0xfd923100) == 1);
  c = find_dsi_28nm_phy_config("8937");
  CHECK(c != nullptr && dsi_28nm_lp(c->variant) && dsi_28nm_phy_index(*c, 0x1a94400) == 0);
  c = find_dsi_28nm_phy_config("lp");
  CHECK(c != nullptr && c->io_count == 1 && dsi_28nm_phy_index(*c, 0x1a98500) == 0 && dsi_28nm_phy_index(*c, 0) == -1);
  CHECK(!dsi_28nm_lp(Dsi28nmVariant::M8226) && !dsi_28nm_lp(Dsi28nmVariant::HpmFamilyB));
  CHECK(find_dsi_28nm_phy_config("hpm-fam-b") != nullptr && find_dsi_28nm_phy_config("8960") == nullptr);
}

static void test_dividers() {
  Dsi28nmDividers d{};
  CHECK(choose_dsi_28nm_dividers(100 * kMHz, 100 * kMHz, &d) == DsiPhyError::None);
  CHECK(d.vco_hz == 400 * kMHz && !d.indirect && d.postdiv3 == 4 && d.byte_hz == 100 * kMHz && d.pixel_hz == 100 * kMHz);
  CHECK(choose_dsi_28nm_dividers(50 * kMHz, 25 * kMHz, &d) == DsiPhyError::None);
  CHECK(d.vco_hz == 400 * kMHz && d.indirect && d.postdiv1 == 1 && d.byte_hz == 50 * kMHz && d.postdiv3 == 16);
  CHECK(choose_dsi_28nm_dividers(20 * kMHz, 20 * kMHz, &d) == DsiPhyError::None);
  CHECK(d.vco_hz == 480 * kMHz && d.indirect && d.postdiv1 == 3 && d.byte_hz == 20 * kMHz && d.postdiv3 == 24);
  CHECK(choose_dsi_28nm_dividers(190 * kMHz, 100 * kMHz, &d) == DsiPhyError::BadArgument);   // 760 MHz
  CHECK(choose_dsi_28nm_dividers(2 * kMHz, 1 * kMHz, &d) == DsiPhyError::BadArgument);        // 16 * 16 MHz: below 350
  CHECK(choose_dsi_28nm_dividers(100 * kMHz, 1 * kMHz, &d) == DsiPhyError::BadArgument);      // 400 dividers
  CHECK(choose_dsi_28nm_dividers(100 * kMHz, 500 * kMHz, &d) == DsiPhyError::BadArgument);    // pixel above the VCO
  CHECK(choose_dsi_28nm_dividers(0, 1, &d) == DsiPhyError::BadArgument && choose_dsi_28nm_dividers(1, 0, &d) == DsiPhyError::BadArgument);
  CHECK(choose_dsi_28nm_dividers(100 * kMHz, 100 * kMHz, nullptr) == DsiPhyError::BadArgument);
}

static void test_pll_values() {
  Dsi28nmPllValues v{};
  // 400 MHz is not a multiple of 19.2 MHz: fractional, doubled reference, steps of 38.4 kHz.
  CHECK(compute_dsi_28nm_pll(400 * kMHz, &v) && v.fractional && v.refclk_cfg == pll::kRefclkCfgDblr && v.sdm_cfg0 == 0);
  CHECK(v.dc_offset == 9 && v.sdm_cfg3 == 106 && v.sdm_cfg2 == 126 && v.generated_vco_hz == 399'974'400);
  CHECK(v.cal_cfg11 == 1 && v.cal_cfg10 == 143 && v.lpfr == 8);
  // 384 MHz = 20 * 19.2 MHz: integer, BYP | BYP_DIV(19).
  CHECK(compute_dsi_28nm_pll(384 * kMHz, &v) && !v.fractional && v.refclk_cfg == 0 && v.sdm_cfg0 == (0x40 | 19));
  CHECK(v.dc_offset == 0 && v.sdm_cfg2 == 0 && v.sdm_cfg3 == 0 && v.cal_cfg11 == 1 && v.cal_cfg10 == 128);
  // The loop-filter table, limits inclusive.
  CHECK(compute_dsi_28nm_pll(479'500'000, &v) && v.lpfr == 8);
  CHECK(compute_dsi_28nm_pll(480 * kMHz, &v) && v.lpfr == 11);
  CHECK(compute_dsi_28nm_pll(576 * kMHz, &v) && v.lpfr == 12);
  CHECK(compute_dsi_28nm_pll(600 * kMHz, &v) && v.lpfr == 8);
  CHECK(compute_dsi_28nm_pll(650 * kMHz, &v) && v.lpfr == 9);
  CHECK(compute_dsi_28nm_pll(672 * kMHz, &v) && v.lpfr == 14);
  CHECK(compute_dsi_28nm_pll(700 * kMHz, &v) && v.lpfr == 10);
  CHECK(compute_dsi_28nm_pll(750 * kMHz, &v) && v.lpfr == 11 && v.cal_cfg11 == 2);
  CHECK(!compute_dsi_28nm_pll(751 * kMHz, &v) && !compute_dsi_28nm_pll(349 * kMHz, &v) && !compute_dsi_28nm_pll(400 * kMHz, nullptr));
}

static std::vector<RegisterModel::Write> pll_400_writes() {
  return {{pll::kPostdiv2Cfg, 3}, {pll::kLpfrCfg, 8}, {pll::kLpfc1Cfg, 0x70}, {pll::kLpfc2Cfg, 0x15}, {pll::kChgpumpCfg, 2},
          {pll::kCalCfg3, 0x2b}, {pll::kCalCfg4, 6}, {pll::kLkdetCfg2, 0x0d}, {pll::kSdmCfg1, 9}, {pll::kSdmCfg2, 126}, {pll::kSdmCfg3, 106},
          {pll::kSdmCfg4, 0}, {pll::kRefclkCfg, 1}, {pll::kPwrgenCfg, 0}, {pll::kVcolpfCfg, 0x31}, {pll::kSdmCfg0, 0}, {pll::kCalCfg0, 0x12},
          {pll::kCalCfg6, 0x30}, {pll::kCalCfg7, 0}, {pll::kCalCfg8, 0x60}, {pll::kCalCfg9, 0}, {pll::kCalCfg10, 143}, {pll::kCalCfg11, 1},
          {pll::kEfuseCfg, 0x20}, {pll::kPostdiv1Cfg, 0}, {pll::kVregCfg, 0}, {pll::kPostdiv3Cfg, 3}};
}

static void test_enable() {
  Phy p("hpm");
  DsiPhyTiming t{};
  CHECK(p.phy.enable(request_800(), &t) == DsiPhyError::None && p.phy.enabled());
  DsiPhyTiming ref{};
  CHECK(compute_dsi_phy_timing(DsiPhyTimingVersion::V1, 800 * kMHz, 19'200'000, &ref) == DsiPhyTimingError::None);
  CHECK(t.clk_zero == ref.clk_zero && t.clk_pre == ref.clk_pre);
  const auto u = [](int32_t v) { return static_cast<uint64_t>(v) & 0xff; };
  std::vector<RegisterModel::Write> phy = {
      {phyr::kStrength0, 0xff}, {phyr::kLdoCntrl, 0}, {phyr::kTimingCtrl0, u(ref.clk_zero)}, {phyr::kTimingCtrl1, u(ref.clk_trail)},
      {phyr::kTimingCtrl2, u(ref.clk_prepare)}, {phyr::kTimingCtrl3, (ref.clk_zero & 0x100) ? 1u : 0u}, {phyr::kTimingCtrl4, u(ref.hs_exit)},
      {phyr::kTimingCtrl5, u(ref.hs_zero)}, {phyr::kTimingCtrl6, u(ref.hs_prepare)}, {phyr::kTimingCtrl7, u(ref.hs_trail)},
      {phyr::kTimingCtrl8, u(ref.hs_rqst)}, {phyr::kTimingCtrl9, 3}, {phyr::kTimingCtrl10, 4}, {phyr::kTimingCtrl11, 0},
      {phyr::kCtrl1, 0}, {phyr::kCtrl0, 0x5f}, {phyr::kStrength1, 6}};
  for (uint32_t i = 0; i < 4; ++i) {
    for (const uint32_t cfg : {phyr::kLnCfg0, phyr::kLnCfg1, phyr::kLnCfg2, phyr::kLnCfg3, phyr::kLnCfg4}) phy.push_back({i * 0x40 + cfg, 0});
    phy.push_back({i * 0x40 + phyr::kLnTestDatapath, 0});
    phy.push_back({i * 0x40 + phyr::kLnDebugSel, 0});
    phy.push_back({i * 0x40 + phyr::kLnTestStr0, 1});
    phy.push_back({i * 0x40 + phyr::kLnTestStr1, 0x97});
  }
  for (const RegisterModel::Write& w : std::vector<RegisterModel::Write>{
           {phyr::kLnckCfg4, 0}, {phyr::kLnckCfg1, 0xc0}, {phyr::kLnckTestStr0, 1}, {phyr::kLnckTestStr1, 0xbb}, {phyr::kCtrl0, 0x5f},
           {phyr::kGlblTestCtrl, 1}})
    phy.push_back(w);
  CHECK(p.phy_regs.wrote_exactly(phy));
  // DCDC regulator mode.
  CHECK(p.reg_regs.wrote_exactly({{reg::kCtrl0, 0}, {reg::kCalPwrCfg, 1}, {reg::kCtrl5, 0}, {reg::kCtrl3, 0}, {reg::kCtrl2, 3}, {reg::kCtrl1, 9},
                                  {reg::kCtrl0, 7}, {reg::kCtrl4, 0x20}}));
  // The PLL at 400 MHz with a 1 us wait (not LP), then post-dividers 1 (bypass), 3 (/4).
  CHECK(p.pll_regs.wrote_exactly(pll_400_writes()));
  CHECK(p.log.in_order({"pll w 0x48 0x0", "delay 1", "pll w 0x0 0x1"}));

  p.phy_regs.clear_log();
  p.reg_regs.clear_log();
  p.phy.disable();
  CHECK(p.phy_regs.wrote_exactly({{phyr::kCtrl0, 0}}) && p.reg_regs.wrote_exactly({{reg::kCalPwrCfg, 0}}) && !p.phy.enabled());
}

static void test_enable_variants() {
  // LDO mode: LDO_CNTRL 0x0d on HPM, 0x05 on LP (which also waits 1 ms in the PLL write order).
  {
    Phy p("hpm-fam-b");
    Dsi28nmPhyRequest r = request_800();
    r.regulator_ldo_mode = true;
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::None);
    CHECK(p.reg_regs.wrote_exactly({{reg::kCtrl0, 0}, {reg::kCalPwrCfg, 0}, {reg::kCtrl5, 7}, {reg::kCtrl3, 0}, {reg::kCtrl2, 1}, {reg::kCtrl1, 1},
                                    {reg::kCtrl4, 0x20}}));
    CHECK(p.phy_regs.writes_to(phyr::kLdoCntrl) == std::vector<uint64_t>{0x0d});
  }
  {
    Phy p("lp");
    Dsi28nmPhyRequest r = request_800();
    r.regulator_ldo_mode = true;
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::None);
    CHECK(p.phy_regs.writes_to(phyr::kLdoCntrl) == std::vector<uint64_t>{0x05});
    CHECK(p.log.in_order({"pll w 0x48 0x0", "delay 1000", "pll w 0x0 0x1"}));
  }
  // DSI1: BITCLK_HS_SEL clear as a bonded slave (no PLL programming), set when it runs alone.
  {
    Phy p("8937", 1);
    Dsi28nmPhyRequest r{};
    r.bit_hz = 800 * kMHz;
    r.usecase = DsiPhyUsecase::BondedSlave;
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::None);
    CHECK(p.phy_regs.writes_to(phyr::kGlblTestCtrl) == std::vector<uint64_t>{0} && p.pll_regs.write_count() == 0);
    CHECK(p.phy.prepare() == DsiPhyError::NotReady);
    Phy q("8937", 1);
    CHECK(q.phy.enable(request_800(), nullptr) == DsiPhyError::None);
    CHECK(q.phy_regs.writes_to(phyr::kGlblTestCtrl) == std::vector<uint64_t>{1});
  }
  // Integer mode and the indirect byte path.
  {
    Phy p("8226");
    Dsi28nmPhyRequest r{};
    r.bit_hz = 8 * 48 * kMHz;
    CHECK(choose_dsi_28nm_dividers(48 * kMHz, 48 * kMHz, &r.dividers) == DsiPhyError::None);   // 192 MHz: indirect, postdiv1 1 (384)
    CHECK(r.dividers.vco_hz == 384 * kMHz && r.dividers.indirect);
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::None);
    CHECK(p.pll_regs.writes_to(pll::kSdmCfg0) == std::vector<uint64_t>{0x53} && p.pll_regs.writes_to(pll::kRefclkCfg) == std::vector<uint64_t>{0});
    CHECK(p.pll_regs.writes_to(pll::kVregCfg) == std::vector<uint64_t>{pll::kVregCfgPostdiv1BypassB});
    CHECK(p.pll_regs.writes_to(pll::kPostdiv3Cfg) == std::vector<uint64_t>{7});
  }
  // Failures write nothing.
  {
    Phy p("hpm");
    Dsi28nmPhyRequest r = request_800();
    r.bit_hz = 2500 * kMHz;   // clk_zero 708: above 9 bits
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
    r = request_800();
    r.dividers.vco_hz = 800 * kMHz;
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
    r = request_800();
    r.dividers.postdiv3 = 0;
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
    r = request_800();
    r.bit_hz = 0;
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
    CHECK(p.phy_regs.write_count() == 0 && p.reg_regs.write_count() == 0 && p.pll_regs.write_count() == 0);
    CHECK(p.phy.prepare() == DsiPhyError::NotReady);
  }
}

static uint64_t count(const RegisterModel& r, uint32_t offset, uint64_t value) {
  uint64_t n = 0;
  for (const uint64_t v : r.writes_to(offset)) n += v == value;
  return n;
}

static void test_lock_hpm() {
  Phy p("hpm");
  CHECK(p.phy.enable(request_800(), nullptr) == DsiPhyError::None);
  p.pll_regs.clear_log();
  p.log.clear();
  CHECK(p.phy.prepare() == DsiPhyError::None && p.phy.prepared());
  CHECK(p.pll_regs.wrote_exactly({{pll::kTestCfg, 1}, {pll::kTestCfg, 0}, {pll::kGlbCfg, 1}, {pll::kGlbCfg, 5}, {pll::kGlbCfg, 7}, {pll::kGlbCfg, 15},
                                  {pll::kLkdetCfg2, 0x0c}, {pll::kLkdetCfg2, 0x0d}}));
  CHECK(p.log.in_order({"pll w 0x20 0x1", "delay 1", "pll w 0x20 0x5", "delay 200", "pll w 0x20 0x7", "delay 500", "pll w 0x20 0xf", "delay 600",
                        "pll w 0x64 0xc", "delay 100", "pll w 0x64 0xd", "pll r 0xc0 0x1"}));
  CHECK(p.phy.prepare() == DsiPhyError::None);   // already prepared: nothing
  p.pll_regs.clear_log();
  p.phy.unprepare();
  CHECK(p.pll_regs.wrote_exactly({{pll::kGlbCfg, 0}}) && !p.phy.prepared());

  // Locks on the second attempt: the power-up again with the LDO toggle between.
  p.pll_regs.poke(pll::kStatus, 0);
  p.pll_regs.clear_log();
  p.log.clear();
  int reads = 0;
  p.pll_regs.define(pll::kStatus).on_read([&](uint64_t) -> uint64_t { return ++reads > 5 ? 1 : 0; });
  CHECK(p.phy.prepare() == DsiPhyError::None);
  CHECK(reads == 6);
  CHECK(p.pll_regs.wrote_in_order({{pll::kLkdetCfg2, 0x0d}, {pll::kTestCfg, 1}, {pll::kTestCfg, 0}, {pll::kGlbCfg, 1}, {pll::kGlbCfg, 5}, {pll::kGlbCfg, 7},
                                   {pll::kGlbCfg, 5}, {pll::kGlbCfg, 7}, {pll::kGlbCfg, 15}, {pll::kLkdetCfg2, 0x0c}, {pll::kLkdetCfg2, 0x0d}}));
  CHECK(p.log.in_order({"pll w 0x20 0x7", "delay 250", "pll w 0x20 0x5", "delay 200", "pll w 0x20 0x7", "delay 500"}));
  p.phy.unprepare();

  // Never locks: three power-ups of two attempts, every read 100 us apart, then GLB_CFG = 0.
  reads = -1000;
  p.pll_regs.clear_log();
  CHECK(p.phy.prepare() == DsiPhyError::Timeout && !p.phy.prepared());
  CHECK(reads == -1000 + 3 * 2 * 5);
  CHECK(count(p.pll_regs, pll::kTestCfg, 1) == 9);
  const std::vector<uint64_t> glb = p.pll_regs.writes_to(pll::kGlbCfg);
  CHECK(!glb.empty() && glb.back() == 0);
}

static void test_lock_8226_and_lp() {
  {
    Phy p("8226");
    CHECK(p.phy.enable(request_800(), nullptr) == DsiPhyError::None);
    int reads = 0;
    p.pll_regs.define(pll::kStatus).on_read([&](uint64_t) -> uint64_t { return ++reads > 10 ? 1 : 0; });   // the third attempt locks
    p.pll_regs.clear_log();
    p.log.clear();
    CHECK(p.phy.prepare() == DsiPhyError::None && reads == 11);
    CHECK(p.pll_regs.wrote_in_order({{pll::kTestCfg, 1}, {pll::kTestCfg, 0}, {pll::kCalCfg1, 0x34}, {pll::kGlbCfg, 1}, {pll::kGlbCfg, 5},
                                     {pll::kGlbCfg, 15}, {pll::kLkdetCfg2, 0x0d}, {pll::kLkdetCfg2, 0x0c}, {pll::kLkdetCfg2, 0x0d},
                                     {pll::kTestCfg, 1}, {pll::kTestCfg, 0}, {pll::kPwrgenCfg, 0}, {pll::kGlbCfg, 5}, {pll::kGlbCfg, 15}}));
    CHECK(p.log.in_order({"pll w 0x14 0x0", "delay 50", "pll w 0x20 0x5", "delay 100", "pll w 0x20 0xf", "delay 600"}));
    CHECK(count(p.pll_regs, pll::kTestCfg, 1) == 3);
    // Seven failed attempts.
    p.phy.unprepare();
    reads = -1000;
    CHECK(p.phy.prepare() == DsiPhyError::Timeout && reads == -1000 + 7 * 5);
  }
  {
    Phy p("lp");
    CHECK(p.phy.enable(request_800(), nullptr) == DsiPhyError::None);
    p.pll_regs.clear_log();
    p.log.clear();
    CHECK(p.phy.prepare() == DsiPhyError::None);
    CHECK(p.pll_regs.wrote_exactly({{pll::kTestCfg, 1}, {pll::kTestCfg, 0}, {pll::kCalCfg1, 0x34}, {pll::kGlbCfg, 1}, {pll::kGlbCfg, 5},
                                    {pll::kGlbCfg, 15}, {pll::kLkdetCfg2, 0x04}, {pll::kLkdetCfg2, 0x05}}));
    CHECK(p.log.in_order({"pll w 0x64 0x5", "delay 512", "pll r 0xc0 0x1"}));
    p.phy.unprepare();
    p.pll_regs.poke(pll::kStatus, 0);
    const uint64_t before = p.time.total_delay_us();
    CHECK(p.phy.prepare() == DsiPhyError::Timeout);
    CHECK(p.pll_regs.read_count(pll::kStatus) == 1 + 10 && p.time.total_delay_us() - before >= 512 + 10 * 50);
    CHECK(p.pll_regs.peek(pll::kGlbCfg) == 0);
  }
}

static void test_restore() {
  Phy p("hpm");
  CHECK(p.phy.restore_state() == DsiPhyError::NotReady);
  CHECK(p.phy.enable(request_800(), nullptr) == DsiPhyError::None);
  for (uint32_t o = 0; o < 0x100; o += 4)
    if (o != pll::kStatus) p.pll_regs.poke(o, 0);
  p.pll_regs.clear_log();
  CHECK(p.phy.restore_state() == DsiPhyError::None);
  CHECK(p.pll_regs.wrote_exactly(pll_400_writes()));
  Dsi28nmDividers d = request_800().dividers;
  d.postdiv1 = 17;
  p.pll_regs.clear_log();
  CHECK(p.phy.set_rate(d) == DsiPhyError::BadArgument && p.pll_regs.write_count() == 0);
}

int main() {
  test_configs();
  test_dividers();
  test_pll_values();
  test_enable();
  test_enable_variants();
  test_lock_hpm();
  test_lock_8226_and_lp();
  test_restore();
  if (g_failed) {
    printf("QcomDisplayDsiPhy28nmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayDsiPhy28nmTest: all passed\n");
  return 0;
}
