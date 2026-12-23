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

// The kernel-side GC registers the ISA document names (sections 8, 9 and 15): SQ_SHADER_TBA/TMA, SH_MEM_BASES, SH_MEM_CONFIG and SQ_CMD.
// They are not shader registers (the generated database of AmdIsaRegisters.hpp covers the SH and context registers a command buffer
// writes); a device-family unit writes them through MMIO with the GC register base of its IP discovery table.
#pragma once

#include <stdint.h>

namespace hardware::amd_isa {

// A GC register as Linux's SOC15 headers name it: a dword offset inside the GC block plus the index of the GC base address it is
// relative to (GFX9 and later). Before GFX9 there is no IP discovery: base_index is 0 and the offset is the dword index of the MMIO
// byte address (0x8C28 -> 0x230A).
struct GcRegister {
  uint32_t offset = 0;
  uint8_t base_index = 0;
  bool operator==(const GcRegister& other) const { return offset == other.offset && base_index == other.base_index; }
};

struct GcRegWrite {
  GcRegister reg;
  uint32_t value = 0;
};

}  // namespace hardware::amd_isa
