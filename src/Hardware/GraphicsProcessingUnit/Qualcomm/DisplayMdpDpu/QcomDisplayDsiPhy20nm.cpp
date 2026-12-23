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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhy20nm.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

namespace {

namespace phyr = dsi_reg::dsi_20nm_phy;
namespace reg = dsi_reg::dsi_20nm_phy_regulator;
namespace pll = dsi_20nm_pll;

constexpr uint64_t kTwoRef = 2 * kDsi20nmRefHz;
constexpr uint64_t kMultiplier = uint64_t{1} << 20;
constexpr uint32_t kLockReads = 16, kLockIntervalUs = 1000;   // 15 ms
constexpr uint32_t kDataLaneCfg4[4] = {0x20, 0x40, 0x20, 0x00};

constexpr uint64_t ceil_div_u(uint64_t a, uint64_t b) { return a / b + (a % b != 0); }

bool timing_fits(const DsiPhyTiming& t) {
  const int32_t eight[] = {t.clk_trail, t.clk_prepare, t.hs_exit, t.hs_zero, t.hs_prepare, t.hs_trail, t.hs_rqst};
  bool ok = static_cast<uint32_t>(t.clk_zero) <= 0x1ff;   // TIMING_CTRL_0 and the CLK_ZERO_8 bit of TIMING_CTRL_3
  for (const int32_t v : eight) ok &= static_cast<uint32_t>(v) <= 0xff;
  ok &= static_cast<uint32_t>(t.clk_pre) <= 63 && static_cast<uint32_t>(t.clk_post) <= 63;
  return ok;
}

bool dividers_valid(const Dsi20nmDividers& d) {
  return d.vco_hz >= kDsi20nmVcoMinHz && d.vco_hz <= kDsi20nmVcoMaxHz && d.n >= 1 && d.n <= 15 && d.pixel_div >= 1;
}

}  // namespace

int32_t dsi_20nm_phy_index(uint64_t base) {
  for (uint32_t i = 0; i < 2; ++i) {
    if (kDsi20nmPhyIoStart[i] == base) return static_cast<int32_t>(i);
  }
  return -1;
}

DsiPhyError choose_dsi_20nm_dividers(uint64_t byte_hz, uint64_t pixel_hz, Dsi20nmDividers* out) {
  if (out == nullptr || byte_hz == 0 || pixel_hz == 0 || byte_hz > kDsi20nmVcoMaxHz / 8) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  Dsi20nmDividers d{};
  const uint64_t direct = byte_hz * 8;
  if (direct >= kDsi20nmVcoMinHz) {
    d.vco_hz = direct;
  } else {
    for (uint32_t n = 1; n <= 15; ++n) {
      const uint64_t vco = byte_hz * 16 * n;
      if (vco >= kDsi20nmVcoMinHz && vco <= kDsi20nmVcoMaxHz) {
        d.vco_hz = vco, d.indirect = true, d.n = static_cast<uint8_t>(n);
        break;
      }
    }
    if (d.vco_hz == 0) [[unlikely]] {
      return DsiPhyError::BadArgument;   // a byte clock below 1.25 MHz
    }
  }
  if (pixel_hz > d.vco_hz / 2) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  const uint64_t div = ceil_div_u(d.vco_hz, 2 * pixel_hz);
  if (div > 255) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  d.pixel_div = static_cast<uint8_t>(div);
  d.byte_hz = d.indirect ? d.vco_hz / (2 * d.n) / 8 : d.vco_hz / 8;
  d.pixel_hz = d.vco_hz / div / 2;
  *out = d;
  return DsiPhyError::None;
}

bool compute_dsi_20nm_pll(uint64_t vco_hz, Dsi20nmPllValues* out) {
  if (out == nullptr || vco_hz < kDsi20nmVcoMinHz || vco_hz > kDsi20nmVcoMaxHz) [[unlikely]] {
    return false;
  }
  Dsi20nmPllValues v{};
  const uint64_t x = vco_hz * kMultiplier / kTwoRef;   // at most 1.5e9 * 2^20 < 2^61
  v.dec = static_cast<uint32_t>(x / kMultiplier);
  v.frac = static_cast<uint32_t>(x % kMultiplier);
  v.dec_start1 = static_cast<uint8_t>((v.dec & 0x7f) | 0x80);
  v.dec_start2 = static_cast<uint8_t>(((v.dec >> 7) & 1) | 0x02);
  v.div_frac_start1 = static_cast<uint8_t>((v.frac & 0x7f) | 0x80);
  v.div_frac_start2 = static_cast<uint8_t>(((v.frac >> 7) & 0x7f) | 0x80);
  v.div_frac_start3 = static_cast<uint8_t>(((v.frac >> 14) & 0x3f) | 0x40);
  const uint64_t cmp = x * 2 * 1024 / (10 * kMultiplier) - 1;   // x >= 8 * 2^20 in the VCO range: never below 0
  v.plllock_cmp1 = static_cast<uint8_t>(cmp & 0xff);
  v.plllock_cmp2 = static_cast<uint8_t>((cmp >> 8) & 0xff);
  v.plllock_cmp3 = static_cast<uint8_t>((cmp >> 16) & 0xff);
  v.generated_vco_hz = kTwoRef * v.dec + kTwoRef * v.frac / kMultiplier;
  *out = v;
  return true;
}

