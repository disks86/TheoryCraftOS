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

// The DSI 20 nm PHY and PLL of MSM8994 (DisplayMdpDpu.md 15.6; DisplayMdpDpu.Algorithms.md 1.1, 2.5) against register models: the
// instances, the divider tree, the rate values (expected numbers from an independent evaluation of the 2.5 formulas), the PHY enable
// in DCDC and LDO mode with the BITCLK_HS_SEL rule, the divider registers, the full enable sequence of a first lock, the calibration
// codes it saves, the re-lock that overrides them and bypasses calibration, a rate change that calibrates again, the second PLL of a
// bonded pair, lock and ready time-outs with the power-down, unprepare, disable and the rejected requests that write nothing.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhy20nm.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace phyr = dsi_reg::dsi_20nm_phy;
namespace reg = dsi_reg::dsi_20nm_phy_regulator;
namespace pll = dsi_20nm_pll;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr uint64_t kMHz = 1'000'000;

struct Phy {
  drivertest::EventLog log;
  RegisterModel phy_regs{"phy", 0x200, &log};
  RegisterModel reg_regs{"reg", 0x20, &log};
  RegisterModel pll_regs{"pll", pll::kLength, &log};
  FakeDriverTime time{&log};
  Dsi20nmPhy phy;

  explicit Phy(uint8_t index = 0) : phy(phy_regs, reg_regs, pll_regs, time, index) {
    pll_regs.define(pll::kResetSm).reset_value(0x60).read_only();
    pll_regs.define(pll::kCoreKvcoCode).reset_value(0x5b).read_only();   // bit 6 beyond the 6-bit code: masked on re-lock
    pll_regs.define(pll::kCoreVcoTune).reset_value(0x1c3).read_only();
  }
};

static Dsi20nmPhyRequest request_800() {
  Dsi20nmPhyRequest r{};
  r.bit_hz = 800 * kMHz;
  CHECK(choose_dsi_20nm_dividers(100 * kMHz, 100 * kMHz, &r.dividers) == DsiPhyError::None);
  return r;
}

static void test_instances_and_dividers() {
  CHECK(dsi_20nm_phy_index(0xfd998500) == 0 && dsi_20nm_phy_index(0xfd9a0500) == 1 && dsi_20nm_phy_index(0xfd922b00) == -1);
  Dsi20nmDividers d{};
  CHECK(choose_dsi_20nm_dividers(100 * kMHz, 100 * kMHz, &d) == DsiPhyError::None);
  CHECK(d.vco_hz == 800 * kMHz && !d.indirect && d.pixel_div == 4 && d.byte_hz == 100 * kMHz && d.pixel_hz == 100 * kMHz);
  CHECK(choose_dsi_20nm_dividers(20 * kMHz, 15 * kMHz, &d) == DsiPhyError::None);   // 160 MHz: indirect, N 1 (320 MHz)
  CHECK(d.vco_hz == 320 * kMHz && d.indirect && d.n == 1 && d.byte_hz == 20 * kMHz && d.pixel_div == 11 && d.pixel_hz == 14'545'454);
  CHECK(choose_dsi_20nm_dividers(5 * kMHz, 5 * kMHz, &d) == DsiPhyError::None);     // N 4: 320 MHz
  CHECK(d.vco_hz == 320 * kMHz && d.n == 4 && d.byte_hz == 5 * kMHz && d.pixel_div == 32);
  CHECK(choose_dsi_20nm_dividers(1 * kMHz, 1 * kMHz, &d) == DsiPhyError::BadArgument);       // 16 * 15 MHz: below 300 MHz
  CHECK(choose_dsi_20nm_dividers(188 * kMHz, 100 * kMHz, &d) == DsiPhyError::BadArgument);   // 1.504 GHz
  CHECK(choose_dsi_20nm_dividers(100 * kMHz, 1 * kMHz, &d) == DsiPhyError::BadArgument);     // 400 dividers
  CHECK(choose_dsi_20nm_dividers(100 * kMHz, 401 * kMHz, &d) == DsiPhyError::BadArgument);   // above VCO / 2
  CHECK(choose_dsi_20nm_dividers(0, 1, &d) == DsiPhyError::BadArgument && choose_dsi_20nm_dividers(1, 0, &d) == DsiPhyError::BadArgument);
  CHECK(choose_dsi_20nm_dividers(100 * kMHz, 100 * kMHz, nullptr) == DsiPhyError::BadArgument);
}

