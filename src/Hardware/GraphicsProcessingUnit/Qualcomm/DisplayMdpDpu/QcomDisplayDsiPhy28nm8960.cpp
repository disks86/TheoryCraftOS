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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiPhy28nm8960.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDsiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

namespace {

namespace phyr = dsi_reg::dsi_28nm_8960_phy;
namespace misc = dsi_reg::dsi_28nm_8960_phy_misc;
namespace pll = dsi_reg::dsi_28nm_8960_phy_pll;

constexpr uint64_t kPxoHz = 27'000'000;

constexpr uint64_t ceil_div_u(uint64_t a, uint64_t b) { return a / b + (a % b != 0); }

// The VCO factor of 2.4.1 step 2 from the bit rate.
constexpr uint8_t byte_factor(uint64_t bit_hz) {
  return bit_hz < 125'000'000 ? 64 : bit_hz < 250'000'000 ? 32 : bit_hz < 600'000'000 ? 16 : 8;
}

bool timing_fits(const DsiPhyTiming& t) {
  const int32_t eight[] = {t.clk_zero, t.clk_trail, t.clk_prepare, t.hs_exit, t.hs_zero, t.hs_prepare, t.hs_trail, t.hs_rqst};
  bool ok = static_cast<uint32_t>(t.clk_pre) <= 63 && static_cast<uint32_t>(t.clk_post) <= 63;   // the host's 6-bit fields
  for (const int32_t v : eight) ok &= static_cast<uint32_t>(v) <= 0xff;
  return ok;
}

}  // namespace

DsiPhyError choose_dsi_8960_dividers(uint64_t byte_hz, uint64_t pixel_hz, Dsi8960Dividers* out) {
  if (out == nullptr || byte_hz == 0 || pixel_hz == 0 || byte_hz > kDsi8960VcoMaxHz) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  Dsi8960Dividers d{};
  d.byte_factor = byte_factor(byte_hz * 8);
  d.vco_hz = byte_hz * d.byte_factor;
  if (d.vco_hz < kDsi8960VcoMinHz || d.vco_hz > kDsi8960VcoMaxHz || pixel_hz > d.vco_hz) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  const uint64_t div = ceil_div_u(d.vco_hz, pixel_hz);
  if (div > 256) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  d.pixel_div = static_cast<uint16_t>(div);
  d.byte_hz = byte_hz;
  d.pixel_hz = ceil_div_u(d.vco_hz, div);
  *out = d;
  return DsiPhyError::None;
}

uint64_t dsi_8960_vco_from_registers(uint32_t ctrl1, uint32_t ctrl2, uint32_t ctrl3) {
  const uint64_t fb = (static_cast<uint64_t>(ctrl2 & 0x7) << 8) | (ctrl1 & 0xff);
  return kPxoHz / ((ctrl3 & 0x3f) + 1) * (fb + 1) * 2;
}

// ---- Dsi8960Phy ----

void Dsi8960Phy::update(driver::IRegisterSpace& regs, uint32_t offset, uint32_t mask, uint32_t value) {
  regs.write32(offset, (regs.read32(offset) & ~mask) | (value & mask));
}

void Dsi8960Phy::program_vco(uint64_t vco_hz) {
  const uint32_t fb = dsi_8960_feedback(vco_hz);
  pll_.write32(pll::kCtrl1, fb & 0xff);
  update(pll_, pll::kCtrl2, 0x07, fb >> 8);
  update(pll_, pll::kCtrl3, 0x3f, 27 - 1);
  pll_.write32(pll::kCtrl6, 0x0f);
  update(pll_, pll::kCtrl8, 0x70, 0x7 << 4);
  vco_hz_ = vco_hz;
}

DsiPhyError Dsi8960Phy::set_rate(const Dsi8960Dividers& d) {
  const bool factor_ok = d.byte_factor == 8 || d.byte_factor == 16 || d.byte_factor == 32 || d.byte_factor == 64;
  if (!factor_ok || d.vco_hz < kDsi8960VcoMinHz || d.vco_hz > kDsi8960VcoMaxHz || d.pixel_div < 1 || d.pixel_div > 256) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  program_vco(d.vco_hz);
  update(pll_, pll::kCtrl9, 0xff, d.byte_factor - 1u);
  update(pll_, pll::kCtrl10, 0xff, d.pixel_div - 1u);
  have_state_ = true;
  return DsiPhyError::None;
}