// ---- Dsi20nmPhy ----

void Dsi20nmPhy::common_block_1(driver::IRegisterSpace& p) {
  p.write32(pll::kPllVcotailEn, 0x82);
  p.write32(pll::kBiasEnClkbuflrEn, 0x2a);
  p.write32(pll::kBiasEnClkbuflrEn, 0x2b);
  p.write32(pll::kResetsmCntrl3, 0x02);
}

void Dsi20nmPhy::power_down(driver::IRegisterSpace& p) {
  p.write32(pll::kSysClkCtrl, 0x00);
  p.write32(pll::kCmnMode, 0x01);
  p.write32(pll::kPllVcotailEn, 0x82);
  p.write32(pll::kBiasEnClkbuflrEn, 0x02);
}

void Dsi20nmPhy::write_dividers(const Dsi20nmDividers& d) {
  const uint32_t post = pll_.read32(pll::kPostDividerControl) & ~(pll::kPostDivNMask | pll::kPostDivIndirect);
  pll_.write32(pll::kPostDividerControl, post | pll::kPostDivMuxWrite | (d.indirect ? pll::kPostDivIndirect : 0u) | (d.n & pll::kPostDivNMask));
  pll_.write32(pll::kHrOclk2Divider, 3);   // fixed divide by 4
  pll_.write32(pll::kHrOclk3Divider, static_cast<uint32_t>(d.pixel_div) - 1);
}

DsiPhyError Dsi20nmPhy::set_rate(const Dsi20nmDividers& d) {
  if (!enabled_ || usecase_ == DsiPhyUsecase::BondedSlave) [[unlikely]] {
    return DsiPhyError::NotReady;
  }
  Dsi20nmPllValues v{};
  if (!dividers_valid(d) || !compute_dsi_20nm_pll(d.vco_hz, &v)) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  write_dividers(d);
  saved_ = d;
  have_state_ = true;
  return DsiPhyError::None;
}

DsiPhyError Dsi20nmPhy::restore_state() {
  if (!have_state_) [[unlikely]] {
    return DsiPhyError::NotReady;
  }
  const Dsi20nmDividers d = saved_;
  return set_rate(d);
}

bool Dsi20nmPhy::poll(uint32_t bit) {
  for (uint32_t i = 0; i < kLockReads; ++i) {
    if (pll_.read32(pll::kResetSm) & bit) return true;
    if (i + 1 < kLockReads) time_.delay_us(kLockIntervalUs);
  }
  return false;
}

bool Dsi20nmPhy::start_and_wait() {
  pll_.write32(pll::kPllVcotailEn, 0x03);
  pll_.write32(pll::kResetsmCntrl3, 0x02);
  time_.delay_us(10);
  pll_.write32(pll::kResetsmCntrl3, 0x03);
  return poll(pll::kResetSmLocked) && poll(pll::kResetSmReady);
}

