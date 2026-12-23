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

// Thermal sensor, fans and the PWM voltage regulator of a Kepler GPU (docs/Hardware/Nvidia/NVE0Kepler.md 5.9, 15.2): the sensor set-up
// with its fuse check and 20 ms settle, the temperature read, the fan PWM unit of a GPIO line and its enable, PWM 0/1 and the PTHERM
// PWM (divider and latched duty), the tachometer set-up and speed, the PWM voltage arithmetic and registers, and the PTHERM shutdown.
//
// The parameters the VBIOS gives (voltage base, range and PWM frequency, the fan and tachometer GPIO lines, the thermal thresholds) are
// inputs here: they come from the VideoBios unit's tables.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_kepler {

inline constexpr uint64_t kNvKeplerSensorSettleUs = 20'000;

// 15.2 temperature set-up: Unsupported when fuse 0x1a8 does not read 1 (the sensor is not calibrated: no temperature on this board;
// nothing written), DeviceLost when the fuse window reads all-ones. Otherwise 0x020008 bits 0x80008000 = 0x80000000, 0x02000c bits
// 0x80000003 = 0, then a 20 ms wait.
[[nodiscard]] NvKeplerStatus nvk_therm_sensor_init(driver::IRegisterSpace& bar0, driver::ITimeSource& time);
// 0x020400: the temperature in degrees Celsius. Empty for an all-ones read. Valid only after nvk_therm_sensor_init returned Ok.
[[nodiscard]] Optional<uint32_t> nvk_therm_temperature(driver::IRegisterSpace& bar0);
// 15.2 shutdown (suspend): 0x020000 = 0, 0x020100 = 0xffffffff, 0x001100 = 0x00010000.
void nvk_therm_fini(driver::IRegisterSpace& bar0);

// ---- Fans ----

enum class NvKeplerPwm : uint8_t { Pwm0, Pwm1, Ptherm };
// The PWM unit a fan GPIO line drives (0x00d610 + line * 4 bits 4:0: 0x1c PWM 0, 0x19 PWM 1, 0x00 or 0x1e the PTHERM PWM). Empty for any
// other function value, a line past 31, or an all-ones read.
[[nodiscard]] Optional<NvKeplerPwm> nvk_fan_pwm_unit(driver::IRegisterSpace& bar0, uint32_t line);
// Enabling PWM 0/1 on a line sets its bit 6 (bits 7:6 = 01). Nothing to do for the PTHERM PWM. BadArgument for a line past 31.
[[nodiscard]] NvKeplerStatus nvk_fan_pwm_enable(driver::IRegisterSpace& bar0, uint32_t line, NvKeplerPwm unit);
// The PWM clock in Hz: crystal * 1000 / 20 for PWM 0/1, crystal * 1000 / 10 for the PTHERM PWM.
constexpr uint32_t nvk_pwm_clock_hz(uint32_t crystal_khz, NvKeplerPwm unit) {
  return unit == NvKeplerPwm::Ptherm ? crystal_khz * 100u : crystal_khz * 50u;
}
// PWM 0/1: 0x00e114 + n * 8 = divider, 0x00e118 + n * 8 = duty | 0x80000000. PTHERM: 0x0200d8 bits 12:0 = divider (upper bits kept),
// 0x0200dc = duty | 0x40000000. BadArgument for a zero divider, a duty above the divider, or a value that does not fit (13 bits for the
// PTHERM PWM, 31 bits for PWM 0/1).
[[nodiscard]] NvKeplerStatus nvk_pwm_set(driver::IRegisterSpace& bar0, NvKeplerPwm unit, uint32_t divider, uint32_t duty);
struct NvKeplerPwmValue {
  uint32_t divider = 0;
  uint32_t duty = 0;
};
// Reads them back (the latch bit removed). Empty for an all-ones read.
[[nodiscard]] Optional<NvKeplerPwmValue> nvk_pwm_get(driver::IRegisterSpace& bar0, NvKeplerPwm unit);

// Tachometer (gf119 set-up, 15.2): 0x00e720 bits 1:0 = 2; with a tachometer line, 0x00d79c bits 7:0 = line, 0x00e724 = crystal * 1000
// and 0x00e720 bit 0 set; then 0x00e720 bit 1 cleared. `line` < 0 means the DCB has no tachometer GPIO. BadArgument for a line past 255.
[[nodiscard]] NvKeplerStatus nvk_tach_init(driver::IRegisterSpace& bar0, uint32_t crystal_khz, int32_t line);
// RPM = (0x00e728 bits 15:0) * 60 / 2 when 0x00e720 bit 0 is set; empty when it is clear (no tachometer) or on an all-ones read.
[[nodiscard]] Optional<uint32_t> nvk_tach_rpm(driver::IRegisterSpace& bar0);

// ---- PWM voltage regulator (15.2) ----

struct NvKeplerVoltagePwm {
  uint32_t base_uv = 0;      // VBIOS voltage table: the voltage at duty 0
  uint32_t range_uv = 0;     // the voltage span of a full duty cycle
  uint32_t frequency_hz = 0; // the PWM frequency
};
// divider = 27648000 / frequency. Empty for a frequency of 0 or above 27648000 (divider 0).
[[nodiscard]] Optional<uint32_t> nvk_voltage_pwm_divider(const NvKeplerVoltagePwm& pwm);
// duty = ceil((uv - base) * divider / range). Empty for a voltage outside [base, base + range] or a zero range.
[[nodiscard]] Optional<uint32_t> nvk_voltage_pwm_duty(const NvKeplerVoltagePwm& pwm, uint32_t divider, uint32_t uv);
// uV = base + range * duty / divider.
[[nodiscard]] Optional<uint32_t> nvk_voltage_pwm_uv(const NvKeplerVoltagePwm& pwm, uint32_t divider, uint32_t duty);
// 0x020340 = divider, 0x020344 = 0x80000000 | duty. BadArgument for a voltage or frequency the arithmetic refuses (nothing written).
[[nodiscard]] NvKeplerStatus nvk_voltage_set(driver::IRegisterSpace& bar0, const NvKeplerVoltagePwm& pwm, uint32_t uv);
// The voltage the registers give; empty for a zero divider or an all-ones read.
[[nodiscard]] Optional<uint32_t> nvk_voltage_get(driver::IRegisterSpace& bar0, const NvKeplerVoltagePwm& pwm);

}  // namespace hardware::nv_kepler
