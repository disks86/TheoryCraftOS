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

// The panel backlight PWM of the legacy display (docs/Hardware/Intel/DisplayLegacy.md section 12.17): the period from the PWM frequency
// and the platform's PWM clock, the polarity, Gen2-to-Gen4 combination mode with the LBPC byte in PCI configuration space, and the
// enable, level and disable sequences of every platform group. An eDP panel also needs EDP_BLC_ENABLE in PP_CONTROL
// (IntelDisplayLegacyPps::backlight_enable).
//
// Locking: one thread at a time (the family unit's mode-set lock or its backlight lock).
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"

namespace hardware::intel_display_legacy {

inline constexpr uint16_t kLbpcOffset = 0xF4;   // legacy backlight control byte in the configuration space of 0:2.0
inline constexpr uint32_t kDefaultPwmHz = 200;  // when the VBT gives no frequency

struct BacklightClocks {
  uint32_t cdclk_khz = 0;
  uint32_t rawclk_khz = 0;
};

// The PWM input clock and divider of the platform (section 12.17 table): Gen2/Gen3 CDCLK / 32 (Pineview raw clock / 32), Gen4 CDCLK /
// 128 (G4x raw clock / 128), Ironlake to Ivy Bridge raw clock / 128, Haswell/Broadwell 135 MHz (LPT-H) or 24 MHz (LPT-LP) / 128 (16
// with LPT_PWM_GRANULARITY), Valleyview/Cherryview 25 MHz (Cherryview 19.2 MHz) / 16, or raw clock / 128 with
// CBR_PWM_CLOCK_MUX_SELECT. `granularity_16` and `mux_rawclk` are those register bits.
struct PwmClock {
  uint32_t clock_khz = 0;
  uint32_t divider = 0;
};
[[nodiscard]] PwmClock backlight_pwm_clock(const Chip& chip, const BacklightClocks& clocks, bool granularity_16, bool mux_rawclk);
// The period (PWM clocks per cycle) for `hz`; empty when it is 0 or does not fit the platform's period field.
[[nodiscard]] Optional<uint32_t> backlight_period(const Chip& chip, const PwmClock& clock, uint32_t hz);

// Combination mode (Gen2 to Gen4): the LBPC byte and the PWM duty for `level` of `max`.
struct CombinedDuty {
  uint8_t lbpc = 0;
  uint32_t duty = 0;
};
[[nodiscard]] CombinedDuty combination_duty(uint32_t level, uint32_t max);

struct BacklightSetup {
  uint8_t pipe = 0;            // Gen4 pipe select; the Valleyview/Cherryview instance
  uint8_t transcoder = 0;      // Ironlake to Broadwell CPU side: transcoder A, B, C, 3 the Haswell/Broadwell eDP transcoder
  uint32_t pwm_hz = kDefaultPwmHz;
  bool active_low = false;     // VBT polarity
  bool combination = false;    // Gen2 to Gen4: the firmware left combination mode on (see combination_left_on())
  BacklightClocks clocks;
};

class IntelDisplayLegacyBacklight {
 public:
  // `pci` and `device` are needed for combination mode only (LBPC); without them combination mode is refused.
  IntelDisplayLegacyBacklight(const DisplayIo& io, const IPciBus* pci, PciAddress device);

  // Whether the firmware left Gen2-to-Gen4 combination mode on (BLM_LEGACY_MODE / BLM_COMBINATION_MODE).
  [[nodiscard]] bool combination_left_on() const;
  // Computes the period and the maximum level. InvalidArgument for a frequency the field cannot hold, a pipe or transcoder the
  // platform lacks, or combination mode without configuration space access or outside Gen2 to Gen4.
  [[nodiscard]] DisplayStatus setup(const BacklightSetup& setup);
  uint32_t max_level() const { return max_; }
  uint32_t period() const { return period_; }

  // Section 12.17 enable order, ending with `level`. WrongState before setup().
  [[nodiscard]] DisplayStatus enable(uint32_t level);
  // The level (clamped to max_level()), inverted in software where the platform has no polarity bit, split with LBPC in combination mode.
  [[nodiscard]] DisplayStatus set_level(uint32_t level);
  // Duty 0, then the enables cleared (CPU side, then PCH side).
  void disable();

 private:
  void write_duty(uint32_t duty);
  void write_lbpc(uint8_t value);
  void disable_if_enabled();

  DisplayIo io_;
  const IPciBus* pci_;
  PciAddress device_;
  BacklightSetup setup_;
  bool ready_ = false;
  bool granularity16_ = false;   // Haswell/Broadwell: SOUTH_CHICKEN2 LPT_PWM_GRANULARITY when setup() ran (12.17)
  uint32_t period_ = 0;
  uint32_t max_ = 0;
};

}  // namespace hardware::intel_display_legacy
