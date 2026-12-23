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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhy10nm.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

namespace {

namespace cmn = dsi_reg::dsi_10nm_phy_cmn;
namespace lane = dsi_reg::dsi_10nm_phy;
namespace pll = dsi_reg::dsi_10nm_phy_pll;
static_assert(lane::kLnCount == kDsi10nmLanes);

constexpr uint64_t kMHz = 1'000'000;
constexpr uint64_t kRefHz = 19'200'000;
constexpr uint64_t kFracScale = uint64_t{1} << 18;

// 7.9: the 10 nm PHY (SDM845 / SDM670) and MSM8998's instances with the old-timings quirk; VCO 1.0 .. 3.5 GHz.
constexpr Dsi10nmPhyConfig kConfigs[] = {
    {"sdm845", {0xae94400, 0xae96400}, false, 1000 * kMHz, 3500 * kMHz},
    {"msm8998", {0xc994400, 0xc996400}, true, 1000 * kMHz, 3500 * kMHz},
};

// The bits the companion does not name for the 10 nm common block (15.5 and 2.2 give them as numbers).
constexpr uint32_t kCtrl0PllShutdownb = 1u << 5;   // "BIT(5)": PLL power-down released (the bias bit of 2.2)
constexpr uint32_t kCtrl0DigtopPwrdnB = 1u << 6;
constexpr uint32_t kClkCfg1ClkEn = 1u << 5;
constexpr uint32_t kClkCfg1BitclkSelShift = 2, kClkCfg1BitclkSelMask = 0x3u << 2, kClkCfg1DsiclkSelMask = 0x3;
constexpr uint32_t kClkCfg0BitMask = 0xf, kClkCfg0PixelShift = 4, kClkCfg0PixelMask = 0xf0;
constexpr uint32_t kClockLane = 4;
constexpr uint8_t kTxDctrl[kDsi10nmLanes] = {0x00, 0x00, 0x00, 0x04, 0x01};

// 15.5: the LDO drive levels in mV, level = index.
constexpr uint32_t kLdoLevels[] = {375, 400, 425, 450, 475, 500};

bool timing_fits(const DsiPhyTiming& t) {
  const int32_t values[] = {t.clk_zero, t.clk_prepare, t.clk_trail, t.hs_exit, t.hs_zero, t.hs_prepare, t.hs_trail, t.hs_rqst};
  bool ok = true;
  for (const int32_t v : values) ok &= static_cast<uint32_t>(v) <= 0xff;
  // The host's CLKOUT_TIMING_CTRL holds 6 bits of clk_pre and clk_post (12.4 step 5).
  ok &= static_cast<uint32_t>(t.clk_pre) <= 63 && static_cast<uint32_t>(t.clk_post) <= 63;
  return ok;
}

}  // namespace

const Dsi10nmPhyConfig* find_dsi_10nm_phy_config(StringView name) {
  if (name.empty()) [[unlikely]] return nullptr;
  for (const Dsi10nmPhyConfig& config : kConfigs) {
    if (name.equals_ignore_case(StringView(config.name))) return &config;
  }
  return nullptr;
}

int32_t dsi_10nm_phy_index(const Dsi10nmPhyConfig& config, uint64_t base) {
  for (uint32_t i = 0; i < 2; ++i) {
    if (config.io_start[i] == base) return static_cast<int32_t>(i);
  }
  return -1;
}

bool make_dsi_10nm_tuning(ArrayView<const int32_t> top, ArrayView<const int32_t> bottom, uint32_t ldo_mv, Dsi10nmTuning* out) {
  if (out == nullptr) [[unlikely]] return false;
  if ((!top.empty() && top.size() != kDsi10nmLanes) || (!bottom.empty() && bottom.size() != kDsi10nmLanes)) [[unlikely]] {
    return false;
  }
  Dsi10nmTuning t{};
  for (uint32_t i = 0; i < kDsi10nmLanes; ++i) {
    const int32_t up = top.empty() ? 0 : top[i];
    const int32_t down = bottom.empty() ? 0 : bottom[i];
    if (up < -32 || up > 31 || down < -32 || down > 31) [[unlikely]] {
      return false;
    }
    t.rescode_top[i] = static_cast<uint8_t>(static_cast<uint32_t>(up) & 0x3f);
    t.rescode_bot[i] = static_cast<uint8_t>(static_cast<uint32_t>(down) & 0x3f);
  }
  uint32_t level = 1;
  if (ldo_mv != 0) {
    bool found = false;
    for (uint32_t i = 0; i < sizeof(kLdoLevels) / sizeof(kLdoLevels[0]); ++i) {
      if (kLdoLevels[i] == ldo_mv) level = i, found = true;
    }
    if (!found) [[unlikely]] {
      return false;
    }
  }
  t.vreg = static_cast<uint8_t>(0x58 | level);
  *out = t;
  return true;
}

