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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhy14nm.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

namespace {

namespace cmnr = dsi_reg::dsi_14nm_phy_cmn;
namespace lnr = dsi_reg::dsi_14nm_phy;
namespace pll = dsi_reg::dsi_14nm_phy_pll;

constexpr Dsi14nmPhyConfig kConfigs[] = {
    {"msm8996", {0x994400, 0x996400}, 2, "vcca", 17'000},
    {"sdm660", {0xc994400, 0xc996400}, 2, "vcca", 73'400},
    {"msm8953", {0x1a94400, 0x1a96400}, 2, "vcca", 17'000},
    {"qcm2290", {0x5e94400, 0}, 1, nullptr, 0},
    {"sm6150", {0xae94400, 0}, 1, "vdda", 36'000},
};

// CMN_CLK_CFG0: N1 in [3:0] (Algorithms 2.3), N2 in [7:4]. The DsiRegisters companion gives DIV_CTRL_3_0 at shift 4 like
// DIV_CTRL_7_4, which contradicts the field's own name and 2.3; the companion is wrong there (status file, open gaps).
constexpr uint32_t kClkCfg0N1Mask = 0x0f, kClkCfg0N2Shift = 4, kClkCfg0N2Mask = 0xf0;
static_assert(cmnr::kClkCfg0DivCtrl74Shift == kClkCfg0N2Shift && cmnr::kClkCfg0DivCtrl74Mask == kClkCfg0N2Mask);

constexpr uint32_t kClockLane = 4;
constexpr uint32_t kLockReads = 15, kLockIntervalUs = 1000;
constexpr uint32_t kReadyLocked = 1u << 5, kReadyReady = 1u << 0;   // RESET_SM_READY_STATUS
constexpr uint32_t kPlllockCnt = 1;                                 // duration 256 reference cycles

constexpr uint64_t ceil_div_u(uint64_t a, uint64_t b) { return a / b + (a % b != 0); }

bool timing_fits(const DsiPhyTiming& t) {
  const int32_t eight[] = {t.clk_zero, t.clk_prepare, t.clk_trail, t.hs_zero, t.hs_prepare, t.hs_trail, t.hs_rqst, t.hs_rqst_ckln, t.hs_exit};
  bool ok = true;
  for (const int32_t v : eight) ok &= static_cast<uint32_t>(v) <= 0xff;   // a negative count wraps above 0xff: rejected too
  ok &= t.hs_prep_dly <= 3 && t.hs_prep_dly_ckln <= 3;                      // LN_CFG0 PREPARE_DLY [7:6]
  ok &= static_cast<uint32_t>(t.clk_pre) <= 63 && static_cast<uint32_t>(t.clk_post) <= 63;   // the host's 6-bit CLKOUT fields
  return ok;
}

bool dividers_valid(const Dsi14nmDividers& d) {
  return d.n1 >= 1 && d.n1 <= 15 && d.n2 >= 1 && d.n2 <= 15 && d.vco_hz >= kDsi14nmVcoMinHz && d.vco_hz <= kDsi14nmVcoMaxHz;
}

bool ssc_valid(const Dsi14nmSsc& s) {
  // SSC_PER needs frequency / 500 >= 1; SSC_ADJ_PER has 10 bits.
  return !s.enable || (s.frequency_hz >= 500 && s.adjust_period <= 0x3ff);
}

}  // namespace

const Dsi14nmPhyConfig* find_dsi_14nm_phy_config(StringView name) {
  if (name.empty()) [[unlikely]] return nullptr;
  if (name.equals_ignore_case(StringView("sm6125"))) return &kConfigs[3];   // the QCM2290 row
  for (const Dsi14nmPhyConfig& config : kConfigs) {
    if (name.equals_ignore_case(StringView(config.name))) return &config;
  }
  return nullptr;
}

int32_t dsi_14nm_phy_index(const Dsi14nmPhyConfig& config, uint64_t base) {
  for (uint32_t i = 0; i < config.io_count && i < 2; ++i) {
    if (config.io_start[i] == base) return static_cast<int32_t>(i);
  }
  return -1;
}

DsiPhyError choose_dsi_14nm_dividers(uint64_t byte_hz, uint64_t pixel_hz, Dsi14nmDividers* out) {
  if (out == nullptr || byte_hz == 0 || pixel_hz == 0 || byte_hz > kDsi14nmVcoMaxHz / 8) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  Dsi14nmDividers d{};
  for (uint32_t n1 = 1; n1 <= 15; ++n1) {
    const uint64_t vco = byte_hz * 8 * n1;
    if (vco >= kDsi14nmVcoMinHz && vco <= kDsi14nmVcoMaxHz) {
      d.vco_hz = vco;
      d.n1 = static_cast<uint8_t>(n1);
      break;
    }
  }
  if (d.vco_hz == 0) [[unlikely]] {
    return DsiPhyError::BadArgument;   // below 1.3 GHz / 120 the byte clock cannot be made
  }
  const uint64_t parent = d.vco_hz / d.n1 / 2;
  if (pixel_hz > parent) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  const uint64_t n2 = ceil_div_u(parent, pixel_hz);
  if (n2 > 15) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  d.n2 = static_cast<uint8_t>(n2);
  d.byte_hz = d.vco_hz / d.n1 / 8;
  d.pixel_hz = parent / n2;
  *out = d;
  return DsiPhyError::None;
}

uint32_t dsi_14nm_kvco_slope(uint64_t vco_hz) {
  if (vco_hz > kDsi14nmVcoMinHz && vco_hz <= 1'800'000'000) return 600;
  if (vco_hz > 1'800'000'000 && vco_hz < 2'300'000'000) return 400;
  if (vco_hz > 2'300'000'000 && vco_hz < kDsi14nmVcoMaxHz) return 280;
  return 0;
}

bool compute_dsi_14nm_pll(uint64_t vco_hz, const Dsi14nmSsc& ssc, Dsi14nmPllValues* out) {
  if (out == nullptr || vco_hz < kDsi14nmVcoMinHz || vco_hz > kDsi14nmVcoMaxHz || !ssc_valid(ssc)) [[unlikely]] {
    return false;
  }
  constexpr uint64_t kMultiplier = uint64_t{1} << 20;
  Dsi14nmPllValues v{};
  const uint64_t dec_x = vco_hz * kMultiplier / kDsi14nmRefHz;   // at most 2.6e9 * 2^20 < 2^62
  v.dec_start = static_cast<uint32_t>(dec_x >> 20);
  v.div_frac_start = static_cast<uint32_t>(dec_x & (kMultiplier - 1));
  v.plllock_cnt = kPlllockCnt;
  constexpr uint64_t kDuration = 256;   // plllock_cnt 1 (0 -> 1024, 2 -> 128, 3 -> 32)
  v.plllock_cmp = static_cast<uint32_t>(kDuration * dec_x / kMultiplier / 10);
  constexpr uint64_t kMeasureTime = 5;
  v.vco_div_ref = static_cast<uint32_t>(((kDsi14nmRefHz * kMeasureTime / 1'000'000) & 0x3ff) - 2);
  v.vco_count = static_cast<uint32_t>(vco_hz / 1'000'000 * kMeasureTime / 10);
  v.kvco_div_ref = static_cast<uint32_t>(((kDsi14nmRefHz * kMeasureTime / 1'000'000) & 0x3ff) - 1);
  v.kvco_count = dsi_14nm_kvco_slope(vco_hz) * 2 / 100 * kMeasureTime;
  if (ssc.enable) {
    const uint64_t period = kDsi14nmRefHz / 1000;
    v.ssc_period = static_cast<uint32_t>(ceil_div_u(period, ssc.frequency_hz / 500) - 1);
    uint64_t step = vco_hz / (kDsi14nmRefHz / 1000);
    step <<= 20;
    step /= 1000;
    step *= ssc.spread;
    step /= 1000;
    step *= uint64_t{ssc.adjust_period} + 1;
    step = ceil_div_u(step, uint64_t{v.ssc_period} + 1);
    v.ssc_step_size = static_cast<uint32_t>(step & 0xffff);
  }
  *out = v;
  return true;
}

uint64_t dsi_14nm_vco_from_registers(uint32_t dec_start, uint32_t div_frac_start) {
  const uint64_t frac = div_frac_start & 0xfffff;
  return kDsi14nmRefHz * (dec_start & 0xff) + ((kDsi14nmRefHz * frac) >> 20);
}

// ---- Dsi14nmPhy ----

void Dsi14nmPhy::set_lane_timing(uint32_t lane, const DsiPhyTiming& t) {
  const bool clock = lane == kClockLane;
  const uint32_t base = lane * lnr::kLnStride;
  const auto u8 = [](int32_t v) { return static_cast<uint32_t>(v) & 0xff; };
  lanes_.write32(base + lnr::kLnTimingCtrl4, u8(t.hs_exit));
  lanes_.write32(base + lnr::kLnTimingCtrl5, u8(clock ? t.clk_zero : t.hs_zero));
  lanes_.write32(base + lnr::kLnTimingCtrl6, u8(clock ? t.clk_prepare : t.hs_prepare));
  lanes_.write32(base + lnr::kLnTimingCtrl7, u8(clock ? t.clk_trail : t.hs_trail));
  lanes_.write32(base + lnr::kLnTimingCtrl8, u8(clock ? t.hs_rqst_ckln : t.hs_rqst));
  lanes_.write32(base + lnr::kLnCfg0, field(clock ? t.hs_prep_dly_ckln : t.hs_prep_dly, lnr::kLnCfg0PrepareDlyShift, 2));
  lanes_.write32(base + lnr::kLnCfg1, (clock ? t.hs_halfbyte_en_ckln : t.hs_halfbyte_en) ? lnr::kLnCfg1HalfbyteclkEn : 0u);
  lanes_.write32(base + lnr::kLnTimingCtrl9, field(t.ta_go, lnr::kLnTimingCtrl9TaGoShift, 3) | field(t.ta_sure, lnr::kLnTimingCtrl9TaSureShift, 3));
  lanes_.write32(base + lnr::kLnTimingCtrl10, field(t.ta_get, lnr::kLnTimingCtrl10TaGetShift, 3));
  lanes_.write32(base + lnr::kLnTimingCtrl11, 0xa0);   // TRIG3 command
}

void Dsi14nmPhy::commit(const Dsi14nmPllValues& v, const Dsi14nmSsc& ssc) {
  cmn_.write32(cmnr::kLdoCntrl, 0x3c);
  // The common, frequency-independent block.
  pll_.write32(pll::kSysclkEnReset, 0);
  pll_.write32(pll::kTxclkEn, 1);
  pll_.write32(pll::kResetsmCntrl, 48);
  pll_.write32(pll::kResetsmCntrl2, 4 << 3);   // bandgap timer
  pll_.write32(pll::kResetsmCntrl5, 5);        // PLL wake-up timer
  pll_.write32(pll::kVcoDivRef1, v.vco_div_ref & 0xff);
  pll_.write32(pll::kVcoDivRef2, (v.vco_div_ref >> 8) & 0x3);
  pll_.write32(pll::kKvcoDivRef1, v.kvco_div_ref & 0xff);
  pll_.write32(pll::kKvcoDivRef2, (v.kvco_div_ref >> 8) & 0x3);
  pll_.write32(pll::kPllMisc1, 16);
  pll_.write32(pll::kIeTrim, 4);
  pll_.write32(pll::kIpTrim, 4);
  pll_.write32(pll::kCpSetCur, 0x09);
  pll_.write32(pll::kPllIcpcset, 0);
  pll_.write32(pll::kPllIcpmset, 0);
  pll_.write32(pll::kPllIcpSet, 0x24);
  pll_.write32(pll::kPllLpf1, 0x1b);
  pll_.write32(pll::kIptatTrim, 7);
  pll_.write32(pll::kPllCrctrl, 0x12);
  // Software reset: stop the PLL, pulse CMN_CTRL_1 bit 5.
  cmn_.write32(cmnr::kPllCntrl, 0);
  cmn_.write32(cmnr::kCtrl1, 0x20);
  time_.delay_us(10);
  io_store_barrier();
  cmn_.write32(cmnr::kCtrl1, 0);
  io_store_barrier();
  cmn_.write32(cmnr::kClkCfg1, cmnr::kClkCfg1DsiclkSel);   // the /2 path of the pixel mux
  cmn_.write32(cmnr::kCtrl0, 0xff);
  // The frequency registers.
  pll_.write32(pll::kDecStart, v.dec_start & 0xff);
  pll_.write32(pll::kDivFracStart1, v.div_frac_start & 0xff);
  pll_.write32(pll::kDivFracStart2, (v.div_frac_start >> 8) & 0xff);
  pll_.write32(pll::kDivFracStart3, (v.div_frac_start >> 16) & 0xf);
  pll_.write32(pll::kPlllockCmp1, v.plllock_cmp & 0xff);
  pll_.write32(pll::kPlllockCmp2, (v.plllock_cmp >> 8) & 0xff);
  pll_.write32(pll::kPlllockCmp3, (v.plllock_cmp >> 16) & 0x3);
  pll_.write32(pll::kPlllockCmpEn, static_cast<uint32_t>(v.plllock_cnt) << 1);
  pll_.write32(pll::kVcoCount1, v.vco_count & 0xff);
  pll_.write32(pll::kVcoCount2, (v.vco_count >> 8) & 0xff);
  pll_.write32(pll::kKvcoCount1, v.kvco_count & 0xff);
  pll_.write32(pll::kKvcoCount2, (v.kvco_count >> 8) & 0x3);
  pll_.write32(pll::kPllLpf2Postdiv, 3);   // the VCO's internal post-divider stays at 1 (high nibble 0)
  if (ssc.enable) {
    pll_.write32(pll::kSscAdjPer1, ssc.adjust_period & 0xff);
    pll_.write32(pll::kSscAdjPer2, (ssc.adjust_period >> 8) & 0x3);
    pll_.write32(pll::kSscPer1, v.ssc_period & 0xff);
    pll_.write32(pll::kSscPer2, (v.ssc_period >> 8) & 0xff);
    pll_.write32(pll::kSscStepSize1, v.ssc_step_size & 0xff);
    pll_.write32(pll::kSscStepSize2, (v.ssc_step_size >> 8) & 0xff);
    pll_.write32(pll::kSscEnCenter, 1u | (ssc.center ? 2u : 0u));
  } else {
    pll_.write32(pll::kSscEnCenter, 0);   // a rate set after one with spread spectrum must not keep it
  }
  io_store_barrier();
}

void Dsi14nmPhy::write_dividers(uint8_t n1, uint8_t n2) {
  const uint32_t value = (cmn_.read32(cmnr::kClkCfg0) & ~(kClkCfg0N1Mask | kClkCfg0N2Mask)) | (n1 & kClkCfg0N1Mask) |
                         ((static_cast<uint32_t>(n2) << kClkCfg0N2Shift) & kClkCfg0N2Mask);
  cmn_.write32(cmnr::kClkCfg0, value);
  if (usecase_ == DsiPhyUsecase::BondedMaster && slave_ != nullptr) slave_->cmn_.write32(cmnr::kClkCfg0, value);
}

DsiPhyError Dsi14nmPhy::set_rate(const Dsi14nmDividers& d, const Dsi14nmSsc& ssc) {
  if (!enabled_ || usecase_ == DsiPhyUsecase::BondedSlave) [[unlikely]] {
    return DsiPhyError::NotReady;
  }
  Dsi14nmPllValues v{};
  if (!dividers_valid(d) || !compute_dsi_14nm_pll(d.vco_hz, ssc, &v)) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  commit(v, ssc);
  write_dividers(d.n1, d.n2);
  saved_ = d;
  ssc_ = ssc;
  have_state_ = true;
  return DsiPhyError::None;
}

bool Dsi14nmPhy::poll_status(uint32_t bit) {
  for (uint32_t i = 0; i < kLockReads; ++i) {
    if (pll_.read32(pll::kResetSmReadyStatus) & bit) return true;
    time_.delay_us(kLockIntervalUs);
  }
  return false;
}

DsiPhyError Dsi14nmPhy::prepare() {
  if (!enabled_ || usecase_ == DsiPhyUsecase::BondedSlave || !have_state_) [[unlikely]] {
    return DsiPhyError::NotReady;
  }
  if (prepared_) return DsiPhyError::None;
  pll_.write32(pll::kVrefCfg1, 0x10);
  cmn_.write32(cmnr::kPllCntrl, cmnr::kPllCntrlPllStart);
  if (!poll_status(kReadyLocked) || !poll_status(kReadyReady)) [[unlikely]] {
    cmn_.write32(cmnr::kPllCntrl, 0);
    return DsiPhyError::Timeout;
  }
  prepared_ = true;
  return DsiPhyError::None;
}

void Dsi14nmPhy::unprepare() {
  if (!prepared_) return;
  cmn_.write32(cmnr::kPllCntrl, 0);
  prepared_ = false;
}

void Dsi14nmPhy::save_state() {
  if (!have_state_) return;
  const uint32_t value = cmn_.read32(cmnr::kClkCfg0);
  const uint8_t n1 = static_cast<uint8_t>(value & kClkCfg0N1Mask);
  const uint8_t n2 = static_cast<uint8_t>((value & kClkCfg0N2Mask) >> kClkCfg0N2Shift);
  // A register that reads 0 (already collapsed) keeps the dividers of the last set-rate.
  if (n1 != 0 && n2 != 0) {
    saved_.n1 = n1;
    saved_.n2 = n2;
    saved_.byte_hz = saved_.vco_hz / n1 / 8;
    saved_.pixel_hz = saved_.vco_hz / n1 / 2 / n2;
  }
}

DsiPhyError Dsi14nmPhy::restore_state() {
  if (!have_state_) [[unlikely]] {
    return DsiPhyError::NotReady;
  }
  const Dsi14nmDividers d = saved_;
  return set_rate(d, ssc_);
}

DsiPhyError Dsi14nmPhy::enable(const Dsi14nmPhyRequest& request, DsiPhyTiming* timing_out) {
  const bool slave = request.usecase == DsiPhyUsecase::BondedSlave;
  Dsi14nmPllValues values{};
  if (request.bit_hz == 0 || (request.usecase == DsiPhyUsecase::BondedMaster && slave_ == nullptr) ||
      (!slave && (!dividers_valid(request.dividers) || !compute_dsi_14nm_pll(request.dividers.vco_hz, request.ssc, &values)))) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  DsiPhyTiming t{};
  const DsiPhyTimingError te = compute_dsi_phy_timing(DsiPhyTimingVersion::V2, request.bit_hz, request.escape_hz, &t);
  if (te == DsiPhyTimingError::OutOfRange) [[unlikely]] {
    return DsiPhyError::OutOfRange;
  }
  if (te != DsiPhyTimingError::None || !timing_fits(t)) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  // Step 2.
  uint32_t ldo = 0x1c;
  if (request.usecase != DsiPhyUsecase::Standalone) ldo |= field(32, cmnr::kLdoCntrlVregCtrlShift, 6);
  cmn_.write32(cmnr::kLdoCntrl, ldo);
  cmn_.write32(cmnr::kGlblTestCtrl, 1);
  // Step 3: four data lanes and the clock lane.
  for (uint32_t lane = 0; lane < lnr::kLnCount; ++lane) {
    const bool clock = lane == kClockLane;
    const uint32_t base = lane * lnr::kLnStride;
    lanes_.write32(base + lnr::kLnVregCntrl, 0x1d);
    lanes_.write32(base + lnr::kLnStrengthCtrl0, 0xff);
    lanes_.write32(base + lnr::kLnStrengthCtrl1, clock ? 0x00 : 0x06);
    lanes_.write32(base + lnr::kLnCfg3, clock ? 0x8f : 0x0f);
    lanes_.write32(base + lnr::kLnCfg2, 0x10);
    lanes_.write32(base + lnr::kLnTestDatapath, 0);
    lanes_.write32(base + lnr::kLnTestStr, 0x88);
    set_lane_timing(lane, t);
  }
  // Step 4: PLL stopped, digital block reset.
  cmn_.write32(cmnr::kPllCntrl, 0);
  io_store_barrier();
  cmn_.write32(cmnr::kCtrl1, 0x80);
  io_store_barrier();
  time_.delay_us(100);
  cmn_.write32(cmnr::kCtrl1, 0);
  const uint32_t test = cmn_.read32(cmnr::kGlblTestCtrl) & ~cmnr::kGlblTestCtrlBitclkHsSel;
  cmn_.write32(cmnr::kGlblTestCtrl, test | ((index_ == 1 && slave) ? cmnr::kGlblTestCtrlBitclkHsSel : 0u));
  // Step 5: the use case.
  switch (request.usecase) {
    case DsiPhyUsecase::Standalone: pll_.write32(pll::kClkbuflrEn, 1); break;
    case DsiPhyUsecase::BondedMaster: pll_.write32(pll::kClkbuflrEn, 3); break;
    case DsiPhyUsecase::BondedSlave:
      pll_.write32(pll::kClkbuflrEn, 0);
      pll_.write32(pll::kPllBandgap, 3);
      break;
  }
  // Step 6.
  cmn_.write32(cmnr::kCtrl0, 0xff);
  usecase_ = request.usecase;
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

void Dsi14nmPhy::disable() {
  cmn_.write32(cmnr::kGlblTestCtrl, 0);
  cmn_.write32(cmnr::kCtrl0, 0);
  io_store_barrier();
  enabled_ = false;
  prepared_ = false;
}

}  // namespace hardware::qcom_display
