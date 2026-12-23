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

// The DSI host's identity and link clocks (DisplayMdpDpu.md 7.5, 7.6 step 3, 7.9, 12.4), and spot checks of the register headers
// generated from the DsiRegisters, DpRegisters, HdmiEdpRegisters and Mdp4Mdp5Registers companions.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiConfig.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiEdpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp4Mdp5Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdss.hpp"
#include "RegisterModel.hpp"
#include "Utility/StringView.hpp"

using namespace hardware::qcom_display;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static void test_generated_registers() {
  namespace d = dsi_reg::dsi;
  // DsiRegisters companion, block DSI.
  CHECK(d::kCtrl == 0x0 && d::kCtrlClkEn == 1u << 8 && d::kCtrlLane3 == 1u << 7 && d::kCtrlEnable == 1);
  CHECK(d::kVidCfg0 == 0xc && d::kVidCfg0TrafficModeMask == 0x300 && d::kVidCfg0DatabusWiden == 1u << 25);
  CHECK(d::kRdbkData == 0x68 && d::kRdbkCount == 4 && d::kRdbkStride == 4);
  CHECK(d::kIntrCtrl == 0x10c && d::kRdbkDataCtrl == 0x1d0 && d::kRdbkDataCtrlCountMask == 0xff0000 && d::kVersion == 0x1f0);
  CHECK(d::kCmdModeMdpCtrl2 == 0x1b4 && d::kVideoCompressionModeCtrl == 0x29c && d::kCommandCompressionModeCtrl2 == 0x2a8 && d::kCphyModeCtrl == 0x2d4);
  CHECK(dsi_reg::dsi_irq::kMaskError == 1u << 25 && dsi_reg::dsi_irq::kVideoDone == 1u << 16);
  CHECK(dsi_reg::dsi_vid_dst_format::kVidDstFormatRgb101010 == 4 && dsi_reg::dsi_cmd_dst_format::kCmdDstFormatRgb888 == 8);
  CHECK(dsi_reg::dsi_lane_swap::kLaneSwap3210 == 7 && dsi_reg::dsi_rgb_swap::kSwapGbr == 5);
  CHECK(dsi_reg::dsi_28nm_8960_phy::kLnStride == 0x40 && dsi_reg::dsi_28nm_8960_phy::kTimingCtrl0 == 0x140);
  // The 6G shift: MDP_CTRL2 at 0x1b8 and TIMING_DB_MODE at 0x1e8 (main document 12.4) are v2 0x1b4 and 0x1e4.
  CHECK(d::kCmdModeMdpCtrl2 + 4 == 0x1b8);
  // Mdp4Mdp5Registers: the MDSS wrapper agrees with the hand-written MDSS constants.
  CHECK(mdp_reg::mdss::kUbwcStatic == mdss_reg::kUbwcStatic && mdp_reg::mdss::kHwIntrStatus == mdss_reg::kHwIntrStatus);
  CHECK(mdp_reg::mdss::kUbwcStaticHighestBankBitMask == 0x70 && mdp_reg::mdss::kHwIntrStatusIntrEdp == 1u << 12);
  CHECK(mdp_reg::mdp4::kVersion == 0 && mdp_reg::mdp4::kOvlp2Kick == 0xd0);
  CHECK(mdp_reg::mdp4::kOvlpInstances[0] == 0x10000 && mdp_reg::mdp4::kOvlpInstances[2] == 0x88000);
  // HdmiEdpRegisters.
  CHECK(hdmi_reg::hdmi::kHpdIntCtrl == 0x254 && hdmi_reg::hdmi::kHpdCtrl == 0x258 && hdmi_reg::hdmi::kDdcCtrl == 0x20c);
  // DpRegisters (a name/value companion).
  CHECK(dp_reg::dp_controller::kRegDpSwReset == 0x10 && dp_reg::dp_controller::kDpPhyCtrlSwReset == 0x4);
  CHECK(dp_reg::display::kDpDefaultLinkOffset == 0x400 && dp_reg::display::kDpDefaultP0Size == 0x400 && dp_reg::aux::kMaxAuxRetries == 5);
}

