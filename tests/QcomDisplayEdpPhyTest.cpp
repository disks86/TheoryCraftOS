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

// The eDP/DP PHY (DisplayMdpDpu.md 15.8 "eDP/DP PHY", DisplayMdpDpu.DpPhy.md section 5 and 6.4) against register models of its four
// regions: the configurations and COM register sets, init in eDP and DP mode (AUX_CFG8), the V8 clock forwarding, power on with
// the LDOs, spread spectrum and the PLL of the V3/V4, V6 and V8 register sets at each rate, the TX and lane-count setup, the VCO
// divider, voltage levels from the eDP and DP tables and their refusals, the poll time-outs, resources and power off.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpPhyData.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayEdpPhy.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::EventLog;
using drivertest::FakeDriverTime;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;
using hardware::driver::PlatformDevice;
using hardware::driver::PlatformReferenceKind;
using W = RegisterModel::Write;
namespace data = dp_phy_data;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static PlatformDevice make_phy(const char* compatible) {
  PlatformDevice d = FakePlatformBus::make("phy@aec2a00", compatible);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Supply, "vdda-phy", 3);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Supply, "vdda-pll", 4);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "aux", 2);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "cfg_ahb", 2);
  return d;
}

struct Rig {
  EventLog log;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  const EdpPhyConfig& config;
  const EdpComRegs& com;
  PlatformDevice device;
  RegisterModel dp_phy{"dp_phy", 0x200, &log}, tx0{"tx0", 0x100, &log}, tx1{"tx1", 0x100, &log}, pll{"pll", 0x400, &log};
  EdpPhy phy;

  explicit Rig(const char* compatible)
      : config(*find_edp_phy_config(compatible)), com(edp_com_regs(config.version)), device(make_phy(compatible)),
        phy(EdpPhyBlocks{dp_phy, tx0, tx1, pll}, time, resources, device, config) {
    pll.define(com.cmn_status).reset_value(0x80).read_only();
    pll.define(com.c_ready_status).reset_value(1).read_only();
    dp_phy.define(0x0e0).reset_value(2).read_only();
  }
  static uint64_t last(const RegisterModel& m, uint64_t offset) {
    const std::vector<uint64_t> w = m.writes_to(offset);
    return w.empty() ? ~uint64_t{0} : w.back();
  }
  bool clean() const { return dp_phy.violations().empty() && tx0.violations().empty() && tx1.violations().empty() && pll.violations().empty(); }
};

static void test_configs() {
  const struct { const char* compatible; EdpPhyVersion version; bool edp; } rows[] = {
      {"qcom,glymur-dp-phy", EdpPhyVersion::V8, false},  {"qcom,sa8775p-edp-phy", EdpPhyVersion::V4, false},
      {"qcom,sc7280-edp-phy", EdpPhyVersion::V3, false}, {"qcom,sc8180x-edp-phy", EdpPhyVersion::V3, false},
      {"qcom,sc8280xp-dp-phy", EdpPhyVersion::V4, false}, {"qcom,sc8280xp-edp-phy", EdpPhyVersion::V4, true},
      {"qcom,x1e80100-dp-phy", EdpPhyVersion::V6, false}};
  for (const auto& row : rows) {
    const EdpPhyConfig* c = find_edp_phy_config(row.compatible);
    CHECK(c != nullptr && c->version == row.version && c->edp == row.edp && c->aux_cfg.size() == 13 && c->vco_div.size() == 4);
  }
  CHECK(find_edp_phy_config("qcom,sm8550-edp-phy") == nullptr && find_edp_phy_config("") == nullptr);
  CHECK(find_edp_phy_config("qcom,sa8775p-edp-phy")->aux_cfg[2] == 0xa4 && find_edp_phy_config("qcom,glymur-dp-phy")->aux_cfg[12] == 0x04);
  CHECK(find_edp_phy_config("qcom,glymur-dp-phy")->vco_div[3] == 0x01);
  CHECK(find_edp_phy_config("qcom,sc8180x-edp-phy")->dp_swing == &data::kDpPhySwingPreEmphCfgV2);
  const EdpComRegs& v4 = edp_com_regs(EdpPhyVersion::V3);
  CHECK(&v4 == &edp_com_regs(EdpPhyVersion::V4) && v4.cmn_status == 0x140 && v4.hsclk_sel == 0x158 && v4.cmn_config == 0x17c &&
        v4.clk_fwd_config_1 == kDpPhyNoRegister && v4.bin_vcocal_cmp_code1_mode0 == kDpPhyNoRegister);
  const EdpComRegs& v6 = edp_com_regs(EdpPhyVersion::V6);
  CHECK(v6.hsclk_sel == 0x03c && v6.cmn_config == 0x174 && v6.coreclk_div_mode0 == 0x07c && v6.bias_en_clkbuflr_en == 0x0dc && v6.svs_mode_clk_sel == 0x17c);
  const EdpComRegs& v8 = edp_com_regs(EdpPhyVersion::V8);
  CHECK(v8.cmn_status == 0x314 && v8.c_ready_status == 0x33c && v8.clk_fwd_config_1 == 0x2f4 && v8.svs_mode_clk_sel == 0x180);
  CHECK(data::edp_dp_phy::kPdCtl == 0x01c && data::edp_dp_phy::kAuxCfgBase == 0x024 && data::edp_tx::kLdoConfig == 0x084);
  CHECK(data::kEdpSwingHbr2Hbr3V3.level[2][0] == 0x18 && data::kDpPreEmpHbrRbrV8.level[3][0] == 0x00);
}

