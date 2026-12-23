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

// Temperature, fan and the board's GPIO / bit-banged I2C on Fermi (docs/Hardware/Nvidia/NVC0Fermi.md 15.6 and 15.7, with the G94 PWM
// and GPIO forms of NV50Tesla.md 15.4 that 15.6 refers to):
//
// - the internal sensor, usable only when fuse 0x1a8 is 1, with its calibration at init and the 20 ms settle;
// - the fan tachometer, GT215 style (line in 0x00e720 bits 20:16) on GF100-GF116 and with the line in 0x00d79c on GF117/GF119;
// - the fan PWM: GT215 style on GF100-GF116 (GPIO lines 4, 9 and 16 to PWM 0/1 through 0x00e100/0x00e28c), and the per-line control of
//   GF117/GF119 (PWM 0, PWM 1 or the PTHERM PWM chosen by bits 4:0 of 0x00d610 + line*4);
// - the GPIO and I2C generation each chip uses, for NvVbiosGpio and NvVbiosI2cBitBang (GF117 has the GF119 GPIO and I2C ports although its
//   chipset number is below GF119's).
//
// The functions are not synchronized: the device serializes fan and sensor access (the PWM registers are read-modify-written).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosGpio.hpp"

namespace hardware::nv_fermi {

// ---- GPIO and I2C (15.7) ----

// The generation NvVbiosGpio and NvVbiosI2cBitBang are built with: G94 for GF100-GF116, Gf119 for GF117 and GF119 (chip.gpio).
nv_vbios::NvVbiosGpioGeneration nvf_gpio_generation(const NvFermiChip& chip);
// GPIO lines of the chip: 32 on both forms.
inline constexpr uint32_t kNvfGpioLines = 32;

// ---- Temperature (15.6) ----

struct NvFermiThermState {
  bool calibrated = false;   // fuse 0x1a8 == 1: the internal sensor is usable
};
// Reads the fuse and, when the sensor is calibrated, sets it up: mask(0x020008, 0x80008000, 0x80000000), mask(0x02000c, 0x80000003, 0),
// then 20 ms. Ok with calibrated = false when the board has no usable internal sensor (an external I2C sensor from the VBIOS is the
// owner's business). NoDevice when BAR0 reads all-ones.
[[nodiscard]] NvFermiStatus nvf_therm_init(driver::IRegisterSpace& bar0, driver::ITimeSource& time, NvFermiThermState* state);
// The temperature in degrees C (0x020400). Unsupported without a calibrated sensor, NoDevice for all-ones.
[[nodiscard]] NvFermiStatus nvf_therm_temperature(driver::IRegisterSpace& bar0, const NvFermiThermState& state, uint32_t* celsius);

// ---- Fan tachometer (15.6) ----

// Starts counting the pulses of tachometer GPIO `line` over a one-second window of `crystal_khz`: mask(0x00e720, 3, 2),
// 0x00e724 = crystal * 1000, the line (0x00e720 bits 20:16, or 0x00d79c bits 7:0 on GF117/GF119), mask(0x00e720, 1, 1),
// mask(0x00e720, 2, 0). BadArgument for a line >= 32 or a crystal of 0.
[[nodiscard]] NvFermiStatus nvf_fan_tach_start(const NvFermiChip& chip, driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint8_t line);
// RPM = (0x00e728 & 0xffff) * 60 / 2 (two pulses per turn). Unsupported while the counter is not enabled (0x00e720 bit 0 clear).
[[nodiscard]] NvFermiStatus nvf_fan_rpm(driver::IRegisterSpace& bar0, uint32_t* rpm);

// ---- Fan PWM (15.6) ----

enum class NvFermiPwmIndex : uint8_t { Pwm0 = 0, Pwm1 = 1, Ptherm = 2 };
// The PWM a fan GPIO line drives.
struct NvFermiFanPwm {
  uint8_t line = 0;
  NvFermiPwmIndex index = NvFermiPwmIndex::Pwm0;
};
// Finds the PWM of fan GPIO `line` and turns its PWM output on. GT215 style: line 4 (0x00e100 bit 4, PWM 0), 9 (0x00e100 bit 9, PWM 1)
// or 16 (0x00e28c bit 0, PWM 0), enabled with mask(ctrl, 0x00010001 << bit, 1 << bit). GF117/GF119: 0x00d610 + line*4 bits 7:6 must be
// 0 or 1 and bits 4:0 select 0x19 PWM 1, 0x1c PWM 0, 0x00 / 0x1e PTHERM; PWM 0 and 1 are enabled with mask(ctrl, 0xc0, 0x40).
// Unsupported for a line that has no PWM, BadArgument for a line >= 32.
[[nodiscard]] NvFermiStatus nvf_fan_pwm_attach(const NvFermiChip& chip, driver::IRegisterSpace& bar0, uint8_t line, NvFermiFanPwm* out);
// The PWM clock in Hz: crystal * 1000 / 20 for PWM 0 and 1, crystal * 1000 / 10 for the PTHERM PWM.
uint32_t nvf_fan_pwm_clock_hz(uint32_t crystal_khz, NvFermiPwmIndex index);
// The largest divider each PWM takes: 31 bits for PWM 0 and 1 (bit 31 of the duty register latches), 13 bits for the PTHERM PWM.
uint32_t nvf_fan_pwm_max_divider(NvFermiPwmIndex index);
// Writes divider and duty: PWM i: 0x00e114 + i*8 = divider, 0x00e118 + i*8 = duty | 0x80000000. PTHERM: 0x0200d8 bits 12:0 = divider
// (the high bits kept), 0x0200dc bits 12:0 = duty | 0x40000000. BadArgument for a divider of 0 or above the maximum, or duty > divider.
[[nodiscard]] NvFermiStatus nvf_fan_pwm_set(driver::IRegisterSpace& bar0, const NvFermiFanPwm& pwm, uint32_t divider, uint32_t duty);
// Reads them back.
[[nodiscard]] NvFermiStatus nvf_fan_pwm_get(driver::IRegisterSpace& bar0, const NvFermiFanPwm& pwm, uint32_t* divider, uint32_t* duty);
// The fan at `percent` (0-100) of a PWM of `frequency_hz`: divider = clock / frequency, duty = divider * percent / 100.
// BadArgument when the frequency gives a divider of 0 or one the PWM cannot hold, or percent > 100.
[[nodiscard]] NvFermiStatus nvf_fan_set_percent(driver::IRegisterSpace& bar0, const NvFermiFanPwm& pwm, uint32_t crystal_khz,
                                                uint32_t frequency_hz, uint32_t percent);
// The duty cycle in percent (duty * 100 / divider, rounded down). DeviceError for a divider of 0 (the PWM was never set).
[[nodiscard]] NvFermiStatus nvf_fan_get_percent(driver::IRegisterSpace& bar0, const NvFermiFanPwm& pwm, uint32_t* percent);

}  // namespace hardware::nv_fermi
