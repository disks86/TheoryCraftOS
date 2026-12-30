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

// The engine reference clock of an R600/R700 (docs/Hardware/AMD/R600R700.md 15.5), apart from AmdR600Clocks.hpp so that code which
// cannot include the RadeonKmsCore UVD headers (integration request R3 in the status file) can use it.
#pragma once
#include <stdint.h>

namespace hardware::amd_r600 {

class AmdR600Mmio;

// 15.5: the fixed TCLK that CG_CLKPIN_CNTL.MUX_TCLK_TO_XCLK selects, in 10 kHz units (100 MHz).
inline constexpr uint32_t kTclk10Khz = 10000;

// 15.5: the engine reference clock in 10 kHz units. R7xx: TCLK when MUX_TCLK_TO_XCLK is set, else the crystal / 4 when XTALIN_DIVIDE is
// set, else the crystal. R6xx: the crystal. `crystal` is the reference clock of the BIOS firmware-info table (10 kHz units).
uint32_t engine_reference_clock(AmdR600Mmio& mmio, uint32_t crystal);

}  // namespace hardware::amd_r600
