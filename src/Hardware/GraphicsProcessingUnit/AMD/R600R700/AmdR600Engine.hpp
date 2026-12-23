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

// The 3D engine defaults of an R600/R700 (docs/Hardware/AMD/R600R700.md sections 7.5 and 7.6): the tiling configuration word with
// the backend map, the pipe and backend counts the chip reports, and the default values of the SQ, SX, SMX, DB, VGT, PA, SPI, TA
// and TC blocks, written through MMIO before the CP runs. The result records what the surface layout (9.4) and the command checker
// need: banks, pipes, group size, row tiling, backend map.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"

namespace hardware::amd_r600 {

struct AmdR600EngineConfig {
  uint32_t tiling_config = 0;     // the GB_TILING_CONFIG word
  uint32_t tile_pipes = 0;        // 1 << PIPE_TILING
  uint32_t banks = 0;             // 4 << BANK_TILING
  uint32_t group_bytes = 256;     // fixed for the kernel's alignment checks (7.5 step 2)
  uint32_t row_tiling = 0;        // ROW_TILING (= SAMPLE_SPLIT)
  uint32_t backend_map = 0;       // BACKEND_MAP (2 bits per pipe)
  uint32_t disabled_backends = 0; // the backends counted as disabled (after the "not all of them" rule), bit per backend
  uint32_t enabled_backends = 0;
  uint32_t active_simds = 0;
  uint32_t active_quad_pipes = 0; // of the chip's quad pipes (3.4), those not marked inactive
  uint32_t dealloc_pipes = 0;     // q of 7.5 step 4: 8 minus the inactive quad pipe bits
};

// 7.5 backend map algorithm. `disabled`: one bit per backend (8 bits). Returns the map for `tile_pipes` pipes and `backends` backends.
uint32_t backend_map(uint32_t tile_pipes, uint32_t backends, uint32_t disabled);

// A 4-bit signed x, y sample position pair list packed as PA_SC_AA_SAMPLE_LOCS (sample i: x at bits 8i, y at 8i + 4).
constexpr uint32_t sample_locations(const uint8_t (&xy)[4][2], uint32_t count) {
  uint32_t value = 0;
  for (uint32_t i = 0; i < count && i < 4; ++i) value |= (uint32_t{xy[i][0]} & 0xF) << (8 * i) | (uint32_t{xy[i][1]} & 0xF) << (8 * i + 4);
  return value;
}

// 7.5 (R6xx) or 7.6 (R7xx), whichever the chip is. Reads RAMCFG/MC_ARB_RAMCFG, CC_GC_SHADER_PIPE_CONFIG and CC_RB_BACKEND_DISABLE.
AmdR600EngineConfig program_engine_defaults(AmdR600Mmio& mmio);

}  // namespace hardware::amd_r600
