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

// The clocks of the render side (docs/Hardware/Intel/Gen3.md 15.3): GCFGC (host bridge word 0xf0, 915 and later) reports what the firmware
// selected; the driver only reads it. There is no frequency scaling, RC6 or thermal sensor on these chips: runtime power management is the
// clock gating of 15.1 and keeping every ring idle.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Memory.hpp"

namespace hardware::intel_gen3 {

struct RenderClocks {
  uint16_t gcfgc = 0;
  bool low_frequency_mode = false;   // bit 7
  uint32_t render_mhz = 0;           // bits 2:0; 0 when the table of 15.3 has no value for the chip and code
  uint32_t display_core_mhz = 0;     // bits 6:4; only the Pineview table is given
};

// 15.3 table: the render clock of 915 (0 = 166, 1 = 200, 4 = 333 MHz) and 945 (0 = 166, 1 = 200, 3 = 250, 5 = 400 MHz), the Pineview
// display core clock (0 = 267, 1 = 333, 2 = 444, 5 = 200, 6 = 133, 7 = 167 MHz). G33 and Pineview are not in the render clock table.
RenderClocks decode_gcfgc(const Chip& chip, uint16_t gcfgc);
// Reads GCFGC from the host bridge. Unsupported on Gen2 (no GCFGC), Dead when it reads all-ones.
[[nodiscard]] Status read_render_clocks(const Chip& chip, driver::IRegisterSpace& bridge, RenderClocks* out);

}  // namespace hardware::intel_gen3
