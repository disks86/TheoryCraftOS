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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhy7nm.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

namespace {

namespace cmn = dsi_reg::dsi_7nm_phy_cmn;
namespace lane = dsi_reg::dsi_7nm_phy;
namespace pll = dsi_reg::dsi_7nm_phy_pll;

constexpr uint64_t kMHz = 1'000'000;
constexpr uint64_t kRefHz = 19'200'000;               // 2.1 reference clock
constexpr uint64_t kFracScale = uint64_t{1} << 18;    // 18 fraction bits
constexpr uint32_t kFracMask = 0x3ffff;

using G = Dsi7nmGeneration;

// 7.9, in its order.
constexpr Dsi7nmPhyConfig kConfigs[] = {
    {"7nm", G::V4_1, {0xae94400, 0xae96400}, 2, 600 * kMHz, 5000 * kMHz},
    {"sm6375", G::V4_1, {0x5e94400, 0}, 1, 600 * kMHz, 5000 * kMHz},
    {"sm8150", G::V4_0, {0xae94400, 0xae96400}, 2, 1000 * kMHz, 3500 * kMHz},
    {"sc7280", G::V4_1, {0xae94400, 0}, 1, 600 * kMHz, 5000 * kMHz},
    {"sm8350", G::V4_2, {0xae94400, 0xae96400}, 2, 600 * kMHz, 5000 * kMHz},
    {"sa8775p", G::V4_2, {0xae94400, 0xae96400}, 2, 600 * kMHz, 5000 * kMHz},
    {"sm8450", G::V4_3, {0xae94400, 0xae96400}, 2, 600 * kMHz, 5000 * kMHz},
    {"sm8550", G::V5_2, {0xae95000, 0xae97000}, 2, 600 * kMHz, 5000 * kMHz},
    {"sm8650", G::V5_2, {0xae95000, 0xae97000}, 2, 600 * kMHz, 5000 * kMHz},
    {"sar2130p", G::V5_2, {0xae95000, 0xae97000}, 2, 600 * kMHz, 5000 * kMHz},
    {"milos", G::V5_2, {0xae95000, 0}, 1, 600 * kMHz, 5000 * kMHz},
    {"sm8750", G::V7_2, {0xae95000, 0xae97000}, 2, 600 * kMHz, 5000 * kMHz},
    {"kaanapali", G::V7_2, {0x9ac1000, 0x9ac4000}, 2, 600 * kMHz, 5000 * kMHz},
};

// V7_2 PLL_CLOCK_INVERTERS_1 (2.1): the first row whose limit lies above the VCO rate.
struct InverterStep {
  uint64_t below_hz;
  uint8_t value;
};
constexpr InverterStep kV72Inverters[] = {
    {163 * kMHz, 0xa0}, {175 * kMHz, 0x20}, {325 * kMHz, 0xa0}, {350 * kMHz, 0x20}, {650 * kMHz, 0xa0},
    {700 * kMHz, 0x20}, {1300 * kMHz, 0xa0}, {2500 * kMHz, 0x20}, {4000 * kMHz, 0x00},
};

uint8_t clock_inverters(G generation, uint64_t vco) {
  switch (generation) {
    case G::V4_0: return 0x28;
    case G::V4_1: return vco <= 1000 * kMHz ? 0xa0 : vco <= 2500 * kMHz ? 0x20 : vco <= 3020 * kMHz ? 0x00 : 0x40;
    case G::V4_2:
    case G::V4_3: return vco <= 1000 * kMHz ? 0xa0 : vco <= 2500 * kMHz ? 0x20 : vco <= 3500 * kMHz ? 0x00 : 0x40;
    case G::V5_2: return vco <= 1300 * kMHz ? 0xa0 : vco <= 2500 * kMHz ? 0x20 : vco <= 4000 * kMHz ? 0x00 : 0x40;
    case G::V7_2:
      for (const InverterStep& step : kV72Inverters) {
        if (vco < step.below_hz) return step.value;
      }
      return 0x40;
  }
  return 0x28;
}

uint8_t vco_config(G generation, uint64_t vco) {
  switch (generation) {
    case G::V4_1: return vco < 1520 * kMHz ? 0x08 : vco < 2990 * kMHz ? 0x01 : 0x00;
    case G::V4_2:
    case G::V4_3: return vco < 1520 * kMHz ? 0x08 : vco >= 2990 * kMHz ? 0x01 : 0x00;
    case G::V5_2:
    case G::V7_2: return vco < 1557 * kMHz ? 0x08 : 0x01;
    case G::V4_0: return 0x00;
  }
  return 0x00;
}

constexpr uint8_t kTxDctrlV40[lane::kLnCount] = {0x00, 0x00, 0x00, 0x04, 0x01};
constexpr uint8_t kTxDctrl[lane::kLnCount] = {0x40, 0x40, 0x40, 0x46, 0x41};
constexpr uint32_t kClockLane = 4;

constexpr uint64_t ceil_div_u(uint64_t a, uint64_t b) { return a / b + (a % b != 0); }

// The pixel divider of 2.1 step 1 over one parent: ceil(parent / pixel), usable when it is 1 .. 15.
bool pixel_divider(uint64_t parent, uint64_t pixel, uint8_t* div, uint64_t* rate) {
  if (parent < pixel) return false;
  const uint64_t d = ceil_div_u(parent, pixel);
  if (d > 15) return false;
  *div = static_cast<uint8_t>(d);
  *rate = ceil_div_u(parent, d);
  return true;
}

bool timing_fits(const DsiPhyTiming& t, bool cphy) {
  const int32_t dphy[] = {t.clk_zero, t.clk_prepare, t.clk_trail, t.hs_exit, t.hs_zero, t.hs_prepare, t.hs_trail, t.hs_rqst, t.clk_pre, t.clk_post};
  const int32_t c[] = {t.hs_exit, t.clk_pre, t.clk_prepare, t.clk_post, t.hs_rqst};
  bool ok = true;
  if (cphy) {
    for (const int32_t v : c) ok &= static_cast<uint32_t>(v) <= 0xff;
  } else {
    for (const int32_t v : dphy) ok &= static_cast<uint32_t>(v) <= 0xff;
  }
  return ok;
}

}  // namespace

