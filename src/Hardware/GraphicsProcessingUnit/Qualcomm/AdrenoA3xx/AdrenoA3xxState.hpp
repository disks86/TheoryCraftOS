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

// Command-stream state of A3xx rendering (docs/Hardware/Qualcomm/AdrenoA3xx.md 11.2, 11.4, 11.5, 11.6, 11.9 and section 16), emitted through the
// AdrenoCommandStream writer into a user command buffer:
//
//   - the batch state restore of 11.2 with the A320 clock-gating RMW and the patch-level-0 dummy draw;
//   - private (spill) memory sizing and the SP_xS_PVT_MEM registers (11.4);
//   - constant loads, direct and indirect, with the indirect alignment rule and the WFI before them (11.5, 16), and buffer address tables;
//   - the vertex fetch and decode slots, with the dummy slot for a VS without attributes (11.6);
//   - draws: the draw initiator, the per-draw VFD index registers and PC_RESTART_INDEX, the patch-level-0 dummy draw before each draw (11.9, 16).
//
// Every emitter appends to the writer and reports a bad argument through the writer (StreamWriter::reject(BadArgument)), so a caller builds the
// whole stream and checks writer.ok() once.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a3xx {

inline constexpr uint8_t kRegidNone = 0xfc;   // r63.x: "not used" (11.1)
constexpr uint8_t regid(uint32_t reg, uint32_t component) { return static_cast<uint8_t>(reg * 4 + component); }

enum class ShaderStage : uint8_t { Vertex, Fragment };

// --- 11.2 ---
// The batch state restore. `query_base` (non-zero) is written to CP_SCRATCH_REG4 as Mesa does at this point (11.12).
void emit_state_restore(adreno_cs::StreamWriter& out, const ChipConfig& chip, uint32_t query_base = 0);
// The dummy draw of section 16: CP_DRAW_INDX [0, PRIM_TYPE 1 | auto-index | VIS_CULL | PRE_DRAW_INITIATOR_ENABLE, 0].
void emit_dummy_draw(adreno_cs::StreamWriter& out, bool use_visibility);

// --- 11.4 ---
inline constexpr uint32_t kPrivateFiberAlignment = 128;
inline constexpr uint32_t kFibersPerSp = 512;
struct PrivateMemoryPlan {
  uint32_t per_fiber = 0;   // bytes, aligned to 128
  uint32_t per_sp = 0;      // align(per_fiber * 512, 4096)
  uint32_t total = 0;       // per_sp * SPs
};
// The plan for a program needing `per_fiber_bytes` (0: none) on `chip`. False when the sizes do not fit the register fields (MEMSIZEPERITEM 8 bits
// of 128-byte units, HWSTACKOFFSET 16 bits of 128-byte units, TOTALPVTMEMSIZE 15 bits of 1 KB units).
[[nodiscard]] bool plan_private_memory(uint32_t per_fiber_bytes, const ChipConfig& chip, PrivateMemoryPlan* out);
// SP_xS_PVT_MEM_PARAM / ADDR / SIZE for `stage`: the buffer at `address` (32-byte aligned; 0 with a plan of no private memory).
void emit_private_memory(adreno_cs::StreamWriter& out, ShaderStage stage, const PrivateMemoryPlan& plan, uint32_t address);

// --- 11.5 ---
inline constexpr uint32_t kConstantFileVec4 = 512, kStageConstantVec4 = 256, kFragmentConstantBase = 128;
// CP_LOAD_STATE of `values` (whole vec4, 4 dwords each) at vec4 `first` of the stage's window, direct.
void emit_constants(adreno_cs::StreamWriter& out, ShaderStage stage, uint32_t first, ArrayView<const uint32_t> values);
// The same from GPU memory at `address` (4-byte aligned): the destination must be a multiple of 8 vec4. Preceded by CP_WAIT_FOR_IDLE (16).
void emit_constants_indirect(adreno_cs::StreamWriter& out, ShaderStage stage, uint32_t first, uint32_t vec4_count, uint32_t address);
// A buffer address table (UBO pointers) as constants at vec4 `first`, padded with 0xffffffff to whole vec4. At most 64 addresses (this unit's limit,
// far above the uniform buffers a stage can bind).
inline constexpr uint32_t kMaxAddressTable = 64;
void emit_address_table(adreno_cs::StreamWriter& out, ShaderStage stage, uint32_t first, ArrayView<const uint32_t> addresses);
// CP_EVENT_WRITE HLSQ_FLUSH: before the first constant load of a draw whose program or constants changed.
void emit_hlsq_flush(adreno_cs::StreamWriter& out);

