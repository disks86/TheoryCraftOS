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

// The HDMI PHYs and PLLs (DisplayMdpDpu.md 15.7, DisplayMdpDpu.HdmiPll.md, DisplayMdpDpu.Algorithms.md 3) against register models:
// the generated tables (8960 rate lists with the repeated row folded, 28 nm HPM offsets and lists), the 8x60 power-up and
// power-down with the core's reset pulse, the 8960 rate choice, PLL enable, lock retries and failure, the 8x74 post-divider choice,
// fixed lists, the SDM calculator (checked against every fixed list), the common tail, the two lock polls and the read-back, the
// 8996 and 8998 divider searches and loop values (expected values from an independent evaluation of the document's formulas),
// their programming sequences, lock polls and time-outs, and the resource handling of all five.
#include <stdio.h>
#include <memory>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiEdpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiPllData.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::EventLog;
using drivertest::FakeDriverTime;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;
using hardware::driver::PlatformDevice;
using hardware::driver::PlatformReferenceKind;
using Status = hardware::driver::ResourceStatus;
using W = RegisterModel::Write;
namespace data = hdmi_pll_data;
namespace core = hdmi_reg::hdmi;
namespace r8x60 = hdmi_reg::hdmi_8x60;
namespace r8960 = hdmi_reg::hdmi_8960;
namespace p8960 = hdmi_reg::hdmi_8960_phy_pll;
namespace r8x74 = hdmi_reg::hdmi_8x74;
namespace uni = hdmi_reg::hdmi_28nm_phy_pll;
namespace r8996 = hdmi_reg::hdmi_8996_phy;
namespace com96 = hdmi_reg::hdmi_phy_qserdes_com;
namespace tx96 = hdmi_reg::hdmi_phy_qserdes_tx_lx;
namespace r8998 = hdmi_reg::hdmi_8998_phy;
namespace com98 = hdmi_reg::hdmi_8998_phy_qserdes_com;
namespace tx98 = hdmi_reg::hdmi_8998_phy_txn;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr uint64_t kMHz = 1'000'000;

static PlatformDevice make_phy(std::initializer_list<const char*> supplies, std::initializer_list<const char*> clocks) {
  PlatformDevice d = FakePlatformBus::make("hdmi-phy@9a0600", "qcom,hdmi-phy");
  for (const char* s : supplies) FakePlatformBus::add_reference(d, PlatformReferenceKind::Supply, s, 3);
  for (const char* c : clocks) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, c, 2);
  return d;
}

static uint64_t last(const RegisterModel& m, uint64_t offset) {
  const std::vector<uint64_t> w = m.writes_to(offset);
  return w.empty() ? ~uint64_t{0} : w.back();
}

// ---- generated tables

