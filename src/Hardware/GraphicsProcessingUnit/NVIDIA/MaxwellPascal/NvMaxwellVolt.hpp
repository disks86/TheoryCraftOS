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

// The core voltage of GM107 / GM108 (docs/Hardware/Nvidia/MaxwellPascal.md 15: the Kepler voltage code of NVE0Kepler.md 15.2, with the
// VBIOS voltage table and voltage map of VideoBios.PerfTables.md 3 and 4):
//
//   - mode: PWM only when the voltage table is of the PWM type and the GPIO table has a VID_PWM line (function 0x81); a PWM table without
//     that line is a mismatch (reported) and falls back to GPIO VID mode, which then has no VID map and cannot set anything; otherwise
//     GPIO VID mode;
//   - PWM: 0x020340 = 27648000 / frequency, 0x020344 = 0x80000000 | ceil((uV - base) x divider / range); read back as
//     base + range x duty / divider;
//   - GPIO VID: the VID bits that have a VID GPIO (functions 0x04, 0x05, 0x06, 0x1a, 0x73..0x76) are driven through their GPIO entries;
//     the VID chosen is the smallest table voltage at or above the request among the VIDs those bits can express; reading senses the
//     lines and maps the VID back through the table;
//   - speedo (the silicon grade the voltage map needs): 0x122634 = 0, fuse 0x3a8, 0x122634 = 0x41.
//
// Not synchronized: the device serializes level changes (NvMaxwellPerf).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcbTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPower.hpp"

namespace hardware::nv_maxwell {

// The speedo fuse (VideoBios.PerfTables.md 4, GK104 and later): 0x122634 brackets the read of fuse word 0x3a8. The fuse block is read
// directly at 0x021100 + offset on these chips, as the sensor fuse of section 15 is (0x0212a8).
inline constexpr uint32_t kNvMaxwellSpeedoControl = 0x122634, kNvMaxwellSpeedoFuse = 0x021100 + 0x3a8;
// The speedo as a signed value (a speedo of 0 or less means no voltage scaling). DeviceLost / PrivError on a dead read.
[[nodiscard]] NvMaxwellStatus nvmaxwell_read_speedo(driver::IRegisterSpace& bar0, int32_t* speedo);

enum class NvMaxwellVoltMode : uint8_t { None, Gpio, Pwm };

// What the regulator is, from the VBIOS (or given directly by a test).
struct NvMaxwellVoltConfig {
  const nv_vbios::NvVbiosRom* rom = nullptr;   // the image the voltage table is in (GPIO-mode entries are read from it)
  bool has_table = false;
  nv_vbios::NvVbiosVoltageTable table;
  bool vid_present[8] = {};                    // VID bit i has a GPIO (function kGpioVid[i])
  nv_vbios::NvVbiosGpioEntry vid[8];
  bool pwm_gpio = false;                       // a VID_PWM (0x81) line exists
};

// Fills `out` from the image: the voltage table at `voltage_table` (BIT 'P' v2 +0x0c; 0: none) and the VID functions of the GPIO table.
// NoFirmware without a voltage table, BadFirmware for one the VideoBios unit refuses (truncated, unknown version). A missing GPIO table
// only means no VID lines.
[[nodiscard]] NvMaxwellStatus nvmaxwell_volt_config(const nv_vbios::NvVbiosRom& rom, uint32_t voltage_table, const nv_vbios::NvVbiosDcbHeader* dcb,
                                                    const nv_vbios::NvVbiosGpioTable* gpio, const nv_vbios::NvVbiosPciIds& ids,
                                                    NvMaxwellVoltConfig* out);

class NvMaxwellVolt {
 public:
  NvMaxwellVolt(driver::IRegisterSpace& bar0, uint16_t chipset, const NvMaxwellVoltConfig& config);

  NvMaxwellVoltMode mode() const { return mode_; }
  bool mismatch() const { return mismatch_; }       // a PWM table without the VID_PWM line
  uint8_t usable_vid_mask() const { return usable_; }
  bool can_set() const { return mode_ == NvMaxwellVoltMode::Pwm || (mode_ == NvMaxwellVoltMode::Gpio && usable_ != 0); }
  // The regulator's highest voltage (the table's maximum; 0 when unknown), for dropping unreachable clock states.
  uint32_t max_uv() const;

  // The present voltage. Unsupported without a regulator (or in the mismatch case, which has no VID map) and for a PWM regulator whose
  // divider reads 0 (never programmed); BadFirmware when the sensed VID has no table entry; DeviceLost / PrivError on a dead read.
  [[nodiscard]] NvMaxwellStatus get(uint32_t* uv);
  // Sets at least `uv`: PWM exactly (BadArgument outside [base, base + range] and the table's [min, max]); GPIO the smallest table voltage
  // at or above it (BadArgument when no usable VID reaches it). *actual says what was set. Unsupported when can_set() is false. Nothing is
  // written on a failure found before the first write.
  [[nodiscard]] NvMaxwellStatus set(uint32_t uv, uint32_t* actual = nullptr);

 private:
  [[nodiscard]] NvMaxwellStatus vid_voltage(uint8_t vid, uint32_t* uv) const;

  driver::IRegisterSpace& bar0_;
  NvMaxwellVoltConfig config_;
  nv_vbios::NvVbiosGpio gpio_;
  NvMaxwellVoltMode mode_ = NvMaxwellVoltMode::None;
  bool mismatch_ = false;
  uint8_t usable_ = 0;
};

}  // namespace hardware::nv_maxwell
