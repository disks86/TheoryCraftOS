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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiEdpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiPllData.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

namespace {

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
namespace data = hdmi_pll_data;
namespace hpm = hdmi_pll_data::hpm28;

// The companion's 28 nm HPM offsets are the register database's HDMI_8x74 and HDMI_28nm_PHY_PLL blocks.
static_assert(hpm::kHdmiPhyAnaCfg0 == r8x74::kAnaCfg0 && hpm::kHdmiPhyPdCtrl0 == r8x74::kPdCtrl0 && hpm::kHdmiPhyGlbCfg == r8x74::kGlbCfg &&
              hpm::kHdmiPhyBistPatn3 == r8x74::kBistPatn3 && hpm::kHdmiPhyStatus == r8x74::kStatus);
static_assert(hpm::kHdmiUniPllRefclkCfg == uni::kRefclkCfg && hpm::kHdmiUniPllGlbCfg == uni::kGlbCfg && hpm::kHdmiUniPllSdmCfg4 == uni::kSdmCfg4 &&
              hpm::kHdmiUniPllCalCfg11 == uni::kCalCfg11 && hpm::kHdmiUniPllStatus == uni::kStatus);
// 8x74 PHY registers the companion does not list (BIST_CFG1).
constexpr uint32_t kHpmBistCfg1 = hpm::kHdmiPhyBistCfg1;

constexpr uint64_t kMHz = 1'000'000;

}  // namespace

// ---- shared

HdmiPhyError HdmiPhy::resources_on() {
  if (dp_phy_resources_on(resources_, device_, false, &supplies_on_, &clocks_on_) != DpPhyError::None) [[unlikely]]
    return HdmiPhyError::Resource;
  return HdmiPhyError::None;
}

void HdmiPhy::resources_off() { dp_phy_resources_off(resources_, device_, false, &supplies_on_, &clocks_on_); }

// ---- 8x60 (15.7)

HdmiPhyError Hdmi8x60Phy::power_on(uint64_t tmds_hz) {
  if (tmds_hz == 0) [[unlikely]] return HdmiPhyError::BadArgument;
  if (powered_) power_off();
  if (const HdmiPhyError e = resources_on(); e != HdmiPhyError::None) [[unlikely]] return e;
  constexpr uint32_t kAllPowerDown = r8x60::kPhyReg2PdPwrgen | r8x60::kPhyReg2PdPll | r8x60::kPhyReg2PdDrive4 | r8x60::kPhyReg2PdDrive3 |
                                     r8x60::kPhyReg2PdDrive2 | r8x60::kPhyReg2PdDrive1 | r8x60::kPhyReg2PdDeser;
  const uint32_t swing = tmds_hz == 27 * kMHz ? 3 : 4;
  phy_.write32(r8x60::kPhyReg0, (3u << r8x60::kPhyReg0DeserDelCtrlShift) & r8x60::kPhyReg0DeserDelCtrlMask);
  phy_.write32(r8x60::kPhyReg1, ((5u << r8x60::kPhyReg1DtestMuxSelShift) & r8x60::kPhyReg1DtestMuxSelMask) |
                                    ((swing << r8x60::kPhyReg1OutvolSwingCtrlShift) & r8x60::kPhyReg1OutvolSwingCtrlMask));
  phy_.write32(r8x60::kPhyReg2, kAllPowerDown);
  phy_.write32(r8x60::kPhyReg2, kAllPowerDown & ~r8x60::kPhyReg2PdPwrgen);
  phy_.write32(r8x60::kPhyReg2, kAllPowerDown & ~(r8x60::kPhyReg2PdPwrgen | r8x60::kPhyReg2PdPll));
  phy_.write32(r8x60::kPhyReg3, r8x60::kPhyReg3PllEnable);
  phy_.write32(r8x60::kPhyReg9, 0);
  phy_.write32(r8x60::kPhyReg12, r8x60::kPhyReg12RetimingEn | r8x60::kPhyReg12PllLockDetectEn);
  phy_.write32(r8x60::kPhyReg2, r8x60::kPhyReg2PdDeser);
  phy_.write32(r8x60::kPhyReg2, r8x60::kPhyReg2RcvSenseEn | r8x60::kPhyReg2PdDeser);
  for (uint32_t offset = r8x60::kPhyReg4; offset <= r8x60::kPhyReg11; offset += 4) phy_.write32(offset, 0);
  phy_.set_bits32(r8x60::kPhyReg12, r8x60::kPhyReg12ForceLock);
  powered_ = true;
  return HdmiPhyError::None;
}

void Hdmi8x60Phy::power_off() {
  // The software reset pulse in the HDMI core's PHY_CTRL (a *_LOW bit means the reset is active low).
  const bool low = (hdmi_.read32(core::kPhyCtrl) & core::kPhyCtrlSwResetLow) != 0;
  hdmi_.update32(core::kPhyCtrl, core::kPhyCtrlSwReset, low ? 0 : core::kPhyCtrlSwReset);
  time_.delay_us(kResetPulseUs);
  hdmi_.update32(core::kPhyCtrl, core::kPhyCtrlSwReset, low ? core::kPhyCtrlSwReset : 0);
  constexpr uint32_t kDrivesDeser = r8x60::kPhyReg2PdDrive4 | r8x60::kPhyReg2PdDrive3 | r8x60::kPhyReg2PdDrive2 | r8x60::kPhyReg2PdDrive1 |
                                    r8x60::kPhyReg2PdDeser;
  phy_.write32(r8x60::kPhyReg2, kDrivesDeser);
  time_.delay_us(kPowerDownWaitUs);
  phy_.write32(r8x60::kPhyReg3, 0);
  phy_.write32(r8x60::kPhyReg2, r8x60::kPhyReg2RcvSenseEn | r8x60::kPhyReg2PdPwrgen | r8x60::kPhyReg2PdPll | kDrivesDeser);
  resources_off();
  powered_ = false;
}

// ---- 8960 (15.7, HdmiPll section 1)