static void test_init() {
  Rig r("qcom,sc8280xp-edp-phy");
  CHECK(r.phy.edp_mode());
  CHECK(r.phy.init() == DpPhyError::None && r.phy.initialized());
  CHECK(r.resources.supply_count(r.device, "vdda-pll") == 1 && r.resources.enable_count(r.device, "cfg_ahb") == 1);
  CHECK(!r.log.contains("reset_assert"));
  CHECK(r.dp_phy.writes_to(0x01c) == std::vector<uint64_t>({0x65, 0x02, 0x7d}));
  CHECK(r.pll.wrote_exactly({{0x044, 0x17}}));
  CHECK(r.last(r.dp_phy, 0x020) == 0xfc);
  const uint8_t* cfg = data::kEdpPhyAuxCfgV4;
  for (uint32_t i = 0; i < 13; ++i) CHECK(r.last(r.dp_phy, 0x024 + 4 * i) == cfg[i]);
  CHECK(r.last(r.dp_phy, 0x044) == 0x37);   // AUX_CFG8 in eDP mode
  CHECK(r.last(r.dp_phy, 0x058) == 0x1f);
  CHECK(r.log.in_order({"dp_phy w 0x1c 0x2", "delay 20000", "dp_phy w 0x1c 0x7d", "dp_phy w 0x58 0x1f", "delay 20000"}));
  // DP mode: AUX_CFG8 0xb7.
  r.phy.set_edp_mode(false);
  CHECK(r.phy.init() == DpPhyError::None && r.last(r.dp_phy, 0x044) == 0xb7);
  r.phy.exit();
  CHECK(!r.phy.initialized() && r.resources.all_off() && r.resources.unbalanced == 0);

  // V8: clock forwarding first, bias 0x1f; V6: bias 0x1f, no clock forwarding.
  Rig g("qcom,glymur-dp-phy");
  CHECK(g.phy.init() == DpPhyError::None && g.pll.wrote_exactly({{0x2f4, 0x3f}, {0x0dc, 0x1f}}));
  Rig x("qcom,x1e80100-dp-phy");
  CHECK(x.phy.init() == DpPhyError::None && x.pll.wrote_exactly({{0x0dc, 0x1f}}));
  CHECK(r.clean() && g.clean() && x.clean());
}

