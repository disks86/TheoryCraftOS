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
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Jobs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Context.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

namespace {

using PC = PipeControlBits;

// The timestamp a job records at its start (step 1): the queue timestamp for a multi-queue context.
bool emit_copy_timestamp(Xe2CommandWriter& w, const Xe2JobContext& c) {
  const uint32_t reg = c.multi_queue ? reg::engine::kRingQueueTimestamp : reg::engine::kRingCtxTimestamp;
  if (!mi_store_register_mem(w, reg, c.pphwsp_ggtt + kPphwspJobTimestamp, true, true)) [[unlikely]] return false;
  // A virtual function stores it again into the image's context-timestamp slot, so the context timestamp is never below the job's.
  if (c.virtual_function) return mi_store_register_mem(w, reg, c.image_timestamp_ggtt, true, true);
  return true;
}

bool emit_store_ggtt(Xe2CommandWriter& w, uint32_t address, uint32_t value) {
  const uint32_t data[1] = {value};
  return mi_store_data_imm(w, address, ArrayView<const uint32_t>(data), true);
}

bool emit_user_interrupt(Xe2CommandWriter& w) {
  return mi_user_interrupt(w) && mi_arb_on_off(w, true) && mi_arb_check(w);
}

bool emit_user_fence(Xe2CommandWriter& w, const Xe2Job& job) {
  const uint32_t data[2] = {static_cast<uint32_t>(job.fence_value), static_cast<uint32_t>(job.fence_value >> 32)};
  return mi_store_data_imm(w, job.fence_address, ArrayView<const uint32_t>(data), false, true);
}

// The flags a context's engine may not use (10.6): a GT without a render engine drops the 3D-architecture flags, a compute engine the
// 3D-engine flags.
uint32_t masked_flags(const Xe2JobContext& c) {
  if (!c.gt_has_render) return kPipeControl3dArchFlags;
  if (c.engine_class == EngineClass::Compute) return kPipeControl3dEngineFlags;
  return 0;
}

bool emit_render_compute(Xe2CommandWriter& w, const Xe2JobContext& c, const Xe2Job& job) {
  if (!emit_copy_timestamp(w, c)) [[unlikely]] return false;
  if (!mi_arb_check_pre_parser(w, true)) [[unlikely]] return false;
  // Step 3: the invalidating PIPE_CONTROL with its post-sync write to the status page's scratch qword (store data index).
  PipeControl inv;
  inv.dw1_flags = PC::kCommandCacheInvalidate | PC::kInstructionCacheInvalidate | PC::kTextureCacheInvalidate |
                  PC::kVfCacheInvalidate | PC::kConstantCacheInvalidate | PC::kStateCacheInvalidate | PC::kStoreDataIndex;
  if (job.invalidate_tlb) inv.dw1_flags |= PC::kTlbInvalidate;
  if (c.multi_queue) {
    inv.dw0_flags |= PC::kQueueDrainMode;
  } else {
    inv.dw1_flags |= PC::kCsStall;
  }
  inv.dw1_flags &= ~masked_flags(c);
  if ((inv.dw1_flags & PC::kVfCacheInvalidate) != 0) inv.dw0_flags |= PC::kL3ReadOnlyInvalidate;
  inv.post_sync = PostSync::WriteImmediate;
  inv.address = kPphwspFlushScratch;
  if (!pipe_control(w, inv)) [[unlikely]] return false;
  if (!mi_arb_check_pre_parser(w, false)) [[unlikely]] return false;
  if (!emit_store_ggtt(w, c.seqno_ggtt + kSeqnoStarted, job.seqno)) [[unlikely]] return false;
  if (!mi_batch_buffer_start(w, job.batch_address, job.batch_ppgtt)) [[unlikely]] return false;
  if (!mi_arb_on_off(w, false)) [[unlikely]] return false;   // fence signalling is not preempted
  // Step 8: the flushing PIPE_CONTROL.
  PipeControl flush;
  flush.dw0_flags = PC::kHdcPipelineFlush | PC::kUntypedDataPortFlush;
  flush.dw1_flags = PC::kTileCacheFlush | PC::kRenderTargetCacheFlush | PC::kDepthCacheFlush | PC::kForceDeviceCoherency |
                    PC::kFlushEnable;
  flush.dw1_flags &= ~masked_flags(c);
  if (c.multi_queue) {
    flush.dw0_flags |= PC::kQueueDrainMode;
  } else {
    flush.dw1_flags |= PC::kCsStall;
  }
  if (!pipe_control(w, flush)) [[unlikely]] return false;
  if (job.user_fence && !emit_user_fence(w, job)) [[unlikely]] return false;
  // Step 10: the completed sequence number.
  PipeControl done;
  done.dw1_flags = PC::kAddressGgtt;
  if (c.gt_has_render) done.dw1_flags |= PC::kFlushEnable;
  if (c.multi_queue) {
    done.dw0_flags |= PC::kQueueDrainMode;
  } else {
    done.dw1_flags |= PC::kCsStall;
  }
  done.post_sync = PostSync::WriteImmediate;
  done.address = c.seqno_ggtt + kSeqnoCompleted;
  done.data = job.seqno;
  if (!pipe_control(w, done)) [[unlikely]] return false;
  return emit_user_interrupt(w);
}

// Video decode and enhancement (`video`), copy and GSC engines (10.6).
bool emit_simple(Xe2CommandWriter& w, const Xe2JobContext& c, const Xe2Job& job, bool video) {
  if (!emit_copy_timestamp(w, c)) [[unlikely]] return false;
  const bool around_flush_only = !video;   // copy and GSC: pre-parser off only around the invalidating flush
  if (!around_flush_only || job.invalidate_tlb) {
    if (!mi_arb_check_pre_parser(w, true)) [[unlikely]] return false;
  }
  if (job.invalidate_tlb) {
    if (!mi_flush_dw(w, kFlushDwInvalidateTlb | kFlushDwPostSyncImmediate, c.seqno_ggtt + kSeqnoStarted, true, job.seqno)) [[unlikely]] {
      return false;
    }
  }
  if (!around_flush_only || job.invalidate_tlb) {
    if (!mi_arb_check_pre_parser(w, false)) [[unlikely]] return false;
  }
  if (!job.invalidate_tlb && !emit_store_ggtt(w, c.seqno_ggtt + kSeqnoStarted, job.seqno)) [[unlikely]] return false;
  if (!mi_batch_buffer_start(w, job.batch_address, job.batch_ppgtt)) [[unlikely]] return false;
  if (!mi_arb_on_off(w, false)) [[unlikely]] return false;
  if (job.user_fence) {
    if (!mi_flush_dw(w, 0) || !emit_user_fence(w, job)) [[unlikely]] return false;
  }
  if (!mi_flush_dw(w, kFlushDwPostSyncImmediate, c.seqno_ggtt + kSeqnoCompleted, true, job.seqno)) [[unlikely]] return false;
  return emit_user_interrupt(w);
}

bool context_ok(const Xe2JobContext& c) {
  return (c.seqno_ggtt & 7u) == 0 && (c.pphwsp_ggtt & (kContextPageBytes - 1)) == 0 && (c.context_ggtt & 3u) == 0;
}

// --- 14019789679: the 3D state packets kept in the default render image, in the order the context saves them. The opcodes and the
// fixed lengths come from the Commands companion; the vertex-element count is the context's (see the status file).
struct StatePacket {
  uint32_t dw0;
  uint32_t dwords;
};
namespace x = cmd::xe2;
constexpr uint32_t kVertexElementsDwords = 1 + 2 * 34;
constexpr StatePacket kSvgState[] = {
    {x::pkt_3dstate_constant_vs::kDw0, x::pkt_3dstate_constant_vs::kLength},
    {x::pkt_3dstate_constant_hs::kDw0, x::pkt_3dstate_constant_hs::kLength},
    {x::pkt_3dstate_constant_ds::kDw0, x::pkt_3dstate_constant_ds::kLength},
    {x::pkt_3dstate_constant_gs::kDw0, x::pkt_3dstate_constant_gs::kLength},
    {x::pkt_3dstate_vertex_elements::kDw0, kVertexElementsDwords},
    {x::pkt_3dstate_vf_component_packing::kDw0, x::pkt_3dstate_vf_component_packing::kLength},
    {x::pkt_3dstate_vf_sgvs::kDw0, x::pkt_3dstate_vf_sgvs::kLength},
    {x::pkt_3dstate_vf_sgvs_2::kDw0, x::pkt_3dstate_vf_sgvs_2::kLength},
    {x::pkt_3dstate_vs::kDw0, x::pkt_3dstate_vs::kLength},
    {x::pkt_3dstate_binding_table_pointers_vs::kDw0, x::pkt_3dstate_binding_table_pointers_vs::kLength},
    {x::pkt_3dstate_sampler_state_pointers_vs::kDw0, x::pkt_3dstate_sampler_state_pointers_vs::kLength},
    {x::pkt_3dstate_urb_alloc_vs::kDw0, x::pkt_3dstate_urb_alloc_vs::kLength},
    {x::pkt_3dstate_streamout::kDw0, x::pkt_3dstate_streamout::kLength},
    {x::pkt_3dstate_so_buffer_index_0::kDw0, x::pkt_3dstate_so_buffer_index_0::kLength},
    {x::pkt_3dstate_so_buffer_index_1::kDw0, x::pkt_3dstate_so_buffer_index_1::kLength},
    {x::pkt_3dstate_so_buffer_index_2::kDw0, x::pkt_3dstate_so_buffer_index_2::kLength},
    {x::pkt_3dstate_so_buffer_index_3::kDw0, x::pkt_3dstate_so_buffer_index_3::kLength},
    {x::pkt_3dstate_clip::kDw0, x::pkt_3dstate_clip::kLength},
    {x::pkt_3dstate_primitive_replication::kDw0, x::pkt_3dstate_primitive_replication::kLength},
    {x::pkt_3dstate_clip_mesh::kDw0, x::pkt_3dstate_clip_mesh::kLength},
    {x::pkt_3dstate_sf::kDw0, x::pkt_3dstate_sf::kLength},
    {x::pkt_3dstate_scissor_state_pointers::kDw0, x::pkt_3dstate_scissor_state_pointers::kLength},
    {x::pkt_3dstate_viewport_state_pointers_sf_clip::kDw0, x::pkt_3dstate_viewport_state_pointers_sf_clip::kLength},
    {x::pkt_3dstate_raster::kDw0, x::pkt_3dstate_raster::kLength},
    {x::pkt_3dstate_tbimr_tile_pass_info::kDw0, x::pkt_3dstate_tbimr_tile_pass_info::kLength},
    {x::pkt_3dstate_wm_hz_op::kDw0, x::pkt_3dstate_wm_hz_op::kLength},
    {x::pkt_3dstate_multisample::kDw0, x::pkt_3dstate_multisample::kLength},
    {x::pkt_3dstate_hs::kDw0, x::pkt_3dstate_hs::kLength},
    {x::pkt_3dstate_binding_table_pointers_hs::kDw0, x::pkt_3dstate_binding_table_pointers_hs::kLength},
    {x::pkt_3dstate_sampler_state_pointers_hs::kDw0, x::pkt_3dstate_sampler_state_pointers_hs::kLength},
    {x::pkt_3dstate_urb_alloc_hs::kDw0, x::pkt_3dstate_urb_alloc_hs::kLength},
    {x::pkt_3dstate_task_control::kDw0, x::pkt_3dstate_task_control::kLength},
    {x::pkt_3dstate_task_shader::kDw0, x::pkt_3dstate_task_shader::kLength},
    {x::pkt_3dstate_task_shader_data::kDw0, x::pkt_3dstate_task_shader_data::kLength},
    {x::pkt_3dstate_urb_alloc_task::kDw0, x::pkt_3dstate_urb_alloc_task::kLength},
    {x::pkt_3dstate_te::kDw0, x::pkt_3dstate_te::kLength},
    {x::pkt_3dstate_task_redistrib::kDw0, x::pkt_3dstate_task_redistrib::kLength},
    {x::pkt_3dstate_ds::kDw0, x::pkt_3dstate_ds::kLength},
    {x::pkt_3dstate_binding_table_pointers_ds::kDw0, x::pkt_3dstate_binding_table_pointers_ds::kLength},
    {x::pkt_3dstate_sampler_state_pointers_ds::kDw0, x::pkt_3dstate_sampler_state_pointers_ds::kLength},
    {x::pkt_3dstate_urb_alloc_ds::kDw0, x::pkt_3dstate_urb_alloc_ds::kLength},
    {x::pkt_3dstate_gs::kDw0, x::pkt_3dstate_gs::kLength},
    {x::pkt_3dstate_binding_table_pointers_gs::kDw0, x::pkt_3dstate_binding_table_pointers_gs::kLength},
    {x::pkt_3dstate_sampler_state_pointers_gs::kDw0, x::pkt_3dstate_sampler_state_pointers_gs::kLength},
    {x::pkt_3dstate_urb_alloc_gs::kDw0, x::pkt_3dstate_urb_alloc_gs::kLength},
    {x::pkt_3dstate_mesh_control::kDw0, x::pkt_3dstate_mesh_control::kLength},
    {x::pkt_3dstate_mesh_shader_data::kDw0, x::pkt_3dstate_mesh_shader_data::kLength},
    {x::pkt_3dstate_urb_alloc_mesh::kDw0, x::pkt_3dstate_urb_alloc_mesh::kLength},
    {x::pkt_3dstate_mesh_shader::kDw0, x::pkt_3dstate_mesh_shader::kLength},
    {x::pkt_3dstate_drawing_rectangle::kDw0, x::pkt_3dstate_drawing_rectangle::kLength},
};
static_assert(x::pkt_3dstate_drawing_rectangle_fast::kLength == x::pkt_3dstate_drawing_rectangle::kLength,
              "the fast drawing rectangle replaces the legacy one in place");

constexpr uint32_t kCsGprBase = 0x600;   // general register n at engine base + 0x600 + 8n (10.1)
constexpr uint32_t kCsMmioGroupInstanceSelect = 0xCC;

}  // namespace

