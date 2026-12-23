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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhy28nm.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

namespace {

namespace phyr = dsi_reg::dsi_28nm_phy;
namespace reg = dsi_reg::dsi_28nm_phy_regulator;
namespace pll = dsi_reg::dsi_28nm_phy_pll;

constexpr uint64_t kRefHz = 19'200'000;

constexpr Dsi28nmPhyConfig kConfigs[] = {
    {"hpm", Dsi28nmVariant::Hpm, {0xfd922b00, 0xfd923100}, 2},
    {"hpm-fam-b", Dsi28nmVariant::HpmFamilyB, {0x1a94400, 0x1a96400}, 2},
    {"lp", Dsi28nmVariant::Lp, {0x1a98500, 0}, 1},
    {"8226", Dsi28nmVariant::M8226, {0xfd922b00, 0}, 1},
    {"8937", Dsi28nmVariant::M8937, {0x1a94400, 0x1a96400}, 2},
};

// 2.4 loop-filter resistance: the first row whose limit is at or above the VCO rate.
struct LpfrRow {
  uint64_t up_to_hz;
  uint8_t value;
};
constexpr LpfrRow kLpfr[] = {
    {479'500'000, 8}, {480'000'000, 11}, {575'500'000, 8}, {576'000'000, 12}, {610'500'000, 8},
    {659'500'000, 9}, {671'500'000, 10}, {672'000'000, 14}, {708'500'000, 10}, {750'000'000, 11},
};

constexpr uint32_t kGlbPwrdnB = pll::kGlbCfgPllPwrdnB, kGlbPwrgen = pll::kGlbCfgPllPwrgenPwrdnB, kGlbLdo = pll::kGlbCfgPllLdoPwrdnB,
                   kGlbEnable = pll::kGlbCfgPllEnable;

constexpr uint32_t kLaneCfgs[] = {phyr::kLnCfg0, phyr::kLnCfg1, phyr::kLnCfg2, phyr::kLnCfg3, phyr::kLnCfg4};

constexpr uint64_t ceil_div_u(uint64_t a, uint64_t b) { return a / b + (a % b != 0); }

bool timing_fits(const DsiPhyTiming& t) {
  const int32_t eight[] = {t.clk_trail, t.clk_prepare, t.hs_exit, t.hs_zero, t.hs_prepare, t.hs_trail, t.hs_rqst};
  bool ok = static_cast<uint32_t>(t.clk_zero) <= 0x1ff;   // TIMING_CTRL_0 and the CLK_ZERO_8 bit of TIMING_CTRL_3
  for (const int32_t v : eight) ok &= static_cast<uint32_t>(v) <= 0xff;
  ok &= static_cast<uint32_t>(t.clk_pre) <= 63 && static_cast<uint32_t>(t.clk_post) <= 63;   // the host's 6-bit fields
  return ok;
}

}  // namespace

const Dsi28nmPhyConfig* find_dsi_28nm_phy_config(StringView name) {
  if (name.empty()) [[unlikely]] return nullptr;
  for (const Dsi28nmPhyConfig& config : kConfigs) {
    if (name.equals_ignore_case(StringView(config.name))) return &config;
  }
  return nullptr;
}

int32_t dsi_28nm_phy_index(const Dsi28nmPhyConfig& config, uint64_t base) {
  for (uint32_t i = 0; i < config.io_count && i < 2; ++i) {
    if (config.io_start[i] == base) return static_cast<int32_t>(i);
  }
  return -1;
}

