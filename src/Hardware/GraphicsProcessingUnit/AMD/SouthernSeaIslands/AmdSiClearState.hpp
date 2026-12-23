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

// The clear-state buffer and the graphics ring's start-up state (docs/Hardware/AMD/SouthernSeaIslands.md section 7.12): PREAMBLE_CNTL
// begin, CONTEXT_CONTROL, one SET_CONTEXT_REG per extent of the ClearState companion, the per-chip PA_SC_RASTER_CONFIG of 11.3, PREAMBLE_CNTL
// end, CLEAR_STATE; on the ring followed by the VGT_VERTEX_REUSE_BLOCK_CNTL / VGT_OUT_DEALLOC_CNTL pair. radeon's variant with its
// default-state list (DefaultState companion) is offered too. The lists are generated into AmdSiContextState.hpp.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPm4.hpp"

namespace hardware::amd_si {

// 11.3: the raster configuration used when every backend is present, as the kernel's clear state has it (Kaveri: 0, where Mesa uses 2).
struct RasterConfigDefault {
  uint32_t config = 0;
  uint32_t config_1 = 0;   // GFX7 only
};
RasterConfigDefault default_raster_config(Chip chip);

// 7.12 steps 1 to 6, the buffer handed to the RLC (15.3) and emitted on the ring by amdgpu.
void emit_clear_state(AmdSiPm4Writer& writer, Chip chip);
// Its size in words (for allocating the RLC's buffer).
uint32_t clear_state_words(Generation generation);

enum class StartStateStyle : uint8_t {
  Amdgpu,   // the clear-state buffer, then the 0x316 pair
  Radeon,   // PREAMBLE begin, (GFX7: CONTEXT_CONTROL), the default-state list, PREAMBLE end, CLEAR_STATE, the 0x316 pair
};
// The start-up state emitted on the graphics ring after the CP is un-halted (7.8, 7.12). radeon's GFX7 frame starts with the SET_BASE that
// the ring start (7.8 step 3) emits on its own, so it is not repeated here.
void emit_start_state(AmdSiPm4Writer& writer, Chip chip, StartStateStyle style);
uint32_t start_state_words(Generation generation, StartStateStyle style);

}  // namespace hardware::amd_si
