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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyLvds.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint32_t kChannelB = reg::kLvdsB0b3PowerMask.mask() | reg::kLvdsClkbPowerMask.mask();

}  // namespace

Optional<reg::Reg> lvds_register(const Chip& chip) {
  if ((capabilities(chip).outputs & kOutputLvds) == 0) [[unlikely]] return {};
  if (is_pch_split(chip.platform)) {
    if (is_ddi(chip.platform)) [[unlikely]] return {};   // Haswell/Broadwell drive panels over eDP
    return reg::kPchLvds;
  }
  return reg::kLvds;
}

IntelDisplayLegacyLvds::IntelDisplayLegacyLvds(const DisplayIo& io) : io_(io) {
  if (const Optional<reg::Reg> r = lvds_register(io.chip())) {
    exists_ = true;
    reg_ = *r;
    firmware_ = io_.read(reg_);
  }
}

bool IntelDisplayLegacyLvds::detected() const { return exists_ && (io_.read(reg_) & reg::kLvdsDetected) != 0; }

uint32_t IntelDisplayLegacyLvds::firmware_bpp() const {
  return reg::kLvdsA3PowerMask.take(firmware_) == reg::kLvdsA3PowerMask.take(reg::kLvdsA3PowerUp) ? 24u : 18u;
}

bool IntelDisplayLegacyLvds::dual_channel(uint32_t fixed_clock_khz, int8_t vbt_dual) const {
  if (fixed_clock_khz > kLvdsSingleChannelMaxKhz) return true;
  if (vbt_dual >= 0) return vbt_dual != 0;
  return firmware_lit() && (firmware_ & kChannelB) == (reg::kLvdsB0b3PowerUp | reg::kLvdsClkbPowerUp);
}

Optional<uint32_t> IntelDisplayLegacyLvds::value(const LvdsSettings& s) const {
  if (!exists_) [[unlikely]] return {};
  const Chip& chip = io_.chip();
  const bool early = is_gen2(chip.platform) || is_gen3(chip.platform);
  const bool cpt = chip.pch == Pch::CougarPoint;
  const uint8_t max_pipe = cpt ? 2 : 1;
  if (s.pipe > max_pipe || s.pipe >= io_.map().pipes() || (early && s.pipe != kPipeB)) [[unlikely]] return {};
  if (s.bpp != 0 && s.bpp != 18 && s.bpp != 24) [[unlikely]] return {};

  uint32_t v = firmware_ | reg::kLvdsPortEn | reg::kLvdsA0a2ClkaPowerUp;
  if (cpt) {
    v = (v & ~reg::kLvdsPipeSelMaskCpt.mask()) | reg::kLvdsPipeSelMaskCpt.place(s.pipe);
  } else {
    v = (v & ~reg::kLvdsPipeSelMask) | (s.pipe != 0 ? reg::kLvdsPipeSelMask : 0u);
  }
  if (early) v = s.panel_fitter ? v & ~reg::kLvdsBorderEnable : v | reg::kLvdsBorderEnable;
  v = (v & ~kChannelB) | (s.dual_channel ? reg::kLvdsB0b3PowerUp | reg::kLvdsClkbPowerUp : 0u);
  if (s.bpp != 0) v = (v & ~reg::kLvdsA3PowerMask.mask()) | (s.bpp == 24 ? reg::kLvdsA3PowerUp : reg::kLvdsA3PowerDown);
  // The polarity bits are set for active low.
  v &= ~(reg::kLvdsHsyncPolarity | reg::kLvdsVsyncPolarity);
  v |= (s.hsync_high ? 0u : reg::kLvdsHsyncPolarity) | (s.vsync_high ? 0u : reg::kLvdsVsyncPolarity);
  if (is_gen4(chip.platform)) {
    const uint32_t bpp = s.bpp != 0 ? s.bpp : firmware_bpp();
    v = bpp == 18 ? v | reg::kLvdsEnableDither : v & ~reg::kLvdsEnableDither;
  }
  return v;
}

DisplayStatus IntelDisplayLegacyLvds::pre_enable(const LvdsSettings& settings, IntelDisplayLegacyPps* pps) {
  if (!exists_) [[unlikely]] return DisplayStatus::WrongPlatform;
  const Optional<uint32_t> v = value(settings);
  if (!v) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (pps) {
    if (const DisplayStatus s = pps->adopt_lvds_firmware_values(); s != DisplayStatus::Ok) [[unlikely]] return s;
  }
  value_ = *v;
  io_.write(reg_, value_);
  io_.post(reg_);
  prepared_ = true;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyLvds::enable(IntelDisplayLegacyPps& pps, IntelDisplayLegacyBacklight* backlight, uint32_t level) {
  if (!exists_) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!prepared_) [[unlikely]] return DisplayStatus::WrongState;
  value_ |= reg::kLvdsPortEn;
  io_.write(reg_, value_);
  io_.post(reg_);
  if (const DisplayStatus s = pps.power_on(); s != DisplayStatus::Ok) [[unlikely]] {
    value_ &= ~reg::kLvdsPortEn;
    io_.write(reg_, value_);
    io_.post(reg_);
    return s;
  }
  if (backlight) return backlight->enable(level);
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyLvds::disable(IntelDisplayLegacyPps& pps, IntelDisplayLegacyBacklight* backlight) {
  if (!exists_) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (backlight) backlight->disable();
  const DisplayStatus result = pps.power_off();
  value_ = io_.read(reg_) & ~reg::kLvdsPortEn;
  io_.write(reg_, value_);
  io_.post(reg_);
  return result;
}

}  // namespace hardware::intel_display_legacy
