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

// The backlight PWM of an eDP panel (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.16.5):
//
//   Sunrise Point (Skylake to Comet Lake)   BLC_PWM_PCH_CTL1/CTL2 at 0xC8250/0xC8254, period = 24 MHz / (Hz x 16 or x 128)
//   Broxton, Gemini Lake                    BXT_BLC_PWM_CTL/FREQ/DUTY(c) at 0xC8250 + 0x100 c, period = 19.2 MHz / Hz; controller 1
//                                           drives the utility pin (UTIL_PIN_CTL 0x48400)
//   Cannon Point and later, discrete        the Broxton registers, period = raw clock / Hz
//
// The level a user asks for (0..user_max) becomes a duty in [minimum, maximum]; the polarity goes into the control register. Not
// synchronised: one object per panel, driven from that panel's commit path.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"

namespace hardware::intel_display_skl {

// What the VBT (block 43) and the quirks (16.1) say about one panel's backlight.
struct BacklightConfig {
  uint8_t controller = 0;
  uint32_t pwm_hz = 0;          // 0: 200 Hz
  bool active_low = false;      // polarity
  uint8_t min_brightness = 0;   // 0-255, clamped to 64
  bool invert_quirk = false;    // the "invert backlight brightness" quirk: duty = maximum - level
};

enum class BacklightKind : uint8_t { None, SunrisePoint, Broxton, CannonPoint };

class IntelDisplaySklBacklight {
 public:
  static constexpr uint32_t kSptCtl1 = 0xC8250, kSptCtl2 = 0xC8254;
  static constexpr uint32_t ctl(uint32_t c) { return 0xC8250u + 0x100u * c; }
  static constexpr uint32_t freq(uint32_t c) { return 0xC8254u + 0x100u * c; }
  static constexpr uint32_t duty(uint32_t c) { return 0xC8258u + 0x100u * c; }
  static constexpr uint32_t kEnable = 1u << 31, kPolarity = 1u << 29;
  static constexpr uint32_t kSouthChicken1 = 0xC2000, kSptPwmGranularity = 1u << 0, kSecondPpsIo = 1u << 2;
  static constexpr uint32_t kUtilPinCtl = 0x48400, kUtilPinEnable = 1u << 31, kUtilPinPipeShift = 29, kUtilPinModePwm = 1u << 24,
                            kUtilPinPolarity = 1u << 22;
  static constexpr uint32_t kDefaultHz = 200, kMinBrightnessCap = 64;

  IntelDisplaySklBacklight(driver::IRegisterSpace& registers, const DisplayInfo& info, PchType pch, const BacklightConfig& config, uint32_t rawclk_khz)
      : r_(registers), info_(info), pch_(pch), config_(config), rawclk_khz_(rawclk_khz) {}

  [[nodiscard]] static BacklightKind kind_of(const DisplayInfo& info, PchType pch);
  // Controllers: 2 on Broxton/Gemini Lake, Ice Point to Alder Point (1 only when the second PPS IO is selected) and MTL PCH+; 1 on
  // Sunrise Point, Cannon Point, DG1, DG2.
  [[nodiscard]] static uint8_t controller_count(const DisplayInfo& info, PchType pch, bool second_pps_io);

  // Reads the hardware: the SPT increment, the firmware's period (kept when set, else computed from the VBT frequency), the minimum.
  // False when the controller does not exist, or the period is 0 or does not fit (a frequency the clock cannot make).
  [[nodiscard]] bool setup();
  // The period for a frequency on this platform (0 when it cannot be made).
  [[nodiscard]] uint32_t period_for(uint32_t hz) const;
  uint32_t maximum() const { return max_; }
  uint32_t minimum() const { return min_; }
  bool enabled_by_firmware() const { return firmware_enabled_; }
  bool alternate_increment() const { return alternate_increment_; }

  // The duty for a user level (clamped to user_max) and what is written for it (the quirk's inversion applied).
  [[nodiscard]] uint32_t duty_for(uint32_t level, uint32_t user_max) const;
  // Enable steps 1-3 (and the utility pin first on Broxton controller 1, routed to `pipe`).
  void enable(uint8_t pipe, uint32_t level, uint32_t user_max);
  void set_level(uint32_t level, uint32_t user_max);
  // Duty 0, the PWM off, the utility pin off.
  void disable();
  // The duty the hardware has now.
  [[nodiscard]] uint32_t hardware_duty();

 private:
  void write_duty(uint32_t value);
  uint32_t ctl_reg() const { return kind_ == BacklightKind::SunrisePoint ? kSptCtl1 : ctl(config_.controller); }

  driver::IRegisterSpace& r_;
  DisplayInfo info_;
  PchType pch_;
  BacklightConfig config_;
  uint32_t rawclk_khz_;
  BacklightKind kind_ = BacklightKind::None;
  uint32_t max_ = 0, min_ = 0;
  bool firmware_enabled_ = false, alternate_increment_ = false;
};

}  // namespace hardware::intel_display_skl