bool emit_fake_watchdog(Xe2CommandWriter& w, uint32_t context_ggtt) {
  const uint32_t start[4] = {reg::engine::kPrCtrThrsh, 2, reg::engine::kPrCtrCtrl, reg::kCtrStart};
  if (!mi_load_register_imm(w, ArrayView<const uint32_t>(start), kMiLriEngineRelative)) [[unlikely]] return false;
  if (!mi_semaphore_wait(w, context_ggtt, 0xDEAD, SemaphoreCompare::Equal, true, true)) [[unlikely]] return false;
  const uint32_t stop[2] = {reg::engine::kPrCtrCtrl, reg::kCtrStop};
  return mi_load_register_imm(w, ArrayView<const uint32_t>(stop), kMiLriEngineRelative);
}

bool emit_job(Xe2CommandWriter& w, const Xe2JobContext& c, const Xe2Job& job) {
  if (!context_ok(c) || (job.user_fence && (job.fence_address & 7u) != 0)) [[unlikely]] return w.refuse();
  if (job.force_reset && !emit_fake_watchdog(w, c.context_ggtt)) [[unlikely]] return false;
  switch (c.engine_class) {
    case EngineClass::Render:
    case EngineClass::Compute:
      return emit_render_compute(w, c, job);
    case EngineClass::Video:
    case EngineClass::VideoEnhance:
      return emit_simple(w, c, job, true);
    case EngineClass::Copy:
    case EngineClass::Other:
      return emit_simple(w, c, job, false);
  }
  return w.refuse();
}

