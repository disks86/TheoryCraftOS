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

// Draw and dispatch packets of Navi 1x (docs/Hardware/AMD/Navi1x.md 11.9): the per-draw state packets (SET_UCONFIG_REG_INDEX for
// VGT_PRIMITIVE_TYPE and VGT_INDEX_TYPE, INDEX_BASE, INDEX_BUFFER_SIZE, NUM_INSTANCES, SET_BASE), the draws (DRAW_INDEX_AUTO, DRAW_INDEX_2,
// DRAW_INDEX_OFFSET_2, the indirect and multi-indirect draws), the dispatches, their initiators and the indirect argument records.
//
// Every packet is checked before a word is written: a request the packet cannot carry, or a packet that does not fit the writer's room,
// refuses the writer (AmdCorePm4Writer::ok() turns false) and writes nothing. Not synchronized: the caller owns the writer.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"

namespace hardware::amd_navi1x {

// The queue a dispatch packet goes to: DISPATCH_INDIRECT has a different payload on the graphics ring and on a compute queue.
enum class DispatchQueue : uint8_t { kGraphics, kCompute };

// The predicate bit of the header (11.9 bit 0): the packet is skipped when the current predication result says so.
struct PacketOptions {
  bool predicate = false;
};

// --- per-draw state ---------------------------------------------------------------------------------------------------------------------
// SET_UCONFIG_REG_INDEX needs CP microcode feature 26; older ME microcode gets a plain SET_UCONFIG_REG of the same register.
inline constexpr uint32_t kUconfigRegIndexFeature = 26;
inline constexpr uint32_t kPrimitiveTypeIndex = 1, kIndexTypeIndex = 2;
// Whether `prim_type` is a VGT_DI_PRIM_TYPE drawing code (1-21 without the unused 8, 14 and 15).
bool primitive_type_valid(uint32_t prim_type);
// VGT_PRIMITIVE_TYPE.PRIM_TYPE (index 1). Refused for an invalid primitive type.
void emit_primitive_type(amd_core::AmdCorePm4Writer& writer, uint32_t prim_type, uint32_t me_feature_version);
// VGT_INDEX_TYPE.INDEX_TYPE (index 2): 0 16-bit, 1 32-bit, 2 8-bit.
void emit_index_type(amd_core::AmdCorePm4Writer& writer, uint32_t index_type, uint32_t me_feature_version);
// INDEX_BASE: the index-buffer address (2-byte aligned, below 2^48).
void emit_index_base(amd_core::AmdCorePm4Writer& writer, uint64_t address);
// INDEX_BUFFER_SIZE: indices that may be fetched from the base; reads beyond it return 0.
void emit_index_buffer_size(amd_core::AmdCorePm4Writer& writer, uint32_t indices);
void emit_num_instances(amd_core::AmdCorePm4Writer& writer, uint32_t instances);
// SET_BASE index 1: the base the indirect draws and dispatches add their byte offsets to (4-byte aligned, below 2^48). `compute` sets
// the shader-type bit, as the dispatch base needs.
inline constexpr uint32_t kSetBaseIndirect = 1;
void emit_indirect_base(amd_core::AmdCorePm4Writer& writer, uint64_t address, bool compute);

// --- draw initiators ------------------------------------------------------------------------------------------------------------------
// SOURCE_SELECT 0 (DMA) with NOT_EOP, for the indexed draws.
uint32_t indexed_draw_initiator(bool not_eop);
// SOURCE_SELECT 2 (auto index) with USE_OPAQUE when the count comes from streamout.
uint32_t auto_draw_initiator(bool use_opaque);

// --- draws ----------------------------------------------------------------------------------------------------------------------------
// NOT_EOP lets consecutive indexed draws share waves: only when nothing but user data changes between them, never on the last draw.
void emit_draw_index_auto(amd_core::AmdCorePm4Writer& writer, uint32_t vertex_count, bool use_opaque, PacketOptions options = {});
// DRAW_INDEX_2: `max_indices` past `address` (2-byte aligned, below 2^48), `index_count` indices.
void emit_draw_index_2(amd_core::AmdCorePm4Writer& writer, uint32_t max_indices, uint64_t address, uint32_t index_count, bool not_eop,
                       PacketOptions options = {});
// DRAW_INDEX_OFFSET_2: `offset` indices from INDEX_BASE.
void emit_draw_index_offset_2(amd_core::AmdCorePm4Writer& writer, uint32_t max_indices, uint32_t offset, uint32_t index_count,
                              bool not_eop, PacketOptions options = {});

// The SH registers the CP writes "first vertex"/"vertex offset", "first instance" and the draw index into, as register byte offsets
// (0xB000-0xBFFC); 0 means none (the base-vertex register is required).
struct IndirectDrawRegisters {
  uint32_t base_vertex = 0;
  uint32_t start_instance = 0;
  uint32_t draw_id = 0;             // DRAW_*_INDIRECT_MULTI only
};
// DRAW_INDIRECT / DRAW_INDEX_INDIRECT: the record at `data_offset` (4-byte aligned) bytes from the SET_BASE address.
void emit_draw_indirect(amd_core::AmdCorePm4Writer& writer, bool indexed, uint32_t data_offset, const IndirectDrawRegisters& registers,
                        PacketOptions options = {});
struct MultiDrawIndirect {
  bool indexed = false;
  uint32_t data_offset = 0;         // first record, bytes from the SET_BASE address (4-byte aligned)
  uint32_t max_draws = 0;
  uint64_t count_address = 0;       // the draw count in memory (4-byte aligned); 0: draw max_draws
  uint32_t stride = 0;              // bytes between records: a multiple of 4, at least one record
};
void emit_draw_indirect_multi(amd_core::AmdCorePm4Writer& writer, const MultiDrawIndirect& draw, const IndirectDrawRegisters& registers,
                              PacketOptions options = {});
// The fourth payload dword of the multi-draw packets: the draw-id register, "count indirect" at bit 30, "draw index enable" at bit 31.
inline constexpr uint32_t kMultiDrawCountIndirect = 1u << 30, kMultiDrawIndexEnable = 1u << 31;

// --- dispatches -----------------------------------------------------------------------------------------------------------------------
struct DispatchInitiator {
  bool wave32 = false;              // CS_W32_EN
  bool base_offset = false;         // a base work-group offset is used (else FORCE_START_AT_000)
  bool partial_last_group = false;  // PARTIAL_TG_EN
  bool thread_dimensions = false;   // USE_THREAD_DIMENSIONS: the counts are threads, not groups
};
uint32_t dispatch_initiator(const DispatchInitiator& initiator);
void emit_dispatch_direct(amd_core::AmdCorePm4Writer& writer, uint32_t x, uint32_t y, uint32_t z, const DispatchInitiator& initiator,
                          PacketOptions options = {});
// DISPATCH_INDIRECT: on the graphics ring `location` is the byte offset from the SET_BASE address (4-byte aligned, below 2^32); on a
// compute queue it is the record's address (4-byte aligned, below 2^48).
void emit_dispatch_indirect(amd_core::AmdCorePm4Writer& writer, DispatchQueue queue, uint64_t location, const DispatchInitiator& initiator,
                            PacketOptions options = {});

// --- indirect argument records (one dword per field) ----------------------------------------------------------------------------------
struct DrawIndirectArgs {
  uint32_t vertex_count, instance_count, first_vertex, first_instance;
};
struct DrawIndexedIndirectArgs {
  uint32_t index_count, instance_count, first_index;
  int32_t vertex_offset;
  uint32_t first_instance;
};
struct DispatchIndirectArgs {
  uint32_t x, y, z;
};
static_assert(sizeof(DrawIndirectArgs) == 16 && sizeof(DrawIndexedIndirectArgs) == 20 && sizeof(DispatchIndirectArgs) == 12,
              "11.9 indirect argument records");

// The words each packet takes (header included).
inline constexpr uint32_t kUconfigIndexWords = 3, kIndexBaseWords = 3, kIndexBufferSizeWords = 2, kNumInstancesWords = 2;
inline constexpr uint32_t kSetBaseWords = 4, kDrawIndexAutoWords = 3, kDrawIndex2Words = 6, kDrawIndexOffset2Words = 5;
inline constexpr uint32_t kDrawIndirectWords = 5, kDrawIndirectMultiWords = 10, kDispatchDirectWords = 5;
inline constexpr uint32_t kDispatchIndirectGfxWords = 3, kDispatchIndirectComputeWords = 4;

}  // namespace hardware::amd_navi1x
