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

// The DSI 28 nm-8960 PHY and PLL (DisplayMdpDpu.md 15.6; DisplayMdpDpu.Algorithms.md 2.4.1) against register models: the byte
// factor and pixel divider choice, the feedback value and its read-back, the set-rate writes (fields replaced, others kept), the
// lock with its 1000 polls, the PHY enable write order with the calibration and its time-out, save/restore and the failures.
#include <stdio.h>
#include <initializer_list>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhy28nm8960.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace phyr = dsi_reg::dsi_28nm_8960_phy;
namespace misc = dsi_reg::dsi_28nm_8960_phy_misc;
namespace pll = dsi_reg::dsi_28nm_8960_phy_pll;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr uint64_t kMHz = 1'000'000;

struct Phy {
  drivertest::EventLog log;
  RegisterModel phy_regs{"phy", 0x200, &log};
  RegisterModel misc_regs{"misc", 0x60, &log};
  RegisterModel pll_regs{"pll", 0x100, &log};
  FakeDriverTime time{&log};
  Dsi8960Phy phy{phy_regs, misc_regs, pll_regs, time};

  Phy() {
    pll_regs.define(pll::kRdy).reset_value(1).read_only();
    misc_regs.define(misc::kCalStatus).reset_value(0).read_only();
  }
};

static Dsi8960PhyRequest request_800() {
  Dsi8960PhyRequest r{};
  r.bit_hz = 800 * kMHz;
  CHECK(choose_dsi_8960_dividers(100 * kMHz, 100 * kMHz, &r.dividers) == DsiPhyError::None);
  return r;
}

static void test_dividers() {
  Dsi8960Dividers d{};
  CHECK(choose_dsi_8960_dividers(100 * kMHz, 100 * kMHz, &d) == DsiPhyError::None);
  CHECK(d.vco_hz == 800 * kMHz && d.byte_factor == 8 && d.pixel_div == 8 && d.pixel_hz == 100 * kMHz);
  CHECK(choose_dsi_8960_dividers(74 * kMHz, 50 * kMHz, &d) == DsiPhyError::None);   // 592 Mb/s: factor 16
  CHECK(d.vco_hz == 1184 * kMHz && d.byte_factor == 16 && d.pixel_div == 24 && d.pixel_hz == 49'333'334);
  CHECK(choose_dsi_8960_dividers(75 * kMHz, 75 * kMHz, &d) == DsiPhyError::None && d.byte_factor == 8 && d.vco_hz == 600 * kMHz);
  CHECK(choose_dsi_8960_dividers(30 * kMHz, 30 * kMHz, &d) == DsiPhyError::None && d.byte_factor == 32 && d.vco_hz == 960 * kMHz);
  CHECK(choose_dsi_8960_dividers(10 * kMHz, 10 * kMHz, &d) == DsiPhyError::None && d.byte_factor == 64 && d.vco_hz == 640 * kMHz);
  CHECK(choose_dsi_8960_dividers(155 * kMHz, 100 * kMHz, &d) == DsiPhyError::BadArgument);   // 1240 MHz
  CHECK(choose_dsi_8960_dividers(9 * kMHz, 9 * kMHz, &d) == DsiPhyError::BadArgument);       // 576 MHz
  CHECK(choose_dsi_8960_dividers(100 * kMHz, 3 * kMHz, &d) == DsiPhyError::BadArgument);     // 267 dividers
  CHECK(choose_dsi_8960_dividers(100 * kMHz, 900 * kMHz, &d) == DsiPhyError::BadArgument);
  CHECK(choose_dsi_8960_dividers(0, 1, &d) == DsiPhyError::BadArgument && choose_dsi_8960_dividers(1, 1, nullptr) == DsiPhyError::BadArgument);
  // The feedback value and its read-back.
  CHECK(dsi_8960_feedback(800 * kMHz) == 399 && dsi_8960_feedback(600 * kMHz) == 299 && dsi_8960_feedback(1200 * kMHz) == 599);
  CHECK(dsi_8960_vco_from_registers(399 & 0xff, 399 >> 8, 26) == 800 * kMHz);
  CHECK(dsi_8960_vco_from_registers(599 & 0xff, 599 >> 8, 26) == 1200 * kMHz);
}