bool emit_parallel_job(Xe2CommandWriter& w, const Xe2JobContext& c, const Xe2Job& job, const Xe2ParallelSlot& slot) {
  const bool video = c.engine_class == EngineClass::Video || c.engine_class == EngineClass::VideoEnhance;
  const bool bad = !video || slot.width < 2 || slot.width > kParallelMaxWidth || slot.index >= slot.width ||
                   (slot.scratch_ggtt & (kParallelJoinStride - 1)) != 0 || !context_ok(c) ||
                   (job.user_fence && (job.fence_address & 7u) != 0) ||
                   slot.scratch_ggtt > 0xFFFFFFFFu - (kParallelJoinOffset + kParallelMaxWidth * kParallelJoinStride);
  if (bad) [[unlikely]] return w.refuse();
  if (job.force_reset && !emit_fake_watchdog(w, c.context_ggtt)) [[unlikely]] return false;
  const uint32_t number = job.seqno;
  const uint32_t go = slot.scratch_ggtt + kParallelGoOffset;
  if (!emit_copy_timestamp(w, c)) [[unlikely]] return false;
  if (!mi_arb_check_pre_parser(w, true)) [[unlikely]] return false;

  if (slot.index != 0) {
    // A child: the TLB flush writes the status page's scratch qword (it has no sequence numbers of its own).
    if (job.invalidate_tlb &&
        !mi_flush_dw(w, kFlushDwInvalidateTlb | kFlushDwPostSyncImmediate, c.pphwsp_ggtt + kPphwspFlushScratch, true, 0)) [[unlikely]] {
      return false;
    }
    if (!mi_arb_check_pre_parser(w, false)) [[unlikely]] return false;
    if (!emit_store_ggtt(w, parallel_join_ggtt(slot.scratch_ggtt, slot.index), number)) [[unlikely]] return false;
    if (!mi_semaphore_wait(w, go, number, SemaphoreCompare::Equal, true, true)) [[unlikely]] return false;
    if (!mi_batch_buffer_start(w, job.batch_address, job.batch_ppgtt)) [[unlikely]] return false;
    if (!mi_arb_on_off(w, false)) [[unlikely]] return false;
    if (!mi_flush_dw(w, kFlushDwPostSyncImmediate, parallel_done_ggtt(slot.scratch_ggtt, slot.index), true, number)) [[unlikely]] return false;
    return mi_arb_on_off(w, true) && mi_arb_check(w);
  }

  // The parent.
  if (job.invalidate_tlb) {
    if (!mi_flush_dw(w, kFlushDwInvalidateTlb | kFlushDwPostSyncImmediate, c.seqno_ggtt + kSeqnoStarted, true, job.seqno)) [[unlikely]] {
      return false;
    }
  }
  if (!mi_arb_check_pre_parser(w, false)) [[unlikely]] return false;
  if (!job.invalidate_tlb && !emit_store_ggtt(w, c.seqno_ggtt + kSeqnoStarted, job.seqno)) [[unlikely]] return false;
  for (uint32_t i = 1; i < slot.width; ++i) {
    if (!mi_semaphore_wait(w, parallel_join_ggtt(slot.scratch_ggtt, i), number, SemaphoreCompare::Equal, true, true)) [[unlikely]] return false;
  }
  if (!emit_store_ggtt(w, go, number)) [[unlikely]] return false;
  if (!mi_batch_buffer_start(w, job.batch_address, job.batch_ppgtt)) [[unlikely]] return false;
  if (!mi_arb_on_off(w, false)) [[unlikely]] return false;
  for (uint32_t i = 1; i < slot.width; ++i) {
    if (!mi_semaphore_wait(w, parallel_done_ggtt(slot.scratch_ggtt, i), number, SemaphoreCompare::Equal, true, true)) [[unlikely]] return false;
  }
  if (job.user_fence) {
    if (!mi_flush_dw(w, 0) || !emit_user_fence(w, job)) [[unlikely]] return false;
  }
  if (!mi_flush_dw(w, kFlushDwPostSyncImmediate, c.seqno_ggtt + kSeqnoCompleted, true, job.seqno)) [[unlikely]] return false;
  return emit_user_interrupt(w);
}