DsiPhyError choose_dsi_28nm_dividers(uint64_t byte_hz, uint64_t pixel_hz, Dsi28nmDividers* out) {
  if (out == nullptr || byte_hz == 0 || pixel_hz == 0 || byte_hz > kDsi28nmVcoMaxHz) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  Dsi28nmDividers d{};
  const uint64_t direct = byte_hz * 4;
  if (direct >= kDsi28nmVcoMinHz && direct <= kDsi28nmVcoMaxHz) {
    d.vco_hz = direct;
  } else {
    for (uint32_t div = 1; div <= 16; ++div) {
      const uint64_t vco = byte_hz * 8 * div;
      if (vco >= kDsi28nmVcoMinHz && vco <= kDsi28nmVcoMaxHz) {
        d.vco_hz = vco, d.indirect = true, d.postdiv1 = static_cast<uint8_t>(div);
        break;
      }
    }
    if (d.vco_hz == 0) [[unlikely]] {
      return DsiPhyError::BadArgument;   // above 187.5 MHz or below 2.7 MHz the byte clock cannot be made
    }
  }
  d.byte_hz = d.indirect ? d.vco_hz / (2 * d.postdiv1) / 4 : d.vco_hz / 4;
  if (pixel_hz > d.vco_hz) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  const uint64_t div3 = ceil_div_u(d.vco_hz, pixel_hz);
  if (div3 > 256) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  d.postdiv3 = static_cast<uint16_t>(div3);
  d.pixel_hz = ceil_div_u(d.vco_hz, div3);
  *out = d;
  return DsiPhyError::None;
}

bool compute_dsi_28nm_pll(uint64_t vco_hz, Dsi28nmPllValues* out) {
  if (out == nullptr || vco_hz < kDsi28nmVcoMinHz || vco_hz > kDsi28nmVcoMaxHz) [[unlikely]] {
    return false;
  }
  Dsi28nmPllValues v{};
  for (const LpfrRow& row : kLpfr) {
    if (vco_hz <= row.up_to_hz) {
      v.lpfr = row.value;
      break;
    }
  }
  v.fractional = vco_hz % kRefHz != 0;
  const uint64_t step = v.fractional ? kRefHz / 500 : kRefHz / 1000;
  const uint64_t div_fb_x1000 = vco_hz / step;
  v.generated_vco_hz = div_fb_x1000 * step;
  const uint64_t frac_n = ((div_fb_x1000 % 1000) << 16) / 1000;
  const uint8_t whole = static_cast<uint8_t>(((div_fb_x1000 / 1000) & 0x3f) - 1);   // (9 .. 39 in the VCO range: never wraps)
  if (v.fractional) {
    v.refclk_cfg = pll::kRefclkCfgDblr;
    v.sdm_cfg0 = 0;   // BYP_DIV(0)
    v.dc_offset = whole;
    v.sdm_cfg3 = static_cast<uint8_t>(frac_n >> 8);
    v.sdm_cfg2 = static_cast<uint8_t>(frac_n & 0xff);
  } else {
    v.refclk_cfg = 0;
    v.sdm_cfg0 = static_cast<uint8_t>(pll::kSdmCfg0Byp | (whole & pll::kSdmCfg0BypDivMask));
    v.dc_offset = 0;
    v.sdm_cfg2 = v.sdm_cfg3 = 0;
  }
  constexpr uint64_t k256MHz = 256'000'000, kMHz = 1'000'000;
  v.cal_cfg11 = static_cast<uint8_t>(v.generated_vco_hz / k256MHz);
  v.cal_cfg10 = static_cast<uint8_t>((v.generated_vco_hz % k256MHz) / kMHz);
  *out = v;
  return true;
}

// ---- Dsi28nmPhy ----

void Dsi28nmPhy::write_dividers(const Dsi28nmDividers& d) {
  pll_.write32(pll::kPostdiv1Cfg, (pll_.read32(pll::kPostdiv1Cfg) & ~0xfu) | ((d.postdiv1 - 1u) & 0xf));
  const uint32_t vreg = pll_.read32(pll::kVregCfg) & ~pll::kVregCfgPostdiv1BypassB;
  pll_.write32(pll::kVregCfg, vreg | (d.indirect ? pll::kVregCfgPostdiv1BypassB : 0u));
  pll_.write32(pll::kPostdiv3Cfg, (pll_.read32(pll::kPostdiv3Cfg) & ~0xffu) | ((d.postdiv3 - 1u) & 0xff));
}