int32_t hdmi_8960_pll_entry(uint64_t tmds_hz) {
  if (tmds_hz == 0) [[unlikely]] return -1;
  constexpr int32_t kCount = static_cast<int32_t>(sizeof(data::kPll8960Rates) / sizeof(data::kPll8960Rates[0]));
  // The table runs from the highest rate down: the last entry not below the request is the smallest such rate.
  int32_t chosen = 0;
  for (int32_t i = 0; i < kCount; ++i) chosen = data::kPll8960Rates[i].rate_hz >= tmds_hz ? i : chosen;
  return chosen;
}

bool Hdmi8960Phy::rate_supported(uint64_t tmds_hz) const {
  const int32_t index = hdmi_8960_pll_entry(tmds_hz);
  if (index < 0) [[unlikely]] return false;
  const uint64_t rate = data::kPll8960Rates[index].rate_hz;
  const uint64_t distance = rate > tmds_hz ? rate - tmds_hz : tmds_hz - rate;
  return distance * 1000 <= tmds_hz * kHdmiRateTolerancePerMille;
}

HdmiPhyError Hdmi8960Phy::pll_set_rate(uint64_t tmds_hz) {
  const int32_t index = hdmi_8960_pll_entry(tmds_hz);
  if (index < 0) [[unlikely]] return HdmiPhyError::BadArgument;
  const data::Pll8960Rate& entry = data::kPll8960Rates[index];
  for (uint32_t i = 0; i < entry.count; ++i) {
    const data::Pll8960Write& w = data::kPll8960Writes[entry.first + i];
    pll_.write32(w.offset, w.value);
  }
  rate_hz_ = entry.rate_hz;
  return HdmiPhyError::None;
}

void Hdmi8960Phy::pulse_lockdet() {
  pll_.write32(p8960::kLockdetCfg2, 0x8d);
  time_.delay_us(kLockdetPulseUs);
  pll_.write32(p8960::kLockdetCfg2, 0x0d);
}

HdmiPhyError Hdmi8960Phy::pll_enable() {
  if (rate_hz_ == 0) [[unlikely]] return HdmiPhyError::NotReady;
  // Step 1: the lock detector.
  pll_.write32(p8960::kLockdetCfg2, 0x8d);
  pll_.write32(p8960::kLockdetCfg0, 0x10);
  pll_.write32(p8960::kLockdetCfg1, 0x1a);
  time_.delay_us(kLockdetPulseUs);
  pll_.write32(p8960::kLockdetCfg2, 0x0d);
  // Step 2: the PHY software reset pulse, the PHY powered with its PLL power-down released.
  phy_.set_bits32(r8960::kPhyReg12, r8960::kPhyReg12SwReset);
  time_.delay_us(kResetPulseUs);
  phy_.clear_bits32(r8960::kPhyReg12, r8960::kPhyReg12SwReset);
  phy_.write32(r8960::kPhyReg2, 0x3f);
  phy_.set_bits32(r8960::kPhyReg12, r8960::kPhyReg12PwrdnB);
  time_.delay_us(kPwrdnWaitUs);
  // Step 3.
  pll_.update32(p8960::kPwrdnB, p8960::kPwrdnBPllPwrdnB | p8960::kPwrdnBPdPll, p8960::kPwrdnBPllPwrdnB);
  phy_.write32(r8960::kPhyReg2, 0x80);
  io_store_barrier();
  pll_on_ = true;
  // Step 4: up to 1000 reads 1 µs apart, then a lock-detector pulse and 350 µs before the next round; ten retries.
  for (uint32_t attempt = 0; attempt <= kLockRetries; ++attempt) {
    for (uint32_t i = 0; i < kLockPolls; ++i) {
      if (pll_.read32(p8960::kStatus0) & p8960::kStatus0PllLock) return HdmiPhyError::None;
      time_.delay_us(kLockPollUs);
    }
    if (attempt == kLockRetries) break;
    pulse_lockdet();
    time_.delay_us(kRetryWaitUs);
  }
  pll_disable();
  return HdmiPhyError::Timeout;
}

void Hdmi8960Phy::pll_disable() {
  // Step 5 with the evident intent of the document (the inverse of step 3): PHY PWRDN_B off, PD_PLL on, PLL_PWRDN_B off.
  phy_.clear_bits32(r8960::kPhyReg12, r8960::kPhyReg12PwrdnB);
  pll_.update32(p8960::kPwrdnB, p8960::kPwrdnBPllPwrdnB | p8960::kPwrdnBPdPll, p8960::kPwrdnBPdPll);
  pll_on_ = false;
}

void Hdmi8960Phy::phy_power_up() {
  phy_.write32(r8960::kPhyReg2, 0);
  phy_.write32(r8960::kPhyReg0, 0x1b);
  phy_.write32(r8960::kPhyReg1, 0xf2);
  for (uint32_t offset = r8960::kPhyReg4; offset <= r8960::kPhyReg11; offset += 4) phy_.write32(offset, 0);
  phy_.write32(r8960::kPhyReg3, 0x20);
}

void Hdmi8960Phy::phy_power_down() { phy_.write32(r8960::kPhyReg2, 0x7f); }

HdmiPhyError Hdmi8960Phy::power_on(uint64_t tmds_hz) {
  if (tmds_hz == 0) [[unlikely]] return HdmiPhyError::BadArgument;
  if (powered_) power_off();
  if (const HdmiPhyError e = resources_on(); e != HdmiPhyError::None) [[unlikely]] return e;
  HdmiPhyError e = pll_set_rate(tmds_hz);
  if (e == HdmiPhyError::None) e = pll_enable();
  if (e != HdmiPhyError::None) [[unlikely]] {
    phy_power_down();
    resources_off();
    return e;
  }
  phy_power_up();
  powered_ = true;
  return HdmiPhyError::None;
}

void Hdmi8960Phy::power_off() {
  if (pll_on_) pll_disable();
  phy_power_down();
  resources_off();
  powered_ = false;
}

