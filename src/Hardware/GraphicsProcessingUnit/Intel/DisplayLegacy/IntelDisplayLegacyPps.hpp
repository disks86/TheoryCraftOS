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

// The panel power sequencer (docs/Hardware/Intel/DisplayLegacy.md section 12.16): the delays (from the VBT, the registers, or the
// eDP limits), the divider, and the VDD, panel and backlight-enable sequences with the waits between them. One object per PPS
// instance: GMCH and PCH have one, Valleyview/Cherryview one per pipe A/B.
//
// Locking: an object is used by one thread at a time (the family unit's mode-set lock).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"

namespace hardware::intel_display_legacy {

// All in units of 100 microseconds, as in the VBT and the delay registers (the power cycle register field is in 100 ms units).
struct PpsDelays {
  uint32_t power_up = 0;       // T1+T3: power on to panel ready
  uint32_t backlight_on = 0;   // T8: panel ready to backlight on
  uint32_t backlight_off = 0;  // T9: backlight off to link off
  uint32_t power_down = 0;     // T10: link off to power off
  uint32_t power_cycle = 0;    // T11+T12: power off to the next power on
};

// The eDP specification limits used when the VBT and the registers both give 0 (210, 50, 50, 500, 510 ms).
inline constexpr PpsDelays kEdpSpecDelays{2100, 500, 500, 5000, 5100};
// The Gen2 to Gen4 LVDS defaults when all four delay fields are 0 (power-up 40 ms, backlight-on 200, power-down 35, backlight-off 200).
inline constexpr PpsDelays kLegacyLvdsDelays{400, 2000, 2000, 350, 0};

// The port a PPS drives (PP_ON_DELAYS 31:30).
enum class PpsPort : uint8_t { Lvds, DpA, DpB, DpC, DpD };

// The eDP rule: each delay the larger of the VBT and the register value, the specification limit where both are 0.
[[nodiscard]] PpsDelays choose_edp_delays(const PpsDelays& vbt, const PpsDelays& registers);
// The delays a register set holds (T11+T12 from PP_DIVISOR 4:0: (field - 1) * 100 ms; 0 if the field is 0).
[[nodiscard]] PpsDelays decode_pps_delays(uint32_t on_delays, uint32_t off_delays, uint32_t divisor);

struct PpsRegisters {
  uint32_t on_delays = 0, off_delays = 0, divisor = 0;
};
// The values to write: port select (Valleyview/Cherryview: port number, 1 B, 2 C; PCH: 0 LVDS, 1 A, 2 C, 3 D; GMCH: none),
// T1+T3 and T8, T10 and T9, divider (100 * rawclk_MHz / 2 - 1) << 8 | (ceil(T11+T12 / 100 ms) + 1). Empty for a port the platform's
// PPS cannot select, a delay above its 13-bit field, or a power cycle above the 5-bit field.
[[nodiscard]] Optional<PpsRegisters> encode_pps(Platform platform, PpsPort port, const PpsDelays& delays, uint32_t rawclk_khz);

class IntelDisplayLegacyPps {
 public:
  static constexpr uint64_t kPanelOnTimeoutUs = 5000000;   // PP_STATUS on/off idle
  static constexpr uint64_t kPollUs = 10000;

  // `instance`: 0 on GMCH/PCH, the pipe (0, 1) on Valleyview/Cherryview.
  IntelDisplayLegacyPps(const DisplayIo& io, uint8_t instance);

  // Reads the delays the firmware left in the registers.
  [[nodiscard]] PpsDelays read_delays() const;
  // Programs the delays, the port select and the divider (InvalidArgument when encode_pps refuses them), and keeps them for the
  // waits of the sequences.
  [[nodiscard]] DisplayStatus program(PpsPort port, const PpsDelays& delays, uint32_t rawclk_khz);
  // LVDS: keeps the firmware's values and divider (the four delay fields all 0 before Ironlake: the legacy defaults) and writes them
  // back before enabling.
  [[nodiscard]] DisplayStatus adopt_lvds_firmware_values();
  void use_delays(const PpsDelays& delays) { delays_ = delays; }
  const PpsDelays& delays() const { return delays_; }

  [[nodiscard]] bool panel_on() const;
  [[nodiscard]] bool vdd_on() const;

  // VDD for AUX while the panel is off: waits the power cycle delay if the panel is off, sets EDP_FORCE_VDD, waits T1+T3 if the panel
  // was off. Nothing if VDD is already forced.
  void vdd_enable();
  // Clears EDP_FORCE_VDD and counts it as a power-off for the cycle delay.
  void vdd_disable();
  // Section 12.16 "Panel on": Timeout (with the power request withdrawn again) when PP_STATUS does not reach "on, idle" in 5 s.
  [[nodiscard]] DisplayStatus power_on();
  // "Panel off" after the T9 wait since the backlight went off: Timeout when PP_STATUS does not reach "off, idle" in 5 s.
  [[nodiscard]] DisplayStatus power_off();
  // Backlight enable output: on after T8 since the panel came on; off records the time for T9.
  void backlight_enable();
  void backlight_disable();

 private:
  [[nodiscard]] uint32_t control() const { return io_.read(reg::kPpControl, instance_) & 0xFFFFu; }
  void write_control(uint32_t value);
  void wait_since(uint64_t since_us, uint32_t delay_100us);

  DisplayIo io_;
  uint8_t instance_;
  PpsDelays delays_;
  bool lvds_values_ = false;
  PpsRegisters saved_;
  static constexpr uint64_t kNever = ~uint64_t{0};
  uint64_t last_off_us_ = kNever;
  uint64_t last_on_us_ = kNever;
  uint64_t last_backlight_off_us_ = kNever;
};

}  // namespace hardware::intel_display_legacy
