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

// Temperature, fan and thermal slowdown of Maxwell and Pascal (docs/Hardware/Nvidia/MaxwellPascal.md section 15, with the tachometer
// read-out of the Kepler scheme that GM107 keeps, docs/Hardware/Nvidia/NVE0Kepler.md 15.2): the sensor of each chip, its set-up and the
// 20 ms settle, the GM107 fan tachometer and PWM, the shutdown of the thermal interrupts, and the Tegra external-event slowdown with the
// engine idle filters.
//
//   if (s = nvmaxwell_therm_init(chip, bar0, time); s != Ok && s != Unsupported) ...      // GM107..GM206 sensor (resume too)
//   (void)nvmaxwell_fan_tach_init(chip, bar0, strap, &tach_line);                       // GM107 / GM108 only
//   int32_t millicelsius;  nvmaxwell_temperature(chip, bar0, &millicelsius);
//
// Not synchronized: the device calls these under its lock (bring-up, resume, the sensor poll of probe()).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_maxwell {

inline constexpr uint64_t kThermSettleUs = 20'000;   // 15: wait 20 ms for the reading to settle

// Section 15 "Thermal thresholds": the g84 alarm registers (NV50Tesla.md). The document says nouveau programs none of them on GM107..GP108
// (it polls the temperature and reacts in software), nvgpu programs none on GP106, and whether they still work on these chips is a
// hardware test of 19. The driver therefore programs no threshold: it polls the sensor like nouveau (probe()), and only the interrupt
// enables (0x020000) and their acknowledge (0x020100) are written, at shutdown. Named here so that the open gap of the status file has
// its registers; nothing writes the four alarm registers.
inline constexpr uint32_t kThermAlarmShutdown = 0x020480;     // shutdown temperature (unverified on GM107..GP108, 19)
inline constexpr uint32_t kThermAlarmHysteresis = 0x020484;   // shutdown hysteresis (unverified, 19)
inline constexpr uint32_t kThermAlarmCritical = 0x0204c0;     // critical temperature (unverified, 19)
inline constexpr uint32_t kThermAlarmFanBoost = 0x0204c4;     // fan boost temperature (unverified, 19)

// A reading of the sensor.
struct NvMaxwellTemperature {
  int32_t millicelsius = 0;
  bool shadow = false;   // Pascal: the value comes from the shadow sensor (0x020460 bit 30)
};

// Section 15 "Temperature". GM107..GM206: 0x020400 in degrees C, Unsupported unless fuse 0x0212a8 reads 1 (the chip has no usable sensor).
// Pascal dGPUs: 0x020460, Unsupported while bit 29 (valid) is clear; bits 16:3 are a signed value with 5 fraction bits (nvgpu's TSENSE),
// whose integer part is nouveau's (value & 0x1fff8) >> 8 for every temperature above 0. Tegra: Unsupported (the SoC's sensors, Tegra.md).
[[nodiscard]] NvMaxwellStatus nvmaxwell_temperature(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, NvMaxwellTemperature* out);

// The sensor set-up of GM107..GM206 at therm init and resume: with fuse 0x0212a8 = 1, 0x020008 bits 31/15 = 1/0, 0x02000c bits 31, 1, 0 = 0,
// then 20 ms. Unsupported (nothing written) without the fuse, on Pascal (no set-up) and on Tegra.
[[nodiscard]] NvMaxwellStatus nvmaxwell_therm_init(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time);

// GM107 / GM108 fan tachometer (15, the GT215 scheme of NVE0Kepler.md 15.2): 0x00e720 bits 1:0 = 2; with a tach line from the VBIOS GPIO
// table (`tach_line`, null when it has none) 0x00d79c bits 7:0 = the line, 0x00e724 = the crystal in Hz, 0x00e720 bit 0 set; then
// 0x00e720 bit 1 cleared. `strap` is 0x101000 (1.2). Unsupported on the other chips; BadArgument for an unknown strap.
[[nodiscard]] NvMaxwellStatus nvmaxwell_fan_tach_init(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, uint32_t strap,
                                                      const uint8_t* tach_line);
// The fan speed: (0x00e728 bits 15:0) * 60 / 2 RPM. Unsupported when the tachometer is not counting (0x00e720 bit 0 clear) or not GM107.
[[nodiscard]] NvMaxwellStatus nvmaxwell_fan_rpm(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, uint32_t* rpm);

// GM107 PWM fan output (15 "Fan"): divider 0x10eb20 bits 12:0 and duty 0x10eb24 bits 12:0 read back; set = 0x10eb10 bits 12:0 = divider,
// 0x10eb14 = duty | 0x80000000. The PWM input clock is the crystal. Unsupported elsewhere (GM200 and Pascal leave the fan to the VBIOS
// PRE_OS application); BadArgument for a divider of 0 or above 0x1fff, or a duty above the divider.
inline constexpr uint32_t kFanPwmFieldMax = 0x1fff;
struct NvMaxwellFanPwm {
  uint32_t divider = 0, duty = 0;
};
[[nodiscard]] NvMaxwellStatus nvmaxwell_fan_pwm_get(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, NvMaxwellFanPwm* out);
[[nodiscard]] NvMaxwellStatus nvmaxwell_fan_pwm_set(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, const NvMaxwellFanPwm& pwm);

// Shutdown of the thermal interrupts (15, also suspend): 0x020000 = 0, 0x020100 = 0xffffffff, 0x001100 = 0x00010000. Every dGPU of the unit
// (the g84 alarm block exists on all of them); Unsupported on Tegra, which has no PTHERM interrupt use here.
[[nodiscard]] NvMaxwellStatus nvmaxwell_therm_shutdown(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0);

// Tegra thermal slowdown (15, nvgpu's GM20B/GP10B order): USE_A = 7; EVT_EXT_THERM_0/1/2 slowdown factors 0x2, 0x6, 0xe (bits 13:8); the
// gradual tables 0x0202c8 = {1, 2, 6, 0xe, 0xe} and 0x0202cc = 5 x 0xe (6 bits each); CLK_TIMING(0) gradual slowdown on; CONFIG2 bits 31
// and 24 set; GRAD_STEPPING1 = 32; GRAD_STEPPING0 bit 0 set. Unsupported on the dGPUs.
[[nodiscard]] NvMaxwellStatus nvmaxwell_tegra_slowdown_init(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0);

// The idle slowdown factor of clock `clock` (0x020160 + 4 * clock, bits 21:16; 0 disables it). BadArgument for a factor above 0x3f or a
// clock past kMaxSlowdownClocks.
inline constexpr uint32_t kMaxSlowdownClocks = 8;
[[nodiscard]] NvMaxwellStatus nvmaxwell_set_idle_slowdown(driver::IRegisterSpace& bar0, uint32_t clock, uint32_t factor);

// Engine-level clock gating idle filters (15): each listed PFIFO engine's gate control 0x020200 + 4 * engine gets the idle filter exponent
// (bits 12:8) and mantissa (bits 15:13) of the chip, GM20B and GP10B 9 / 2, GP106 2 / 1; then the FECS and hub MMU idle filters
// (0x020288, 0x02028c) are cleared. Unsupported on the other chips (no source sets them there); BadArgument for an engine ID above 15
// (PTOP's 4-bit field), with nothing written.
inline constexpr uint32_t kMaxEngineId = 15;
[[nodiscard]] NvMaxwellStatus nvmaxwell_engine_idle_filters(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0,
                                                            ArrayView<const uint8_t> engine_ids);

}  // namespace hardware::nv_maxwell