DsiPhyError Dsi28nmPhy::program(const Dsi28nmDividers& d) {
  Dsi28nmPllValues v{};
  if (!compute_dsi_28nm_pll(d.vco_hz, &v)) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  pll_.write32(pll::kPostdiv2Cfg, 3);
  pll_.write32(pll::kLpfrCfg, v.lpfr);
  pll_.write32(pll::kLpfc1Cfg, 0x70);
  pll_.write32(pll::kLpfc2Cfg, 0x15);
  pll_.write32(pll::kChgpumpCfg, 0x02);
  pll_.write32(pll::kCalCfg3, 0x2b);
  pll_.write32(pll::kCalCfg4, 0x06);
  pll_.write32(pll::kLkdetCfg2, 0x0d);
  pll_.write32(pll::kSdmCfg1, (pll_.read32(pll::kSdmCfg1) & ~pll::kSdmCfg1DcOffsetMask) | (v.dc_offset & pll::kSdmCfg1DcOffsetMask));
  pll_.write32(pll::kSdmCfg2, v.sdm_cfg2);
  pll_.write32(pll::kSdmCfg3, v.sdm_cfg3);
  pll_.write32(pll::kSdmCfg4, 0);
  time_.delay_us(dsi_28nm_lp(config_.variant) ? 1000 : 1);
  pll_.write32(pll::kRefclkCfg, v.refclk_cfg);
  pll_.write32(pll::kPwrgenCfg, 0);
  pll_.write32(pll::kVcolpfCfg, 0x31);
  pll_.write32(pll::kSdmCfg0, v.sdm_cfg0);
  pll_.write32(pll::kCalCfg0, 0x12);
  pll_.write32(pll::kCalCfg6, 0x30);
  pll_.write32(pll::kCalCfg7, 0);
  pll_.write32(pll::kCalCfg8, 0x60);
  pll_.write32(pll::kCalCfg9, 0);
  pll_.write32(pll::kCalCfg10, v.cal_cfg10);
  pll_.write32(pll::kCalCfg11, v.cal_cfg11);
  pll_.write32(pll::kEfuseCfg, 0x20);
  return DsiPhyError::None;
}

DsiPhyError Dsi28nmPhy::set_rate(const Dsi28nmDividers& d) {
  if (d.postdiv1 < 1 || d.postdiv1 > 16 || d.postdiv3 < 1 || d.postdiv3 > 256) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  const DsiPhyError e = program(d);
  if (e != DsiPhyError::None) [[unlikely]] {
    return e;
  }
  write_dividers(d);
  saved_ = d;
  have_state_ = true;
  return DsiPhyError::None;
}

DsiPhyError Dsi28nmPhy::restore_state() {
  if (!have_state_) [[unlikely]] {
    return DsiPhyError::NotReady;
  }
  return set_rate(saved_);
}

void Dsi28nmPhy::software_reset() {
  pll_.write32(pll::kTestCfg, pll::kTestCfgPllSwReset);
  time_.delay_us(1);
  pll_.write32(pll::kTestCfg, 0);
  time_.delay_us(1);
}

// `reads` reads of PLL_RDY with a wait after each one that sees it clear.
bool Dsi28nmPhy::poll_ready(uint32_t reads, uint32_t interval_us) {
  for (uint32_t i = 0; i < reads; ++i) {
    if (pll_.read32(pll::kStatus) & pll::kStatusPllRdy) return true;
    time_.delay_us(interval_us);
  }
  return false;
}

bool Dsi28nmPhy::lock_hpm_once() {
  software_reset();
  uint32_t glb = kGlbPwrdnB;
  pll_.write32(pll::kGlbCfg, glb);
  time_.delay_us(1);
  pll_.write32(pll::kGlbCfg, glb |= kGlbPwrgen);
  time_.delay_us(200);
  pll_.write32(pll::kGlbCfg, glb |= kGlbLdo);
  time_.delay_us(500);
  pll_.write32(pll::kGlbCfg, glb |= kGlbEnable);
  time_.delay_us(600);
  for (uint32_t attempt = 0; attempt < 2; ++attempt) {
    pll_.write32(pll::kLkdetCfg2, 0x0c);
    time_.delay_us(100);
    pll_.write32(pll::kLkdetCfg2, 0x0d);
    if (poll_ready(5, 100)) return true;
    // Power up again with the extra LDO toggle.
    software_reset();
    glb = kGlbPwrdnB;
    pll_.write32(pll::kGlbCfg, glb);
    time_.delay_us(1);
    pll_.write32(pll::kGlbCfg, glb |= kGlbPwrgen);
    time_.delay_us(200);
    pll_.write32(pll::kGlbCfg, glb |= kGlbLdo);
    time_.delay_us(250);
    pll_.write32(pll::kGlbCfg, glb &= ~kGlbLdo);
    time_.delay_us(200);
    pll_.write32(pll::kGlbCfg, glb |= kGlbLdo);
    time_.delay_us(500);
    pll_.write32(pll::kGlbCfg, glb |= kGlbEnable);
    time_.delay_us(600);
  }
  return false;
}