static void test_enable() {
  Phy p;
  p.pll_regs.poke(pll::kCtrl2, 0xf8);   // other bits of the replaced fields stay
  p.pll_regs.poke(pll::kCtrl8, 0x8f);
  DsiPhyTiming t{};
  CHECK(p.phy.enable(request_800(), &t) == DsiPhyError::None && p.phy.enabled());
  CHECK(p.misc_regs.wrote_exactly({{misc::kRegulatorCtrl0, 3}, {misc::kRegulatorCtrl1, 1}, {misc::kRegulatorCtrl2, 1}, {misc::kRegulatorCtrl3, 0},
                                   {misc::kRegulatorCtrl4, 0x100}, {misc::kRegulatorCtrl0, 3}, {misc::kRegulatorCtrl1, 0xa},
                                   {misc::kRegulatorCtrl2, 4}, {misc::kRegulatorCtrl3, 0}, {misc::kRegulatorCtrl4, 0x20},
                                   {misc::kRegulatorCalPwrCfg, 3}, {misc::kCalSwCfg2, 0}, {misc::kCalHwCfg1, 0x5a}, {misc::kCalHwCfg3, 0x10},
                                   {misc::kCalHwCfg4, 1}, {misc::kCalHwCfg0, 1}, {misc::kCalHwTrigger, 1}, {misc::kCalHwTrigger, 0}}));
  CHECK(p.log.in_order({"misc w 0x10 0x100", "phy w 0x1b0 0x4", "phy w 0x180 0xff"}));
  CHECK(p.log.in_order({"misc w 0x28 0x1", "delay 5000", "misc w 0x28 0x0", "misc r 0x50 0x0", "phy w 0x0 0x80"}));
  DsiPhyTiming ref{};
  CHECK(compute_dsi_phy_timing(DsiPhyTimingVersion::V1, 800 * kMHz, 19'200'000, &ref) == DsiPhyTimingError::None);
  const auto u = [](int32_t v) { return static_cast<uint64_t>(v) & 0xff; };
  std::vector<RegisterModel::Write> phy = {{phyr::kLdoCtrl, 4}, {phyr::kStrength0, 0xff}, {phyr::kStrength1, 0}, {phyr::kStrength2, 6},
                                           {phyr::kCtrl0, 0x5f}, {phyr::kCtrl1, 0}, {phyr::kCtrl2, 0}, {phyr::kCtrl3, 0x10}};
  for (uint32_t i = 0; i < 4; ++i) {
    for (const RegisterModel::Write& w : std::vector<RegisterModel::Write>{{phyr::kLnCfg0, 0x80}, {phyr::kLnCfg1, 0x45}, {phyr::kLnCfg2, 0},
                                                                          {phyr::kLnTestDatapath, 0}, {phyr::kLnTestStr0, 1}, {phyr::kLnTestStr1, 0x66}})
      phy.push_back({i * 0x40 + w.offset, w.value});
  }
  for (const RegisterModel::Write& w : std::vector<RegisterModel::Write>{
           {phyr::kLnckCfg0, 0x40}, {phyr::kLnckCfg1, 0x67}, {phyr::kLnckCfg2, 0}, {phyr::kLnckTestDatapath, 0}, {phyr::kLnckTestStr0, 1},
           {phyr::kLnckTestStr1, 0x88}, {phyr::kBistCtrl4, 0x0f}, {phyr::kBistCtrl1, 3}, {phyr::kBistCtrl0, 3}, {phyr::kBistCtrl4, 0},
           {phyr::kTimingCtrl0, u(ref.clk_zero)}, {phyr::kTimingCtrl1, u(ref.clk_trail)}, {phyr::kTimingCtrl2, u(ref.clk_prepare)},
           {phyr::kTimingCtrl3, 0}, {phyr::kTimingCtrl4, u(ref.hs_exit)}, {phyr::kTimingCtrl5, u(ref.hs_zero)},
           {phyr::kTimingCtrl6, u(ref.hs_prepare)}, {phyr::kTimingCtrl7, u(ref.hs_trail)}, {phyr::kTimingCtrl8, u(ref.hs_rqst)},
           {phyr::kTimingCtrl9, 3}, {phyr::kTimingCtrl10, 4}, {phyr::kTimingCtrl11, 0}})
    phy.push_back(w);
  CHECK(p.phy_regs.wrote_exactly(phy));
  CHECK(t.clk_zero == ref.clk_zero && t.hs_rqst == ref.hs_rqst);
  // The rate: fb 399 = 0x18f, reference divider 26, CTRL_8 [6:4] = 7 (bit 7 and [3:0] kept), byte factor 8, pixel divider 8.
  CHECK(p.pll_regs.wrote_exactly({{pll::kCtrl1, 0x8f}, {pll::kCtrl2, 0xf9}, {pll::kCtrl3, 26}, {pll::kCtrl6, 0x0f}, {pll::kCtrl8, 0xff},
                                  {pll::kCtrl9, 7}, {pll::kCtrl10, 7}}));
  CHECK(dsi_8960_vco_from_registers(p.pll_regs.peek(pll::kCtrl1), p.pll_regs.peek(pll::kCtrl2), p.pll_regs.peek(pll::kCtrl3)) == 800 * kMHz);

  // Lock: bit divider 1 in CTRL_8 [3:0], ENABLE, PLL_RDY.
  p.pll_regs.clear_log();
  CHECK(p.phy.prepare() == DsiPhyError::None && p.phy.prepared());
  CHECK(p.pll_regs.wrote_exactly({{pll::kCtrl8, 0xf0}, {pll::kCtrl0, 1}}));
  CHECK(p.phy.prepare() == DsiPhyError::None && p.pll_regs.write_count() == 2);
  p.pll_regs.clear_log();
  p.phy.unprepare();
  CHECK(p.pll_regs.wrote_exactly({{pll::kCtrl0, 0}}) && !p.phy.prepared());

  p.phy_regs.clear_log();
  p.phy.disable();
  CHECK(p.phy_regs.wrote_exactly({{phyr::kCtrl0, 0}}) && !p.phy.enabled());
  CHECK(p.phy.prepare() == DsiPhyError::NotReady);
}

