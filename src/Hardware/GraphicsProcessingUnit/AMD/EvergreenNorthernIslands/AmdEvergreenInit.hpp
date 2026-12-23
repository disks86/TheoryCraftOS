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

// Golden registers (docs/Hardware/AMD/EvergreenNorthernIslands.md 7.3) and the HDP surface registers (7.4).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"

namespace hardware::amd_evergreen {

// One table in order. The GoldenRegisters companion's rule: a mask of 0xFFFFFFFF writes the value; any other mask reads the register,
// clears the mask bits, ORs in the value (all of it, as the companion says) and writes the result back. An entry whose offset is not
// dword aligned or lies outside the aperture is skipped and counted; the count is returned.
[[nodiscard]] uint32_t apply_golden_table(driver::IRegisterSpace& mmio, ArrayView<const tables::GoldenEntry> table);
// Every table of the chip, in the order of 7.3. Returns the number of skipped entries (0 on a real aperture).
[[nodiscard]] uint32_t apply_golden_registers(driver::IRegisterSpace& mmio, const AmdEvergreenChip& chip);

// 7.4: the 32 HDP surface-register sets (five registers from 0x2C14 to 0x2C24, sets 0x18 bytes apart) set to 0.
inline constexpr uint32_t kHdpSurfaceFirst = 0x2C14;
inline constexpr uint32_t kHdpSurfaceSets = 32, kHdpSurfaceRegisters = 5, kHdpSurfaceStride = 0x18;
void clear_hdp_surfaces(driver::IRegisterSpace& mmio);

}  // namespace hardware::amd_evergreen