const Dsi7nmPhyConfig* find_dsi_7nm_phy_config(StringView name) {
  if (name.empty()) [[unlikely]] return nullptr;
  for (const Dsi7nmPhyConfig& config : kConfigs) {
    if (name.equals_ignore_case(StringView(config.name))) return &config;
  }
  return nullptr;
}

int32_t dsi_7nm_phy_index(const Dsi7nmPhyConfig& config, uint64_t base) {
  for (uint32_t i = 0; i < config.io_count && i < 2; ++i) {
    if (config.io_start[i] == base) return static_cast<int32_t>(i);
  }
  return -1;
}

DsiPhyError choose_dsi_7nm_dividers(const Dsi7nmPhyConfig& config, uint64_t byte_hz, uint64_t pixel_hz, bool cphy, Dsi7nmDividers* out) {
  return choose_dsi_pll_dividers(config.vco_min_hz, config.vco_max_hz, byte_hz, pixel_hz, cphy, out);
}

DsiPhyError choose_dsi_pll_dividers(uint64_t vco_min_hz, uint64_t vco_max_hz, uint64_t byte_hz, uint64_t pixel_hz, bool cphy, Dsi7nmDividers* out) {
  if (out == nullptr || byte_hz == 0 || pixel_hz == 0 || vco_min_hz == 0 || vco_min_hz > vco_max_hz) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  const uint64_t per_byte = cphy ? 7 : 8;
  uint64_t bit = 0;
  if (__builtin_mul_overflow(byte_hz, per_byte, &bit) || bit > vco_max_hz) [[unlikely]] {
    return DsiPhyError::BadArgument;   // the tree cannot reach a bit clock above the VCO's top
  }
  Dsi7nmDividers d{};
  bool found = false;
  for (uint32_t bit_div = 1; bit_div <= 15 && !found; ++bit_div) {
    for (uint32_t log2 = 0; log2 <= 3; ++log2) {
      const uint64_t vco = (bit * bit_div) << log2;   // (bit <= 5 GHz: at most 600 GHz, no wrap)
      if (vco >= vco_min_hz && vco <= vco_max_hz) {
        d.vco_hz = vco, d.bit_div = static_cast<uint8_t>(bit_div), d.out_div_log2 = static_cast<uint8_t>(log2);
        found = true;
        break;
      }
    }
  }
  if (!found) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  const uint64_t out_div = d.vco_hz >> d.out_div_log2;
  const uint64_t pll_bit = out_div / d.bit_div;
  d.byte_hz = pll_bit / per_byte;
  if (cphy) {
    d.dsiclk_sel = 3;
    if (!pixel_divider(out_div * 2 / 7, pixel_hz, &d.pixel_div, &d.pixel_hz)) [[unlikely]] {
      return DsiPhyError::BadArgument;
    }
  } else {
    uint8_t div0 = 0, div1 = 0;
    uint64_t rate0 = 0, rate1 = 0;
    const bool ok0 = pixel_divider(pll_bit, pixel_hz, &div0, &rate0);
    const bool ok1 = pixel_divider(pll_bit / 2, pixel_hz, &div1, &rate1);
    if (!ok0 && !ok1) [[unlikely]] {
      return DsiPhyError::BadArgument;
    }
    const uint64_t miss0 = rate0 > pixel_hz ? rate0 - pixel_hz : pixel_hz - rate0;
    const uint64_t miss1 = rate1 > pixel_hz ? rate1 - pixel_hz : pixel_hz - rate1;
    const bool take1 = ok1 && (!ok0 || miss1 < miss0);
    d.dsiclk_sel = take1 ? 1 : 0;
    d.pixel_div = take1 ? div1 : div0;
    d.pixel_hz = take1 ? rate1 : rate0;
  }
  *out = d;
  return DsiPhyError::None;
}