bool emit_migration_job(Xe2CommandWriter& w, const Xe2JobContext& c, const Xe2MigrationJob& job) {
  if (!context_ok(c) || c.engine_class != EngineClass::Copy || (job.final_flush_flags & ~kFlushDwFlags) != 0) [[unlikely]] {
    return w.refuse();
  }
  if (!emit_copy_timestamp(w, c)) [[unlikely]] return false;
  if (!emit_store_ggtt(w, c.seqno_ggtt + kSeqnoStarted, job.seqno)) [[unlikely]] return false;
  if (!mi_arb_on_off(w, false)) [[unlikely]] return false;   // enabled again with the user interrupt
  if (!mi_batch_buffer_start(w, job.update_batch, job.update_batch_ppgtt)) [[unlikely]] return false;
  if (!mi_arb_check_pre_parser(w, true)) [[unlikely]] return false;
  if (!mi_flush_dw(w, kFlushDwInvalidateTlb | kFlushDwPostSyncImmediate, c.seqno_ggtt + kSeqnoStarted, true, job.seqno)) [[unlikely]] {
    return false;
  }
  if (!mi_arb_check_pre_parser(w, false)) [[unlikely]] return false;
  if (!mi_batch_buffer_start(w, job.copy_batch, true)) [[unlikely]] return false;
  const uint32_t flags = (job.final_flush_flags & ~kFlushDwStoreIndex) | kFlushDwPostSyncImmediate;
  if (!mi_flush_dw(w, flags, c.seqno_ggtt + kSeqnoCompleted, true, job.seqno)) [[unlikely]] return false;
  return emit_user_interrupt(w);
}

