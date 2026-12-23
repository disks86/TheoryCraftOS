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

// The Fermi side of DEVINIT (docs/Hardware/Nvidia/NVC0Fermi.md sections 7.2 and 15.3), built on the VideoBios unit (NvVbios): the
// "does the board need a POST" test (0x02240c bit 1, with nouveau's fall-back of a VGA mode in CR00/CR1A), and the video PLL programming
// DEVINIT performs with the fractional-N calculation. NvVbios holds the generation-independent parts (the VGA port map, the GT215-style PLL
// search, the GF100 VPLL writes); this file fixes them to Fermi and reports in the unit's status values.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPll.hpp"

namespace hardware::nv_fermi {

// Whether the boot scripts must run (7.2): false when 0x02240c bit 1 is set or a VGA BIOS left a mode in CR00/CR1A (display present).
// NoDevice for a dead bus.
[[nodiscard]] NvFermiStatus nvf_needs_post(const NvFermiChip& chip, driver::IRegisterSpace& bar0, bool* needs_post);

// Computes the fractional-N coefficients for `khz` within `limits` (15.3 step 5) and programs the VPLL at limits.reg (7.2: reg+0x0c |=
// 0x100, reg+0x04 = P << 16 | N << 8 | M, reg+0x10 = fN << 16). BadArgument when `limits` does not name a VPLL or no M gives an N in
// range (nothing is written then).
[[nodiscard]] NvFermiStatus nvf_vpll_set(driver::IRegisterSpace& bar0, const nv_vbios::NvVbiosPllLimits& limits, uint32_t khz,
                                         nv_vbios::NvVbiosPllCoefficients* out);

}  // namespace hardware::nv_fermi
