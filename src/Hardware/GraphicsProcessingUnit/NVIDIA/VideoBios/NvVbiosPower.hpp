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

// Voltage, voltage map, thermal and fan tables of the NVIDIA video BIOS and the rules a driver applies with them
// (docs/Hardware/Nvidia/VideoBios.PerfTables.md sections 3 - 6): the GPIO VID and PWM regulator arithmetic, the speedo/temperature
// voltage map, the thermal thresholds and sensor calibration with their defaults, the fan settings, and the automatic fan control
// rules (trip points, linear, "other"), all in integers.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPerf.hpp"

namespace hardware {
namespace nv_vbios {

// --- Voltage table -----------------------------------------------------------------------------------------------------------------------

// GPIO functions of the voltage ID bits 0 - 7 and of the PWM regulator.
inline constexpr uint8_t kGpioVid[8] = {0x04, 0x05, 0x06, 0x1a, 0x73, 0x74, 0x75, 0x76};
inline constexpr uint8_t kGpioVidPwm = 0x81;
// The PWM regulator registers (GK104 and later) and the PWM clock.
inline constexpr uint32_t kPwmPeriodRegister = 0x020340, kPwmDutyRegister = 0x020344, kPwmLatch = 0x80000000;
inline constexpr uint32_t kPwmClockHz = 27648000;

struct NvVbiosVoltageTable {
  uint32_t table = 0;
  uint8_t version = 0, header_length = 0, entry_count = 0, entry_length = 0;
  uint8_t vid_mask = 0;
  bool ranged = false;          // VID v gives base + v x step (version 0x40; 0x50 GPIO mode with flag bit 1)
  bool pwm = false;             // version 0x50 flag bit 0: a PWM regulator
  int32_t base_uv = 0, step_uv = 0;
  uint32_t min_uv = 0, max_uv = 0;
  uint32_t pwm_hz = 0;          // PWM mode: the frequency, taken as Hz (see the status file's open gaps)
  uint32_t range_uv = 0;        // PWM mode: the voltage span from duty 0 to duty 100 %
};
[[nodiscard]] NvVbiosTableStatus parse_voltage_table(const NvVbiosRom& rom, uint32_t table, NvVbiosVoltageTable* out);
// Entry `index` of a table that is not ranged (versions 0x12, 0x20, 0x30, 0x50 GPIO).
[[nodiscard]] NvVbiosTableStatus read_voltage_entry(const NvVbiosRom& rom, const NvVbiosVoltageTable& table, uint32_t index, uint32_t* uv,
                                                    uint8_t* vid);
// The VID mask bits that have a GPIO: bit i survives when `gpio_present[i]` (function kGpioVid[i] is in the GPIO table).
uint8_t usable_vid_mask(uint8_t vid_mask, const bool (&gpio_present)[8]);
// The VID whose voltage is the smallest at or above `request_uv`, among VIDs using only `usable_mask` bits. Absent if none reaches it.
[[nodiscard]] NvVbiosTableStatus choose_vid(const NvVbiosRom& rom, const NvVbiosVoltageTable& table, uint8_t usable_mask, uint32_t request_uv,
                                            uint8_t* vid, uint32_t* uv);
// The regulator in use: PWM only for a version 0x50 PWM table whose PWM GPIO (function 0x81) exists; otherwise GPIO mode.
bool voltage_uses_pwm(const NvVbiosVoltageTable& table, bool pwm_gpio_present);
// The PWM period (27.648 MHz clock / frequency); false for a frequency of 0 or above the clock.
[[nodiscard]] bool pwm_period(uint32_t pwm_hz, uint32_t* period);
// duty = ceil((uv - base) x period / range), within [0, period]. False for a range of 0.
[[nodiscard]] bool pwm_duty(const NvVbiosVoltageTable& table, uint32_t period, uint32_t uv, uint32_t* duty);
// Programs the PWM regulator: period, then duty with the latch bit. False (nothing written) when the table cannot give a duty.
[[nodiscard]] bool pwm_set_voltage(driver::IRegisterSpace& registers, const NvVbiosVoltageTable& table, uint32_t uv);
// The current voltage: base + range x duty / period (the latch bit is not part of the duty). False for a period of 0.
[[nodiscard]] bool pwm_get_voltage(driver::IRegisterSpace& registers, const NvVbiosVoltageTable& table, uint32_t* uv);

// --- Voltage map -------------------------------------------------------------------------------------------------------------------------

struct NvVbiosVmapTable {
  uint32_t table = 0;
  uint8_t version = 0, header_length = 0, entry_count = 0, entry_length = 0;
  uint8_t max_id[3] = {0xff, 0xff, 0xff};   // version 0x20: +7, +8, +0x0c (0xff none)
};
struct NvVbiosVmapEntry {
  uint8_t mode = 0;
  uint8_t link = 0xff;
  uint32_t min_uv = 0, max_uv = 0;
  int32_t arg[6] = {};
};
[[nodiscard]] NvVbiosTableStatus parse_vmap_table(const NvVbiosRom& rom, uint32_t table, NvVbiosVmapTable* out);
[[nodiscard]] NvVbiosTableStatus read_vmap_entry(const NvVbiosRom& rom, const NvVbiosVmapTable& table, uint32_t id, NvVbiosVmapEntry* out);
// The voltage of `id` for speedo `speedo` and temperature `celsius` (`table` nullptr: no vmap, id n = n x 10000 uV). Linked entries are
// added; a chain longer than the table (a loop) or an arithmetic overflow is Invalid.
[[nodiscard]] NvVbiosTableStatus vmap_voltage(const NvVbiosRom& rom, const NvVbiosVmapTable* table, uint32_t id, int32_t speedo, int32_t celsius,
                                              uint32_t* uv);
// The minimum voltage of `id`: its min plus the linked entries' minimums.
[[nodiscard]] NvVbiosTableStatus vmap_min_voltage(const NvVbiosRom& rom, const NvVbiosVmapTable* table, uint32_t id, uint32_t* uv);
// A speedo of 0 or less means voltage scaling is not possible.
inline bool speedo_usable(int32_t speedo) { return speedo > 0; }

// --- Thermal table -----------------------------------------------------------------------------------------------------------------------

struct NvVbiosThreshold {
  int32_t celsius = 0;
  uint8_t hysteresis = 0;
  bool from_table = false;
};
struct NvVbiosThermalSensor {
  int32_t offset_constant = 0;                 // (s8 at +2 of the first sensor-section entry) / 2
  int16_t offset_numerator = 0, offset_denominator = 0, slope_multiplier = 0, slope_divisor = 0;
  NvVbiosThreshold fan_boost{90, 3, false}, down_clock{95, 3, false}, critical{105, 5, false}, shutdown{135, 5, false};
  bool calibrated() const { return offset_numerator != 0 && offset_denominator != 0 && slope_multiplier != 0 && slope_divisor != 0; }
};
// Thresholds and calibration of the core sensor (threshold section 0, sensor section 0); parsing stops at an ambient section.
[[nodiscard]] NvVbiosTableStatus parse_thermal_sensor(const NvVbiosRom& rom, uint32_t table, NvVbiosThermalSensor* out);
// The on-die sensor formula (NV40 to Tesla): raw x slope_mult / slope_div + offset_num / offset_den + offset_constant - 8, at least 0.
// False when any calibration value is 0 (the sensor is unusable).
[[nodiscard]] bool sensor_temperature(const NvVbiosThermalSensor& sensor, int32_t raw, int32_t* celsius);

enum class NvVbiosFanMode : uint8_t { TripPoints, Linear, Other };
struct NvVbiosTripPoint {
  int32_t celsius = 0;
  uint8_t hysteresis = 0;
  uint8_t duty = 0;
};
struct NvVbiosFanSettings {
  static constexpr uint32_t kMaxTripPoints = 16;
  NvVbiosFanMode mode = NvVbiosFanMode::Other;
  uint8_t min_duty = 0, max_duty = 100;
  uint32_t pwm_hz = 0;                        // 0: use the perf table's PWM divisor
  uint32_t bump_ms = 500, slowdown_ms = 2000;
  int32_t linear_min_c = 40, linear_max_c = 85;
  NvVbiosTripPoint trip[kMaxTripPoints];
  uint8_t trip_count = 0;
  bool trips_truncated = false;
  bool from_fan_table = false;                // a fan table (BIT 'P' +0x58) supplied type, duties and frequency
  uint8_t fan_type = 0xff;                    // fan table: 0 toggle, 1 and 2 PWM; 0xff: no fan table
  bool toggle() const { return fan_type == 0; }
};
// The fan items of the thermal table (read from the whole table), with the defaults and clamps.
[[nodiscard]] NvVbiosTableStatus parse_thermal_fan(const NvVbiosRom& rom, uint32_t table, NvVbiosFanSettings* out);
// Applies the fan table (version 0x10, entry 0) on top of `fan`: type, duties, PWM frequency; linear control. Leaves `fan` unchanged
// unless Ok.
[[nodiscard]] NvVbiosTableStatus apply_fan_table(const NvVbiosRom& rom, uint32_t table, NvVbiosFanSettings* fan);

// The fan GPIO (function 0x09): no fan when its line is not 16 and its entry marks it as an input (log bit 1).
bool fan_gpio_usable(uint8_t line, uint8_t log_on);
// Trip-point mode. `last` is the trip point chosen last time (-1: none) and is updated.
uint8_t fan_duty_trip_points(const NvVbiosFanSettings& fan, int32_t celsius, int32_t* last);
// Linear between (min_c, min_duty) and (max_c, max_duty).
uint8_t fan_duty_linear(uint8_t min_duty, uint8_t max_duty, int32_t min_c, int32_t max_c, int32_t celsius);
// The automatic target duty for the settings' mode. `perf_duty` is the duty the current performance level asks for (-1: none), used
// in "other" mode, which is otherwise linear between 30 C and the fan-boost threshold.
uint8_t fan_target_duty(const NvVbiosFanSettings& fan, const NvVbiosThermalSensor& sensor, int32_t celsius, int32_t perf_duty, int32_t* last_trip);
// The next duty on the way from `current` to `target` (at most 3 % per step) and how long to wait before the step after it.
uint8_t fan_step(const NvVbiosFanSettings& fan, uint8_t current, uint8_t target, uint32_t* wait_ms);
// The PWM duty for `percent` of `period` ((period x percent + 99) / 100), inverted (period - duty) when `inverted`.
[[nodiscard]] bool fan_pwm_duty(uint32_t period, uint32_t percent, bool inverted, uint32_t* duty);
// And back: duty x 100 / period with the same inversion. False for a period of 0 or a duty above it.
[[nodiscard]] bool fan_pwm_percent(uint32_t period, uint32_t duty, bool inverted, uint32_t* percent);
// The fan PWM is inverted on NV40 and earlier (the caller knows the generation) and when the fan GPIO's log[0] bit 0 is set.
inline bool fan_pwm_inverted(bool nv40_or_earlier, uint8_t log_off) { return nv40_or_earlier || (log_off & 1) != 0; }

}  // namespace nv_vbios
}  // namespace hardware