static void test_version_detection() {
  DsiVersion v;
  {  // APQ8064: DSI_VERSION 2 at 0x1f0, unshifted registers.
    RegisterModel regs("dsi", 0x400);
    regs.poke(0x1f0, 0x02000000);
    CHECK(detect_dsi_version(regs, &v) == DsiVersionStatus::Ok && v.generation == DsiGeneration::V2 && v.register_shift == 0 && v.major() == 2);
    CHECK(find_dsi_config(v) != nullptr && StringView(find_dsi_config(v)->name).equals(StringView("8064")));
    regs.poke(0x1f0, 0x01000000);   // accepted (MAJOR <= 2), but no configuration
    CHECK(detect_dsi_version(regs, &v) == DsiVersionStatus::Ok && find_dsi_config(v) == nullptr);
    regs.poke(0x1f0, 0x03000000);   // other values are rejected
    CHECK(detect_dsi_version(regs, &v) == DsiVersionStatus::Unsupported);
  }
  {  // 6G: scratch 0 at 0x1f0, MAJOR 3 at 0x1f4, HW_VERSION at 0.
    RegisterModel regs("dsi", 0x400);
    regs.poke(0x1f4, 0x03000000);
    regs.poke(0x0, 0x20040001);
    CHECK(detect_dsi_version(regs, &v) == DsiVersionStatus::Ok && v.generation == DsiGeneration::SixG && v.register_shift == 4 && v.value == 0x20040001);
    CHECK(v.major() == 2);
    const DsiHostConfig* c = find_dsi_config(v);
    CHECK(c != nullptr && StringView(c->name).equals(StringView("sdm845")));
    regs.poke(0x1f4, 0x02000000);
    CHECK(detect_dsi_version(regs, &v) == DsiVersionStatus::Unsupported);
  }
  {  // Unpowered.
    RegisterModel regs("dsi", 0x400);
    regs.set_dead(true);
    CHECK(detect_dsi_version(regs, &v) == DsiVersionStatus::DeviceGone);
    RegisterModel half("dsi", 0x400);
    half.define(0x1f4).reset_value(0xffffffffu);
    CHECK(detect_dsi_version(half, &v) == DsiVersionStatus::DeviceGone);
  }
}

static DsiVersion six_g(uint32_t value) { return DsiVersion{DsiGeneration::SixG, value, 4}; }

static void test_config_table() {
  struct Expect {
    uint32_t version;
    const char* name;
    uint32_t supplies;
    const char* first_supply;
    uint32_t first_load;
    uint32_t clocks;
  };
  const Expect rows[] = {
      {0x10000000, "msm8974-apq8084", 3, "vdd", 150000, 4}, {0x10000002, "msm8974-apq8084", 3, "vdd", 150000, 4},
      {0x10010000, "msm8974-apq8084", 3, "vdd", 150000, 4}, {0x10010001, "msm8974-apq8084", 3, "vdd", 150000, 4},
      {0x10020000, "msm8974-apq8084", 3, "vdd", 150000, 4}, {0x10030000, "msm8994", 6, "vdda", 100000, 4},
      {0x10030001, "msm8916", 2, "vdda", 100000, 3},        {0x10040001, "msm8996", 3, "vdda", 18160, 4},
      {0x10040002, "msm8976", 2, "vdda", 100000, 3},        {0x20000000, "msm8998", 2, "vdd", 367000, 3},
      {0x20010000, "sdm660", 1, "vdda", 12560, 4},          {0x20020001, "sdm845", 2, "vdda", 21800, 2},
      {0x20030000, "sdm845", 2, "vdda", 21800, 2},          {0x20030001, "sdm845", 2, "vdda", 21800, 2},
      {0x20040000, "sdm845", 2, "vdda", 21800, 2},          {0x20060000, "sdm845", 2, "vdda", 21800, 2},
      {0x20050000, "sc7280", 2, "vdda", 8350, 2},           {0x20050001, "sa8775p", 2, "vdda", 8300, 2},
      {0x20070000, "sm8550", 1, "vdda", 16800, 2},          {0x20080000, "sm8650", 1, "vdda", 16600, 2},
      {0x20090000, "sm8750", 1, "vdda", 16600, 2},          {0x200a0000, "kaanapali", 1, "vdda", 16600, 2},
  };
  for (const Expect& e : rows) {
    const DsiHostConfig* c = find_dsi_config(six_g(e.version));
    CHECK(c != nullptr);
    if (c == nullptr) continue;
    CHECK(StringView(c->name).equals(StringView(e.name)));
    CHECK(c->supply_count == e.supplies && StringView(c->supplies[0].name).equals(StringView(e.first_supply)) && c->supplies[0].load_ua == e.first_load);
    CHECK(c->bus_clock_count == e.clocks);
  }
  CHECK(find_dsi_config(six_g(0x20020000)) == nullptr && find_dsi_config(six_g(0x30000000)) == nullptr);
  // MSM8994's switched regulators without a load.
  const DsiHostConfig& m8994 = *find_dsi_config(six_g(0x10030000));
  CHECK(StringView(m8994.supplies[4].name).equals(StringView("lab_reg")) && m8994.supplies[4].load_ua == 0);
  // Controller index from the base address.
  const DsiHostConfig& sdm845 = *find_dsi_config(six_g(0x20040001));
  CHECK(dsi_controller_index(sdm845, 0xae94000) == 0 && dsi_controller_index(sdm845, 0xae96000) == 1 && dsi_controller_index(sdm845, 0x5e94000) == 0);
  CHECK(dsi_controller_index(sdm845, 0xae98000) == -1);
  const DsiHostConfig& kaanapali = *find_dsi_config(six_g(0x200a0000));
  CHECK(dsi_controller_index(kaanapali, 0x9ac3000) == 1);
  CHECK(dsi_controller_index(*find_dsi_config(six_g(0x10030001)), 0x1a98000) == 0);
}

