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

// The media pipeline and video decode commands (docs/Hardware/Intel/Gen4Gen5.Media.md); see the header.
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Media.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Quirks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4UnitState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4VertexFetch.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommandTables.hpp"

namespace hardware::intel_gen4 {

namespace {

constexpr bool aligned(uint32_t value, uint32_t alignment) { return (value & (alignment - 1u)) == 0; }

// Four-bit entries, entry 0 in bits 3:0.
uint32_t nibbles(const uint8_t* entries) {
  uint32_t v = 0;
  for (uint32_t i = 0; i < 8; ++i) v |= uint32_t{entries[i] & 15u} << (4 * i);
  return v;
}
bool nibbles_fit(const uint8_t* entries, uint32_t count) {
  bool ok = true;
  for (uint32_t i = 0; i < count; ++i) ok &= entries[i] < 16;
  return ok;
}

// Copies a finished local command into the writer: NoSpace when it does not fit, nothing written then.
MemStatus emit_local(const Packer& p, ArrayView<const uint32_t> dwords, IntelMemCommandWriter& w) {
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  if (!w.emit(dwords)) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus finish_state(const Packer& p, ArrayView<const uint32_t> local, ArrayView<uint32_t> out) {
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  if (out.size() != local.size()) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t i = 0; i < local.size(); ++i) out[i] = local[i];
  return MemStatus::Ok;
}

bool is_bsd_group(Group group) { return media_bsd(group); }

constexpr uint32_t kGpuCacheLineBytes = 64;   // the GPU's cache line, in which 4.6 gives the buffer sizes
constexpr uint32_t gpu_lines(uint32_t bytes) { return (bytes + kGpuCacheLineBytes - 1u) & ~(kGpuCacheLineBytes - 1u); }

// The longest sequence emit_media_pipeline writes: MI_FLUSH, 2 x LRI, pipelined pointers (7), padding and two URB_FENCEs (2 x (3 + 3)),
// PIPELINE_SELECT, STATE_BASE_ADDRESS (8), MEDIA_STATE_POINTERS (3), CS_URB_STATE (2), STATE_SIP (2), vertex buffers (5), vertex
// elements (5), CONSTANT_BUFFER (2).
constexpr uint32_t kPipelineScratchDwords = 96;

}  // namespace

// --- 1

bool media_mode_supported(Group group, MediaMode mode) {
  switch (mode) {
    case MediaMode::Generic:
    case MediaMode::Is: return true;
    case MediaMode::Vld: return !quirk_applies(kQuirkNoVld, group, false, false);
    case MediaMode::AvcMc:
    case MediaMode::AvcIt:
    case MediaMode::Vc1It: return media_extended(group);
  }
  return false;
}

// --- 2.3

MemStatus plan_media_urb(Group group, const MediaUrb& u, MediaUrbLayout* out) {
  if (u.vfe_entries == 0 || u.vfe_entries > 64 || u.vfe_rows == 0 || u.vfe_rows > 512) [[unlikely]] return MemStatus::BadArgument;
  // CS_URB_STATE: up to 7 entries of 1..32 rows; no rows without entries.
  if (u.cs_entries > 7 || u.cs_rows > 32 || (u.cs_entries != 0) != (u.cs_rows != 0)) [[unlikely]] return MemStatus::BadArgument;
  const Features f = features(group, false);
  const uint32_t vfe = u.vfe_entries * u.vfe_rows;
  const uint32_t cs = u.cs_entries * u.cs_rows;
  if (vfe > f.urb_rows || cs > f.urb_rows - vfe) [[unlikely]] return MemStatus::NoSpace;
  MediaUrbLayout l;
  l.urb = u;
  l.vfe_fence = vfe;
  l.cs_fence = f.urb_rows;
  l.max_threads_field = u.vfe_entries - 1;
  *out = l;
  return MemStatus::Ok;
}

// --- 2.4

MemStatus build_vfe_state(Group group, const VfeStateDesc& d, const MediaUrbLayout& urb, ArrayView<uint32_t> out) {
  const GenIndex gen = gen_index(group);
  if (!media_mode_supported(group, d.mode)) [[unlikely]] return MemStatus::Unsupported;
  if (d.extended && !media_extended(group)) [[unlikely]] return MemStatus::Unsupported;
  if (d.mode == MediaMode::Vld && (d.children || d.extended)) [[unlikely]] return MemStatus::BadArgument;
  const bool scratch = d.scratch_kib != 0;
  if (d.scratch_kib > 12 || (!scratch && d.scratch_base != 0) || !aligned(d.scratch_base, 1024)) [[unlikely]] return MemStatus::BadArgument;
  if (urb.urb.vfe_entries == 0 || urb.urb.vfe_rows == 0) [[unlikely]] return MemStatus::BadArgument;
  namespace f = media::VfeState;
  uint32_t dw[kVfeStateDwords] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  p.address(f::kScratchSpaceBase, d.scratch_base)
      .set(f::kPerThreadScratchSize, scratch ? d.scratch_kib - 1u : 0u)
      .flag(f::kExtendedStatePresent, d.extended)
      .set(f::kMaximumNumberOfThreads, urb.max_threads_field)
      .set(f::kUrbEntryAllocationSize, urb.urb.vfe_rows - 1u)
      .set(f::kNumberOfUrbEntries, urb.urb.vfe_entries)
      .set(f::kMode, static_cast<uint32_t>(d.mode))
      .flag(f::kChildrenPresent, d.children)
      .address(f::kInterfaceDescriptorBase, d.interface_descriptors);
  return finish_state(p, ArrayView<const uint32_t>(dw), out);
}

// --- 2.5

MemStatus build_vfe_state_ex(Group group, MediaMode mode, const VfeStateExDesc& d, ArrayView<uint32_t> out) {
  const GenIndex gen = gen_index(group);
  if (!media_extended(group) || !media_mode_supported(group, mode)) [[unlikely]] return MemStatus::Unsupported;
  if (mode == MediaMode::Vld) [[unlikely]] return MemStatus::BadArgument;   // VLD mode points at VLD_STATE instead (2.5)
  if (d.scoreboard && !media_scoreboard(group)) [[unlikely]] return MemStatus::Unsupported;
  if (mode == MediaMode::AvcMc && !d.residual_fixed_offset) [[unlikely]] return MemStatus::BadArgument;
  if (d.sub_fields == 2 || (d.residual_offset_dwords & 7u) != 0 || !nibbles_fit(d.remap, 16)) [[unlikely]] return MemStatus::BadArgument;
  uint32_t deps[2] = {0, 0};
  bool deps_ok = true;
  for (uint32_t i = 0; i < 8; ++i) {
    const ScoreboardDependency& dep = d.dependencies[i];
    deps_ok &= dep.dx >= -8 && dep.dx <= 7 && dep.dy >= -8 && dep.dy <= 7;
    const uint32_t byte = (static_cast<uint32_t>(dep.dy & 15) << 4) | static_cast<uint32_t>(dep.dx & 15);
    deps[i / 4] |= byte << (8 * (i % 4));
  }
  if (!deps_ok) [[unlikely]] return MemStatus::BadArgument;
  if (!d.scoreboard && (d.scoreboard_mask != 0 || deps[0] != 0 || deps[1] != 0)) [[unlikely]] return MemStatus::BadArgument;
  namespace f = media::VfeStateEx;
  uint32_t dw[kVfeStateExDwords] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  p.flag(f::kResidualFixedOffset, d.residual_fixed_offset)
      .set(f::kSubFieldsPresent, d.sub_fields)
      .set(f::kResidualDataOffset, d.residual_offset_dwords)
      .set(f::kWeightGrfOffset, d.weight_grf)
      .set(f::kResidualGrfOffset, d.residual_grf)
      .set(f::kRemapTableLow, nibbles(d.remap))
      .set(f::kRemapTableHigh, nibbles(d.remap + 8))
      .flag(f::kScoreboardEnable, d.scoreboard)
      .set(f::kScoreboardType, 0)   // stalling: the only type Ironlake takes
      .set(f::kScoreboardMask, d.scoreboard_mask)
      .set(f::kDependenciesLow, deps[0])
      .set(f::kDependenciesHigh, deps[1]);
  return finish_state(p, ArrayView<const uint32_t>(dw), out);
}

void avc_scoreboard(VfeStateExDesc* d) {
  static constexpr ScoreboardDependency kDeltas[8] = {{-1, 0}, {0, -1}, {1, -1}, {-1, -1}, {-1, 1}, {0, -2}, {1, -2}, {-1, -2}};
  d->scoreboard = true;
  d->scoreboard_mask = 0xFF;
  for (uint32_t i = 0; i < 8; ++i) d->dependencies[i] = kDeltas[i];
}

// --- 2.6

MemStatus build_interface_descriptor(Group group, const InterfaceDescriptorDesc& d, ArrayView<uint32_t> out) {
  const GenIndex gen = gen_index(group);
  if (d.kernel == 0 || d.grf_registers == 0 || d.grf_registers > 128 || (d.grf_registers & 7u) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (d.samplers > 16 || d.binding_entries > 31 || (d.samplers != 0 && d.sampler_state == 0)) [[unlikely]] return MemStatus::BadArgument;
  if (d.binding_entries != 0 && d.binding_table == 0) [[unlikely]] return MemStatus::BadArgument;
  namespace f = media::InterfaceDescriptor;
  uint32_t dw[kInterfaceDescriptorDwords] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  p.address(f::kKernelStartPointer, d.kernel)
      .set(f::kGrfRegisterBlocks, d.grf_registers / 8u - 1u)
      .set(f::kConstantUrbEntryReadLength, d.constant_read_length)
      .set(f::kConstantUrbEntryReadOffset, d.constant_read_offset)
      .flag(f::kSingleProgramFlow, d.single_program_flow)
      .flag(f::kThreadPriority, d.high_priority)
      .flag(f::kFloatingPointMode, d.alternate_float)
      .flag(f::kIllegalOpcodeExceptionEnable, d.illegal_opcode_exception)
      .flag(f::kMaskStackExceptionEnable, d.mask_stack_exception)
      .flag(f::kSoftwareExceptionEnable, d.software_exception)
      .address(f::kSamplerStatePointer, d.sampler_state)
      .set(f::kSamplerCount4, (d.samplers + 3u) / 4u)
      .address(f::kBindingTablePointer, d.binding_table)
      .set(f::kBindingTableEntryCount, d.binding_entries);
  return finish_state(p, ArrayView<const uint32_t>(dw), out);
}

// --- 2.7

MemStatus emit_media_state_pointers(GenIndex gen, uint32_t extended, uint32_t vfe, IntelMemCommandWriter& w) {
  if (vfe == 0) [[unlikely]] return MemStatus::BadArgument;
  namespace f = media::MediaStatePointers;
  uint32_t dw[media::kMediaStatePointersDwords] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  p.raw(0, media::kMediaStatePointersHeader)
      .address(f::kExtendedStatePointer, extended)
      .flag(f::kExtendedStatePresent, extended != 0)
      .address(f::kVfeStatePointer, vfe);
  return emit_local(p, ArrayView<const uint32_t>(dw), w);
}

// --- 2.8

MemStatus emit_media_object(Group group, const MediaObjectDesc& d, IntelMemCommandWriter& w) {
  const GenIndex gen = gen_index(group);
  const uint32_t inline_dwords = d.inline_data.size();
  if (d.mode != MediaMode::Generic && d.mode != MediaMode::Is) [[unlikely]] return MemStatus::BadArgument;
  if (d.interface_descriptor >= kMaxInterfaceDescriptors || d.indirect_start >= kMediaIndirectStartLimit) [[unlikely]] return MemStatus::BadArgument;
  if (d.retain_urb_for_children && group == Group::I965G) [[unlikely]] return MemStatus::Unsupported;
  if (d.indirect_bytes == 0 && d.indirect_start != 0) [[unlikely]] return MemStatus::BadArgument;
  if (d.mode == MediaMode::Generic) {
    if (inline_dwords > kMediaGenericMaxInline || (d.indirect_bytes & 31u) != 0 || d.indirect_bytes > kMediaGenericMaxIndirectBytes) [[unlikely]]
      return MemStatus::BadArgument;
  } else if (inline_dwords < kMediaIsInlineDwords || (d.indirect_bytes & 3u) != 0) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (inline_dwords > kMediaPayloadBytes / 4 || d.indirect_bytes > kMediaPayloadBytes - inline_dwords * 4) [[unlikely]]
    return MemStatus::BadArgument;
  const uint32_t dwords = 4 + inline_dwords;
  if (!w.room(dwords)) [[unlikely]] return MemStatus::NoSpace;
  namespace f = media::MediaObject;
  uint32_t dw[4] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  p.raw(0, media::kMediaObjectHeader)
      .set(f::kLength, dwords - 2u)
      .set(f::kInterfaceDescriptorOffset, d.interface_descriptor)
      .flag(f::kRetainUrbEntryForChildren, d.retain_urb_for_children)
      .flag(f::kThreadSynchronisation, d.thread_sync)
      .set(f::kIndirectDataLengthInBytes, d.indirect_bytes)
      .set(f::kIndirectDataStart, d.indirect_start);
  static_assert(f::kInlineData.first == 4, "inline data follows the four fixed dwords");
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  if (!w.emit(ArrayView<const uint32_t>(dw)) || !w.emit(d.inline_data)) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

// --- 3.3

MemStatus build_is_inline(const IsMacroblock& mb, ArrayView<uint32_t> out) {
  if (out.size() != kMediaIsInlineDwords) [[unlikely]] return MemStatus::BadArgument;
  if (mb.motion_vertical_field_select > 15 || mb.motion_type > 3 || mb.coded_block_pattern > 63 || mb.mb_x > 127 || mb.mb_y > 127) [[unlikely]]
    return MemStatus::BadArgument;
  if (mb.picture_coding_type < 1 || mb.picture_coding_type > 3 || mb.picture_structure < 1 || mb.picture_structure > 3) [[unlikely]]
    return MemStatus::BadArgument;
  // Dword 4 in the layout of R1.0, dword 6 the coded block pattern, 8 to 11 the motion vectors, 12 the picture (R1.2 positions), 13
  // the macroblock position (R1.3 positions).
  uint32_t d[kMediaIsInlineDwords] = {};
  d[0] = (uint32_t{mb.motion_vertical_field_select} << 28) | (uint32_t{mb.second_field} << 27) | (uint32_t{mb.motion_type} << 24) |
         (uint32_t{mb.field_dct} << 21) | (uint32_t{mb.backward} << 18) | (uint32_t{mb.forward} << 17) | (uint32_t{mb.intra} << 16);
  d[2] = uint32_t{mb.coded_block_pattern} << 6;
  for (uint32_t i = 0; i < 4; ++i) d[4 + i] = mb.motion_vectors[i];
  d[8] = (uint32_t{mb.picture_coding_type} << 18) | (uint32_t{mb.picture_structure} << 16);
  d[9] = (mb.mb_y << 20) | (mb.mb_x << 4);
  for (uint32_t i = 0; i < kMediaIsInlineDwords; ++i) out[i] = d[i];
  return MemStatus::Ok;
}

// --- 2.9

MemStatus emit_media_object_ex(Group group, const MediaObjectExDesc& d, IntelMemCommandWriter& w) {
  const GenIndex gen = gen_index(group);
  if (!media_extended(group)) [[unlikely]] return MemStatus::Unsupported;
  if (d.mode == MediaMode::Vld || d.mode == MediaMode::Is) [[unlikely]] return MemStatus::BadArgument;
  if (!media_mode_supported(group, d.mode)) [[unlikely]] return MemStatus::Unsupported;
  if (d.use_scoreboard && !media_scoreboard(group)) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t inline_dwords = d.inline_data.size();
  if (inline_dwords == 0 || d.selector >= kMaxInterfaceDescriptors || d.indirect_start >= kMediaIndirectStartLimit) [[unlikely]]
    return MemStatus::BadArgument;
  const uint32_t unit = d.mode == MediaMode::AvcMc ? 32u : 4u;
  if ((d.indirect_bytes & (unit - 1u)) != 0 || (d.indirect_bytes == 0 && d.indirect_start != 0)) [[unlikely]] return MemStatus::BadArgument;
  if (inline_dwords > kMediaPayloadBytes / 4 || d.indirect_bytes > kMediaPayloadBytes - inline_dwords * 4) [[unlikely]]
    return MemStatus::BadArgument;
  if (!d.use_scoreboard && (d.x != 0 || d.y != 0 || d.colour != 0)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t dwords = 4 + inline_dwords;
  if (!w.room(dwords)) [[unlikely]] return MemStatus::NoSpace;
  namespace f = media::MediaObjectEx;
  uint32_t dw[4] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  const uint8_t mask = d.use_scoreboard ? d.mask : 0;
  p.raw(0, media::kMediaObjectExHeader | (dwords - 2u))
      .set(f::kScoreboardMaskHigh, mask >> 4)
      .set(f::kScoreboardColour, d.colour)
      .set(f::kScoreboardY, d.y)
      .set(f::kScoreboardMaskLow, mask & 15u)
      .set(f::kScoreboardX, d.x)
      .set(f::kInterfaceDescriptorSelector, d.selector)
      .flag(f::kUseScoreboard, d.use_scoreboard)
      .flag(f::kThreadSynchronisation, d.thread_sync)
      .set(f::kIndirectDataLengthInBytes, d.indirect_bytes)
      .set(f::kIndirectDataStart, d.indirect_start);
  if (dwords - 2u > 0xFFFFu) [[unlikely]] p.fail();
  if (!p.ok()) [[unlikely]] return MemStatus::BadArgument;
  if (!w.emit(ArrayView<const uint32_t>(dw)) || !w.emit(d.inline_data)) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

// --- 2.2

MemStatus build_empty_sf_state(Group group, ArrayView<uint32_t> out) {
  const GenIndex gen = gen_index(group);
  if (gen == GenIndex::Ironlake) [[unlikely]] return MemStatus::Unsupported;   // the erratum is before Ironlake only
  const uint32_t n = sf_state_dwords(gen);
  if (out.size() != n || n > 16) [[unlikely]] return MemStatus::BadArgument;
  uint32_t dw[16] = {};
  Packer p(ArrayView<uint32_t>(dw, n), gen);
  p.set(state::SfState::kNumberOfUrbEntries, 0);
  return finish_state(p, ArrayView<const uint32_t>(dw, n), out);
}

namespace {

uint32_t urb_fence_dword(GenIndex gen, bool three_d, uint32_t vfe_fence, uint32_t cs_fence, uint32_t (&fence)[kUrbFenceDwords], bool* ok) {
  Packer p(ArrayView<uint32_t>(fence), gen);
  namespace f = cmd::UrbFence;
  p.raw(0, f::kHeader[gen_slot(gen)]);
  if (three_d) {
    // The 3D sections emptied: VS, GS, CLIP and SF reallocated to nothing.
    p.flag(f::kVsUnitUrbReallocationRequest, true)
        .flag(f::kGsUnitUrbReallocationRequest, true)
        .flag(f::kClipUnitUrbReallocationRequest, true)
        .flag(f::kSfUnitUrbReallocationRequest, true);
  } else {
    p.flag(f::kVfeUnitUrbReallocationRequest, true)
        .flag(f::kCsUnitUrbReallocationRequest, true)
        .set(f::kVfeFence, vfe_fence)
        .set(f::kCsFence, cs_fence);
  }
  *ok = p.ok();
  return kUrbFenceDwords;
}

bool emit_fence(GenIndex gen, bool three_d, const MediaUrbLayout& urb, uint64_t batch_offset, IntelMemCommandWriter& local) {
  const uint32_t padding = urb_fence_padding(batch_offset + local.count());
  for (uint32_t i = 0; i < padding; ++i)
    if (!local.emit(intel_mem::cmd::kMiNoop)) [[unlikely]] return false;
  uint32_t fence[kUrbFenceDwords] = {};
  bool ok = true;
  (void)urb_fence_dword(gen, three_d, urb.vfe_fence, urb.cs_fence, fence, &ok);
  return ok && local.emit(ArrayView<const uint32_t>(fence));
}

bool emit_cache_mode1(bool after, IntelMemCommandWriter& local) {
  // Quirk 48: CACHE_MODE_1 bit 12 (masked, mask in bit 28) set before PIPELINE_SELECT media and cleared after it, as the companion gives
  // the values 0x10000000 before and 0x10001000 after.
  const uint32_t value = (reg::kCacheMode1VertexCache << 16) | (after ? reg::kCacheMode1VertexCache : 0u);
  const uint32_t d[3] = {cmd::MiLoadRegisterImm::kHeader[0], reg::kCacheMode1, value};
  return local.emit(ArrayView<const uint32_t>(d));
}

}  // namespace

MemStatus emit_media_pipeline(Group group, const MediaPipelineSetup& s, uint64_t batch_dword_offset, IntelMemCommandWriter& w) {
  const GenIndex gen = gen_index(group);
  const bool quirk48 = quirk_applies(kQuirkMediaSwitchVertexCache, group, false, false);
  const bool empty_3d = s.from_3d && gen != GenIndex::Ironlake;
  const MediaUrb& u = s.urb.urb;
  // Checks first: nothing is written on a refusal.
  if (s.vfe_state == 0 || !aligned(s.vfe_state, kVfeStateAlignment) || !aligned(s.extended_state, 32) || u.vfe_entries == 0) [[unlikely]]
    return MemStatus::BadArgument;
  if (s.curbe.valid && (u.cs_entries == 0 || s.curbe.units != u.cs_rows)) [[unlikely]] return MemStatus::BadArgument;
  if (!s.curbe.valid && (s.curbe.address != 0 || s.curbe.units != 0)) [[unlikely]] return MemStatus::BadArgument;
  if (quirk48 && (s.loader_buffer == 0 || s.loader_bytes == 0)) [[unlikely]] return MemStatus::BadArgument;
  if (!s.write_sip && s.sip != 0) [[unlikely]] return MemStatus::BadArgument;

  uint32_t scratch[kPipelineScratchDwords] = {};
  IntelMemCommandWriter local{ArrayView<uint32_t>(scratch)};
  const uint64_t base = batch_dword_offset + w.count();
  // Step 1.
  MemStatus st = mi_flush(gen, 0, local);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (empty_3d) {
    st = emit_pipelined_pointers(gen, s.transition_bases, s.transition, local);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    if (!emit_fence(gen, true, s.urb, base, local)) [[unlikely]] return MemStatus::BadArgument;
  }
  if (quirk48 && !emit_cache_mode1(false, local)) [[unlikely]] return MemStatus::NoSpace;
  // Step 2.
  uint32_t select[1] = {};
  Packer sp(ArrayView<uint32_t>(select), gen);
  sp.raw(0, cmd::PipelineSelect::kHeader[gen_slot(gen)]).set(cmd::PipelineSelect::kPipelineSelection, 1);
  if (!sp.ok() || !local.emit(ArrayView<const uint32_t>(select))) [[unlikely]] return MemStatus::BadArgument;
  if (quirk48 && !emit_cache_mode1(true, local)) [[unlikely]] return MemStatus::NoSpace;
  // Step 3: the one URB_FENCE of the sequence.
  if (!emit_fence(gen, false, s.urb, base, local)) [[unlikely]] return MemStatus::BadArgument;
  // Step 4.
  st = emit_state_base_address(gen, s.bases, local);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  st = emit_media_state_pointers(gen, s.extended_state, s.vfe_state, local);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t cs[2] = {};
  Packer cp(ArrayView<uint32_t>(cs), gen);
  cp.raw(0, cmd::CsUrbState::kHeader[gen_slot(gen)])
      .set(cmd::CsUrbState::kNumberOfUrbEntries, u.cs_entries)
      .set(cmd::CsUrbState::kUrbEntryAllocationSize, u.cs_rows == 0 ? 0u : u.cs_rows - 1u);
  st = emit_local(cp, ArrayView<const uint32_t>(cs), local);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (s.write_sip) {
    uint32_t sip[2] = {};
    Packer pp(ArrayView<uint32_t>(sip), gen);
    pp.raw(0, cmd::StateSip::kHeader[gen_slot(gen)]).address(cmd::StateSip::kSystemInstructionPointer, s.sip);
    st = emit_local(pp, ArrayView<const uint32_t>(sip), local);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  if (quirk48) {
    // The media indirect loader's vertex state (965G B/C, 965GM): one buffer of pitch 0x20, two elements of source format 0x002 at the
    // two 16-byte halves of an entry.
    VertexBuffer vb;
    vb.index = 0;
    vb.pitch = 0x20;
    vb.address = s.loader_buffer;
    vb.size = s.loader_bytes;
    st = emit_vertex_buffers(gen, ArrayView<const VertexBuffer>(&vb, 1), local);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    VertexAttribute elements[2];
    for (uint32_t i = 0; i < 2; ++i) {
      elements[i].buffer = 0;
      elements[i].offset = 16 * i;
      elements[i].format = 0x002;
      elements[i].components = 4;
      elements[i].integer = true;
    }
    VertexElementsRequest ve;
    ve.attributes = ArrayView<const VertexAttribute>(elements);
    st = emit_vertex_elements(gen, ve, local);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  // Step 5.
  if (s.curbe.valid) {
    st = emit_constant_buffer(gen, true, s.curbe.address, s.curbe.units, local);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  if (!local.ok()) [[unlikely]] return MemStatus::BadArgument;
  if (!w.emit(local.written())) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus emit_media_state_change(GenIndex gen, uint32_t extended, uint32_t vfe, IntelMemCommandWriter& w) {
  if (vfe == 0 || !aligned(vfe, 32) || !aligned(extended, 32)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(1 + media::kMediaStatePointersDwords)) [[unlikely]] return MemStatus::NoSpace;
  MemStatus st = mi_flush(gen, 0, w);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return emit_media_state_pointers(gen, extended, vfe, w);
}

MemStatus emit_return_to_3d(GenIndex gen, IntelMemCommandWriter& w) {
  if (!w.room(2)) [[unlikely]] return MemStatus::NoSpace;
  MemStatus st = mi_flush(gen, 0, w);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (!w.emit(cmd::PipelineSelect::kHeader[gen_slot(gen)])) [[unlikely]] return MemStatus::NoSpace;   // pipeline 0 = 3D
  return MemStatus::Ok;
}

// --- 3.1

MemStatus build_vld_state(Group group, const VldPicture& v, ArrayView<uint32_t> out) {
  const GenIndex gen = gen_index(group);
  if (!media_mode_supported(group, MediaMode::Vld)) [[unlikely]] return MemStatus::Unsupported;
  if (v.picture_structure < 1 || v.picture_structure > 3 || v.picture_coding_type < 1 || v.picture_coding_type > 3) [[unlikely]]
    return MemStatus::BadArgument;
  if (!nibbles_fit(v.remap, 16)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t high = nibbles(v.remap + 8);
  // Selectors 8..15 exist for frame pictures only; on the 965GM their dword is reserved (erratum).
  if (high != 0 && (v.picture_structure != 3 || group == Group::I965GM)) [[unlikely]] return MemStatus::BadArgument;
  namespace f = media::VldState;
  uint32_t dw[kVldStateDwords] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  p.set(f::kFCode11, v.f_code[1][1])
      .set(f::kFCode10, v.f_code[1][0])
      .set(f::kFCode01, v.f_code[0][1])
      .set(f::kFCode00, v.f_code[0][0])
      .set(f::kIntraDcPrecision, v.intra_dc_precision)
      .set(f::kPictureStructure, v.picture_structure)
      .flag(f::kTopFieldFirst, v.top_field_first)
      .flag(f::kFramePredFrameDct, v.frame_pred_frame_dct)
      .flag(f::kConcealmentMotionVectors, v.concealment_motion_vectors)
      .flag(f::kQScaleType, v.q_scale_type)
      .flag(f::kIntraVlcFormat, v.intra_vlc_format)
      .flag(f::kAlternateScan, v.alternate_scan)
      .set(f::kPictureCodingType, v.picture_coding_type)
      .set(f::kRemapTableLow, nibbles(v.remap))
      .set(f::kRemapTableHigh, high);
  return finish_state(p, ArrayView<const uint32_t>(dw), out);
}

MemStatus emit_vld_slice(Group group, const VldSlice& s, IntelMemCommandWriter& w) {
  const GenIndex gen = gen_index(group);
  if (!media_mode_supported(group, MediaMode::Vld)) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t skip = s.macroblock_offset_bits / 8u;
  if (s.slice_bytes <= skip || s.slice_bytes - skip > kMediaVldMaxSliceBytes) [[unlikely]] return MemStatus::BadArgument;
  if (s.slice_offset > kMediaIndirectStartLimit - 1u - skip) [[unlikely]] return MemStatus::BadArgument;
  if (s.quantiser_scale_code == 0) [[unlikely]] return MemStatus::BadArgument;
  namespace f = media::MediaObjectVld;
  uint32_t dw[kVldSliceDwords] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  p.raw(0, media::kMediaObjectHeader | (kVldSliceDwords - 2u))
      .raw(1, 0)   // the VFE picks the kernel through VLD_STATE's remap table
      .set(f::kSliceDataLengthInBytes, s.slice_bytes - skip)
      .set(f::kSliceDataStart, s.slice_offset + skip)
      .set(f::kSliceHorizontalPosition, s.horizontal)
      .set(f::kSliceVerticalPosition, s.vertical)
      .set(f::kMacroblockCount, s.macroblocks)
      .set(f::kBitOffset, s.macroblock_offset_bits & 7u)
      .set(f::kQuantiserScaleCode, s.quantiser_scale_code);
  return emit_local(p, ArrayView<const uint32_t>(dw), w);
}

// --- 4.1

MemStatus read_bsd_errors(Group group, IntelGen4Mmio& mmio, BsdErrors* out) {
  if (!is_bsd_group(group)) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t status = mmio.read32(kAvcBsdErrorStatus);
  const uint32_t count = mmio.read32(kAvcBsdErrorCount);
  if (status == 0xFFFFFFFFu && count == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  BsdErrors e;
  e.premature_completion = (status >> 3) & 1u;
  e.mv_out_of_range = (status >> 2) & 1u;
  e.vld = (status >> 1) & 1u;
  e.bsd = status & 1u;
  e.count = count & 0xFFFu;
  if ((status & 0xFu) != 0) mmio.write32(kAvcBsdErrorStatus, status & 0xFu);
  *out = e;
  return MemStatus::Ok;
}

// --- 4.2 to 4.7

MemStatus emit_bsd_ind_obj_base(Group group, uint32_t base, uint32_t upper_bound, IntelMemCommandWriter& w) {
  if (!is_bsd_group(group)) [[unlikely]] return MemStatus::Unsupported;
  if (!aligned(base, 4096) || !aligned(upper_bound, 4096) || (upper_bound != 0 && upper_bound <= base)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t d[3] = {media::bsd_header(media::kBsdIndObjBaseAddrSub, 3), base, upper_bound};
  if (!w.emit(ArrayView<const uint32_t>(d))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus emit_avc_bsd_img_state(Group group, const AvcPicture& a, IntelMemCommandWriter& w) {
  const GenIndex gen = gen_index(group);
  if (!is_bsd_group(group)) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t mbs = a.width_mb * a.height_mb;
  if (a.width_mb == 0 || a.height_mb == 0 || a.width_mb > 255 || a.height_mb > 255 || mbs >= 0x8000) [[unlikely]] return MemStatus::BadArgument;
  if (a.chroma_qp_offset < -12 || a.chroma_qp_offset > 12 || a.second_chroma_qp_offset < -12 || a.second_chroma_qp_offset > 12) [[unlikely]]
    return MemStatus::BadArgument;
  if (a.chroma_format > 1) [[unlikely]] return MemStatus::Unsupported;   // 4:2:2 and 4:4:4 are not decoded (4.3)
  // A field picture has a field structure and the reverse; MBAFF only in frame pictures of a stream with field macroblocks.
  const bool field = a.structure != AvcStructure::Frame;
  if (field != a.field_pic || (a.mbaff && (field || a.frame_mbs_only))) [[unlikely]] return MemStatus::BadArgument;
  namespace f = media::AvcBsdImgState;
  uint32_t dw[6] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  p.raw(0, media::bsd_header(media::kAvcBsdImgStateSub, 6))
      .set(f::kFrameSizeInMacroblocks, mbs)
      .set(f::kFrameHeightInMacroblocks, a.height_mb)
      .set(f::kFrameWidthInMacroblocks, a.width_mb)
      .set_signed(f::kSecondChromaQpOffset, a.second_chroma_qp_offset)
      .set_signed(f::kChromaQpOffset, a.chroma_qp_offset)
      .flag(f::kIldbDataSpecialScanOrder, a.ildb_special_scan)
      .flag(f::kAvcItCommandSpecialScanOrder, a.it_command_special_scan)
      .flag(f::kAvcItDataSpecialScanOrder, a.it_data_special_scan)
      .flag(f::kMonochromeWeightTableMode, true)   // 4.3: the working driver always sets it (a hardware requirement)
      .flag(f::kScalingMatricesPresent, a.scaling_matrices)
      .set(f::kPictureStructure, static_cast<uint32_t>(a.structure))
      .set(f::kFrameStoreId, a.frame_store)
      .set(f::kResidualDataOffset, a.residual_offset)
      .flag(f::kThreadSynchronisationOverwrite, a.thread_sync_overwrite)
      .flag(f::kThreadSynchronisation, a.thread_sync)
      .flag(f::kSixteenMotionVectors, a.sixteen_mvs)
      .set(f::kChromaFormatIdc, a.chroma_format)
      .flag(f::kIldbDataWriteEnable, a.ildb_write)
      .flag(f::kEntropyMode, a.cabac)
      .flag(f::kNonReferencePicture, a.non_reference)
      .flag(f::kConstrainedIntraPred, a.constrained_intra)
      .flag(f::kDirect8x8Inference, a.direct_8x8)
      .flag(f::kTransform8x8Mode, a.transform_8x8)
      .flag(f::kFrameMbsOnly, a.frame_mbs_only)
      .flag(f::kMbaff, a.mbaff)
      .flag(f::kFieldPic, a.field_pic)
      .set(f::kObjectHeader, a.object_header);
  return emit_local(p, ArrayView<const uint32_t>(dw), w);
}

MemStatus emit_avc_bsd_qm_state(Group group, const AvcScalingLists& q, IntelMemCommandWriter& w) {
  if (!is_bsd_group(group)) [[unlikely]] return MemStatus::Unsupported;
  if ((q.present & q.use_default) != 0) [[unlikely]] return MemStatus::BadArgument;   // a list is either sent or the default
  constexpr uint32_t kMatrixBytes = 6 * 16 + 2 * 64;
  uint8_t bytes[kMatrixBytes] = {};
  uint32_t used = 0;
  for (uint32_t list = 0; list < 8; ++list) {
    if ((q.present & (1u << list)) == 0) continue;
    const uint8_t* src = list < 6 ? q.list4x4[list] : q.list8x8[list - 6];
    const uint32_t n = list < 6 ? 16u : 64u;
    for (uint32_t i = 0; i < n; ++i) bytes[used + i] = src[i];
    used += n;
  }
  const uint32_t dwords = 2 + used / 4;
  if (dwords - 2u > 0x38u) [[unlikely]] return MemStatus::BadArgument;
  // The matrices in byte order: byte k in bits 8 * (k % 4) of dword k / 4 (the command stream is little-endian).
  uint32_t dw[2 + kMatrixBytes / 4] = {};
  for (uint32_t k = 0; k < used; ++k) dw[2 + k / 4] |= uint32_t{bytes[k]} << (8 * (k % 4));
  dw[0] = media::bsd_header(media::kAvcBsdQmStateSub, dwords);
  dw[1] = (uint32_t{q.use_default} << 8) | q.present;
  if (!w.emit(ArrayView<const uint32_t>(dw, dwords))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus emit_avc_bsd_slice_state(Group group, const AvcSliceTables& t, AvcWeight128* weight128, IntelMemCommandWriter& w) {
  if (!is_bsd_group(group)) [[unlikely]] return MemStatus::Unsupported;
  constexpr uint32_t kRefStart[2] = {2, 10};
  constexpr uint32_t kWeightStart[2] = {18, 66};
  uint32_t end = 0;
  for (uint32_t l = 0; l < 2; ++l) {
    if (t.ref_present[l] && kRefStart[l] + 8 > end) end = kRefStart[l] + 8;
    if (t.weight_present[l]) end = kWeightStart[l] + 48;
  }
  if (end == 0) [[unlikely]] return MemStatus::BadArgument;
  AvcWeight128 masks;
  uint32_t dw[114] = {};
  for (uint32_t l = 0; l < 2; ++l) {
    for (uint32_t i = 0; i < 8; ++i) dw[kRefStart[l] + i] = 0xFFFFFFFFu;   // absent lists: non-existing references
    if (t.ref_present[l]) {
      for (uint32_t i = 0; i < 32; ++i) {
        const uint32_t shift = 8 * (i % 4);
        dw[kRefStart[l] + i / 4] = (dw[kRefStart[l] + i / 4] & ~(0xFFu << shift)) | (uint32_t{t.ref[l][i]} << shift);
      }
    }
    if (!t.weight_present[l]) continue;
    for (uint32_t r = 0; r < 32; ++r) {
      for (uint32_t c = 0; c < 3; ++c) {
        const AvcWeight& wt = t.weights[l][r][c];
        if (wt.weight < -128 || wt.weight > 128) [[unlikely]] return MemStatus::BadArgument;
        uint32_t weight_byte = static_cast<uint8_t>(wt.weight);
        if (wt.weight == 128) {
          // 4.5: 128 does not fit the byte. Ironlake takes the bitmasks of AVC_BSD_OBJECT; G4X has no documented remapping.
          if (group != Group::Ironlake) [[unlikely]] return MemStatus::Unsupported;
          weight_byte = 0;
          if (c == 0) masks.luma[l] |= 1u << r;
          else masks.chroma[l] |= 1u << r;
        }
        const uint32_t value = (weight_byte << 8) | static_cast<uint8_t>(wt.offset);
        const uint32_t index = r * 3 + c;   // 16-bit values, two per dword
        dw[kWeightStart[l] + index / 2] |= value << (16 * (index % 2));
      }
    }
  }
  dw[0] = media::bsd_header(media::kAvcBsdSliceStateSub, end);
  dw[1] = (uint32_t{t.weight_present[1]} << 3) | (uint32_t{t.weight_present[0]} << 2) | (uint32_t{t.ref_present[1]} << 1) |
          uint32_t{t.ref_present[0]};
  if (end - 2u > 0xD0u) [[unlikely]] return MemStatus::BadArgument;
  if (!w.emit(ArrayView<const uint32_t>(dw, end))) [[unlikely]] return MemStatus::NoSpace;
  if (weight128) *weight128 = masks;
  return MemStatus::Ok;
}

MemStatus emit_avc_bsd_buf_base_state(Group group, const AvcBuffers& b, IntelMemCommandWriter& w) {
  const GenIndex gen = gen_index(group);
  if (!is_bsd_group(group)) [[unlikely]] return MemStatus::Unsupported;
  if (b.bsd_row_store == 0 || b.mpr_row_store == 0 || b.it_commands == 0 || b.it_data == 0) [[unlikely]] return MemStatus::BadArgument;
  namespace f = media::AvcBsdBufBaseState;
  uint32_t dw[74] = {};
  Packer p(ArrayView<uint32_t>(dw), gen);
  p.raw(0, media::bsd_header(media::kAvcBsdBufBaseStateSub, 74))
      .address(f::kBsdRowStoreBuffer, b.bsd_row_store)
      .address(f::kMprRowStoreBuffer, b.mpr_row_store)
      .address(f::kAvcItCommandBuffer, b.it_commands)
      .address(f::kAvcItDataBuffer, b.it_data)
      .set(f::kAvcItDataWriteOffset, b.it_data_offset_lines)
      .address(f::kIldbDataBuffer, b.ildb)
      .address(f::kDirectMvWriteTop, b.direct_mv_top)
      .address(f::kDirectMvWriteBottom, b.direct_mv_bottom);
  for (uint32_t i = 0; i < f::kDirectMvRead.count; ++i) {
    if (!aligned(b.direct_mv_read[i], 1u << f::kDirectMvRead.shift)) [[unlikely]] p.fail();
    dw[f::kDirectMvRead.first + i] = b.direct_mv_read[i];
  }
  for (uint32_t i = 0; i < f::kPocList.count; ++i) dw[f::kPocList.first + i] = static_cast<uint32_t>(b.poc[i]);
  return emit_local(p, ArrayView<const uint32_t>(dw), w);
}

uint32_t avc_bsd_object_dwords(Group group) { return media::kAvcBsdObjectDwords[gen_slot(gen_index(group))]; }

MemStatus emit_avc_bsd_object(Group group, const AvcSlice& s, IntelMemCommandWriter& w) {
  const GenIndex gen = gen_index(group);
  if (!is_bsd_group(group)) [[unlikely]] return MemStatus::Unsupported;
  if (s.data_bytes == 0 || s.data_bytes >= (1u << 22) || s.data_start >= kMediaIndirectStartLimit || s.first_mb_bit > 7) [[unlikely]]
    return MemStatus::BadArgument;
  if (s.cabac && s.first_mb_bit != 0) [[unlikely]] return MemStatus::BadArgument;   // CABAC slice data is byte aligned
  const bool p_or_b = s.type != AvcSliceType::I;
  if (s.num_ref_l0 > 32 || s.num_ref_l1 > 32 || (!p_or_b && s.num_ref_l0 != 0) || (s.type != AvcSliceType::B && s.num_ref_l1 != 0)) [[unlikely]]
    return MemStatus::BadArgument;
  const uint8_t max_weighted = s.type == AvcSliceType::B ? 2 : (s.type == AvcSliceType::P ? 1 : 0);
  if (s.weighted_prediction > max_weighted || s.deblocking_idc > 2 || s.cabac_init_idc > 2 || s.qp > 51) [[unlikely]] return MemStatus::BadArgument;
  if (s.beta_offset_div2 < -6 || s.beta_offset_div2 > 6 || s.alpha_offset_div2 < -6 || s.alpha_offset_div2 > 6) [[unlikely]] return MemStatus::BadArgument;
  const bool masks = (s.weight128.luma[0] | s.weight128.luma[1] | s.weight128.chroma[0] | s.weight128.chroma[1]) != 0;
  if (masks && group != Group::Ironlake) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t dwords = avc_bsd_object_dwords(group);
  namespace f = media::AvcBsdObject;
  uint32_t dw[16] = {};
  Packer p(ArrayView<uint32_t>(dw, dwords), gen);
  // The num_ref_idx fields are 6 bits wide: the counts go in as they are (1..32).
  p.raw(0, media::bsd_header(media::kAvcBsdObjectSub, dwords))
      .set(f::kSliceDataLengthInBytes, s.data_bytes)
      .set(f::kSliceDataStart, s.data_start)
      .flag(f::kConcealmentMethod, s.conceal_from_reference)
      .flag(f::kInitCurrentMacroblock, s.init_current_mb)
      .set(f::kRewindCountForConcealment, s.rewind)
      .set(f::kConcealmentPicture, s.conceal_picture)
      .flag(f::kInterruptOnPrematureCompletion, s.interrupt_premature)
      .flag(f::kInterruptOnMvOutOfRange, s.interrupt_mv_range)
      .flag(f::kInterruptOnEntropyError, s.interrupt_entropy)
      .flag(f::kInterruptOnMacroblockHeaderError, s.interrupt_mb_header)
      .set(f::kSliceType, static_cast<uint32_t>(s.type))
      .set(f::kNumRefIdxL1, s.num_ref_l1)
      .set(f::kNumRefIdxL0, s.num_ref_l0)
      .set(f::kChromaLog2WeightDenom, s.chroma_log2_denom)
      .set(f::kLumaLog2WeightDenom, s.luma_log2_denom)
      .set(f::kWeightedPrediction, s.weighted_prediction)
      .flag(f::kDirectPrediction, s.direct_spatial)
      .set(f::kDisableDeblockingFilterIdc, s.deblocking_idc)
      .set(f::kCabacInitIdc, s.cabac_init_idc)
      .set(f::kSliceQp, s.qp)
      .set_signed(f::kSliceBetaOffsetDiv2, s.beta_offset_div2)
      .set_signed(f::kSliceAlphaC0OffsetDiv2, s.alpha_offset_div2)
      .set(f::kSliceVerticalPosition, s.vertical)
      .set(f::kSliceHorizontalPosition, s.horizontal)
      .set(f::kFirstMacroblockNumber, s.first_mb)
      .flag(f::kAlternativeSkipDecoding, true)   // 4.7: the working driver always sets it
      .set(f::kFirstByteValidBits, 7u - s.first_mb_bit)
      .set(f::kLumaL0Weight128, s.weight128.luma[0])
      .set(f::kLumaL1Weight128, s.weight128.luma[1])
      .set(f::kChromaL0Weight128, s.weight128.chroma[0])
      .set(f::kChromaL1Weight128, s.weight128.chroma[1]);
  return emit_local(p, ArrayView<const uint32_t>(dw, dwords), w);
}

MemStatus emit_avc_phantom_slice(Group group, uint32_t picture_mbs, bool field, IntelMemCommandWriter& w) {
  const GenIndex gen = gen_index(group);
  if (!is_bsd_group(group)) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t count = field ? picture_mbs / 2u : picture_mbs;
  if (count == 0) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t dwords = avc_bsd_object_dwords(group);
  uint32_t dw[16] = {};
  Packer p(ArrayView<uint32_t>(dw, dwords), gen);
  // 4.2 step 5: everything 0 except dword 6, the macroblock count (the working driver's value; the PRM says count + 1).
  p.raw(0, media::bsd_header(media::kAvcBsdObjectSub, dwords)).raw(6, count);
  if (count > 0x7FFFu) [[unlikely]] p.fail();
  return emit_local(p, ArrayView<const uint32_t>(dw, dwords), w);
}

MemStatus avc_buffer_sizes(uint32_t width_mb, uint32_t height_mb, bool mbaff, bool field, bool scoreboard, AvcBufferSizes* out) {
  if (width_mb == 0 || height_mb == 0 || width_mb > 128 || height_mb > 255) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t mbs = width_mb * height_mb;
  AvcBufferSizes s;
  // 4.6 counts in the GPU's 64-byte cache lines (a hardware unit, not the CPU's line size): 1.5 or 0.75 lines per macroblock column
  // for the BSD row store, 1 or 0.5 for the MPR row store, rounded up to whole lines.
  s.bsd_row_store = gpu_lines(width_mb * (mbaff ? 96u : 48u));
  s.mpr_row_store = gpu_lines(width_mb * (mbaff ? 64u : 32u));
  s.it_commands = mbs * 64u * (scoreboard ? 2u : 1u) + 8u;
  s.it_data = mbs * 2048u * (field ? 2u : 1u);
  s.ildb = mbs * 128u;
  s.direct_mv = 128u * height_mb * 64u;
  *out = s;
  return MemStatus::Ok;
}

MemStatus finish_avc_it_commands(ArrayView<uint32_t> buffer, uint32_t picture_mbs, bool scoreboard, uint32_t* first_slot) {
  constexpr uint32_t kSlotDwords = 16;   // 64 bytes per macroblock
  if (picture_mbs == 0 || picture_mbs > 0x8000u) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t slots = picture_mbs * kSlotDwords;
  const uint32_t start = scoreboard ? slots : 0u;   // with the scoreboard the first half holds the scoreboard kernel's output
  if (buffer.size() < start + slots + 2u) [[unlikely]] return MemStatus::BadArgument;
  buffer[start + slots] = intel_mem::cmd::kMiBatchBufferEnd;
  buffer[start + slots + 1] = intel_mem::cmd::kMiNoop;
  *first_slot = start * 4u;
  return MemStatus::Ok;
}

MemStatus emit_avc_it_jump(GenIndex gen, uint32_t address, IntelMemCommandWriter& w) {
  if (address == 0 || !aligned(address, 64)) [[unlikely]] return MemStatus::BadArgument;
  const uint16_t version = gen == GenIndex::Gen4 ? 400 : (gen == GenIndex::G4x ? 450 : 500);
  intel_mem::IntelMemCommands commands(version);
  return commands.batch_buffer_start(w, address, intel_mem::BatchMode::User);
}

}  // namespace hardware::intel_gen4