Dsi10nmPllValues compute_dsi_10nm_pll(uint64_t vco_hz) {
  const uint64_t dec_x = vco_hz * kFracScale / (2 * kRefHz);
  Dsi10nmPllValues v{};
  v.decimal = static_cast<uint32_t>(dec_x >> 18);
  v.frac = static_cast<uint32_t>(dec_x & 0x3ffff);
  v.prop_gain = vco_hz <= 1900 * kMHz ? 8 : vco_hz <= 3000 * kMHz ? 10 : 12;
  v.clock_inverters = vco_hz < 1100 * kMHz ? 8 : 0;
  return v;
}

// ---- Dsi10nmPhy ----

void Dsi10nmPhy::cmn_update(uint32_t offset, uint32_t mask, uint32_t value) {
  cmn_.write32(offset, (cmn_.read32(offset) & ~mask) | (value & mask));
}

bool Dsi10nmPhy::valid(const Dsi7nmDividers& d) const {
  return d.vco_hz >= config_.vco_min_hz && d.vco_hz <= config_.vco_max_hz && d.out_div_log2 <= 3 && d.bit_div >= 1 && d.bit_div <= 15 &&
         d.pixel_div >= 1 && d.pixel_div <= 15 && d.dsiclk_sel <= 1;
}

void Dsi10nmPhy::bias_on() {
  cmn_update(cmn::kCtrl0, kCtrl0PllShutdownb, kCtrl0PllShutdownb);
  pll_.write32(pll::kSystemMuxes, 0xc0);
  time_.delay_us(1);   // 250 ns
}

void Dsi10nmPhy::bias_off() {
  pll_.write32(pll::kSystemMuxes, 0);
  cmn_update(cmn::kCtrl0, kCtrl0PllShutdownb, 0);
  time_.delay_us(1);
}

DsiPhyError Dsi10nmPhy::program_vco(uint64_t vco_hz, const Dsi7nmSsc& ssc) {
  const Dsi10nmPllValues v = compute_dsi_10nm_pll(vco_hz);
  Dsi7nmSscValues spread{};
  if (ssc.enable && !compute_dsi_7nm_ssc(ssc, (uint64_t{v.decimal} << 18) + v.frac, &spread)) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  // Commit.
  pll_.write32(pll::kCoreInputOverride, 0x12);
  pll_.write32(pll::kDecimalDivStart1, v.decimal);
  pll_.write32(pll::kFracDivStartLow1, v.frac & 0xff);
  pll_.write32(pll::kFracDivStartMid1, (v.frac >> 8) & 0xff);
  pll_.write32(pll::kFracDivStartHigh1, (v.frac >> 16) & 0x3);
  pll_.write32(pll::kPllLockdetRate1, 64);
  pll_.write32(pll::kPllLockDelay, 0x06);
  pll_.write32(pll::kCmode, 0x10);
  pll_.write32(pll::kClockInverters, v.clock_inverters);
  // Frequency-independent registers.
  pll_.write32(pll::kAnalogControlsOne, 0x80);
  pll_.write32(pll::kAnalogControlsTwo, 0x03);
  pll_.write32(pll::kAnalogControlsThree, 0x00);
  pll_.write32(pll::kDsmDivider, 0x00);
  pll_.write32(pll::kFeedbackDivider, 0x4e);
  pll_.write32(pll::kCalibrationSettings, 0x40);
  pll_.write32(pll::kBandSelCalSettingsThree, 0xba);
  pll_.write32(pll::kFreqDetectSettingsOne, 0x0c);
  pll_.write32(pll::kOutdiv, 0x00);
  pll_.write32(pll::kCoreOverride, 0x00);
  pll_.write32(pll::kPllDigitalTimersTwo, 0x08);
  pll_.write32(pll::kPllPropGainRate1, 0x08);
  pll_.write32(pll::kPllBandSetRate1, 0xc0);
  pll_.write32(pll::kPllIntGainIfiltBand1, 0xfa);
  pll_.write32(pll::kPllFlIntGainPfiltBand1, 0x4c);
  pll_.write32(pll::kPllLockOverride, 0x80);
  pll_.write32(pll::kPfilt, 0x29);
  pll_.write32(pll::kIfilt, 0x3f);
  if (ssc.enable) {
    pll_.write32(pll::kSscStepsizeLow1, spread.step_size & 0xff);
    pll_.write32(pll::kSscStepsizeHigh1, (spread.step_size >> 8) & 0xff);
    pll_.write32(pll::kSscDivPerLow1, spread.period & 0xff);
    pll_.write32(pll::kSscDivPerHigh1, (spread.period >> 8) & 0xff);
    pll_.write32(pll::kSscDivAdjperLow1, ssc.adjust_period & 0xff);
    pll_.write32(pll::kSscDivAdjperHigh1, (ssc.adjust_period >> 8) & 0xff);
    pll_.write32(pll::kSscControl, (1u << 1) | (ssc.center ? 1u : 0u));
  }
  io_store_barrier();
  return DsiPhyError::None;
}