bool Dsi28nmPhy::lock_8226() {
  software_reset();
  pll_.write32(pll::kCalCfg1, 0x34);
  uint32_t glb = kGlbPwrdnB;
  pll_.write32(pll::kGlbCfg, glb);
  time_.delay_us(200);
  pll_.write32(pll::kGlbCfg, glb |= kGlbPwrgen);
  time_.delay_us(200);
  pll_.write32(pll::kGlbCfg, glb |= kGlbLdo | kGlbEnable);
  time_.delay_us(600);
  for (uint32_t attempt = 0; attempt < 7; ++attempt) {
    pll_.write32(pll::kLkdetCfg2, 0x0d);
    pll_.write32(pll::kLkdetCfg2, 0x0c);
    time_.delay_us(100);
    pll_.write32(pll::kLkdetCfg2, 0x0d);
    if (poll_ready(5, 100)) return true;
    software_reset();
    pll_.write32(pll::kPwrgenCfg, 0);
    time_.delay_us(50);
    glb = kGlbPwrdnB | kGlbPwrgen;
    pll_.write32(pll::kGlbCfg, glb);
    time_.delay_us(100);
    pll_.write32(pll::kGlbCfg, glb |= kGlbLdo | kGlbEnable);
    time_.delay_us(600);
  }
  return false;
}

bool Dsi28nmPhy::lock_lp() {
  software_reset();
  pll_.write32(pll::kCalCfg1, 0x34);
  time_.delay_us(1);   // 500 ns
  uint32_t glb = kGlbPwrdnB;
  pll_.write32(pll::kGlbCfg, glb);
  time_.delay_us(1);
  pll_.write32(pll::kGlbCfg, glb |= kGlbPwrgen);
  time_.delay_us(1);
  pll_.write32(pll::kGlbCfg, glb |= kGlbLdo | kGlbEnable);
  time_.delay_us(1);
  pll_.write32(pll::kLkdetCfg2, 0x04);
  time_.delay_us(1);
  pll_.write32(pll::kLkdetCfg2, 0x05);
  time_.delay_us(512);
  return poll_ready(10, 50);
}

DsiPhyError Dsi28nmPhy::prepare() {
  if (!enabled_ || usecase_ == DsiPhyUsecase::BondedSlave || !have_state_) [[unlikely]] {
    return DsiPhyError::NotReady;
  }
  if (prepared_) return DsiPhyError::None;
  bool locked = false;
  switch (config_.variant) {
    case Dsi28nmVariant::Hpm:
    case Dsi28nmVariant::HpmFamilyB:
      for (uint32_t i = 0; i < 3 && !locked; ++i) locked = lock_hpm_once();
      break;
    case Dsi28nmVariant::M8226: locked = lock_8226(); break;
    case Dsi28nmVariant::Lp:
    case Dsi28nmVariant::M8937: locked = lock_lp(); break;
  }
  if (!locked) [[unlikely]] {
    pll_.write32(pll::kGlbCfg, 0);
    return DsiPhyError::Timeout;
  }
  prepared_ = true;
  return DsiPhyError::None;
}

void Dsi28nmPhy::unprepare() {
  if (!prepared_) return;
  pll_.write32(pll::kGlbCfg, 0);
  prepared_ = false;
}

