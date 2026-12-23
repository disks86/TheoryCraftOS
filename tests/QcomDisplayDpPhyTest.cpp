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

// The DP part of the QMP USB/DP combo PHY (DisplayMdpDpu.md 15.8, DisplayMdpDpu.DpPhy.md) against a register model of the PHY's
// one region: the configuration lookup and the generated tables, the common init of DpPhy 6.3 with its resources, the AUX init of
// V3, V4 and V8, power on at each rate with the serdes, TX and DP_PHY writes, the orientation and lane modes, the V5 layout that
// carries DP on the USB TX blocks, the V8 clocks and tail, swing and pre-emphasis and their refusals, the V3 AUX recalibration, the
// status poll time-outs, resource failures and power off.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpPhyData.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::EventLog;
using drivertest::FakeDriverTime;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;
using hardware::driver::PlatformDevice;
using hardware::driver::PlatformReferenceKind;
namespace data = dp_phy_data;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static PlatformDevice make_phy(const char* compatible) {
  PlatformDevice d = FakePlatformBus::make("phy@88e8000", compatible);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Supply, "vdda-phy", 3);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Supply, "vdda-pll", 4);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Reset, "phy", 5);
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Reset, "common", 5);
  for (const char* c : {"aux", "ref", "com_aux", "usb3_pipe"}) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, c, 2);
  return d;
}

// One combo PHY: the register model of its region (C_READY, CMN_STATUS and DP_PHY STATUS report ready unless a test says otherwise),
// the windows of DpPhy 6.1, the resources and the PHY object.
struct Rig {
  EventLog log;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  const QmpComboConfig& config;
  PlatformDevice device;
  RegisterModel region;
  RegisterModel aon{"aon", 0x100, &log};
  QmpDpPhyWindows windows;
  QmpDpPhyBlocks blocks;
  QmpDpPhy phy;

  explicit Rig(const char* compatible, bool with_aon = false)
      : config(*find_qmp_combo_config(compatible)), device(make_phy(compatible)),
        region("phy", QmpDpPhyWindows::region_bytes(*config.offsets), &log), windows(region, *config.offsets), blocks(with_blocks(with_aon)),
        phy(blocks, time, resources, device, config) {
    const QmpDpLayout& l = *config.layout;
    region.define(config.offsets->serdes + l.c_ready_status).reset_value(1).read_only();
    region.define(config.offsets->serdes + l.cmn_status).reset_value(3).read_only();
    region.define(config.offsets->dp_phy + l.dp_phy_status).reset_value(3).read_only();
  }
  QmpDpPhyBlocks with_blocks(bool with_aon) {
    QmpDpPhyBlocks b = windows.blocks();
    if (with_aon) b.pcs_aon = &aon;
    return b;
  }
  uint64_t dp_phy(uint32_t offset) const { return config.offsets->dp_phy + offset; }
  uint64_t serdes(uint32_t offset) const { return config.offsets->serdes + offset; }
  uint64_t tx(int which, uint32_t offset) const { return config.offsets->dp_tx[which] + offset; }
  uint64_t last(uint64_t offset) const {
    const std::vector<uint64_t> w = region.writes_to(offset);
    return w.empty() ? ~uint64_t{0} : w.back();
  }
};