void Dsi10nmPhy::write_dividers(const Dsi7nmDividers& d) {
  pll_.write32(pll::kPllOutdivRate, (pll_.read32(pll::kPllOutdivRate) & ~0x3u) | d.out_div_log2);
  cmn_update(cmn::kClkCfg0, kClkCfg0BitMask, d.bit_div);
  cmn_update(cmn::kClkCfg1, kClkCfg1DsiclkSelMask, d.dsiclk_sel);
  cmn_update(cmn::kClkCfg0, kClkCfg0PixelMask, uint32_t{d.pixel_div} << kClkCfg0PixelShift);
}

DsiPhyError Dsi10nmPhy::set_rate(const Dsi7nmDividers& d, const Dsi7nmSsc& ssc) {
  if (!valid(d)) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  const DsiPhyError e = program_vco(d.vco_hz, ssc);
  if (e != DsiPhyError::None) [[unlikely]] {
    return e;
  }
  write_dividers(d);
  ssc_ = ssc;
  saved_ = d;
  have_state_ = true;
  return DsiPhyError::None;
}

DsiPhyError Dsi10nmPhy::prepare() {
  if (!enabled_ || usecase_ == DsiPhyUsecase::BondedSlave || !have_state_) [[unlikely]] {
    return DsiPhyError::NotReady;
  }
  Dsi10nmPhy* const slave = usecase_ == DsiPhyUsecase::BondedMaster ? slave_ : nullptr;
  bias_on();
  if (slave) slave->bias_on();
  // The set-rate again (Linux repeats it here: the PLL registers may have been lost since).
  const DsiPhyError e = program_vco(saved_.vco_hz, ssc_);
  if (e != DsiPhyError::None) [[unlikely]] {
    if (slave) slave->bias_off();
    bias_off();
    return e;
  }
  cmn_.write32(cmn::kPllCntrl, 1);
  io_store_barrier();
  if (!pll_.poll32(pll::kCommonStatusOne, 1, 1, time_, kLockTimeoutUs, kLockPollUs)) [[unlikely]] {
    cmn_.write32(cmn::kPllCntrl, 0);
    if (slave) slave->bias_off();
    bias_off();
    return DsiPhyError::Timeout;
  }
  cmn_update(cmn::kClkCfg1, kClkCfg1ClkEn, kClkCfg1ClkEn);
  if (slave) slave->cmn_update(cmn::kClkCfg1, kClkCfg1ClkEn, kClkCfg1ClkEn);
  cmn_.write32(cmn::kRbufCtrl, 1);
  if (slave) slave->cmn_.write32(cmn::kRbufCtrl, 1);
  prepared_ = true;
  return DsiPhyError::None;
}

