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

// A GMEM render pass and a compute dispatch as PM4 (docs/Hardware/Qualcomm/AdrenoA7xx.md 11.2, 11.4, 11.5 on top of AdrenoA6xx.md 11.5,
// 11.7, 11.8, 11.10):
//
//   emit_render_pass()   the pass without hardware binning (A6xx 11.5 "Without hardware binning", A7xx 11.2 step 6: BR with
//                        CONCURRENT_BIN_DISABLE): the GMEM CCU placement (RB_CCU_CACHE_CNTL after a CCU clean and invalidate, A7xx 11.4),
//                        the attachments' system and GMEM addresses, single-sample MSAA state, LRZ off, the bin size with RENDERING_PASS;
//                        then for each bin the window scissor and offsets, the loads and clears (CCU_RESOLVE of RB_RESOLVE_OPERATION LOAD /
//                        CLEAR), the draw IB2, and the stores; at the end the blit-cache clean and the barrier flush order of A6xx 11.8.
//   emit_dispatch()      a compute dispatch on BR (A7xx 11.5): RM6_COMPUTE, the compute stage program and registers (Ir3 10, 11),
//                        SP_CS_NDRANGE_0..7 and KERNEL_GROUP, then CP_EXEC_CS or CP_EXEC_CS_INDIRECT; work-group shared memory at most
//                        32 KiB and the local buffer at most 40 KiB.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxState.hpp"

namespace hardware::adreno_a7xx {

struct PassAttachment {
  bool present = false;
  uint8_t format = 0;          // FMT6 (colour column; FMT6_32_FLOAT for depth, FMT6_8_UINT for separate stencil)
  uint8_t swap = 0;            // a3xx_color_swap of the system surface
  bool srgb = false;
  uint8_t tile_mode = 0;       // of the system surface
  uint64_t address = 0;        // the system surface (64-byte aligned)
  uint32_t pitch = 0;          // bytes
  uint32_t array_pitch = 0;    // bytes
  bool load = false;           // GMEM restore before the draws
  bool clear = false;          // clear in GMEM before the draws (instead of a load)
  uint32_t clear_value[4] = {};   // the clear packed as the format's components (RB_RESOLVE_CLEAR_COLOR_DW0..3)
  bool store = true;           // resolve to memory after the draws
};

struct PassInput {
  const ChipConfig* chip = nullptr;
  uint32_t width = 0, height = 0;     // the framebuffer (the render area)
  uint32_t colors = 0;
  PassAttachment color[kMaxColorTargets];
  PassAttachment depth;               // FMT6_32_FLOAT, DEPTH6_32
  PassAttachment stencil;             // separate FMT6_8_UINT
  const GmemLayout* gmem = nullptr;   // gmem_layout() of exactly these attachments: colours, then depth, then stencil
  uint64_t draws = 0;                 // the IB2 run in every bin (0: no draws)
  uint32_t draw_dwords = 0;
};

// The pass's commands into `out` (the IB1). `out` is left with BR selected.
[[nodiscard]] StateStatus emit_render_pass(const PassInput& input, adreno_cs::StreamWriter& out);

// The flush order of A6xx 11.8 for a barrier: CCU colour clean, CCU depth clean, CCU colour invalidate, CCU depth invalidate, UCHE clean,
// UCHE invalidate, wait for idle.
void emit_barrier(adreno_cs::StreamWriter& out);

struct DispatchInput {
  const adreno_ir3::ChipInfo* isa = nullptr;
  const ChipConfig* chip = nullptr;
  const gpu::ShaderMetadata* shader = nullptr;   // a compute shader of the Ir3 backend
  uint64_t code = 0;                             // its GPU address (128-byte aligned)
  uint32_t local_size[3] = {1, 1, 1};            // 1 .. 1024 each, product at most 1024
  uint32_t groups[3] = {1, 1, 1};                // CP_EXEC_CS
  uint64_t indirect = 0;                         // non-zero: CP_EXEC_CS_INDIRECT reads the group counts here (4-byte aligned)
  uint32_t shared_bytes = 0;                     // work-group shared memory
  uint32_t local_buffer_bytes = 0;               // the compute local buffer the shader needs
  uint8_t work_group_id_regid = adreno_ir3::kRegNotUsed;
  uint8_t local_id_regid = adreno_ir3::kRegNotUsed;
};
[[nodiscard]] StateStatus emit_dispatch(const DispatchInput& input, adreno_cs::StreamWriter& out);

}  // namespace hardware::adreno_a7xx