static void test_pll_values() {
  Dsi20nmPllValues v{};
  CHECK(compute_dsi_20nm_pll(800 * kMHz, &v) && v.dec == 20 && v.frac == 873813);
  CHECK(v.dec_start1 == 0x94 && v.dec_start2 == 0x02 && v.div_frac_start1 == 0xd5 && v.div_frac_start2 == 0xaa && v.div_frac_start3 == 0x75);
  CHECK(v.plllock_cmp1 == 0xa9 && v.plllock_cmp2 == 0x10 && v.plllock_cmp3 == 0 && v.generated_vco_hz == 799'999'987);
  CHECK(compute_dsi_20nm_pll(600 * kMHz, &v) && v.dec_start1 == 0x8f && v.div_frac_start3 == 0x68 && v.plllock_cmp1 == 0x7f && v.plllock_cmp2 == 0x0c);
  CHECK(v.generated_vco_hz == 600 * kMHz);
  CHECK(compute_dsi_20nm_pll(1500 * kMHz, &v) && v.dec_start1 == 0xa7 && v.div_frac_start3 == 0x44 && v.plllock_cmp1 == 0x3f && v.plllock_cmp2 == 0x1f);
  CHECK(compute_dsi_20nm_pll(300 * kMHz, &v) && v.dec_start1 == 0x87 && v.div_frac_start3 == 0x74 && v.plllock_cmp2 == 0x06);
  CHECK(compute_dsi_20nm_pll(768 * kMHz, &v) && v.frac == 0 && v.div_frac_start1 == 0x80 && v.div_frac_start3 == 0x40 && v.plllock_cmp1 == 0xff);
  CHECK(!compute_dsi_20nm_pll(299 * kMHz, &v) && !compute_dsi_20nm_pll(1501 * kMHz, &v) && !compute_dsi_20nm_pll(800 * kMHz, nullptr));
}

static void test_enable() {
  Phy p;
  DsiPhyTiming t{};
  CHECK(p.phy.enable(request_800(), &t) == DsiPhyError::None && p.phy.enabled());
  DsiPhyTiming ref{};
  CHECK(compute_dsi_phy_timing(DsiPhyTimingVersion::V1, 800 * kMHz, 19'200'000, &ref) == DsiPhyTimingError::None);
  CHECK(t.clk_pre == ref.clk_pre && t.clk_post == ref.clk_post);
  // DCDC regulator mode.
  CHECK(p.reg_regs.wrote_exactly({{reg::kCtrl1, 3}, {reg::kCtrl2, 3}, {reg::kCtrl3, 0}, {reg::kCtrl4, 0x20}, {reg::kCalPwrCfg, 1}, {reg::kCtrl0, 3}}));
  CHECK(p.log.in_order({"reg w 0x18 0x1", "phy w 0x1dc 0x0", "reg w 0x0 0x3", "phy w 0x184 0xff"}));
  const auto u = [](int32_t v) { return static_cast<uint64_t>(v) & 0xff; };
  std::vector<RegisterModel::Write> phy = {{phyr::kLdoCntrl, 0}, {phyr::kStrength0, 0xff}, {phyr::kGlblTestCtrl, 0}};
  const uint64_t cfg4[4] = {0x20, 0x40, 0x20, 0};
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t b = i * 0x40;
    for (const RegisterModel::Write& w : std::vector<RegisterModel::Write>{{b + phyr::kLnCfg3, (i >> 1) * 0x40u}, {b + phyr::kLnTestStr0, 1},
                                                                          {b + phyr::kLnTestStr1, 0x46}, {b + phyr::kLnCfg0, 2},
                                                                          {b + phyr::kLnCfg1, 0xa0}, {b + phyr::kLnCfg4, cfg4[i]}})
      phy.push_back(w);
  }
  for (const RegisterModel::Write& w : std::vector<RegisterModel::Write>{
           {phyr::kLnckCfg3, 0x80}, {phyr::kLnckTestStr0, 1}, {phyr::kLnckTestStr1, 0x46}, {phyr::kLnckCfg0, 0}, {phyr::kLnckCfg1, 0xa0},
           {phyr::kLnckCfg2, 0}, {phyr::kLnckCfg4, 0}, {phyr::kTimingCtrl0, u(ref.clk_zero)}, {phyr::kTimingCtrl1, u(ref.clk_trail)},
           {phyr::kTimingCtrl2, u(ref.clk_prepare)}, {phyr::kTimingCtrl3, (ref.clk_zero & 0x100) ? 1u : 0u}, {phyr::kTimingCtrl4, u(ref.hs_exit)},
           {phyr::kTimingCtrl5, u(ref.hs_zero)}, {phyr::kTimingCtrl6, u(ref.hs_prepare)}, {phyr::kTimingCtrl7, u(ref.hs_trail)},
           {phyr::kTimingCtrl8, u(ref.hs_rqst)}, {phyr::kTimingCtrl9, 3}, {phyr::kTimingCtrl10, 4}, {phyr::kTimingCtrl11, 0},
           {phyr::kCtrl1, 0}, {phyr::kStrength1, 6}, {phyr::kCtrl0, 0x7f}})
    phy.push_back(w);
  CHECK(p.phy_regs.wrote_exactly(phy));
  // The dividers: direct (mux 0, bit 7, N 1), HR_OCLK2 3, HR_OCLK3 4 - 1.
  CHECK(p.pll_regs.wrote_exactly({{pll::kPostDividerControl, 0x81}, {pll::kHrOclk2Divider, 3}, {pll::kHrOclk3Divider, 3}}));

  p.phy_regs.clear_log();
  p.reg_regs.clear_log();
  p.phy.disable();
  CHECK(p.phy_regs.wrote_exactly({{phyr::kCtrl0, 0}}) && p.reg_regs.wrote_exactly({{reg::kCalPwrCfg, 0}}) && !p.phy.enabled());
  CHECK(p.phy.prepare() == DsiPhyError::NotReady);
}