static void test_tables() {
  CHECK(sizeof(data::kPll8960Rates) / sizeof(data::kPll8960Rates[0]) == 9);
  CHECK(data::kPll8960Rates[0].rate_hz == 154'000'000 && data::kPll8960Rates[0].count == 14);
  CHECK(data::kPll8960Rates[1].rate_hz == 148'500'000 && data::kPll8960Rates[1].count == 27);   // rows 23 and 24 given twice: one write each
  CHECK(data::kPll8960Rates[8].rate_hz == 25'200'000 && data::kPll8960Rates[8].count == 27);
  const data::Pll8960Rate& r148 = data::kPll8960Rates[1];
  uint32_t vcocal4 = 0;
  for (uint32_t i = 0; i < r148.count; ++i) vcocal4 += data::kPll8960Writes[r148.first + i].offset == p8960::kVcocalCfg4;
  CHECK(vcocal4 == 1);
  CHECK(data::kPll8960Writes[r148.first + 6].offset == p8960::kPwrdnB && data::kPll8960Writes[r148.first + 6].value == 0x0a);
  CHECK(data::kPll8960Writes[r148.first + 26].offset == p8960::kVcocalCfg7 && data::kPll8960Writes[r148.first + 26].value == 0x00);
  CHECK(sizeof(data::kHpm28Vcos) / sizeof(data::kHpm28Vcos[0]) == 8);
  CHECK(data::kHpm28Vcos[2].vco_hz == 810'900'000 && data::kHpm28Vcos[6].vco_hz == 1'342'500'000);
  for (const data::Hpm28Vco& v : data::kHpm28Vcos) {
    CHECK(v.count == 39);
    CHECK(data::kHpm28Steps[v.first].target == data::Hpm28Target::Phy && data::kHpm28Steps[v.first].offset == r8x74::kGlbCfg);
    CHECK(data::kHpm28Steps[v.first + 23].target == data::Hpm28Target::Wait && data::kHpm28Steps[v.first + 23].value == 50);
    CHECK(data::kHpm28Steps[v.first + 38].target == data::Hpm28Target::Wait && data::kHpm28Steps[v.first + 38].value == 200);
  }
  CHECK(data::hpm28::kHdmiUniPllPostdiv1Cfg == 0x004 && data::hpm28::kHdmiPhyBistCfg1 == 0x038);
}

// ---- 8x60

struct Rig8x60 {
  EventLog log;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  PlatformDevice device = make_phy({"core-vdda"}, {"slave_iface"});
  RegisterModel phy{"phy", 0x40, &log}, hdmi{"hdmi", 0x400, &log};
  Hdmi8x60Phy p{phy, hdmi, time, resources, device};
};

static void test_8x60() {
  Rig8x60 r;
  CHECK(r.p.power_on(74'250'000) == HdmiPhyError::None && r.p.powered());
  CHECK(r.resources.supply_count(r.device, "core-vdda") == 1 && r.resources.enable_count(r.device, "slave_iface") == 1);
  std::vector<W> want = {{r8x60::kPhyReg0, 0x0c}, {r8x60::kPhyReg1, 0x54}, {r8x60::kPhyReg2, 0x7f}, {r8x60::kPhyReg2, 0x3f},
                         {r8x60::kPhyReg2, 0x1f}, {r8x60::kPhyReg3, 1},    {r8x60::kPhyReg9, 0},    {r8x60::kPhyReg12, 3},
                         {r8x60::kPhyReg2, 0x01}, {r8x60::kPhyReg2, 0x81}};
  for (uint32_t o = r8x60::kPhyReg4; o <= r8x60::kPhyReg11; o += 4) want.push_back({o, 0});
  want.push_back({r8x60::kPhyReg12, 0x13});
  CHECK(r.phy.wrote_exactly(want));
  r.phy.clear_log();
  r.p.power_off();
  CHECK(r.hdmi.wrote_exactly({{core::kPhyCtrl, core::kPhyCtrlSwReset}, {core::kPhyCtrl, 0}}));
  CHECK(r.phy.wrote_exactly({{r8x60::kPhyReg2, 0x1f}, {r8x60::kPhyReg3, 0}, {r8x60::kPhyReg2, 0xff}}));
  CHECK(r.log.in_order({"delay 10", "phy w 0x8 0x1f", "delay 10", "phy w 0xc 0x0"}));
  CHECK(r.resources.all_off() && !r.p.powered());

  // 27 MHz: OUTVOL_SWING_CTRL 3; an active-low reset polarity inverts the pulse.
  Rig8x60 s;
  s.hdmi.poke(core::kPhyCtrl, core::kPhyCtrlSwResetLow);
  CHECK(s.p.power_on(27 * kMHz) == HdmiPhyError::None && last(s.phy, r8x60::kPhyReg1) == 0x53);
  s.p.power_off();
  CHECK(s.hdmi.wrote_exactly({{core::kPhyCtrl, core::kPhyCtrlSwResetLow}, {core::kPhyCtrl, core::kPhyCtrlSwResetLow | core::kPhyCtrlSwReset}}));
  // Failures: no clock, a supply that fails.
  Rig8x60 f;
  CHECK(f.p.power_on(0) == HdmiPhyError::BadArgument && f.phy.write_count() == 0);
  f.resources.fail("clock_enable", "slave_iface", Status::Failed);
  CHECK(f.p.power_on(74'250'000) == HdmiPhyError::Resource && f.phy.write_count() == 0 && f.resources.all_off() && !f.p.powered());
}

// ---- 8960

struct Rig8960 {
  EventLog log;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  PlatformDevice device = make_phy({"core-vdda"}, {"slave_iface"});
  RegisterModel phy{"phy", 0x50, &log}, pll{"pll", 0xa0, &log};
  Hdmi8960Phy p{phy, pll, time, resources, device};
  explicit Rig8960(uint32_t lock_after_reads) {
    std::shared_ptr<uint32_t> owner = std::make_shared<uint32_t>(0);   // the read count, kept by the hook
    pll.define(p8960::kStatus0).read_only().on_read([owner, lock_after_reads](uint64_t) -> uint64_t {
      return ++*owner > lock_after_reads ? p8960::kStatus0PllLock : 0;
    });
  }
};

static void test_8960_rates() {
  CHECK(hdmi_8960_pll_entry(0) == -1);
  CHECK(hdmi_8960_pll_entry(148'500'000) == 1 && hdmi_8960_pll_entry(150 * kMHz) == 0 && hdmi_8960_pll_entry(300 * kMHz) == 0);
  CHECK(hdmi_8960_pll_entry(74'250'000) == 3 && hdmi_8960_pll_entry(74'200'000) == 3 && hdmi_8960_pll_entry(74'176'000) == 4);
  CHECK(hdmi_8960_pll_entry(27'010'000) == 6 && hdmi_8960_pll_entry(25'200'000) == 8 && hdmi_8960_pll_entry(1) == 8);
  // The rates the PHY can make: an entry within 0.5 % (5 per mille); the modes between the entries are not offered.
  Rig8960 r(0);
  CHECK(r.p.rate_supported(148'500'000) && r.p.rate_supported(148'351'648) && r.p.rate_supported(25'175'000) &&
        r.p.rate_supported(74'250'000) && r.p.rate_supported(154'000'000));
  CHECK(!r.p.rate_supported(0) && !r.p.rate_supported(100'000'000) && !r.p.rate_supported(165'000'000) &&
        !r.p.rate_supported(40'000'000));
}

static void test_8960() {
  Rig8960 r(3);
  CHECK(r.p.power_on(74'250'000) == HdmiPhyError::None && r.p.powered() && r.p.pll_enabled() && r.p.pll_rate_hz() == 74'250'000);
  // The 74.25 MHz list (8 writes), then step 1.
  std::vector<W> pll_want;
  const data::Pll8960Rate& e = data::kPll8960Rates[3];
  CHECK(e.count == 8);
  for (uint32_t i = 0; i < e.count; ++i) pll_want.push_back({data::kPll8960Writes[e.first + i].offset, data::kPll8960Writes[e.first + i].value});
  pll_want.insert(pll_want.end(), {{p8960::kLockdetCfg2, 0x8d}, {p8960::kLockdetCfg0, 0x10}, {p8960::kLockdetCfg1, 0x1a},
                                   {p8960::kLockdetCfg2, 0x0d}, {p8960::kPwrdnB, 0x08}});
  CHECK(r.pll.wrote_exactly(pll_want));
  CHECK(pll_want[0].offset == p8960::kPwrdnB && pll_want[0].value == 0x0a && pll_want[1].offset == p8960::kRefclkCfg);   // the document's list
  std::vector<W> phy_want = {{r8960::kPhyReg12, 0x20}, {r8960::kPhyReg12, 0x00}, {r8960::kPhyReg2, 0x3f}, {r8960::kPhyReg12, 0x80},
                             {r8960::kPhyReg2, 0x80}, {r8960::kPhyReg2, 0}, {r8960::kPhyReg0, 0x1b}, {r8960::kPhyReg1, 0xf2}};
  for (uint32_t o = r8960::kPhyReg4; o <= r8960::kPhyReg11; o += 4) phy_want.push_back({o, 0});
  phy_want.push_back({r8960::kPhyReg3, 0x20});
  CHECK(r.phy.wrote_exactly(phy_want));
  CHECK(r.pll.read_count(p8960::kStatus0) == 4);
  CHECK(r.log.in_order({"pll w 0x48 0x8d", "delay 10", "pll w 0x48 0xd", "phy w 0x30 0x20", "delay 10", "phy w 0x30 0x0"}));
  r.phy.clear_log();
  r.pll.clear_log();
  r.p.power_off();
  CHECK(r.phy.wrote_exactly({{r8960::kPhyReg12, 0}, {r8960::kPhyReg2, 0x7f}}));
  CHECK(r.pll.wrote_exactly({{p8960::kPwrdnB, 0x02}}));   // PD_PLL on, PLL_PWRDN_B off
  CHECK(r.resources.all_off() && !r.p.powered() && !r.p.pll_enabled());

  // Lock after the first time-out: one lock-detector pulse and the 350 µs wait, then success.
  Rig8960 s(1000 + 5);
  CHECK(s.p.power_on(148'500'000) == HdmiPhyError::None);
  CHECK(s.log.in_order({"delay 1", "pll w 0x48 0x8d", "delay 10", "pll w 0x48 0xd", "delay 350"}) && s.pll.read_count(p8960::kStatus0) == 1006);

  // Never locks: 11 rounds of 1000 reads, 10 pulses, the PLL disabled, the PHY powered down, everything off.
  Rig8960 t(~0u);
  CHECK(t.p.power_on(25'200'000) == HdmiPhyError::Timeout && !t.p.powered() && !t.p.pll_enabled());
  CHECK(t.pll.read_count(p8960::kStatus0) == 11 * 1000);
  uint32_t pulses = 0;
  for (uint64_t v : t.pll.writes_to(p8960::kLockdetCfg2)) pulses += v == 0x8d;
  CHECK(pulses == 1 + 10);
  CHECK(last(t.phy, r8960::kPhyReg2) == 0x7f && (last(t.phy, r8960::kPhyReg12) & r8960::kPhyReg12PwrdnB) == 0 && t.resources.all_off());

  Rig8960 u(0);
  CHECK(u.p.pll_enable() == HdmiPhyError::NotReady && u.p.power_on(0) == HdmiPhyError::BadArgument && u.pll.write_count() == 0);
}

// ---- 8x74 (28 nm HPM)

struct Rig8x74 {
  EventLog log;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  PlatformDevice device = make_phy({"core-vdda", "vddio"}, {"iface", "alt_iface"});
  RegisterModel phy{"phy", 0x60, &log}, pll{"pll", 0xc4, &log};
  Hdmi8x74Phy p{phy, pll, time, resources, device};
  Rig8x74() {
    pll.define(uni::kStatus).reset_value(1).read_only();
    phy.define(r8x74::kStatus).reset_value(1).read_only();
  }
};

static void test_hpm_math() {
  HdmiHpmRate rate{};
  CHECK(hdmi_hpm_rate(25'200'000, &rate) && rate.vco_hz == 756 * kMHz && rate.post_div == 6 && rate.post_div_code == 3);
  CHECK(hdmi_hpm_rate(27 * kMHz, &rate) && rate.vco_hz == 810 * kMHz && rate.post_div == 6);
  CHECK(hdmi_hpm_rate(27'030'000, &rate) && rate.vco_hz == 810'900'000);
  CHECK(hdmi_hpm_rate(65 * kMHz, &rate) && rate.vco_hz == 650 * kMHz && rate.post_div == 2 && rate.post_div_code == 1);
  CHECK(hdmi_hpm_rate(74'250'000, &rate) && rate.vco_hz == 742'500'000 && rate.post_div == 2);
  CHECK(hdmi_hpm_rate(108 * kMHz, &rate) && rate.vco_hz == 1080 * kMHz && rate.post_div == 2);
  CHECK(hdmi_hpm_rate(148'500'000, &rate) && rate.vco_hz == 742'500'000 && rate.post_div == 1 && rate.post_div_code == 0);
  CHECK(hdmi_hpm_rate(297 * kMHz, &rate) && rate.vco_hz == 1485 * kMHz && rate.post_div == 1);
  CHECK(hdmi_hpm_rate(110 * kMHz, &rate) && rate.vco_hz == 1100 * kMHz && rate.post_div == 2);
  CHECK(hdmi_hpm_rate(30 * kMHz, &rate) && rate.vco_hz == 600 * kMHz && rate.post_div == 4);
  CHECK(!hdmi_hpm_rate(361 * kMHz, &rate) && !hdmi_hpm_rate(19 * kMHz, &rate) && !hdmi_hpm_rate(0, &rate) && !hdmi_hpm_rate(74'250'000, nullptr));
  // The PHY offers exactly the rates the PLL can make.
  Rig8x74 g;
  CHECK(g.p.rate_supported(148'500'000) && g.p.rate_supported(25'200'000) && g.p.rate_supported(297 * kMHz));
  CHECK(!g.p.rate_supported(361 * kMHz) && !g.p.rate_supported(19 * kMHz) && !g.p.rate_supported(0));
  // The calculator (an independent evaluation of the integer formulas: 700 MHz -> dc_offset 17, seed 0x3aaa).
  HdmiHpmSdm sdm = hdmi_hpm_sdm(700 * kMHz);
  CHECK(sdm.dc_offset == 17 && sdm.seed == 0x3aaa);
  sdm = hdmi_hpm_sdm(1188 * kMHz);
  CHECK(sdm.dc_offset == 29 && sdm.seed == 0xf000);
  // The calculator reproduces SDM_CFG1..4 of the six fixed lists whose VCO is a multiple of 0.5 MHz. The 810.9 MHz list holds
  // seed 0x1d66 and the 1342.5 MHz list 0xf601 where the calculator gives 0x1e00 and 0xf600: those two lists were tuned by hand
  // (which is why the fixed lists are written as they are and never recomputed).
  for (const data::Hpm28Vco& v : data::kHpm28Vcos) {
    uint32_t cfg[5] = {};
    for (uint32_t i = 0; i < v.count; ++i) {
      const data::Hpm28Step& s = data::kHpm28Steps[v.first + i];
      if (s.target == data::Hpm28Target::Pll && s.offset >= uni::kSdmCfg0 && s.offset <= uni::kSdmCfg4) cfg[(s.offset - uni::kSdmCfg0) / 4] = s.value;
    }
    const HdmiHpmSdm c = hdmi_hpm_sdm(v.vco_hz);
    const uint32_t table_seed = cfg[2] | cfg[3] << 8 | cfg[4] << 16;
    CHECK(cfg[1] == 64 + c.dc_offset);
    if (v.vco_hz == 810'900'000) {
      CHECK(table_seed == 0x1d66 && c.seed == 0x1e00);
    } else if (v.vco_hz == 1'342'500'000) {
      CHECK(table_seed == 0xf601 && c.seed == 0xf600);
    } else {
      CHECK(table_seed == c.seed);
    }
  }
  // Read-back.
  CHECK(hdmi_hpm_vco_from_registers(0xf4, 0x02, 0xb0) == 756 * kMHz);
  CHECK(hdmi_hpm_vco_from_registers(742 & 0xff, 742 >> 8, 0) == 742'500'000);
  CHECK(hdmi_hpm_vco_from_registers(810 & 0xff, 810 >> 8, 0x18) == 810 * kMHz && hdmi_hpm_vco_from_registers(810 & 0xff, 810 >> 8, 0x1d) == 810'900'000);
  CHECK(hdmi_hpm_vco_from_registers(1342 & 0xff, 1342 >> 8, 0) == 1'342'500'000 && hdmi_hpm_vco_from_registers(0x4c, 0x04, 0) == 1100 * kMHz);
}

static void test_8x74_fixed() {
  Rig8x74 r;
  r.pll.poke(uni::kPostdiv1Cfg, 0xf0);
  CHECK(r.p.power_on(25'200'000) == HdmiPhyError::None && r.p.powered() && r.p.pll_enabled() && r.p.vco_hz() == 756 * kMHz);
  CHECK(r.resources.supply_count(r.device, "vddio") == 1 && r.resources.enable_count(r.device, "alt_iface") == 1);
  // PHY power-up first, then the 756 MHz list (39 steps: 37 writes, the waits 50 and 200 µs), the post-divider /6, the enable.
  CHECK(r.phy.wrote_in_order({{r8x74::kAnaCfg0, 0x1b}, {r8x74::kAnaCfg1, 0xf2}, {r8x74::kBistCfg0, 0}, {r8x74::kBistPatn0, 0},
                              {r8x74::kBistPatn1, 0}, {r8x74::kBistPatn2, 0}, {r8x74::kBistPatn3, 0}, {r8x74::kPdCtrl1, 0x20},
                              {r8x74::kGlbCfg, 0x81}, {r8x74::kPdCtrl0, 0x1f}, {r8x74::kAnaCfg2, 0x02}, {r8x74::kTxcalCfg2, 0x02},
                              {r8x74::kTxcalCfg3, 0x05}, {r8x74::kGlbCfg, 0x81}, {r8x74::kPdCtrl0, 0}}));
  CHECK(r.pll.wrote_in_order({{uni::kGlbCfg, 0x01}, {uni::kSdmCfg1, 0x52}, {uni::kSdmCfg3, 0xb0}, {uni::kCalCfg10, 0xf4}, {uni::kCalCfg11, 0x02},
                              {uni::kGlbCfg, 0x0f}, {uni::kVregCfg, 0x04}, {uni::kPostdiv1Cfg, 0xf3}, {uni::kGlbCfg, 0x01}, {uni::kGlbCfg, 0x03},
                              {uni::kGlbCfg, 0x0f}}));
  CHECK(r.log.in_order({"phy w 0x10 0x1f", "delay 50", "pll w 0x20 0xf", "delay 200", "pll w 0x4 0xf3", "phy w 0x18 0x81", "phy w 0x10 0x0",
                        "delay 350", "pll w 0x20 0x1", "delay 5", "pll w 0x20 0x3", "delay 350", "pll w 0x20 0xf", "delay 350", "pll r 0xc0 0x1",
                        "delay 350", "phy r 0x5c 0x1"}));
  CHECK(r.pll.writes_to(uni::kChgpumpCfg).empty());   // the calculator did not run
  CHECK(r.p.read_vco_hz() == 756 * kMHz);
  // A new rate while running: disable (GLB_CFG 0, 5 µs, PHY GLB_CFG 0), the 742.5 MHz list, /2, enable again.
  r.pll.clear_log();
  r.phy.clear_log();
  HdmiHpmRate rate{};
  CHECK(hdmi_hpm_rate(74'250'000, &rate) && r.p.pll_set_rate(rate) == HdmiPhyError::None && r.p.pll_enabled());
  CHECK(r.pll.wrote_in_order({{uni::kGlbCfg, 0}, {uni::kGlbCfg, 0x01}, {uni::kPostdiv1Cfg, 0xf1}, {uni::kGlbCfg, 0x01}, {uni::kGlbCfg, 0x0f}}));
  CHECK(r.phy.writes_to(r8x74::kGlbCfg).front() == 0 && r.p.read_vco_hz() == 742'500'000);
  r.phy.clear_log();
  r.pll.clear_log();
  r.p.power_off();
  CHECK(r.pll.wrote_exactly({{uni::kGlbCfg, 0}}) && r.phy.wrote_exactly({{r8x74::kGlbCfg, 0}, {r8x74::kPdCtrl0, 0x7f}}));
  CHECK(r.resources.all_off() && !r.p.powered());
}

static void test_8x74_calculator() {
  Rig8x74 r;
  CHECK(r.p.power_on(140 * kMHz) == HdmiPhyError::None && r.p.vco_hz() == 700 * kMHz);   // 700 MHz: no fixed list
  CHECK(r.pll.wrote_in_order({{uni::kRefclkCfg, 1}, {uni::kChgpumpCfg, 2}, {uni::kVcolpfCfg, 0x19}, {uni::kVregCfg, 4}, {uni::kPwrgenCfg, 0},
                              {uni::kPostdiv2Cfg, 0}, {uni::kPostdiv3Cfg, 0}, {uni::kLpfrCfg, 0x0e}, {uni::kLpfc1Cfg, 0x20}, {uni::kLpfc2Cfg, 0x0d},
                              {uni::kSdmCfg0, 0}, {uni::kSdmCfg1, 81}, {uni::kSdmCfg2, 0xaa}, {uni::kSdmCfg3, 0x3a}, {uni::kSdmCfg4, 0},
                              {uni::kSscCfg0, 146}, {uni::kSscCfg1, 0}, {uni::kSscCfg2, 0}, {uni::kSscCfg3, 32}, {uni::kLkdetCfg0, 0x10},
                              {uni::kLkdetCfg1, 0x1a}, {uni::kLkdetCfg2, 0x05}, {uni::kCalCfg0, 0x0a}, {uni::kCalCfg1, 0x04}, {uni::kCalCfg2, 0x01},
                              {uni::kCalCfg3, 0}, {uni::kCalCfg4, 0}, {uni::kCalCfg5, 0}, {uni::kCalCfg6, 43}, {uni::kCalCfg7, 0},
                              {uni::kCalCfg8, 96}, {uni::kCalCfg9, 0}, {uni::kCalCfg10, 700 & 0xff}, {uni::kCalCfg11, 700 >> 8},
                              {uni::kGlbCfg, 0x0f}, {uni::kVregCfg, 4}, {uni::kPostdiv1Cfg, 0}}));
  CHECK(r.phy.wrote_in_order({{r8x74::kGlbCfg, 0x81}, {r8x74::kPdCtrl0, 0x1f}, {r8x74::kPdCtrl1, 0}, {r8x74::kAnaCfg2, 0x10}, {r8x74::kAnaCfg0, 0xdb},
                              {r8x74::kAnaCfg1, 0x43}, {r8x74::kAnaCfg2, 0x01}, {r8x74::kAnaCfg3, 0x00}, {r8x74::kDccCfg0, 0xd0},
                              {r8x74::kDccCfg1, 0x1a}, {r8x74::kTxcalCfg0, 0}, {r8x74::kTxcalCfg1, 0}, {r8x74::kTxcalCfg2, 0x01},
                              {r8x74::kTxcalCfg3, 0x05}, {r8x74::kBistPatn0, 0x62}, {r8x74::kBistPatn1, 0x03}, {r8x74::kBistPatn2, 0x69},
                              {r8x74::kBistPatn3, 0x02}, {data::hpm28::kHdmiPhyBistCfg1, 0}, {r8x74::kBistCfg0, 0}}));
  CHECK(r.p.read_vco_hz() == 700 * kMHz);
  // The bands of the tail: 1100 MHz (0x05 / 0x03, TXCAL_CFG2 0) and 1700 MHz (0x06 / 0x03).
  Rig8x74 m;
  CHECK(m.p.power_on(110 * kMHz) == HdmiPhyError::None && last(m.phy, r8x74::kAnaCfg2) == 0x05 && last(m.phy, r8x74::kAnaCfg3) == 0x03 &&
        last(m.phy, r8x74::kTxcalCfg2) == 0 && last(m.pll, uni::kPostdiv1Cfg) == 1);
  Rig8x74 h;
  CHECK(h.p.power_on(340 * kMHz) == HdmiPhyError::None && last(h.phy, r8x74::kAnaCfg2) == 0x06 && last(h.phy, r8x74::kAnaCfg3) == 0x03);
}

static void test_8x74_failures() {
  // The UNI_PLL does not lock: 21 reads 100 µs apart, then disable; the PHY is powered down and everything is off.
  Rig8x74 r;
  r.pll.define(uni::kStatus).reset_value(0).read_only();
  CHECK(r.p.power_on(74'250'000) == HdmiPhyError::Timeout && !r.p.powered() && !r.p.pll_enabled());
  CHECK(r.pll.read_count(uni::kStatus) == 21 && r.phy.read_count(r8x74::kStatus) == 0 && last(r.pll, uni::kGlbCfg) == 0 &&
        last(r.phy, r8x74::kPdCtrl0) == 0x7f && r.resources.all_off());
  // The PHY does not lock.
  Rig8x74 s;
  s.phy.define(r8x74::kStatus).reset_value(0).read_only();
  CHECK(s.p.power_on(74'250'000) == HdmiPhyError::Timeout && s.phy.read_count(r8x74::kStatus) == 21 && last(s.phy, r8x74::kGlbCfg) == 0);
  // Late lock: the PLL answers on the fifth read.
  Rig8x74 t;
  t.pll.define(uni::kStatus).reset_value(0).read_only().script({0, 0, 0, 0, 1});
  CHECK(t.p.power_on(74'250'000) == HdmiPhyError::None && t.pll.read_count(uni::kStatus) == 5);
  // Bad arguments and resources.
  Rig8x74 u;
  CHECK(u.p.pll_enable() == HdmiPhyError::NotReady && u.p.power_on(400 * kMHz) == HdmiPhyError::BadArgument && u.phy.write_count() == 0);
  CHECK(u.p.pll_set_rate(HdmiHpmRate{756 * kMHz, 6, 2}) == HdmiPhyError::BadArgument && u.p.pll_set_rate(HdmiHpmRate{500 * kMHz, 1, 0}) == HdmiPhyError::BadArgument);
  u.resources.fail("supply_enable", "vddio", Status::Failed);
  CHECK(u.p.power_on(74'250'000) == HdmiPhyError::Resource && u.phy.write_count() == 0 && u.resources.all_off());
  // A fixed supply (Unsupported) is left as it is and the power-up goes on.
  Rig8x74 v;
  v.resources.fail("supply_enable", "core-vdda", Status::Unsupported);
  CHECK(v.p.power_on(74'250'000) == HdmiPhyError::None && v.resources.supply_count(v.device, "core-vdda") == 0);
  v.p.power_off();
  CHECK(v.resources.all_off() && v.resources.unbalanced == 0);
}

// ---- 8996 / 8998

struct RigQmp {
  EventLog log;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  PlatformDevice device;
  RegisterModel phy{"phy", 0x100, &log}, com{"com", 0x200, &log};
  RegisterModel tx[4] = {{"tx0", 0x120, &log}, {"tx1", 0x120, &log}, {"tx2", 0x120, &log}, {"tx3", 0x120, &log}};
  HdmiQmpPhyBlocks blocks{phy, com, tx[0], tx[1], tx[2], tx[3]};
  RigQmp(std::initializer_list<const char*> supplies, std::initializer_list<const char*> clocks) : device(make_phy(supplies, clocks)) {}
};

struct Expect {
  uint64_t pixel, vco;
  uint32_t ratio, band, hsclk, dec, frac, gain, cmp, svs, mode;
};

static void test_8996_math() {
  // Expected values from an independent evaluation of Algorithms 3 (exact integer arithmetic, half-down rounding).
  const Expect rows[] = {
      {25'200'000, 8'064'000'000, 4, 3, 40, 105, 0, 2046, 10751, 2, 0},       {27'000'000, 8'100'000'000, 15, 1, 45, 105, 491520, 256, 2879, 2, 0},
      {74'250'000, 8'910'000'000, 12, 0, 41, 116, 16384, 256, 3959, 2, 0},    {148'500'000, 8'910'000'000, 6, 0, 33, 116, 16384, 256, 7919, 2, 0},
      {297'000'000, 8'910'000'000, 3, 0, 36, 116, 16384, 128, 15839, 1, 0},   {594'000'000, 11'880'000'000, 2, 0, 32, 154, 720896, 128, 31679, 1, 0x10}};
  for (const Expect& e : rows) {
    HdmiQmpPll p{};
    CHECK(hdmi_8996_pll(e.pixel, &p));
    CHECK(p.vco_hz == e.vco && p.vco_ratio == e.ratio && p.tx_band == e.band && p.hsclk_sel == e.hsclk && p.dec_start == e.dec &&
          p.frac_start == e.frac && p.integloop_gain == e.gain && p.pll_cmp == e.cmp && p.svs_mode_clk_sel == e.svs && p.phy_mode == e.mode &&
          !p.half_rate);
    const bool frac = e.frac != 0;
    CHECK(p.cpctrl == (frac ? 11u : 0x23u) && p.rctrl == (frac ? 0x16u : 0x10u) && p.cctrl == (frac ? 0x28u : 0x01u));
  }
  HdmiQmpPll p{};
  CHECK(hdmi_8996_pll(594 * kMHz, &p) && p.lane[0][0] == 0x25 && p.lane[0][3] == 0x22 && p.lane[1][3] == 0x27 && p.lane[3][0] == 0x0d && p.lane[3][3] == 0);
  CHECK(hdmi_8996_pll(148'500'000, &p) && p.lane[0][3] == 0x25 && p.lane[1][3] == 0x23 && p.lane[3][0] == 0x0d);
  CHECK(hdmi_8996_pll(25'200'000, &p) && p.lane[0][0] == 0x20 && p.lane[3][3] == 0x0e && p.lane[2][1] == 0);
  CHECK(!hdmi_8996_pll(0, &p) && !hdmi_8996_pll(74'250'000, nullptr) && !hdmi_8996_pll(2'000'000'000, &p));
  // Below about 2.86 MHz no ratio and band reaches 8 GHz, at full or half rate.
  CHECK(!hdmi_8996_pll(2 * kMHz, &p) && hdmi_8996_pll(5 * kMHz, &p) && p.vco_hz == 8'000'000'000 && p.vco_ratio == 20 && p.tx_band == 3);
}

static void test_8996() {
  RigQmp r({"vddio", "vcca"}, {"iface", "ref"});
  r.com.define(com96::kCReadyStatus).reset_value(1).read_only();
  r.phy.define(r8996::kStatus).reset_value(1).read_only();
  Hdmi8996Phy phy(r.blocks, r.time, r.resources, r.device);
  CHECK(phy.power_on(148'500'000) == HdmiPhyError::None && phy.powered() && phy.pll_enabled());
  CHECK(r.resources.supply_count(r.device, "vcca") == 1 && r.resources.enable_count(r.device, "ref") == 1);
  CHECK(r.phy.wrote_exactly({{r8996::kPdCtl, 0}, {r8996::kPdCtl, 1}, {r8996::kTx0Tx1LaneCtl, 0x0f}, {r8996::kTx2Tx3LaneCtl, 0x0f}, {r8996::kMode, 0},
                             {r8996::kPdCtl, 0x1f}, {r8996::kCfg, 1}, {r8996::kCfg, 0x19}, {r8996::kCfg, 0x18}, {r8996::kCfg, 0x19}}));
  CHECK(r.com.wrote_exactly({{com96::kBgCtrl, 0x04}, {com96::kResetsmCntrl, 0x20}, {com96::kSysclkBufEnable, 0x1e}, {com96::kBiasEnClkbuflrEn, 0x07},
                             {com96::kSysclkEnSel, 0x37}, {com96::kSysClkCtrl, 0x02}, {com96::kClkEnable1, 0x0e}, {com96::kSvsModeClkSel, 2},
                             {com96::kBgTrim, 0x0f}, {com96::kPllIvco, 0x0f}, {com96::kVcoTuneCtrl, 0}, {com96::kBgCtrl, 0x06}, {com96::kClkSelect, 0x30},
                             {com96::kHsclkSel, 0x21}, {com96::kLockCmpEn, 0}, {com96::kPllCctrlMode0, 0x28}, {com96::kPllRctrlMode0, 0x16},
                             {com96::kCpCtrlMode0, 0x0b}, {com96::kDecStartMode0, 116}, {com96::kDivFracStart1Mode0, 0x00},
                             {com96::kDivFracStart2Mode0, 0x40}, {com96::kDivFracStart3Mode0, 0x00}, {com96::kIntegloopGain0Mode0, 0x00},
                             {com96::kIntegloopGain1Mode0, 0x01}, {com96::kLockCmp1Mode0, 7919 & 0xff}, {com96::kLockCmp2Mode0, 7919 >> 8},
                             {com96::kLockCmp3Mode0, 0}, {com96::kVcoTuneMap, 0}, {com96::kCoreClkEn, 0x2c}, {com96::kCoreclkDiv, 5},
                             {com96::kCmnConfig, 0x02}, {com96::kRescodeDivNum, 0x15}, {com96::kSscPer1, 0}, {com96::kSscPer2, 0},
                             {com96::kSscStepSize1, 0}, {com96::kSscStepSize2, 0}, {com96::kSscEnCenter, 0x02}}));
  for (uint32_t lane = 0; lane < 4; ++lane) {
    std::vector<W> want = {{tx96::kClkbufEnable, 3}, {tx96::kTxBand, 4}, {tx96::kResetTsyncEn, 3}};
    if (lane == 0 || lane == 2) want.push_back({tx96::kLaneMode, 0x43});
    want.insert(want.end(), {{tx96::kTxDrvLvl, 0x25}, {tx96::kTxEmpPost1Lvl, 0x23}, {tx96::kVmodeCtrl1, 0}, {tx96::kVmodeCtrl2, lane == 3 ? 0u : 0x0du},
                             {tx96::kTxDrvLvlOffset, 0}, {tx96::kResCodeLaneOffset, 0}, {tx96::kTranDrvrEmpEn, 3}, {tx96::kParrateRecDetectIdleEn, 0x40},
                             {tx96::kHpPdEnables, lane == 3 ? 0x03u : 0x0cu}, {tx96::kHighzTransceiverenBiasDrvrEn, 0x6f}});
    CHECK(r.tx[lane].wrote_exactly(want));
  }
  CHECK(r.log.in_order({"phy w 0x4 0x0", "delay 500", "com w 0x170 0x4", "phy w 0x0 0x1", "delay 100", "phy w 0x0 0x19", "delay 100",
                        "com r 0x190 0x1", "phy r 0x9c 0x1", "phy w 0x0 0x18", "delay 1", "phy w 0x0 0x19"}));
  r.phy.clear_log();
  phy.power_off();
  CHECK(r.phy.wrote_exactly({{r8996::kCfg, 0x06}, {r8996::kPdCtl, 0}}) && r.resources.all_off() && !phy.powered());

  // C_READY never comes: 100 reads 150 µs apart, then unprepare and the PHY off.
  RigQmp t({"vddio"}, {"iface"});
  Hdmi8996Phy slow(t.blocks, t.time, t.resources, t.device);
  CHECK(slow.power_on(74'250'000) == HdmiPhyError::Timeout && !slow.powered() && t.com.read_count(com96::kCReadyStatus) == 100);
  CHECK(t.log.contains("delay 150") && last(t.phy, r8996::kPdCtl) == 0 && t.phy.writes_to(r8996::kCfg).back() == 0x06 && t.resources.all_off());
  // PHY_STATUS never comes.
  RigQmp u({"vddio"}, {"iface"});
  u.com.define(com96::kCReadyStatus).reset_value(1).read_only();
  Hdmi8996Phy stuck(u.blocks, u.time, u.resources, u.device);
  CHECK(stuck.set_rate(74'250'000) == HdmiPhyError::None && stuck.prepare() == HdmiPhyError::Timeout && u.phy.read_count(r8996::kStatus) == 100);
  CHECK(stuck.pll().vco_hz == 8'910'000'000 && stuck.pll().vco_ratio == 12);
  // Order of operations and arguments.
  RigQmp v({"vddio"}, {"iface"});
  Hdmi8996Phy idle(v.blocks, v.time, v.resources, v.device);
  CHECK(idle.prepare() == HdmiPhyError::NotReady && idle.power_on(0) == HdmiPhyError::BadArgument && idle.set_rate(1) == HdmiPhyError::BadArgument);
  CHECK(v.phy.write_count() == 0 && v.com.write_count() == 0);
  v.resources.fail("clock_enable", "iface", Status::Timeout);
  CHECK(idle.power_on(74'250'000) == HdmiPhyError::Resource && v.phy.write_count() == 0 && v.resources.all_off());
}

static void test_8998_math() {
  const Expect rows[] = {
      {25'200'000, 8'064'000'000, 4, 3, 40, 105, 0, 392, 10751, 2, 4},       {27'000'000, 8'640'000'000, 4, 3, 40, 112, 524288, 126, 11519, 2, 4},
      {74'250'000, 8'910'000'000, 3, 2, 36, 116, 16384, 126, 15839, 2, 4},   {148'500'000, 8'910'000'000, 3, 1, 36, 116, 16384, 126, 15839, 2, 4},
      {297'000'000, 8'910'000'000, 3, 0, 36, 116, 16384, 63, 15839, 1, 4},   {594'000'000, 11'880'000'000, 2, 0, 32, 154, 720896, 63, 31679, 1, 5}};
  for (const Expect& e : rows) {
    HdmiQmpPll p{};
    CHECK(hdmi_8998_pll(e.pixel, &p));
    CHECK(p.vco_hz == e.vco && p.vco_ratio == e.ratio && p.tx_band == e.band && p.hsclk_sel == e.hsclk && p.dec_start == e.dec &&
          p.frac_start == e.frac && p.integloop_gain == e.gain && p.pll_cmp == e.cmp && p.svs_mode_clk_sel == e.svs && p.phy_mode == e.mode);
    const bool frac = e.frac != 0;
    CHECK(p.cpctrl == (frac ? 0x08u : 0x30u) && p.rctrl == (frac ? 0x16u : 0x18u) && p.cctrl == (frac ? 0x34u : 0x02u));
  }
  // Clamped to 25 .. 600 MHz.
  HdmiQmpPll low{}, clamped{};
  CHECK(hdmi_8998_pll(10 * kMHz, &low) && hdmi_8998_pll(25 * kMHz, &clamped) && low.vco_hz == clamped.vco_hz && low.bclk_hz == 250 * kMHz);
  CHECK(hdmi_8998_pll(900 * kMHz, &low) && low.bclk_hz == 6000 * kMHz);
  CHECK(!hdmi_8998_pll(0, &low) && !hdmi_8998_pll(25 * kMHz, nullptr));
  // Lane tables per band.
  HdmiQmpPll p{};
  CHECK(hdmi_8998_pll(594 * kMHz, &p) && p.lane[1][1] == 0x02 && p.lane[3][3] == 0 && p.lane[4][3] == 0x03);
  CHECK(hdmi_8998_pll(297 * kMHz, &p) && p.lane[1][1] == 0x03 && p.lane[3][3] == 0x18 && p.lane[4][0] == 0x03 && p.lane[4][3] == 0);
  CHECK(hdmi_8998_pll(148'500'000, &p) && p.lane[0][3] == 0x0f && p.lane[1][0] == 0x05 && p.lane[3][2] == 0x0e && p.lane[4][0] == 0);
  CHECK(hdmi_8998_pll(74'250'000, &p) && p.lane[0][0] == 0x01 && p.lane[0][3] == 0 && p.lane[1][0] == 0 && p.lane[3][3] == 0x18);
}

static void test_8998() {
  RigQmp r({"vddio", "vcca"}, {"iface", "ref", "xo"});
  r.com.define(com98::kCReadyStatus).reset_value(1).read_only();
  r.phy.define(r8998::kStatus).reset_value(0).read_only().script({0, 0, 1});
  Hdmi8998Phy phy(r.blocks, r.time, r.resources, r.device);
  CHECK(phy.power_on(594 * kMHz) == HdmiPhyError::None && phy.powered() && r.resources.enable_count(r.device, "xo") == 1);
  CHECK(r.phy.wrote_exactly({{r8998::kPdCtl, 0}, {r8998::kPdCtl, 1}, {r8998::kCmnCtrl, 0x06}, {r8998::kMode, 5}, {r8998::kCfg, 1}, {r8998::kCfg, 0x59},
                             {r8998::kCfg, 0x58}, {r8998::kCfg, 0x59}}));
  CHECK(r.com.wrote_exactly({{com98::kResetsmCntrl, 0x20}, {com98::kSysclkBufEnable, 0x02}, {com98::kBiasEnClkbuflrEn, 0x0b},
                             {com98::kSysclkEnSel, 0x37}, {com98::kSysClkCtrl, 0x02}, {com98::kClkEnable1, 0x0e}, {com98::kSvsModeClkSel, 1},
                             {com98::kPllIvco, 0x07}, {com98::kVcoTuneCtrl, 0}, {com98::kClkSel, 0x30}, {com98::kHsclkSel, 0x20}, {com98::kLockCmpEn, 0},
                             {com98::kPllCctrlMode0, 0x34}, {com98::kPllRctrlMode0, 0x16}, {com98::kCpCtrlMode0, 0x08}, {com98::kDecStartMode0, 154},
                             {com98::kDivFracStart1Mode0, 0x00}, {com98::kDivFracStart2Mode0, 0x00}, {com98::kDivFracStart3Mode0, 0x0b},
                             {com98::kIntegloopGain0Mode0, 0x3f}, {com98::kIntegloopGain1Mode0, 0}, {com98::kLockCmp1Mode0, 31679 & 0xff},
                             {com98::kLockCmp2Mode0, 31679 >> 8}, {com98::kLockCmp3Mode0, 0}, {com98::kVcoTuneMap, 0}, {com98::kCoreClkEn, 0x2c},
                             {com98::kCoreclkDivMode0, 5}}));
  const uint8_t emp[4] = {0x03, 0x02, 0x03, 0x00}, pre2[4] = {0x1c, 0x1c, 0x1c, 0x00}, res[4] = {0x03, 0x00, 0x00, 0x03};
  for (uint32_t lane = 0; lane < 4; ++lane) {
    CHECK(r.tx[lane].wrote_exactly({{tx98::kInterfaceSelectTxBand, 0}, {tx98::kClkbufTermEnable, 1}, {tx98::kLaneMode, 0x20}, {tx98::kDrvLvl, 0x0f},
                                    {tx98::kEmpPost1Lvl, emp[lane]}, {tx98::kPreDriver1, 0}, {tx98::kPreDriver2, pre2[lane]},
                                    {tx98::kDrvLvlResCodeOffset, res[lane]}, {tx98::kLaneConfig, 0x10}, {tx98::kLaneConfig, 0x1f}}));
  }
  CHECK(r.phy.read_count(r8998::kStatus) == 3 && r.log.in_order({"delay 500", "phy w 0x0 0x1", "delay 100", "phy w 0x0 0x59", "delay 100", "com r 0x158 0x1",
                                                                  "tx0 w 0x1c 0x1f", "phy r 0xb4 0x0", "delay 150"}));
  r.phy.clear_log();
  phy.power_off();
  CHECK(r.phy.wrote_exactly({{r8998::kPdCtl, 0}}) && r.log.contains("delay 100") && r.resources.all_off());

  // Time-outs.
  RigQmp t({"vddio"}, {"iface"});
  Hdmi8998Phy slow(t.blocks, t.time, t.resources, t.device);
  CHECK(slow.power_on(148'500'000) == HdmiPhyError::Timeout && t.com.read_count(com98::kCReadyStatus) == 100 && t.resources.all_off() && !slow.powered());
  RigQmp u({"vddio"}, {"iface"});
  u.com.define(com98::kCReadyStatus).reset_value(1).read_only();
  Hdmi8998Phy stuck(u.blocks, u.time, u.resources, u.device);
  CHECK(stuck.power_on(148'500'000) == HdmiPhyError::Timeout && u.phy.read_count(r8998::kStatus) == 100 && last(u.phy, r8998::kPdCtl) == 0);
  RigQmp v({"vddio"}, {"iface"});
  Hdmi8998Phy idle(v.blocks, v.time, v.resources, v.device);
  CHECK(idle.prepare() == HdmiPhyError::NotReady && idle.power_on(0) == HdmiPhyError::BadArgument && v.phy.write_count() == 0);
  v.resources.fail("supply_enable", "vddio", Status::Failed);
  CHECK(idle.power_on(148'500'000) == HdmiPhyError::Resource && v.phy.write_count() == 0 && v.resources.all_off());
}

int main() {
  test_tables();
  test_8x60();
  test_8960_rates();
  test_8960();
  test_hpm_math();
  test_8x74_fixed();
  test_8x74_calculator();
  test_8x74_failures();
  test_8996_math();
  test_8996();
  test_8998_math();
  test_8998();
  if (g_failed) {
    printf("QcomDisplayHdmiPhyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayHdmiPhyTest: all passed\n");
  return 0;
}