DsiPhyError Dsi28nmPhy::enable(const Dsi28nmPhyRequest& request, DsiPhyTiming* timing_out) {
  const bool slave = request.usecase == DsiPhyUsecase::BondedSlave;
  const Dsi28nmDividers& d = request.dividers;
  if (request.bit_hz == 0) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  Dsi28nmPllValues values{};
  if (!slave && (d.postdiv1 < 1 || d.postdiv1 > 16 || d.postdiv3 < 1 || d.postdiv3 > 256 || !compute_dsi_28nm_pll(d.vco_hz, &values)))
      [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  DsiPhyTiming t{};
  const DsiPhyTimingError te = compute_dsi_phy_timing(DsiPhyTimingVersion::V1, request.bit_hz, request.escape_hz, &t);
  if (te != DsiPhyTimingError::None || !timing_fits(t)) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  // Step 1.
  phy_.write32(phyr::kStrength0, 0xff);
  // Step 2.
  if (request.regulator_ldo_mode) {
    regulator_.write32(reg::kCtrl0, 0);
    regulator_.write32(reg::kCalPwrCfg, 0);
    regulator_.write32(reg::kCtrl5, 7);
    regulator_.write32(reg::kCtrl3, 0);
    regulator_.write32(reg::kCtrl2, 1);
    regulator_.write32(reg::kCtrl1, 1);
    regulator_.write32(reg::kCtrl4, 0x20);
    phy_.write32(phyr::kLdoCntrl, dsi_28nm_lp(config_.variant) ? 0x05 : 0x0d);
  } else {
    regulator_.write32(reg::kCtrl0, 0);
    regulator_.write32(reg::kCalPwrCfg, 1);
    regulator_.write32(reg::kCtrl5, 0);
    regulator_.write32(reg::kCtrl3, 0);
    regulator_.write32(reg::kCtrl2, 3);
    regulator_.write32(reg::kCtrl1, 9);
    regulator_.write32(reg::kCtrl0, 7);
    regulator_.write32(reg::kCtrl4, 0x20);
    phy_.write32(phyr::kLdoCntrl, 0);
  }
  // Step 3.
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
  phy_.write32(phyr::kTimingCtrl9, (t.ta_go & 0x7u) | ((t.ta_sure & 0x7u) << 4));
  phy_.write32(phyr::kTimingCtrl10, t.ta_get & 0x7u);
  phy_.write32(phyr::kTimingCtrl11, 0);
  // Step 4.
  phy_.write32(phyr::kCtrl1, 0);
  phy_.write32(phyr::kCtrl0, 0x5f);
  phy_.write32(phyr::kStrength1, 6);
  // Step 5.
  for (uint32_t i = 0; i < phyr::kLnCount; ++i) {
    const uint32_t base = i * phyr::kLnStride;
    for (const uint32_t cfg : kLaneCfgs) phy_.write32(base + cfg, 0);
    phy_.write32(base + phyr::kLnTestDatapath, 0);
    phy_.write32(base + phyr::kLnDebugSel, 0);
    phy_.write32(base + phyr::kLnTestStr0, 1);
    phy_.write32(base + phyr::kLnTestStr1, 0x97);
  }
  // Step 6.
  phy_.write32(phyr::kLnckCfg4, 0);
  phy_.write32(phyr::kLnckCfg1, 0xc0);
  phy_.write32(phyr::kLnckTestStr0, 1);
  phy_.write32(phyr::kLnckTestStr1, 0xbb);
  // Step 7.
  phy_.write32(phyr::kCtrl0, 0x5f);
  const uint32_t test = phy_.read32(phyr::kGlblTestCtrl) & ~phyr::kGlblTestCtrlBitclkHsSel;
  phy_.write32(phyr::kGlblTestCtrl, test | ((index_ == 1 && slave) ? 0u : phyr::kGlblTestCtrlBitclkHsSel));
  usecase_ = request.usecase;
  enabled_ = true;
  prepared_ = false;
  if (!slave) {
    const DsiPhyError e = set_rate(d);
    if (e != DsiPhyError::None) [[unlikely]] {
      disable();
      return e;
    }
  }
  if (timing_out) *timing_out = t;
  return DsiPhyError::None;
}

void Dsi28nmPhy::disable() {
  phy_.write32(phyr::kCtrl0, 0);
  regulator_.write32(reg::kCalPwrCfg, 0);
  io_store_barrier();
  enabled_ = false;
  prepared_ = false;
}

}  // namespace hardware::qcom_display