static void test_enable_variants() {
  {
    // LDO mode: only LDO_CNTRL = 0x1d, no regulator writes.
    Phy p;
    Dsi20nmPhyRequest r = request_800();
    r.regulator_ldo_mode = true;
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::None && p.reg_regs.write_count() == 0);
    CHECK(p.phy_regs.writes_to(phyr::kLdoCntrl) == std::vector<uint64_t>{0x1d});
  }
  {
    // DSI1 standalone sets BITCLK_HS_SEL; DSI1 as a bonded slave clears it and programs no PLL.
    Phy p(1);
    CHECK(p.phy.enable(request_800(), nullptr) == DsiPhyError::None);
    CHECK(p.phy_regs.writes_to(phyr::kGlblTestCtrl) == std::vector<uint64_t>{1});
    Phy s(1);
    s.phy_regs.poke(phyr::kGlblTestCtrl, 0x11);
    Dsi20nmPhyRequest r{};
    r.bit_hz = 800 * kMHz;
    r.usecase = DsiPhyUsecase::BondedSlave;
    CHECK(s.phy.enable(r, nullptr) == DsiPhyError::None && s.pll_regs.write_count() == 0);
    CHECK(s.phy_regs.writes_to(phyr::kGlblTestCtrl) == std::vector<uint64_t>{0x10});
    CHECK(s.phy.prepare() == DsiPhyError::NotReady && s.phy.set_rate(request_800().dividers) == DsiPhyError::NotReady);
  }
  {
    // The indirect path: mux bit 5 and N, keeping the register's other bits.
    Phy p;
    p.pll_regs.poke(pll::kPostDividerControl, 0x4f);
    Dsi20nmPhyRequest r{};
    r.bit_hz = 160 * kMHz;
    CHECK(choose_dsi_20nm_dividers(5 * kMHz, 5 * kMHz, &r.dividers) == DsiPhyError::None);
    r.bit_hz = 40 * kMHz;
    const DsiPhyError e = p.phy.enable(r, nullptr);
    if (e == DsiPhyError::None) {
      CHECK(p.pll_regs.writes_to(pll::kPostDividerControl) == std::vector<uint64_t>{0x40 | 0x80 | 0x20 | 4});
      CHECK(p.pll_regs.writes_to(pll::kHrOclk3Divider) == std::vector<uint64_t>{31});
    } else {
      CHECK(e == DsiPhyError::BadArgument && p.pll_regs.write_count() == 0);   // the timing at 40 Mb/s does not fit
    }
    Phy q;
    q.pll_regs.poke(pll::kPostDividerControl, 0x4f);
    Dsi20nmPhyRequest r2 = request_800();
    r2.dividers = r.dividers;
    CHECK(q.phy.enable(r2, nullptr) == DsiPhyError::None);
    CHECK(q.pll_regs.writes_to(pll::kPostDividerControl) == std::vector<uint64_t>{0x40 | 0x80 | 0x20 | 4});
    CHECK(q.pll_regs.writes_to(pll::kHrOclk3Divider) == std::vector<uint64_t>{31});
  }
  {
    // Rejected requests write nothing.
    Phy p;
    Dsi20nmPhyRequest r = request_800();
    r.bit_hz = 0;
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
    r = request_800();
    r.dividers.vco_hz = 1600 * kMHz;
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
    r = request_800();
    r.dividers.n = 16;
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
    r = request_800();
    r.dividers.pixel_div = 0;
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
    r = request_800();
    r.bit_hz = 2500 * kMHz;   // clk_zero above 9 bits
    CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
    CHECK(p.phy_regs.write_count() == 0 && p.reg_regs.write_count() == 0 && p.pll_regs.write_count() == 0);
    CHECK(p.phy.restore_state() == DsiPhyError::NotReady && p.phy.set_rate(request_800().dividers) == DsiPhyError::NotReady);
  }
}