static void test_features() {
  const DsiFeatures v10 = dsi_features(six_g(0x10000000));
  CHECK(!v10.clk_pre_extend && !v10.rdbk_clear && !v10.block_dma_within_frame && !v10.burst_mode && !v10.v2_host_ops);
  const DsiFeatures v11 = dsi_features(six_g(0x10010000));
  CHECK(v11.clk_pre_extend && v11.rdbk_clear && !v11.block_dma_within_frame);
  CHECK(dsi_features(six_g(0x10020000)).block_dma_within_frame && !dsi_features(six_g(0x10020000)).burst_mode);
  CHECK(dsi_features(six_g(0x10030000)).burst_mode);
  const DsiFeatures v24 = dsi_features(six_g(0x20040001));
  CHECK(v24.v2_host_ops && !v24.widebus);
  CHECK(dsi_features(six_g(0x20050000)).widebus && !dsi_features(six_g(0x20080000)).reparent_link_sources);
  CHECK(dsi_features(six_g(0x20090000)).reparent_link_sources && dsi_features(six_g(0x200a0000)).reparent_link_sources);
  const DsiFeatures old = dsi_features(DsiVersion{DsiGeneration::V2, 0x02000000, 0});
  CHECK(!old.v2_host_ops && !old.rdbk_clear && !old.widebus && !old.burst_mode);
}

static DsiMode panel() { return DsiMode{164'256'000, 1080, 1100, 1120, 1160, 2340, 2350, 2352, 2360}; }   // 1160 x 2360 x 60

