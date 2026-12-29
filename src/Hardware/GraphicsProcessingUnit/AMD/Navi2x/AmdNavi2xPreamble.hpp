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

// The state preamble of GFX10.3 (docs/Hardware/AMD/Navi2x.md 11.3 over the GFX10 list of Navi1x.md 11.6): the compute and graphics
// registers written once per context or at the start of every command buffer, with the GFX10.3 values (PS CU masks from the harvest
// maps, SX_PS_DOWNCONVERT_CONTROL 0xFF for RB+, DFSM punch-out forced off, the binner allocation count from pc_lines, 512 NGG
// deallocations per wave, the GFX10.3 cache controls, VGT_DRAW_PAYLOAD_CNTL.EN_VRS_RATE kept set).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xRenderTarget.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xShaderState.hpp"

namespace hardware::amd_navi2x {

struct PreambleInput {
  const ChipInfo* chip = nullptr;
  const GfxTopology* topology = nullptr;
  uint64_t shader_region = 0;           // the 32-bit-addressable shader region: its bits 47:40 go to the PGM_HI registers
  uint64_t border_color_table = 0;      // 256-byte aligned
  CacheControlRequest cache;            // render_backends is taken from the topology when 0
};

// One register of the preamble.
struct PreambleEntry {
  pipe::PipeReg reg;
  uint32_t value;
};
inline constexpr uint32_t kPreambleEntries = 51;

// The preamble's registers in writing order, or 0 when the input is refused (no chip or topology, no good CU, an address above 48 bits or
// a border-colour table that is not 256-byte aligned) or `out` is too short.
[[nodiscard]] uint32_t preamble_registers(const PreambleInput& input, ArrayView<PreambleEntry> out);
// The preamble as SET_*_REG packets (one per register); false (and the writer failed) when refused.
[[nodiscard]] bool emit_preamble(AmdCorePm4Writer& w, const PreambleInput& input);

// 11.3 values that are constants.
inline constexpr uint32_t kHosMaxTessLevel = 0x42800000;   // 64.0f
inline constexpr uint32_t kPreambleMaxPrimPerBatch = 1023;
inline constexpr uint32_t kPreambleMaxDeallocsInWave = 512;
inline constexpr uint32_t kPreambleVertexReuseBlock = 14;
inline constexpr uint32_t kPreambleCoherStartDelay = 0x20;

}  // namespace hardware::amd_navi2x
