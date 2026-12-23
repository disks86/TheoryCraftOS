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

// Draws and queries of the A4xx user-side driver (docs/Hardware/Qualcomm/AdrenoA4xx.md 10 "Draw packets", 11 "Queries"):
//
//   - direct draws (CP_DRAW_INDX_OFFSET, 3 dwords without an index buffer, 6 with one), indexed, instanced, with the base vertex and first
//     instance in VFD_INDEX_OFFSET and the register after it, and PC_RESTART_INDEX (0xffffffff when restart is off);
//   - indirect draws (CP_DRAW_INDIRECT, CP_DRAW_INDX_INDIRECT);
//   - the position of every draw initiator, so that a GMEM batch can patch VIS_CULL after the binning decision (11 "Tiled rendering");
//   - occlusion queries (CP_SCRATCH_REG4 as the per-tile base, CP_SET_CONSTANT of RB_SAMPLE_COUNT_CONTROL, the sample draw, ZPASS_DONE) and
//     time queries (RBBM_PERFCTR_CP_0 through CP_ME_NRT_ADDR/DATA at a per-tile address).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a4xx {

enum class Primitive : uint8_t {
  PointsWithSize = 1, Lines = 2, LineStrip = 3, Triangles = 4, TriangleFan = 5, TriangleStrip = 6, LineLoop = 7, Rectangles = 8, Points = 9,
  LinesAdjacency = 0xa, LineStripAdjacency = 0xb, TrianglesAdjacency = 0xc, TriangleStripAdjacency = 0xd,
};
enum class IndexSize : uint8_t { None, U8, U16, U32 };
enum class Visibility : uint8_t { Ignore = 0, Use = 1 };

// The draw initiator (vgt_draw_initiator_a4xx): PRIM_TYPE, SOURCE_SELECT (DMA for indexed, AUTO_INDEX otherwise), VIS_CULL, INDEX_SIZE.
uint32_t draw_initiator(Primitive primitive, IndexSize index, Visibility visibility);
// VIS_CULL of an initiator dword, replaced.
constexpr uint32_t with_visibility(uint32_t initiator, Visibility v) { return (initiator & ~(3u << 8)) | (static_cast<uint32_t>(v) << 8); }

struct Draw {
  Primitive primitive = Primitive::Triangles;
  uint32_t count = 0;              // vertices or indices
  uint32_t instances = 1;
  uint32_t first_instance = 0;
  uint32_t first_vertex = 0;       // non-indexed: the first vertex; indexed: the index bias (as a 32-bit two's complement value)
  IndexSize index_size = IndexSize::None;
  uint32_t index_address = 0;      // the index buffer
  uint32_t index_buffer_bytes = 0; // bytes of the index buffer from index_address
  uint32_t first_index = 0;
  bool restart = false;
  uint32_t restart_index = 0xffffffffu;
  Visibility visibility = Visibility::Ignore;
};
// Every initiator dword written into a command buffer, by dword index from the start of that buffer.
using DrawPositions = List<uint32_t>;
// VFD_INDEX_OFFSET and the register after it, PC_RESTART_INDEX, then CP_DRAW_INDX_OFFSET with the first index's offset applied to the index
// address and the index buffer size reduced by it. `positions` (when given) records the initiator's dword index in the stream the writer fills.
// Refused: a count or instance count of 0, an index buffer missing, unaligned to its index size, or too small for first_index + count, restart on
// a non-indexed draw.
void emit_draw(adreno_cs::StreamWriter& out, const Draw& draw, DrawPositions* positions = nullptr);

struct IndirectDraw {
  Primitive primitive = Primitive::Triangles;
  uint32_t arguments = 0;          // the indirect arguments (4-byte aligned)
  IndexSize index_size = IndexSize::None;
  uint32_t index_address = 0, index_buffer_bytes = 0;   // bytes left after the offset
  bool restart = false;
  uint32_t restart_index = 0xffffffffu;
  Visibility visibility = Visibility::Ignore;
};
// PC_RESTART_INDEX, then CP_DRAW_INDIRECT (initiator, arguments) or CP_DRAW_INDX_INDIRECT (initiator, index address, bytes, arguments).
void emit_draw_indirect(adreno_cs::StreamWriter& out, const IndirectDraw& draw, DrawPositions* positions = nullptr);

// Patches the VIS_CULL field of every recorded initiator in `buffer`. False (nothing changed) when a position is outside the buffer.
[[nodiscard]] bool patch_draw_visibility(ArrayView<uint32_t> buffer, ArrayView<const uint32_t> positions, Visibility visibility);

// A 2-vertex RECTLIST with AUTO_INDEX and IGNORE_VISIBILITY (restores and resolves).
void emit_rect_draw(adreno_cs::StreamWriter& out);

// --- Queries (11) ---
inline constexpr uint32_t kOcclusionSampleBytes = 128;   // 16 64-bit counters reserved per sample; the first is the passed-sample count
// CP_WAIT_FOR_IDLE, then CP_SCRATCH_REG4 = the base of the per-tile result area.
void emit_query_base(adreno_cs::StreamWriter& out, uint32_t base);
// One occlusion sample at `offset` (4-byte aligned) from the base in CP_SCRATCH_REG4: CP_SET_CONSTANT of RB_SAMPLE_COUNT_CONTROL = COPY |
// offset plus the scratch value, a one-point POINTLIST_PSIZE draw with AUTO_INDEX and USE_VISIBILITY, CP_EVENT_WRITE ZPASS_DONE.
void emit_occlusion_sample(adreno_cs::StreamWriter& out, uint32_t offset);
// The occlusion result: the passed samples, end minus start summed over the tiles (each `tiles` entry: start, end).
uint64_t occlusion_result(ArrayView<const uint64_t> start_end_pairs);
// A time sample at `offset` from the per-tile base: RBBM_PERFCTR_CP_0 (64-bit) to `scratch` + 0, the offset to `scratch` + 8 and scratch 4
// accumulated onto it, CP_ME_NRT_ADDR from `scratch` + 8, then the two counter halves into CP_ME_NRT_DATA. `scratch` is 16 bytes (Mesa uses bytes
// 128-143 of the VSC size buffer), 8-byte aligned.
void emit_timestamp_sample(adreno_cs::StreamWriter& out, uint32_t offset, uint32_t scratch);
// Cycles of the GPU clock to nanoseconds at `max_frequency_hz` (the conversion of section 11). 0 for a 0 frequency.
uint64_t cycles_to_nanoseconds(uint64_t cycles, uint64_t max_frequency_hz);

}  // namespace hardware::adreno_a4xx
