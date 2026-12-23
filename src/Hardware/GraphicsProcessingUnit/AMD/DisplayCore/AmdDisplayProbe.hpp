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

// Section 18 step 2 of docs/Hardware/AMD/DisplayCore.md: after mapping the register BAR and building the segment table, check that a
// known register of the display block reads plausibly before anything is programmed.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"

namespace hardware::amd_display {

// Reads DMCUB_CNTL (DCN with a DMCUB), OTG0's OTG_CONTROL (DCN without one) or CRTC0's CRTC_STATUS (DCE). An all-ones value means the
// block does not answer (powered off, a wrong BAR or segment base, a device gone from the bus): Failed. MissingRegister when the version
// has none of these registers in its table. `value`, if given, gets what was read.
[[nodiscard]] AmdDisplayStatus amd_display_probe_registers(AmdDisplayRegisterMap& registers, uint32_t* value = nullptr);

}  // namespace hardware::amd_display