// ---- 8x74, 28 nm HPM (15.7, HdmiPll section 2)

bool hdmi_hpm_rate(uint64_t pixel_hz, HdmiHpmRate* out) {
  if (out == nullptr || pixel_hz == 0 || pixel_hz > kHdmiHpmVcoMaxHz) [[unlikely]] return false;
  constexpr uint8_t kDividers[4] = {1, 2, 4, 6};
  for (uint8_t code = 0; code < 4; ++code) {
    const uint64_t vco = pixel_hz * 5 * kDividers[code];
    if (vco >= kHdmiHpmVcoMinHz && vco <= kHdmiHpmVcoMaxHz) {
      *out = HdmiHpmRate{vco, kDividers[code], code};
      return true;
    }
  }
  return false;
}

bool Hdmi8x74Phy::rate_supported(uint64_t tmds_hz) const {
  HdmiHpmRate rate;
  return hdmi_hpm_rate(tmds_hz, &rate);
}

HdmiHpmSdm hdmi_hpm_sdm(uint64_t vco_hz) {
  constexpr uint64_t kTen7 = 10'000'000;
  HdmiHpmSdm sdm{};
  const uint64_t dc_offset = vco_hz / kHdmiHpmFrefHz - 1;
  const uint64_t fb = vco_hz * kTen7 / kHdmiHpmFrefHz;
  sdm.dc_offset = static_cast<uint32_t>(dc_offset);
  sdm.seed = static_cast<uint32_t>(((fb - dc_offset * kTen7 - kTen7) * 65536 * 10 + 5) / 100'000'000);
  return sdm;
}

uint64_t hdmi_hpm_vco_from_registers(uint32_t cal_cfg10, uint32_t cal_cfg11, uint32_t sdm_cfg3) {
  const uint64_t mhz = ((cal_cfg11 & 0xff) << 8) | (cal_cfg10 & 0xff);
  switch (mhz) {
    case 742: return 742'500'000;
    case 810: return (sdm_cfg3 & 0xff) == 0x18 ? 810'000'000 : 810'900'000;
    case 1342: return 1'342'500'000;
    default: return mhz * kMHz;
  }
}

void Hdmi8x74Phy::phy_power_up() {
  phy_.write32(r8x74::kAnaCfg0, 0x1b);
  phy_.write32(r8x74::kAnaCfg1, 0xf2);
  phy_.write32(r8x74::kBistCfg0, 0);
  phy_.write32(r8x74::kBistPatn0, 0);
  phy_.write32(r8x74::kBistPatn1, 0);
  phy_.write32(r8x74::kBistPatn2, 0);
  phy_.write32(r8x74::kBistPatn3, 0);
  phy_.write32(r8x74::kPdCtrl1, 0x20);
}

void Hdmi8x74Phy::phy_power_down() { phy_.write32(r8x74::kPdCtrl0, 0x7f); }

bool Hdmi8x74Phy::fixed_list(uint64_t vco_hz) {
  for (const data::Hpm28Vco& entry : data::kHpm28Vcos) {
    if (entry.vco_hz != vco_hz) continue;
    for (uint32_t i = 0; i < entry.count; ++i) {
      const data::Hpm28Step& s = data::kHpm28Steps[entry.first + i];
      if (s.target == data::Hpm28Target::Wait) {
        time_.delay_us(s.value);
      } else {
        (s.target == data::Hpm28Target::Phy ? phy_ : pll_).write32(s.offset, s.value);
      }
    }
    return true;
  }
  return false;
}

