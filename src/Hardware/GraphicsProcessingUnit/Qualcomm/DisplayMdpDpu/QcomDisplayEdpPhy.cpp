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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayEdpPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpPhyData.hpp"

namespace hardware::qcom_display {

namespace {

namespace data = dp_phy_data;
namespace dpp = dp_phy_data::edp_dp_phy;
namespace txr = dp_phy_data::edp_tx;

constexpr uint32_t kPixelDivider[4] = {2, 2, 4, 6};
constexpr uint32_t kCfgStart[4] = {0x01, 0x05, 0x01, 0x09};
constexpr uint32_t kHbr = 270'000;

// The rate-dependent PLL values of 15.8 eDP step 4: DEC_START, DIV_FRAC_START2, DIV_FRAC_START3, LOCK_CMP1, LOCK_CMP2, HSCLK_SEL
// and (V6, V8) BIN_VCOCAL_CMP_CODE1/2, per RBR, HBR, HBR2, HBR3.
struct PllRate {
  uint8_t dec_start, frac2, frac3, lock_cmp1, lock_cmp2, hsclk_sel, code1, code2;
};
constexpr PllRate kPllV4[4] = {{0x69, 0x80, 0x07, 0x6f, 0x08, 5, 0, 0}, {0x69, 0x80, 0x07, 0x0f, 0x0e, 3, 0, 0},
                               {0x8c, 0x00, 0x0a, 0x1f, 0x1c, 1, 0, 0}, {0x69, 0x80, 0x07, 0x2f, 0x2a, 0, 0, 0}};
constexpr PllRate kPllV6[4] = {{0x34, 0xc0, 0x0b, 0x37, 0x04, 5, 0x71, 0x0c}, {0x34, 0xc0, 0x0b, 0x07, 0x07, 3, 0x71, 0x0c},
                               {0x46, 0x00, 0x05, 0x0f, 0x0e, 1, 0x97, 0x10}, {0x34, 0xc0, 0x0b, 0x17, 0x15, 0, 0x71, 0x0c}};
constexpr PllRate kPllV8[4] = {{0x34, 0xc0, 0x0b, 0x37, 0x04, 5, 0x71, 0x0c}, {0x34, 0xc0, 0x0b, 0x07, 0x07, 3, 0x71, 0x0c},
                               {0x4f, 0xa0, 0x01, 0x18, 0x15, 2, 0x14, 0x25}, {0x4f, 0xa0, 0x01, 0x18, 0x15, 2, 0x14, 0x25}};

// The version-dependent fixed PLL values of step 4.
struct PllFixed {
  uint8_t sysclk_en_sel, pll_ivco, lock_cmp_en, cmn_config, coreclk_div, bias, core_clk_en, vco_tune2;
  bool vcocal_codes;
};
constexpr PllFixed kFixedV4 = {0x0b, 0x0f, 0x08, 0x02, 0x14, 0x17, 0x0f, 0x03, false};
constexpr PllFixed kFixedV6 = {0x0b, 0x07, 0x08, 0x12, 0x14, 0x1f, 0x0f, 0x03, true};
constexpr PllFixed kFixedV8 = {0x3b, 0x07, 0x00, 0x96, 0x0a, 0x1f, 0x00, 0x01, true};

// Step 9 per lane count 1, 2, 4: TX0 bias, TX1 bias, TX0 driver, TX1 driver, CFG_1.
struct LaneSetup {
  uint8_t bias0, bias1, drvr0, drvr1, cfg1;
};
constexpr LaneSetup kLanes1 = {0x01, 0x00, 0x06, 0x07, 0x1};
constexpr LaneSetup kLanes2 = {0x03, 0x00, 0x04, 0x07, 0x3};
constexpr LaneSetup kLanes4 = {0x03, 0x03, 0x04, 0x04, 0xf};

bool v4_family(EdpPhyVersion v) { return v == EdpPhyVersion::V3 || v == EdpPhyVersion::V4; }

}  // namespace

const EdpPhyConfig* find_edp_phy_config(StringView compatible) {
  if (compatible.empty()) [[unlikely]] return nullptr;
  for (const EdpPhyConfig& c : data::kEdpPhyConfigs)
    if (compatible.equals(StringView(c.compatible))) return &c;
  return nullptr;
}

const EdpComRegs& edp_com_regs(EdpPhyVersion version) {
  if (version == EdpPhyVersion::V8) return data::kEdpComV8;
  if (version == EdpPhyVersion::V6) return data::kEdpComV6;
  return data::kEdpComV4;
}

// --- init (step 1)

DpPhyError EdpPhy::init() {
  using namespace dp_phy_pd;
  if (initialized_) exit();
  error_ = DpPhyError::None;
  if (config_.aux_cfg.size() != 13 || config_.vco_div.size() != 4) [[unlikely]] return error_ = DpPhyError::BadArgument;
  if (const DpPhyError e = dp_phy_resources_on(resources_, device_, false, &supplies_on_, &clocks_on_); e != DpPhyError::None) [[unlikely]]
    return error_ = e;
  driver::IRegisterSpace& p = blocks_.dp_phy;
  if (config_.version == EdpPhyVersion::V8) blocks_.pll.write32(com_.clk_fwd_config_1, 0x3f);
  p.write32(dpp::kPdCtl, kPwrdn | kAuxPwrdn | kPllPwrdn | kDpClampEn);
  blocks_.pll.write32(com_.bias_en_clkbuflr_en, v4_family(config_.version) ? 0x17 : 0x1f);
  p.write32(dpp::kPdCtl, kPsrPwrdn);
  time_.delay_us(kSettleUs);
  p.write32(dpp::kPdCtl, kPwrdn | kAuxPwrdn | kLane01Pwrdn | kLane23Pwrdn | kPllPwrdn | kDpClampEn);
  p.write32(dpp::kMode, 0xfc);
  for (uint32_t i = 0; i < 13; ++i) {
    const uint32_t value = i == 8 && !edp_ ? 0xb7 : config_.aux_cfg[i];
    p.write32(dpp::kAuxCfgBase + 4 * i, value);
  }
  p.write32(dpp::kAuxInterruptMask, 0x1f);
  time_.delay_us(kSettleUs);
  initialized_ = true;
  return DpPhyError::None;
}

void EdpPhy::exit() {
  if (powered_) power_off();
  dp_phy_resources_off(resources_, device_, false, &supplies_on_, &clocks_on_);
  initialized_ = false;
}

bool EdpPhy::configure(const DpPhyLink& link) {
  const int32_t index = dp_phy_rate_index(link.rate_khz);
  if (index < 0 || (link.lanes != 1 && link.lanes != 2 && link.lanes != 4)) [[unlikely]] return fail(DpPhyError::BadArgument);
  lanes_ = link.lanes;
  rate_index_ = static_cast<int8_t>(index);
  rate_khz_ = link.rate_khz;
  ssc_ = link.ssc;
  return true;
}

// --- power on (steps 2 to 9)

uint32_t EdpPhy::ldo_value() const {
  if (!edp_) return 0;
  const bool low = rate_khz_ <= kHbr;
  switch (config_.version) {
    case EdpPhyVersion::V3: return low ? 0x81 : 0x41;
    case EdpPhyVersion::V4: return low ? 0xc1 : 0x81;
    case EdpPhyVersion::V6:
    case EdpPhyVersion::V8: return low ? 0x51 : 0x91;
  }
  return 0;
}

void EdpPhy::ldo() {
  const uint32_t value = ldo_value();
  blocks_.tx0.write32(txr::kLdoConfig, value);
  blocks_.tx1.write32(txr::kLdoConfig, lanes_ > 2 ? value : 0);
}

void EdpPhy::ssc() {
  const bool v8 = config_.version == EdpPhyVersion::V8, hbr2 = rate_index_ == 2;
  uint32_t step1 = 0x45, step2 = 0x06;
  if (v4_family(config_.version) && hbr2) {
    step1 = 0x5c;
    step2 = 0x08;
  } else if (config_.version == EdpPhyVersion::V6) {
    step1 = hbr2 ? 0x18 : 0x92;
    step2 = hbr2 ? 0x02 : 0x01;
  } else if (v8) {
    step1 = 0x5b;
    step2 = 0x02;
  }
  driver::IRegisterSpace& c = blocks_.pll;
  c.write32(com_.ssc_en_center, 0x01);
  c.write32(com_.ssc_adj_per1, 0x00);
  c.write32(com_.ssc_per1, v8 ? 0x6b : 0x36);
  c.write32(com_.ssc_per2, v8 ? 0x02 : 0x01);
  c.write32(com_.ssc_step_size1_mode0, step1);
  c.write32(com_.ssc_step_size2_mode0, step2);
}

void EdpPhy::pll() {
  const PllFixed& f = config_.version == EdpPhyVersion::V8 ? kFixedV8 : config_.version == EdpPhyVersion::V6 ? kFixedV6 : kFixedV4;
  const PllRate& r = (config_.version == EdpPhyVersion::V8 ? kPllV8 : config_.version == EdpPhyVersion::V6 ? kPllV6 : kPllV4)[rate_index_];
  driver::IRegisterSpace& c = blocks_.pll;
  c.write32(com_.svs_mode_clk_sel, 0x01);
  c.write32(com_.sysclk_en_sel, f.sysclk_en_sel);
  c.write32(com_.sys_clk_ctrl, 0x02);
  c.write32(com_.clk_enable1, 0x0c);
  c.write32(com_.sysclk_buf_enable, 0x06);
  c.write32(com_.clk_select, 0x30);
  c.write32(com_.hsclk_sel, r.hsclk_sel);
  c.write32(com_.pll_ivco, f.pll_ivco);
  c.write32(com_.lock_cmp_en, f.lock_cmp_en);
  c.write32(com_.pll_cctrl_mode0, 0x36);
  c.write32(com_.pll_rctrl_mode0, 0x16);
  c.write32(com_.cp_ctrl_mode0, 0x06);
  c.write32(com_.dec_start_mode0, r.dec_start);
  c.write32(com_.div_frac_start1_mode0, 0x00);
  c.write32(com_.div_frac_start2_mode0, r.frac2);
  c.write32(com_.div_frac_start3_mode0, r.frac3);
  c.write32(com_.cmn_config, f.cmn_config);
  c.write32(com_.integloop_gain0_mode0, 0x3f);
  c.write32(com_.integloop_gain1_mode0, 0x00);
  c.write32(com_.vco_tune_map, 0x00);
  c.write32(com_.lock_cmp1_mode0, r.lock_cmp1);
  c.write32(com_.lock_cmp2_mode0, r.lock_cmp2);
  c.write32(com_.bg_timer, 0x0a);
  c.write32(com_.coreclk_div_mode0, f.coreclk_div);
  c.write32(com_.vco_tune_ctrl, 0x00);
  c.write32(com_.bias_en_clkbuflr_en, f.bias);
  c.write32(com_.core_clk_en, f.core_clk_en);
  c.write32(com_.vco_tune1_mode0, 0xa0);
  c.write32(com_.vco_tune2_mode0, f.vco_tune2);
  if (f.vcocal_codes) {
    c.write32(com_.bin_vcocal_cmp_code1_mode0, r.code1);
    c.write32(com_.bin_vcocal_cmp_code2_mode0, r.code2);
  }
}

bool EdpPhy::power_on() {
  using namespace dp_phy_pd;
  if (!initialized_) [[unlikely]] return fail(DpPhyError::NotInitialized);
  if (rate_index_ < 0) [[unlikely]] return fail(DpPhyError::BadArgument);
  error_ = DpPhyError::None;
  driver::IRegisterSpace& p = blocks_.dp_phy;
  driver::IRegisterSpace& c = blocks_.pll;
  // Step 2.
  p.write32(dpp::kPdCtl, kPwrdn | kAuxPwrdn | kLane01Pwrdn | kLane23Pwrdn | kPllPwrdn | kDpClampEn);
  p.write32(dpp::kMode, 0xfc);
  if (!c.poll32(com_.cmn_status, 1u << 7, 1u << 7, time_, kCmnTimeoutUs, kCmnPollUs)) [[unlikely]] return fail(DpPhyError::Timeout);
  ldo();
  blocks_.tx0.write32(txr::kLaneMode1, 0x00);
  blocks_.tx1.write32(txr::kLaneMode1, 0x00);
  if (ssc_) ssc();   // step 3
  pll();             // step 4
  // Step 5.
  p.write32(dpp::kTx0Tx1LaneCtl, 0x05);
  p.write32(dpp::kTx2Tx3LaneCtl, 0x05);
  driver::IRegisterSpace* const both[2] = {&blocks_.tx0, &blocks_.tx1};
  for (driver::IRegisterSpace* tx : both) {
    tx->write32(txr::kTransceiverBiasEn, 0x03);
    tx->write32(txr::kClkbufEnable, 0x0f);
    tx->write32(txr::kResetTsyncEn, 0x03);
    tx->write32(txr::kTranDrvrEmpEn, 0x01);
    tx->write32(txr::kTxBand, 0x04);
  }
  // Step 6.
  p.write32(dpp::kVcoDiv, config_.vco_div[static_cast<uint64_t>(rate_index_)]);
  // Step 7.
  for (uint32_t v : kCfgStart) p.write32(dpp::kCfg, v);
  c.write32(com_.resetsm_cntrl, 0x20);
  if (!c.poll32(com_.c_ready_status, 1u << 0, 1u << 0, time_, kTimeoutUs, kPollUs)) [[unlikely]] return fail(DpPhyError::Timeout);
  p.write32(dpp::kCfg, 0x19);
  // Step 8.
  for (driver::IRegisterSpace* tx : both) {
    tx->write32(txr::kHighzDrvrEn, 0x1f);
    tx->write32(txr::kHighzDrvrEn, 0x04);
    tx->write32(txr::kTxPolInv, 0x00);
    tx->write32(txr::kTxDrvLvlOffset, 0x10);
    tx->write32(txr::kResCodeLaneOffsetTx0, 0x11);
    tx->write32(txr::kResCodeLaneOffsetTx1, 0x11);
    tx->write32(txr::kTxEmpPost1Lvl, 0x10);
    tx->write32(txr::kTxDrvLvl, 0x1f);
  }
  // Step 9.
  const LaneSetup& l = lanes_ == 1 ? kLanes1 : lanes_ == 2 ? kLanes2 : kLanes4;
  blocks_.tx0.write32(txr::kHighzDrvrEn, l.drvr0);
  blocks_.tx0.write32(txr::kTransceiverBiasEn, l.bias0);
  blocks_.tx1.write32(txr::kHighzDrvrEn, l.drvr1);
  blocks_.tx1.write32(txr::kTransceiverBiasEn, l.bias1);
  p.write32(dpp::kCfg1, l.cfg1);
  p.write32(dpp::kCfg, 0x18);
  time_.delay_us(kRestartWaitUs);
  p.write32(dpp::kCfg, 0x19);
  if (!p.poll32(dpp::kStatus, 1u << 1, 1u << 1, time_, kTimeoutUs, kPollUs)) [[unlikely]] return fail(DpPhyError::Timeout);
  link_hz_ = uint64_t{rate_khz_} * 1'000;
  pixel_hz_ = uint64_t{rate_khz_} * 10'000 / kPixelDivider[rate_index_];
  powered_ = true;
  return true;
}

// --- levels and power off (steps 10, 11)

bool EdpPhy::set_levels(uint8_t swing, uint8_t pre_emphasis) {
  if (!initialized_) [[unlikely]] return fail(DpPhyError::NotInitialized);
  if (swing > 3 || pre_emphasis > 3 || rate_index_ < 0) [[unlikely]] return fail(DpPhyError::BadArgument);
  const EdpSwingSet& set = edp_ ? *config_.edp_swing : *config_.dp_swing;
  const uint32_t table = rate_khz_ <= kHbr ? 0 : 1;
  const uint8_t v = set.swing[table]->level[swing][pre_emphasis];
  const uint8_t e = set.pre_emphasis[table]->level[swing][pre_emphasis];
  if (v == kDpPhyUnsupported || e == kDpPhyUnsupported) [[unlikely]] return fail(DpPhyError::Unsupported);
  ldo();
  blocks_.tx0.write32(txr::kTxDrvLvl, v);
  blocks_.tx0.write32(txr::kTxEmpPost1Lvl, e);
  blocks_.tx1.write32(txr::kTxDrvLvl, v);
  blocks_.tx1.write32(txr::kTxEmpPost1Lvl, e);
  return true;
}

void EdpPhy::power_off() {
  blocks_.dp_phy.write32(dpp::kPdCtl, dp_phy_pd::kPsrPwrdn);
  powered_ = false;
}

}  // namespace hardware::qcom_display
