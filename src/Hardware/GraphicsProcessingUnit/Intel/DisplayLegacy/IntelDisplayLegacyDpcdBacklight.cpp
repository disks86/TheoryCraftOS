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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpcdBacklight.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint32_t round_div(uint64_t a, uint64_t b) { return static_cast<uint32_t>((a + b / 2) / b); }

}  // namespace

bool try_vesa_backlight(VbtBacklightType type, uint8_t edp_revision, bool quirk_force_dpcd) {
  return type == VbtBacklightType::VesaEdpAux || edp_revision >= edp_bl::kEdp15 || quirk_force_dpcd;
}

EdpBacklightCaps decode_edp_backlight_caps(const uint8_t bytes[4]) {
  EdpBacklightCaps c;
  c.revision = bytes[0];
  c.cap1 = bytes[1];
  c.adjust = bytes[2];
  c.cap2 = bytes[3];
  c.aux_enable = (c.cap1 & edp_bl::kCap1AuxEnable) != 0;
  c.aux_set = (c.adjust & edp_bl::kAdjustAuxSet) != 0;
  c.lsb_reg_used = (c.adjust & edp_bl::kAdjustByteCount) != 0;
  c.frequency_set = (c.adjust & edp_bl::kAdjustFrequency) != 0;
  c.luminance_set = c.revision >= edp_bl::kEdp15 && (c.cap2 & edp_bl::kCap2Luminance) != 0;
  return c;
}

bool vesa_backlight_usable(const EdpBacklightCaps& caps, uint8_t pn_min, uint8_t pn_max) {
  const bool luminance = (caps.cap2 & edp_bl::kCap2Luminance) != 0 && (caps.cap2 & edp_bl::kCap2Smooth) != 0;
  const bool tcon = (caps.cap1 & edp_bl::kCap1TconAdjust) != 0 && caps.aux_set && pn_min >= 1 && pn_max >= pn_min;
  return luminance || tcon;
}

Optional<EdpPwmFrequency> edp_pwm_frequency(uint32_t hz, uint8_t pn_min, uint8_t pn_max) {
  if (hz == 0 || pn_min > pn_max || pn_max > edp_bl::kBitCountMask) [[unlikely]] return {};
  const uint32_t fxp = round_div(edp_bl::kFrequencyBaseHz, hz);
  const uint32_t fxp_min = round_div(uint64_t{fxp} * 3, 4);
  const uint32_t fxp_max = round_div(uint64_t{fxp} * 5, 4);
  if (fxp_min < (uint64_t{1} << pn_min) || (uint64_t{255} << pn_max) < fxp_max) return {};
  for (int pn = pn_max; pn >= pn_min; --pn) {
    uint32_t f = round_div(fxp, uint64_t{1} << pn);
    f = f < 1 ? 1 : (f > 255 ? 255 : f);
    const uint64_t got = uint64_t{f} << pn;
    if (got >= fxp_min && got <= fxp_max) return EdpPwmFrequency{static_cast<uint8_t>(pn), static_cast<uint8_t>(f)};
  }
  return {};
}