Dsi7nmPllValues compute_dsi_7nm_pll(Dsi7nmGeneration generation, uint64_t vco_hz) {
  // dec_x = vco * 2^18 / (2 * 19.2 MHz); vco is at most 5 GHz, so the product stays below 2^51.
  const uint64_t dec_x = vco_hz * kFracScale / (2 * kRefHz);
  Dsi7nmPllValues v{};
  v.decimal = static_cast<uint32_t>(dec_x >> 18);
  v.frac = static_cast<uint32_t>(dec_x & kFracMask);
  v.clock_inverters = clock_inverters(generation, vco_hz);
  v.analog_controls_five = (generation != G::V4_0 && vco_hz >= 3100 * kMHz) ? 0x03 : 0x01;
  v.vco_config = vco_config(generation, vco_hz);
  return v;
}

uint64_t dsi_7nm_vco_from_registers(uint32_t decimal, uint32_t frac) {
  return uint64_t{decimal} * (2 * kRefHz) + (2 * kRefHz) * (frac & kFracMask) / kFracScale;
}

bool compute_dsi_7nm_ssc(const Dsi7nmSsc& ssc, uint64_t dec_x, Dsi7nmSscValues* out) {
  if (out == nullptr || ssc.frequency_hz == 0) [[unlikely]] {
    return false;
  }
  const uint64_t rounded = (kRefHz + ssc.frequency_hz / 2) / ssc.frequency_hz;   // round(19.2 MHz / ssc_freq)
  if (rounded < 2) [[unlikely]] {
    return false;
  }
  uint64_t period = rounded / 2 - 1;
  const uint64_t adjust = uint64_t{ssc.adjust_period} + 1;
  period -= (period + 1) % adjust;
  uint64_t step = 0;
  if (__builtin_mul_overflow(dec_x, uint64_t{ssc.offset_ppm}, &step) || __builtin_mul_overflow(step, adjust, &step)) [[unlikely]] {
    return false;
  }
  step = step / (period + 1);
  step = (step + 500'000) / 1'000'000;
  if (period > 0xffff || step > 0xffff || ssc.adjust_period > 0xffff) [[unlikely]] {
    return false;   // the LOW/HIGH register pairs hold 16 bits
  }
  out->period = static_cast<uint32_t>(period);
  out->step_size = static_cast<uint32_t>(step);
  return true;
}

Dsi7nmAnalog dsi_7nm_analog(Dsi7nmGeneration generation, bool cphy, bool lt, uint8_t phy_index) {
  Dsi7nmAnalog a{};
  if (cphy) {
    a = {0x51, 0x55, 0x00, 0x00, 0x11, 0x00, 0x00, 0x17};
  } else {
    a = {static_cast<uint8_t>(lt ? 0x53 : 0x52), 0x5c, 0x00, 0x88, 0x00, 0x00, 0x00, 0x1f};
  }
  switch (generation) {
    case G::V7_2:
      if (cphy) {
        a.vreg_ctrl_0 = phy_index == 0 ? 0x57 : 0x44;
        a.vreg_ctrl_1 = phy_index == 0 ? 0x41 : 0x42;
        a.rescode_top = 0x3d, a.rescode_bot = 0x38;
      } else {
        a.vreg_ctrl_0 = 0x56, a.vreg_ctrl_1 = 0x19;
        a.rescode_top = lt ? 0x3c : 0x03, a.rescode_bot = lt ? 0x38 : 0x3c;
      }
      break;
    case G::V5_2:
      if (cphy) {
        a.vreg_ctrl_0 = 0x45, a.vreg_ctrl_1 = 0x41, a.rescode_top = 0x00, a.rescode_bot = 0x00;
      } else {
        a.vreg_ctrl_0 = 0x44, a.vreg_ctrl_1 = 0x19;
        a.rescode_top = lt ? 0x3c : 0x03, a.rescode_bot = lt ? 0x38 : 0x3c;
      }
      break;
    case G::V4_3:
      a.rescode_top = lt ? 0x3d : 0x01;
      a.rescode_bot = cphy ? (lt ? 0x38 : 0x3b) : (lt ? 0x38 : 0x39);
      break;
    case G::V4_2:
      a.rescode_top = cphy ? (lt ? 0x3d : 0x01) : (lt ? 0x3c : 0x00);
      a.rescode_bot = cphy ? (lt ? 0x38 : 0x3b) : (lt ? 0x38 : 0x39);
      break;
    case G::V4_1:
      if (cphy) {
        a.hstx_str_ctrl_0 = 0x88, a.rescode_top = 0x00, a.rescode_bot = 0x3c;
      } else {
        a.rescode_top = lt ? 0x3d : 0x00, a.rescode_bot = lt ? 0x39 : 0x3c;
      }
      break;
    case G::V4_0:
      if (cphy) {
        a.str_swi_cal_sel = 0x03, a.hstx_str_ctrl_0 = 0x66;
      } else {
        a.vreg_ctrl_0 = lt ? 0x5b : 0x59;
        a.str_swi_cal_sel = lt ? 0x03 : 0x00;
        a.hstx_str_ctrl_0 = lt ? 0x66 : 0x88;
      }
      a.rescode_top = 0x03, a.rescode_bot = 0x3c;
      break;
  }
  return a;
}

// ---- Dsi7nmPhy ----

bool Dsi7nmPhy::uses_refgen_request() const {
  const G g = config_.generation;
  return g == G::V4_3 || g == G::V5_2 || g == G::V7_2;
}

void Dsi7nmPhy::cmn_update(uint32_t offset, uint32_t mask, uint32_t value) {
  cmn_.write32(offset, (cmn_.read32(offset) & ~mask) | (value & mask));
}

void Dsi7nmPhy::pll_update(uint32_t offset, uint32_t mask, uint32_t value) {
  pll_.write32(offset, (pll_.read32(offset) & ~mask) | (value & mask));
}

// 2.1 step 1: the first user switches the bias on, the last one off (250 ns each way, rounded up to 1 us).
void Dsi7nmPhy::bias_on() {
  if (bias_users_++ > 0) return;
  cmn_update(cmn::kCtrl0, cmn::kCtrl0PllShutdownb, cmn::kCtrl0PllShutdownb);
  pll_.write32(pll::kSystemMuxes, 0xc0);
  time_.delay_us(1);
}

void Dsi7nmPhy::bias_off() {
  if (bias_users_ <= 0) [[unlikely]] {
    bias_users_ = 0;
    return;
  }
  if (--bias_users_ > 0) return;
  cmn_update(cmn::kCtrl0, cmn::kCtrl0PllShutdownb, 0);
  pll_.write32(pll::kSystemMuxes, 0);
  time_.delay_us(1);
}

void Dsi7nmPhy::commit(const Dsi7nmPllValues& v, bool cphy) {
  pll_.write32(pll::kCoreInputOverride, 0x12);
  pll_.write32(pll::kDecimalDivStart1, v.decimal);
  pll_.write32(pll::kFracDivStartLow1, v.frac & 0xff);
  pll_.write32(pll::kFracDivStartMid1, (v.frac >> 8) & 0xff);
  pll_.write32(pll::kFracDivStartHigh1, (v.frac >> 16) & 0x3);
  pll_.write32(pll::kPllLockdetRate1, 0x40);
  pll_.write32(pll::kPllLockDelay, 0x06);
  pll_.write32(pll::kCmode1, cphy ? 0x00 : 0x10);
  pll_.write32(pll::kClockInverters1, v.clock_inverters);
}

void Dsi7nmPhy::frequency_independent(const Dsi7nmPllValues& v) {
  const bool v40 = config_.generation == G::V4_0;
  pll_.write32(pll::kAnalogControlsFive1, v.analog_controls_five);
  pll_.write32(pll::kVcoConfig1, v.vco_config);
  pll_.write32(pll::kAnalogControlsFive, 0x01);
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
  pll_.write32(pll::kPllPropGainRate1, 0x0a);
  pll_.write32(pll::kPllBandSelRate1, 0xc0);
  pll_.write32(pll::kPllIntGainIfiltBand1, 0x84);
  pll_.write32(pll::kPllIntGainIfiltBand1, 0x82);
  pll_.write32(pll::kPllFlIntGainPfiltBand1, 0x4c);
  pll_.write32(pll::kPllLockOverride, 0x80);
  pll_.write32(pll::kPfilt, 0x29);
  pll_.write32(pll::kPfilt, 0x2f);
  pll_.write32(pll::kIfilt, 0x2a);
  pll_.write32(pll::kIfilt, v40 ? 0x22 : 0x3f);
  if (!v40) {
    pll_.write32(pll::kPerfOptimize, 0x22);
    if (usecase_ == DsiPhyUsecase::BondedMaster && slave_ != nullptr) slave_->pll_.write32(pll::kPerfOptimize, 0x22);
  }
}

void Dsi7nmPhy::write_dividers(const Dsi7nmDividers& d) {
  pll_update(pll::kPllOutdivRate, 0x3, d.out_div_log2);
  cmn_update(cmn::kClkCfg0, cmn::kClkCfg0DivCtrl30Mask, uint32_t{d.bit_div} << cmn::kClkCfg0DivCtrl30Shift);
  cmn_update(cmn::kClkCfg1, cmn::kClkCfg1DsiclkSelMask, uint32_t{d.dsiclk_sel} << cmn::kClkCfg1DsiclkSelShift);
  cmn_update(cmn::kClkCfg0, cmn::kClkCfg0DivCtrl74Mask, uint32_t{d.pixel_div} << cmn::kClkCfg0DivCtrl74Shift);
}

bool Dsi7nmPhy::valid(const Dsi7nmDividers& d) const {
  return d.vco_hz >= config_.vco_min_hz && d.vco_hz <= config_.vco_max_hz && d.out_div_log2 <= 3 && d.bit_div >= 1 && d.bit_div <= 15 &&
         d.pixel_div >= 1 && d.pixel_div <= 15 && d.dsiclk_sel <= 3;
}

// 2.1 set-rate steps 1 to 5.
DsiPhyError Dsi7nmPhy::program_vco(uint64_t vco_hz, bool cphy, const Dsi7nmSsc& ssc) {
  const Dsi7nmPllValues v = compute_dsi_7nm_pll(config_.generation, vco_hz);
  Dsi7nmSscValues spread{};
  if (ssc.enable && !compute_dsi_7nm_ssc(ssc, (uint64_t{v.decimal} << 18) + v.frac, &spread)) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  bias_on();
  commit(v, cphy);
  frequency_independent(v);
  if (ssc.enable) {
    pll_.write32(pll::kSscStepsizeLow1, spread.step_size & 0xff);
    pll_.write32(pll::kSscStepsizeHigh1, (spread.step_size >> 8) & 0xff);
    pll_.write32(pll::kSscDivPerLow1, spread.period & 0xff);
    pll_.write32(pll::kSscDivPerHigh1, (spread.period >> 8) & 0xff);
    pll_.write32(pll::kSscAdjperLow1, ssc.adjust_period & 0xff);
    pll_.write32(pll::kSscAdjperHigh1, (ssc.adjust_period >> 8) & 0xff);
    pll_.write32(pll::kSscControl, (1u << 1) | (ssc.center ? 1u : 0u));
  }
  bias_off();
  return DsiPhyError::None;
}

DsiPhyError Dsi7nmPhy::set_rate(const Dsi7nmDividers& d, bool cphy, const Dsi7nmSsc& ssc) {
  if (!valid(d) || (cphy && d.dsiclk_sel != 3) || (!cphy && d.dsiclk_sel > 1)) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  const DsiPhyError e = program_vco(d.vco_hz, cphy, ssc);
  if (e != DsiPhyError::None) [[unlikely]] {
    return e;
  }
  write_dividers(d);
  cphy_ = cphy;
  ssc_ = ssc;
  saved_ = d;
  have_state_ = true;
  return DsiPhyError::None;
}

void Dsi7nmPhy::digital_reset() {
  cmn_.write32(cmn::kGlblDigtopSpare4, 1);
  cmn_.write32(cmn::kGlblDigtopSpare4, 0);
}

void Dsi7nmPhy::enable_global_clock() {
  cmn_.write32(cmn::kCtrl3, 0x04);
  cmn_update(cmn::kClkCfg1, cmn::kClkCfg1ClkEn | cmn::kClkCfg1ClkEnSel, cmn::kClkCfg1ClkEn | cmn::kClkCfg1ClkEnSel);
}

DsiPhyError Dsi7nmPhy::prepare() {
  if (!enabled_ || usecase_ == DsiPhyUsecase::BondedSlave) [[unlikely]] {
    return DsiPhyError::NotReady;   // the slave's bit clock comes from the master's PLL
  }
  Dsi7nmPhy* const slave = usecase_ == DsiPhyUsecase::BondedMaster ? slave_ : nullptr;
  bias_on();
  if (slave) slave->bias_on();
  cmn_.write32(cmn::kPllCntrl, 1);
  if (!pll_.poll32(pll::kCommonStatusOne, 1, 1, time_, kLockTimeoutUs, kLockPollUs)) [[unlikely]] {
    cmn_.write32(cmn::kPllCntrl, 0);
    if (slave) slave->bias_off();
    bias_off();
    return DsiPhyError::Timeout;
  }
  digital_reset();
  if (slave) slave->digital_reset();
  enable_global_clock();
  if (slave) slave->enable_global_clock();
  cmn_.write32(cmn::kRbufCtrl, 1);
  if (slave) slave->cmn_.write32(cmn::kRbufCtrl, 1);
  prepared_ = true;
  return DsiPhyError::None;
}

void Dsi7nmPhy::unprepare() {
  if (!prepared_) return;
  Dsi7nmPhy* const slave = usecase_ == DsiPhyUsecase::BondedMaster ? slave_ : nullptr;
  Dsi7nmPhy* const phys[] = {this, slave};
  for (Dsi7nmPhy* phy : phys) {
    if (phy == nullptr) continue;
    phy->cmn_update(cmn::kClkCfg1, cmn::kClkCfg1ClkEn, 0);
    phy->cmn_.write32(cmn::kPllCntrl, 0);
    phy->cmn_.write32(cmn::kRbufCtrl, 0);
    phy->bias_off();
  }
  prepared_ = false;
}

void Dsi7nmPhy::save_state() {
  bias_on();
  Dsi7nmDividers d{};
  d.out_div_log2 = static_cast<uint8_t>(pll_.read32(pll::kPllOutdivRate) & 0x3);
  const uint32_t cfg0 = cmn_.read32(cmn::kClkCfg0);
  d.bit_div = static_cast<uint8_t>((cfg0 & cmn::kClkCfg0DivCtrl30Mask) >> cmn::kClkCfg0DivCtrl30Shift);
  d.pixel_div = static_cast<uint8_t>((cfg0 & cmn::kClkCfg0DivCtrl74Mask) >> cmn::kClkCfg0DivCtrl74Shift);
  d.dsiclk_sel = static_cast<uint8_t>((cmn_.read32(cmn::kClkCfg1) & cmn::kClkCfg1DsiclkSelMask) >> cmn::kClkCfg1DsiclkSelShift);
  // The rate of the last set-rate; a PLL this driver never set (the firmware's) is read back from its start values.
  d.vco_hz = have_state_ ? saved_.vco_hz
                         : dsi_7nm_vco_from_registers(pll_.read32(pll::kDecimalDivStart1) & 0xff,
                                                      (pll_.read32(pll::kFracDivStartLow1) & 0xff) |
                                                          ((pll_.read32(pll::kFracDivStartMid1) & 0xff) << 8) |
                                                          ((pll_.read32(pll::kFracDivStartHigh1) & 0x3) << 16));
  bias_off();
  saved_ = d;
  have_state_ = true;
}

DsiPhyError Dsi7nmPhy::restore_state() {
  if (!have_state_) [[unlikely]] {
    return DsiPhyError::NotReady;
  }
  const Dsi7nmDividers d = saved_;
  if (!valid(d)) [[unlikely]] {
    return DsiPhyError::BadArgument;   // nothing usable was saved (a PLL the firmware left off)
  }
  write_dividers(d);
  return program_vco(d.vco_hz, cphy_, ssc_);
}

DsiPhyError Dsi7nmPhy::enable(const Dsi7nmPhyRequest& request, DsiPhyTiming* timing_out) {
  const bool slave = request.usecase == DsiPhyUsecase::BondedSlave;
  const Dsi7nmDividers& d = request.dividers;
  if (request.bit_hz == 0) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  if (!slave && (!valid(d) || (request.cphy ? d.dsiclk_sel != 3 : d.dsiclk_sel > 1))) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  if (request.usecase == DsiPhyUsecase::BondedMaster && slave_ == nullptr) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  if (!slave && request.ssc.enable) {
    const Dsi7nmPllValues v = compute_dsi_7nm_pll(config_.generation, d.vco_hz);
    Dsi7nmSscValues spread{};
    if (!compute_dsi_7nm_ssc(request.ssc, (uint64_t{v.decimal} << 18) + v.frac, &spread)) [[unlikely]] {
      return DsiPhyError::BadArgument;
    }
  }
  // Step 0.
  DsiPhyTiming t{};
  const DsiPhyTimingError te =
      compute_dsi_phy_timing(request.cphy ? DsiPhyTimingVersion::Cphy : DsiPhyTimingVersion::V4, request.bit_hz, request.escape_hz, &t);
  if (te != DsiPhyTimingError::None) [[unlikely]] {
    return te == DsiPhyTimingError::OutOfRange ? DsiPhyError::OutOfRange : DsiPhyError::BadArgument;
  }
  if (!timing_fits(t, request.cphy)) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  // Step 1.
  if (uses_refgen_request()) {
    cmn_.write32(cmn::kGlblDigtopSpare10, 1);
    time_.delay_us(kRefgenRequestUs);
  }
  if (!cmn_.poll32(cmn::kPhyStatus, 1, 1, time_, kRefgenTimeoutUs, kRefgenPollUs)) [[unlikely]] {
    if (uses_refgen_request()) cmn_.write32(cmn::kGlblDigtopSpare10, 0);
    return DsiPhyError::Timeout;
  }
  // Step 2.
  const bool lt = request.bit_hz <= kLowRateBitHz;
  const Dsi7nmAnalog a = dsi_7nm_analog(config_.generation, request.cphy, lt, index_);
  // Step 3 (the PHY's own CMN_CTRL_0 write is the first bias user, as Linux counts it).
  cmn_.write32(cmn::kCtrl0, cmn::kCtrl0DigtopPwrdnB | cmn::kCtrl0PllShutdownb);
  bias_users_ = 1;
  cmn_.write32(cmn::kPllCntrl, 0);
  cmn_.write32(cmn::kRbufCtrl, 0);
  const G g = config_.generation;
  if (g == G::V5_2 || g == G::V7_2 || (cmn_.read32(cmn::kRevisionId0) & 0xf0) == 0x20) cmn_.write32(cmn::kCtrl4, 0x04);
  // Step 4.
  cmn_.write32(cmn::kLaneCfg0, 0x21);
  cmn_.write32(cmn::kLaneCfg1, 0x84);
  if (request.cphy) cmn_.write32(cmn::kGlblCtrl, 1u << 6);
  // Step 5.
  cmn_.write32(cmn::kVregCtrl0, a.vreg_ctrl_0);
  cmn_.write32(cmn::kVregCtrl1, a.vreg_ctrl_1);
  cmn_.write32(cmn::kCtrl3, 0);
  cmn_.write32(cmn::kGlblStrSwiCalSelCtrl, a.str_swi_cal_sel);
  cmn_.write32(cmn::kGlblHstxStrCtrl0, a.hstx_str_ctrl_0);
  cmn_.write32(cmn::kGlblPemphCtrl0, a.pemph_ctrl_0);
  if (request.cphy) cmn_.write32(cmn::kGlblPemphCtrl1, 1);
  cmn_.write32(cmn::kGlblRescodeOffsetTopCtrl, a.rescode_top);
  cmn_.write32(cmn::kGlblRescodeOffsetBotCtrl, a.rescode_bot);
  cmn_.write32(cmn::kGlblLptxStrCtrl, 0x55);
  // Step 6.
  cmn_.write32(cmn::kCtrl0, 0x7f);
  cmn_.write32(cmn::kLaneCtrl0, a.lane_ctrl0);
  if (!request.cphy) cmn_.write32(cmn::kCtrl2, 0x40);
  // Step 7.
  usecase_ = request.usecase;
  if (usecase_ == DsiPhyUsecase::BondedMaster && g == G::V7_2) cmn_.write32(cmn::kCtrl5, 0x07);
  cmn_update(cmn::kClkCfg1, cmn::kClkCfg1BitclkSelMask, (slave ? 1u : 0u) << cmn::kClkCfg1BitclkSelShift);
  // Step 8.
  const auto u8 = [](int32_t v) { return static_cast<uint32_t>(v) & 0xff; };
  if (request.cphy) {
    const uint32_t values[] = {0, u8(t.hs_exit), u8(t.clk_pre), u8(t.clk_prepare), u8(t.clk_post), u8(t.hs_rqst), 0x02, 0x04, 0x00};
    cmn_.write32(cmn::kTimingCtrl0, values[0]);
    for (uint32_t i = 1; i < sizeof(values) / sizeof(values[0]); ++i) cmn_.write32(cmn::kTimingCtrl4 + (i - 1) * 4, values[i]);
  } else {
    const uint32_t values[] = {0,    u8(t.clk_zero), u8(t.clk_prepare), u8(t.clk_trail), u8(t.hs_exit), u8(t.hs_zero), u8(t.hs_prepare),
                               u8(t.hs_trail), u8(t.hs_rqst), 0x02, 0x04, 0x00, u8(t.clk_pre), u8(t.clk_post)};
    static_assert(cmn::kTimingCtrl13 - cmn::kTimingCtrl0 == 13 * 4);
    uint32_t offset = cmn::kTimingCtrl0;
    for (const uint32_t v : values) {
      cmn_.write32(offset, v);
      offset += 4;
    }
  }
  // Step 9.
  for (uint32_t i = 0; i < lane::kLnCount; ++i) {
    lanes_.write32(i * lane::kLnStride + lane::kLnLprxCtrl, 0);
    lanes_.write32(i * lane::kLnStride + lane::kLnPinSwap, 0);
  }
  lanes_.write32(lane::kLnLprxCtrl, 3);
  const uint8_t* const dctrl = g == G::V4_0 ? kTxDctrlV40 : kTxDctrl;
  for (uint32_t i = 0; i < lane::kLnCount; ++i) {
    const uint32_t base = i * lane::kLnStride;
    lanes_.write32(base + lane::kLnCfg0, 0);
    lanes_.write32(base + lane::kLnCfg1, 0);
    lanes_.write32(base + lane::kLnCfg2, i == kClockLane ? 0x8a : 0x0a);
    lanes_.write32(base + lane::kLnTxDctrl, dctrl[i]);
  }
  // Step 10.
  set_continuous_clock(request.continuous_clock);
  enabled_ = true;
  prepared_ = false;
  // 7.6 step 4: the PLL rate (Linux restores it here because the PHY reset cleared it). Everything set_rate checks was checked
  // above; should it still refuse, the PHY goes off again.
  if (!slave) {
    const DsiPhyError e = set_rate(d, request.cphy, request.ssc);
    if (e != DsiPhyError::None) [[unlikely]] {
      disable();
      return e;
    }
  }
  if (timing_out) *timing_out = t;
  return DsiPhyError::None;
}

void Dsi7nmPhy::set_continuous_clock(bool on) {
  constexpr uint32_t kBits = (1u << 5) | (1u << 6);
  cmn_update(cmn::kLaneCtrl1, kBits, on ? kBits : 0);
}

void Dsi7nmPhy::disable() {
  lanes_.write32(lane::kLnLprxCtrl, 0);
  if (uses_refgen_request()) {
    cmn_.write32(cmn::kGlblDigtopSpare10, 0);
    io_store_barrier();
    time_.delay_us(2);
  }
  cmn_update(cmn::kCtrl0, 0x1f, 0);
  cmn_.write32(cmn::kLaneCtrl0, 0);
  cmn_.write32(cmn::kCtrl0, 0);
  io_store_barrier();
  bias_users_ = 0;
  enabled_ = false;
  prepared_ = false;
}

}  // namespace hardware::qcom_display
