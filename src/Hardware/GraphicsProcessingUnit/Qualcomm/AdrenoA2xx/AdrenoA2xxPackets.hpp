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

// The A2xx packets a renderer emits, on top of the command-stream unit's StreamWriter (docs/Hardware/Qualcomm/AdrenoA2xx.md 7, 10, 11, 16 and the
// Commands companion):
//
//   constants      CP_SET_CONSTANT types 0-4 (ALU, fetch, boolean, loop constants and context registers), CP_LOAD_CONSTANT_CONTEXT
//   shaders        CP_IM_LOAD_IMMEDIATE, CP_IM_LOAD, CP_SET_SHADER_BASES
//   draws          the A22x and A20x draw initiators with the index-size encoding, CP_DRAW_INDX in both forms, CP_DRAW_INDX_BIN, the A20x DMA
//                  workaround (wait for VGT_BUSY_NO_DMA, then the dummy bin draw), and the splitting of draws over 32766 vertices
//   state          the per-command-buffer restore sequence of section 7 (A20x and A22x)
//   queries        performance-counter queries (select, then CP_REG_TO_MEM with ACCUMULATE before and after; the result is end - start)
//
// Every builder checks its arguments and records WriterError::BadArgument on the writer instead of appending a wrong packet; build the whole stream,
// then check writer.ok() once.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a2xx {

using adreno_cs::StreamWriter;

// --- CP_SET_CONSTANT and CP_LOAD_CONSTANT_CONTEXT (10) ---
enum class ConstantSpace : uint8_t { Alu = 0, Fetch = 1, Boolean = 2, Loop = 3, Register = 4 };
inline constexpr uint32_t kContextRegisterFirst = 0x2000, kContextRegisterEnd = 0x2400;
// Dwords in each space: 512 vec4 ALU constants, 32 fetch slots of 6 dwords, 256 booleans, the loop space (32 loop constants and the 24 dwords after
// them that KGSL saves and restores with type 3, 0x4908-0x493f: ContextSwitch companion), the context registers.
inline constexpr uint32_t kConstantSpaceDwords[5] = {2048, 192, 8, 56, 0x400};
inline constexpr uint32_t kConstantOffsetMask = 0x7FF;   // the 11-bit offset field
// Payload dword 0: type << 16 | offset (bit 31, the register-relative form, is never set: no source describes it).
constexpr uint32_t constant_header(ConstantSpace space, uint32_t offset) { return static_cast<uint32_t>(space) << 16 | (offset & kConstantOffsetMask); }
// Shader constant Cn of a stage: dword (stage base + n) x 4 of the ALU space (VS base 0x20, PS base 0x120 in the restore sequence's split).
inline constexpr uint32_t kVsConstantBase = 0x20, kPsConstantBase = 0x120;
constexpr uint32_t alu_constant_offset(uint32_t stage_base, uint32_t n) { return (stage_base + n) * 4; }
// Fetch constants: texture t at 6 x t; vertex fetch slot s, sub-slot k (0-2) at 6 x s + 2 x k.
constexpr uint32_t texture_constant_offset(uint32_t t) { return 6 * t; }
constexpr uint32_t vertex_constant_offset(uint32_t slot, uint32_t sub_slot) { return 6 * slot + 2 * sub_slot; }

// Writes `values` from `offset` of `space`; refused when the range leaves the space or the offset field.
void set_constant(StreamWriter& out, ConstantSpace space, uint32_t offset, ArrayView<const uint32_t> values);
// Context registers (0x2000-0x23ff) through type 4.
void set_context_registers(StreamWriter& out, uint32_t reg, ArrayView<const uint32_t> values);
inline void set_context_register(StreamWriter& out, uint32_t reg, uint32_t value) { set_context_registers(out, reg, ArrayView<const uint32_t>(&value, 1)); }
// Loads `count` dwords into `space` from `offset`, reading them at base + 4 x offset (the memory is an image of the space). Without shadowing (bit 24
// of the type/offset dword clear; shadowing is the context-switch path).
void load_constant_context(StreamWriter& out, uint32_t base_address, ConstantSpace space, uint32_t offset, uint32_t count);