DsiPhyError Dsi20nmPhy::prepare() {
  if (!enabled_ || usecase_ == DsiPhyUsecase::BondedSlave || !have_state_) [[unlikely]] {
    return DsiPhyError::NotReady;
  }
  if (prepared_) return DsiPhyError::None;
  Dsi20nmPllValues v{};
  if (!compute_dsi_20nm_pll(saved_.vco_hz, &v)) [[unlikely]] {
    return DsiPhyError::BadArgument;   // cannot happen: set_rate checked the rate
  }
  driver::IRegisterSpace* const second = usecase_ == DsiPhyUsecase::BondedMaster ? second_pll_ : nullptr;
  // Step 1.
  if (second) common_block_1(*second);
  common_block_1(pll_);
  // Step 2.
  pll_.write32(pll::kSysClkCtrl, 0x40);
  pll_.write32(pll::kIeTrim, 0x0f);
  pll_.write32(pll::kIpTrim, 0x0f);
  pll_.write32(pll::kPllPhselControl, 0x08);
  pll_.write32(pll::kIptatTrimVccaTxSel, 0x0e);
  pll_.write32(pll::kPllBkgKvcoCalEn, 0x08);
  pll_.write32(pll::kSysclkEnSelTxband, 0x4a);
  pll_.write32(pll::kDivRef1, 0x00);
  pll_.write32(pll::kDivRef2, 0x01);
  pll_.write32(pll::kPllCntrl, 0x07);
  pll_.write32(pll::kKvcoCalCntrl, 0x1f);
  pll_.write32(pll::kKvcoCount1, 0x8a);
  pll_.write32(pll::kVrefCfg3, 0x10);
  pll_.write32(pll::kSscEnCenter, 0x00);
  pll_.write32(pll::kFauxEn, 0x0c);
  pll_.write32(pll::kPllRxtxepclkEn, 0x0a);
  pll_.write32(pll::kLowPowerRoControl, 0x0f);
  pll_.write32(pll::kCmnMode, 0x00);
  // Step 3: loop bandwidth.
  pll_.write32(pll::kPllIpSeti, 0x03);
  pll_.write32(pll::kPllCpSeti, 0x3f);
  pll_.write32(pll::kPllIpSetp, 0x03);
  pll_.write32(pll::kPllCpSetp, 0x1f);
  pll_.write32(pll::kPllCrctrl, 0x77);
  // Step 4: the rate.
  pll_.write32(pll::kDivFracStart1, v.div_frac_start1);
  pll_.write32(pll::kDivFracStart2, v.div_frac_start2);
  pll_.write32(pll::kDivFracStart3, v.div_frac_start3);
  pll_.write32(pll::kDecStart1, v.dec_start1);
  pll_.write32(pll::kDecStart2, v.dec_start2);
  pll_.write32(pll::kPlllockCmp1, v.plllock_cmp1);
  pll_.write32(pll::kPlllockCmp2, v.plllock_cmp2);
  pll_.write32(pll::kPlllockCmp3, v.plllock_cmp3);
  pll_.write32(pll::kPlllockCmpEn, 0x01);
  // Steps 5 and 6.
  const bool relock = calibrated_ && locked_vco_hz_ == saved_.vco_hz;
  if (relock) {
    pll_.write32(pll::kKvcoCode, (saved_kvco_ & 0x3f) | 0x20);
    pll_.write32(pll::kPllVcoTune, (saved_tune_ & 0x7f) | 0x80);
    pll_.write32(pll::kResetsmCntrl, 0xac);
    pll_.write32(pll::kPllBkgKvcoCalEn, 0x28);
  } else {
    pll_.write32(pll::kResetsmCntrl, 0x24);
    pll_.write32(pll::kResetsmCntrl2, 0x07);
  }
  const bool locked = start_and_wait();
  if (second) power_down(*second);
  if (!locked) [[unlikely]] {
    locked_vco_hz_ = 0;   // the next prepare calibrates again
    pll_.write32(pll::kPllVcotailEn, 0x02);
    pll_.write32(pll::kResetsmCntrl3, 0x06);
    power_down(pll_);
    return DsiPhyError::Timeout;
  }
  if (!relock) {
    saved_kvco_ = pll_.read32(pll::kCoreKvcoCode);
    saved_tune_ = pll_.read32(pll::kCoreVcoTune);
    calibrated_ = true;
    locked_vco_hz_ = saved_.vco_hz;
  }
  prepared_ = true;
  return DsiPhyError::None;
}

void Dsi20nmPhy::unprepare() {
  if (!prepared_) return;
  pll_.write32(pll::kPllVcotailEn, 0x02);
  pll_.write32(pll::kResetsmCntrl3, 0x06);
  if (usecase_ == DsiPhyUsecase::BondedMaster && second_pll_ != nullptr) power_down(*second_pll_);
  power_down(pll_);
  prepared_ = false;
}

