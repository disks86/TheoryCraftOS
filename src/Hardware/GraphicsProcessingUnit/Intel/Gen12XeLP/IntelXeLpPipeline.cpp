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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPipeline.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPackets.hpp"

namespace hardware::intel_xelp {

using intel_mem::MemStatus;
using namespace xcmd;

namespace {

constexpr uint64_t kAddressLimit = uint64_t{1} << 48;
constexpr uint32_t kDw0Allowed = kPc0HdcPipelineFlush | kPc0L3ReadOnlyInvalidate;

// The largest sequence emit_context_startup writes (counted generously): it is built here first, then copied whole.
constexpr uint32_t kStartupDwords = 256;

[[nodiscard]] MemStatus copy_out(IntelMemCommandWriter& w, const IntelMemCommandWriter& local) {
  if (!local.ok()) [[unlikely]] return MemStatus::NoSpace;
  const ArrayView<const uint32_t> dwords = local.written();
  if (!w.room(dwords.size())) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  return w.emit(dwords) ? MemStatus::Ok : MemStatus::NoSpace;
}

template <uint64_t N>
[[nodiscard]] MemStatus put(IntelMemCommandWriter& w, const uint32_t (&dwords)[N]) {
  if (!w.room(N)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  return w.emit(ArrayView<const uint32_t>(dwords, N)) ? MemStatus::Ok : MemStatus::NoSpace;
}

bool pipe_control_ok(const XeLpPipeControl& pc) {
  if ((pc.dword0 & ~kDw0Allowed) != 0 || (pc.flags & kPcGgtt) != 0) return false;
  if ((pc.flags & kPcPostSyncMask) != 0 && (pc.address & 7) != 0) return false;
  if (pc.ggtt && (pc.flags & kPcStoreDataIndex) != 0) return false;
  return pc.address < kAddressLimit;
}

// The PIPE_CONTROL dwords (the wave 1 shape of emit_pipe_control, with the L3 read-only invalidate of dword 0 allowed too).
void encode_pipe_control(const XeLpPipeControl& pc, uint32_t (&out)[6]) {
  out[0] = pkt::pipe_control::kHeader | pc.dword0;
  out[1] = pc.flags | (pc.ggtt ? kPcGgtt : 0u);
  out[2] = static_cast<uint32_t>(pc.address);
  out[3] = static_cast<uint32_t>(pc.address >> 32);
  out[4] = static_cast<uint32_t>(pc.value);
  out[5] = static_cast<uint32_t>(pc.value >> 32);
}

bool alder_or_raptor(const XeLpFeatures& features) { return features.alder_lake_s_family || features.alder_lake_p_family; }

[[nodiscard]] MemStatus lri(IntelMemCommandWriter& w, uint32_t offset, uint32_t value) { return emit_lri(w, offset, value); }

// The 16ths of a pixel of the standard sample positions (docs/Hardware/Intel/Gen9Skylake.md 11.4, which Gen12XeLP.md 11.1 calls "the
// standard positions"): x then y, sample 0 first.
struct Position {
  uint8_t x, y;
};
constexpr Position k1x[] = {{8, 8}};
constexpr Position k2x[] = {{12, 12}, {4, 4}};
constexpr Position k4x[] = {{6, 2}, {14, 6}, {2, 10}, {10, 14}};
constexpr Position k8x[] = {{9, 5}, {7, 11}, {13, 9}, {5, 3}, {3, 13}, {1, 7}, {11, 15}, {15, 1}};
constexpr Position k16x[] = {{9, 9}, {7, 5}, {5, 10}, {12, 7}, {3, 6}, {10, 13}, {13, 11}, {11, 3},
                             {6, 14}, {8, 1}, {4, 2}, {2, 12}, {0, 8}, {15, 4}, {14, 15}, {1, 0}};

// The packet's position nibbles: sample s of a mode at (dword, shift of Y; X follows at shift + 4).
struct Slot {
  uint8_t dword, shift;
};
// 16x: dwords 1-4, 4 samples per dword. 8x: samples 4-7 in dword 5, 0-3 in dword 6. 4x: dword 7. 2x: dword 8 bits 15:0; 1x dword 8 bits 23:16.
constexpr Slot slot_16x(uint32_t s) { return {static_cast<uint8_t>(1 + s / 4), static_cast<uint8_t>(8 * (s % 4))}; }
constexpr Slot slot_8x(uint32_t s) { return {static_cast<uint8_t>(s < 4 ? 6 : 5), static_cast<uint8_t>(8 * (s % 4))}; }

void place(uint32_t (&packet)[pkt::state3d_sample_pattern::kDwords], Slot slot, Position p) {
  packet[slot.dword] |= (uint32_t{p.y} << slot.shift) | (uint32_t{p.x} << (slot.shift + 4));
}

}  // namespace

// ---------------------------------------------------------------- PIPE_CONTROL rules

XeLpPipeControl corrected_pipe_control(const XeLpPipeControl& pc) {
  XeLpPipeControl out = pc;
  if ((out.flags & kPcDepthCacheFlush) != 0) out.flags |= kPcDepthStall;                  // Wa_1409600907
  if ((out.flags & kPcConstantCacheInvalidate) != 0) out.dword0 |= kPc0HdcPipelineFlush;  // Wa_14010840176
  if ((out.dword0 & kPc0L3ReadOnlyInvalidate) != 0) out.flags |= kPcStateCacheInvalidate; // Wa_14010840176
  return out;
}

bool needs_cs_stall_before_post_sync(const XeLpFeatures& features, XeLpPipeline pipeline, const XeLpPipeControl& pc) {
  return alder_or_raptor(features) && pipeline == XeLpPipeline::Gpgpu && (pc.flags & kPcPostSyncMask) != 0;
}

MemStatus emit_pipe_control_rules(IntelMemCommandWriter& w, const XeLpFeatures& features, XeLpPipeline pipeline, const XeLpPipeControl& pc) {
  if (!pipe_control_ok(pc)) [[unlikely]] return MemStatus::BadArgument;
  const XeLpPipeControl fixed = corrected_pipe_control(pc);
  uint32_t body[6] = {};
  encode_pipe_control(fixed, body);
  if (!needs_cs_stall_before_post_sync(features, pipeline, fixed)) return put(w, body);
  const uint32_t both[12] = {pkt::pipe_control::kHeader, kPcCsStall, 0, 0, 0, 0, body[0], body[1], body[2], body[3], body[4], body[5]};
  return put(w, both);
}

// ---------------------------------------------------------------- 11.1 parts

MemStatus emit_pipeline_select(IntelMemCommandWriter& w, XeLpPipeline pipeline, bool after_render) {
  if (pipeline != XeLpPipeline::Render3d && pipeline != XeLpPipeline::Gpgpu) [[unlikely]] return MemStatus::BadArgument;
  uint32_t flags = kPcCsStall;
  if (pipeline == XeLpPipeline::Gpgpu && after_render) flags |= kPcRenderTargetFlush | kPcDepthCacheFlush | kPcDepthStall;
  uint32_t dwords[7] = {};
  uint32_t* pc = dwords;
  uint32_t body[6] = {};
  encode_pipe_control(XeLpPipeControl{kPc0HdcPipelineFlush, flags, 0, 0, false}, body);
  for (uint32_t i = 0; i < 6; ++i) pc[i] = body[i];
  ArrayView<uint32_t> select(dwords + 6, 1);
  select[0] = pkt::pipeline_select::kHeader;
  if (!put_field(select, pkt::pipeline_select::kMaskBits, 0x13) ||
      !put_field(select, pkt::pipeline_select::kMediaSamplerDOPClockGateEnable, 1) ||
      !put_field(select, pkt::pipeline_select::kPipelineSelection, static_cast<uint32_t>(pipeline))) [[unlikely]]
    return MemStatus::BadArgument;
  return put(w, dwords);
}

MemStatus emit_state_base_address(IntelMemCommandWriter& w, const XeLpFeatures& features, XeLpPipeline pipeline, const XeLpStateBases& bases,
                                  uint64_t scratch_address) {
  namespace sba = pkt::state_base_address;
  if (bases.mocs == 0 || bases.mocs > 0x7f) [[unlikely]] return MemStatus::BadArgument;
  if (scratch_address == 0 || (scratch_address & 7) != 0 || scratch_address >= kAddressLimit) [[unlikely]] return MemStatus::BadArgument;
  uint32_t packet[sba::kDwords] = {};
  packet[0] = sba::kHeader;
  ArrayView<uint32_t> p(packet);
  struct Base {
    Field modify, mocs, address;
    uint64_t value;
  };
  const Base list[] = {
      {sba::kGeneralStateBaseAddressModifyEnable, sba::kGeneralStateMOCS, sba::kGeneralStateBaseAddress, bases.general},
      {sba::kSurfaceStateBaseAddressModifyEnable, sba::kSurfaceStateMOCS, sba::kSurfaceStateBaseAddress, bases.surface},
      {sba::kDynamicStateBaseAddressModifyEnable, sba::kDynamicStateMOCS, sba::kDynamicStateBaseAddress, bases.dynamic},
      {sba::kIndirectObjectBaseAddressModifyEnable, sba::kIndirectObjectMOCS, sba::kIndirectObjectBaseAddress, bases.indirect},
      {sba::kInstructionBaseAddressModifyEnable, sba::kInstructionMOCS, sba::kInstructionBaseAddress, bases.instruction},
      {sba::kBindlessSurfaceStateBaseAddressModifyEnable, sba::kBindlessSurfaceStateMOCS, sba::kBindlessSurfaceStateBaseAddress,
       bases.bindless_surface},
      {sba::kBindlessSamplerStateBaseAddressModifyEnable, sba::kBindlessSamplerStateMOCS, sba::kBindlessSamplerStateBaseAddress,
       bases.bindless_sampler},
  };
  for (const Base& b : list) {
    if (b.value >= kAddressLimit) [[unlikely]] return MemStatus::BadArgument;
    if (!put_field(p, b.modify, 1) || !put_field(p, b.mocs, bases.mocs) || !put_field(p, b.address, b.value)) [[unlikely]]
      return MemStatus::BadArgument;   // a base that is not 4 KiB aligned
  }
  const Field sizes[] = {sba::kGeneralStateBufferSize, sba::kDynamicStateBufferSize, sba::kIndirectObjectBufferSize,
                         sba::kInstructionBufferSize, sba::kBindlessSurfaceStateSize, sba::kBindlessSamplerStateBufferSize};
  const Field size_modify[] = {sba::kGeneralStateBufferSizeModifyEnable, sba::kDynamicStateBufferSizeModifyEnable,
                               sba::kIndirectObjectBufferSizeModifyEnable, sba::kInstructionBufferSizeModifyEnable};
  for (const Field& f : sizes)
    if (!put_field(p, f, kStateBufferSizePages)) [[unlikely]] return MemStatus::BadArgument;
  for (const Field& f : size_modify)
    if (!put_field(p, f, 1)) [[unlikely]] return MemStatus::BadArgument;
  if (!put_field(p, sba::kStatelessDataPortAccessMOCS, bases.mocs)) [[unlikely]] return MemStatus::BadArgument;

  uint32_t space[48] = {};
  IntelMemCommandWriter local{ArrayView<uint32_t>(space)};
  const XeLpPipeControl before{0, kPcRenderTargetFlush | kPcDepthCacheFlush | kPcDcFlush | kPcCsStall | kPcPostSyncImmediate, scratch_address, 0,
                               false};
  const XeLpPipeControl after{0, kPcTextureCacheInvalidate | kPcConstantCacheInvalidate | kPcStateCacheInvalidate | kPcCsStall |
                                     kPcPostSyncImmediate,
                              scratch_address, 0, false};
  MemStatus st = emit_pipe_control_rules(local, features, pipeline, before);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (!local.emit(ArrayView<const uint32_t>(packet, sba::kDwords))) [[unlikely]] return MemStatus::NoSpace;
  st = emit_pipe_control_rules(local, features, pipeline, after);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return copy_out(w, local);
}

MemStatus emit_sample_pattern(IntelMemCommandWriter& w) {
  uint32_t packet[pkt::state3d_sample_pattern::kDwords] = {};
  packet[0] = pkt::state3d_sample_pattern::kHeader;
  for (uint32_t s = 0; s < 16; ++s) place(packet, slot_16x(s), k16x[s]);
  for (uint32_t s = 0; s < 8; ++s) place(packet, slot_8x(s), k8x[s]);
  for (uint32_t s = 0; s < 4; ++s) place(packet, Slot{7, static_cast<uint8_t>(8 * s)}, k4x[s]);
  for (uint32_t s = 0; s < 2; ++s) place(packet, Slot{8, static_cast<uint8_t>(8 * s)}, k2x[s]);
  place(packet, Slot{8, 16}, k1x[0]);
  return put(w, packet);
}

MemStatus emit_push_constant_alloc(IntelMemCommandWriter& w, const XeLpPushConstants& alloc) {
  constexpr uint32_t kHeaders[5] = {pkt::state3d_push_constant_alloc_vs::kHeader, pkt::state3d_push_constant_alloc_hs::kHeader,
                                    pkt::state3d_push_constant_alloc_ds::kHeader, pkt::state3d_push_constant_alloc_gs::kHeader,
                                    pkt::state3d_push_constant_alloc_ps::kHeader};
  uint32_t used = 0;   // bit k: KiB k taken
  uint32_t dwords[10] = {};
  for (uint32_t s = 0; s < 5; ++s) {
    const uint32_t offset = alloc.offset_kib[s], size = alloc.size_kib[s];
    if (size > kPushConstantKib || offset > kPushConstantKib - size) [[unlikely]] return MemStatus::BadArgument;
    if (size != 0) {
      const uint32_t bits = (size == 32 ? ~0u : ((1u << size) - 1)) << offset;
      if ((used & bits) != 0) [[unlikely]] return MemStatus::BadArgument;
      used |= bits;
    }
    ArrayView<uint32_t> p(dwords + 2 * s, 2);
    p[0] = kHeaders[s];
    if (!put_field(p, pkt::state3d_push_constant_alloc_vs::kConstantBufferSize, size) ||
        !put_field(p, pkt::state3d_push_constant_alloc_vs::kConstantBufferOffset, offset)) [[unlikely]]
      return MemStatus::BadArgument;   // an offset of 32 (only with size 0) does not fit the 5-bit field
  }
  return put(w, dwords);
}

MemStatus emit_rhwo_optimization(IntelMemCommandWriter& w, bool disabled) {
  const uint32_t value = masked_field(pkt::common_slice_chicken1::kRCCRHWOOptimizationDisable,
                                      pkt::common_slice_chicken1::kRCCRHWOOptimizationDisableMask, disabled ? 1u : 0u);
  return lri(w, pkt::common_slice_chicken1::kOffset, value);
}

MemStatus emit_context_startup(IntelMemCommandWriter& w, const XeLpFeatures& features, const XeLpStartup& startup) {
  const bool render = startup.pipeline == XeLpPipeline::Render3d;
  if (!render && startup.pipeline != XeLpPipeline::Gpgpu) [[unlikely]] return MemStatus::BadArgument;
  XeLpL3Config l3;
  if (!l3_config(features, startup.l3_config, &l3)) [[unlikely]] return MemStatus::BadArgument;
  if (startup.aux_table != 0 && ((startup.aux_table % kAuxTableAlignment) != 0 || startup.aux_table >= kAddressLimit)) [[unlikely]]
    return MemStatus::BadArgument;

  uint32_t space[kStartupDwords] = {};
  IntelMemCommandWriter local{ArrayView<uint32_t>(space)};
  // 1. flush and PIPELINE_SELECT.
  MemStatus st = emit_pipeline_select(local, startup.pipeline, false);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // 2. L3ALLOC.
  st = lri(local, pkt::l3alloc::kOffset, l3alloc_value(l3));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // 3. STATE_BASE_ADDRESS between its end-of-pipe syncs.
  st = emit_state_base_address(local, features, startup.pipeline, startup.bases, startup.scratch_address);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // 4 to 8. The register writes (both pipelines: the "common chicken writes" of the compute variant).
  const RegisterWrite registers[] = {
      {pkt::gt_mode::kOffset, XeLpStartupRegisters::kGtModeValue},
      {pkt::cs_debug_mode2::kOffset, XeLpStartupRegisters::kCsDebugMode2Value},
      {pkt::ff_mode2::kOffset, XeLpStartupRegisters::kFfMode2Value},
      {pkt::common_slice_chicken1::kOffset, XeLpStartupRegisters::kCommonSliceChicken1Value},
      {pkt::hiz_chicken::kOffset, XeLpStartupRegisters::kHizChickenValue},
  };
  for (const RegisterWrite& r : registers) {
    st = lri(local, r.offset, r.value);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  if (render) {
    // 9. Pixel hashing.
    st = emit_pixel_hash(local, startup.hash);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    // 10. Drawing rectangle, sample positions, the zeroed packets.
    uint32_t rect[pkt::state3d_drawing_rectangle::kDwords] = {pkt::state3d_drawing_rectangle::kHeader};
    if (!put_field(rect, pkt::state3d_drawing_rectangle::kClippedDrawingRectangleXMax, 0xffff) ||
        !put_field(rect, pkt::state3d_drawing_rectangle::kClippedDrawingRectangleYMax, 0xffff)) [[unlikely]]
      return MemStatus::BadArgument;
    if (!local.emit(ArrayView<const uint32_t>(rect, pkt::state3d_drawing_rectangle::kDwords))) [[unlikely]] return MemStatus::NoSpace;
    st = emit_sample_pattern(local);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    const uint32_t zeroed[] = {pkt::state3d_aa_line_parameters::kHeader, 0, 0,
                               pkt::state3d_wm_chromakey::kHeader, 0,
                               pkt::state3d_wm_hz_op::kHeader, 0, 0, 0, 0,
                               pkt::state3d_poly_stipple_offset::kHeader, 0};
    if (!local.emit(ArrayView<const uint32_t>(zeroed, sizeof(zeroed) / sizeof(zeroed[0])))) [[unlikely]] return MemStatus::NoSpace;
    // 11. Push constants.
    st = emit_push_constant_alloc(local, startup.push_constants);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  // 12. The aux table.
  if (startup.aux_table != 0) {
    st = emit_aux_table_base(local, EngineClass::Render, 0, startup.aux_table);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  return copy_out(w, local);
}

// ---------------------------------------------------------------- 11.5 constants and new packets

MemStatus emit_constant_all(IntelMemCommandWriter& w, uint32_t stage_mask, uint32_t mocs, ArrayView<const XeLpConstantBuffer> buffers) {
  namespace ca = pkt::state3d_constant_all;
  if (stage_mask == 0 || stage_mask > 0x1f || buffers.size() > 4 || mocs == 0) [[unlikely]] return MemStatus::BadArgument;
  uint32_t packet[ca::kDwords + 8] = {};
  const uint32_t dwords = ca::kDwords + 2 * static_cast<uint32_t>(buffers.size());
  ArrayView<uint32_t> p(packet, dwords);
  p[0] = ca::kHeader;
  if (!put_field(p, ca::kDWordLength, dwords - ca::kLengthBias) || !put_field(p, ca::kShaderUpdateEnable, stage_mask) ||
      !put_field(p, ca::kMOCS, mocs) || !put_field(p, ca::kPointerBufferMask, (1u << buffers.size()) - 1)) [[unlikely]]
    return MemStatus::BadArgument;
  uint32_t i = 0;
  for (const XeLpConstantBuffer& b : buffers) {
    ArrayView<uint32_t> body = p.subview(ca::kArrayDword + 2 * i, 2);
    if (b.read_length == 0 || !put_field(body, pkt::state3d_constant_all_data::kConstantBufferReadLength, b.read_length) ||
        !put_field(body, pkt::state3d_constant_all_data::kPointerToConstantBuffer, b.address)) [[unlikely]]
      return MemStatus::BadArgument;
    ++i;
  }
  if (!w.room(dwords)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  return w.emit(ArrayView<const uint32_t>(packet, dwords)) ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus emit_depth_bounds(IntelMemCommandWriter& w, bool enable, uint32_t min_bits, uint32_t max_bits) {
  uint32_t packet[pkt::state3d_depth_bounds::kDwords] = {pkt::state3d_depth_bounds::kHeader, enable ? 1u : 0u, min_bits, max_bits};
  return put(w, packet);
}

MemStatus emit_primitive_replication(IntelMemCommandWriter& w, const XeLpReplication& replication) {
  namespace pr = pkt::state3d_primitive_replication;
  if (replication.count == 0 || replication.count > 16) [[unlikely]] return MemStatus::BadArgument;
  if (static_cast<uint32_t>(__builtin_popcount(replication.mask)) < replication.count) [[unlikely]] return MemStatus::BadArgument;
  uint32_t packet[pr::kDwords] = {pr::kHeader};
  if (!put_field(packet, pr::kReplicationCount, replication.count - 1) || !put_field(packet, pr::kReplicaMask, replication.mask)) [[unlikely]]
    return MemStatus::BadArgument;
  for (uint32_t i = 0; i < 16; ++i) {
    const uint32_t viewport = replication.viewport_offset[i], rtai = replication.rtai_offset[i];
    if ((viewport | rtai) > 15) [[unlikely]] return MemStatus::BadArgument;
    packet[pr::kArray0Dword + i / 8] |= viewport << (4 * (i % 8));
    packet[pr::kArray1Dword + i / 8] |= rtai << (4 * (i % 8));
  }
  return put(w, packet);
}

MemStatus emit_so_buffer_index(IntelMemCommandWriter& w, uint32_t index, const XeLpSoBuffer& buffer) {
  namespace body = pkt::state3d_so_buffer_index_body;
  constexpr uint32_t kHeaders[4] = {pkt::state3d_so_buffer_index_0::kHeader, pkt::state3d_so_buffer_index_1::kHeader,
                                    pkt::state3d_so_buffer_index_2::kHeader, pkt::state3d_so_buffer_index_3::kHeader};
  if (index > 3 || (buffer.enable && buffer.mocs == 0)) [[unlikely]] return MemStatus::BadArgument;
  uint32_t packet[pkt::state3d_so_buffer_index_0::kDwords] = {kHeaders[index]};
  ArrayView<uint32_t> b(packet + pkt::state3d_so_buffer_index_0::kSOBufferIndexStateBodyDword, body::kDwords);
  const bool offset_address = buffer.offset_address != 0;
  if (!put_field(b, body::kSOBufferEnable, buffer.enable ? 1u : 0u) || !put_field(b, body::kMOCS, buffer.mocs) ||
      !put_field(b, body::kStreamOutputBufferOffsetAddressEnable, offset_address ? 1u : 0u) ||
      !put_field(b, body::kStreamOffsetWriteEnable, buffer.write_offset ? 1u : 0u) || !put_field(b, body::kSurfaceBaseAddress, buffer.base) ||
      !put_field(b, body::kSurfaceSize, buffer.surface_size) ||
      !put_field(b, body::kStreamOutputBufferOffsetAddress, buffer.offset_address) || !put_field(b, body::kStreamOffset, buffer.offset))
      [[unlikely]]
    return MemStatus::BadArgument;
  return put(w, packet);
}

MemStatus emit_vf_sgvs_2(IntelMemCommandWriter& w, const XeLpSgvs2& s) {
  namespace sg = pkt::state3d_vf_sgvs_2;
  uint32_t packet[sg::kDwords] = {sg::kHeader};
  if (!put_field(packet, sg::kXP0Enable, s.xp0) || !put_field(packet, sg::kXP0ElementOffset, s.xp0_element) ||
      !put_field(packet, sg::kXP0ComponentNumber, s.xp0_component) || !put_field(packet, sg::kXP0SourceSelect, s.xp0_vertex_location) ||
      !put_field(packet, sg::kXP1Enable, s.xp1) || !put_field(packet, sg::kXP1ElementOffset, s.xp1_element) ||
      !put_field(packet, sg::kXP1ComponentNumber, s.xp1_component) || !put_field(packet, sg::kXP1SourceSelect, s.xp1_starting_instance) ||
      !put_field(packet, sg::kXP2Enable, s.xp2) || !put_field(packet, sg::kXP2ElementOffset, s.xp2_element) ||
      !put_field(packet, sg::kXP2ComponentNumber, s.xp2_component)) [[unlikely]]
    return MemStatus::BadArgument;
  return put(w, packet);
}

bool encode_vertex_buffer(const XeLpVertexBuffer& buffer, ArrayView<uint32_t> out) {
  namespace vb = pkt::vertex_buffer_state;
  if (out.size() < vb::kDwords || buffer.index > 32 || buffer.mocs == 0 || buffer.address >= kAddressLimit) [[unlikely]] return false;
  if (!buffer.null && buffer.address == 0) [[unlikely]] return false;
  ArrayView<uint32_t> d = out.first(vb::kDwords);
  for (uint32_t& v : d) v = 0;
  return put_field(d, vb::kBufferPitch, buffer.pitch) && put_field(d, vb::kNullVertexBuffer, buffer.null) &&
         put_field(d, vb::kAddressModifyEnable, 1) && put_field(d, vb::kMOCS, buffer.mocs) && put_field(d, vb::kL3BypassDisable, 1) &&
         put_field(d, vb::kVertexBufferIndex, buffer.index) && put_field(d, vb::kBufferStartingAddress, buffer.address) &&
         put_field(d, vb::kBufferSize, buffer.size);
}

MemStatus emit_vertex_buffers(IntelMemCommandWriter& w, ArrayView<const XeLpVertexBuffer> buffers) {
  constexpr uint32_t kMax = 33;
  if (buffers.size() == 0 || buffers.size() > kMax) [[unlikely]] return MemStatus::BadArgument;
  uint32_t packet[1 + 4 * kMax] = {};
  const uint32_t dwords = 1 + 4 * static_cast<uint32_t>(buffers.size());
  packet[0] = (pkt::state3d_vertex_buffers::kHeader & ~0xffu) | (dwords - pkt::state3d_vertex_buffers::kLengthBias);
  uint32_t i = 0;
  for (const XeLpVertexBuffer& b : buffers) {
    if (!encode_vertex_buffer(b, ArrayView<uint32_t>(packet + 1 + 4 * i, 4))) [[unlikely]] return MemStatus::BadArgument;
    ++i;
  }
  if (!w.room(dwords)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  return w.emit(ArrayView<const uint32_t>(packet, dwords)) ? MemStatus::Ok : MemStatus::NoSpace;
}

// ---------------------------------------------------------------- preemption, protected content

MemStatus emit_object_level_preemption(IntelMemCommandWriter& w, bool enable) {
  return lri(w, pkt::cs_chicken1::kOffset, masked_field(pkt::cs_chicken1::kReplayMode, pkt::cs_chicken1::kReplayModeMask, enable ? 1u : 0u));
}

MemStatus emit_3dprimitive_preemption_disable(IntelMemCommandWriter& w, bool disable) {
  return lri(w, pkt::cs_chicken1::kOffset,
             masked_field(pkt::cs_chicken1::kDisablePreemptionAndHighPriorityPausingDueTo3DPRIMITIVECommand,
                          pkt::cs_chicken1::kDisablePreemptionAndHighPriorityPausingDueTo3DPRIMITIVECommandMask, disable ? 1u : 0u));
}

MemStatus emit_gpgpu_thread_group_preemption(IntelMemCommandWriter& w) {
  return lri(w, pkt::cs_chicken1::kOffset,
             masked_field(pkt::cs_chicken1::kMediaAndGPGPUPreEmptionControl, pkt::cs_chicken1::kMediaAndGPGPUPreEmptionControlMask, 1));
}

MemStatus emit_protected_enter(IntelMemCommandWriter& w, uint32_t app_id, XeLpAppType type) {
  uint32_t set_appid[1] = {pkt::mi_set_appid::kHeader};
  if (!put_field(set_appid, pkt::mi_set_appid::kProtectedMemoryApplicationID, app_id) ||
      !put_field(set_appid, pkt::mi_set_appid::kProtectedMemoryApplicationIDType, static_cast<uint32_t>(type))) [[unlikely]]
    return MemStatus::BadArgument;
  uint32_t off[6] = {}, on[6] = {};
  encode_pipe_control(XeLpPipeControl{0, kPcProtectedMemoryDisable | kPcCsStall | kPcRenderTargetFlush, 0, 0, false}, off);
  encode_pipe_control(XeLpPipeControl{0, kPcProtectedMemoryEnable | kPcCsStall | kPcRenderTargetFlush, 0, 0, false}, on);
  const uint32_t dwords[13] = {off[0], off[1], off[2], off[3], off[4], off[5], set_appid[0], on[0], on[1], on[2], on[3], on[4], on[5]};
  return put(w, dwords);
}

MemStatus emit_protected_leave(IntelMemCommandWriter& w) {
  uint32_t off[6] = {};
  encode_pipe_control(XeLpPipeControl{0, kPcProtectedMemoryDisable | kPcCsStall | kPcRenderTargetFlush, 0, 0, false}, off);
  return put(w, off);
}

}  // namespace hardware::intel_xelp