static std::vector<RegisterModel::Write> sequence_800(bool relock, uint32_t kvco = 0, uint32_t tune = 0) {
  std::vector<RegisterModel::Write> w = {
      {pll::kPllVcotailEn, 0x82}, {pll::kBiasEnClkbuflrEn, 0x2a}, {pll::kBiasEnClkbuflrEn, 0x2b}, {pll::kResetsmCntrl3, 0x02},
      {pll::kSysClkCtrl, 0x40},   {pll::kIeTrim, 0x0f},           {pll::kIpTrim, 0x0f},           {pll::kPllPhselControl, 0x08},
      {pll::kIptatTrimVccaTxSel, 0x0e}, {pll::kPllBkgKvcoCalEn, 0x08}, {pll::kSysclkEnSelTxband, 0x4a}, {pll::kDivRef1, 0},
      {pll::kDivRef2, 1},         {pll::kPllCntrl, 7},            {pll::kKvcoCalCntrl, 0x1f},     {pll::kKvcoCount1, 0x8a},
      {pll::kVrefCfg3, 0x10},     {pll::kSscEnCenter, 0},         {pll::kFauxEn, 0x0c},           {pll::kPllRxtxepclkEn, 0x0a},
      {pll::kLowPowerRoControl, 0x0f}, {pll::kCmnMode, 0},        {pll::kPllIpSeti, 3},           {pll::kPllCpSeti, 0x3f},
      {pll::kPllIpSetp, 3},       {pll::kPllCpSetp, 0x1f},        {pll::kPllCrctrl, 0x77},        {pll::kDivFracStart1, 0xd5},
      {pll::kDivFracStart2, 0xaa}, {pll::kDivFracStart3, 0x75},   {pll::kDecStart1, 0x94},        {pll::kDecStart2, 0x02},
      {pll::kPlllockCmp1, 0xa9},  {pll::kPlllockCmp2, 0x10},      {pll::kPlllockCmp3, 0},         {pll::kPlllockCmpEn, 1}};
  if (relock) {
    for (const RegisterModel::Write& x : std::vector<RegisterModel::Write>{
             {pll::kKvcoCode, (kvco & 0x3f) | 0x20}, {pll::kPllVcoTune, (tune & 0x7f) | 0x80}, {pll::kResetsmCntrl, 0xac}, {pll::kPllBkgKvcoCalEn, 0x28}})
      w.push_back(x);
  } else {
    w.push_back({pll::kResetsmCntrl, 0x24});
    w.push_back({pll::kResetsmCntrl2, 0x07});
  }
  for (const RegisterModel::Write& x : std::vector<RegisterModel::Write>{{pll::kPllVcotailEn, 3}, {pll::kResetsmCntrl3, 2}, {pll::kResetsmCntrl3, 3}})
    w.push_back(x);
  return w;
}