static void test_power_on_v4_edp() {
  Rig r("qcom,sc8280xp-edp-phy");
  CHECK(!r.phy.power_on() && r.phy.last_error() == DpPhyError::NotInitialized);
  CHECK(r.phy.init() == DpPhyError::None);
  CHECK(!r.phy.configure(DpPhyLink{3, 540'000, false}) && !r.phy.configure(DpPhyLink{4, 432'000, false}));
  CHECK(r.phy.configure(DpPhyLink{4, 540'000, true}));
  r.dp_phy.clear_log();
  r.tx0.clear_log();
  r.tx1.clear_log();
  r.pll.clear_log();
  CHECK(r.phy.power_on() && r.phy.powered());
  // PLL block: SSC (HBR2 step sizes of V4), the PLL in order, RESETSM_CNTRL.
  CHECK(r.pll.wrote_exactly({{0x010, 0x01}, {0x014, 0x00}, {0x01c, 0x36}, {0x020, 0x01}, {0x024, 0x5c}, {0x028, 0x08},
                             {0x184, 0x01}, {0x094, 0x0b}, {0x04c, 0x02}, {0x048, 0x0c}, {0x050, 0x06}, {0x154, 0x30}, {0x158, 0x01},
                             {0x058, 0x0f}, {0x0a4, 0x08}, {0x084, 0x36}, {0x07c, 0x16}, {0x074, 0x06}, {0x0bc, 0x8c}, {0x0cc, 0x00},
                             {0x0d0, 0x00}, {0x0d4, 0x0a}, {0x17c, 0x02}, {0x0ec, 0x3f}, {0x0f0, 0x00}, {0x10c, 0x00}, {0x0ac, 0x1f},
                             {0x0b0, 0x1c}, {0x00c, 0x0a}, {0x168, 0x14}, {0x108, 0x00}, {0x044, 0x17}, {0x174, 0x0f}, {0x110, 0xa0},
                             {0x114, 0x03}, {0x09c, 0x20}}));
  // TX0: LDO (eDP V4 above HBR), LANE_MODE_1, step 5, step 8, step 9 (4 lanes).
  CHECK(r.tx0.wrote_exactly({{0x084, 0x81}, {0x064, 0x00}, {0x054, 0x03}, {0x000, 0x0f}, {0x01c, 0x03}, {0x078, 0x01}, {0x028, 0x04},
                             {0x058, 0x1f}, {0x058, 0x04}, {0x05c, 0x00}, {0x018, 0x10}, {0x044, 0x11}, {0x048, 0x11}, {0x004, 0x10},
                             {0x014, 0x1f}, {0x058, 0x04}, {0x054, 0x03}}));
  CHECK(r.last(r.tx1, 0x084) == 0x81 && r.last(r.tx1, 0x058) == 0x04 && r.last(r.tx1, 0x054) == 0x03);
  CHECK(r.dp_phy.wrote_exactly({{0x01c, 0x7d}, {0x020, 0xfc}, {0x07c, 0x05}, {0x0a0, 0x05}, {0x074, 0x02}, {0x010, 0x01}, {0x010, 0x05},
                                {0x010, 0x01}, {0x010, 0x09}, {0x010, 0x19}, {0x014, 0x0f}, {0x010, 0x18}, {0x010, 0x19}}));
  CHECK(r.log.in_order({"dp_phy w 0x10 0x18", "delay 100", "dp_phy w 0x10 0x19"}));
  CHECK(r.phy.link_clock_hz() == 540'000'000 && r.phy.pixel_source_hz() == 1'350'000'000);
  r.phy.power_off();
  CHECK(!r.phy.powered() && r.last(r.dp_phy, 0x01c) == 0x02);
  CHECK(r.clean());
}

static void test_power_on_versions() {
  // V6 (X1E80100) DP mode, 2 lanes RBR, no spread spectrum.
  {
    Rig r("qcom,x1e80100-dp-phy");
    CHECK(r.phy.init() == DpPhyError::None && r.phy.configure(DpPhyLink{2, 162'000, false}));
    r.pll.clear_log();
    CHECK(r.phy.power_on());
    CHECK(r.last(r.tx0, 0x084) == 0 && r.last(r.tx1, 0x084) == 0);   // DP mode: no LDO
    CHECK(r.pll.writes_to(0x0c0).empty());                           // no SSC
    CHECK(r.last(r.pll, 0x03c) == 5 && r.last(r.pll, 0x088) == 0x34 && r.last(r.pll, 0x094) == 0xc0 && r.last(r.pll, 0x098) == 0x0b &&
          r.last(r.pll, 0x080) == 0x37 && r.last(r.pll, 0x084) == 0x04 && r.last(r.pll, 0x0f4) == 0x07 && r.last(r.pll, 0x174) == 0x12 &&
          r.last(r.pll, 0x07c) == 0x14 && r.last(r.pll, 0x0dc) == 0x1f && r.last(r.pll, 0x170) == 0x0f && r.last(r.pll, 0x110) == 0x0b &&
          r.last(r.pll, 0x120) == 0x08 && r.last(r.pll, 0x0ac) == 0x03);
    const std::vector<W> tail = {{0x0a8, 0xa0}, {0x0ac, 0x03}, {0x058, 0x71}, {0x05c, 0x0c}, {0x118, 0x20}};
    CHECK(r.pll.wrote_in_order(tail));
    CHECK(r.last(r.dp_phy, 0x074) == 1 && r.last(r.dp_phy, 0x014) == 0x3);
    CHECK(r.last(r.tx0, 0x058) == 0x04 && r.last(r.tx0, 0x054) == 0x03 && r.last(r.tx1, 0x058) == 0x07 && r.last(r.tx1, 0x054) == 0x00);
    // V6 spread spectrum: 0x92/0x01 outside HBR2, 0x18/0x02 at HBR2; HBR2 PLL values.
    CHECK(r.phy.configure(DpPhyLink{1, 270'000, true}) && r.phy.power_on());
    CHECK(r.last(r.pll, 0x060) == 0x92 && r.last(r.pll, 0x064) == 0x01 && r.last(r.pll, 0x0cc) == 0x36);
    CHECK(r.last(r.dp_phy, 0x014) == 0x1 && r.last(r.tx0, 0x058) == 0x06 && r.last(r.tx1, 0x058) == 0x07 && r.last(r.tx0, 0x054) == 0x01);
    CHECK(r.phy.configure(DpPhyLink{4, 540'000, true}) && r.phy.power_on());
    CHECK(r.last(r.pll, 0x060) == 0x18 && r.last(r.pll, 0x064) == 0x02 && r.last(r.pll, 0x088) == 0x46 && r.last(r.pll, 0x058) == 0x97 &&
          r.last(r.pll, 0x05c) == 0x10 && r.last(r.pll, 0x03c) == 1);
    CHECK(r.clean());
  }
  // V8 (Glymur) HBR3 with SSC: the HBR2 values, the V8 fixed values and VCO divider 1.
  {
    Rig r("qcom,glymur-dp-phy");
    CHECK(r.phy.init() == DpPhyError::None && r.phy.configure(DpPhyLink{4, 810'000, true}) && r.phy.power_on());
    CHECK(r.last(r.pll, 0x0cc) == 0x6b && r.last(r.pll, 0x0d0) == 0x02 && r.last(r.pll, 0x060) == 0x5b && r.last(r.pll, 0x064) == 0x02);
    CHECK(r.last(r.pll, 0x088) == 0x4f && r.last(r.pll, 0x094) == 0xa0 && r.last(r.pll, 0x098) == 0x01 && r.last(r.pll, 0x03c) == 2 &&
          r.last(r.pll, 0x110) == 0x3b && r.last(r.pll, 0x120) == 0x00 && r.last(r.pll, 0x174) == 0x96 && r.last(r.pll, 0x07c) == 0x0a &&
          r.last(r.pll, 0x170) == 0x00 && r.last(r.pll, 0x0ac) == 0x01 && r.last(r.pll, 0x058) == 0x14 && r.last(r.pll, 0x05c) == 0x25 &&
          r.last(r.pll, 0x180) == 0x01);
    CHECK(r.last(r.dp_phy, 0x074) == 1 && r.phy.pixel_source_hz() == 1'350'000'000);
    CHECK(r.clean());
  }
  // V3 (SC7280) in eDP mode: LDO 0x81 up to HBR, 0x41 above; V4 SSC values; 2 lanes leave TX1's LDO at 0.
  {
    Rig r("qcom,sc7280-edp-phy");
    r.phy.set_edp_mode(true);
    CHECK(r.phy.init() == DpPhyError::None && r.phy.configure(DpPhyLink{2, 270'000, true}) && r.phy.power_on());
    CHECK(r.last(r.tx0, 0x084) == 0x81 && r.last(r.tx1, 0x084) == 0 && r.last(r.pll, 0x024) == 0x45 && r.last(r.pll, 0x028) == 0x06);
    CHECK(r.last(r.pll, 0x158) == 3 && r.last(r.pll, 0x0ac) == 0x0f && r.last(r.pll, 0x0b0) == 0x0e);
    CHECK(r.phy.configure(DpPhyLink{4, 810'000, true}) && r.phy.power_on());
    CHECK(r.last(r.tx0, 0x084) == 0x41 && r.last(r.tx1, 0x084) == 0x41 && r.last(r.pll, 0x024) == 0x45 && r.last(r.pll, 0x158) == 0 &&
          r.last(r.dp_phy, 0x074) == 0);
    CHECK(r.clean());
  }
  // V6 / V8 eDP LDO values.
  {
    Rig r("qcom,x1e80100-dp-phy");
    r.phy.set_edp_mode(true);
    CHECK(r.phy.configure(DpPhyLink{4, 162'000, false}) && r.phy.ldo_value() == 0x51);
    CHECK(r.phy.configure(DpPhyLink{4, 540'000, false}) && r.phy.ldo_value() == 0x91);
  }
}

static void test_levels() {
  Rig r("qcom,sc8280xp-edp-phy");
  CHECK(!r.phy.set_levels(0, 0) && r.phy.last_error() == DpPhyError::NotInitialized);
  CHECK(r.phy.init() == DpPhyError::None && r.phy.configure(DpPhyLink{4, 270'000, false}) && r.phy.power_on());
  r.tx0.clear_log();
  CHECK(r.phy.set_levels(1, 1));
  CHECK(r.tx0.wrote_exactly({{0x084, 0xc1}, {0x014, 0x16}, {0x004, 0x11}}));   // eDP tables, no MUX_EN; the LDO first
  CHECK(r.last(r.tx1, 0x014) == 0x16 && r.last(r.tx1, 0x004) == 0x11);
  const uint64_t writes = r.tx0.write_count();
  CHECK(!r.phy.set_levels(3, 1) && r.phy.last_error() == DpPhyError::Unsupported && r.tx0.write_count() == writes);
  CHECK(!r.phy.set_levels(0, 4) && r.phy.last_error() == DpPhyError::BadArgument);
  // HBR2: the eDP HBR2/HBR3 tables.
  CHECK(r.phy.configure(DpPhyLink{4, 540'000, false}) && r.phy.set_levels(2, 1));
  CHECK(r.last(r.tx0, 0x014) == 0x1f && r.last(r.tx0, 0x004) == 0x14 && r.last(r.tx0, 0x084) == 0x81);
  // DP mode uses the DP tables.
  Rig d("qcom,sc8280xp-dp-phy");
  CHECK(d.phy.init() == DpPhyError::None && d.phy.configure(DpPhyLink{2, 162'000, false}) && d.phy.set_levels(1, 2));
  CHECK(d.last(d.tx0, 0x014) == 0x1f && d.last(d.tx0, 0x004) == 0x15 && d.last(d.tx0, 0x084) == 0);
  // One 0xff entry is enough to refuse (SC8180X DP v2 set: swing 0x36, pre-emphasis 0x35 at 0/2, both 0xff at 0/3).
  Rig s("qcom,sc8180x-edp-phy");
  CHECK(s.phy.init() == DpPhyError::None && s.phy.configure(DpPhyLink{4, 810'000, false}));
  CHECK(s.phy.set_levels(0, 2) && s.last(s.tx0, 0x014) == 0x36 && s.last(s.tx0, 0x004) == 0x35);
  CHECK(!s.phy.set_levels(0, 3) && s.phy.last_error() == DpPhyError::Unsupported);
  CHECK(!s.phy.set_levels(3, 0));
}

static void test_failures() {
  {
    Rig r("qcom,sc8280xp-edp-phy");
    r.pll.define(0x140).reset_value(0).read_only();   // CMN_STATUS bit 7 never set
    CHECK(r.phy.init() == DpPhyError::None && r.phy.configure(DpPhyLink{4, 270'000, false}));
    const uint64_t start = r.time.now_us();
    CHECK(!r.phy.power_on() && r.phy.last_error() == DpPhyError::Timeout && !r.phy.powered());
    CHECK(r.time.now_us() - start >= EdpPhy::kCmnTimeoutUs && r.tx0.writes_to(0x084).empty());
  }
  {
    Rig r("qcom,sc8280xp-edp-phy");
    r.pll.define(0x178).reset_value(0).read_only();   // C_READY_STATUS
    CHECK(r.phy.init() == DpPhyError::None && r.phy.configure(DpPhyLink{4, 270'000, false}));
    CHECK(!r.phy.power_on() && r.phy.last_error() == DpPhyError::Timeout);
    CHECK(r.dp_phy.writes_to(0x010) == std::vector<uint64_t>({0x01, 0x05, 0x01, 0x09}));
  }
  {
    Rig r("qcom,glymur-dp-phy");
    r.dp_phy.define(0x0e0).reset_value(0).read_only();   // DP_PHY STATUS bit 1
    CHECK(r.phy.init() == DpPhyError::None && r.phy.configure(DpPhyLink{4, 270'000, false}));
    const uint64_t start = r.time.now_us();
    CHECK(!r.phy.power_on() && r.phy.last_error() == DpPhyError::Timeout && r.time.now_us() - start >= EdpPhy::kTimeoutUs);
  }
  {
    Rig r("qcom,sc8280xp-edp-phy");
    r.resources.fail("clock_enable", "cfg_ahb", FakeResourceControl::Status::Failed);
    CHECK(r.phy.init() == DpPhyError::Resource && !r.phy.initialized() && r.resources.all_off() && r.dp_phy.write_count() == 0);
  }
  {
    Rig r("qcom,sc8280xp-edp-phy");
    CHECK(r.phy.init() == DpPhyError::None && !r.phy.power_on() && r.phy.last_error() == DpPhyError::BadArgument);   // no configure
  }
}

int main() {
  test_configs();
  test_init();
  test_power_on_v4_edp();
  test_power_on_versions();
  test_levels();
  test_failures();
  if (g_failed) {
    printf("QcomDisplayEdpPhyTest: %d failures\n", g_failed);
    return 1;
  }
  printf("QcomDisplayEdpPhyTest: passed\n");
  return 0;
}
