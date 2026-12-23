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

// The core voltage of a Fermi board (docs/Hardware/Nvidia/NVC0Fermi.md 15.4): up to eight VID GPIOs (DCB functions VID0-VID7), each bit
// of the VID written to its GPIO, with the VID-to-voltage table of the VBIOS. The table, the GPIO table and the VID choice are NvVbios'
// (`parse_voltage_table`, `choose_vid`, `usable_vid_mask`); the lines are driven through NvVbiosGpio with the chip's GPIO generation
// (nvf_gpio_generation). Fermi has no PWM regulator (the PWM registers of NvVbios are GK104's): a PWM voltage table is Unsupported. The
// speedo that selects voltage entries is nvf_speedo (NvFermiMaster).
//
// Not synchronized: the device serializes voltage changes with the clock changes they belong to.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcbTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPower.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_fermi {

// The VID GPIOs of the board: entry[i] drives VID bit i when present[i].
struct NvFermiVidLines {
  nv_vbios::NvVbiosGpioEntry entry[8];
  bool present[8] = {};
};
// The first entry of each VID function (kGpioVid) among the board's GPIO table entries.
NvFermiVidLines nvf_volt_lines(ArrayView<const nv_vbios::NvVbiosGpioEntry> gpio_entries);
// The VID bits that can be driven: the table's VID mask without the bits that have no GPIO.
uint8_t nvf_volt_usable_mask(const nv_vbios::NvVbiosVoltageTable& table, const NvFermiVidLines& lines);

// Writes each bit of `vid` to its GPIO (bit 0 first). BadArgument for a VID with bits outside the usable mask, Unsupported for a PWM
// table or no usable bit, DeviceError when NvVbiosGpio refuses a line (nothing more is driven after it).
[[nodiscard]] NvFermiStatus nvf_volt_set_vid(nv_vbios::NvVbiosGpio& gpio, const nv_vbios::NvVbiosVoltageTable& table, const NvFermiVidLines& lines,
                                             uint8_t vid);
// Reads the VID back from the usable lines (bits without a GPIO read as 0).
[[nodiscard]] NvFermiStatus nvf_volt_get_vid(nv_vbios::NvVbiosGpio& gpio, const nv_vbios::NvVbiosVoltageTable& table, const NvFermiVidLines& lines,
                                             uint8_t* vid);
// The voltage of a VID: base + vid * step for a ranged table, else the entry with that VID. DeviceError when no entry has it.
[[nodiscard]] NvFermiStatus nvf_volt_of_vid(const nv_vbios::NvVbiosRom& rom, const nv_vbios::NvVbiosVoltageTable& table, uint8_t vid, uint32_t* uv);

// Sets the smallest voltage at or above `request_uv` that the usable VIDs reach (choose_vid) and drives it. BadArgument when no VID
// reaches the request (nothing driven), Unsupported as for nvf_volt_set_vid, DeviceError for a table that cannot be read.
[[nodiscard]] NvFermiStatus nvf_volt_set(const nv_vbios::NvVbiosRom& rom, const nv_vbios::NvVbiosVoltageTable& table, nv_vbios::NvVbiosGpio& gpio,
                                         const NvFermiVidLines& lines, uint32_t request_uv, uint8_t* vid, uint32_t* uv);
// The voltage the lines select now.
[[nodiscard]] NvFermiStatus nvf_volt_get(const nv_vbios::NvVbiosRom& rom, const nv_vbios::NvVbiosVoltageTable& table, nv_vbios::NvVbiosGpio& gpio,
                                         const NvFermiVidLines& lines, uint32_t* uv);

}  // namespace hardware::nv_fermi