// --- Shader upload (10) ---
enum class ShaderStage : uint8_t { Vertex = 0, Pixel = 1, Shared = 2 };
inline constexpr uint32_t kInstructionDwords = 3;
// CP_IM_LOAD_IMMEDIATE [stage, start << 16 | size in dwords, program]: the program is whole 3-dword instructions, at most 0xffff dwords.
void im_load_immediate(StreamWriter& out, ShaderStage stage, uint32_t start, ArrayView<const uint32_t> program);
// CP_IM_LOAD [address | stage, start << 16 | size]: from memory (address dword aligned).
void im_load(StreamWriter& out, ShaderStage stage, uint32_t address, uint32_t start, uint32_t dwords);
// CP_SET_SHADER_BASES with the CP_ME_INIT dword 11 encoding (shader_bases_word()).
void set_shader_bases(StreamWriter& out, uint32_t word);
// CP_SET_DRAW_INIT_FLAGS (A22x: ORed into every initiator) / CP_SET_BIN_BASE_OFFSET (A20x: the bin-data base), the same opcode 0x4b.
void set_draw_init_flags(StreamWriter& out, uint32_t value);

// --- Draws (11, 16) ---
enum class Primitive : uint8_t {
  PointListPsize = 1, LineList = 2, LineStrip = 3, TriList = 4, TriFan = 5, TriStrip = 6, LineLoop = 7, RectList = 8, PointList = 9,
  LineAdj = 10, LineStripAdj = 11, TriAdj = 12, TriStripAdj = 13,
};
enum class IndexSource : uint8_t { Dma = 0, Immediate = 1, AutoIndex = 2 };
enum class IndexSize : uint8_t { Bits16 = 0, Bits32 = 1, Bits8 = 2 };
enum class FaceCull : uint8_t { None = 0, Fetch = 1, Back = 2, Front = 3 };
constexpr uint32_t index_bytes(IndexSize size) { return size == IndexSize::Bits32 ? 4u : size == IndexSize::Bits16 ? 2u : 1u; }
// Index size: the low bit at 11, the high bit at 13.
constexpr uint32_t index_size_bits(IndexSize size) {
  return (static_cast<uint32_t>(size) & 1u) << 11 | ((static_cast<uint32_t>(size) >> 1) & 1u) << 13;
}
inline constexpr uint32_t kInitiatorSourceShift = 6, kInitiatorSourceMask = 3u << 6;
inline constexpr uint32_t kA22xPreDrawInitiatorEnable = 1u << 14;
inline constexpr uint32_t kA20xPreFetchCullEnable = 1u << 14, kA20xGrpCullEnable = 1u << 15;
inline constexpr uint32_t kA20xMaxCount = 0xFFFF;
// A22x: PRIM_TYPE, SOURCE_SELECT, VIS_CULL [10:9], index size, PRE_DRAW_INITIATOR_ENABLE (always, as Mesa), NUM_INSTANCES [31:24].
constexpr uint32_t a22x_initiator(Primitive prim, IndexSource source, IndexSize size, bool use_visibility = false, uint32_t num_instances = 0) {
  return static_cast<uint32_t>(prim) | static_cast<uint32_t>(source) << kInitiatorSourceShift | (use_visibility ? 1u << 9 : 0u) | index_size_bits(size) |
         kA22xPreDrawInitiatorEnable | (num_instances & 0xFFu) << 24;
}
// A20x: PRIM_TYPE, SOURCE_SELECT, FACE_CULL_SELECT [9:8], index size, PRE_FETCH_CULL 14, GRP_CULL 15, COUNT [31:16]. Count must fit 16 bits (the
// draw emitters check it).
constexpr uint32_t a20x_initiator(Primitive prim, IndexSource source, IndexSize size, uint32_t count, FaceCull cull = FaceCull::None,
                                  bool prefetch_cull = false, bool group_cull = false) {
  return static_cast<uint32_t>(prim) | static_cast<uint32_t>(source) << kInitiatorSourceShift | static_cast<uint32_t>(cull) << 8 | index_size_bits(size) |
         (prefetch_cull ? kA20xPreFetchCullEnable : 0u) | (group_cull ? kA20xGrpCullEnable : 0u) | (count & 0xFFFFu) << 16;
}
// The dummy draw of the A20x workarounds: TRILIST, DMA, 16-bit, pre-fetch and group cull on, count 3.
inline constexpr uint32_t kA20xDummyInitiator = 0x0003C004;
static_assert(a20x_initiator(Primitive::TriList, IndexSource::Dma, IndexSize::Bits16, 3, FaceCull::None, true, true) == kA20xDummyInitiator);
inline constexpr uint32_t kA20xDummyIndexBytes = 6;   // three 16-bit zero indices

