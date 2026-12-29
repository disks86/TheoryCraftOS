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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPipeline3d.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgCommandBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgMocs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgRenderState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgWorkarounds.hpp"

namespace hardware::intel_xehpg {

using intel_mem::IntelMemCommandWriter;

namespace {

constexpr uint64_t kAddressLimit48 = uint64_t{1} << 48;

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

// A sequence that failed part-way leaves the writer failed (nothing half-built looks valid).
XeHpgStatus fail_sequence(IntelMemCommandWriter& w, XeHpgStatus s) {
  if (s != XeHpgStatus::Ok) [[unlikely]] w.fail();
  return s;
}

bool has_systolic(const XeHpgIdentity& identity) { return identity.dg2_class() || identity.group() == Group::ArlH; }

bool user_wa(const XeHpgIdentity& identity, uint64_t id) {
  const UserWorkaround* wa = find_user_workaround(id);
  return wa != nullptr && identity.valid() && user_workaround_applies(*wa, identity);
}

constexpr uint32_t simd_width(XeHpgShaderSimd simd) { return 8u << static_cast<uint32_t>(simd); }
constexpr bool simd_valid(XeHpgShaderSimd simd) { return static_cast<uint32_t>(simd) <= 2u; }

// A non-negative finite IEEE-754 single: sign clear, exponent not all ones.
constexpr bool non_negative_finite(uint32_t bits) { return (bits >> 31) == 0 && ((bits >> 23) & 0xFFu) != 0xFFu; }

// The shared dwords 1 to 6 of 3DSTATE_TASK_SHADER and 3DSTATE_MESH_SHADER; the two commands have the same field positions there (the
// static_asserts in the callers check it), so the task command's fields are used for both.
template <uint32_t N>
XeHpgStatus fill_stage_shader(const XeHpgIdentity& identity, XeHpgPacket<N>& p, const XeHpgMeshStageShader& s) {
  namespace ts = cmd::c3dstate_task_shader;
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if ((s.kernel_start & 63u) != 0 || s.kernel_start >= kAddressLimit48) [[unlikely]] return XeHpgStatus::BadArgument;
  if (s.local_x == 0 || s.local_x > 1024) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!simd_valid(s.simd) || !simd_valid(s.message_simd)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (s.indirect_data_length >= 128u * 1024u || s.barriers > 7 || static_cast<uint32_t>(s.rounding) > 3) [[unlikely]]
    return XeHpgStatus::BadArgument;
  uint32_t slm = 0, preferred = 0;
  if (!slm_size_code(s.slm_bytes, &slm) || !preferred_slm_code(s.preferred_slm_bytes, &preferred)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (s.systolic && !has_systolic(identity)) [[unlikely]] return XeHpgStatus::Unsupported;
  const uint32_t width = simd_width(s.simd);
  p.set(ts::kKernelStartPointer, s.kernel_start);
  p.set(ts::kLocalXMaximum, s.local_x - 1u);
  p.flag(ts::kSoftwareExceptionEnable, s.software_exception);
  p.flag(ts::kMaskStackExceptionEnable, s.mask_stack_exception);
  p.flag(ts::kFloatingPointMode, s.alternate_floating_point);
  p.flag(ts::kSingleProgramFlow, s.single_program_flow);
  p.flag(ts::kDenormMode, s.denorm_set_by_kernel);
  p.set(ts::kNumberOfThreadsInGpgpuThreadGroup, mesh_stage_threads(s.local_x, s.simd));
  p.set(ts::kSharedLocalMemorySize, slm);
  p.set(ts::kRoundingMode, static_cast<uint32_t>(s.rounding));
  p.set(ts::kPreferredSlmAllocationSize, preferred);
  p.set(ts::kNumberOfBarriers, s.barriers);
  p.set(ts::kIndirectDataLength, s.indirect_data_length);
  p.flag(ts::kL3PrefetchDisable, s.l3_prefetch_disable);
  p.flag(ts::kEmitLocalIdX, s.emit_local_id_x);
  p.flag(ts::kEmitInlineParameter, s.emit_inline);
  p.flag(ts::kSystolicModeEnable, s.systolic);
  p.flag(ts::kAccessesUav, s.accesses_uav);
  p.flag(ts::kXp0Required, s.xp0_required);
  p.set(ts::kMessageSimd, static_cast<uint32_t>(s.message_simd));
  p.set(ts::kSimdSize, static_cast<uint32_t>(s.simd));
  p.set(ts::kExecutionMask, walker_execution_mask(s.local_x, width));
  return p.ok() ? XeHpgStatus::Ok : XeHpgStatus::BadArgument;
}

template <uint32_t N>
XeHpgStatus emit_stage_data(IntelMemCommandWriter& w, uint32_t header, Field start, uint32_t element_start_bit, const XeHpgMeshStageData& d) {
  if ((d.indirect_data_start & 63u) != 0) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgPacket<N> p(header);
  p.set(start, d.indirect_data_start);
  const uint16_t first = static_cast<uint16_t>(element_start_bit / 32u);
  for (uint32_t i = 0; i < 8; ++i) p.set(Field{static_cast<uint16_t>(first + i), 0, 32, FieldKind::Value}, d.inline_data[i]);
  return emit_packet(p, w);
}

template <uint32_t N>
XeHpgStatus emit_stage_control(IntelMemCommandWriter& w, uint32_t header, Field max_groups, Field priority, Field fused, Field statistics,
                               Field enable, Field scratch, const XeHpgMeshStageControl& c) {
  XeHpgPacket<N> p(header);
  if (c.enable) {
    if ((c.scratch_space_buffer & 63u) != 0) [[unlikely]] return XeHpgStatus::BadArgument;
    p.set(max_groups, c.max_threadgroups);
    p.flag(priority, c.high_priority);
    p.flag(fused, c.fused_eu_dispatch);
    p.flag(statistics, c.statistics);
    p.flag(enable, true);
    p.set(scratch, c.scratch_space_buffer >> 6);
  }
  return emit_packet(p, w);
}

// The fields of one 3DSTATE_URB_ALLOC_<stage> command.
struct UrbCommand {
  uint32_t header;
  Field size, start0, start_n, entries0, entries_n;
};
constexpr UrbCommand kUrbCommands[kUrbStageCount] = {
    {cmd::c3dstate_urb_alloc_vs::kHeader, cmd::c3dstate_urb_alloc_vs::kVsUrbEntryAllocationSize,
     cmd::c3dstate_urb_alloc_vs::kVsUrbStartingAddressSlice0, cmd::c3dstate_urb_alloc_vs::kVsUrbStartingAddressSliceN,
     cmd::c3dstate_urb_alloc_vs::kVsNumberOfUrbEntriesSlice0, cmd::c3dstate_urb_alloc_vs::kVsNumberOfUrbEntriesSliceN},
    {cmd::c3dstate_urb_alloc_hs::kHeader, cmd::c3dstate_urb_alloc_hs::kHsUrbEntryAllocationSize,
     cmd::c3dstate_urb_alloc_hs::kHsUrbStartingAddressSlice0, cmd::c3dstate_urb_alloc_hs::kHsUrbStartingAddressSliceN,
     cmd::c3dstate_urb_alloc_hs::kHsNumberOfUrbEntriesSlice0, cmd::c3dstate_urb_alloc_hs::kHsNumberOfUrbEntriesSliceN},
    {cmd::c3dstate_urb_alloc_ds::kHeader, cmd::c3dstate_urb_alloc_ds::kDsUrbEntryAllocationSize,
     cmd::c3dstate_urb_alloc_ds::kDsUrbStartingAddressSlice0, cmd::c3dstate_urb_alloc_ds::kDsUrbStartingAddressSliceN,
     cmd::c3dstate_urb_alloc_ds::kDsNumberOfUrbEntriesSlice0, cmd::c3dstate_urb_alloc_ds::kDsNumberOfUrbEntriesSliceN},
    {cmd::c3dstate_urb_alloc_gs::kHeader, cmd::c3dstate_urb_alloc_gs::kGsUrbEntryAllocationSize,
     cmd::c3dstate_urb_alloc_gs::kGsUrbStartingAddressSlice0, cmd::c3dstate_urb_alloc_gs::kGsUrbStartingAddressSliceN,
     cmd::c3dstate_urb_alloc_gs::kGsNumberOfUrbEntriesSlice0, cmd::c3dstate_urb_alloc_gs::kGsNumberOfUrbEntriesSliceN},
    {cmd::c3dstate_urb_alloc_task::kHeader, cmd::c3dstate_urb_alloc_task::kTaskUrbEntryAllocationSize,
     cmd::c3dstate_urb_alloc_task::kTaskUrbStartingAddressSlice0, cmd::c3dstate_urb_alloc_task::kTaskUrbStartingAddressSlicen,
     cmd::c3dstate_urb_alloc_task::kTaskNumberOfUrbEntriesSlice0, cmd::c3dstate_urb_alloc_task::kTaskNumberOfUrbEntriesSlicen},
    {cmd::c3dstate_urb_alloc_mesh::kHeader, cmd::c3dstate_urb_alloc_mesh::kMeshUrbEntryAllocationSize,
     cmd::c3dstate_urb_alloc_mesh::kMeshUrbStartingAddressSlice0, cmd::c3dstate_urb_alloc_mesh::kMeshUrbStartingAddressSlicen,
     cmd::c3dstate_urb_alloc_mesh::kMeshNumberOfUrbEntriesSlice0, cmd::c3dstate_urb_alloc_mesh::kMeshNumberOfUrbEntriesSlicen},
};
static_assert(cmd::c3dstate_urb_alloc_vs::kDwords == 3 && cmd::c3dstate_urb_alloc_hs::kDwords == 3 && cmd::c3dstate_urb_alloc_ds::kDwords == 3 &&
                  cmd::c3dstate_urb_alloc_gs::kDwords == 3 && cmd::c3dstate_urb_alloc_task::kDwords == 3 &&
                  cmd::c3dstate_urb_alloc_mesh::kDwords == 3,
              "every 3DSTATE_URB_ALLOC is three dwords");
// 1.4: Mesa's minimum and maximum entries per stage, in XeHpgUrbStage order.
constexpr XeHpgUrbLimits kUrbLimits[kUrbStageCount] = {{64, 3832}, {0, 1548}, {34, 3576}, {2, 1548}, {0, 1548}, {0, 1548}};

bool entries_ok(uint32_t entries, const XeHpgUrbLimits& limits) {
  return entries == 0 || (entries >= limits.min_entries && entries <= limits.max_entries);
}

// MI_LOAD_REGISTER_MEM of one 3DPRIM register from a PPGTT address.
XeHpgStatus load_register(IntelMemCommandWriter& w, uint32_t reg, uint64_t address) {
  namespace lrm = cmd::mi_load_register_mem;
  XeHpgPacket<lrm::kDwords> p(lrm::kHeader);
  p.set(lrm::kRegisterAddress, reg);
  p.set(lrm::kMemoryAddress, address);
  return emit_packet(p, w);
}

XeHpgStatus load_immediate(IntelMemCommandWriter& w, uint32_t reg, uint32_t value) {
  namespace lri = cmd::mi_load_register_imm;
  XeHpgPacket<lri::kDwords> p(lri::kHeader);
  p.set(lri::kRegisterOffset, reg);
  p.set(lri::kDataDword, value);
  return emit_packet(p, w);
}

XeHpgStatus flush_pipe_control(IntelMemCommandWriter& w) {
  XeHpgPacket<cmd::pipe_control::kDwords> p(cmd::pipe_control::kHeader);
  return emit_packet(p, w);
}

}  // namespace

// ------------------------------------------------------------------------------------------------------------------- mesh pipeline

uint32_t mesh_stage_threads(uint32_t local_x, XeHpgShaderSimd simd) {
  const uint32_t width = simd_valid(simd) ? simd_width(simd) : 8u;
  return (local_x + width - 1u) / width;
}

XeHpgStatus emit_task_shader(const XeHpgIdentity& identity, IntelMemCommandWriter& w, const XeHpgMeshStageShader& shader) {
  XeHpgPacket<cmd::c3dstate_task_shader::kDwords> p(cmd::c3dstate_task_shader::kHeader);
  const XeHpgStatus s = fill_stage_shader(identity, p, shader);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  return emit_packet(p, w);
}

XeHpgStatus emit_mesh_shader(const XeHpgIdentity& identity, IntelMemCommandWriter& w, const XeHpgMeshStageShader& shader,
                             const XeHpgMeshOutput& output) {
  namespace ms = cmd::c3dstate_mesh_shader;
  namespace ts = cmd::c3dstate_task_shader;
  static_assert(ms::kKernelStartPointer.dword == ts::kKernelStartPointer.dword && ms::kLocalXMaximum.lo == ts::kLocalXMaximum.lo &&
                    ms::kNumberOfBarriers.lo == ts::kNumberOfBarriers.lo && ms::kSimdSize.lo == ts::kSimdSize.lo &&
                    ms::kExecutionMask.dword == ts::kExecutionMask.dword && ms::kXp0Required.lo == ts::kXp0Required.lo &&
                    ms::kPreferredSlmAllocationSize.lo == ts::kPreferredSlmAllocationSize.lo,
                "TASK_SHADER and MESH_SHADER share dwords 1 to 6");
  const uint32_t format = static_cast<uint32_t>(output.index_format);
  const bool format_ok = format == 0 || format == 1 || format == 3 || format == 4 || format == 5;
  if (output.max_primitives == 0 || output.max_primitives > 1024 || !format_ok || static_cast<uint32_t>(output.topology) > 2) [[unlikely]]
    return XeHpgStatus::BadArgument;
  XeHpgPacket<ms::kDwords> p(ms::kHeader);
  const XeHpgStatus s = fill_stage_shader(identity, p, shader);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  p.set(ms::kMaximumPrimitiveCount, output.max_primitives - 1u);
  p.set(ms::kPerPrimitiveDataPitch, output.per_primitive_pitch);
  p.set(ms::kPerVertexDataPitch, output.per_vertex_pitch);
  p.set(ms::kIndexFormat, format);
  p.set(ms::kOutputTopology, static_cast<uint32_t>(output.topology));
  p.flag(ms::kPerPrimitiveDataPresent, output.per_primitive_data);
  return emit_packet(p, w);
}

XeHpgStatus emit_task_shader_data(IntelMemCommandWriter& w, const XeHpgMeshStageData& data) {
  namespace d = cmd::c3dstate_task_shader_data;
  static_assert(d::element::kCount == 8 && d::element::kElementBits == 32, "eight inline dwords");
  return emit_stage_data<d::kDwords>(w, d::kHeader, d::kIndirectDataStartAddress, d::element::kStartBit, data);
}

XeHpgStatus emit_mesh_shader_data(IntelMemCommandWriter& w, const XeHpgMeshStageData& data) {
  namespace d = cmd::c3dstate_mesh_shader_data;
  static_assert(d::element::kCount == 8 && d::element::kElementBits == 32, "eight inline dwords");
  return emit_stage_data<d::kDwords>(w, d::kHeader, d::kIndirectDataStartAddress, d::element::kStartBit, data);
}

XeHpgStatus emit_task_control(IntelMemCommandWriter& w, const XeHpgMeshStageControl& control) {
  namespace c = cmd::c3dstate_task_control;
  return emit_stage_control<c::kDwords>(w, c::kHeader, c::kMaximumNumberOfThreadgroups, c::kThreadDispatchPriority, c::kFusedEuDispatch,
                                        c::kStatisticsEnable, c::kTaskshaderEnable, c::kScratchSpaceBuffer, control);
}

XeHpgStatus emit_mesh_control(IntelMemCommandWriter& w, const XeHpgMeshStageControl& control) {
  namespace c = cmd::c3dstate_mesh_control;
  return emit_stage_control<c::kDwords>(w, c::kHeader, c::kMaximumNumberOfThreadgroups, c::kThreadDispatchPriority, c::kFusedEuDispatch,
                                        c::kStatisticsEnable, c::kMeshshaderEnable, c::kScratchSpaceBuffer, control);
}

XeHpgStatus emit_mesh_distribution(IntelMemCommandWriter& w, const XeHpgMeshDistribution& d) {
  namespace c = cmd::c3dstate_mesh_distrib;
  XeHpgPacket<c::kDwords> p(c::kHeader);
  p.flag(c::kMeshDistributionDisable, d.mesh_distribution_disable);
  p.flag(c::kTaskDistributionDisable, d.task_distribution_disable);
  p.flag(c::kDistributionMode, d.round_robin_free);
  p.set(c::kMeshDistributionBatchSize, d.mesh_batch_size);
  p.set(c::kTaskDistributionBatchSize, d.task_batch_size);
  return emit_packet(p, w);
}

XeHpgStatus emit_task_redistribution(IntelMemCommandWriter& w, const XeHpgTaskRedistribution& r) {
  namespace c = cmd::c3dstate_task_redistrib;
  if (static_cast<uint32_t>(r.mode) > 2 || static_cast<uint32_t>(r.level) > 1) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgPacket<c::kDwords> p(c::kHeader);
  p.set(c::kTaskRedistributionMode, static_cast<uint32_t>(r.mode));
  p.set(c::kTaskRedistributionLevel, static_cast<uint32_t>(r.level));
  p.set(c::kTargetMeshBatchSize, r.target_mesh_batch_size);
  p.set(c::kSmallTaskthreshold, r.small_task_threshold);
  p.set(c::kLocalBotAccumulatorThreshold, r.local_bot_accumulator_threshold);
  return emit_packet(p, w);
}

XeHpgStatus emit_sbe_mesh(IntelMemCommandWriter& w, const XeHpgSbeMesh& sbe) {
  namespace c = cmd::c3dstate_sbe_mesh;
  XeHpgPacket<c::kDwords> p(c::kHeader);
  p.set(c::kPerVertexUrbEntryOutputReadLength, sbe.per_vertex_read_length);
  p.set(c::kPerVertexUrbEntryOutputReadOffset, sbe.per_vertex_read_offset);
  p.set(c::kPerPrimitiveUrbEntryOutputReadLength, sbe.per_primitive_read_length);
  p.set(c::kPerPrimitiveUrbEntryOutputReadOffset, sbe.per_primitive_read_offset);
  return emit_packet(p, w);
}

XeHpgStatus emit_clip_mesh(IntelMemCommandWriter& w, const XeHpgClipMesh& clip) {
  namespace c = cmd::c3dstate_clip_mesh;
  XeHpgPacket<c::kDwords> p(c::kHeader);
  p.set(c::kUserClipDistanceCullTestEnableBitmask, clip.cull_distance_mask);
  p.set(c::kUserClipDistanceClipTestEnableBitmask, clip.clip_distance_mask);
  p.flag(c::kPrimitiveHeaderEnable, clip.primitive_header);
  return emit_packet(p, w);
}

// ------------------------------------------------------------------------------------------------------------------------------ URB

XeHpgUrbLimits urb_limits(XeHpgUrbStage stage) {
  const uint32_t index = static_cast<uint32_t>(stage);
  return index < kUrbStageCount ? kUrbLimits[index] : XeHpgUrbLimits{0, 0};
}

XeHpgStatus emit_urb_allocation(IntelMemCommandWriter& w, XeHpgUrbStage stage, const XeHpgUrbAllocation& a) {
  const uint32_t index = static_cast<uint32_t>(stage);
  if (index >= kUrbStageCount) [[unlikely]] return XeHpgStatus::BadArgument;
  const XeHpgUrbLimits limits = kUrbLimits[index];
  if (!entries_ok(a.entries_slice0, limits) || !entries_ok(a.entries_slice_n, limits)) [[unlikely]] return XeHpgStatus::BadArgument;
  const UrbCommand& c = kUrbCommands[index];
  XeHpgPacket<3> p(c.header);
  p.set(c.size, a.entry_size);
  p.set(c.start0, a.start_slice0);
  p.set(c.start_n, a.start_slice_n);
  p.set(c.entries0, a.entries_slice0);
  p.set(c.entries_n, a.entries_slice_n);
  return emit_packet(p, w);
}

bool needs_task_urb_reset(const XeHpgIdentity& identity) { return user_wa(identity, 16014390852ull); }

XeHpgStatus emit_task_urb_reset(const XeHpgIdentity& identity, IntelMemCommandWriter& w, uint64_t address) {
  namespace pc = cmd::pipe_control;
  if (!identity.valid() || address == 0 || (address & 7u) != 0 || address >= kAddressLimit48) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!needs_task_urb_reset(identity)) return XeHpgStatus::Ok;
  if (!w.room(kTaskUrbResetDwords)) [[unlikely]] return XeHpgStatus::NoSpace;
  // The order of the workaround: VS, HS, DS, GS, MESH, TASK.
  constexpr XeHpgUrbStage order[] = {XeHpgUrbStage::Vs, XeHpgUrbStage::Hs, XeHpgUrbStage::Ds, XeHpgUrbStage::Gs, XeHpgUrbStage::Mesh,
                                     XeHpgUrbStage::Task};
  for (XeHpgUrbStage stage : order) {
    const XeHpgStatus s = emit_urb_allocation(w, stage, XeHpgUrbAllocation{});
    if (s != XeHpgStatus::Ok) [[unlikely]] return fail_sequence(w, s);
  }
  XeHpgPacket<pc::kDwords> p(pc::kHeader);
  p.set(pc::kPostSyncOperation, 1);   // write immediate data
  p.set(pc::kAddress, address);
  p.set(pc::kImmediateData, 0);
  return fail_sequence(w, emit_packet(p, w));
}

// ---------------------------------------------------------------------------------------------------------------------------- TBIMR

bool tbimr_tile_counts(uint32_t width, uint32_t height, const XeHpgTbimrTiling& t, uint32_t* horizontal, uint32_t* vertical) {
  if (width == 0 || height == 0 || t.tile_width == 0 || t.tile_height == 0) [[unlikely]] return false;
  const uint64_t across = (uint64_t{width} + t.tile_width - 1u) / t.tile_width;
  const uint64_t down = (uint64_t{height} + t.tile_height - 1u) / t.tile_height;
  if (across > 0xFFFFu || down > 0xFFFFu) [[unlikely]] return false;
  *horizontal = static_cast<uint32_t>(across);
  *vertical = static_cast<uint32_t>(down);
  return true;
}

XeHpgStatus emit_tbimr_tile_pass_info(IntelMemCommandWriter& w, uint32_t width, uint32_t height, const XeHpgTbimrTiling& t) {
  namespace c = cmd::c3dstate_tbimr_tile_pass_info;
  uint32_t across = 0, down = 0;
  if (!tbimr_tile_counts(width, height, t, &across, &down)) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgPacket<c::kDwords> p(c::kHeader);
  p.set(c::kTileRectangleWidth, t.tile_width);
  p.set(c::kTileRectangleHeight, t.tile_height);
  p.set(c::kHorizontalTileCount, across);
  p.set(c::kVerticalTileCount, down);
  p.flag(c::kWalkPattern, t.walk_pattern);
  p.flag(c::kTileBoxCheck, t.tile_box_check);
  p.set(c::kTbimrBatchSize, t.batch_size);
  return emit_packet(p, w);
}

bool needs_null_push_constant_tbimr(const XeHpgIdentity& identity) { return identity.valid(); }

XeHpgStatus emit_null_ps_push_constants(IntelMemCommandWriter& w, uint32_t mocs_index) {
  namespace c = cmd::c3dstate_constant_all;
  if (mocs_index > 63) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgPacket<c::kDwords> p(c::kHeader);
  p.flag(c::kPixelShaderUpdateEnable, true);
  p.set(c::kMocs, mocs_field(mocs_index));
  p.set(c::kPointerBufferMask, 0);
  return emit_packet(p, w);
}

// ---------------------------------------------------------------------------------------------------------------------- VFG and TE

uint32_t vfg_granularity(const XeHpgIdentity& identity, bool primitive_id) {
  return primitive_id && user_wa(identity, 14019166699ull) ? 1u : 0u;
}

bool vfg_threshold_disable(const XeHpgIdentity& identity) { return user_wa(identity, 14014851047ull); }

XeHpgStatus emit_vfg(const XeHpgIdentity& identity, IntelMemCommandWriter& w, const XeHpgVfgState& v) {
  namespace c = cmd::c3dstate_vfg;
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgPacket<c::kDwords> p(c::kHeader);
  p.set(c::kDistributionGranularity, vfg_granularity(identity, v.primitive_id));
  p.flag(c::kGranularityThresholdDisable, vfg_threshold_disable(identity));
  p.flag(c::kListCutIndexEnable, v.list_cut_index);
  p.set(c::kDistributionMode, vfg_distribution_mode(v.tessellation));
  p.set(c::kList1BatchSizeScale, v.list1_scale);
  p.set(c::kList2BatchSizeScale, v.list2_scale);
  p.set(c::kList3BatchSizeScale, v.list3_scale);
  p.set(c::kListNBatchSizeScale, v.listn_scale);
  p.set(c::kStripBatchSizeScale, v.strip_scale);
  p.set(c::kPatchBatchSizeScale, v.patch_scale);
  p.set(c::kPatchBatchSizeMultiplier, v.patch_multiplier);
  return emit_packet(p, w);
}

XeHpgTeDistribution te_distribution(const XeHpgIdentity& identity, bool enable, bool primitive_id) {
  if (!enable) return XeHpgTeDistribution::Off;
  if (primitive_id && user_wa(identity, 14015055625ull)) return XeHpgTeDistribution::Off;
  return user_wa(identity, 22012699309ull) ? XeHpgTeDistribution::RoundRobinStrict : XeHpgTeDistribution::RoundRobinFree;
}

XeHpgStatus emit_te(const XeHpgIdentity& identity, IntelMemCommandWriter& w, const XeHpgTessellation& t) {
  namespace c = cmd::c3dstate_te;
  if (!identity.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgPacket<c::kDwords> p(c::kHeader);
  if (!t.enable) return emit_packet(p, w);
  const uint32_t layout = static_cast<uint32_t>(t.header_layout);
  if (static_cast<uint32_t>(t.domain) > 2 || static_cast<uint32_t>(t.topology) > 3 || static_cast<uint32_t>(t.partitioning) > 2 ||
      layout == 1 || layout > 3) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (!non_negative_finite(t.scale_factor_bits) || !non_negative_finite(t.max_factor_odd_bits) || !non_negative_finite(t.max_factor_even_bits))
      [[unlikely]]
    return XeHpgStatus::BadArgument;
  p.flag(c::kTeEnable, true);
  p.set(c::kTeMode, 0);   // HW_TESS
  p.set(c::kTeDomain, static_cast<uint32_t>(t.domain));
  p.set(c::kOutputTopology, static_cast<uint32_t>(t.topology));
  p.set(c::kPartitioning, static_cast<uint32_t>(t.partitioning));
  p.set(c::kTessellationDistributionMode, static_cast<uint32_t>(te_distribution(identity, true, t.primitive_id)));
  p.set(c::kTessellationDistributionLevel, 0);   // TEDLEVEL_PATCH
  p.flag(c::kTessellationScaleFactorEnable, t.scale_factor_enable);
  p.flag(c::kTessellationFactorFormat, t.float16_factors);
  p.set(c::kPatchHeaderLayout, layout);
  p.set(c::kSmallPatchThreshold, t.small_patch_threshold);
  p.set(c::kTargetBlockSize, t.target_block_size);
  p.set(c::kLocalBopAccumulatorThreshold, t.local_bop_accumulator_threshold);
  p.set(c::kMaximumTessellationFactorOdd, t.max_factor_odd_bits);
  p.set(c::kMaximumTessellationFactorNotOdd, t.max_factor_even_bits);
  p.set(c::kTessellationScaleFactor, t.scale_factor_bits);
  return emit_packet(p, w);
}

// ---------------------------------------------------------------------------------------------------------------------------- CPS

bool cps_control_extent(uint32_t width, uint32_t height, uint32_t* columns, uint32_t* rows) {
  if (width == 0 || height == 0) [[unlikely]] return false;
  *columns = width / 8u + ((width & 7u) != 0);
  *rows = height / 8u + ((height & 7u) != 0);
  return true;
}

XeHpgStatus emit_cps_control_buffer(IntelMemCommandWriter& w, const XeHpgCpsBuffer& b) {
  namespace c = cmd::c3dstate_cpsize_control_buffer;
  const uint32_t tiling = static_cast<uint32_t>(b.tiling);
  if (!canonical48(b.address) || (tiling != 1 && tiling != 3) || b.mocs_index > 63) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgPacket<c::kDwords> p(c::kHeader);
  p.set(c::kSurfacePitch, b.pitch);
  p.flag(c::kLosslessCompressionEnable, b.compressed);
  p.set(c::kSurfaceType, b.surface_type);
  p.set(c::kSurfaceBaseAddress, b.address);
  p.set(c::kWidth, b.width);
  p.set(c::kHeight, b.height);
  p.set(c::kMocs, mocs_field(b.mocs_index));
  p.set(c::kMinimumArrayElement, b.minimum_array_element);
  p.set(c::kDepth, b.depth);
  p.set(c::kMipTailStartLod, b.mip_tail_start_lod);
  p.set(c::kTiledMode, tiling);
  p.set(c::kSurfaceQpitch, b.qpitch);
  p.set(c::kSurfLod, b.lod);
  p.set(c::kRenderTargetViewExtent, b.render_target_view_extent);
  return emit_packet(p, w);
}

// -------------------------------------------------------------------------------------------------------------------------- draws

bool hardware_indirect_draw(const XeHpgIdentity& identity) { return identity.valid() && identity.group() == Group::ArlH; }

XeHpgStatus XeHpgDrawState::set_stages(IntelMemCommandWriter& w, const XeHpgStages& s, uint64_t flush_address) {
  const bool geometry = s.vs | s.hs | s.ds | s.gs;
  const bool mesh = s.mesh | s.task;
  if ((geometry && mesh) || (s.task && !s.mesh)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (stages_.task && !s.task) {
    const XeHpgStatus status = emit_task_urb_reset(identity_, w, flush_address);
    if (status != XeHpgStatus::Ok) [[unlikely]] return status;
  }
  stages_ = s;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgDrawState::remember_ds(ArrayView<const uint32_t> ds) {
  namespace c = cmd::c3dstate_ds;
  if (ds.size() != c::kDwords || ds[0] != c::kHeader) [[unlikely]] return XeHpgStatus::BadArgument;
  uint32_t i = 0;
  for (uint32_t d : ds) ds_[i++] = d;
  have_ds_ = true;
  return XeHpgStatus::Ok;
}

// Wa_22018402687: the last 3DSTATE_DS again before a tessellated draw.
XeHpgStatus XeHpgDrawState::before_primitive(IntelMemCommandWriter& w) {
  if (stages_.mesh || stages_.task) [[unlikely]] return XeHpgStatus::NotReady;
  if (!stages_.ds || !user_wa(identity_, 22018402687ull)) return XeHpgStatus::Ok;
  if (!have_ds_) [[unlikely]] return XeHpgStatus::NotReady;
  if (!w.room(cmd::c3dstate_ds::kDwords)) [[unlikely]] return XeHpgStatus::NoSpace;
  return w.emit(ArrayView<const uint32_t>(ds_, cmd::c3dstate_ds::kDwords)) ? XeHpgStatus::Ok : XeHpgStatus::NoSpace;
}

// Wa_16014538804: a PIPE_CONTROL after every third 3DPRIMITIVE.
XeHpgStatus XeHpgDrawState::after_primitive(IntelMemCommandWriter& w) {
  if (!user_wa(identity_, 16014538804ull)) return XeHpgStatus::Ok;
  if (primitives_ + 1u < 3u) {
    ++primitives_;
    return XeHpgStatus::Ok;
  }
  const XeHpgStatus s = flush_pipe_control(w);
  if (s != XeHpgStatus::Ok) [[unlikely]] return s;
  primitives_ = 0;
  return XeHpgStatus::Ok;
}

XeHpgStatus XeHpgDrawState::draw(IntelMemCommandWriter& w, const XeHpgDraw& d) {
  namespace c = cmd::c3dprimitive;
  if (!identity_.valid() || (!d.indexed && d.base_vertex != 0)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (stages_.mesh || stages_.task) [[unlikely]] return XeHpgStatus::NotReady;
  XeHpgPacket<c::kDwords> p(c::kHeader);
  p.flag(c::kPredicateEnable, d.predicate);
  p.flag(c::kUavCoherencyRequired, d.uav_coherency);
  p.flag(c::kTbimrEnable, d.tbimr);
  p.set(c::kPrimitiveTopologyType, d.topology);
  p.flag(c::kVertexAccessType, d.indexed);
  p.set(c::kVertexCountPerInstance, d.vertex_count);
  p.set(c::kStartVertexLocation, d.start_vertex);
  p.set(c::kInstanceCount, d.instance_count);
  p.set(c::kStartInstanceLocation, d.start_instance);
  p.set_signed(c::kBaseVertexLocation, d.base_vertex);
  if (!p.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  // Room for the whole draw first, so that a full writer leaves nothing behind.
  const bool resend = stages_.ds && user_wa(identity_, 22018402687ull);
  const bool flush = user_wa(identity_, 16014538804ull) && primitives_ + 1u >= 3u;
  if (resend && !have_ds_) [[unlikely]] return XeHpgStatus::NotReady;
  const uint32_t need = c::kDwords + (resend ? cmd::c3dstate_ds::kDwords : 0u) + (flush ? cmd::pipe_control::kDwords : 0u);
  if (!w.room(need)) [[unlikely]] return XeHpgStatus::NoSpace;
  XeHpgStatus s = before_primitive(w);
  if (s == XeHpgStatus::Ok) s = emit_packet(p, w);
  if (s == XeHpgStatus::Ok) s = after_primitive(w);
  return fail_sequence(w, s);
}

XeHpgStatus XeHpgDrawState::draw_indirect(IntelMemCommandWriter& w, const XeHpgIndirectDraw& d) {
  if (!identity_.valid() || static_cast<uint32_t>(d.format) > 3) [[unlikely]] return XeHpgStatus::BadArgument;
  if ((d.arguments & 3u) != 0 || d.arguments == 0 || d.arguments >= kAddressLimit48 - 20u) [[unlikely]] return XeHpgStatus::BadArgument;
  if ((d.count_buffer & 3u) != 0 || d.count_buffer >= kAddressLimit48 || d.max_count == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  const bool mesh_format = d.format == XeHpgIndirectFormat::Mesh3d || d.format == XeHpgIndirectFormat::Mesh1d;
  const bool mesh_on = stages_.mesh;
  const bool geometry_on = stages_.vs | stages_.hs | stages_.ds | stages_.gs;
  if (mesh_format ? (!mesh_on || geometry_on) : (mesh_on || stages_.task)) [[unlikely]] return XeHpgStatus::NotReady;

  if (hardware_indirect_draw(identity_)) {
    namespace c = cmd::execute_indirect_draw;
    if (d.mocs_index > 15) [[unlikely]] return XeHpgStatus::BadArgument;
    XeHpgPacket<c::kDwords> p(c::kHeader);
    p.flag(c::kPredicateEnable, d.predicate);
    p.flag(c::kTbimrEnabled, d.tbimr);
    p.set(c::kArgumentFormat, static_cast<uint32_t>(d.format));
    p.set(c::kMocsIndex, d.mocs_index);
    p.set(c::kMaxCount, d.max_count);
    p.flag(c::kCountBufferIndirectEnable, d.count_buffer != 0);
    p.set(c::kCountBufferAddress, d.count_buffer);
    p.set(c::kArgumentBufferStartAddress, d.arguments);
    return emit_packet(p, w);
  }

  // DG2, ATS-M, Meteor Lake: one draw from the 3DPRIM registers.
  if (mesh_format || d.count_buffer != 0 || d.max_count != 1) [[unlikely]] return XeHpgStatus::Unsupported;
  namespace c = cmd::c3dprimitive;
  const bool indexed = d.format == XeHpgIndirectFormat::DrawIndexed;
  XeHpgPacket<c::kDwords> p(c::kHeader);
  p.flag(c::kPredicateEnable, d.predicate);
  p.flag(c::kIndirectParameterEnable, true);
  p.flag(c::kTbimrEnable, d.tbimr);
  p.set(c::kPrimitiveTopologyType, d.topology);
  p.flag(c::kVertexAccessType, indexed);
  if (!p.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  const bool resend = stages_.ds && user_wa(identity_, 22018402687ull);
  const bool flush = user_wa(identity_, 16014538804ull) && primitives_ + 1u >= 3u;
  if (resend && !have_ds_) [[unlikely]] return XeHpgStatus::NotReady;
  const uint32_t loads = 5u * cmd::mi_load_register_mem::kDwords - (indexed ? 0u : 1u);   // base vertex by LRI (3 dwords) when not indexed
  const uint32_t need = loads + c::kDwords + (resend ? cmd::c3dstate_ds::kDwords : 0u) + (flush ? cmd::pipe_control::kDwords : 0u);
  if (!w.room(need)) [[unlikely]] return XeHpgStatus::NoSpace;
  const uint64_t a = d.arguments;
  XeHpgStatus s = load_register(w, k3dPrimVertexCount, a);
  if (s == XeHpgStatus::Ok) s = load_register(w, k3dPrimInstanceCount, a + 4u);
  if (s == XeHpgStatus::Ok) s = load_register(w, k3dPrimStartVertex, a + 8u);
  if (indexed) {
    if (s == XeHpgStatus::Ok) s = load_register(w, k3dPrimBaseVertex, a + 12u);
    if (s == XeHpgStatus::Ok) s = load_register(w, k3dPrimStartInstance, a + 16u);
  } else {
    if (s == XeHpgStatus::Ok) s = load_register(w, k3dPrimStartInstance, a + 12u);
    if (s == XeHpgStatus::Ok) s = load_immediate(w, k3dPrimBaseVertex, 0);
  }
  if (s == XeHpgStatus::Ok) s = before_primitive(w);
  if (s == XeHpgStatus::Ok) s = emit_packet(p, w);
  if (s == XeHpgStatus::Ok) s = after_primitive(w);
  return fail_sequence(w, s);
}

XeHpgStatus XeHpgDrawState::draw_mesh(IntelMemCommandWriter& w, const uint32_t groups[3], const uint32_t start[3], bool predicate, bool tbimr,
                                      bool uav_coherency) {
  const bool geometry_on = stages_.vs | stages_.hs | stages_.ds | stages_.gs;
  if (!identity_.valid()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!stages_.mesh || geometry_on) [[unlikely]] return XeHpgStatus::NotReady;
  if (groups[0] == 0 || groups[1] == 0 || groups[2] == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  if (groups[1] == 1 && groups[2] == 1 && start[1] == 0 && start[2] == 0) {
    namespace c = cmd::c3dmesh_1d;
    XeHpgPacket<c::kDwords> p(c::kHeader);
    p.flag(c::kPredicateEnable, predicate);
    p.flag(c::kUavCoherencyRequired, uav_coherency);
    p.flag(c::kTbimrEnabled, tbimr);
    p.set(c::kThreadgroupCountX, groups[0]);
    p.set(c::kStartingThreadgroupIdX, start[0]);
    return emit_packet(p, w);
  }
  // 3DMESH_3D has no starting group in Y or Z.
  if (start[0] != 0 || start[1] != 0 || start[2] != 0) [[unlikely]] return XeHpgStatus::BadArgument;
  namespace c = cmd::c3dmesh_3d;
  XeHpgPacket<c::kDwords> p(c::kHeader);
  p.flag(c::kPredicateEnable, predicate);
  p.flag(c::kUavCoherencyRequired, uav_coherency);
  p.flag(c::kTbimrEnabled, tbimr);
  p.set(c::kThreadgroupCountX, groups[0]);
  p.set(c::kThreadgroupCountY, groups[1]);
  p.set(c::kThreadgroupCountZ, groups[2]);
  return emit_packet(p, w);
}

}  // namespace hardware::intel_xehpg
