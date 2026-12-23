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

// Fan and core voltage of an NV30/NV40-family board (docs/Hardware/Nvidia/NV30NV40.md section 15 "Fan" and "Voltage";
// docs/Hardware/Nvidia/VideoBios.PerfTables.md sections 3 and 6, "Driving the fan"):
//   - Nv30Fan: the fan GPIO (function 0x09) decides the mode. A PWM pin on line 2 (0x0010f0: bit 31 enable, 30:16 duty, 14:0 period) or
//     line 9 (0x0015f4 enable and duty, 0x0015f8 period) is driven as a PWM, inverted on this family (VideoBios: NV40 and earlier);
//     any other fan line, or a fan table of type "toggle", is driven as a software PWM of 100 ms (tick() is the caller's timer
//     callback). The duty is clamped to the VBIOS minimum and maximum. The tachometer (function 0x3d) is measured by polling: one
//     revolution is 4 intervals of the sense line, timed with PTIMER, for at most 250 ms.
//   - Nv30Voltage: the VID GPIO lines (functions VID0-VID7) select an entry of the VBIOS voltage table; set() picks the lowest voltage
//     at or above the request among the VIDs the board's lines can express (VideoBios choose_vid) and drives every usable line; get()
//     reads the lines back and maps the VID to its voltage. The caller orders it around clock changes: raise the voltage before raising
//     clocks and lower it after lowering them (section 15).
//
// Not synchronized: the power thread of the driver owns both objects.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Gpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Status.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPower.hpp"

namespace hardware::nv_nv30 {

// ---- Fan ----

enum class Nv30FanMode : uint8_t { None, Pwm, Toggle };

// The software PWM of a toggled fan: 100 ms period (VideoBios.PerfTables.md section 6).
inline constexpr uint64_t kNv30FanTogglePeriodUs = 100'000;
// The tachometer: poll every 0.5 ms (section 15 allows 0.5 - 1 ms), stop after 5 edges or 250 ms.
inline constexpr uint64_t kNv30TachPollUs = 500, kNv30TachWindowUs = 250'000;
inline constexpr uint32_t kNv30TachEdges = 5;

class Nv30Fan {
 public:
  Nv30Fan(driver::IRegisterSpace& bar0, driver::ITimeSource& time, Nv30Gpio& gpio) : bar0_(bar0), time_(time), gpio_(gpio) {}

  // Chooses the mode from the fan GPIO entry (nullptr: the board has none), the VBIOS fan settings and the perf table's PWM divisor
  // (0: none). PWM keeps the period the VBIOS programmed into the line's register and falls back to the perf divisor when it reads 0.
  // Unsupported (mode None) when there is no fan or the fan line is an input (VideoBios fan_gpio_usable), or a PWM line has neither a
  // period nor a divisor; BadArgument for a divisor the line's period field cannot hold.
  [[nodiscard]] Nv30Status attach(const nv_vbios::NvVbiosGpioEntry* fan, const nv_vbios::NvVbiosFanSettings& settings, uint32_t perf_pwm_divisor);
  Nv30FanMode mode() const { return mode_; }
  uint32_t period() const { return period_; }

  // Sets the speed (clamped to the settings' minimum and maximum). PWM: the duty register; toggle: the software PWM's duty, with the line
  // set at once (0 % off, 100 % on, otherwise on and a new cycle). Unsupported without a fan; BadArgument above 100 %.
  [[nodiscard]] Nv30Status set_percent(uint32_t percent);
  // The current speed: PWM read back from the register (with the inversion), toggle the duty last set.
  [[nodiscard]] Nv30Status get_percent(uint32_t* percent);
  // The software PWM: call at the deadline it returned last (or after set_percent); returns the next deadline in now_us() terms, 0 when
  // no timer is needed (PWM mode, 0 % or 100 %).
  uint64_t tick();
  uint64_t next_deadline_us() const { return deadline_us_; }

  // The fan speed from the FAN_SENSE line (nullptr: none, Unsupported). 0 when the fan is stopped or slower than the window allows.
  // NoDevice when PTIMER cannot be read (or goes backwards), Timeout when PTIMER stops counting (the poll count runs out first).
  [[nodiscard]] Nv30Status read_rpm(const nv_vbios::NvVbiosGpioEntry* sense, uint32_t* rpm);

 private:
  void write_pwm(uint32_t duty);
  [[nodiscard]] bool read_pwm(uint32_t* duty) const;
  void toggle_line(bool on);

  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  Nv30Gpio& gpio_;
  Nv30FanMode mode_ = Nv30FanMode::None;
  nv_vbios::NvVbiosGpioEntry entry_{};
  uint32_t period_ = 0;
  bool inverted_ = false;
  uint8_t min_duty_ = 0, max_duty_ = 100;
  uint32_t toggle_percent_ = 100;   // the starting duty of a toggled fan
  bool toggle_on_ = false;
  uint64_t deadline_us_ = 0;
};

// ---- Voltage ----

class Nv30Voltage {
 public:
  explicit Nv30Voltage(Nv30Gpio& gpio) : gpio_(gpio) {}

  // Takes the parsed voltage table and finds the GPIO entry of each VID bit. Unsupported for a PWM regulator (version 0x50 PWM, not on
  // this family) or when no VID bit of the table's mask has a line.
  [[nodiscard]] Nv30Status attach(const nv_vbios::NvVbiosRom& rom, const nv_vbios::NvVbiosVoltageTable& table);
  uint8_t usable_mask() const { return usable_mask_; }

  // The lowest voltage at or above `request_uv` that the usable VID bits reach; drives each usable VID line. BadArgument when no entry
  // reaches the request; Unsupported before attach.
  [[nodiscard]] Nv30Status set(uint32_t request_uv, uint32_t* chosen_uv);
  // The voltage of the VID the lines show. Unsupported before attach, BadArgument when the table has no entry with that VID.
  [[nodiscard]] Nv30Status get(uint32_t* uv);

 private:
  Nv30Gpio& gpio_;
  const nv_vbios::NvVbiosRom* rom_ = nullptr;
  nv_vbios::NvVbiosVoltageTable table_{};
  nv_vbios::NvVbiosGpioEntry vid_[8]{};
  uint8_t usable_mask_ = 0;
};

}  // namespace hardware::nv_nv30