static void test_lock_timeout_and_bit_divider() {
  Phy p;
  Dsi8960PhyRequest r{};
  r.bit_hz = 200 * kMHz;
  CHECK(choose_dsi_8960_dividers(25 * kMHz, 25 * kMHz, &r.dividers) == DsiPhyError::None && r.dividers.byte_factor == 32);
  CHECK(p.phy.enable(r, nullptr) == DsiPhyError::None);
  CHECK(p.pll_regs.peek(pll::kCtrl9) == 31 && p.pll_regs.peek(pll::kCtrl10) == 31);
  p.pll_regs.poke(pll::kRdy, 0);
  p.pll_regs.clear_log();
  const uint64_t before = p.time.total_delay_us();
  CHECK(p.phy.prepare() == DsiPhyError::Timeout && !p.phy.prepared());
  CHECK(p.pll_regs.read_count(pll::kRdy) == 1000 && p.time.total_delay_us() - before == 1000 * 100);
  CHECK(p.pll_regs.wrote_exactly({{pll::kCtrl8, 0x73}, {pll::kCtrl0, 1}, {pll::kCtrl0, 0}}));   // bit divider 4
  // Locks on the 10th read.
  int reads = 0;
  p.pll_regs.define(pll::kRdy).on_read([&](uint64_t) -> uint64_t { return ++reads >= 10 ? 1 : 0; });
  CHECK(p.phy.prepare() == DsiPhyError::None && reads == 10);
}

static void test_calibration_timeout() {
  Phy p;
  p.misc_regs.poke(misc::kCalStatus, misc::kCalStatusCalBusy);
  CHECK(p.phy.enable(request_800(), nullptr) == DsiPhyError::Timeout && !p.phy.enabled());
  CHECK(p.misc_regs.read_count(misc::kCalStatus) == 5000);
  CHECK(p.phy_regs.writes_to(phyr::kCtrl0) == std::vector<uint64_t>{0x5f, 0});   // switched off again
  CHECK(p.phy_regs.writes_to(phyr::kLnCfg0).empty() && p.pll_regs.write_count() == 0);
}

static void test_failures_and_slave() {
  Phy p;
  Dsi8960PhyRequest r = request_800();
  r.dividers.byte_factor = 12;
  CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
  r = request_800();
  r.dividers.vco_hz = 1300 * kMHz;
  CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
  r = request_800();
  r.dividers.pixel_div = 0;
  CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
  r = request_800();
  r.bit_hz = 1500 * kMHz;   // clk_zero above 8 bits
  CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
  r.bit_hz = 0;
  CHECK(p.phy.enable(r, nullptr) == DsiPhyError::BadArgument);
  CHECK(p.phy_regs.write_count() == 0 && p.misc_regs.write_count() == 0 && p.pll_regs.write_count() == 0);
  CHECK(p.phy.restore_state() == DsiPhyError::NotReady);

  Dsi8960PhyRequest s{};
  s.bit_hz = 800 * kMHz;
  s.usecase = DsiPhyUsecase::BondedSlave;
  CHECK(p.phy.enable(s, nullptr) == DsiPhyError::None && p.pll_regs.write_count() == 0);
  CHECK(p.phy.prepare() == DsiPhyError::NotReady);
  Dsi8960Dividers bad = request_800().dividers;
  bad.pixel_div = 257;
  CHECK(p.phy.set_rate(bad) == DsiPhyError::BadArgument && p.pll_regs.write_count() == 0);
}

static void test_save_restore() {
  Phy p;
  CHECK(p.phy.enable(request_800(), nullptr) == DsiPhyError::None && p.phy.prepare() == DsiPhyError::None);
  p.phy.save_state();
  for (uint32_t o = 0; o < 0x80; o += 4) p.pll_regs.poke(o, 0);
  p.pll_regs.clear_log();
  CHECK(p.phy.restore_state() == DsiPhyError::None);
  CHECK(p.pll_regs.wrote_exactly({{pll::kCtrl1, 0x8f}, {pll::kCtrl2, 1}, {pll::kCtrl3, 26}, {pll::kCtrl6, 0x0f}, {pll::kCtrl8, 0x70},
                                  {pll::kCtrl8, 0x70}, {pll::kCtrl9, 7}, {pll::kCtrl10, 7}}));
}

int main() {
  test_dividers();
  test_enable();
  test_lock_timeout_and_bit_divider();
  test_calibration_timeout();
  test_failures_and_slave();
  test_save_restore();
  if (g_failed) {
    printf("QcomDisplayDsiPhy28nm8960Test: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayDsiPhy28nm8960Test: all passed\n");
  return 0;
}