DsiPhyError Dsi8960Phy::prepare() {
  if (!enabled_ || usecase_ == DsiPhyUsecase::BondedSlave || !have_state_) [[unlikely]] {
    return DsiPhyError::NotReady;
  }
  if (prepared_) return DsiPhyError::None;
  const uint32_t bit_div = ((pll_.read32(pll::kCtrl9) & 0xff) + 1) / 8;
  if (bit_div == 0) [[unlikely]] {
    return DsiPhyError::BadArgument;   // a byte divider below 8 has no bit divider
  }
  update(pll_, pll::kCtrl8, 0x0f, bit_div - 1);
  pll_.write32(pll::kCtrl0, pll::kCtrl0Enable);
  io_store_barrier();
  for (uint32_t i = 0; i < kLockPolls; ++i) {
    if (pll_.read32(pll::kRdy) & pll::kRdyPllRdy) {
      prepared_ = true;
      return DsiPhyError::None;
    }
    time_.delay_us(kLockPollUs);
  }
  pll_.write32(pll::kCtrl0, 0);
  return DsiPhyError::Timeout;
}

void Dsi8960Phy::unprepare() {
  if (!prepared_) return;
  pll_.write32(pll::kCtrl0, 0);
  prepared_ = false;
}

void Dsi8960Phy::save_state() {
  if (!have_state_) return;
  saved_ctrl8_ = pll_.read32(pll::kCtrl8);
  saved_ctrl9_ = pll_.read32(pll::kCtrl9);
  saved_ctrl10_ = pll_.read32(pll::kCtrl10);
  saved_valid_ = true;
}

DsiPhyError Dsi8960Phy::restore_state() {
  if (!saved_valid_) [[unlikely]] {
    return DsiPhyError::NotReady;
  }
  program_vco(vco_hz_);
  pll_.write32(pll::kCtrl8, saved_ctrl8_);
  pll_.write32(pll::kCtrl9, saved_ctrl9_);
  pll_.write32(pll::kCtrl10, saved_ctrl10_);
  return DsiPhyError::None;
}

