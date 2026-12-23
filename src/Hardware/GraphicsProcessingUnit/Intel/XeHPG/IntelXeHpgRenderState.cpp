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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgRenderState.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgAuxTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgCommandBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgMocs.hpp"

namespace hardware::intel_xehpg {

using intel_mem::EngineClass;
using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

constexpr uint64_t kAddressLimit48 = uint64_t{1} << 48;

// A 48-bit canonical address: bits 63:47 all equal.
constexpr bool canonical48(uint64_t address) {
  const uint64_t top = address >> 47;
  return top == 0 || top == (uint64_t{1} << 17) - 1;
}

template <uint32_t N>
XeHpgStatus emit_packet(const XeHpgPacket<N>& p, IntelMemCommandWriter& w) {
  if (!p.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!p.emit(w)) [[unlikely]] return XeHpgStatus::NoSpace;
  return XeHpgStatus::Ok;
}

bool has_systolic(const XeHpgIdentity& identity) {
  return identity.dg2_class() || identity.group() == Group::ArlH;
}

// One heap of STATE_BASE_ADDRESS: modify enable, MOCS and the base (and the size where the heap has one).
bool set_heap(XeHpgPacket<cmd::state_base_address::kDwords>& p, Field enable, Field mocs, Field base, const XeHpgHeap& heap) {
  if (!canonical48(heap.address) || heap.mocs_index > 63) [[unlikely]] return false;
  return p.flag(enable, true) && p.set(mocs, mocs_field(heap.mocs_index)) && p.set(base, heap.address);
}
bool set_size(XeHpgPacket<cmd::state_base_address::kDwords>& p, Field enable, Field size, uint32_t pages) {
  return p.flag(enable, true) && p.set(size, pages);
}

XeHpgStatus emit_pipe_control(IntelMemCommandWriter& w, uint32_t dword0_bits, uint32_t dword1_bits) {
  XeHpgPacket<cmd::pipe_control::kDwords> p(cmd::pipe_control::kHeader | dword0_bits);
  p.fields().dwords()[1] = dword1_bits;
  return emit_packet(p, w);
}

constexpr uint32_t bit_of(Field f) { return 1u << f.lo; }

XeHpgStatus lri(const XeHpgIdentity& identity, IntelMemCommandWriter& w, ArrayView<const intel_mem::RegisterWrite> writes) {
  const intel_mem::IntelMemCommands mi(identity.graphics_version);
  const MemStatus s = mi.load_register_imm(w, writes);
  if (s != MemStatus::Ok) [[unlikely]] return from_mem_status(s);
  return XeHpgStatus::Ok;
}

// 3DSTATE_SAMPLE_PATTERN with the standard 1x, 2x, 4x and 8x positions (Gen8Broadwell.md 11.2, the positions Gen12XeLP.md calls
// standard), as unsigned 0.4 fixed point: x then y for each sample. 16x is left zero (no document gives its positions).
struct SamplePosition {
  uint8_t x, y;
};
constexpr SamplePosition k1x[] = {{8, 8}};
constexpr SamplePosition k2x[] = {{12, 12}, {4, 4}};
constexpr SamplePosition k4x[] = {{6, 2}, {14, 6}, {2, 10}, {10, 14}};
constexpr SamplePosition k8x[] = {{9, 5}, {7, 11}, {13, 9}, {5, 3}, {3, 13}, {1, 7}, {11, 15}, {15, 1}};

XeHpgStatus emit_sample_pattern(IntelMemCommandWriter& w) {
  namespace sp = cmd::c3dstate_sample_pattern;
  XeHpgPacket<sp::kDwords> p(sp::kHeader);
  p.set(sp::k1xSample0XOffset, k1x[0].x);
  p.set(sp::k1xSample0YOffset, k1x[0].y);
  p.set(sp::k2xSample0XOffset, k2x[0].x);
  p.set(sp::k2xSample0YOffset, k2x[0].y);
  p.set(sp::k2xSample1XOffset, k2x[1].x);
  p.set(sp::k2xSample1YOffset, k2x[1].y);
  const Field x4[] = {sp::k4xSample0XOffset, sp::k4xSample1XOffset, sp::k4xSample2XOffset, sp::k4xSample3XOffset};
  const Field y4[] = {sp::k4xSample0YOffset, sp::k4xSample1YOffset, sp::k4xSample2YOffset, sp::k4xSample3YOffset};
  for (uint32_t i = 0; i < 4; ++i) {
    p.set(x4[i], k4x[i].x);
    p.set(y4[i], k4x[i].y);
  }
  const Field x8[] = {sp::k8xSample0XOffset, sp::k8xSample1XOffset, sp::k8xSample2XOffset, sp::k8xSample3XOffset,
                      sp::k8xSample4XOffset, sp::k8xSample5XOffset, sp::k8xSample6XOffset, sp::k8xSample7XOffset};
  const Field y8[] = {sp::k8xSample0YOffset, sp::k8xSample1YOffset, sp::k8xSample2YOffset, sp::k8xSample3YOffset,
                      sp::k8xSample4YOffset, sp::k8xSample5YOffset, sp::k8xSample6YOffset, sp::k8xSample7YOffset};
  for (uint32_t i = 0; i < 8; ++i) {
    p.set(x8[i], k8x[i].x);
    p.set(y8[i], k8x[i].y);
  }
  return emit_packet(p, w);
}

template <uint32_t N>
XeHpgStatus emit_zero(IntelMemCommandWriter& w, uint32_t header) {
  const XeHpgPacket<N> p(header);
  return emit_packet(p, w);
}

XeHpgStatus emit_state_compute_mode(const XeHpgIdentity& identity, IntelMemCommandWriter& w) {
  namespace scm = cmd::state_compute_mode;
  XeHpgPacket<scm::kDwords> p(scm::kHeader);
  p.set(scm::kPixelAsyncComputeThreadLimit, 0);   // disabled
  p.set(scm::kPixelAsyncComputeThreadLimitMask, 7);
  p.set(scm::kZPassAsyncComputeThreadLimit, 0);   // max 60
  p.set(scm::kZPassAsyncComputeThreadLimitMask, 7);
  if (identity.mtl_class()) {
    p.set(scm::kZAsyncThrottleSettings, 0);        // defer to the pixel async compute thread limit
    p.set(scm::kZAsyncThrottleSettingsMask, 3);
  }
  return emit_packet(p, w);
}

XeHpgStatus emit_pipeline_select_only(IntelMemCommandWriter& w, XeHpgPipeline pipeline, bool systolic) {
  namespace ps = cmd::pipeline_select;
  XeHpgPacket<ps::kDwords> p(ps::kHeader);
  p.set(ps::kPipelineSelection, static_cast<uint32_t>(pipeline));
  p.flag(ps::kMediaSamplerDopClockGateEnable, true);
  p.flag(ps::kSystolicModeEnable, systolic);
  // The mask bits (15:8) enable the writes of bits 7:0: the selection (1:0), DOP clock gating (4) and systolic mode (7).
  p.set(ps::kMaskBits, 0x03u | (1u << ps::kMediaSamplerDopClockGateEnable.lo) | (1u << ps::kSystolicModeEnable.lo));
  return emit_packet(p, w);
}

XeHpgStatus emit_aux_base(const XeHpgIdentity& identity, IntelMemCommandWriter& w, EngineClass engine_class, uint64_t root) {
  if (!identity.mtl_class()) return XeHpgStatus::Ok;   // flat CCS on DG2 / ATS-M: no aux table
  if (root == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  return emit_aux_context_setup(identity, w, engine_class, root);
}

XeHpgStatus batch_end(const XeHpgIdentity& identity, IntelMemCommandWriter& w) {
  const intel_mem::IntelMemCommands mi(identity.graphics_version);
  const MemStatus s = mi.batch_buffer_end(w);
  if (s != MemStatus::Ok) [[unlikely]] return from_mem_status(s);
  return XeHpgStatus::Ok;
}

XeHpgStatus render_batch(const XeHpgIdentity& identity, IntelMemCommandWriter& w, const XeHpgContextInit& init, uint32_t engine_base_offset) {
  const XeHpgInitRegisters regs = init_register_values();
  XeHpgStatus s = emit_pipeline_select_only(w, XeHpgPipeline::ThreeD, false);
  // Step 2: the non-pipelined 3D state with defined values.
  if (s == XeHpgStatus::Ok) s = emit_zero<cmd::c3dstate_aa_line_parameters::kDwords>(w, cmd::c3dstate_aa_line_parameters::kHeader);
  if (s == XeHpgStatus::Ok) {
    namespace dr = cmd::c3dstate_drawing_rectangle;
    XeHpgPacket<dr::kDwords> p(dr::kHeader);
    p.set(dr::kClippedDrawingRectangleXMax, 65535);
    p.set(dr::kClippedDrawingRectangleYMax, 65535);
    s = emit_packet(p, w);
  }
  if (s == XeHpgStatus::Ok) s = emit_zero<cmd::c3dstate_wm_chromakey::kDwords>(w, cmd::c3dstate_wm_chromakey::kHeader);
  if (s == XeHpgStatus::Ok) {
    namespace ra = cmd::c3dstate_raster;
    XeHpgPacket<ra::kDwords> p(ra::kHeader);
    p.set(ra::kApiMode, 2);   // DX10.1+
    s = emit_packet(p, w);
  }
  if (s == XeHpgStatus::Ok) s = emit_zero<cmd::c3dstate_multisample::kDwords>(w, cmd::c3dstate_multisample::kHeader);
  if (s == XeHpgStatus::Ok) s = emit_zero<cmd::c3dstate_wm_hz_op::kDwords>(w, cmd::c3dstate_wm_hz_op::kHeader);
  if (s == XeHpgStatus::Ok) s = emit_sample_pattern(w);
  // Step 3: the registers.
  if (s == XeHpgStatus::Ok) {
    const intel_mem::RegisterWrite writes[6] = {
        {engine_base_offset + 0x580u, regs.cs_chicken1},
        {rg::ff_mode2::kOffset, regs.ff_mode2},
        {rg::chicken_raster_1::kOffset, regs.chicken_raster1},
        {rg::chicken_raster_2::kOffset, regs.chicken_raster2},
        {rg::l3sqcreg5::kOffset, regs.l3sqcreg5},
        {rg::common_slice_chicken3::kOffset, regs.common_slice_chicken3},
    };
    s = lri(identity, w, ArrayView<const intel_mem::RegisterWrite>(writes, init.shared_border_colors ? 6u : 5u));
  }
  if (s == XeHpgStatus::Ok) s = emit_aux_base(identity, w, EngineClass::Render, init.aux_table_root);
  // Step 4: STATE_BASE_ADDRESS with its flushes. Step 5: 3DSTATE_BTD.
  if (s == XeHpgStatus::Ok) s = emit_state_base_address(identity, w, init.state_base);
  if (s == XeHpgStatus::Ok && init.ray_tracing) s = emit_btd_state(w, init.btd);
  // Step 6: the five binding table pointers. Step 7: a null coarse-pixel control surface.
  if (s == XeHpgStatus::Ok) s = emit_zero<2>(w, cmd::c3dstate_binding_table_pointers_vs::kHeader);
  if (s == XeHpgStatus::Ok) s = emit_zero<2>(w, cmd::c3dstate_binding_table_pointers_hs::kHeader);
  if (s == XeHpgStatus::Ok) s = emit_zero<2>(w, cmd::c3dstate_binding_table_pointers_ds::kHeader);
  if (s == XeHpgStatus::Ok) s = emit_zero<2>(w, cmd::c3dstate_binding_table_pointers_gs::kHeader);
  if (s == XeHpgStatus::Ok) s = emit_zero<2>(w, cmd::c3dstate_binding_table_pointers_ps::kHeader);
  if (s == XeHpgStatus::Ok) {
    namespace cp = cmd::c3dstate_cpsize_control_buffer;
    XeHpgPacket<cp::kDwords> p(cp::kHeader);
    p.set(cp::kSurfaceType, 7);   // SURFTYPE_NULL
    s = emit_packet(p, w);
  }
  // Steps 8 to 10.
  if (s == XeHpgStatus::Ok) s = emit_state_compute_mode(identity, w);
  if (s == XeHpgStatus::Ok) s = emit_zero<cmd::c3dstate_mesh_control::kDwords>(w, cmd::c3dstate_mesh_control::kHeader);
  if (s == XeHpgStatus::Ok) s = emit_zero<cmd::c3dstate_task_control::kDwords>(w, cmd::c3dstate_task_control::kHeader);
  if (s == XeHpgStatus::Ok) {
    XeHpgCfeState cfe;
    cfe.maximum_threads = kComputeThreadsPerDss * init.dss_count;
    cfe.scratch_surface_offset = init.cfe_scratch_surface_offset;
    s = emit_cfe_state(w, cfe);
  }
  // Step 11: 3DSTATE_3D_MODE where a bit is needed: Arrow Lake H, RCC RHWO optimization disabled (Wa_14024015672; user space toggles it
  // by its MSAA use, the context starts with it disabled).
  if (s == XeHpgStatus::Ok && identity.group() == Group::ArlH) {
    namespace m3 = cmd::c3dstate_3d_mode;
    XeHpgPacket<m3::kDwords> p(m3::kHeader);
    p.flag(m3::kRccRhwoOptimizationDisable, true);
    p.flag(m3::kRccRhwoOptimizationDisableMask, true);
    s = emit_packet(p, w);
  }
  return s;
}

XeHpgStatus compute_batch(const XeHpgIdentity& identity, IntelMemCommandWriter& w, const XeHpgContextInit& init, uint32_t engine_base_offset) {
  const XeHpgInitRegisters regs = init_register_values();
  XeHpgStatus s = emit_pipeline_select_only(w, XeHpgPipeline::Gpgpu, false);
  if (s == XeHpgStatus::Ok) s = emit_aux_base(identity, w, EngineClass::Compute, init.aux_table_root);
  if (s == XeHpgStatus::Ok && identity.dg2_class()) {
    namespace pc = cmd::pipe_control;
    // Wa_14015782607: CS stall, untyped data-port cache flush, HDC pipeline flush; ATS-M also invalidates the state, constant, texture
    // and instruction caches.
    uint32_t dword1 = bit_of(pc::kCommandStreamerStallEnable);
    if (identity.family() == Family::AtsM)
      dword1 |= bit_of(pc::kStateCacheInvalidationEnable) | bit_of(pc::kConstantCacheInvalidationEnable) |
                bit_of(pc::kTextureCacheInvalidationEnable) | bit_of(pc::kInstructionCacheInvalidateEnable);
    s = emit_pipe_control(w, bit_of(pc::kUntypedDataPortCacheFlushEnable) | bit_of(pc::kHdcPipelineFlushEnable), dword1);
  }
  if (s == XeHpgStatus::Ok) s = emit_state_compute_mode(identity, w);
  if (s == XeHpgStatus::Ok) {
    const intel_mem::RegisterWrite l3[1] = {{rg::l3sqcreg5::kOffset, regs.l3sqcreg5}};
    s = lri(identity, w, ArrayView<const intel_mem::RegisterWrite>(l3, 1));
  }
  if (s == XeHpgStatus::Ok) s = emit_state_base_address(identity, w, init.state_base);
  if (s == XeHpgStatus::Ok && init.ray_tracing) s = emit_btd_state(w, init.btd);
  if (s == XeHpgStatus::Ok) {
    const intel_mem::RegisterWrite chicken[1] = {{engine_base_offset + 0x580u, regs.cs_chicken1}};
    s = lri(identity, w, ArrayView<const intel_mem::RegisterWrite>(chicken, 1));
  }
  if (s == XeHpgStatus::Ok) {
    XeHpgCfeState cfe;
    cfe.maximum_threads = kComputeThreadsPerDss * init.dss_count;
    cfe.scratch_surface_offset = init.cfe_scratch_surface_offset;
    s = emit_cfe_state(w, cfe);
  }
  return s;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------- 11.3 helpers

bool slm_size_code(uint32_t bytes, uint32_t* code) {
  if (bytes > 64u * 1024u) [[unlikely]] return false;
  if (bytes == 0) {
    *code = 0;
    return true;
  }
  const uint32_t kib = (bytes + 1023u) / 1024u;                   // 1 to 64
  const uint32_t log2 = kib <= 1 ? 0u : 32u - static_cast<uint32_t>(__builtin_clz(kib - 1u));   // ceil(log2(kib))
  *code = log2 + 1u;
  return true;
}

bool preferred_slm_code(uint32_t bytes, uint32_t* code) {
  static constexpr uint32_t kKib[] = {0, 16, 32, 64, 96, 128, 192, 256};
  for (uint32_t i = 0; i < 8; ++i) {
    if (bytes <= kKib[i] * 1024u) {
      *code = 8u + i;
      return true;
    }
  }
  return false;
}

// ---------------------------------------------------------------------------------------------------------------- CFE_STATE

XeHpgStatus emit_cfe_state(IntelMemCommandWriter& w, const XeHpgCfeState& state) {
  namespace cf = cmd::cfe_state;
  if (state.maximum_threads == 0 || (state.scratch_surface_offset & 63u) != 0) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgPacket<cf::kDwords> p(cf::kHeader);
  p.set(cf::kScratchSpaceBuffer, state.scratch_surface_offset >> 6);
  p.set(cf::kNumberOfWalkers, state.walkers);
  p.flag(cf::kFusedEuDispatch, state.fused_eu_dispatch);
  p.flag(cf::kSingleSliceDispatchCcsMode, state.single_slice_dispatch_ccs_mode);
  p.set(cf::kOverDispatchControl, state.over_dispatch);
  p.set(cf::kMaximumNumberOfThreads, state.maximum_threads);
  return emit_packet(p, w);
}

// ---------------------------------------------------------------------------------------------------------------- COMPUTE_WALKER

XeHpgStatus emit_compute_walker(const XeHpgIdentity& identity, IntelMemCommandWriter& w, const XeHpgDispatch& d) {
  namespace cw = cmd::compute_walker;
  namespace body = st::compute_walker_body;
  namespace idd = st::interface_descriptor_data;
  namespace post = st::postsync_data;
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (d.simd != 8 && d.simd != 16 && d.simd != 32) [[unlikely]] return XeHpgStatus::BadArgument;
  uint32_t group_size = 1;
  for (uint32_t n : d.local_size) {
    if (n == 0 || n > 1024) [[unlikely]] return XeHpgStatus::BadArgument;
    group_size *= n;   // at most 1024^3: fits 32 bits
    if (group_size > 1024) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  if (d.emit_local != 0 && d.emit_local != 1 && d.emit_local != 3 && d.emit_local != 7) [[unlikely]] return XeHpgStatus::BadArgument;
  if (d.walk_order > 5 || d.tile_layout > 3) [[unlikely]] return XeHpgStatus::BadArgument;
  if (d.systolic && !has_systolic(identity)) [[unlikely]] return XeHpgStatus::Unsupported;
  if (!d.indirect) {
    for (uint32_t n : d.group_count)
      if (n == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  const XeHpgKernel& k = d.kernel;
  if (k.samplers > 16 || k.binding_table_entries > 31 || k.binding_table_pointer >= (1u << 21)) [[unlikely]] return XeHpgStatus::BadArgument;
  uint32_t slm = 0, preferred = 0;
  if (!slm_size_code(k.slm_bytes, &slm) || !preferred_slm_code(k.preferred_slm_bytes, &preferred)) [[unlikely]] return XeHpgStatus::BadArgument;
  if ((d.indirect_data_offset & 63u) != 0 || d.indirect_data_length >= (1u << 17)) [[unlikely]] return XeHpgStatus::BadArgument;
  const XeHpgPostSync& ps = d.post_sync;
  if (ps.operation != XeHpgPostSyncOp::None && ps.operation != XeHpgPostSyncOp::WriteImmediate && ps.operation != XeHpgPostSyncOp::WriteTimestamp)
      [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (ps.operation != XeHpgPostSyncOp::None && (ps.address == 0 || (ps.address & 7u) != 0 || ps.address >= kAddressLimit48)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (ps.mocs_index > 63) [[unlikely]] return XeHpgStatus::BadArgument;

  XeHpgPacket<cw::kDwords> p(cw::kHeader);
  p.flag(cw::kIndirectParameterEnable, d.indirect);
  p.flag(cw::kPredicateEnable, d.predicate);
  p.flag(cw::kSystolicModeEnable, d.systolic);
  const uint16_t b = cw::kBodyDword;
  const uint32_t simd_code = d.simd / 16u;   // 8 -> 0, 16 -> 1, 32 -> 2
  p.set_at(b, body::kIndirectDataLength, d.indirect_data_length);
  p.set_at(b, body::kIndirectDataStartAddress, d.indirect_data_offset);
  p.set_at(b, body::kMessageSimd, simd_code);
  p.set_at(b, body::kSimdSize, simd_code);
  p.set_at(b, body::kTileLayout, d.tile_layout);
  p.set_at(b, body::kWalkOrder, d.walk_order);
  p.set_at(b, body::kEmitInlineParameter, d.emit_inline ? 1u : 0u);
  p.set_at(b, body::kEmitLocal, d.emit_local);
  p.set_at(b, body::kGenerateLocalId, d.generate_local_id ? 1u : 0u);
  p.set_at(b, body::kExecutionMask, walker_execution_mask(group_size, d.simd));
  p.set_at(b, body::kLocalXMaximum, d.local_size[0] - 1u);
  p.set_at(b, body::kLocalYMaximum, d.local_size[1] - 1u);
  p.set_at(b, body::kLocalZMaximum, d.local_size[2] - 1u);
  if (!d.indirect) {
    p.set_at(b, body::kThreadGroupIdXDimension, d.group_count[0]);
    p.set_at(b, body::kThreadGroupIdYDimension, d.group_count[1]);
    p.set_at(b, body::kThreadGroupIdZDimension, d.group_count[2]);
  }
  p.set_at(b, body::kThreadGroupIdStartingX, d.group_start[0]);
  p.set_at(b, body::kThreadGroupIdStartingY, d.group_start[1]);
  p.set_at(b, body::kThreadGroupIdStartingZ, d.group_start[2]);
  // The embedded interface descriptor.
  const uint16_t i = static_cast<uint16_t>(b + body::kInterfaceDescriptorDword);
  p.set_at(i, idd::kKernelStartPointer, k.kernel_start);
  p.set_at(i, idd::kDenormMode, k.denorm_set_by_kernel ? 1u : 0u);
  p.set_at(i, idd::kThreadPreemptionDisable, k.thread_preemption_disable ? 1u : 0u);
  p.set_at(i, idd::kSamplerCount, (k.samplers + 3u) / 4u);
  p.set_at(i, idd::kSamplerStatePointer, k.sampler_state_pointer);
  p.set_at(i, idd::kBindingTableEntryCount, k.binding_table_entries);
  p.set_at(i, idd::kBindingTablePointer, k.binding_table_pointer);
  p.set_at(i, idd::kNumberOfThreadsInGpgpuThreadGroup, (group_size + d.simd - 1u) / d.simd);
  p.set_at(i, idd::kSharedLocalMemorySize, slm);
  p.set_at(i, idd::kNumberOfBarriers, k.barriers ? 1u : 0u);
  p.set_at(i, idd::kPreferredSlmAllocationSize, preferred);
  // Post sync.
  const uint16_t q = static_cast<uint16_t>(b + body::kPostSyncDword);
  p.set_at(q, post::kOperation, static_cast<uint32_t>(ps.operation));
  p.set_at(q, post::kHdcPipelineFlush, ps.hdc_pipeline_flush ? 1u : 0u);
  p.set_at(q, post::kL3Flush, ps.l3_flush ? 1u : 0u);
  p.set_at(q, post::kMocs, mocs_field(ps.mocs_index));
  p.set_at(q, post::kDestinationAddress, ps.address);
  p.set_at(q, post::kImmediateData, ps.immediate);
  // Inline data (8 dwords after the post sync).
  if (d.emit_inline) {
    const uint32_t first = body::element::kStartBit / 32u;
    for (uint32_t n = 0; n < body::element::kCount; ++n)
      p.set_at(static_cast<uint16_t>(b + first + n), body::element::kInlineData, d.inline_data[n]);
  }
  return emit_packet(p, w);
}

XeHpgStatus emit_indirect_dispatch_dims(IntelMemCommandWriter& w, uint64_t address, bool ggtt) {
  if ((address & 3u) != 0 || address >= kAddressLimit48 - 12u) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!w.room(kIndirectDispatchDimsDwords)) [[unlikely]] return XeHpgStatus::NoSpace;
  const uint32_t registers[3] = {rg::gpgpu_dispatchdimx::kOffset, rg::gpgpu_dispatchdimy::kOffset, rg::gpgpu_dispatchdimz::kOffset};
  for (uint32_t n = 0; n < 3; ++n) {
    namespace lrm = cmd::mi_load_register_mem;
    XeHpgPacket<lrm::kDwords> p(lrm::kHeader);
    p.flag(lrm::kUseGlobalGtt, ggtt);
    p.set(lrm::kRegisterAddress, registers[n]);
    p.set(lrm::kMemoryAddress, address + 4u * n);
    const XeHpgStatus s = emit_packet(p, w);
    if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  }
  return XeHpgStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------- STATE_BASE_ADDRESS

XeHpgStatus emit_state_base_address(const XeHpgIdentity& identity, IntelMemCommandWriter& w, const XeHpgStateBase& s) {
  namespace sba = cmd::state_base_address;
  namespace pool = cmd::c3dstate_binding_table_pool_alloc;
  namespace pc = cmd::pipe_control;
  if (!identity.valid() || s.l1_cache_control > 4 || s.stateless_mocs_index > 63) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgPacket<sba::kDwords> p(sba::kHeader);
  bool ok = set_heap(p, sba::kGeneralStateBaseAddressModifyEnable, sba::kGeneralStateMocs, sba::kGeneralStateBaseAddress, s.general) &&
            set_heap(p, sba::kSurfaceStateBaseAddressModifyEnable, sba::kSurfaceStateMocs, sba::kSurfaceStateBaseAddress, s.surface) &&
            set_heap(p, sba::kDynamicStateBaseAddressModifyEnable, sba::kDynamicStateMocs, sba::kDynamicStateBaseAddress, s.dynamic) &&
            set_heap(p, sba::kIndirectObjectBaseAddressModifyEnable, sba::kIndirectObjectMocs, sba::kIndirectObjectBaseAddress,
                     s.indirect_object) &&
            set_heap(p, sba::kInstructionBaseAddressModifyEnable, sba::kInstructionMocs, sba::kInstructionBaseAddress, s.instruction) &&
            set_heap(p, sba::kBindlessSurfaceStateBaseAddressModifyEnable, sba::kBindlessSurfaceStateMocs,
                     sba::kBindlessSurfaceStateBaseAddress, s.bindless_surface) &&
            set_heap(p, sba::kBindlessSamplerStateBaseAddressModifyEnable, sba::kBindlessSamplerStateMocs,
                     sba::kBindlessSamplerStateBaseAddress, s.bindless_sampler) &&
            set_size(p, sba::kGeneralStateBufferSizeModifyEnable, sba::kGeneralStateBufferSize, s.general.pages) &&
            set_size(p, sba::kDynamicStateBufferSizeModifyEnable, sba::kDynamicStateBufferSize, s.dynamic.pages) &&
            set_size(p, sba::kIndirectObjectBufferSizeModifyEnable, sba::kIndirectObjectBufferSize, s.indirect_object.pages) &&
            set_size(p, sba::kInstructionBufferSizeModifyEnable, sba::kInstructionBufferSize, s.instruction.pages) &&
            p.set(sba::kBindlessSurfaceStateSize, s.bindless_surface_entries == 0 ? 0u : s.bindless_surface_entries - 1u) &&
            p.set(sba::kBindlessSamplerStateBufferSize, s.bindless_sampler.pages) &&
            p.set(sba::kStatelessDataPortAccessMocs, mocs_field(s.stateless_mocs_index)) && p.set(sba::kL1CacheControl, s.l1_cache_control);
  if (!ok || !p.ok()) [[unlikely]] return XeHpgStatus::BadArgument;

  const XeHpgHeap& pool_heap = s.binding_table_pool.address != 0 ? s.binding_table_pool : s.surface;
  XeHpgPacket<pool::kDwords> bt(pool::kHeader);
  if (!canonical48(pool_heap.address) || pool_heap.mocs_index > 63) [[unlikely]] return XeHpgStatus::BadArgument;
  bt.set(pool::kMocs, mocs_field(pool_heap.mocs_index));
  bt.set(pool::kBindingTablePoolBaseAddress, pool_heap.address);
  bt.set(pool::kBindingTablePoolBufferSize, s.binding_table_pool.address != 0 ? s.binding_table_pool.pages : s.surface.pages);
  if (!bt.ok()) [[unlikely]] return XeHpgStatus::BadArgument;

  if (!w.room(kStateBaseAddressSequenceDwords)) [[unlikely]] return XeHpgStatus::NoSpace;
  XeHpgStatus status = emit_pipe_control(w, 0, bit_of(pc::kCommandStreamerStallEnable) | bit_of(pc::kRenderTargetCacheFlushEnable));
  if (status == XeHpgStatus::Ok) status = emit_packet(p, w);
  if (status == XeHpgStatus::Ok) status = emit_packet(bt, w);
  if (status == XeHpgStatus::Ok) {
    uint32_t invalidate = bit_of(pc::kTextureCacheInvalidationEnable) | bit_of(pc::kConstantCacheInvalidationEnable) |
                          bit_of(pc::kStateCacheInvalidationEnable);
    if (identity.dg2_class() && identity.die() == Die::G11) invalidate |= bit_of(pc::kInstructionCacheInvalidateEnable);   // Wa_16013000631
    status = emit_pipe_control(w, 0, invalidate);
  }
  return status;
}

// ---------------------------------------------------------------------------------------------------------------- 3DSTATE_BTD

uint64_t btd_buffer_bytes(const XeHpgTopology& topology, uint32_t per_dss_bytes) {
  const uint32_t mask = topology.dss_mask();
  if (mask == 0) return 0;
  const uint32_t bound = 32u - static_cast<uint32_t>(__builtin_clz(mask));
  return uint64_t{per_dss_bytes} * bound;
}

XeHpgStatus emit_btd_state(IntelMemCommandWriter& w, const XeHpgBtdState& state) {
  namespace bt = cmd::c3dstate_btd;
  const uint32_t size = state.per_dss_bytes;
  if (size < 2048u || size > 128u * 1024u || (size & (size - 1u)) != 0) [[unlikely]] return XeHpgStatus::BadArgument;
  if (state.buffer_address == 0 || (state.buffer_address & 1023u) != 0 || state.buffer_address >= kAddressLimit48) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (state.dispatch_timeout_clocks < 128u || state.dispatch_timeout_clocks > 2048u) [[unlikely]] return XeHpgStatus::BadArgument;
  if ((state.scratch_surface_offset & 63u) != 0) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint32_t code = static_cast<uint32_t>(__builtin_ctz(size)) - 11u;          // 2 KiB -> 0 ... 128 KiB -> 6
  const uint32_t v = (state.dispatch_timeout_clocks + 127u) / 128u - 1u;          // 0 to 15
  XeHpgPacket<bt::kDwords> p(bt::kHeader);
  p.set(bt::kDispatchTimeoutCounter, v & 3u);
  p.set(bt::kDispatchTimeoutCounterExtend, v >> 2);
  p.set(bt::kAmfsMode, 0);
  p.set(bt::kPerDssMemoryBackedBufferSize, code);
  p.set(bt::kMemoryBackedBufferBasePointer, state.buffer_address);
  p.set(bt::kScratchSpaceBuffer, state.scratch_surface_offset >> 6);
  return emit_packet(p, w);
}

// ---------------------------------------------------------------------------------------------------------------- PIPELINE_SELECT

XeHpgStatus emit_pipeline_select(const XeHpgIdentity& identity, IntelMemCommandWriter& w, XeHpgPipeline pipeline, bool systolic, bool flush_first) {
  namespace pc = cmd::pipe_control;
  if (!identity.valid() || (pipeline != XeHpgPipeline::ThreeD && pipeline != XeHpgPipeline::Gpgpu)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (systolic && !has_systolic(identity)) [[unlikely]] return XeHpgStatus::Unsupported;
  const uint32_t need = (flush_first ? 6u : 0u) + (identity.dg2_class() ? 6u : 0u) + 1u;
  if (!w.room(need)) [[unlikely]] return XeHpgStatus::NoSpace;
  XeHpgStatus s = XeHpgStatus::Ok;
  if (flush_first)
    s = emit_pipe_control(w, bit_of(pc::kHdcPipelineFlushEnable) | bit_of(pc::kUntypedDataPortCacheFlushEnable),
                          bit_of(pc::kCommandStreamerStallEnable) | bit_of(pc::kRenderTargetCacheFlushEnable) |
                              bit_of(pc::kDepthCacheFlushEnable));
  if (s == XeHpgStatus::Ok && identity.dg2_class()) s = emit_pipe_control(w, 0, bit_of(pc::kStateCacheInvalidationEnable));   // Wa_16013063087
  if (s == XeHpgStatus::Ok) s = emit_pipeline_select_only(w, pipeline, systolic);
  return s;
}

// ---------------------------------------------------------------------------------------------------------------- 11.2

XeHpgInitRegisters init_register_values() {
  XeHpgInitRegisters r{};
  uint32_t v = 0;
  XeHpgFields f(ArrayView<uint32_t>(&v, 1));
  f.set(rg::cs_chicken1::kReplayMode, 0);                       // mid-command-buffer preemption
  f.set(rg::cs_chicken1::kReplayModeMask, 1);
  f.set(rg::cs_chicken1::kMediaAndGpgpuPreEmptionControl, 1);   // thread group
  f.set(rg::cs_chicken1::kMediaAndGpgpuPreEmptionControlMask, 3);
  r.cs_chicken1 = v;
  v = 0;
  f.set(rg::ff_mode2::kGsTimerValue, 224);
  f.set(rg::ff_mode2::kHsTimerValue, 224);
  f.set(rg::ff_mode2::kTdsTimerValue, 4);
  f.set(rg::ff_mode2::kVsTimerValue, 0);
  r.ff_mode2 = v;
  v = 0;
  f.flag(rg::chicken_raster_1::kAaLineQualityFix, true);
  f.flag(rg::chicken_raster_1::kAaLineQualityFixMask, true);
  r.chicken_raster1 = v;
  v = 0;
  f.flag(rg::chicken_raster_2::kTbimrBatchSizeOverride, true);
  f.flag(rg::chicken_raster_2::kTbimrBatchSizeOverrideMask, true);
  f.flag(rg::chicken_raster_2::kTbimrOpenBatchEnable, true);
  f.flag(rg::chicken_raster_2::kTbimrOpenBatchEnableMask, true);
  f.flag(rg::chicken_raster_2::kTbimrFastClip, true);
  f.flag(rg::chicken_raster_2::kTbimrFastClipMask, true);
  r.chicken_raster2 = v;
  v = 0;
  f.flag(rg::common_slice_chicken3::kStateCachePerfFixDisabled, true);
  f.flag(rg::common_slice_chicken3::kStateCachePerfFixDisabledMask, true);
  r.common_slice_chicken3 = v;
  v = 0;
  f.set(rg::l3sqcreg5::kL3CachePartialWriteMergeTimerInitialValue, 0x7f);
  f.set(rg::l3sqcreg5::kCompressiblePartialWriteMergeEnable, 1);
  f.set(rg::l3sqcreg5::kCoherentPartialWriteMergeEnable, 1);
  f.set(rg::l3sqcreg5::kCrossTilePartialWriteMergeEnable, 1);
  r.l3sqcreg5 = v;
  return r;
}

XeHpgStatus build_context_init_batch(const XeHpgIdentity& identity, IntelMemCommandWriter& w, const XeHpgContextInit& init) {
  if (!identity.valid()) [[unlikely]] {
    w.fail();
    return XeHpgStatus::BadArgument;
  }
  XeHpgStatus s = XeHpgStatus::Ok;
  switch (init.engine_class) {
    case EngineClass::Render:
    case EngineClass::Compute: {
      uint32_t base = 0;
      if (init.dss_count == 0 || !engine_base(init.engine_class, init.instance, &base)) [[unlikely]] {
        s = XeHpgStatus::BadArgument;
        break;
      }
      s = init.engine_class == EngineClass::Render ? render_batch(identity, w, init, base) : compute_batch(identity, w, init, base);
      break;
    }
    case EngineClass::Copy:
    case EngineClass::Video:
    case EngineClass::VideoEnhance:
      s = emit_aux_base(identity, w, init.engine_class, init.aux_table_root);
      break;
    default:
      s = XeHpgStatus::Unsupported;
      break;
  }
  if (s == XeHpgStatus::Ok) s = batch_end(identity, w);
  if (s != XeHpgStatus::Ok) [[unlikely]] w.fail();
  return s;
}

}  // namespace hardware::intel_xehpg
