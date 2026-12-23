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

// The fixed register setup of Gen2/Gen3 bring-up (docs/Hardware/Intel/Gen3.md 7 steps 9, 11, 12 and 13): fences cleared, the error
// state cleared, the unused rings idled, and the clock gating and arbiter settings of 15.1.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Memory.hpp"

namespace hardware::intel_gen3 {

// 7 step 9: every fence register (8 or 16) to 0, each write followed by a read of the same register (5.1). Dead if one reads all-ones.
[[nodiscard]] Status clear_fences(const Chip& chip, driver::IRegisterSpace& mmio);

// 7 step 11: (Gen3) PGTBL_ER = 0; IPEIR = 0; EIR = 0 and read back; bits still set are added to EMR and the master error bit is written to
// IIR. Returns the EIR bits that stayed set (0 normally).
uint32_t clear_error_state(const Chip& chip, driver::IRegisterSpace& mmio);

// 7 step 12: CTL, HEAD, TAIL and START of each unused ring of 5.3 the chip has, written 0 in that order.
void idle_unused_rings(const Chip& chip, driver::IRegisterSpace& mmio);

// 15.1, after every power-up, resume and reset: the Gen3, 85x/865G and i830/845G sequences. Dead if D_STATE reads all-ones (Gen3).
[[nodiscard]] Status apply_clock_gating(const Chip& chip, driver::IRegisterSpace& mmio);

}  // namespace hardware::intel_gen3
