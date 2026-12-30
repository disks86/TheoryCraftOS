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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xCpPackets.hpp"

namespace hardware::amd_navi2x {
namespace {

namespace op = cp_packet;
namespace ev = pipe::en::VgtEventType;
constexpr uint64_t kAddressLimit = 1ull << 48;
constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
// SH register offsets are dwords from 0xB000 (below SET_SH_REG's end).
constexpr bool sh_offset_ok(uint32_t reg) { return reg < (0xC000u - 0xB000u) / 4u; }

}  // namespace

void emit_set_uconfig_reg_index(AmdCorePm4Writer& w, const pipe::PipeReg& reg, uint32_t index, uint32_t value) {
  if (reg.space != pipe::Space::kUconfig || index > 15) [[unlikely]] {
    w.refuse();
    return;
  }
  const uint32_t body[] = {(reg.word() - op::kSetUconfigRegStart) | index << 28, value};
  emit_type3(w, op::kSetUconfigRegIndex, body);
}

void emit_primitive_type(AmdCorePm4Writer& w, uint32_t me_feature, uint32_t primitive_type) {
  if (primitive_type > pipe::kVgtPrimitiveType_PrimType.mask()) [[unlikely]] {
    w.refuse();
    return;
  }
  if (me_feature >= kUconfigRegIndexFeature) {
    emit_set_uconfig_reg_index(w, pipe::kVgtPrimitiveType, 1, primitive_type);
  } else {
    set_pipe_reg(w, pipe::kVgtPrimitiveType, primitive_type);
  }
}

void emit_index_type(AmdCorePm4Writer& w, uint32_t me_feature, uint32_t index_type, bool disable_instance_packing) {
  if (index_type > 2) [[unlikely]] {
    w.refuse();
    return;
  }
  const uint32_t value =
      pipe::kVgtIndexType_IndexType.place(index_type) | pipe::kVgtIndexType_DisableInstancePacking.place(disable_instance_packing);
  if (me_feature >= kUconfigRegIndexFeature) {
    emit_set_uconfig_reg_index(w, pipe::kVgtIndexType, 2, value);
  } else {
    set_pipe_reg(w, pipe::kVgtIndexType, value);
  }
}

void emit_index_base(AmdCorePm4Writer& w, uint64_t address) {
  if (address >= kAddressLimit || (address & 1) != 0) [[unlikely]] {
    w.refuse();
    return;
  }
  const uint32_t body[] = {lo32(address), hi32(address)};
  emit_type3(w, op::kIndexBase, body);
}

void emit_index_buffer_size(AmdCorePm4Writer& w, uint32_t indices) {
  const uint32_t body[] = {indices};
  emit_type3(w, op::kIndexBufferSize, body);
}

void emit_num_instances(AmdCorePm4Writer& w, uint32_t instances) {
  const uint32_t body[] = {instances};
  emit_type3(w, op::kNumInstances, body);
}

void emit_indirect_base(AmdCorePm4Writer& w, uint64_t address, bool compute) {
  if (address >= kAddressLimit || (address & 3) != 0) [[unlikely]] {
    w.refuse();
    return;
  }
  const uint32_t body[] = {1, lo32(address), hi32(address)};
  emit_type3(w, op::kSetBase, body, compute);
}

uint32_t draw_initiator_auto(bool use_opaque) {
  return pipe::kVgtDrawInitiator_SourceSelect.place(pipe::en::VgtDiSourceSelect::kDiSrcSelAutoIndex) |
         pipe::kVgtDrawInitiator_UseOpaque.place(use_opaque);
}

uint32_t draw_initiator_dma(bool not_eop) {
  return pipe::kVgtDrawInitiator_SourceSelect.place(pipe::en::VgtDiSourceSelect::kDiSrcSelDma) |
         pipe::kVgtDrawInitiator_NotEop.place(not_eop);
}

uint32_t dispatch_initiator(const DispatchFlags& f) {
  return pipe::kComputeDispatchInitiator_ComputeShaderEn.place(1) | pipe::kComputeDispatchInitiator_CsW32En.place(f.wave32) |
         pipe::kComputeDispatchInitiator_ForceStartAt000.place(f.force_start_at_000) |
         pipe::kComputeDispatchInitiator_PartialTgEn.place(f.partial_tg) |
         pipe::kComputeDispatchInitiator_UseThreadDimensions.place(f.use_thread_dimensions);
}

void emit_draw_index_auto(AmdCorePm4Writer& w, uint32_t vertex_count, bool use_opaque) {
  const uint32_t body[] = {vertex_count, draw_initiator_auto(use_opaque)};
  emit_type3(w, op::kDrawIndexAuto, body);
}

void emit_draw_index_2(AmdCorePm4Writer& w, uint32_t max_indices, uint64_t index_address, uint32_t index_count, bool not_eop) {
  if (index_address >= kAddressLimit || (index_address & 1) != 0) [[unlikely]] {
    w.refuse();
    return;
  }
  const uint32_t body[] = {max_indices, lo32(index_address), hi32(index_address), index_count, draw_initiator_dma(not_eop)};
  emit_type3(w, op::kDrawIndex2, body);
}

void emit_draw_index_offset_2(AmdCorePm4Writer& w, uint32_t max_indices, uint32_t index_offset, uint32_t index_count, bool not_eop) {
  const uint32_t body[] = {max_indices, index_offset, index_count, draw_initiator_dma(not_eop)};
  emit_type3(w, op::kDrawIndexOffset2, body);
}

void emit_draw_indirect(AmdCorePm4Writer& w, const IndirectDraw& d) {
  if ((d.data_offset & 3) != 0 || !sh_offset_ok(d.base_vertex_reg) || !sh_offset_ok(d.start_instance_reg)) [[unlikely]] {
    w.refuse();
    return;
  }
  const uint32_t body[] = {d.data_offset, d.base_vertex_reg, d.start_instance_reg,
                           d.indexed ? draw_initiator_dma(false) : draw_initiator_auto(false)};
  emit_type3(w, d.indexed ? op::kDrawIndexIndirect : op::kDrawIndirect, body);
}

void emit_draw_indirect_multi(AmdCorePm4Writer& w, const IndirectMultiDraw& m) {
  const IndirectDraw& d = m.draw;
  if ((d.data_offset & 3) != 0 || !sh_offset_ok(d.base_vertex_reg) || !sh_offset_ok(d.start_instance_reg) || !sh_offset_ok(m.draw_id_reg) ||
      (m.count_indirect && (m.count_address >= kAddressLimit || (m.count_address & 3) != 0)) || m.stride == 0 || (m.stride & 3) != 0)
      [[unlikely]] {
    w.refuse();
    return;
  }
  const uint32_t draw_id = m.draw_id_reg | uint32_t{m.count_indirect} << 30 | uint32_t{m.draw_index_enable} << 31;
  const uint64_t count_address = m.count_indirect ? m.count_address : 0;
  const uint32_t body[] = {d.data_offset,       d.base_vertex_reg,     d.start_instance_reg, draw_id, m.max_draws,
                           lo32(count_address), hi32(count_address), m.stride,
                           d.indexed ? draw_initiator_dma(false) : draw_initiator_auto(false)};
  emit_type3(w, d.indexed ? op::kDrawIndexIndirectMulti : op::kDrawIndirectMulti, body);
}

void emit_dispatch_direct(AmdCorePm4Writer& w, uint32_t x, uint32_t y, uint32_t z, const DispatchFlags& flags, bool compute_queue) {
  const uint32_t body[] = {x, y, z, dispatch_initiator(flags)};
  emit_type3(w, op::kDispatchDirect, body, compute_queue);
}

void emit_dispatch_indirect_gfx(AmdCorePm4Writer& w, uint32_t data_offset, const DispatchFlags& flags) {
  if ((data_offset & 3) != 0) [[unlikely]] {
    w.refuse();
    return;
  }
  const uint32_t body[] = {data_offset, dispatch_initiator(flags)};
  emit_type3(w, op::kDispatchIndirect, body);
}

void emit_dispatch_indirect_compute(AmdCorePm4Writer& w, uint64_t address, const DispatchFlags& flags) {
  if (address >= kAddressLimit || (address & 3) != 0) [[unlikely]] {
    w.refuse();
    return;
  }
  const uint32_t body[] = {lo32(address), hi32(address), dispatch_initiator(flags)};
  emit_type3(w, op::kDispatchIndirect, body, true);
}

uint32_t event_write_index(uint32_t event_type) {
  if (event_type == ev::kVsPartialFlush || event_type == ev::kPsPartialFlush || event_type == ev::kCsPartialFlush) return 4;
  if (event_type == ev::kZpassDone || event_type == ev::kPixelPipeStatControl) return 1;
  return 0;
}

Optional<uint32_t> release_mem_event_index(uint32_t event_type) {
  switch (event_type) {
    case ev::kCacheFlushTs:
    case ev::kCacheFlushAndInvTsEvent:
    case ev::kBottomOfPipeTs:
    case ev::kFlushSxTs:
    case ev::kFlushAndInvDbDataTs:
    case ev::kFlushAndInvCbDataTs:
      return 5u;
    case ev::kCsDone:
    case ev::kPsDone:
      return 6u;
    default:
      return {};
  }
}

void emit_event_write(AmdCorePm4Writer& w, uint32_t event_type, bool compute) {
  if (event_type > 0x3F) [[unlikely]] {
    w.refuse();
    return;
  }
  const uint32_t body[] = {event_type | event_write_index(event_type) << 8};
  emit_type3(w, op::kEventWrite, body, compute);
}

void emit_event_write_sample(AmdCorePm4Writer& w, uint32_t event_type, uint32_t event_index, uint64_t address) {
  if (event_type > 0x3F || event_index > 15 || address >= kAddressLimit || (address & 7) != 0) [[unlikely]] {
    w.refuse();
    return;
  }
  const uint32_t body[] = {event_type | event_index << 8, lo32(address), hi32(address)};
  emit_type3(w, op::kEventWrite, body);
}

uint32_t vgt_draw_payload_cntl(bool prim_payload, bool reg_rt_index, bool draw_viewport) {
  return pipe::kVgtDrawPayloadCntl_EnVrsRate.place(1) | pipe::kVgtDrawPayloadCntl_EnPrimPayload.place(prim_payload) |
         pipe::kVgtDrawPayloadCntl_EnRegRtIndex.place(reg_rt_index) | pipe::kVgtDrawPayloadCntl_EnDrawVp.place(draw_viewport);
}

// --- section 16

bool primitive_restart_needs_sq_non_event(bool restart_state_changed, bool context_register_written) {
  return restart_state_changed & !context_register_written;
}

void emit_sq_non_event(AmdCorePm4Writer& w) { emit_event_write(w, ev::kSqNonEvent); }

bool is_adjacency_primitive(uint32_t primitive_type) {
  namespace pt = pipe::en::VgtDiPrimType;
  // LINELIST_ADJ (10) to TRISTRIP_ADJ (13) are consecutive.
  static_assert(pt::kDiPtLinestripAdj == pt::kDiPtLinelistAdj + 1 && pt::kDiPtTrilistAdj == pt::kDiPtLinelistAdj + 2 &&
                pt::kDiPtTristripAdj == pt::kDiPtLinelistAdj + 3);
  return primitive_type - pt::kDiPtLinelistAdj < 4u;
}

bool draw_disables_instance_packing(bool query_active, uint32_t primitive_type, uint32_t instances, bool indirect) {
  return query_active & is_adjacency_primitive(primitive_type) & ((instances > 1) | indirect);
}

bool legacy_gs_cut_mode_needs_vgt_flush(bool from_legacy_gs, uint32_t from_cut_mode, bool to_legacy_gs, uint32_t to_cut_mode) {
  return from_legacy_gs & to_legacy_gs & (from_cut_mode != to_cut_mode);
}

Optional<uint64_t> cmask_image_allocation_bytes(uint64_t bytes, bool has_cmask, uint32_t cp_microcode_version, uint64_t fragment_bytes) {
  if (fragment_bytes == 0 || (fragment_bytes & (fragment_bytes - 1)) != 0) [[unlikely]] return {};
  if (!has_cmask || cp_microcode_version >= kCmaskImageSyncMicrocode) return bytes;
  const uint64_t mask = fragment_bytes - 1;
  if (bytes > UINT64_MAX - mask) [[unlikely]] return {};
  return (bytes + mask) & ~mask;
}

// --- conditional rendering and task / mesh dispatch

void emit_set_predication(AmdCorePm4Writer& w, const Predication& p, const CpFirmwareVersions& versions) {
  const uint32_t pred_op = static_cast<uint32_t>(p.op);
  const bool clear = p.op == PredicationOp::kClear;
  const bool bad_address = !clear && (p.address >= kAddressLimit || (p.address & 0xF) != 0);
  const bool no_bool32 = p.op == PredicationOp::kBool32 && !predication_32bit_supported(versions);
  if (pred_op > static_cast<uint32_t>(PredicationOp::kBool32) || bad_address || no_bool32 || (clear & p.continue_set)) [[unlikely]] {
    w.refuse();
    return;
  }
  const uint64_t address = clear ? 0 : p.address;
  const uint32_t control = uint32_t{p.draw_if_visible} << 8 | uint32_t{p.no_wait} << 12 | pred_op << 16 | uint32_t{p.continue_set} << 31;
  const uint32_t body[] = {control, lo32(address), hi32(address)};
  emit_type3(w, op::kSetPredication, body);
}

void emit_dispatch_taskmesh_gfx(AmdCorePm4Writer& w, const TaskMeshGfx& d) {
  if (!sh_offset_ok(d.xyz_dim_reg) || !sh_offset_ok(d.ring_entry_reg)) [[unlikely]] {
    w.refuse();
    return;
  }
  const uint32_t body[] = {d.xyz_dim_reg | d.ring_entry_reg << 16,
                           uint32_t{d.linear_dispatch} << 28 | uint32_t{d.mode1} << 29 | uint32_t{d.xyz_dim_enable} << 30 |
                               uint32_t{d.thread_trace_marker} << 31,
                           d.draw_initiator};
  emit_type3(w, kDispatchTaskmeshGfx, body);
}

void emit_dispatch_taskmesh_direct_ace(AmdCorePm4Writer& w, uint32_t x, uint32_t y, uint32_t z, const DispatchFlags& flags,
                                       uint32_t ring_entry_reg) {
  if (!sh_offset_ok(ring_entry_reg)) [[unlikely]] {
    w.refuse();
    return;
  }
  const uint32_t body[] = {x, y, z, dispatch_initiator(flags), ring_entry_reg};
  emit_type3(w, kDispatchTaskmeshDirectAce, body, true);
}

TaskMeshPlan taskmesh_indirect_plan(bool zero_count_safe, bool count_indirect, uint32_t count) {
  if (zero_count_safe) return TaskMeshPlan::kEmit;
  if (count_indirect) return TaskMeshPlan::kRefuse;
  return count == 0 ? TaskMeshPlan::kSkip : TaskMeshPlan::kEmit;
}

void emit_dispatch_taskmesh_indirect_multi_ace(AmdCorePm4Writer& w, const TaskMeshIndirectAce& d, bool zero_count_safe) {
  const bool bad_count_address = d.count_indirect && (d.count_address >= kAddressLimit || (d.count_address & 3) != 0);
  if (taskmesh_indirect_plan(zero_count_safe, d.count_indirect, d.count) != TaskMeshPlan::kEmit || d.data_address >= kAddressLimit ||
      (d.data_address & 3) != 0 || bad_count_address || !sh_offset_ok(d.ring_entry_reg) || !sh_offset_ok(d.dispatch_index_reg) ||
      !sh_offset_ok(d.xyz_dim_reg) || d.stride == 0 || (d.stride & 3) != 0) [[unlikely]] {
    w.refuse();
    return;
  }
  const uint64_t count_address = d.count_indirect ? d.count_address : 0;
  const uint32_t flags = uint32_t{d.thread_trace_marker} | uint32_t{d.count_indirect} << 1 | uint32_t{d.dispatch_index_enable} << 2 |
                         uint32_t{d.xyz_dim_enable} << 3 | d.dispatch_index_reg << 16;
  const uint32_t body[] = {lo32(d.data_address), hi32(d.data_address), d.ring_entry_reg,         flags, d.xyz_dim_reg, d.count,
                           lo32(count_address),  hi32(count_address),  d.stride, dispatch_initiator(d.flags)};
  emit_type3(w, kDispatchTaskmeshIndirectMultiAce, body, true);
}

}  // namespace hardware::amd_navi2x