// --- 11.6 ---
inline constexpr uint32_t kMaxVertexSlots = 16;
struct VertexAttribute {
  uint32_t address = 0;        // buffer address + attribute offset
  uint32_t stride = 0;         // bytes (9 bits: up to 511)
  uint32_t element_bytes = 1;  // 1-128
  uint32_t format = 0;         // a3xx_vtx_fmt
  uint32_t swap = 0;           // a3xx_color_swap
  uint8_t write_mask = 0xf;    // components the VS reads
  uint8_t regid = 0;           // destination register
  bool integer = false;        // pure integer format
  bool instanced = false;
  uint32_t divisor = 0;        // instance divisor (STEPRATE = max(1, divisor))
};
struct VertexInputs {
  ArrayView<const VertexAttribute> attributes;   // inputs with a non-zero mask, in input order
  uint8_t vertex_id_regid = kRegidNone, instance_id_regid = kRegidNone, vertex_count_regid = kRegidNone;
  uint32_t dummy_address = 0;   // for the dummy slot when there are no attributes: any valid GPU address (Mesa uses the VS code)
};
// The total number of VS input components (VFD_CONTROL_0.TOTALATTRTOVS): the highest written component of each attribute + 1, or 1 for the dummy.
uint32_t vertex_input_components(const VertexInputs& inputs);
// VFD_FETCH[j] / VFD_DECODE[j] for every attribute (or the dummy), VFD_CONTROL_0/1 and VFD_VS_THREADING_THRESHOLD.
void emit_vertex_fetch(adreno_cs::StreamWriter& out, const VertexInputs& inputs);

// --- 11.9 ---
enum class Primitive : uint8_t {
  PointsWithSize = 1, Lines = 2, LineStrip = 3, Triangles = 4, TriangleFan = 5, TriangleStrip = 6, LineLoop = 7, Rectangles = 8, Points = 9,
};
enum class IndexSize : uint8_t { None, U8, U16, U32 };
struct Draw {
  Primitive primitive = Primitive::Triangles;
  uint32_t count = 0;           // vertices or indices
  uint32_t instances = 1;       // 1-256
  uint32_t first_instance = 0;
  // Non-indexed: the first vertex. Indexed: the index bias (signed, as a 32-bit value).
  uint32_t first_vertex = 0;
  IndexSize index_size = IndexSize::None;
  uint32_t index_address = 0;   // the index buffer (indexed)
  uint32_t first_index = 0;
  bool restart = false;         // primitive restart (indexed)
  uint32_t restart_index = 0xffffffff;
  uint32_t min_index = 0, max_index = 0xffffffff;   // the range of the index values (the bias is added here); 0 and 0xffffffff when unknown
  bool use_visibility = false;  // VIS_CULL: GMEM rendering with hardware binning
};
// The draw initiator (dword 1 of CP_DRAW_INDX).
uint32_t draw_initiator(const Draw& draw);
// The draw: (patch level 0) the dummy draw and HLSQ_CONST_VSPRESV_RANGE_REG = 0, PC_VERTEX_REUSE_BLOCK_CNTL, VFD_INDEX_MIN/MAX/OFFSET,
// VFD_INSTANCEID_OFFSET, PC_RESTART_INDEX, then CP_DRAW_INDX. Refuses (BadArgument) a count of 0, more than 256 instances, an indexed draw without
// an index buffer or whose index range overflows 32 bits, restart on a non-indexed draw.
void emit_draw(adreno_cs::StreamWriter& out, const ChipConfig& chip, const Draw& draw);

}  // namespace hardware::adreno_a3xx