static void test_link_clocks() {
  DsiLinkClocks c;
  DsiLinkRequest req;
  req.mode = panel();
  // D-PHY, 4 lanes, RGB888 on a 6G 2.4.1 host.
  CHECK(compute_dsi_link_clocks(req, six_g(0x20040001), &c) == DsiClockError::None);
  CHECK(c.pixel_hz == 164'256'000 && c.byte_hz == 123'192'000 && c.bit_hz == 985'536'000 && c.escape_hz == 19'200'000);
  CHECK(c.byte_intf_hz == 123'192'000 && c.source_hz == 0 && c.escape_divider == 0);
  req.byte_intf_div_2 = true;
  CHECK(compute_dsi_link_clocks(req, six_g(0x20040001), &c) == DsiClockError::None && c.byte_intf_hz == 61'596'000);
  CHECK(compute_dsi_link_clocks(req, six_g(0x10040001), &c) == DsiClockError::None && c.byte_intf_hz == 0);   // no byte_intf below 2.0
  // C-PHY, 3 trios: byte = pclk * bpp / 48, bit = byte * 7.
  req.byte_intf_div_2 = false;
  req.cphy = true, req.lanes = 3;
  CHECK(compute_dsi_link_clocks(req, six_g(0x20050000), &c) == DsiClockError::None && c.byte_hz == 82'128'000 && c.bit_hz == 574'896'000);
  req.lanes = 4;
  CHECK(compute_dsi_link_clocks(req, six_g(0x20050000), &c) == DsiClockError::BadArgument);
  // Bonded: each host half the pixel clock.
  req.cphy = false;
  req.bonded = true;
  CHECK(compute_dsi_link_clocks(req, six_g(0x20040001), &c) == DsiClockError::None && c.pixel_hz == 82'128'000 && c.byte_hz == 61'596'000);
  // DSC 8 bpp, 8 bpc: the line is ceil(1080 * 8 / 24) = 360 pixel clocks, htotal 440: pclk * 440 / 1160.
  req.bonded = false;
  req.dsc = true, req.dsc_bpp = 8, req.dsc_bpc = 8;
  CHECK(compute_dsi_link_clocks(req, six_g(0x20040001), &c) == DsiClockError::None && c.pixel_hz == 62'304'000 && c.byte_hz == 46'728'000);
  req.dsc_bpp = 0;
  CHECK(compute_dsi_link_clocks(req, six_g(0x20040001), &c) == DsiClockError::BadArgument);
  req.dsc_bpp = 8, req.dsc_bpc = 9;
  CHECK(compute_dsi_link_clocks(req, six_g(0x20040001), &c) == DsiClockError::BadArgument);
  req.dsc = false;
  // Bad requests.
  DsiLinkRequest bad = req;
  bad.mode.clock_hz = 0;
  CHECK(compute_dsi_link_clocks(bad, six_g(0x20040001), &c) == DsiClockError::BadArgument);
  bad = req, bad.lanes = 0;
  CHECK(compute_dsi_link_clocks(bad, six_g(0x20040001), &c) == DsiClockError::BadArgument);
  bad = req, bad.mode.htotal = 1000;
  CHECK(compute_dsi_link_clocks(bad, six_g(0x20040001), &c) == DsiClockError::BadArgument);
  bad = req, bad.mode.clock_hz = ~uint64_t{0};
  CHECK(compute_dsi_link_clocks(bad, six_g(0x20040001), &c) == DsiClockError::Overflow);
  bad = req, bad.dsc = true, bad.dsc_bpp = 8, bad.dsc_bpc = 8, bad.mode.clock_hz = ~uint64_t{0} / 100;
  CHECK(compute_dsi_link_clocks(bad, six_g(0x20040001), &c) == DsiClockError::Overflow);
}

static void test_v2_clocks() {
  const DsiVersion v2{DsiGeneration::V2, 0x02000000, 0};
  DsiLinkClocks c;
  DsiLinkRequest req;
  req.mode = DsiMode{70'000'000, 1024, 1060, 1080, 1100, 600, 610, 612, 636};
  // byte 52.5 MHz: the first escape rate from 20 MHz down that a divider of at most 16 reaches is 20 MHz, divider ceil(52 / 20) = 3.
  CHECK(compute_dsi_link_clocks(req, v2, &c) == DsiClockError::None);
  CHECK(c.byte_hz == 52'500'000 && c.source_hz == 210'000'000 && c.escape_divider == 3 && c.escape_hz == 17'500'000 && c.byte_intf_hz == 0);
  // byte 360 MHz on one lane: even 5 MHz needs a divider of 72.
  req.lanes = 1;
  req.mode.clock_hz = 120'000'000;
  CHECK(compute_dsi_link_clocks(req, v2, &c) == DsiClockError::NoEscapeDivider);
  // Below 1 MHz there is no divider either.
  req.mode.clock_hz = 100'000;
  CHECK(compute_dsi_link_clocks(req, v2, &c) == DsiClockError::NoEscapeDivider);
  // 320 MHz byte clock: divider 16 at 20 MHz.
  req.lanes = 4;
  req.mode.clock_hz = 426'666'667;
  CHECK(compute_dsi_link_clocks(req, v2, &c) == DsiClockError::None && c.escape_divider == 16);
}

int main() {
  test_generated_registers();
  test_version_detection();
  test_config_table();
  test_features();
  test_link_clocks();
  test_v2_clocks();
  if (g_failed != 0) {
    printf("QcomDisplayDsiConfigTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayDsiConfigTest: all passed\n");
  return 0;
}