static void test_configs_and_tables() {
  // Every row of DpPhy section 1.
  const char* const compatibles[] = {"qcom,glymur-qmp-usb3-dp-phy", "qcom,nord-qmp-usb3-dp-phy", "qcom,sar2130p-qmp-usb3-dp-phy",
                                     "qcom,sc7180-qmp-usb3-dp-phy", "qcom,sc7280-qmp-usb3-dp-phy", "qcom,sc8180x-qmp-usb3-dp-phy",
                                     "qcom,sc8280xp-qmp-usb43dp-phy", "qcom,sdm845-qmp-usb3-dp-phy", "qcom,sm6350-qmp-usb3-dp-phy",
                                     "qcom,sm8150-qmp-usb3-dp-phy", "qcom,sm8250-qmp-usb3-dp-phy", "qcom,sm8350-qmp-usb3-dp-phy",
                                     "qcom,sm8450-qmp-usb3-dp-phy", "qcom,sm8475-qmp-usb3-dp-phy", "qcom,sm8550-qmp-usb3-dp-phy",
                                     "qcom,sm8650-qmp-usb3-dp-phy", "qcom,sm8750-qmp-usb3-dp-phy", "qcom,x1e80100-qmp-usb3-dp-phy"};
  for (const char* c : compatibles) {
    const QmpComboConfig* config = find_qmp_combo_config(c);
    CHECK(config != nullptr);
    if (!config) continue;
    CHECK(!config->serdes.empty() && !config->tx.empty() && config->layout && config->offsets);
    for (const ArrayView<const DpPhyInitEntry>& t : config->rate_serdes) CHECK(!t.empty());
  }
  CHECK(sizeof(data::kQmpComboConfigs) / sizeof(data::kQmpComboConfigs[0]) == 18);
  CHECK(find_qmp_combo_config("qcom,hawi-qmp-usb3-dp-phy") == nullptr);   // USB tables only
  CHECK(find_qmp_combo_config("") == nullptr && find_qmp_combo_config("qcom,sdm845-qmp-usb3-phy") == nullptr);

  const QmpComboConfig& sdm845 = *find_qmp_combo_config("qcom,sdm845-qmp-usb3-dp-phy");
  CHECK(sdm845.aux_init == QmpAuxInit::V3 && sdm845.configure_tx == QmpConfigureTx::V3 && sdm845.configure_phy == QmpConfigurePhy::V3 &&
        sdm845.calibrate && sdm845.clocks == QmpDpClocks::V3 && sdm845.offsets == &data::kQmpOffsetsV3);
  const QmpComboConfig& sm8150 = *find_qmp_combo_config("qcom,sm8150-qmp-usb3-dp-phy");
  CHECK(StringView(sm8150.name).equals("sc8180x_usb3dpphy_cfg") && !sm8150.calibrate && sm8150.layout == &data::kQmpV45Usb3phyRegsLayout);
  const QmpComboConfig& sc8280xp = *find_qmp_combo_config("qcom,sc8280xp-qmp-usb43dp-phy");
  CHECK(sc8280xp.offsets == &data::kQmpOffsetsV5 && !sc8280xp.offsets->has_dp_tx && sc8280xp.offsets->dp_tx[0] == 0x0400 &&
        sc8280xp.offsets->dp_tx[1] == 0x0a00 && sc8280xp.offsets->dp_phy == 0x2200);
  CHECK(sc8280xp.rate_serdes[0].data() == data::kQmpV4DpSerdesTblRbr);   // the V5 common table with the V4 rate tables
  const QmpComboConfig& glymur = *find_qmp_combo_config("qcom,glymur-qmp-usb3-dp-phy");
  CHECK(glymur.aux_init == QmpAuxInit::V8 && glymur.configure_phy == QmpConfigurePhy::V8 && glymur.clocks == QmpDpClocks::V8 &&
        glymur.layout->has_aon_toggle && !glymur.layout->has_tx_pol_inv && glymur.layout->dp_phy_status == 0x114 &&
        glymur.offsets == &data::kQmpOffsetsUsb43dpV8);
  CHECK(find_qmp_combo_config("qcom,sm8750-qmp-usb3-dp-phy")->offsets == &data::kQmpOffsetsV8);
  CHECK(find_qmp_combo_config("qcom,sc7280-qmp-usb3-dp-phy")->offsets == &data::kQmpOffsetsV3);

  // Spot checks of the generated tables against the companion.
  CHECK(data::kQmpDpV3VoltageSwingHbrRbr.level[1][1] == 0x1e && data::kQmpDpV3VoltageSwingHbrRbr.level[3][1] == 0xff);
  CHECK(data::kQmpDpV5PreEmphasisHbr3Hbr2.level[0][3] == 0x3b && data::kQmpDpV6PreEmphasisHbrRbr.level[3][0] == 0x22);
  const auto& hbr3 = data::kQmpV3DpSerdesTblHbr3;
  CHECK(sizeof(hbr3) / sizeof(hbr3[0]) == 7 && hbr3[0].offset == 0x13c && hbr3[0].value == 0x03 && hbr3[6].offset == 0x090 && hbr3[6].value == 0x08 &&
        hbr3[6].lanes == kDpPhyAllLanes);
  CHECK(data::kQmpV3DpSerdesTbl[0].offset == 0x164 && data::kQmpV3DpSerdesTbl[0].value == 0x01);
  CHECK(data::kQmpV6Usb3phyRegsLayout.bias_en_clkbuflr_en == 0x0dc && data::kQmpV3Usb3phyRegsLayout.c_ready_status == 0x158);
  CHECK(data::qmp_dp_phy_v3::kAuxInterruptMask == 0x048 && data::qmp_dp_phy_v6::kTx2Tx3LaneCtl == 0x09c && data::qmp_dp_phy_v8::kTx2Tx3LaneCtl == 0x0bc);
  CHECK(data::qmp_dp_phy::kPdCtl == 0x018 && data::qmp_dp_phy::kAuxCfgBase == 0x020 && data::qmp_dp_com::kResetOvrdCtrl == 0x1c);

  CHECK(QmpDpPhyWindows::region_bytes(data::kQmpOffsetsV3) == 0x2c00);
  CHECK(QmpDpPhyWindows::region_bytes(data::kQmpOffsetsUsb43dpV8) == 0x5200);
  CHECK(dp_phy_rate_index(162'000) == 0 && dp_phy_rate_index(810'000) == 3 && dp_phy_rate_index(216'000) == -1);
}

static void test_init_v3() {
  Rig r("qcom,sdm845-qmp-usb3-dp-phy");
  r.region.poke(0x0c, 0x03);   // SWI_CTRL [1:0] set by firmware
  r.region.poke(0x04, 0x01);   // SW_RESET
  CHECK(r.phy.init(QmpDpPhyOptions{}) == DpPhyError::None && r.phy.initialized());
  // Resources: supplies, resets asserted then released, clocks.
  CHECK(r.log.in_order({"supply_enable phy@88e8000 vdda-phy", "supply_enable phy@88e8000 vdda-pll", "reset_assert phy@88e8000 phy",
                        "reset_assert phy@88e8000 common", "reset_release phy@88e8000 phy", "reset_release phy@88e8000 common",
                        "clock_enable phy@88e8000 aux", "clock_enable phy@88e8000 usb3_pipe"}));
  CHECK(!r.resources.in_reset(r.device, "phy") && r.resources.enable_count(r.device, "usb3_pipe") == 1 && r.resources.supply_count(r.device, "vdda-pll") == 1);
  // DP_COM (6.3).
  CHECK(r.last(0x08) == 0x01);                      // POWER_DOWN_CTRL SW_PWRDN
  CHECK(r.region.writes_to(0x1c) == std::vector<uint64_t>({0x3f, 0x3c}));   // all overrides, then the DP pair released
  CHECK(r.last(0x10) == 0x02);                      // TYPEC_CTRL: software port select, normal orientation
  CHECK(r.last(0x00) == 0x02);                      // DP only
  CHECK(r.last(0x0c) == 0x00 && r.last(0x04) == 0x00);
  // AUX init (V3).
  CHECK(r.region.writes_to(r.dp_phy(0x018)) == std::vector<uint64_t>({0x65, 0x02, 0x7d}));
  CHECK(r.region.writes_to(r.serdes(0x034)) == std::vector<uint64_t>({0x1b, 0x3f}));
  const uint64_t cfg[10] = {0x00, 0x13, 0x24, 0x00, 0x0a, 0x26, 0x0a, 0x03, 0xbb, 0x03};
  for (uint32_t i = 0; i < 10; ++i) CHECK(r.last(r.dp_phy(0x020 + 4 * i)) == cfg[i]);
  CHECK(r.last(r.dp_phy(0x048)) == 0x1f);
  CHECK(r.region.violations().empty());

  // Reversed orientation, USB sharing the PHY, inverted CC.
  Rig u("qcom,sdm845-qmp-usb3-dp-phy");
  CHECK(u.phy.init(QmpDpPhyOptions{true, true, true}) == DpPhyError::None);
  CHECK(u.last(0x10) == 0x07 && u.last(0x00) == 0x03 && u.region.writes_to(0x1c) == std::vector<uint64_t>({0x3f, 0x30}));

  r.phy.exit();
  CHECK(!r.phy.initialized() && r.resources.all_off() && r.resources.in_reset(r.device, "phy") && r.resources.unbalanced == 0);
}

static void test_power_on_v3() {
  Rig r("qcom,sdm845-qmp-usb3-dp-phy");
  CHECK(r.phy.power_on() == false && r.phy.last_error() == DpPhyError::NotInitialized);
  CHECK(r.phy.init(QmpDpPhyOptions{}) == DpPhyError::None);
  CHECK(!r.phy.power_on() && r.phy.last_error() == DpPhyError::BadArgument);   // no configure() yet
  CHECK(!r.phy.configure(DpPhyLink{3, 270'000, false}) && r.phy.last_error() == DpPhyError::BadArgument);
  CHECK(!r.phy.configure(DpPhyLink{4, 300'000, false}));
  CHECK(r.phy.configure(DpPhyLink{4, 270'000, true}));
  r.region.clear_log();
  CHECK(r.phy.power_on() && r.phy.powered());
  // Serdes: the common table then the HBR table, in order, nothing else but RESETSM_CNTRL.
  std::vector<RegisterModel::Write> serdes;
  for (const DpPhyInitEntry& e : data::kQmpV3DpSerdesTbl) serdes.push_back({r.serdes(e.offset), e.value});
  for (const DpPhyInitEntry& e : data::kQmpV3DpSerdesTblHbr) serdes.push_back({r.serdes(e.offset), e.value});
  CHECK(r.region.wrote_in_order(serdes));
  CHECK(r.last(r.serdes(0x13c)) == 0x04 && r.last(r.serdes(0x098)) == 0x0f);   // HSCLK_SEL and LOCK_CMP1 of HBR
  // TX: the table into both blocks, then swing 0/0 of the RBR/HBR tables with MUX_EN, then bias 0x3f and driver 0x10.
  for (int b = 0; b < 2; ++b) {
    CHECK(r.region.writes_to(r.tx(b, 0x0f0)) == std::vector<uint64_t>({0x40}));   // VMODE_CTRL1
    CHECK(r.last(r.tx(b, 0x01c)) == (0x08 | 0x20) && r.last(r.tx(b, 0x00c)) == (0x00 | 0x20));
    CHECK(r.last(r.tx(b, 0x060)) == 0x10 && r.last(r.tx(b, 0x05c)) == 0x3f);
  }
  // DP_PHY: mode for 4 lanes, normal orientation; lane controls; VCO_DIV; AUX_CFG2; the start sequence.
  CHECK(r.last(r.dp_phy(0x018)) == 0x7d && r.last(r.dp_phy(0x01c)) == 0x5c);
  CHECK(r.last(r.dp_phy(0x06c)) == 0x05 && r.last(r.dp_phy(0x088)) == 0x05 && r.last(r.dp_phy(0x064)) == 1);
  CHECK(r.last(r.dp_phy(0x028)) == 0x04);
  CHECK(r.region.writes_to(r.dp_phy(0x010)) == std::vector<uint64_t>({0x01, 0x05, 0x01, 0x09, 0x19, 0x18, 0x19}));
  CHECK(r.last(r.serdes(0x088)) == 0x20);
  CHECK(r.log.contains("delay 2000"));
  CHECK(r.phy.link_clock_hz() == 270'000'000 && r.phy.pixel_source_hz() == 1'350'000'000);

  // Each rate: the rate table's HSCLK_SEL and the VCO divider.
  const struct { uint32_t rate; uint64_t hsclk, vco; uint64_t pixel; } rates[] = {
      {162'000, 0x0c, 1, 810'000'000}, {540'000, 0x00, 2, 1'350'000'000}, {810'000, 0x03, 0, 1'350'000'000}};
  for (const auto& rate : rates) {
    CHECK(r.phy.configure(DpPhyLink{1, rate.rate, false}));
    CHECK(r.phy.power_on());
    CHECK(r.last(r.serdes(0x13c)) == rate.hsclk && r.last(r.dp_phy(0x064)) == rate.vco && r.phy.pixel_source_hz() == rate.pixel);
    // 1 lane: bias 0x3e, driver 0x13; mode keeps lanes 2/3 (normal orientation).
    CHECK(r.last(r.tx(0, 0x05c)) == 0x3e && r.last(r.tx(1, 0x060)) == 0x13 && r.last(r.dp_phy(0x018)) == (0x65 | 0x10));
  }
  // HBR2/HBR3 use the HBR3/HBR2 swing table.
  CHECK(r.last(r.tx(0, 0x01c)) == (0x02 | 0x20));

  r.phy.power_off();
  CHECK(!r.phy.powered() && r.last(r.dp_phy(0x018)) == 0x02);
  CHECK(r.region.violations().empty());
}

static void test_levels() {
  Rig r("qcom,sdm845-qmp-usb3-dp-phy");
  CHECK(!r.phy.set_levels(0, 0) && r.phy.last_error() == DpPhyError::NotInitialized);
  CHECK(r.phy.init(QmpDpPhyOptions{}) == DpPhyError::None);
  CHECK(r.phy.configure(DpPhyLink{2, 540'000, false}) && r.phy.power_on());
  CHECK(r.phy.set_levels(2, 1));
  for (int b = 0; b < 2; ++b) CHECK(r.last(r.tx(b, 0x01c)) == (0x1f | 0x20) && r.last(r.tx(b, 0x00c)) == (0x11 | 0x20));
  CHECK(r.last(r.tx(0, 0x060)) == 0x10 && r.last(r.tx(0, 0x05c)) == 0x3f);   // V3 rewrites bias and driver with the levels
  const uint64_t writes = r.region.write_count();
  CHECK(!r.phy.set_levels(3, 1) && r.phy.last_error() == DpPhyError::Unsupported && r.region.write_count() == writes);
  CHECK(!r.phy.set_levels(4, 0) && r.phy.last_error() == DpPhyError::BadArgument);
  // The refused levels are not kept: the next power on uses 2/1 again.
  CHECK(r.phy.power_on() && r.last(r.tx(0, 0x01c)) == (0x1f | 0x20));
  // RBR/HBR table.
  CHECK(r.phy.configure(DpPhyLink{2, 162'000, false}) && r.phy.set_levels(0, 3));
  CHECK(r.last(r.tx(1, 0x01c)) == (0x1f | 0x20) && r.last(r.tx(1, 0x00c)) == (0x19 | 0x20));

  // V4: TX_DRV_LVL 0x27 / TX_EMP_POST1_LVL 0x20, then the swing (sm8350: V4 RBR/HBR tables).
  Rig v("qcom,sm8350-qmp-usb3-dp-phy");
  CHECK(v.phy.init(QmpDpPhyOptions{}) == DpPhyError::None && v.phy.configure(DpPhyLink{4, 270'000, false}) && v.phy.power_on());
  v.region.clear_log();
  CHECK(v.phy.set_levels(1, 1));
  CHECK(v.region.writes_to(v.tx(0, 0x014)) == std::vector<uint64_t>({0x27, 0x1e | 0x20}));
  CHECK(v.region.writes_to(v.tx(1, 0x00c)) == std::vector<uint64_t>({0x20, 0x0e | 0x20}));
  CHECK(v.region.writes_to(v.tx(0, 0x058)).empty());   // no bias/driver rewrite on V4
}

static void test_v4_reversed() {
  Rig r("qcom,sm8250-qmp-usb3-dp-phy");
  CHECK(r.phy.init(QmpDpPhyOptions{false, true, false}) == DpPhyError::None);
  // AUX init V4.
  CHECK(r.region.writes_to(r.dp_phy(0x018)) == std::vector<uint64_t>({0x67}));
  CHECK(r.last(r.serdes(0x044)) == 0x17 && r.last(r.dp_phy(0x028)) == 0xa4 && r.last(r.dp_phy(0x040)) == 0xb7 && r.last(r.dp_phy(0x054)) == 0x1f);
  CHECK(r.phy.aux_calibration() == nullptr);
  CHECK(r.phy.configure(DpPhyLink{2, 540'000, false}));
  r.region.clear_log();
  CHECK(r.phy.power_on());
  CHECK(r.last(r.dp_phy(0x014)) == 0x0f);                                   // CFG_1
  CHECK(r.last(r.dp_phy(0x018)) == (0x65 | 0x08) && r.last(r.dp_phy(0x01c)) == 0x4c);   // reversed, 2 lanes: lanes 0/1
  CHECK(r.region.writes_to(r.dp_phy(0x024)) == std::vector<uint64_t>({0x13}) && r.region.writes_to(r.dp_phy(0x028)) == std::vector<uint64_t>({0xa4}));
  CHECK(r.last(r.dp_phy(0x078)) == 0x05 && r.last(r.dp_phy(0x09c)) == 0x05 && r.last(r.dp_phy(0x070)) == 2);
  CHECK(r.region.writes_to(r.dp_phy(0x010)) == std::vector<uint64_t>({0x01, 0x05, 0x01, 0x09, 0x19, 0x18, 0x19}));
  CHECK(r.last(r.serdes(0x09c)) == 0x20 && r.region.read_count(r.serdes(0x140)) >= 2 && r.region.read_count(r.dp_phy(0x0dc)) >= 3);
  // Reversed 2 lanes: bias0 0x3f, bias1 0x15, drivers 0x10; then POL_INV and the TX levels.
  CHECK(r.last(r.tx(0, 0x054)) == 0x3f && r.last(r.tx(1, 0x054)) == 0x15 && r.last(r.tx(0, 0x058)) == 0x10 && r.last(r.tx(1, 0x058)) == 0x10);
  for (int b = 0; b < 2; ++b) CHECK(r.last(r.tx(b, 0x05c)) == 0x0a && r.last(r.tx(b, 0x014)) == 0x27 && r.last(r.tx(b, 0x00c)) == 0x20);
  // 1 lane normal: lanes 2/3 powered, bias0 0x15, bias1 0x3e, driver0 0x10, driver1 0x13.
  Rig n("qcom,sm8250-qmp-usb3-dp-phy");
  CHECK(n.phy.init(QmpDpPhyOptions{}) == DpPhyError::None && n.phy.configure(DpPhyLink{1, 810'000, false}) && n.phy.power_on());
  CHECK(n.last(n.dp_phy(0x018)) == (0x65 | 0x10) && n.last(n.dp_phy(0x01c)) == 0x5c && n.last(n.dp_phy(0x070)) == 0);
  CHECK(n.last(n.tx(0, 0x054)) == 0x15 && n.last(n.tx(1, 0x054)) == 0x3e && n.last(n.tx(0, 0x058)) == 0x10 && n.last(n.tx(1, 0x058)) == 0x13);
  // 1 lane reversed.
  Rig rv("qcom,sm8250-qmp-usb3-dp-phy");
  CHECK(rv.phy.init(QmpDpPhyOptions{false, true, false}) == DpPhyError::None && rv.phy.configure(DpPhyLink{1, 162'000, false}) && rv.phy.power_on());
  CHECK(rv.last(rv.tx(0, 0x054)) == 0x3e && rv.last(rv.tx(1, 0x054)) == 0x15 && rv.last(rv.tx(0, 0x058)) == 0x13 && rv.last(rv.tx(1, 0x058)) == 0x10);
  CHECK(r.region.violations().empty() && n.region.violations().empty());
}

static void test_v5_usb_tx_blocks() {
  Rig r("qcom,sc8280xp-qmp-usb43dp-phy");
  CHECK(r.phy.init(QmpDpPhyOptions{}) == DpPhyError::None && r.phy.configure(DpPhyLink{4, 270'000, false}) && r.phy.power_on());
  // The DP TX table lands in the USB TX blocks at 0x0400 and 0x0a00 (layout v5 5 nm: TX_POL_INV 0x050, DRV 0x014, HIGHZ 0x04c).
  for (const DpPhyInitEntry& e : data::kQmpV55nmDpTxTbl) {
    CHECK(!r.region.writes_to(0x0400 + e.offset).empty());
    CHECK(!r.region.writes_to(0x0a00 + e.offset).empty());
  }
  CHECK(r.last(0x0400 + 0x050) == 0x0a && r.last(0x0a00 + 0x04c) == 0x10 && r.last(0x0400 + 0x048) == 0x3f);
  CHECK(r.last(0x2200 + 0x018) == 0x7d);   // DP_PHY at 0x2200
  CHECK(r.region.violations().empty());
}

static void test_v8() {
  {
    Rig r("qcom,glymur-qmp-usb3-dp-phy");   // no PCS AON block given
    CHECK(r.phy.init(QmpDpPhyOptions{}) == DpPhyError::BadArgument && !r.phy.initialized() && r.resources.all_off());
  }
  Rig r("qcom,glymur-qmp-usb3-dp-phy", true);
  r.aon.poke(0x010, 0x01);
  CHECK(r.phy.init(QmpDpPhyOptions{}) == DpPhyError::None);
  CHECK(r.aon.writes_to(0x010) == std::vector<uint64_t>({0x00}));
  CHECK(r.region.writes_to(r.dp_phy(0x018)) == std::vector<uint64_t>({0x67}) && r.last(r.serdes(0x0dc)) == 0x1c && r.last(r.dp_phy(0x028)) == 0x06);
  CHECK(r.phy.configure(DpPhyLink{4, 810'000, false}));
  r.region.clear_log();
  CHECK(r.phy.power_on());
  CHECK(r.last(r.dp_phy(0x070)) == 3);   // VCO_DIV for HBR3
  CHECK(r.last(r.dp_phy(0x074)) == 0x3e && r.region.writes_to(r.dp_phy(0x0d8)) == std::vector<uint64_t>({0x04, 0x08}) &&
        r.last(r.dp_phy(0x0d4)) == 0x08 && r.region.writes_to(r.dp_phy(0x0d0)) == std::vector<uint64_t>({0x11, 0x11}) &&
        r.last(r.dp_phy(0x0c8)) == 0x01 && r.last(r.dp_phy(0x0e0)) == 0x1f && r.last(r.dp_phy(0x0e4)) == 0x1f);
  CHECK(r.last(r.dp_phy(0x0bc)) == 0x05 && r.region.writes_to(r.dp_phy(0x078)).size() == 2);   // V4 lane controls and the V8 clocks
  CHECK(r.region.writes_to(r.dp_phy(0x010)) == std::vector<uint64_t>({0x09, 0x01, 0x05, 0x01, 0x09, 0x19, 0x08, 0x09}));
  CHECK(r.log.in_order({"delay 100", "delay 500"}) && !r.log.contains("delay 2000"));
  CHECK(r.region.read_count(r.dp_phy(0x114)) >= 3);
  // 4 lanes on V8: biases 0x3f, drivers 0x34 (LALB HIGHZ 0x0b4, TRANSMITTER_EN_CTRL 0x0b0); the tail levels.
  for (int b = 0; b < 2; ++b) {
    CHECK(r.last(r.tx(b, 0x0b4)) == 0x34 && r.last(r.tx(b, 0x0b0)) == 0x3f);
    CHECK(r.last(r.tx(b, 0x070)) == 0x00 && r.last(r.tx(b, 0x060)) == 0x2b);
  }
  CHECK(r.tx(1, 0) == 0x5000 && r.phy.pixel_source_hz() == 1'350'000'000 && r.phy.link_clock_hz() == 810'000'000);
  // Levels on V8 (V4 TX helper): HBR3 uses the V5 HBR3/HBR2 tables.
  CHECK(r.phy.set_levels(1, 2) && r.last(r.tx(0, 0x070)) == (0x3f | 0x20) && r.last(r.tx(0, 0x060)) == (0x36 | 0x20));
  CHECK(r.region.violations().empty());
}

static void test_calibration() {
  Rig r("qcom,sdm845-qmp-usb3-dp-phy");
  IDpAuxPhyCalibration* c = r.phy.aux_calibration();
  CHECK(c == &r.phy);
  c->calibrate_aux();   // before init: nothing
  CHECK(r.region.writes_to(r.dp_phy(0x024)).empty());
  CHECK(r.phy.init(QmpDpPhyOptions{}) == DpPhyError::None && r.phy.aux_cfg1() == 0x13);
  r.region.clear_log();
  c->calibrate_aux();
  c->calibrate_aux();
  c->calibrate_aux();
  c->calibrate_aux();
  CHECK(r.region.writes_to(r.dp_phy(0x024)) == std::vector<uint64_t>({0x23, 0x1d, 0x13, 0x23}));
  // A new init starts the cycle again.
  CHECK(r.phy.init(QmpDpPhyOptions{}) == DpPhyError::None && r.phy.aux_cfg1() == 0x13);
}

static void test_timeouts() {
  // C_READY_STATUS never ready.
  {
    Rig r("qcom,sdm845-qmp-usb3-dp-phy");
    r.region.define(r.serdes(0x158)).reset_value(0).read_only();
    CHECK(r.phy.init(QmpDpPhyOptions{}) == DpPhyError::None && r.phy.configure(DpPhyLink{4, 162'000, false}));
    const uint64_t start = r.time.now_us();
    CHECK(!r.phy.power_on() && r.phy.last_error() == DpPhyError::Timeout && !r.phy.powered());
    CHECK(r.time.now_us() - start >= QmpDpPhy::kTimeoutUs);
    CHECK(r.region.writes_to(r.dp_phy(0x010)) == std::vector<uint64_t>({0x01, 0x05, 0x01, 0x09}));   // stopped before CFG 0x19
  }
  // DP_PHY STATUS bit 1 never set (V3).
  {
    Rig r("qcom,sdm845-qmp-usb3-dp-phy");
    r.region.define(r.dp_phy(0x0c0)).reset_value(1).read_only();
    CHECK(r.phy.init(QmpDpPhyOptions{}) == DpPhyError::None && r.phy.configure(DpPhyLink{4, 162'000, false}));
    CHECK(!r.phy.power_on() && r.phy.last_error() == DpPhyError::Timeout);
  }
  // CMN_STATUS bit 1 missing (V4): no CFG 0x19.
  {
    Rig r("qcom,sm8550-qmp-usb3-dp-phy");
    r.region.define(r.serdes(0x1d0)).reset_value(1).read_only();
    CHECK(r.phy.init(QmpDpPhyOptions{}) == DpPhyError::None && r.phy.configure(DpPhyLink{4, 162'000, false}));
    CHECK(!r.phy.power_on() && r.phy.last_error() == DpPhyError::Timeout);
    CHECK(r.region.writes_to(r.dp_phy(0x010)) == std::vector<uint64_t>({0x01, 0x05, 0x01, 0x09}));
  }
  // DP_PHY STATUS bit 0 missing (V6 layout, STATUS 0x0e4).
  {
    Rig r("qcom,sm8650-qmp-usb3-dp-phy");
    r.region.define(r.dp_phy(0x0e4)).reset_value(2).read_only();
    CHECK(r.phy.init(QmpDpPhyOptions{}) == DpPhyError::None && r.phy.configure(DpPhyLink{4, 162'000, false}));
    CHECK(!r.phy.power_on() && r.phy.last_error() == DpPhyError::Timeout);
    CHECK(r.region.writes_to(r.tx(0, 0x054)).empty());   // the V6 TX table has no bias write, and the lane setup never came
  }
}

static void test_resource_failures() {
  {
    Rig r("qcom,sdm845-qmp-usb3-dp-phy");
    r.resources.fail("clock_enable", "com_aux", FakeResourceControl::Status::Failed);
    CHECK(r.phy.init(QmpDpPhyOptions{}) == DpPhyError::Resource && !r.phy.initialized());
    CHECK(r.resources.all_off() && r.resources.unbalanced == 0 && r.region.write_count() == 0);
  }
  {
    Rig r("qcom,sdm845-qmp-usb3-dp-phy");
    r.resources.fail("supply_enable", "vdda-pll", FakeResourceControl::Status::Failed);
    CHECK(r.phy.init(QmpDpPhyOptions{}) == DpPhyError::Resource && r.resources.all_off() && r.resources.unbalanced == 0);
  }
  {
    Rig r("qcom,sdm845-qmp-usb3-dp-phy");
    r.resources.fail("reset_release", "common", FakeResourceControl::Status::Timeout);
    CHECK(r.phy.init(QmpDpPhyOptions{}) == DpPhyError::Resource && r.resources.all_off());
  }
  {
    // A platform without reset control: the resets are skipped, the PHY comes up.
    Rig r("qcom,sdm845-qmp-usb3-dp-phy");
    r.resources.fail("reset_assert", "", FakeResourceControl::Status::Unsupported, false);
    r.resources.fail("reset_release", "", FakeResourceControl::Status::Unsupported, false);
    CHECK(r.phy.init(QmpDpPhyOptions{}) == DpPhyError::None);
  }
}

// Through the IDpPhy interface DpLink uses: configure, power on, levels, the retrain order (configure, off, on).
static void test_as_dp_link_phy() {
  Rig r("qcom,sc7280-qmp-usb3-dp-phy");
  CHECK(r.phy.init(QmpDpPhyOptions{}) == DpPhyError::None);
  IDpPhy& phy = r.phy;
  CHECK(phy.configure(DpPhyLink{4, 540'000, true}) && phy.power_on() && phy.set_levels(0, 0));
  CHECK(phy.configure(DpPhyLink{2, 270'000, true}));
  phy.power_off();
  CHECK(phy.power_on() && r.last(r.dp_phy(0x070)) == 1 && r.last(r.dp_phy(0x018)) == (0x65 | 0x10));
  CHECK(r.region.violations().empty());
}

int main() {
  test_configs_and_tables();
  test_init_v3();
  test_power_on_v3();
  test_levels();
  test_v4_reversed();
  test_v5_usb_tx_blocks();
  test_v8();
  test_calibration();
  test_timeouts();
  test_resource_failures();
  test_as_dp_link_phy();
  if (g_failed) {
    printf("QcomDisplayDpPhyTest: %d failures\n", g_failed);
    return 1;
  }
  printf("QcomDisplayDpPhyTest: passed\n");
  return 0;
}
