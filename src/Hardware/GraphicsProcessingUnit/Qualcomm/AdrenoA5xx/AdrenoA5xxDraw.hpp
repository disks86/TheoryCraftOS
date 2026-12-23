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

// Draws and compute dispatches of an A5xx (docs/Hardware/Qualcomm/AdrenoA5xx.md 11 "Draws"):
//
//   emit_draw            CP_DRAW_INDX_OFFSET, 3 dwords (auto index) or 7 (indexed, the address already at the first index)
//   emit_draw_indirect   CP_DRAW_INDIRECT / CP_DRAW_INDX_INDIRECT with the GL argument layouts in memory
//   emit_draw_auto       CP_DRAW_AUTO from a stream-out byte counter, after CP_WAIT_MEM_WRITES and CP_WAIT_FOR_ME
//   emit_dispatch        HLSQ_CS_NDRANGE_0..6, HLSQ_CS_KERNEL_GROUP_X/Y/Z, then CP_EXEC_CS or CP_EXEC_CS_INDIRECT
//
// The first vertex (or base vertex) and first instance of a direct draw go to VFD_INDEX_OFFSET and VFD_INSTANCE_START_OFFSET.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"

namespace hardware::adreno_a5xx {

enum class DrawError : uint8_t {
  None,
  BadArgument,   // a primitive type out of range, a misaligned or zero address, a count of zero, a local size out of the 10-bit fields
  Stream,
};
const char* draw_error_name(DrawError error);

enum class IndexSize : uint8_t { None, U8, U16, U32 };
constexpr uint32_t index_bytes(IndexSize size) { return size == IndexSize::U8 ? 1 : size == IndexSize::U16 ? 2 : size == IndexSize::U32 ? 4 : 0; }

struct DrawDesc {
  uint32_t primitive = 4;          // pc_di_primtype (DI_PT_TRILIST)
  IndexSize index = IndexSize::None;
  uint64_t index_address = 0;      // the buffer's address plus first index * index size
  uint32_t max_indices = 0;        // indices the buffer holds from index_address
  uint32_t count = 0;              // vertices or indices
  uint32_t instances = 1;
  int32_t vertex_offset = 0;       // first vertex (non-indexed) or base vertex (indexed)
  uint32_t first_instance = 0;
  bool use_visibility = false;     // GMEM with hardware binning (11)
};
// The draw word (dword 0 of every draw packet).
uint32_t draw_initiator(uint32_t primitive, uint32_t source, bool use_visibility, IndexSize index);
[[nodiscard]] DrawError emit_draw(adreno_cs::StreamWriter& out, const DrawDesc& draw);

// Arguments in memory, 4-byte aligned: non-indexed {count, instances, first, base instance}; indexed {count, instances, first index, base vertex,
// base instance}.
struct IndirectDraw {
  uint32_t primitive = 4;
  IndexSize index = IndexSize::None;
  uint64_t index_buffer = 0;       // indexed: the start of the index buffer
  uint32_t max_indices = 0;
  uint64_t arguments = 0;
  bool use_visibility = false;
};
[[nodiscard]] DrawError emit_draw_indirect(adreno_cs::StreamWriter& out, const IndirectDraw& draw);

struct AutoDraw {
  uint32_t primitive = 4;
  uint32_t instances = 1;
  uint64_t counter_address = 0;    // the stream-out byte counter
  uint32_t counter_offset = 0;     // byte offset subtracted by the CP
  uint32_t stride = 0;             // bytes per vertex (11 bits)
  bool use_visibility = false;
};
[[nodiscard]] DrawError emit_draw_auto(adreno_cs::StreamWriter& out, const AutoDraw& draw);

// --- Compute ---
inline constexpr uint32_t kComputeSharedBytes = 32 * 1024;
inline constexpr uint32_t kMaxLocalSize = 1024;   // LOCALSIZE fields hold size - 1 in 10 bits
struct Dispatch {
  uint32_t local[3] = {1, 1, 1};
  uint32_t groups[3] = {1, 1, 1};  // direct dispatch
  uint32_t offset[3] = {0, 0, 0};  // global offsets (in invocations)
  uint64_t indirect = 0;           // non-zero: CP_EXEC_CS_INDIRECT from {x, y, z} at this address (4-byte aligned)
};
[[nodiscard]] DrawError emit_dispatch(adreno_cs::StreamWriter& out, const Dispatch& dispatch);

}  // namespace hardware::adreno_a5xx