void Dsi10nmPhy::unprepare() {
  if (!prepared_) return;
  Dsi10nmPhy* const slave = usecase_ == DsiPhyUsecase::BondedMaster ? slave_ : nullptr;
  cmn_update(cmn::kClkCfg1, kClkCfg1ClkEn, 0);
  cmn_.write32(cmn::kPllCntrl, 0);
  cmn_.write32(cmn::kRbufCtrl, 0);
  bias_off();
  if (slave) {
    slave->cmn_update(cmn::kClkCfg1, kClkCfg1ClkEn, 0);
    slave->cmn_.write32(cmn::kRbufCtrl, 0);
    slave->bias_off();
  }
  io_store_barrier();
  prepared_ = false;
}

void Dsi10nmPhy::save_state() {
  Dsi7nmDividers d{};
  d.out_div_log2 = static_cast<uint8_t>(pll_.read32(pll::kPllOutdivRate) & 0x3);
  const uint32_t cfg0 = cmn_.read32(cmn::kClkCfg0);
  d.bit_div = static_cast<uint8_t>(cfg0 & kClkCfg0BitMask);
  d.pixel_div = static_cast<uint8_t>((cfg0 & kClkCfg0PixelMask) >> kClkCfg0PixelShift);
  d.dsiclk_sel = static_cast<uint8_t>(cmn_.read32(cmn::kClkCfg1) & kClkCfg1DsiclkSelMask);
  d.vco_hz = have_state_ ? saved_.vco_hz
                         : dsi_7nm_vco_from_registers(pll_.read32(pll::kDecimalDivStart1) & 0xff,
                                                      (pll_.read32(pll::kFracDivStartLow1) & 0xff) |
                                                          ((pll_.read32(pll::kFracDivStartMid1) & 0xff) << 8) |
                                                          ((pll_.read32(pll::kFracDivStartHigh1) & 0x3) << 16));
  saved_ = d;
  have_state_ = true;
}

DsiPhyError Dsi10nmPhy::restore_state() {
  if (!have_state_) [[unlikely]] {
    return DsiPhyError::NotReady;
  }
  if (!valid(saved_)) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  write_dividers(saved_);
  return program_vco(saved_.vco_hz, ssc_);
}

