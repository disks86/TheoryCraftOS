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

// The brightness control of the built-in panel (docs/Hardware/Intel/DisplayLegacy.md sections 8, 12.17 and 12.17.1): the level range a
// percentage maps onto, and the EDID luminance range the DPCD backlight of an eDP panel uses in luminance mode.
//
//   PWM (12.17)    levels 0 to max_level() of IntelDisplayLegacyBacklight; the VBT's minimum brightness (block 43, 0 to 255 of the
//                  maximum) is the lowest level 0 % maps to, so that the slider never turns the panel dark (the backlight is switched
//                  off with the panel, not through the brightness).
//   DPCD (12.17.1) levels min_level() to max_level() of IntelDisplayLegacyDpcdBacklight: the PWM bit count's range, or the panel's
//                  luminance range in nits.
//
// The luminance range comes from the HDR static metadata data block of a CTA-861 extension (extended tag 6): the desired content
// maximum luminance code CV gives 50 * 2^(CV / 32) nits, the minimum code gives max * (CV / 255)^2 / 100 nits (CTA-861-G 7.5.13). A
// maximum code of 0 is taken as "not given" (the block then names no range), as is a block too short to hold the code.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

struct BrightnessRange {
  uint32_t min = 0;
  uint32_t max = 0;
  // Whether the range has at least two levels.
  [[nodiscard]] bool adjustable() const { return max > min; }
  [[nodiscard]] uint32_t steps() const { return adjustable() ? max - min + 1 : 0; }
};

// The PWM range for a backlight with `max_level` levels and the VBT minimum `vbt_min_255` (0 to 255 of the maximum, rounded).
[[nodiscard]] BrightnessRange pwm_brightness_range(uint32_t max_level, uint8_t vbt_min_255);
// The level for `percent` (clamped to 100): min + (max - min) * percent / 100, rounded to the nearest level.
[[nodiscard]] uint32_t brightness_level(const BrightnessRange& range, uint8_t percent);
// The percentage of `level` (clamped to the range), rounded to the nearest percent.
[[nodiscard]] uint8_t brightness_percent(const BrightnessRange& range, uint32_t level);

struct LuminanceRange {
  uint32_t min_nits = 0;
  uint32_t max_nits = 0;
};
// The luminance range of the HDR static metadata block of the first CTA extension that has one with a maximum luminance code. Empty
// when the EDID has none (truncated blocks included), or when the minimum is not below the maximum.
[[nodiscard]] Optional<LuminanceRange> edid_luminance_range(ConstByteView edid);
// 50 * 2^(code / 32), rounded down to whole nits (code 0 to 255: 50 to 12 525 nits).
[[nodiscard]] uint32_t cta_max_luminance_nits(uint8_t code);

}  // namespace hardware::intel_display_legacy
