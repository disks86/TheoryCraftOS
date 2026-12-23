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

// Host access to the registers that A7xx keeps once per graphics pipe (docs/Hardware/Qualcomm/AdrenoA7xx.md section 5.1): the host selects
// a pipe in CP_APERTURE_CNTL_HOST (PIPE 13:12: BR 1, BV 2; CLUSTER 10:8), writes, and sets the aperture back to 0 so that later plain
// accesses are not redirected. The A702 has one pipe and no aperture: its banked writes are plain writes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"

namespace hardware::adreno_a7xx {

enum class Pipe : uint8_t { None = 0, Br = 1, Bv = 2 };

// The CP_APERTURE_CNTL_HOST value for `pipe` and `cluster` (0 to 7).
uint32_t aperture_value(Pipe pipe, uint8_t cluster = 0);

// Writes `value` to the banked register `reg` of both pipes: aperture BR, write, aperture BV, write, aperture 0. A702: one plain write.
void write_both_pipes(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, uint32_t reg, uint32_t value);
// Writes `value` to `reg` of one pipe (aperture `pipe`, write, aperture 0). A702: a plain write whatever the pipe.
void write_pipe(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, Pipe pipe, uint32_t reg, uint32_t value);
// Reads `reg` of one pipe the same way.
uint32_t read_pipe(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, Pipe pipe, uint32_t reg);

}  // namespace hardware::adreno_a7xx