// A22x CP_DRAW_INDX [0, initiator, count, (index address, index bytes for DMA)]. The index buffer must hold count indices of the initiator's size.
void draw_a22x(StreamWriter& out, uint32_t initiator, uint32_t count, uint32_t index_address = 0, uint32_t index_buffer_bytes = 0);
// A20x CP_DRAW_INDX [0, initiator (count inside), (index address, index bytes for DMA)].
void draw_a20x(StreamWriter& out, uint32_t initiator, uint32_t index_address = 0, uint32_t index_buffer_bytes = 0);
// A20x CP_DRAW_INDX_BIN [0, initiator | bits 14 and 15, vertex offset in the bin stream, count, (index address, index bytes)].
void draw_bin_a20x(StreamWriter& out, uint32_t initiator, uint32_t bin_vertex_offset, uint32_t count, uint32_t index_address = 0,
                   uint32_t index_buffer_bytes = 0);
// The A20x DMA alignment workaround before an indexed or bin draw: CP_WAIT_REG_EQ [RBBM_STATUS, 0, VGT_BUSY_NO_DMA, 1], then the dummy
// CP_DRAW_INDX_BIN [0, 0x0003c004, 0, 3, dummy indices, 6].
void a20x_dma_workaround(StreamWriter& out, uint32_t dummy_indices_address);

// Draws above 32766 vertices are split (Mesa): lists at multiples of their primitive size, line strips every 32765 vertices, triangle strips every
// 32764 (each chunk 32766 long, overlapping the last vertices); fans, loops and adjacency primitives cannot be split.
inline constexpr uint32_t kMaxDrawVertices = 32766;
struct DrawChunk {
  uint32_t first = 0, count = 0;
};
class DrawSplitter {
 public:
  DrawSplitter(Primitive prim, uint32_t first, uint32_t count);
  // False when the draw cannot be split (and is too long), else true.
  bool valid() const { return valid_; }
  // The next chunk; false when none is left.
  [[nodiscard]] bool next(DrawChunk& chunk);

 private:
  uint32_t step_ = kMaxDrawVertices;
  uint32_t overlap_ = 0;
  uint32_t first_, remaining_;
  bool valid_ = true;
};

// --- The restore sequence (7) ---
struct RestoreOptions {
  bool performance_counters = false;   // CP_PERFMON_CNTL = 1 instead of 0
};
// The 16 steps of section 7's per-context state, with the A20x and A22x variants of step 1.
void emit_restore_state(StreamWriter& out, const ChipInfo& chip, const RestoreOptions& options = RestoreOptions());

// --- Performance counters (11 Queries; PerfCounters companion) ---
struct PerfSelection {
  uint32_t group = 0;      // index into perf::kGroups
  uint32_t counter = 0;    // counter of the group
  uint32_t countable = 0;  // a countable value the group lists
};
// True when the group, counter and countable exist.
bool perf_selection_valid(const PerfSelection& selection);
// Before the measured work: CP_WAIT_FOR_IDLE, a type-0 write of each countable to its select register, then CP_REG_TO_MEM [LO | ACCUMULATE, start +
// 4 x i] for each. The memory must be zero beforehand (the CP adds).
void perf_query_begin(StreamWriter& out, ArrayView<const PerfSelection> selections, uint32_t start_address);
// After it: CP_WAIT_FOR_IDLE, then the same CP_REG_TO_MEM to end + 4 x i.
void perf_query_end(StreamWriter& out, ArrayView<const PerfSelection> selections, uint32_t end_address);
// The count: end - start in 32 bits (only the low halves are read).
constexpr uint32_t perf_query_result(uint32_t start, uint32_t end) { return end - start; }

}  // namespace hardware::adreno_a2xx