DsiPhyError Dsi10nmPhy::enable(const Dsi10nmPhyRequest& request, DsiPhyTiming* timing_out) {
  const bool slave = request.usecase == DsiPhyUsecase::BondedSlave;
  if (request.bit_hz == 0 || (!slave && !valid(request.dividers)) || (request.usecase == DsiPhyUsecase::BondedMaster && slave_ == nullptr))
      [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  if (!slave && request.ssc.enable) {
    const Dsi10nmPllValues v = compute_dsi_10nm_pll(request.dividers.vco_hz);
    Dsi7nmSscValues spread{};
    if (!compute_dsi_7nm_ssc(request.ssc, (uint64_t{v.decimal} << 18) + v.frac, &spread)) [[unlikely]] {
      return DsiPhyError::BadArgument;
    }
  }
  // Step 1.
  DsiPhyTiming t{};
  const DsiPhyTimingError te = compute_dsi_phy_timing(DsiPhyTimingVersion::V3, request.bit_hz, request.escape_hz, &t);
  if (te != DsiPhyTimingError::None) [[unlikely]] {
    return te == DsiPhyTimingError::OutOfRange ? DsiPhyError::OutOfRange : DsiPhyError::BadArgument;
  }
  if (!timing_fits(t)) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  if (!cmn_.poll32(cmn::kPhyStatus, 1, 1, time_, kRefgenTimeoutUs, kRefgenPollUs)) [[unlikely]] {
    return DsiPhyError::Timeout;
  }
  // Step 2.
  cmn_.write32(cmn::kCtrl0, kCtrl0PllShutdownb | kCtrl0DigtopPwrdnB);
  cmn_.write32(cmn::kPllCntrl, 0);
  cmn_.write32(cmn::kRbufCtrl, 0);
  cmn_.write32(cmn::kGlblCtrl, 0x10);
  cmn_.write32(cmn::kVregCtrl, tuning_.vreg);
  cmn_.write32(cmn::kLaneCfg0, 0x21);
  cmn_.write32(cmn::kLaneCfg1, 0x84);
  // Step 3.
  const auto u8 = [](int32_t v) { return static_cast<uint32_t>(v) & 0xff; };
  const uint32_t timing[] = {t.hs_halfbyte_en ? 1u : 0u, u8(t.clk_zero), u8(t.clk_prepare), u8(t.clk_trail), u8(t.hs_exit), u8(t.hs_zero),
                             u8(t.hs_prepare), u8(t.hs_trail), u8(t.hs_rqst), uint32_t{t.ta_go} | uint32_t{t.ta_sure} << 3, t.ta_get, 0};
  static_assert(cmn::kTimingCtrl11 - cmn::kTimingCtrl0 == 11 * 4);
  uint32_t offset = cmn::kTimingCtrl0;
  for (const uint32_t v : timing) {
    cmn_.write32(offset, v);
    offset += 4;
  }
  // Step 4.
  cmn_.write32(cmn::kCtrl0, 0x7f);
  cmn_.write32(cmn::kCtrl0, cmn_.read32(cmn::kCtrl0) | 0x1f);
  cmn_.write32(cmn::kLaneCtrl0, 0x1f);
  cmn_.write32(cmn::kCtrl2, 0x40);
  // Step 5: the use case (BITCLK_SEL: own PLL, or the master's on a slave).
  usecase_ = request.usecase;
  cmn_update(cmn::kClkCfg1, kClkCfg1BitclkSelMask, (slave ? 1u : 0u) << kClkCfg1BitclkSelShift);
  // Step 6.
  for (uint32_t i = 0; i < kDsi10nmLanes; ++i) {
    const uint32_t base = i * lane::kLnStride;
    lanes_.write32(base + lane::kLnLptxStrCtrl, 0x55);
    lanes_.write32(base + lane::kLnLprxCtrl, 0);
    lanes_.write32(base + lane::kLnPinSwap, 0);
    lanes_.write32(base + lane::kLnHstxStrCtrl, 0x88);
  }
  lanes_.write32(lane::kLnLprxCtrl, 3);
  for (uint32_t i = 0; i < kDsi10nmLanes; ++i) {
    const uint32_t base = i * lane::kLnStride;
    lanes_.write32(base + lane::kLnCfg0, 0);
    lanes_.write32(base + lane::kLnCfg1, 0);
    lanes_.write32(base + lane::kLnCfg2, 0);
    lanes_.write32(base + lane::kLnCfg3, i == kClockLane ? 0x80 : 0);
    lanes_.write32(base + lane::kLnOffsetTopCtrl, tuning_.rescode_top[i]);
    lanes_.write32(base + lane::kLnOffsetBotCtrl, tuning_.rescode_bot[i]);
    lanes_.write32(base + lane::kLnTxDctrl, (config_.old_timings && i == 3) ? 0x02 : kTxDctrl[i]);
  }
  // Step 7: pulse bit 0 of lane 3's TX_DCTRL to release the I/O freeze.
  if (!config_.old_timings) {
    lanes_.write32(3 * lane::kLnStride + lane::kLnTxDctrl, 0x05);
    lanes_.write32(3 * lane::kLnStride + lane::kLnTxDctrl, 0x04);
  }
  enabled_ = true;
  prepared_ = false;
  if (!slave) {
    const DsiPhyError e = set_rate(request.dividers, request.ssc);
    if (e != DsiPhyError::None) [[unlikely]] {
      disable();
      return e;
    }
  }
  if (timing_out) *timing_out = t;
  return DsiPhyError::None;
}

void Dsi10nmPhy::disable() {
  lanes_.write32(lane::kLnLprxCtrl, 0);
  cmn_update(cmn::kCtrl0, 0x1f, 0);
  cmn_.write32(cmn::kLaneCtrl0, 0);
  cmn_.write32(cmn::kCtrl0, 0);
  io_store_barrier();
  enabled_ = false;
  prepared_ = false;
}

}  // namespace hardware::qcom_display
