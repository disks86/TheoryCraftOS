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

// The core voltage regulator of a Kepler board (docs/Hardware/Nvidia/NVE0Kepler.md 15.2, "Voltage"), from the VBIOS voltage table (BIT
// 'P' v2 +0x0c) and the DCB GPIO functions:
//
//   - the mode choice: PWM only when the voltage table is of the PWM type and the GPIO table has a VID_PWM line (function 0x81); a PWM
//     table without that line is a mismatch (reported) and falls back to GPIO VID mode, which then has no VID map and cannot set
//     anything; otherwise GPIO VID mode;
//   - PWM: 0x020340 = 27648000 / frequency, 0x020344 = 0x80000000 | ceil((uV - base) x divider / range); read back as
//     base + range x duty / divider (NvKeplerTherm's arithmetic);
//   - GPIO VID: the VID bits that have a VID GPIO (functions 0x04, 0x05, 0x06, 0x1a, 0x73 - 0x76) are driven through their GPIO
//     entries; the VID is the smallest voltage at or above the request among the VIDs those bits can express (the VBIOS map: entries,
//     or base + VID x step for a ranged table); reading drives nothing and maps the sensed VID back.
//
// Not synchronized: the device serializes level changes.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPower.hpp"

namespace hardware::nv_kepler {

enum class NvKeplerVoltMode : uint8_t { None, Gpio, Pwm };

// What the regulator is, from the VBIOS (or given directly by a test).
struct NvKeplerVoltConfig {
  const nv_vbios::NvVbiosRom* rom = nullptr;   // the image the voltage table is in
  nv_vbios::NvVbiosVoltageTable table;
  bool vid_present[8] = {};                    // VID bit i has a GPIO (function kGpioVid[i])
  nv_vbios::NvVbiosGpioEntry vid[8];
  bool pwm_gpio = false;                       // a VID_PWM (0x81) line exists
};

// Fills `out` from the image: NoFirmware without a voltage table (or without BIT 'P'), BadFirmware for one the VideoBios unit refuses.
[[nodiscard]] NvKeplerStatus nvk_volt_config(const NvKeplerVbios& vbios, const nv_vbios::NvVbiosPciIds& ids, NvKeplerVoltConfig* out);

class NvKeplerVolt {
 public:
  NvKeplerVolt(driver::IRegisterSpace& bar0, const NvKeplerVoltConfig& config);

  NvKeplerVoltMode mode() const { return mode_; }
  bool mismatch() const { return mismatch_; }       // a PWM table without the VID_PWM line
  uint8_t usable_vid_mask() const { return usable_; }
  bool can_set() const { return mode_ == NvKeplerVoltMode::Pwm || (mode_ == NvKeplerVoltMode::Gpio && usable_ != 0); }

  // The present voltage. Unsupported without a regulator (or a GPIO-mode PWM table, which has no VID map); BadState when the sensed VID
  // has no entry; DeviceLost on all ones.
  [[nodiscard]] NvKeplerStatus get(uint32_t* uv);
  // Sets at least `uv` (PWM: exactly, within the table's range; GPIO: the smallest VID voltage at or above it, *actual says which).
  // BadArgument when no setting reaches `uv`; Unsupported without a regulator. Nothing is written on a failure.
  [[nodiscard]] NvKeplerStatus set(uint32_t uv, uint32_t* actual = nullptr);

 private:
  driver::IRegisterSpace& bar0_;
  NvKeplerVoltConfig config_;
  nv_vbios::NvVbiosGpio gpio_;
  NvKeplerVoltMode mode_ = NvKeplerVoltMode::None;
  bool mismatch_ = false;
  uint8_t usable_ = 0;
};

}  // namespace hardware::nv_kepler