void Hdmi8x74Phy::calculator(uint64_t vco_hz) {
  const HdmiHpmSdm sdm = hdmi_hpm_sdm(vco_hz);
  pll_.write32(uni::kRefclkCfg, 0x01);
  pll_.write32(uni::kChgpumpCfg, 0x02);
  pll_.write32(uni::kVcolpfCfg, 0x19);
  pll_.write32(uni::kVregCfg, 0x04);
  pll_.write32(uni::kPwrgenCfg, 0x00);
  pll_.write32(uni::kPostdiv2Cfg, 0x00);
  pll_.write32(uni::kPostdiv3Cfg, 0x00);
  pll_.write32(uni::kLpfrCfg, 0x0e);
  pll_.write32(uni::kLpfc1Cfg, 0x20);
  pll_.write32(uni::kLpfc2Cfg, 0x0d);
  pll_.write32(uni::kSdmCfg0, 0x00);
  pll_.write32(uni::kSdmCfg1, (64 + sdm.dc_offset) & 0xff);
  pll_.write32(uni::kSdmCfg2, sdm.seed & 0xff);
  pll_.write32(uni::kSdmCfg3, (sdm.seed >> 8) & 0xff);
  pll_.write32(uni::kSdmCfg4, (sdm.seed >> 16) & 0xff);
  pll_.write32(uni::kSscCfg0, static_cast<uint32_t>(128 + (kHdmiHpmFrefHz / 2 - kMHz) / kMHz));
  pll_.write32(uni::kSscCfg1, 0);
  pll_.write32(uni::kSscCfg2, 0);
  pll_.write32(uni::kSscCfg3, 32);
  pll_.write32(uni::kLkdetCfg0, 0x10);
  pll_.write32(uni::kLkdetCfg1, 0x1a);
  pll_.write32(uni::kLkdetCfg2, 0x05);
  constexpr uint32_t kCal[6] = {0x0a, 0x04, 0x01, 0, 0, 0};
  for (uint32_t i = 0; i < 6; ++i) pll_.write32(uni::kCalCfg0 + 4 * i, kCal[i]);
  constexpr uint64_t kCalBase = uint64_t{270} * 95 * 10000 / 6;
  pll_.write32(uni::kCalCfg6, static_cast<uint32_t>((kCalBase + 500'000) / kMHz) & 0xff);
  pll_.write32(uni::kCalCfg7, static_cast<uint32_t>(((kCalBase - kMHz) / kMHz) >> 8) & 0xff);
  pll_.write32(uni::kCalCfg8, 96);   // 19.2 * 5
  pll_.write32(uni::kCalCfg9, 0);
  const uint32_t mhz = static_cast<uint32_t>(vco_hz / kMHz);
  pll_.write32(uni::kCalCfg10, mhz & 0xff);
  pll_.write32(uni::kCalCfg11, (mhz >> 8) & 0xff);
}

void Hdmi8x74Phy::common_tail(uint64_t vco_hz) {
  phy_.write32(r8x74::kPdCtrl0, 0x1f);
  time_.delay_us(kTailWaitUs);
  pll_.write32(uni::kGlbCfg, 0x0f);
  phy_.write32(r8x74::kPdCtrl1, 0x00);
  phy_.write32(r8x74::kAnaCfg2, 0x10);
  phy_.write32(r8x74::kAnaCfg0, 0xdb);
  phy_.write32(r8x74::kAnaCfg1, 0x43);
  const bool low = vco_hz < 825 * kMHz, high = vco_hz >= 1'342'500'000;
  phy_.write32(r8x74::kAnaCfg2, low ? 0x01 : high ? 0x06 : 0x05);
  phy_.write32(r8x74::kAnaCfg3, low ? 0x00 : 0x03);
  pll_.write32(uni::kVregCfg, 0x04);
  phy_.write32(r8x74::kDccCfg0, 0xd0);
  phy_.write32(r8x74::kDccCfg1, 0x1a);
  phy_.write32(r8x74::kTxcalCfg0, 0x00);
  phy_.write32(r8x74::kTxcalCfg1, 0x00);
  phy_.write32(r8x74::kTxcalCfg2, low ? 0x01 : 0x00);
  phy_.write32(r8x74::kTxcalCfg3, 0x05);
  phy_.write32(r8x74::kBistPatn0, 0x62);
  phy_.write32(r8x74::kBistPatn1, 0x03);
  phy_.write32(r8x74::kBistPatn2, 0x69);
  phy_.write32(r8x74::kBistPatn3, 0x02);
  time_.delay_us(kBistWaitUs);
  phy_.write32(kHpmBistCfg1, 0x00);
  phy_.write32(r8x74::kBistCfg0, 0x00);
}

HdmiPhyError Hdmi8x74Phy::pll_set_rate(const HdmiHpmRate& rate) {
  const bool divider_ok = (rate.post_div == 1 && rate.post_div_code == 0) | (rate.post_div == 2 && rate.post_div_code == 1) |
                          (rate.post_div == 4 && rate.post_div_code == 2) | (rate.post_div == 6 && rate.post_div_code == 3);
  if (!divider_ok || rate.vco_hz < kHdmiHpmVcoMinHz || rate.vco_hz > kHdmiHpmVcoMaxHz) [[unlikely]] return HdmiPhyError::BadArgument;
  const bool was_on = pll_on_;
  if (was_on) pll_disable();
  if (!fixed_list(rate.vco_hz)) {
    phy_.write32(r8x74::kGlbCfg, 0x81);
    calculator(rate.vco_hz);
    common_tail(rate.vco_hz);
  }
  pll_.update32(uni::kPostdiv1Cfg, 0x3, rate.post_div_code);
  vco_hz_ = rate.vco_hz;
  if (was_on) return pll_enable();
  return HdmiPhyError::None;
}

bool Hdmi8x74Phy::poll(driver::IRegisterSpace& regs, uint32_t offset) {
  for (uint32_t i = 0; i <= kLockPolls; ++i) {
    if (regs.read32(offset) & 1u) return true;
    if (i < kLockPolls) time_.delay_us(kLockPollUs);
  }
  return false;
}

HdmiPhyError Hdmi8x74Phy::pll_enable() {
  if (vco_hz_ == 0) [[unlikely]] return HdmiPhyError::NotReady;
  phy_.write32(r8x74::kGlbCfg, 0x81);
  phy_.write32(r8x74::kPdCtrl0, 0x00);
  time_.delay_us(kStepWaitUs);
  pll_.write32(uni::kGlbCfg, 0x01);
  time_.delay_us(kGlbWaitUs);
  pll_.write32(uni::kGlbCfg, 0x03);
  time_.delay_us(kStepWaitUs);
  pll_.write32(uni::kGlbCfg, 0x0f);
  time_.delay_us(kStepWaitUs);
  pll_on_ = true;
  if (!poll(pll_, uni::kStatus)) [[unlikely]] {
    pll_disable();
    return HdmiPhyError::Timeout;
  }
  time_.delay_us(kStepWaitUs);
  if (!poll(phy_, r8x74::kStatus)) [[unlikely]] {
    pll_disable();
    return HdmiPhyError::Timeout;
  }
  return HdmiPhyError::None;
}

void Hdmi8x74Phy::pll_disable() {
  pll_.write32(uni::kGlbCfg, 0);
  time_.delay_us(kGlbWaitUs);
  phy_.write32(r8x74::kGlbCfg, 0);
  pll_on_ = false;
}

uint64_t Hdmi8x74Phy::read_vco_hz() {
  return hdmi_hpm_vco_from_registers(pll_.read32(uni::kCalCfg10), pll_.read32(uni::kCalCfg11), pll_.read32(uni::kSdmCfg3));
}

HdmiPhyError Hdmi8x74Phy::power_on(uint64_t tmds_hz) {
  HdmiHpmRate rate{};
  if (!hdmi_hpm_rate(tmds_hz, &rate)) [[unlikely]] return HdmiPhyError::BadArgument;
  if (powered_) power_off();
  if (const HdmiPhyError e = resources_on(); e != HdmiPhyError::None) [[unlikely]] return e;
  phy_power_up();
  HdmiPhyError e = pll_set_rate(rate);
  if (e == HdmiPhyError::None) e = pll_enable();
  if (e != HdmiPhyError::None) [[unlikely]] {
    if (pll_on_) pll_disable();
    phy_power_down();
    resources_off();
    return e;
  }
  powered_ = true;
  return HdmiPhyError::None;
}

void Hdmi8x74Phy::power_off() {
  if (pll_on_) pll_disable();
  phy_power_down();
  resources_off();
  powered_ = false;
}

// ---- 8996 (Algorithms 3)

bool hdmi_8996_pll(uint64_t pixel_hz, HdmiQmpPll* out) {
  // Above 6 GHz of bit clock no ratio reaches the VCO range; the bound also keeps the products below in 64 bits.
  if (out == nullptr || pixel_hz == 0 || pixel_hz > 1'200'000'000) [[unlikely]] return false;
  constexpr uint32_t kRatios[15] = {2, 3, 4, 5, 6, 9, 10, 12, 14, 15, 20, 21, 25, 28, 35};
  constexpr uint32_t kDivsel[15] = {0, 4, 8, 12, 1, 5, 2, 9, 3, 13, 10, 7, 14, 11, 15};
  HdmiQmpPll p{};
  p.bclk_hz = pixel_hz * 10;
  bool found = false;
  for (uint32_t half = 0; half < 2 && !found; ++half) {
    uint64_t best = ~uint64_t{0};
    for (uint32_t i = 0; i < 15; ++i) {
      for (uint32_t band = 0; band < 4; ++band) {
        const uint64_t vco = (p.bclk_hz >> half) * (uint64_t{kRatios[i]} << band);
        if (vco < kHdmiQmpVcoMinHz || vco > kHdmiQmpVcoMaxHz || vco > best) continue;
        best = vco;   // `<=`: on a tie the later candidate wins
        p.vco_hz = vco;
        p.vco_ratio = kRatios[i];
        p.tx_band = band;
        p.hsclk_divsel = kDivsel[i];
        p.half_rate = half != 0;
        found = true;
      }
    }
  }
  if (!found) [[unlikely]] return false;
  const uint64_t ref = kHdmiQmpRefHz, divisor = 4 * ref;
  p.dec_start = static_cast<uint32_t>(p.vco_hz / divisor);
  p.frac_start = static_cast<uint32_t>(hdmi_div_round_half_down(p.vco_hz << 20, divisor) - (uint64_t{p.dec_start} << 20));
  const bool frac = p.frac_start != 0;   // spread spectrum is never generated
  p.cpctrl = frac ? static_cast<uint32_t>(11'000'000 / (ref / 20)) : 0x23;
  p.rctrl = frac ? 0x16 : 0x10;
  p.cctrl = frac ? 0x28 : 0x01;
  const uint32_t dig_divsel = p.bclk_hz >= kHdmiDigBitClockHz ? 1 : 2;
  const uint64_t gain = (frac ? 64 * ref / 19'200'000 : 1022 * ref / 100) << dig_divsel;
  p.integloop_gain = static_cast<uint32_t>(gain < 2046 ? gain : 2046);
  const uint64_t fdata = p.vco_hz / p.vco_ratio;
  p.pll_cmp = static_cast<uint32_t>(hdmi_div_round_half_down(1024 * fdata, ref * 10) - 1);
  p.svs_mode_clk_sel = p.bclk_hz > kHdmiDigBitClockHz ? 1 : 2;
  p.hsclk_sel = 0x20 | p.hsclk_divsel;
  p.phy_mode = p.bclk_hz > kHdmiHighBitClockHz ? 0x10 : 0;
  // Drive levels: TX_DRV_LVL, TX_EMP_POST1_LVL, VMODE_CTRL1, VMODE_CTRL2 for lanes 0..2 and lane 3.
  struct Row { uint8_t drv, drv3, emp, emp3, vmode2, vmode2_3; };
  constexpr Row kHigh{0x25, 0x22, 0x23, 0x27, 0x0d, 0x00}, kMid{0x25, 0x25, 0x23, 0x23, 0x0d, 0x00}, kLow{0x20, 0x20, 0x20, 0x20, 0x0e, 0x0e};
  const Row& row = p.bclk_hz > kHdmiHighBitClockHz ? kHigh : p.bclk_hz > kHdmiMidBitClockHz ? kMid : kLow;
  for (uint32_t lane = 0; lane < 4; ++lane) {
    const bool last = lane == 3;
    p.lane[0][lane] = last ? row.drv3 : row.drv;
    p.lane[1][lane] = last ? row.emp3 : row.emp;
    p.lane[2][lane] = 0x00;
    p.lane[3][lane] = last ? row.vmode2_3 : row.vmode2;
  }
  *out = p;
  return true;
}

HdmiPhyError Hdmi8996Phy::set_rate(uint64_t pixel_hz) {
  HdmiQmpPll p{};
  if (!hdmi_8996_pll(pixel_hz, &p)) [[unlikely]] return HdmiPhyError::BadArgument;
  driver::IRegisterSpace& phy = b_.phy;
  driver::IRegisterSpace& c = b_.com;
  // Step 1.
  phy.write32(r8996::kPdCtl, 0);
  time_.delay_us(kPowerDownWaitUs);
  // Step 2.
  c.write32(com96::kBgCtrl, 0x04);
  phy.write32(r8996::kPdCtl, 0x01);
  c.write32(com96::kResetsmCntrl, 0x20);
  phy.write32(r8996::kTx0Tx1LaneCtl, 0x0f);
  phy.write32(r8996::kTx2Tx3LaneCtl, 0x0f);
  // Step 3.
  for (uint32_t lane = 0; lane < 4; ++lane) {
    driver::IRegisterSpace& t = b_.tx(lane);
    t.write32(tx96::kClkbufEnable, 0x03);
    t.write32(tx96::kTxBand, p.tx_band + 4);
    t.write32(tx96::kResetTsyncEn, 0x03);
  }
  b_.tx0.write32(tx96::kLaneMode, 0x43);
  b_.tx2.write32(tx96::kLaneMode, 0x43);
  // Step 4.
  c.write32(com96::kSysclkBufEnable, 0x1e);
  c.write32(com96::kBiasEnClkbuflrEn, 0x07);
  c.write32(com96::kSysclkEnSel, 0x37);
  c.write32(com96::kSysClkCtrl, 0x02);
  c.write32(com96::kClkEnable1, 0x0e);
  // Step 5: the VCO calibration bypass and the loop.
  c.write32(com96::kSvsModeClkSel, p.svs_mode_clk_sel);
  c.write32(com96::kBgTrim, 0x0f);
  c.write32(com96::kPllIvco, 0x0f);
  c.write32(com96::kVcoTuneCtrl, 0x00);
  c.write32(com96::kBgCtrl, 0x06);
  c.write32(com96::kClkSelect, 0x30);
  c.write32(com96::kHsclkSel, p.hsclk_sel);
  c.write32(com96::kLockCmpEn, 0x00);
  c.write32(com96::kPllCctrlMode0, p.cctrl);
  c.write32(com96::kPllRctrlMode0, p.rctrl);
  c.write32(com96::kCpCtrlMode0, p.cpctrl);
  c.write32(com96::kDecStartMode0, p.dec_start);
  c.write32(com96::kDivFracStart1Mode0, p.frac_start & 0xff);
  c.write32(com96::kDivFracStart2Mode0, (p.frac_start >> 8) & 0xff);
  c.write32(com96::kDivFracStart3Mode0, (p.frac_start >> 16) & 0xf);
  c.write32(com96::kIntegloopGain0Mode0, p.integloop_gain & 0xff);
  c.write32(com96::kIntegloopGain1Mode0, (p.integloop_gain >> 8) & 0xf);
  c.write32(com96::kLockCmp1Mode0, p.pll_cmp & 0xff);
  c.write32(com96::kLockCmp2Mode0, (p.pll_cmp >> 8) & 0xff);
  c.write32(com96::kLockCmp3Mode0, (p.pll_cmp >> 16) & 0x3);
  c.write32(com96::kVcoTuneMap, 0x00);
  c.write32(com96::kCoreClkEn, 0x2c);
  c.write32(com96::kCoreclkDiv, 5);
  c.write32(com96::kCmnConfig, 0x02);
  c.write32(com96::kRescodeDivNum, 0x15);
  // Step 6.
  for (uint32_t lane = 0; lane < 4; ++lane) {
    driver::IRegisterSpace& t = b_.tx(lane);
    t.write32(tx96::kTxDrvLvl, p.lane[0][lane]);
    t.write32(tx96::kTxEmpPost1Lvl, p.lane[1][lane]);
    t.write32(tx96::kVmodeCtrl1, p.lane[2][lane]);
    t.write32(tx96::kVmodeCtrl2, p.lane[3][lane]);
    t.write32(tx96::kTxDrvLvlOffset, 0x00);
    t.write32(tx96::kResCodeLaneOffset, 0x00);
    t.write32(tx96::kTranDrvrEmpEn, 0x03);
    t.write32(tx96::kParrateRecDetectIdleEn, 0x40);
    t.write32(tx96::kHpPdEnables, lane == 3 ? 0x03 : 0x0c);
  }
  // Step 7.
  phy.write32(r8996::kMode, p.phy_mode);
  phy.write32(r8996::kPdCtl, 0x1f);
  io_store_barrier();
  pll_ = p;
  rate_set_ = true;
  prepared_ = false;
  return HdmiPhyError::None;
}

bool Hdmi8996Phy::poll(driver::IRegisterSpace& regs, uint32_t offset) {
  for (uint32_t i = 0; i < kPolls; ++i) {
    if (regs.read32(offset) & 1u) return true;
    time_.delay_us(kPollUs);
  }
  return false;
}

HdmiPhyError Hdmi8996Phy::prepare() {
  if (!rate_set_) [[unlikely]] return HdmiPhyError::NotReady;
  driver::IRegisterSpace& phy = b_.phy;
  phy.write32(r8996::kCfg, 0x01);
  time_.delay_us(kCfgWaitUs);
  phy.write32(r8996::kCfg, 0x19);
  time_.delay_us(kCfgWaitUs);
  if (!poll(b_.com, com96::kCReadyStatus)) [[unlikely]] {
    unprepare();
    return HdmiPhyError::Timeout;
  }
  for (uint32_t lane = 0; lane < 4; ++lane) b_.tx(lane).write32(tx96::kHighzTransceiverenBiasDrvrEn, 0x6f);
  b_.com.write32(com96::kSscPer1, 0);
  b_.com.write32(com96::kSscPer2, 0);
  b_.com.write32(com96::kSscStepSize1, 0);
  b_.com.write32(com96::kSscStepSize2, 0);
  b_.com.write32(com96::kSscEnCenter, 0x02);
  if (!poll(phy, r8996::kStatus)) [[unlikely]] {
    unprepare();
    return HdmiPhyError::Timeout;
  }
  phy.write32(r8996::kCfg, 0x18);
  time_.delay_us(kRestartUs);
  phy.write32(r8996::kCfg, 0x19);
  prepared_ = true;
  return HdmiPhyError::None;
}

void Hdmi8996Phy::unprepare() {
  b_.phy.write32(r8996::kCfg, 0x06);
  time_.delay_us(kUnprepareUs);
  prepared_ = false;
}

bool Hdmi8996Phy::pll_enabled() const { return (b_.com.read32(com96::kCReadyStatus) & 1u) != 0; }

HdmiPhyError Hdmi8996Phy::power_on(uint64_t tmds_hz) {
  HdmiQmpPll check{};
  if (!hdmi_8996_pll(tmds_hz, &check)) [[unlikely]] return HdmiPhyError::BadArgument;
  if (powered_) power_off();
  if (const HdmiPhyError e = resources_on(); e != HdmiPhyError::None) [[unlikely]] return e;
  HdmiPhyError e = set_rate(tmds_hz);
  if (e == HdmiPhyError::None) e = prepare();
  if (e != HdmiPhyError::None) [[unlikely]] {
    b_.phy.write32(r8996::kPdCtl, 0);
    resources_off();
    return e;
  }
  powered_ = true;
  return HdmiPhyError::None;
}

void Hdmi8996Phy::power_off() {
  if (prepared_) unprepare();
  b_.phy.write32(r8996::kPdCtl, 0);
  rate_set_ = false;
  resources_off();
  powered_ = false;
}

// ---- 8998 (15.7)

bool hdmi_8998_pll(uint64_t tmds_hz, HdmiQmpPll* out) {
  if (out == nullptr || tmds_hz == 0) [[unlikely]] return false;
  const uint64_t tmds = tmds_hz < kHdmi8998MinTmdsHz ? kHdmi8998MinTmdsHz : tmds_hz > kHdmi8998MaxTmdsHz ? kHdmi8998MaxTmdsHz : tmds_hz;
  constexpr uint32_t kRatios[11] = {1, 2, 3, 4, 5, 6, 9, 10, 12, 15, 25};
  constexpr uint32_t kDivsel[11] = {15, 0, 4, 8, 12, 1, 5, 2, 9, 13, 14};
  constexpr uint64_t kThresholdNumerator = 19'200'000ull * 1'000'000;   // times 16 or 8
  HdmiQmpPll p{};
  p.bclk_hz = tmds * 10;
  bool found = false;
  for (uint32_t half = 0; half < 2 && !found; ++half) {
    uint64_t best = ~uint64_t{0};
    for (uint32_t i = 0; i < 11; ++i) {
      for (uint32_t band = 0; band < 4; ++band) {
        const uint64_t f = (p.bclk_hz >> half) * kRatios[i] * (uint64_t{1} << band);
        if (f < kHdmiQmpVcoMinHz || f > kHdmiQmpVcoMaxHz || f > best) continue;
        const uint64_t core = f / (uint64_t{kRatios[i]} * 2 * 5);
        const uint64_t th1 = hdmi_div_round_half_down(kThresholdNumerator * 16, 1024 * core);
        const uint64_t th2 = hdmi_div_round_half_down(kThresholdNumerator * 8, 1024 * core);
        const bool valid = (th1 >= 500 && th1 <= 1000) || (th2 >= 500 && th2 <= 1000);
        if (!valid) continue;
        best = f;   // on a tie the later candidate
        p.vco_hz = f;
        p.vco_ratio = kRatios[i];
        p.tx_band = band;
        p.hsclk_divsel = kDivsel[i];
        p.half_rate = half != 0;
        found = true;
      }
    }
  }
  if (!found) [[unlikely]] return false;
  const uint64_t divisor = 4 * kHdmiQmpRefHz;
  p.hsclk_sel = 0x20 | p.hsclk_divsel;
  p.dec_start = static_cast<uint32_t>(p.vco_hz / divisor);
  p.frac_start = static_cast<uint32_t>(hdmi_div_round_half_down(p.vco_hz << 20, divisor) - (uint64_t{p.dec_start} << 20));
  const bool frac = p.frac_start != 0;
  p.cpctrl = frac ? 0x08 : 0x30;
  p.rctrl = frac ? 0x16 : 0x18;
  p.cctrl = frac ? 0x34 : 0x02;
  const uint32_t gain = frac ? 0x3f : 0xc4;
  p.integloop_gain = p.bclk_hz <= kHdmiDigBitClockHz ? gain << 1 : gain;
  p.pll_cmp = static_cast<uint32_t>(hdmi_div_round_half_down(1024 * (p.vco_hz / p.vco_ratio), kHdmiQmpRefHz * 10) - 1);
  p.svs_mode_clk_sel = p.bclk_hz > kHdmiDigBitClockHz ? 1 : 2;
  p.phy_mode = p.bclk_hz > kHdmiHighBitClockHz ? 5 : 4;
  // Step 7: DRV_LVL, EMP_POST1_LVL, PRE_DRIVER_1, PRE_DRIVER_2, DRV_LVL_RES_CODE_OFFSET per lane.
  constexpr uint8_t kHigh[5][4] = {{0x0f, 0x0f, 0x0f, 0x0f}, {0x03, 0x02, 0x03, 0x00}, {0, 0, 0, 0}, {0x1c, 0x1c, 0x1c, 0x00}, {0x03, 0x00, 0x00, 0x03}};
  constexpr uint8_t kDig[5][4] = {{0x0f, 0x0f, 0x0f, 0x0f}, {0x03, 0x03, 0x03, 0x00}, {0, 0, 0, 0}, {0x16, 0x16, 0x16, 0x18}, {0x03, 0x00, 0x00, 0x00}};
  constexpr uint8_t kMid[5][4] = {{0x0f, 0x0f, 0x0f, 0x0f}, {0x05, 0x05, 0x05, 0x00}, {0, 0, 0, 0}, {0x0e, 0x0e, 0x0e, 0x0e}, {0, 0, 0, 0}};
  constexpr uint8_t kLow[5][4] = {{0x01, 0x01, 0x01, 0x00}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0x16, 0x16, 0x16, 0x18}, {0, 0, 0, 0}};
  const uint8_t (*table)[4] = p.bclk_hz > kHdmiHighBitClockHz ? kHigh : p.bclk_hz > kHdmiDigBitClockHz ? kDig : p.bclk_hz > kHdmiMidBitClockHz ? kMid : kLow;
  for (uint32_t field_index = 0; field_index < 5; ++field_index)
    for (uint32_t lane = 0; lane < 4; ++lane) p.lane[field_index][lane] = table[field_index][lane];
  *out = p;
  return true;
}

HdmiPhyError Hdmi8998Phy::set_rate(uint64_t tmds_hz) {
  HdmiQmpPll p{};
  if (!hdmi_8998_pll(tmds_hz, &p)) [[unlikely]] return HdmiPhyError::BadArgument;
  driver::IRegisterSpace& phy = b_.phy;
  driver::IRegisterSpace& c = b_.com;
  phy.write32(r8998::kPdCtl, 0);
  time_.delay_us(kPowerDownWaitUs);
  phy.write32(r8998::kPdCtl, 1);
  c.write32(com98::kResetsmCntrl, 0x20);
  phy.write32(r8998::kCmnCtrl, 0x06);
  for (uint32_t lane = 0; lane < 4; ++lane) {
    driver::IRegisterSpace& t = b_.tx(lane);
    t.write32(tx98::kInterfaceSelectTxBand, p.tx_band);
    t.write32(tx98::kClkbufTermEnable, 1);
    t.write32(tx98::kLaneMode, 0x20);
  }
  c.write32(com98::kSysclkBufEnable, 0x02);
  c.write32(com98::kBiasEnClkbuflrEn, 0x0b);
  c.write32(com98::kSysclkEnSel, 0x37);
  c.write32(com98::kSysClkCtrl, 0x02);
  c.write32(com98::kClkEnable1, 0x0e);
  c.write32(com98::kSvsModeClkSel, p.svs_mode_clk_sel);
  c.write32(com98::kPllIvco, 0x07);
  c.write32(com98::kVcoTuneCtrl, 0x00);
  c.write32(com98::kClkSel, 0x30);
  c.write32(com98::kHsclkSel, p.hsclk_sel);
  c.write32(com98::kLockCmpEn, 0x00);
  c.write32(com98::kPllCctrlMode0, p.cctrl);
  c.write32(com98::kPllRctrlMode0, p.rctrl);
  c.write32(com98::kCpCtrlMode0, p.cpctrl);
  c.write32(com98::kDecStartMode0, p.dec_start);
  c.write32(com98::kDivFracStart1Mode0, p.frac_start & 0xff);
  c.write32(com98::kDivFracStart2Mode0, (p.frac_start >> 8) & 0xff);
  c.write32(com98::kDivFracStart3Mode0, (p.frac_start >> 16) & 0xf);
  c.write32(com98::kIntegloopGain0Mode0, p.integloop_gain & 0xff);
  c.write32(com98::kIntegloopGain1Mode0, (p.integloop_gain >> 8) & 0xf);
  c.write32(com98::kLockCmp1Mode0, p.pll_cmp & 0xff);
  c.write32(com98::kLockCmp2Mode0, (p.pll_cmp >> 8) & 0xff);
  c.write32(com98::kLockCmp3Mode0, (p.pll_cmp >> 16) & 0x3);
  c.write32(com98::kVcoTuneMap, 0x00);
  c.write32(com98::kCoreClkEn, 0x2c);
  c.write32(com98::kCoreclkDivMode0, 5);
  for (uint32_t lane = 0; lane < 4; ++lane) {
    driver::IRegisterSpace& t = b_.tx(lane);
    t.write32(tx98::kDrvLvl, p.lane[0][lane]);
    t.write32(tx98::kEmpPost1Lvl, p.lane[1][lane]);
    t.write32(tx98::kPreDriver1, p.lane[2][lane]);
    t.write32(tx98::kPreDriver2, p.lane[3][lane]);
    t.write32(tx98::kDrvLvlResCodeOffset, p.lane[4][lane]);
  }
  phy.write32(r8998::kMode, p.phy_mode);
  for (uint32_t lane = 0; lane < 4; ++lane) b_.tx(lane).write32(tx98::kLaneConfig, 0x10);
  io_store_barrier();
  pll_ = p;
  rate_set_ = true;
  prepared_ = false;
  return HdmiPhyError::None;
}

bool Hdmi8998Phy::poll(driver::IRegisterSpace& regs, uint32_t offset) {
  for (uint32_t i = 0; i < kPolls; ++i) {
    if (regs.read32(offset) & 1u) return true;
    time_.delay_us(kPollUs);
  }
  return false;
}

HdmiPhyError Hdmi8998Phy::prepare() {
  if (!rate_set_) [[unlikely]] return HdmiPhyError::NotReady;
  driver::IRegisterSpace& phy = b_.phy;
  phy.write32(r8998::kCfg, 0x01);
  time_.delay_us(kCfgWaitUs);
  phy.write32(r8998::kCfg, 0x59);
  time_.delay_us(kCfgWaitUs);
  if (!poll(b_.com, com98::kCReadyStatus)) [[unlikely]] {
    unprepare();
    return HdmiPhyError::Timeout;
  }
  for (uint32_t lane = 0; lane < 4; ++lane) b_.tx(lane).write32(tx98::kLaneConfig, 0x1f);
  if (!poll(phy, r8998::kStatus)) [[unlikely]] {
    unprepare();
    return HdmiPhyError::Timeout;
  }
  phy.write32(r8998::kCfg, 0x58);
  time_.delay_us(kRestartUs);
  phy.write32(r8998::kCfg, 0x59);
  prepared_ = true;
  return HdmiPhyError::None;
}

void Hdmi8998Phy::unprepare() {
  b_.phy.write32(r8998::kPdCtl, 0);
  time_.delay_us(kUnprepareUs);
  prepared_ = false;
}

HdmiPhyError Hdmi8998Phy::power_on(uint64_t tmds_hz) {
  HdmiQmpPll check{};
  if (!hdmi_8998_pll(tmds_hz, &check)) [[unlikely]] return HdmiPhyError::BadArgument;
  if (powered_) power_off();
  if (const HdmiPhyError e = resources_on(); e != HdmiPhyError::None) [[unlikely]] return e;
  HdmiPhyError e = set_rate(tmds_hz);
  if (e == HdmiPhyError::None) e = prepare();
  if (e != HdmiPhyError::None) [[unlikely]] {
    b_.phy.write32(r8998::kPdCtl, 0);
    resources_off();
    return e;
  }
  powered_ = true;
  return HdmiPhyError::None;
}

void Hdmi8998Phy::power_off() {
  if (prepared_) {
    unprepare();
  } else {
    b_.phy.write32(r8998::kPdCtl, 0);
  }
  rate_set_ = false;
  resources_off();
  powered_ = false;
}

}  // namespace hardware::qcom_display