static void test_lock_and_relock() {
  Phy p;
  CHECK(p.phy.enable(request_800(), nullptr) == DsiPhyError::None);
  p.pll_regs.clear_log();
  p.log.clear();
  // First lock: calibration, then the codes are read and kept.
  CHECK(p.phy.prepare() == DsiPhyError::None && p.phy.prepared() && p.phy.calibrated());
  CHECK(p.pll_regs.wrote_exactly(sequence_800(false)));
  CHECK(p.log.in_order({"pll w 0x54 0x2", "delay 10", "pll w 0x54 0x3", "pll r 0x150 0x60", "pll r 0x150 0x60", "pll r 0x168 0x5b", "pll r 0x160 0x1c3"}));
  CHECK(p.phy.saved_kvco_code() == 0x5b && p.phy.saved_vco_tune() == 0x1c3);
  CHECK(p.phy.prepare() == DsiPhyError::None);   // already prepared
  p.pll_regs.clear_log();
  p.phy.unprepare();
  CHECK(p.pll_regs.wrote_exactly({{pll::kPllVcotailEn, 2}, {pll::kResetsmCntrl3, 6}, {pll::kSysClkCtrl, 0}, {pll::kCmnMode, 1}, {pll::kPllVcotailEn, 0x82},
                                  {pll::kBiasEnClkbuflrEn, 2}}));
  CHECK(!p.phy.prepared());
  p.phy.unprepare();   // twice: nothing
  CHECK(p.pll_regs.write_count() == 6);

  // Same rate again: the saved codes override calibration (the 6-bit KVCO code and 7-bit tune, with their override bits).
  p.pll_regs.clear_log();
  CHECK(p.phy.prepare() == DsiPhyError::None);
  CHECK(p.pll_regs.wrote_exactly(sequence_800(true, 0x5b, 0x1c3)));
  CHECK(p.pll_regs.read_count(pll::kCoreKvcoCode) == 0);
  p.phy.unprepare();

  // A new rate calibrates again.
  Dsi20nmDividers d{};
  CHECK(choose_dsi_20nm_dividers(75 * kMHz, 75 * kMHz, &d) == DsiPhyError::None && d.vco_hz == 600 * kMHz);
  CHECK(p.phy.set_rate(d) == DsiPhyError::None);
  p.pll_regs.clear_log();
  CHECK(p.phy.prepare() == DsiPhyError::None);
  CHECK(p.pll_regs.writes_to(pll::kResetsmCntrl) == std::vector<uint64_t>{0x24} && p.pll_regs.writes_to(pll::kKvcoCode).empty());
  CHECK(p.pll_regs.writes_to(pll::kDecStart1) == std::vector<uint64_t>{0x8f});
  p.phy.unprepare();
}

