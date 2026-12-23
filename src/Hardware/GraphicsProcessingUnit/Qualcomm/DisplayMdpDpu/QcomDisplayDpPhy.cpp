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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpPhyData.hpp"

namespace hardware::qcom_display {

namespace {

using driver::PlatformReference;
using driver::PlatformReferenceKind;
using driver::ResourceStatus;
namespace data = dp_phy_data;
namespace com = dp_phy_data::qmp_dp_com;
namespace phy = dp_phy_data::qmp_dp_phy;

constexpr uint32_t kRates[4] = {162'000, 270'000, 540'000, 810'000};
// Pixel source divider of the link rate per rate (15.8 step 7).
constexpr uint32_t kPixelDivider[4] = {2, 2, 4, 6};
constexpr uint8_t kVcoDivV3[4] = {1, 1, 2, 0};
constexpr uint8_t kVcoDivV8[4] = {4, 2, 4, 3};
constexpr uint32_t kAuxInterruptMaskAll = 0x1f;   // STOP_ERR .. REQ_ERR
constexpr uint8_t kAuxCfgV3[10] = {0x00, 0x13, 0x24, 0x00, 0x0a, 0x26, 0x0a, 0x03, 0xbb, 0x03};
constexpr uint8_t kAuxCfgV4[10] = {0x00, 0x13, 0xa4, 0x00, 0x0a, 0x26, 0x0a, 0x03, 0xb7, 0x03};
constexpr uint32_t kResetOvrdAll = com::kResetOvrdCtrlSwDpphyReset | com::kResetOvrdCtrlSwDpphyResetMux | com::kResetOvrdCtrlSwUsb3phyReset |
                                   com::kResetOvrdCtrlSwUsb3phyResetMux | com::kResetOvrdCtrlSwUsb4phyReset | com::kResetOvrdCtrlSwUsb4phyResetMux;

constexpr uint32_t kCfgStart[4] = {0x01, 0x05, 0x01, 0x09};

bool tolerated(ResourceStatus s) { return s == ResourceStatus::Ok || s == ResourceStatus::Unsupported; }

}  // namespace

int32_t dp_phy_rate_index(uint32_t rate_khz) {
  for (int32_t i = 0; i < 4; ++i)
    if (kRates[i] == rate_khz) return i;
  return -1;
}

DpPhyError dp_phy_resources_on(driver::IResourceControl& resources, const driver::PlatformDevice& device, bool resets, uint32_t* supplies,
                               uint32_t* clocks) {
  *supplies = 0;
  *clocks = 0;
  const ArrayView<const PlatformReference> refs = device.reference_view();
  for (uint32_t i = 0; i < refs.size(); ++i) {
    if (refs[i].kind != PlatformReferenceKind::Supply) continue;
    const ResourceStatus s = resources.supply_enable(device, refs[i].name);
    if (s == ResourceStatus::Unsupported) continue;   // a fixed supply: on as the platform keeps it
    if (s != ResourceStatus::Ok) [[unlikely]] {
      dp_phy_resources_off(resources, device, false, supplies, clocks);
      return DpPhyError::Resource;
    }
    *supplies |= 1u << i;
  }
  if (resets) {
    for (const PlatformReference& r : refs) {
      if (r.kind != PlatformReferenceKind::Reset) continue;
      if (!tolerated(resources.reset_assert(device, r.name))) [[unlikely]] {
        dp_phy_resources_off(resources, device, false, supplies, clocks);
        return DpPhyError::Resource;
      }
    }
    for (const PlatformReference& r : refs) {
      if (r.kind != PlatformReferenceKind::Reset) continue;
      if (!tolerated(resources.reset_release(device, r.name))) [[unlikely]] {
        dp_phy_resources_off(resources, device, false, supplies, clocks);
        return DpPhyError::Resource;
      }
    }
  }
  for (uint32_t i = 0; i < refs.size(); ++i) {
    if (refs[i].kind != PlatformReferenceKind::Clock) continue;
    if (resources.clock_enable(device, refs[i].name) != ResourceStatus::Ok) [[unlikely]] {
      dp_phy_resources_off(resources, device, resets, supplies, clocks);
      return DpPhyError::Resource;
    }
    *clocks |= 1u << i;
  }
  return DpPhyError::None;
}

void dp_phy_resources_off(driver::IResourceControl& resources, const driver::PlatformDevice& device, bool resets, uint32_t* supplies,
                          uint32_t* clocks) {
  const ArrayView<const PlatformReference> refs = device.reference_view();
  if (resets) {
    for (const PlatformReference& r : refs)
      if (r.kind == PlatformReferenceKind::Reset) (void)resources.reset_assert(device, r.name);
  }
  for (uint32_t i = 0; i < refs.size(); ++i)
    if (*clocks & (1u << i)) (void)resources.clock_disable(device, refs[i].name);
  for (uint32_t i = 0; i < refs.size(); ++i)
    if (*supplies & (1u << i)) (void)resources.supply_disable(device, refs[i].name);
  *supplies = 0;
  *clocks = 0;
}

const QmpComboConfig* find_qmp_combo_config(StringView compatible) {
  if (compatible.empty()) [[unlikely]] return nullptr;
  for (const QmpComboConfig& c : data::kQmpComboConfigs)
    if (compatible.equals(StringView(c.compatible))) return &c;
  return nullptr;
}

uint64_t QmpDpPhyWindows::region_bytes(const QmpDpOffsets& o) {
  uint64_t end = o.com + kComBytes;
  const uint64_t ends[] = {uint64_t{o.serdes} + kSerdesBytes, uint64_t{o.dp_tx[0]} + kTxBytes, uint64_t{o.dp_tx[1]} + kTxBytes,
                           uint64_t{o.dp_phy} + kDpPhyBytes};
  for (uint64_t e : ends) end = e > end ? e : end;
  return end;
}

QmpDpPhyWindows::QmpDpPhyWindows(driver::IRegisterSpace& region, const QmpDpOffsets& o)
    : dp_com_(region, o.com, kComBytes), serdes_(region, o.serdes, kSerdesBytes), tx_a_(region, o.dp_tx[0], kTxBytes),
      tx_b_(region, o.dp_tx[1], kTxBytes), dp_phy_(region, o.dp_phy, kDpPhyBytes) {}

// --- init (DpPhy 6.3, 15.8 step 1)

DpPhyError QmpDpPhy::init(const QmpDpPhyOptions& options) {
  if (initialized_) exit();
  error_ = DpPhyError::None;
  if (config_.layout->has_aon_toggle && blocks_.pcs_aon == nullptr) [[unlikely]] return error_ = DpPhyError::BadArgument;
  if (const DpPhyError e = dp_phy_resources_on(resources_, device_, true, &supplies_on_, &clocks_on_); e != DpPhyError::None) [[unlikely]]
    return error_ = e;
  reversed_ = options.reversed;
  com_init(options);
  aux_init();
  initialized_ = true;
  return DpPhyError::None;
}

void QmpDpPhy::com_init(const QmpDpPhyOptions& options) {
  driver::IRegisterSpace& c = blocks_.dp_com;
  c.set_bits32(com::kPowerDownCtrl, com::kPowerDownCtrlSwPwrdn);
  c.set_bits32(com::kResetOvrdCtrl, kResetOvrdAll);
  if (config_.layout->has_aon_toggle) blocks_.pcs_aon->clear_bits32(config_.layout->dp_aon_toggle_enable, 1u << 0);
  c.write32(com::kTypecCtrl, com::kTypecCtrlSwPortselectMux | (options.reversed ? com::kTypecCtrlSwPortselectVal : 0u) |
                                 (options.invert_cc_polarity ? com::kTypecCtrlInvertCcPolarity : 0u));
  c.write32(com::kPhyModeCtrl, com::kPhyModeCtrlDpMode | (options.usb_active ? com::kPhyModeCtrlUsb3Mode : 0u));
  uint32_t release = com::kResetOvrdCtrlSwDpphyReset | com::kResetOvrdCtrlSwDpphyResetMux;
  if (options.usb_active) release |= com::kResetOvrdCtrlSwUsb3phyReset | com::kResetOvrdCtrlSwUsb3phyResetMux;
  c.clear_bits32(com::kResetOvrdCtrl, release);
  c.clear_bits32(com::kSwiCtrl, 0x03);
  c.clear_bits32(com::kSwReset, com::kSwResetSwReset);
}

void QmpDpPhy::aux_init() {
  using namespace dp_phy_pd;
  driver::IRegisterSpace& p = blocks_.dp_phy;
  driver::IRegisterSpace& s = blocks_.serdes;
  const uint32_t bias = config_.layout->bias_en_clkbuflr_en;
  uint8_t cfg[10];
  uint32_t mask_offset = data::qmp_dp_phy_v4::kAuxInterruptMask;
  if (config_.aux_init == QmpAuxInit::V3) {
    p.write32(phy::kPdCtl, kPwrdn | kAuxPwrdn | kPllPwrdn | kDpClampEn);
    s.write32(bias, 0x1b);   // BIAS_EN | BIAS_EN_MUX | CLKBUF_L_EN | EN_SYSCLK_TX_SEL
    p.write32(phy::kPdCtl, kPsrPwrdn);
    p.write32(phy::kPdCtl, kPwrdn | kAuxPwrdn | kLane01Pwrdn | kLane23Pwrdn | kPllPwrdn | kDpClampEn);
    s.write32(bias, 0x3f);
    for (uint32_t i = 0; i < 10; ++i) cfg[i] = kAuxCfgV3[i];
    mask_offset = data::qmp_dp_phy_v3::kAuxInterruptMask;
  } else {
    p.write32(phy::kPdCtl, kPwrdn | kPsrPwrdn | kAuxPwrdn | kPllPwrdn | kDpClampEn);
    s.write32(bias, config_.aux_init == QmpAuxInit::V8 ? 0x1c : 0x17);
    for (uint32_t i = 0; i < 10; ++i) cfg[i] = kAuxCfgV4[i];
    if (config_.aux_init == QmpAuxInit::V8) cfg[2] = 0x06;
  }
  for (uint32_t i = 0; i < 10; ++i) p.write32(phy::kAuxCfgBase + 4 * i, cfg[i]);
  p.write32(mask_offset, kAuxInterruptMaskAll);
  aux_cfg1_index_ = 0;   // AUX_CFG1 = 0x13, the first value of the step 9 cycle
}

void QmpDpPhy::exit() {
  if (powered_) power_off();
  dp_phy_resources_off(resources_, device_, true, &supplies_on_, &clocks_on_);
  initialized_ = false;
}

// --- configure / power on (15.8 steps 2 to 8)

bool QmpDpPhy::configure(const DpPhyLink& link) {
  const int32_t index = dp_phy_rate_index(link.rate_khz);
  if (index < 0 || (link.lanes != 1 && link.lanes != 2 && link.lanes != 4)) [[unlikely]] return fail(DpPhyError::BadArgument);
  lanes_ = link.lanes;
  rate_index_ = static_cast<int8_t>(index);
  rate_khz_ = link.rate_khz;
  return true;
}

void QmpDpPhy::write_table(driver::IRegisterSpace& block, ArrayView<const DpPhyInitEntry> table) {
  for (const DpPhyInitEntry& e : table) block.write32(e.offset, e.value);
}

void QmpDpPhy::write_tx_table(ArrayView<const DpPhyInitEntry> table) {
  for (const DpPhyInitEntry& e : table) {
    if (e.lanes & 1u) blocks_.tx_a.write32(e.offset, e.value);
    if (e.lanes & 2u) blocks_.tx_b.write32(e.offset, e.value);
  }
}

void QmpDpPhy::both_tx(uint32_t offset, uint32_t value) {
  blocks_.tx_a.write32(offset, value);
  blocks_.tx_b.write32(offset, value);
}

bool QmpDpPhy::poll(driver::IRegisterSpace& block, uint32_t offset, uint32_t bit) {
  return block.poll32(offset, bit, bit, time_, kTimeoutUs, kPollUs);
}

bool QmpDpPhy::power_on() {
  if (!initialized_) [[unlikely]] return fail(DpPhyError::NotInitialized);
  if (rate_index_ < 0) [[unlikely]] return fail(DpPhyError::BadArgument);
  error_ = DpPhyError::None;
  write_table(blocks_.serdes, config_.serdes);
  write_table(blocks_.serdes, config_.rate_serdes[rate_index_]);
  write_tx_table(config_.tx);
  if (const DpPhyError e = configure_tx(); e != DpPhyError::None) [[unlikely]] return fail(e);
  const DpPhyError e = config_.configure_phy == QmpConfigurePhy::V3 ? configure_phy_v3() : configure_phy_v4();
  if (e != DpPhyError::None) [[unlikely]] return fail(e);
  powered_ = true;
  return true;
}

DpPhyError QmpDpPhy::swing() {
  const uint32_t table = rate_khz_ <= 270'000 ? 0 : 1;
  const uint8_t v = config_.swing[table]->level[swing_][pre_emphasis_];
  const uint8_t p = config_.pre_emphasis[table]->level[swing_][pre_emphasis_];
  if (v == kDpPhyUnsupported && p == kDpPhyUnsupported) [[unlikely]] return DpPhyError::Unsupported;
  const QmpDpLayout& l = *config_.layout;
  blocks_.tx_a.write32(l.tx_drv_lvl, v | kDpPhyTxLevelMuxEn);
  blocks_.tx_a.write32(l.tx_emp_post1_lvl, p | kDpPhyTxLevelMuxEn);
  blocks_.tx_b.write32(l.tx_drv_lvl, v | kDpPhyTxLevelMuxEn);
  blocks_.tx_b.write32(l.tx_emp_post1_lvl, p | kDpPhyTxLevelMuxEn);
  return DpPhyError::None;
}

DpPhyError QmpDpPhy::configure_tx() {
  const QmpDpLayout& l = *config_.layout;
  if (config_.configure_tx == QmpConfigureTx::V3) {
    if (const DpPhyError e = swing(); e != DpPhyError::None) [[unlikely]] return e;
    const uint32_t bias = lanes_ == 1 ? 0x3e : 0x3f, driver = lanes_ == 1 ? 0x13 : 0x10;
    both_tx(l.tx_highz_drvr_en, driver);
    both_tx(l.tx_transceiver_bias_en, bias);
    return DpPhyError::None;
  }
  both_tx(l.tx_drv_lvl, 0x27);
  both_tx(l.tx_emp_post1_lvl, 0x20);
  return swing();
}

void QmpDpPhy::mode() {
  using namespace dp_phy_pd;
  uint32_t pd = kPwrdn | kAuxPwrdn | kPllPwrdn | kDpClampEn;
  if (lanes_ == 4 || reversed_) pd |= kLane01Pwrdn;
  if (lanes_ == 4 || !reversed_) pd |= kLane23Pwrdn;
  blocks_.dp_phy.write32(phy::kPdCtl, pd);
  blocks_.dp_phy.write32(phy::kMode, reversed_ ? 0x4c : 0x5c);
}

void QmpDpPhy::clocks() {
  driver::IRegisterSpace& p = blocks_.dp_phy;
  const bool v8 = config_.clocks == QmpDpClocks::V8;
  p.write32(config_.layout->dp_phy_vco_div, v8 ? kVcoDivV8[rate_index_] : kVcoDivV3[rate_index_]);
  if (v8) {
    namespace v8r = dp_phy_data::qmp_dp_phy_v8;
    p.write32(phy::kCfg, 0x09);
    p.write32(v8r::kAuxlessSetupCyc, 0x04);
    p.write32(v8r::kAuxlessSilenceCyc, 0x08);   // the same offset as AUXLESS_SETUP_CYC in the header (DpPhy 6.2)
    p.write32(v8r::kLfpsCyc, 0x08);
    p.write32(v8r::kLfpsPeriod, 0x11);
    p.write32(v8r::kTsyncOvrd, 0x3e);
    p.write32(v8r::kTx2Tx3LaneCtl, 0x05);
    p.write32(v8r::kTx0Tx1LaneCtl, 0x05);
    p.write32(v8r::kAuxlessCfg1, 0x01);
    p.write32(v8r::kLfpsPeriod, 0x11);
    p.write32(v8r::kLn0DrvLvl, 0x1f);
    p.write32(v8r::kLn1DrvLvl, 0x1f);
  }
  link_hz_ = uint64_t{rate_khz_} * 1'000;                                  // the link rate in Mb/s * 100000: rate / 10
  pixel_hz_ = uint64_t{rate_khz_} * 10'000 / kPixelDivider[rate_index_];   // the bit rate / divider
}

DpPhyError QmpDpPhy::configure_phy_v3() {
  namespace v3 = dp_phy_data::qmp_dp_phy_v3;
  driver::IRegisterSpace& p = blocks_.dp_phy;
  const QmpDpLayout& l = *config_.layout;
  mode();
  p.write32(v3::kTx0Tx1LaneCtl, 0x05);
  p.write32(v3::kTx2Tx3LaneCtl, 0x05);
  clocks();
  p.write32(phy::kAuxCfgBase + 4 * 2, 0x04);
  for (uint32_t v : kCfgStart) p.write32(phy::kCfg, v);
  blocks_.serdes.write32(l.resetsm_cntrl, 0x20);
  if (!poll(blocks_.serdes, l.c_ready_status, 1u << 0)) [[unlikely]] return DpPhyError::Timeout;
  p.write32(phy::kCfg, 0x19);
  if (!poll(p, l.dp_phy_status, 1u << 1)) [[unlikely]] return DpPhyError::Timeout;
  p.write32(phy::kCfg, 0x18);
  time_.delay_us(kRestartWaitUs);
  p.write32(phy::kCfg, 0x19);
  if (!poll(p, l.dp_phy_status, 1u << 1)) [[unlikely]] return DpPhyError::Timeout;
  return DpPhyError::None;
}

// V4, V5, V6 and V8 (step 8): the V4 helper, shared, with the V8 tail. The lane controls of the shared part are at the V4 offsets.
DpPhyError QmpDpPhy::configure_phy_v4() {
  namespace v4 = dp_phy_data::qmp_dp_phy_v4;
  driver::IRegisterSpace& p = blocks_.dp_phy;
  const QmpDpLayout& l = *config_.layout;
  const bool v8 = config_.configure_phy == QmpConfigurePhy::V8;
  p.write32(phy::kCfg1, 0x0f);
  mode();
  p.write32(phy::kAuxCfgBase + 4 * 1, 0x13);
  p.write32(phy::kAuxCfgBase + 4 * 2, 0xa4);
  p.write32(v4::kTx0Tx1LaneCtl, 0x05);
  p.write32(v4::kTx2Tx3LaneCtl, 0x05);
  clocks();
  for (uint32_t v : kCfgStart) p.write32(phy::kCfg, v);
  blocks_.serdes.write32(l.resetsm_cntrl, 0x20);
  if (!poll(blocks_.serdes, l.c_ready_status, 1u << 0)) [[unlikely]] return DpPhyError::Timeout;
  if (!poll(blocks_.serdes, l.cmn_status, 1u << 0)) [[unlikely]] return DpPhyError::Timeout;
  if (!poll(blocks_.serdes, l.cmn_status, 1u << 1)) [[unlikely]] return DpPhyError::Timeout;
  p.write32(phy::kCfg, 0x19);
  if (!poll(p, l.dp_phy_status, 1u << 0)) [[unlikely]] return DpPhyError::Timeout;
  if (!poll(p, l.dp_phy_status, 1u << 1)) [[unlikely]] return DpPhyError::Timeout;

  uint32_t bias0 = 0x3f, bias1 = 0x3f, drvr0 = v8 ? 0x34 : 0x10, drvr1 = drvr0;
  if (lanes_ == 1) {
    bias0 = reversed_ ? 0x3e : 0x15;
    bias1 = reversed_ ? 0x15 : 0x3e;
    drvr0 = reversed_ ? 0x13 : 0x10;
    drvr1 = reversed_ ? 0x10 : 0x13;
  } else if (lanes_ == 2) {
    bias0 = reversed_ ? 0x3f : 0x15;
    bias1 = reversed_ ? 0x15 : 0x3f;
    drvr0 = drvr1 = 0x10;
  }
  blocks_.tx_a.write32(l.tx_highz_drvr_en, drvr0);
  blocks_.tx_a.write32(l.tx_transceiver_bias_en, bias0);
  blocks_.tx_b.write32(l.tx_highz_drvr_en, drvr1);
  blocks_.tx_b.write32(l.tx_transceiver_bias_en, bias1);

  if (v8) {
    p.write32(phy::kCfg, 0x08);
    time_.delay_us(100);
    p.write32(phy::kCfg, 0x09);
    time_.delay_us(500);
    if (!poll(p, l.dp_phy_status, 1u << 1)) [[unlikely]] return DpPhyError::Timeout;
    both_tx(l.tx_drv_lvl, 0x00);
    both_tx(l.tx_emp_post1_lvl, 0x2b);
    return DpPhyError::None;
  }
  p.write32(phy::kCfg, 0x18);
  time_.delay_us(kRestartWaitUs);
  p.write32(phy::kCfg, 0x19);
  if (!poll(p, l.dp_phy_status, 1u << 1)) [[unlikely]] return DpPhyError::Timeout;
  if (l.has_tx_pol_inv) both_tx(l.tx_pol_inv, 0x0a);
  both_tx(l.tx_drv_lvl, 0x27);
  both_tx(l.tx_emp_post1_lvl, 0x20);
  return DpPhyError::None;
}

// --- levels, calibration, power off (steps 3, 4, 9, 10)

bool QmpDpPhy::set_levels(uint8_t swing_level, uint8_t pre_emphasis_level) {
  if (!initialized_) [[unlikely]] return fail(DpPhyError::NotInitialized);
  if (swing_level > 3 || pre_emphasis_level > 3 || rate_index_ < 0) [[unlikely]] return fail(DpPhyError::BadArgument);
  const uint8_t old_swing = swing_, old_pre = pre_emphasis_;
  swing_ = swing_level;
  pre_emphasis_ = pre_emphasis_level;
  if (const DpPhyError e = configure_tx(); e != DpPhyError::None) [[unlikely]] {
    swing_ = old_swing;
    pre_emphasis_ = old_pre;
    return fail(e);
  }
  return true;
}

void QmpDpPhy::calibrate_aux() {
  // Only the V3 PHYs have the step 9 recalibration; the others have none, and DpAux gets no calibration for them.
  if (!config_.calibrate || !initialized_) [[unlikely]] return;
  aux_cfg1_index_ = static_cast<uint8_t>((aux_cfg1_index_ + 1) % 3);
  blocks_.dp_phy.write32(phy::kAuxCfgBase + 4 * 1, kAuxCfg1Cycle[aux_cfg1_index_]);
}

void QmpDpPhy::power_off() {
  blocks_.dp_phy.write32(phy::kPdCtl, dp_phy_pd::kPsrPwrdn);
  powered_ = false;
}

}  // namespace hardware::qcom_display
