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

// Draw and dispatch packets of GFX10.3 (docs/Hardware/AMD/Navi2x.md 11.7 over Navi1x.md 11.9): the per-draw state packets
// (SET_UCONFIG_REG_INDEX for the primitive and index type, INDEX_BASE, INDEX_BUFFER_SIZE, NUM_INSTANCES, SET_BASE), the draws
// (DRAW_INDEX_AUTO, DRAW_INDEX_2, DRAW_INDEX_OFFSET_2, DRAW_(INDEX_)INDIRECT, DRAW_(INDEX_)INDIRECT_MULTI), the dispatches
// (DISPATCH_DIRECT, DISPATCH_INDIRECT on a graphics ring and on a compute queue), EVENT_WRITE with its event index, the draw and dispatch
// initiators and VGT_DRAW_PAYLOAD_CNTL with EN_VRS_RATE kept set. Every emitter checks its arguments and the room and writes the packet
// whole or fails the writer.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPipeWrite.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi2x {

// The CP microcode feature version SET_UCONFIG_REG_INDEX needs (Navi1x.md 11.9).
inline constexpr uint32_t kUconfigRegIndexFeature = 26;

// VGT_PRIMITIVE_TYPE (index 1) and VGT_INDEX_TYPE (index 2): through SET_UCONFIG_REG_INDEX when the ME feature version has it, else a plain
// SET_UCONFIG_REG. Index types: 0 16-bit, 1 32-bit, 2 8-bit.
void emit_primitive_type(AmdCorePm4Writer& w, uint32_t me_feature, uint32_t primitive_type);
void emit_index_type(AmdCorePm4Writer& w, uint32_t me_feature, uint32_t index_type);
// SET_UCONFIG_REG_INDEX itself (a user-config register, index 0 to 15).
void emit_set_uconfig_reg_index(AmdCorePm4Writer& w, const pipe::PipeReg& reg, uint32_t index, uint32_t value);

void emit_index_base(AmdCorePm4Writer& w, uint64_t address);      // 2-byte aligned, below 2^48
void emit_index_buffer_size(AmdCorePm4Writer& w, uint32_t indices);
void emit_num_instances(AmdCorePm4Writer& w, uint32_t instances);
// SET_BASE index 1: the base of the indirect argument records (the shader-type bit for the dispatch base).
void emit_indirect_base(AmdCorePm4Writer& w, uint64_t address, bool compute);

// VGT_DRAW_INITIATOR words.
uint32_t draw_initiator_auto(bool use_opaque);
uint32_t draw_initiator_dma(bool not_eop);
// COMPUTE_DISPATCH_INITIATOR (COMPUTE_SHADER_EN always).
struct DispatchFlags {
  bool wave32 = false, force_start_at_000 = true, partial_tg = false, use_thread_dimensions = false;
};
uint32_t dispatch_initiator(const DispatchFlags& flags);

void emit_draw_index_auto(AmdCorePm4Writer& w, uint32_t vertex_count, bool use_opaque);
// NOT_EOP lets consecutive indexed draws share waves; never on the last draw.
void emit_draw_index_2(AmdCorePm4Writer& w, uint32_t max_indices, uint64_t index_address, uint32_t index_count, bool not_eop);
void emit_draw_index_offset_2(AmdCorePm4Writer& w, uint32_t max_indices, uint32_t index_offset, uint32_t index_count, bool not_eop);

// Indirect draws. The registers are SH register offsets (dwords from 0xB000) that receive the base vertex / start instance (0: none) and,
// for the multi form, the draw id.
struct IndirectDraw {
  bool indexed = false;
  uint32_t data_offset = 0;           // byte offset of the record from the SET_BASE address (4-byte aligned)
  uint32_t base_vertex_reg = 0;
  uint32_t start_instance_reg = 0;
};
void emit_draw_indirect(AmdCorePm4Writer& w, const IndirectDraw& draw);
struct IndirectMultiDraw {
  IndirectDraw draw;
  uint32_t draw_id_reg = 0;
  bool draw_index_enable = false;     // write the draw id into draw_id_reg
  uint32_t max_draws = 1;
  uint64_t count_address = 0;         // with count_indirect: 4-byte aligned, below 2^48
  bool count_indirect = false;
  uint32_t stride = 16;               // bytes between records
};
void emit_draw_indirect_multi(AmdCorePm4Writer& w, const IndirectMultiDraw& draw);

void emit_dispatch_direct(AmdCorePm4Writer& w, uint32_t x, uint32_t y, uint32_t z, const DispatchFlags& flags, bool compute_queue);
// On a graphics ring: the byte offset from the SET_BASE address; on a compute queue: the record's address.
void emit_dispatch_indirect_gfx(AmdCorePm4Writer& w, uint32_t data_offset, const DispatchFlags& flags);
void emit_dispatch_indirect_compute(AmdCorePm4Writer& w, uint64_t address, const DispatchFlags& flags);

// EVENT_WRITE: the event index of a plain event (4 for VS/PS/CS_PARTIAL_FLUSH, 1 for ZPASS_DONE and PIXEL_PIPE_STAT_CONTROL, 0 for the
// others) and the event index RELEASE_MEM uses (5 for *_TS, 6 for CS_DONE/PS_DONE; empty for an event that is neither).
uint32_t event_write_index(uint32_t event_type);
[[nodiscard]] Optional<uint32_t> release_mem_event_index(uint32_t event_type);
void emit_event_write(AmdCorePm4Writer& w, uint32_t event_type, bool compute = false);
// A sampling event (ZPASS_DONE, SAMPLE_PIPELINESTAT, streamout statistics) with its destination (8-byte aligned).
void emit_event_write_sample(AmdCorePm4Writer& w, uint32_t event_type, uint32_t event_index, uint64_t address);

// VGT_DRAW_PAYLOAD_CNTL: EN_VRS_RATE always set on GFX10.3 (11.7: turning it off and on costs a context roll).
uint32_t vgt_draw_payload_cntl(bool prim_payload, bool reg_rt_index, bool draw_viewport);

}  // namespace hardware::amd_navi2x