DsiPhyError Dsi20nmPhy::enable(const Dsi20nmPhyRequest& request, DsiPhyTiming* timing_out) {
  const bool slave = request.usecase == DsiPhyUsecase::BondedSlave;
  Dsi20nmPllValues values{};
  if (request.bit_hz == 0 || (!slave && (!dividers_valid(request.dividers) || !compute_dsi_20nm_pll(request.dividers.vco_hz, &values))))
      [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  DsiPhyTiming t{};
  const DsiPhyTimingError te = compute_dsi_phy_timing(DsiPhyTimingVersion::V1, request.bit_hz, request.escape_hz, &t);
  if (te != DsiPhyTimingError::None || !timing_fits(t)) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  // Step 1: the regulator.
  if (request.regulator_ldo_mode) {
    phy_.write32(phyr::kLdoCntrl, 0x1d);
  } else {
    regulator_.write32(reg::kCtrl1, 0x03);
    regulator_.write32(reg::kCtrl2, 0x03);
    regulator_.write32(reg::kCtrl3, 0x00);
    regulator_.write32(reg::kCtrl4, 0x20);
    regulator_.write32(reg::kCalPwrCfg, 0x01);
    phy_.write32(phyr::kLdoCntrl, 0x00);
    regulator_.write32(reg::kCtrl0, 0x03);
  }
  // Step 2.
  phy_.write32(phyr::kStrength0, 0xff);
  const uint32_t test = phy_.read32(phyr::kGlblTestCtrl) & ~phyr::kGlblTestCtrlBitclkHsSel;
  const bool hs_sel = index_ == 1 && request.usecase == DsiPhyUsecase::Standalone;
  phy_.write32(phyr::kGlblTestCtrl, test | (hs_sel ? phyr::kGlblTestCtrlBitclkHsSel : 0u));
  // Step 3: data lanes.
  for (uint32_t i = 0; i < phyr::kLnCount; ++i) {
    const uint32_t base = i * phyr::kLnStride;
    phy_.write32(base + phyr::kLnCfg3, (i >> 1) * 0x40);
    phy_.write32(base + phyr::kLnTestStr0, 0x01);
    phy_.write32(base + phyr::kLnTestStr1, 0x46);
    phy_.write32(base + phyr::kLnCfg0, 0x02);
    phy_.write32(base + phyr::kLnCfg1, 0xa0);
    phy_.write32(base + phyr::kLnCfg4, kDataLaneCfg4[i]);
  }
  // Step 4: the clock lane.
  phy_.write32(phyr::kLnckCfg3, 0x80);
  phy_.write32(phyr::kLnckTestStr0, 0x01);
  phy_.write32(phyr::kLnckTestStr1, 0x46);
  phy_.write32(phyr::kLnckCfg0, 0x00);
  phy_.write32(phyr::kLnckCfg1, 0xa0);
  phy_.write32(phyr::kLnckCfg2, 0x00);
  phy_.write32(phyr::kLnckCfg4, 0x00);
  // Step 5: the version 1 timings, then the PHY on.
  const auto u8 = [](int32_t v) { return static_cast<uint32_t>(v) & 0xff; };
  phy_.write32(phyr::kTimingCtrl0, u8(t.clk_zero));
  phy_.write32(phyr::kTimingCtrl1, u8(t.clk_trail));
  phy_.write32(phyr::kTimingCtrl2, u8(t.clk_prepare));
  phy_.write32(phyr::kTimingCtrl3, (static_cast<uint32_t>(t.clk_zero) & 0x100) ? phyr::kTimingCtrl3ClkZero8 : 0u);
  phy_.write32(phyr::kTimingCtrl4, u8(t.hs_exit));
  phy_.write32(phyr::kTimingCtrl5, u8(t.hs_zero));
  phy_.write32(phyr::kTimingCtrl6, u8(t.hs_prepare));
  phy_.write32(phyr::kTimingCtrl7, u8(t.hs_trail));
  phy_.write32(phyr::kTimingCtrl8, u8(t.hs_rqst));
  phy_.write32(phyr::kTimingCtrl9, field(t.ta_go, phyr::kTimingCtrl9TaGoShift, 3) | field(t.ta_sure, phyr::kTimingCtrl9TaSureShift, 3));
  phy_.write32(phyr::kTimingCtrl10, field(t.ta_get, phyr::kTimingCtrl10TaGetShift, 3));
  phy_.write32(phyr::kTimingCtrl11, 0);
  phy_.write32(phyr::kCtrl1, 0);
  phy_.write32(phyr::kStrength1, 0x06);
  io_store_barrier();
  phy_.write32(phyr::kCtrl0, 0x7f);
  usecase_ = request.usecase;
  enabled_ = true;
  prepared_ = false;
  if (!slave) {
    const DsiPhyError e = set_rate(request.dividers);
    if (e != DsiPhyError::None) [[unlikely]] {
      disable();
      return e;
    }
  }
  if (timing_out) *timing_out = t;
  return DsiPhyError::None;
}

void Dsi20nmPhy::disable() {
  phy_.write32(phyr::kCtrl0, 0);
  regulator_.write32(reg::kCalPwrCfg, 0);
  io_store_barrier();
  enabled_ = false;
  prepared_ = false;
}

}  // namespace hardware::qcom_display