uint32_t explicit_3d_state_dwords() {
  uint32_t total = 0;
  for (const StatePacket& p : kSvgState) total += p.dwords;
  return total;
}

bool emit_explicit_3d_state(Xe2CommandWriter& w, uint16_t graphics_version) {
  if (explicit_3d_state_dwords() > w.space()) [[unlikely]] return w.refuse();
  for (const StatePacket& p : kSvgState) {
    uint32_t dw0 = p.dw0;
    if (graphics_version >= 2000 && dw0 == x::pkt_3dstate_drawing_rectangle::kDw0) dw0 = x::pkt_3dstate_drawing_rectangle_fast::kDw0;
    ArrayView<uint32_t> out = w.take(p.dwords);
    if (out.size() != p.dwords) [[unlikely]] return false;
    out[0] = dw0 | (p.dwords - 2);
    for (uint32_t& d : out.dropped(1)) d = 0;
  }
  return true;
}

bool emit_default_image_job(Xe2CommandWriter& w, EngineId id, Gt gt, const Xe2RegisterList& list, const IntelXe2Steering& steering,
                            bool explicit_3d_state, uint16_t graphics_version) {
  if (static_cast<uint32_t>(id) >= kEngineCount || engine(id).gt != gt) [[unlikely]] return w.refuse();
  const uint32_t base = engine(id).base;
  // Every masked or wholly replaced register in MI_LOAD_REGISTER_IMMs of at most 127 registers.
  constexpr uint32_t kMaxPairs = 127;
  uint32_t pairs[2 * kMaxPairs];
  uint32_t n = 0;
  auto flush_pairs = [&]() -> bool {
    if (n == 0) return true;
    const bool ok = mi_load_register_imm(w, ArrayView<const uint32_t>(pairs, 2u * n));
    n = 0;
    return ok;
  };
  for (const Xe2SavedRegister& e : list.entries()) {
    const bool masked = (e.flags & kSaveMasked) != 0;
    if (!masked && e.clear != ~uint32_t{0}) continue;
    pairs[2 * n] = e.offset;
    pairs[2 * n + 1] = masked ? Xe2RegisterList::masked_value(e) : e.set;
    if (++n == kMaxPairs && !flush_pairs()) [[unlikely]] return false;
  }
  if (!flush_pairs()) [[unlikely]] return false;

  // Read-modify-write of the others through the general registers 0 to 2.
  bool any_rmw = false, any_mcr = false;
  for (const Xe2SavedRegister& e : list.entries()) {
    if ((e.flags & kSaveMasked) != 0 || e.clear == ~uint32_t{0}) continue;
    any_rmw = true;
    const bool mcr = (e.flags & kSaveMcr) != 0 || steering.replicated(gt, e.offset);
    if (mcr) {
      any_mcr = true;
      const uint32_t select[2] = {base + kCsMmioGroupInstanceSelect, cs_group_instance_select(steering.read_target(gt, e.offset))};
      if (!mi_load_register_imm(w, ArrayView<const uint32_t>(select))) [[unlikely]] return false;
    }
    if (!mi_load_register_reg(w, e.offset, kCsGprBase, false, true)) [[unlikely]] return false;
    const uint32_t operands[4] = {kCsGprBase + 8, e.clear, kCsGprBase + 16, e.set};
    if (!mi_load_register_imm(w, ArrayView<const uint32_t>(operands), kMiLriEngineRelative)) [[unlikely]] return false;
    const uint32_t alu_ops[8] = {
        alu(AluOp::Load, kAluSrcA, alu_gpr(0)), alu(AluOp::LoadInv, kAluSrcB, alu_gpr(1)), alu(AluOp::And),
        alu(AluOp::Store, alu_gpr(0), kAluAccu), alu(AluOp::Load, kAluSrcA, alu_gpr(0)), alu(AluOp::Load, kAluSrcB, alu_gpr(2)),
        alu(AluOp::Or), alu(AluOp::Store, alu_gpr(0), kAluAccu),
    };
    if (!mi_math(w, ArrayView<const uint32_t>(alu_ops))) [[unlikely]] return false;
    if (!mi_load_register_reg(w, kCsGprBase, e.offset, true, false)) [[unlikely]] return false;
  }
  if (any_rmw) {
    const uint32_t clear[6] = {kCsGprBase, 0, kCsGprBase + 8, 0, kCsGprBase + 16, 0};
    if (!mi_load_register_imm(w, ArrayView<const uint32_t>(clear), kMiLriEngineRelative)) [[unlikely]] return false;
    if (any_mcr) {
      const uint32_t reset[2] = {base + kCsMmioGroupInstanceSelect, 0};
      if (!mi_load_register_imm(w, ArrayView<const uint32_t>(reset))) [[unlikely]] return false;
    }
  }
  if (explicit_3d_state && engine(id).engine_class == EngineClass::Render) {
    if (!emit_explicit_3d_state(w, graphics_version)) [[unlikely]] return false;
  }
  return mi_batch_buffer_end(w);
}

}  // namespace hardware::intel_xe2