DisplayStatus IntelDisplayLegacyDpcdBacklight::init(const EdpBacklightSetup& setup) {
  ready_ = false;
  have_pn_ = have_divider_ = pin_driven_ = false;
  uint8_t bytes[4] = {};
  if (!aux_.dpcd_read(edp_bl::kEdpRevision, ByteView(bytes, 4))) [[unlikely]] return DisplayStatus::LinkFailed;
  caps_ = decode_edp_backlight_caps(bytes);

  uint8_t pn = 0, pn_min = 0, pn_max = 0;
  if (caps_.aux_set) {
    uint8_t counts[3] = {};
    if (!aux_.dpcd_read(edp_bl::kPwmBitCount, ByteView(counts, 3))) [[unlikely]] return DisplayStatus::LinkFailed;
    pn = counts[0] & edp_bl::kBitCountMask;
    pn_min = counts[1] & edp_bl::kBitCountMask;
    pn_max = counts[2] & edp_bl::kBitCountMask;
  }
  if (!vesa_backlight_usable(caps_, pn_min, pn_max)) [[unlikely]] return DisplayStatus::Refused;

  // Step 2: the level range.
  if (caps_.luminance_set) {
    min_ = setup.has_luminance_range ? setup.min_nits : 0;
    max_ = setup.has_luminance_range ? setup.max_nits : edp_bl::kDefaultMaxNits;
    if (min_ > max_) [[unlikely]] return DisplayStatus::InvalidArgument;
  } else if (caps_.aux_set) {
    if (pn_min > pn_max) [[unlikely]] return DisplayStatus::InvalidArgument;
    if (pn < pn_min) {
      pn = pn_min;
      have_pn_ = true;
    }
    if (pn > pn_max) {   // a count above the panel's maximum: the maximum (the document is silent; the level must fit the count)
      pn = pn_max;
      have_pn_ = true;
    }
    // Step 3: the frequency.
    if (setup.pwm_hz != 0) {
      const Optional<EdpPwmFrequency> f = edp_pwm_frequency(setup.pwm_hz, pn_min, pn_max);
      if (f.has_value()) {
        pn = f->pn;
        have_pn_ = true;
        if (caps_.frequency_set) {
          divider_ = f->divider;
          have_divider_ = true;
        }
      }
    }
    if (have_pn_) {
      const uint8_t value = pn;
      if (!aux_.dpcd_write(edp_bl::kPwmBitCount, ConstByteView(&value, 1))) [[unlikely]] return DisplayStatus::LinkFailed;
    }
    pn_ = pn;
    min_ = 0;
    max_ = (1u << pn) - 1;
  } else {
    // Brightness from the pin: the GPU PWM's range.
    min_ = 0;
    max_ = pwm_ != nullptr ? pwm_->max_level() : 0;
  }

  // Step 4: the current mode and level.
  uint8_t mode = 0;
  if (!aux_.dpcd_read(edp_bl::kModeSet, ByteView(&mode, 1))) [[unlikely]] return DisplayStatus::LinkFailed;
  current_ = 0;
  if (caps_.luminance_set && (mode & edp_bl::kModeLuminance) != 0) {
    uint8_t lum[3] = {};
    if (!aux_.dpcd_read(edp_bl::kTargetLuminance, ByteView(lum, 3))) [[unlikely]] return DisplayStatus::LinkFailed;
    current_ = (uint32_t{lum[0]} | uint32_t{lum[1]} << 8 | uint32_t{lum[2]} << 16) / 1000;
  } else if ((mode & edp_bl::kModeMask) == edp_bl::kModeDpcd) {
    uint8_t level[2] = {};
    const uint32_t n = caps_.lsb_reg_used ? 2 : 1;
    if (!aux_.dpcd_read(edp_bl::kBrightnessMsb, ByteView(level, n))) [[unlikely]] return DisplayStatus::LinkFailed;
    current_ = caps_.lsb_reg_used ? (uint32_t{level[0]} << 8 | level[1]) : level[0];
  } else {
    pin_driven_ = true;
  }
  ready_ = true;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyDpcdBacklight::write_level(uint32_t level) {
  level = level < min_ ? min_ : (level > max_ ? max_ : level);
  if (caps_.luminance_set) {
    const uint32_t millinits = level * 1000;
    const uint8_t bytes[3] = {static_cast<uint8_t>(millinits), static_cast<uint8_t>(millinits >> 8), static_cast<uint8_t>(millinits >> 16)};
    return aux_.dpcd_write(edp_bl::kTargetLuminance, ConstByteView(bytes, 3)) ? DisplayStatus::Ok : DisplayStatus::LinkFailed;
  }
  if (caps_.aux_set) {
    const uint8_t bytes[2] = {caps_.lsb_reg_used ? static_cast<uint8_t>(level >> 8) : static_cast<uint8_t>(level),
                              caps_.lsb_reg_used ? static_cast<uint8_t>(level) : uint8_t{0}};
    return aux_.dpcd_write(edp_bl::kBrightnessMsb, ConstByteView(bytes, 2)) ? DisplayStatus::Ok : DisplayStatus::LinkFailed;
  }
  if (pwm_ == nullptr) [[unlikely]] return DisplayStatus::WrongState;
  return pwm_->set_level(level);
}

DisplayStatus IntelDisplayLegacyDpcdBacklight::enable(uint32_t level) {
  if (!ready_) [[unlikely]] return DisplayStatus::WrongState;
  // Step 1: the GPU PWM, for a panel without AUX enable.
  if (needs_pwm()) {
    if (pwm_ == nullptr) [[unlikely]] return DisplayStatus::WrongState;
    const uint32_t pwm_level = caps_.aux_set ? pwm_->max_level() : level;
    const DisplayStatus s = pwm_->enable(pwm_level);
    if (s != DisplayStatus::Ok) [[unlikely]] return s;
  }
  // Step 2: bit count, pre-divider, mode.
  if (have_pn_) {
    const uint8_t value = pn_;
    if (!aux_.dpcd_write(edp_bl::kPwmBitCount, ConstByteView(&value, 1))) [[unlikely]] return DisplayStatus::LinkFailed;
  }
  bool frequency_ok = false;
  if (have_divider_) frequency_ok = aux_.dpcd_write(edp_bl::kFrequency, ConstByteView(&divider_, 1));   // optional: failure only drops the bit
  uint8_t mode = caps_.aux_set ? edp_bl::kModeDpcd : edp_bl::kModePwm;
  mode |= caps_.luminance_set ? edp_bl::kModeLuminance : 0;
  mode |= frequency_ok ? edp_bl::kModeFrequencyEnable : 0;
  if (!aux_.dpcd_write(edp_bl::kModeSet, ConstByteView(&mode, 1))) [[unlikely]] return DisplayStatus::LinkFailed;
  // Step 3: the level.
  if (caps_.aux_set || caps_.luminance_set) {
    const DisplayStatus s = write_level(level);
    if (s != DisplayStatus::Ok) [[unlikely]] return s;
  }
  // Step 4: the enable bit.
  if (caps_.aux_enable) {
    uint8_t control = 0;
    if (!aux_.dpcd_read(edp_bl::kDisplayControl, ByteView(&control, 1))) [[unlikely]] return DisplayStatus::LinkFailed;
    control |= edp_bl::kControlEnable;
    if (!aux_.dpcd_write(edp_bl::kDisplayControl, ConstByteView(&control, 1))) [[unlikely]] return DisplayStatus::LinkFailed;
  }
  pin_driven_ = !caps_.aux_set && !caps_.luminance_set;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyDpcdBacklight::set_level(uint32_t level) {
  if (!ready_) [[unlikely]] return DisplayStatus::WrongState;
  return write_level(level);
}

DisplayStatus IntelDisplayLegacyDpcdBacklight::disable() {
  if (!ready_) [[unlikely]] return DisplayStatus::WrongState;
  if (caps_.aux_enable) {
    uint8_t control = 0;
    if (!aux_.dpcd_read(edp_bl::kDisplayControl, ByteView(&control, 1))) [[unlikely]] return DisplayStatus::LinkFailed;
    control = static_cast<uint8_t>(control & ~edp_bl::kControlEnable);
    if (!aux_.dpcd_write(edp_bl::kDisplayControl, ConstByteView(&control, 1))) [[unlikely]] return DisplayStatus::LinkFailed;
  }
  if (needs_pwm() && pwm_ != nullptr) pwm_->disable();
  return DisplayStatus::Ok;
}

}  // namespace hardware::intel_display_legacy