static void test_lock_failures() {
  Phy p;
  CHECK(p.phy.enable(request_800(), nullptr) == DsiPhyError::None);
  // Never locks: 16 reads 1 ms apart (15 ms), then disable and power-down; no calibration codes kept.
  p.pll_regs.poke(pll::kResetSm, 0);
  p.pll_regs.clear_log();
  const uint64_t before = p.time.total_delay_us();
  CHECK(p.phy.prepare() == DsiPhyError::Timeout && !p.phy.prepared() && !p.phy.calibrated());
  CHECK(p.pll_regs.read_count(pll::kResetSm) == 16 && p.time.total_delay_us() - before == 10 + 15'000);
  std::vector<RegisterModel::Write> expect = sequence_800(false);
  for (const RegisterModel::Write& x : std::vector<RegisterModel::Write>{{pll::kPllVcotailEn, 2}, {pll::kResetsmCntrl3, 6}, {pll::kSysClkCtrl, 0},
                                                                        {pll::kCmnMode, 1}, {pll::kPllVcotailEn, 0x82}, {pll::kBiasEnClkbuflrEn, 2}})
    expect.push_back(x);
  CHECK(p.pll_regs.wrote_exactly(expect));
  // Locked, never ready: 1 + 16 reads.
  p.pll_regs.poke(pll::kResetSm, 0x20);
  p.pll_regs.clear_log();
  CHECK(p.phy.prepare() == DsiPhyError::Timeout && p.pll_regs.read_count(pll::kResetSm) == 17);
  // Locks after three reads: success, calibrated.
  int reads = 0;
  p.pll_regs.define(pll::kResetSm).on_read([&](uint64_t) -> uint64_t { return ++reads >= 3 ? 0x60 : 0; });
  CHECK(p.phy.prepare() == DsiPhyError::None && reads == 4 && p.phy.calibrated());
  p.phy.unprepare();
  // A failed re-lock forgets the rate: the next prepare calibrates again.
  reads = -1000;
  CHECK(p.phy.prepare() == DsiPhyError::Timeout);
  reads = 0;
  p.pll_regs.clear_log();
  CHECK(p.phy.prepare() == DsiPhyError::None && p.pll_regs.writes_to(pll::kResetsmCntrl) == std::vector<uint64_t>{0x24});
}

static void test_bonded_second_pll() {
  Phy p;
  RegisterModel second{"pll1", pll::kLength, &p.log};
  p.phy.set_second_pll(&second);
  Dsi20nmPhyRequest r = request_800();
  r.usecase = DsiPhyUsecase::BondedMaster;
  CHECK(p.phy.enable(r, nullptr) == DsiPhyError::None);
  p.log.clear();
  CHECK(p.phy.prepare() == DsiPhyError::None);
  const std::vector<RegisterModel::Write> cb1 = {{pll::kPllVcotailEn, 0x82}, {pll::kBiasEnClkbuflrEn, 0x2a}, {pll::kBiasEnClkbuflrEn, 0x2b},
                                                 {pll::kResetsmCntrl3, 0x02}};
  const std::vector<RegisterModel::Write> down = {{pll::kSysClkCtrl, 0}, {pll::kCmnMode, 1}, {pll::kPllVcotailEn, 0x82}, {pll::kBiasEnClkbuflrEn, 2}};
  std::vector<RegisterModel::Write> both = cb1;
  both.insert(both.end(), down.begin(), down.end());
  CHECK(second.wrote_exactly(both));
  CHECK(p.log.in_order({"pll1 w 0x54 0x2", "pll w 0x4 0x82", "pll r 0x150 0x60", "pll1 w 0x0 0x0"}));
  second.clear_log();
  p.phy.unprepare();
  CHECK(second.wrote_exactly(down));
  // Standalone: the second PLL is not touched even when set.
  Phy q;
  RegisterModel other{"pll1", pll::kLength};
  q.phy.set_second_pll(&other);
  CHECK(q.phy.enable(request_800(), nullptr) == DsiPhyError::None && q.phy.prepare() == DsiPhyError::None);
  q.phy.unprepare();
  CHECK(other.write_count() == 0);
}

static void test_restore() {
  Phy p;
  CHECK(p.phy.enable(request_800(), nullptr) == DsiPhyError::None);
  p.pll_regs.poke(pll::kPostDividerControl, 0);
  p.pll_regs.poke(pll::kHrOclk3Divider, 0);
  p.pll_regs.clear_log();
  CHECK(p.phy.restore_state() == DsiPhyError::None);
  CHECK(p.pll_regs.wrote_exactly({{pll::kPostDividerControl, 0x81}, {pll::kHrOclk2Divider, 3}, {pll::kHrOclk3Divider, 3}}));
  Dsi20nmDividers d = request_800().dividers;
  d.vco_hz = 200 * kMHz;
  p.pll_regs.clear_log();
  CHECK(p.phy.set_rate(d) == DsiPhyError::BadArgument && p.pll_regs.write_count() == 0);
}

int main() {
  test_instances_and_dividers();
  test_pll_values();
  test_enable();
  test_enable_variants();
  test_lock_and_relock();
  test_lock_failures();
  test_bonded_second_pll();
  test_restore();
  if (g_failed) {
    printf("QcomDisplayDsiPhy20nmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayDsiPhy20nmTest: all passed\n");
  return 0;
}