DsiPhyError Dsi8960Phy::enable(const Dsi8960PhyRequest& request, DsiPhyTiming* timing_out) {
  const bool slave = request.usecase == DsiPhyUsecase::BondedSlave;
  const Dsi8960Dividers& d = request.dividers;
  if (request.bit_hz == 0) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  const bool factor_ok = d.byte_factor == 8 || d.byte_factor == 16 || d.byte_factor == 32 || d.byte_factor == 64;
  if (!slave && (!factor_ok || d.vco_hz < kDsi8960VcoMinHz || d.vco_hz > kDsi8960VcoMaxHz || d.pixel_div < 1 || d.pixel_div > 256))
      [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  DsiPhyTiming t{};
  const DsiPhyTimingError te = compute_dsi_phy_timing(DsiPhyTimingVersion::V1, request.bit_hz, request.escape_hz, &t);
  if (te != DsiPhyTimingError::None || !timing_fits(t)) [[unlikely]] {
    return DsiPhyError::BadArgument;
  }
  // Step 1.
  misc_.write32(misc::kRegulatorCtrl0, 3);
  misc_.write32(misc::kRegulatorCtrl1, 1);
  misc_.write32(misc::kRegulatorCtrl2, 1);
  misc_.write32(misc::kRegulatorCtrl3, 0);
  misc_.write32(misc::kRegulatorCtrl4, 0x100);
  phy_.write32(phyr::kLdoCtrl, 4);
  // Step 2.
  phy_.write32(phyr::kStrength0, 0xff);
  phy_.write32(phyr::kStrength1, 0x00);
  phy_.write32(phyr::kStrength2, 0x06);
  phy_.write32(phyr::kCtrl0, 0x5f);
  phy_.write32(phyr::kCtrl1, 0x00);
  phy_.write32(phyr::kCtrl2, 0x00);
  phy_.write32(phyr::kCtrl3, 0x10);
  // Step 3.
  misc_.write32(misc::kRegulatorCtrl0, 3);
  misc_.write32(misc::kRegulatorCtrl1, 0xa);
  misc_.write32(misc::kRegulatorCtrl2, 4);
  misc_.write32(misc::kRegulatorCtrl3, 0);
  misc_.write32(misc::kRegulatorCtrl4, 0x20);
  // Step 4: the hardware calibration.
  misc_.write32(misc::kRegulatorCalPwrCfg, 3);
  misc_.write32(misc::kCalSwCfg2, 0);
  misc_.write32(misc::kCalHwCfg1, 0x5a);
  misc_.write32(misc::kCalHwCfg3, 0x10);
  misc_.write32(misc::kCalHwCfg4, 1);
  misc_.write32(misc::kCalHwCfg0, 1);
  misc_.write32(misc::kCalHwTrigger, 1);
  time_.delay_us(kCalTriggerUs);
  misc_.write32(misc::kCalHwTrigger, 0);
  bool calibrated = false;
  for (uint32_t i = 0; i < kCalPolls && !calibrated; ++i) {
    calibrated = (misc_.read32(misc::kCalStatus) & misc::kCalStatusCalBusy) == 0;
    if (!calibrated) time_.delay_us(kCalPollUs);
  }
  if (!calibrated) [[unlikely]] {
    disable();
    return DsiPhyError::Timeout;
  }
  // Step 5.
  for (uint32_t i = 0; i < phyr::kLnCount; ++i) {
    const uint32_t base = i * phyr::kLnStride;
    phy_.write32(base + phyr::kLnCfg0, 0x80);
    phy_.write32(base + phyr::kLnCfg1, 0x45);
    phy_.write32(base + phyr::kLnCfg2, 0);
    phy_.write32(base + phyr::kLnTestDatapath, 0);
    phy_.write32(base + phyr::kLnTestStr0, 1);
    phy_.write32(base + phyr::kLnTestStr1, 0x66);
  }
  // Step 6.
  phy_.write32(phyr::kLnckCfg0, 0x40);
  phy_.write32(phyr::kLnckCfg1, 0x67);
  phy_.write32(phyr::kLnckCfg2, 0);
  phy_.write32(phyr::kLnckTestDatapath, 0);
  phy_.write32(phyr::kLnckTestStr0, 1);
  phy_.write32(phyr::kLnckTestStr1, 0x88);
  // Step 7.
  phy_.write32(phyr::kBistCtrl4, 0x0f);
  phy_.write32(phyr::kBistCtrl1, 3);
  phy_.write32(phyr::kBistCtrl0, 3);
  phy_.write32(phyr::kBistCtrl4, 0);
  // Step 8.
  const auto u8 = [](int32_t v) { return static_cast<uint32_t>(v) & 0xff; };
  phy_.write32(phyr::kTimingCtrl0, u8(t.clk_zero));
  phy_.write32(phyr::kTimingCtrl1, u8(t.clk_trail));
  phy_.write32(phyr::kTimingCtrl2, u8(t.clk_prepare));
  phy_.write32(phyr::kTimingCtrl3, 0);
  phy_.write32(phyr::kTimingCtrl4, u8(t.hs_exit));
  phy_.write32(phyr::kTimingCtrl5, u8(t.hs_zero));
  phy_.write32(phyr::kTimingCtrl6, u8(t.hs_prepare));
  phy_.write32(phyr::kTimingCtrl7, u8(t.hs_trail));
  phy_.write32(phyr::kTimingCtrl8, u8(t.hs_rqst));
  phy_.write32(phyr::kTimingCtrl9, (t.ta_go & 0x7u) | ((t.ta_sure & 0x7u) << 4));
  phy_.write32(phyr::kTimingCtrl10, t.ta_get & 0x7u);
  phy_.write32(phyr::kTimingCtrl11, 0);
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

void Dsi8960Phy::disable() {
  phy_.write32(phyr::kCtrl0, 0);
  io_store_barrier();
  enabled_ = false;
  prepared_ = false;
}

}  // namespace hardware::qcom_display
