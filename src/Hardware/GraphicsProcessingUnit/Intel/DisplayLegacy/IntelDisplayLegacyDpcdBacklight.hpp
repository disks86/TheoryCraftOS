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

// The eDP backlight through the DPCD, VESA interface (docs/Hardware/Intel/DisplayLegacy.md section 12.17.1): the choice of method from
// the VBT backlight type and the sink's revision, the capability bytes 0x700..0x703, the level range (PWM bit count or luminance), the
// PWM frequency pre-divider search, reading the current level, and the enable, level and disable sequences, with the GPU PWM of section
// 12.17 (IntelDisplayLegacyBacklight) where the panel takes its enable or brightness from the pin.
//
// The interface is the panel's, so nothing here depends on the platform. Locking: one thread at a time (the family unit's backlight
// lock); every call does AUX transactions and may sleep.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyBacklight.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

namespace edp_bl {
// DPCD addresses (section 12.17.1).
inline constexpr uint32_t kEdpRevision = 0x700, kGeneralCap1 = 0x701, kBacklightAdjustCap = 0x702, kGeneralCap2 = 0x703;
inline constexpr uint32_t kDisplayControl = 0x720, kModeSet = 0x721, kBrightnessMsb = 0x722, kBrightnessLsb = 0x723;
inline constexpr uint32_t kPwmBitCount = 0x724, kPwmBitCountMin = 0x725, kPwmBitCountMax = 0x726, kFrequency = 0x728;
inline constexpr uint32_t kTargetLuminance = 0x734;
// Bits.
inline constexpr uint8_t kCap1TconAdjust = 0x01, kCap1AuxEnable = 0x04;
inline constexpr uint8_t kAdjustPwmPin = 0x01, kAdjustAuxSet = 0x02, kAdjustByteCount = 0x04, kAdjustFrequency = 0x20;
inline constexpr uint8_t kCap2Luminance = 0x10, kCap2Smooth = 0x40;
inline constexpr uint8_t kControlEnable = 0x01;
inline constexpr uint8_t kModeMask = 0x03, kModePwm = 0, kModePreset = 1, kModeDpcd = 2, kModeProduct = 3, kModeFrequencyEnable = 0x08,
                         kModeLuminance = 0x80;
inline constexpr uint8_t kBitCountMask = 0x1F;
inline constexpr uint8_t kEdp15 = 6;   // revision code of eDP 1.5
inline constexpr uint32_t kFrequencyBaseHz = 27000000;
inline constexpr uint32_t kDefaultMaxNits = 512;
}  // namespace edp_bl

// The VBT backlight control type (section 12.17.1).
enum class VbtBacklightType : uint8_t { Pmic = 0, LpssPwm = 1, DdiPwm = 2, DsiDcs = 3, PanelDriver = 4, VesaEdpAux = 5 };

// Whether the VESA DPCD interface is tried (Linux default behaviour): VBT type 5, an eDP 1.5 or newer sink, or a per-sink quirk.
// Type 2 would first try Intel's proprietary interface, which the document does not describe (open gap); it then falls back to the PWM.
[[nodiscard]] bool try_vesa_backlight(VbtBacklightType type, uint8_t edp_revision, bool quirk_force_dpcd);

struct EdpBacklightCaps {
  uint8_t revision = 0;
  uint8_t cap1 = 0, adjust = 0, cap2 = 0;
  bool aux_enable = false;      // 0x701 bit 2
  bool aux_set = false;         // 0x702 bit 1
  bool lsb_reg_used = false;    // 0x702 bit 2: 16-bit level
  bool luminance_set = false;   // revision >= 1.5 and 0x703 bit 4
  bool frequency_set = false;   // 0x702 bit 5
};
// Decodes the four capability bytes.
[[nodiscard]] EdpBacklightCaps decode_edp_backlight_caps(const uint8_t bytes[4]);
// The usability rule: (luminance and smooth) or (TCON adjust and AUX set, with 1 <= pn_min <= pn_max).
[[nodiscard]] bool vesa_backlight_usable(const EdpBacklightCaps& caps, uint8_t pn_min, uint8_t pn_max);

// Step 3: the bit count and pre-divider for `hz`. Empty when the window cannot be met (the panel's bit count is kept).
struct EdpPwmFrequency {
  uint8_t pn = 0;
  uint8_t divider = 0;   // F for 0x728
};
[[nodiscard]] Optional<EdpPwmFrequency> edp_pwm_frequency(uint32_t hz, uint8_t pn_min, uint8_t pn_max);

struct EdpBacklightSetup {
  uint32_t pwm_hz = 0;                 // the VBT PWM frequency, 0 when it gives none
  bool has_luminance_range = false;    // the EDID's luminance data
  uint32_t min_nits = 0, max_nits = edp_bl::kDefaultMaxNits;
};

class IntelDisplayLegacyDpcdBacklight {
 public:
  // `pwm`: the GPU PWM for panels that take enable or brightness from the pin (already set up), or nullptr when the panel needs none.
  IntelDisplayLegacyDpcdBacklight(IDpcdAux& aux, IntelDisplayLegacyBacklight* pwm) : aux_(aux), pwm_(pwm) {}

  // Initialisation steps 1 to 4. Refused when the VESA interface is not usable (an inverted bit-count range included); LinkFailed on
  // an AUX failure; InvalidArgument when the EDID luminance range is inverted.
  [[nodiscard]] DisplayStatus init(const EdpBacklightSetup& setup);
  const EdpBacklightCaps& caps() const { return caps_; }
  uint32_t min_level() const { return min_; }
  uint32_t max_level() const { return max_; }
  uint8_t bit_count() const { return pn_; }
  bool pre_divider() const { return have_divider_; }
  uint8_t divider() const { return divider_; }
  // The level read at init (the panel's current one), or 0 when the PWM pin drives it.
  uint32_t current_level() const { return current_; }
  bool driven_by_pin() const { return pin_driven_; }

  // Enable steps 1 to 4 ending at `level` (clamped). WrongState before init; LinkFailed on an AUX failure; WrongState when the panel
  // needs the GPU PWM and none was given.
  [[nodiscard]] DisplayStatus enable(uint32_t level);
  // Step 3 alone.
  [[nodiscard]] DisplayStatus set_level(uint32_t level);
  [[nodiscard]] DisplayStatus disable();

 private:
  bool needs_pwm() const { return !caps_.aux_enable && !caps_.luminance_set; }
  [[nodiscard]] DisplayStatus write_level(uint32_t level);

  IDpcdAux& aux_;
  IntelDisplayLegacyBacklight* pwm_;
  EdpBacklightCaps caps_;
  uint32_t min_ = 0, max_ = 0, current_ = 0;
  uint8_t pn_ = 0, divider_ = 0;
  bool have_pn_ = false, have_divider_ = false, pin_driven_ = false, ready_ = false;
};

}  // namespace hardware::intel_display_legacy
