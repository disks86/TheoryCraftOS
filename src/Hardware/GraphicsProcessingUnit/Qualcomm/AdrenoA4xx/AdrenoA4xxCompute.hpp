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

// Compute dispatch of the A4xx user-side driver (docs/Hardware/Qualcomm/AdrenoA4xx.md 11 "Compute", steps 1-9, 11 and 12; step 10, the
// resources, goes through the AdrenoA4xxState load-state helpers with Stage::Compute).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"

namespace hardware::adreno_a4xx {

inline constexpr uint32_t kMaxComputeInlineUnits = 32;   // longer compute shaders run from memory (Mesa's limit, unverified)
inline constexpr uint32_t kMaxLocalSize = 1024;          // per axis: the 10-bit LOCALSIZE fields hold size - 1

struct ComputeProgram {
  uint32_t address = 0;              // the shader, 32-bit GPU address, 128-byte aligned
  uint32_t units = 0;                // length in 16-instruction units, at least 1
  uint32_t half_footprint = 0;       // half and full register footprints (registers used + 1), 0..63
  uint32_t full_footprint = 0;
  bool four_quads = false;           // compiled for the doubled thread size
  uint32_t constlen = 0;             // vec4 constants read, rounded up to 4-vec4 units for HLSQ_CS_CONTROL_REG.CONSTLENGTH
  bool uses_storage = false;         // storage buffers or images: SSBO_ENABLE
  // Scalar constant indices (vec4 x 4 + component) of the driver parameters, and the local-id register (r63.x = 0xfc when unread).
  uint32_t workgroup_id_const = 0, work_dim_const = 0, local_size_const = 0, num_groups_const = 0, base_group_const = 0;
  uint32_t local_id_regid = 0xfc;
  // Private memory: bytes per invocation (a multiple of 512, at most 255 x 512), the buffer and its total size (a multiple of 1 KiB).
  uint32_t private_per_item = 0, private_address = 0, private_bytes = 0;
};
// Steps 1-9: SP_SP_CTRL_REG, HLSQ_CONTROL_0_REG, SP_CS_CTRL_REG0, HLSQ_UPDATE_CONTROL, HLSQ_CS_CONTROL_REG, the HLSQ_CL_* constant ids,
// HLSQ_MODE_CONTROL / HLSQ_UPDATE_CONTROL, SP_CS_OBJ_START, SP_CS_LENGTH_REG, the private memory registers, and the shader load into the
// CS_SHADER block when it is 32 units or shorter.
void emit_compute_program(adreno_cs::StreamWriter& out, const ComputeProgram& program);

struct Dispatch {
  uint32_t local[3] = {1, 1, 1};
  uint32_t groups[3] = {1, 1, 1};
  uint32_t dimensions = 3;           // KERNELDIM, 1..3
};
// Steps 11 and 12: HLSQ_CL_NDRANGE_0..6 (global size = local x groups, offset 0) and CP_EXEC_CS. A dispatch with a zero group count does no work
// and appends nothing. Refused: a local size of 0 or above 1024, a global size above 2^32 - 1, dimensions outside 1..3.
void emit_dispatch(adreno_cs::StreamWriter& out, const Dispatch& dispatch);
// An indirect dispatch: NDRANGE_0 with the local size, CP_EVENT_WRITE CACHE_FLUSH, WFI, CP_EXEC_CS_INDIRECT (0, the address of the three group
// counts, the local size minus one in bits 11:2, 21:12, 31:22). The global sizes are not known on the CPU and stay unwritten.
void emit_dispatch_indirect(adreno_cs::StreamWriter& out, const uint32_t (&local)[3], uint32_t dimensions, uint32_t arguments);

}  // namespace hardware::adreno_a4xx
