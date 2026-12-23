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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklRenderState.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacketBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklStructures.hpp"

namespace hardware::intel_skl {

using intel_mem::IntelMemCommands;
using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
using packet::Field;
namespace cmd = intel_mem::cmd;

namespace {

constexpr uint64_t k4G = uint64_t{1} << 32;
constexpr uint32_t kPipeControlFlushLlc = 1u << 26;          // PIPE_CONTROL dword 1 (Commands companion: Flush LLC)
constexpr uint32_t kPostSyncWriteDepthCount = 2u << 14;      // post-sync operation 2
constexpr uint32_t kFullFlush = cmd::kPipeControlRenderTargetCacheFlush | cmd::kPipeControlDepthCacheFlush | cmd::kPipeControlDcFlushEnable |
                                cmd::kPipeControlCsStall;
constexpr uint32_t kInvalidateAll = cmd::kPipeControlTextureCacheInvalidate | cmd::kPipeControlConstCacheInvalidate |
                                    cmd::kPipeControlStateCacheInvalidate | cmd::kPipeControlInstructionCacheInvalidate;

// 11.4's positions in sixteenths of a pixel.
constexpr SamplePosition k1x[] = {{8, 8}};
constexpr SamplePosition k2x[] = {{12, 12}, {4, 4}};
constexpr SamplePosition k4x[] = {{6, 2}, {14, 6}, {2, 10}, {10, 14}};
constexpr SamplePosition k8x[] = {{9, 5}, {7, 11}, {13, 9}, {5, 3}, {3, 13}, {1, 7}, {11, 15}, {15, 1}};
constexpr SamplePosition k16x[] = {{9, 9}, {7, 5}, {5, 10}, {12, 7}, {3, 6}, {10, 13}, {13, 11}, {11, 3},
                                   {6, 14}, {8, 1}, {4, 2}, {2, 12}, {0, 8}, {15, 4}, {14, 15}, {1, 0}};

struct XY {
  Field x, y;
};
using SP = packet::State3dSamplePattern;
#define SKL_SAMPLE(count, i) XY{SP::kN##count##xSample##i##XOffset, SP::kN##count##xSample##i##YOffset}
constexpr XY kFields1[] = {SKL_SAMPLE(1, 0)};
constexpr XY kFields2[] = {SKL_SAMPLE(2, 0), SKL_SAMPLE(2, 1)};
constexpr XY kFields4[] = {SKL_SAMPLE(4, 0), SKL_SAMPLE(4, 1), SKL_SAMPLE(4, 2), SKL_SAMPLE(4, 3)};
constexpr XY kFields8[] = {SKL_SAMPLE(8, 0), SKL_SAMPLE(8, 1), SKL_SAMPLE(8, 2), SKL_SAMPLE(8, 3),
                           SKL_SAMPLE(8, 4), SKL_SAMPLE(8, 5), SKL_SAMPLE(8, 6), SKL_SAMPLE(8, 7)};
constexpr XY kFields16[] = {SKL_SAMPLE(16, 0), SKL_SAMPLE(16, 1), SKL_SAMPLE(16, 2), SKL_SAMPLE(16, 3), SKL_SAMPLE(16, 4), SKL_SAMPLE(16, 5),
                            SKL_SAMPLE(16, 6), SKL_SAMPLE(16, 7), SKL_SAMPLE(16, 8), SKL_SAMPLE(16, 9), SKL_SAMPLE(16, 10), SKL_SAMPLE(16, 11),
                            SKL_SAMPLE(16, 12), SKL_SAMPLE(16, 13), SKL_SAMPLE(16, 14), SKL_SAMPLE(16, 15)};
#undef SKL_SAMPLE

void put_positions(PacketBuilder& b, ArrayView<const SamplePosition> positions, ArrayView<const XY> fields) {
  for (uint32_t i = 0; i < positions.size() && i < fields.size(); ++i) {
    b.set(fields[i].x, positions[i].x);
    b.set(fields[i].y, positions[i].y);
  }
}

bool aligned(uint64_t v, uint64_t a) { return (v & (a - 1)) == 0; }

// The PIPELINE_SELECT sequence of 11.5 for a known `from`, emitted even when from == to (the context setup's step 1).
void select_sequence(const IntelMemCommands& commands, PacketBuilder& b, const IntelSklIdentity& identity, Pipeline from, Pipeline to,
                     uint32_t vfe_max_threads) {
  IntelMemCommandWriter& w = b.writer();
  const bool from_3d = from == Pipeline::ThreeD;
  // 1. The colour calc state pointer is made invalid before GPGPU work.
  if (to == Pipeline::Gpgpu && from != Pipeline::Gpgpu) b.zero<packet::State3dCcStatePointers>();
  // 2. Flush; in the media/GPGPU pipeline without the render target and depth flushes.
  b.raw(commands.pipe_control(w, from_3d ? kFullFlush : (cmd::kPipeControlDcFlushEnable | cmd::kPipeControlCsStall)));
  // 3. Invalidate; texture invalidation outside 3D needs CS stall (11.6).
  b.raw(commands.pipe_control(w, kInvalidateAll | (from_3d ? 0u : cmd::kPipeControlCsStall)));
  // 5. Back to 3D: a MEDIA_VFE_STATE right before the select.
  if (to == Pipeline::ThreeD && !from_3d && b.begin<packet::MediaVfeState>()) {
    b.set(packet::MediaVfeState::kMaximumNumberOfThreads, vfe_max_threads);
    b.set(packet::MediaVfeState::kNumberOfUrbEntries, 2);
    b.set(packet::MediaVfeState::kUrbEntryAllocationSize, 2);
  }
  // 4.
  if (b.begin<packet::PipelineSelect>()) {
    b.set(packet::PipelineSelect::kMaskBits, 0x3);
    b.set(packet::PipelineSelect::kPipelineSelection, static_cast<uint32_t>(to));
  }
  // 6. Gemini Lake barrier mode, after every select.
  if (identity.gemini_lake())
    b.raw(commands.load_register_imm(w, kSliceCommonEcoChicken1, to == Pipeline::ThreeD ? kBarrierMode3d : kBarrierModeGpgpu));
}

}  // namespace

ArrayView<const SamplePosition> standard_sample_positions(uint32_t samples) {
  switch (samples) {
    case 1: return ArrayView<const SamplePosition>(k1x);
    case 2: return ArrayView<const SamplePosition>(k2x);
    case 4: return ArrayView<const SamplePosition>(k4x);
    case 8: return ArrayView<const SamplePosition>(k8x);
    case 16: return ArrayView<const SamplePosition>(k16x);
    default: return ArrayView<const SamplePosition>();
  }
}

MemStatus emit_sample_pattern(IntelMemCommandWriter& w) {
  PacketBuilder b(w);
  if (b.begin<packet::State3dSamplePattern>()) {
    put_positions(b, ArrayView<const SamplePosition>(k1x), ArrayView<const XY>(kFields1));
    put_positions(b, ArrayView<const SamplePosition>(k2x), ArrayView<const XY>(kFields2));
    put_positions(b, ArrayView<const SamplePosition>(k4x), ArrayView<const XY>(kFields4));
    put_positions(b, ArrayView<const SamplePosition>(k8x), ArrayView<const XY>(kFields8));
    put_positions(b, ArrayView<const SamplePosition>(k16x), ArrayView<const XY>(kFields16));
  }
  return b.status();
}

MemStatus emit_render_context_setup(const IntelMemCommands& commands, IntelMemCommandWriter& w, const IntelSklIdentity& identity,
                                    const IntelSklLimits& limits, const RenderSetup& s) {
  if (!aligned(s.surface_state_base, 4096) || !aligned(s.dynamic_state_base, 4096) || !aligned(s.instruction_base, 4096) ||
      !aligned(s.bindless_base, 4096) || !aligned(s.scratch_address, 8)) [[unlikely]]
    return MemStatus::BadArgument;
  if ((s.bindless_base != 0 && s.bindless_pages == 0) || s.bindless_pages > kMaxStateBufferPages) [[unlikely]] return MemStatus::BadArgument;
  if (s.drawing_width > 65536 || s.drawing_height > 65536 || s.mocs > 0x7F) [[unlikely]] return MemStatus::BadArgument;
  const L3Config* listed = nullptr;
  if (!l3_config_from_value(limits, l3cntlreg_value(s.l3), &listed)) [[unlikely]] return MemStatus::BadArgument;
  uint32_t push_total = 0;
  for (uint8_t kib : s.push.kib) push_total += kib;
  if (push_total > limits.push_constant_kib) [[unlikely]] return MemStatus::BadArgument;

  PacketBuilder b(w);
  // 1. PIPELINE_SELECT 3D with its flushes.
  select_sequence(commands, b, identity, Pipeline::ThreeD, Pipeline::ThreeD, 0);
  // 2. L3 configuration, first state of the context.
  if (b.ok()) b.raw(emit_l3_config(commands, w, limits, s.l3, false));
  // 3. STATE_BASE_ADDRESS between its flushes.
  b.raw(commands.pipe_control(w, kFullFlush | cmd::kPipeControlQwWrite, s.scratch_address, 0, s.scratch_ggtt));
  if (b.begin<packet::StateBaseAddress>()) {
    using S = packet::StateBaseAddress;
    b.set(S::kGeneralStateBaseAddressModifyEnable, 1);
    b.set(S::kGeneralStateMocs, s.mocs);
    b.set(S::kStatelessDataPortAccessMocs, s.mocs);
    b.set(S::kSurfaceStateBaseAddressModifyEnable, 1);
    b.set_address(S::kSurfaceStateBaseAddress, s.surface_state_base);
    b.set(S::kSurfaceStateMocs, s.mocs);
    b.set(S::kDynamicStateBaseAddressModifyEnable, 1);
    b.set_address(S::kDynamicStateBaseAddress, s.dynamic_state_base);
    b.set(S::kDynamicStateMocs, s.mocs);
    b.set(S::kIndirectObjectBaseAddressModifyEnable, 1);
    b.set(S::kIndirectObjectMocs, s.mocs);
    b.set(S::kInstructionBaseAddressModifyEnable, 1);
    b.set_address(S::kInstructionBaseAddress, s.instruction_base);
    b.set(S::kInstructionMocs, s.mocs);
    b.set(S::kGeneralStateBufferSizeModifyEnable, 1);
    b.set(S::kGeneralStateBufferSize, kMaxStateBufferPages);
    b.set(S::kDynamicStateBufferSizeModifyEnable, 1);
    b.set(S::kDynamicStateBufferSize, kMaxStateBufferPages);
    b.set(S::kIndirectObjectBufferSizeModifyEnable, 1);
    b.set(S::kIndirectObjectBufferSize, kMaxStateBufferPages);
    b.set(S::kInstructionBufferSizeModifyEnable, 1);
    b.set(S::kInstructionBufferSize, kMaxStateBufferPages);
    if (s.bindless_pages != 0) {
      b.set(S::kBindlessSurfaceStateBaseAddressModifyEnable, 1);
      b.set_address(S::kBindlessSurfaceStateBaseAddress, s.bindless_base);
      b.set(S::kBindlessSurfaceStateMocs, s.mocs);
      b.set(S::kBindlessSurfaceStateSize, s.bindless_pages);
    }
  }
  b.raw(commands.pipe_control(w, cmd::kPipeControlTextureCacheInvalidate | cmd::kPipeControlConstCacheInvalidate |
                                     cmd::kPipeControlStateCacheInvalidate));
  // 4. Absolute constant buffer 0 addresses.
  if (s.vulkan_debug_bits) {
    const intel_mem::RegisterWrite writes[2] = {{kCsDebugMode2, kCsDebugMode2Vulkan}, {kCommonSliceChicken2, kCommonSliceChicken2Vulkan}};
    b.raw(commands.load_register_imm(w, ArrayView<const intel_mem::RegisterWrite>(writes)));
  } else {
    b.raw(commands.load_register_imm(w, kCsDebugMode2, kCsDebugMode2ConstantOffsetDisable));
  }
  // 5. CACHE_MODE_1.
  b.raw(commands.load_register_imm(w, kCacheMode1, kCacheMode1Setup));
  // 6. The Gemini Lake barrier mode for a render context was written right after the select of step 1 (it follows every select).
  // 7. Fixed-function state.
  if (b.begin<packet::State3dDrawingRectangle>()) {
    b.set(packet::State3dDrawingRectangle::kClippedDrawingRectangleXMax, (s.drawing_width ? s.drawing_width : 65536) - 1);
    b.set(packet::State3dDrawingRectangle::kClippedDrawingRectangleYMax, (s.drawing_height ? s.drawing_height : 65536) - 1);
  }
  if (b.ok()) b.raw(emit_sample_pattern(w));
  b.zero<packet::State3dAaLineParameters>();
  b.zero<packet::State3dWmChromakey>();
  b.zero<packet::State3dWmHzOp>();
  b.zero<packet::State3dPolyStippleOffset>();
  if (b.ok()) b.raw(emit_push_constant_alloc(w, limits, s.push));
  return b.status();
}

MemStatus emit_pipeline_select(const IntelMemCommands& commands, IntelMemCommandWriter& w, const IntelSklIdentity& identity, Pipeline from,
                               Pipeline to, uint32_t vfe_max_threads) {
  if (from == to) return MemStatus::Ok;
  if (vfe_max_threads > 0xFFFF) [[unlikely]] return MemStatus::BadArgument;
  PacketBuilder b(w);
  select_sequence(commands, b, identity, from, to, vfe_max_threads);
  return b.status();
}

bool draw_allows_object_preemption(const DrawShape& d) {
  const bool strip_adj_gs = d.topology == enums::PrimTopoType3d::kLinestripAdj && d.geometry_shader;
  const bool fan_or_loop = d.topology == enums::PrimTopoType3d::kTrifan || d.topology == enums::PrimTopoType3d::kLineloop;
  return !(strip_adj_gs | fan_or_loop | (d.instance_count > 1));
}

MemStatus emit_object_preemption(const IntelMemCommands& commands, IntelMemCommandWriter& w, bool enable, uint64_t scratch, bool ggtt) {
  if (!aligned(scratch, 8)) [[unlikely]] return MemStatus::BadArgument;
  PacketBuilder b(w);
  b.raw(commands.pipe_control(w, cmd::kPipeControlRenderTargetCacheFlush | cmd::kPipeControlCsStall | cmd::kPipeControlQwWrite, scratch, 0, ggtt));
  b.raw(commands.load_register_imm(w, kCsChicken1, enable ? kCsChicken1ObjectLevelOn : kCsChicken1ObjectLevelOff));
  return b.status();
}

MemStatus ObjectPreemptionTracker::before_draw(const IntelMemCommands& commands, IntelMemCommandWriter& w, const DrawShape& draw, uint64_t scratch,
                                               bool ggtt) {
  const bool want = draw_allows_object_preemption(draw);
  if (want == on_) return MemStatus::Ok;
  const MemStatus st = emit_object_preemption(commands, w, want, scratch, ggtt);
  if (st == MemStatus::Ok) on_ = want;
  return st;
}

uint32_t gt_mode_hashing_value(SubsliceHash subslice, SliceHash slice, bool multi_slice) {
  uint32_t v = (uint32_t{subslice} & 3u) << 8 | 3u << 24;
  if (multi_slice) v |= (uint32_t{slice} & 3u) << 11 | 3u << 27;
  return v;
}

MemStatus PixelHashTracker::set(const IntelMemCommands& commands, IntelMemCommandWriter& w, bool downscaled, uint32_t width, uint32_t height) {
  if (programmed_ && downscaled == downscaled_) return MemStatus::Ok;
  const uint32_t bw = downscaled ? 8 : 16;
  const uint32_t bh = 4;
  if (width <= bw && height <= bh) return MemStatus::Ok;   // the area fits one block: the mode does not matter
  const uint32_t value = downscaled ? gt_mode_hashing_value(kHash8x4, kSliceHashNormal, multi_slice_)
                                    : gt_mode_hashing_value(kHash16x4, kSliceHash32x32, multi_slice_);
  PacketBuilder b(w);
  b.raw(commands.pipe_control(w, cmd::kPipeControlStallAtScoreboard | cmd::kPipeControlCsStall));
  b.raw(commands.load_register_imm(w, kGtMode, value));
  if (b.ok()) {
    downscaled_ = downscaled;
    programmed_ = true;
  }
  return b.status();
}

MemStatus emit_binding_table_pointers(IntelMemCommandWriter& w, PushStage stage, uint32_t offset) {
  PacketBuilder b(w);
  switch (stage) {
    case kPushVs:
      if (b.begin<packet::State3dBindingTablePointersVs>()) b.set_address(packet::State3dBindingTablePointersVs::kPointerToVsBindingTable, offset);
      break;
    case kPushHs:
      if (b.begin<packet::State3dBindingTablePointersHs>()) b.set_address(packet::State3dBindingTablePointersHs::kPointerToHsBindingTable, offset);
      break;
    case kPushDs:
      if (b.begin<packet::State3dBindingTablePointersDs>()) b.set_address(packet::State3dBindingTablePointersDs::kPointerToDsBindingTable, offset);
      break;
    case kPushGs:
      if (b.begin<packet::State3dBindingTablePointersGs>()) b.set_address(packet::State3dBindingTablePointersGs::kPointerToGsBindingTable, offset);
      break;
    case kPushPs:
      if (b.begin<packet::State3dBindingTablePointersPs>()) b.set_address(packet::State3dBindingTablePointersPs::kPointerToPsBindingTable, offset);
      break;
    default: return MemStatus::BadArgument;
  }
  return b.status();
}

bool VfCacheTracker::bind(uint32_t slot, uint64_t address, uint64_t size) {
  if (slot >= kVfSlots) [[unlikely]] {
    bad_slot_ = true;
    return false;
  }
  Range r;
  r.start = address & ~uint64_t{63};
  uint64_t end = 0;
  if (__builtin_add_overflow(address, size, &end) || end > ~uint64_t{63}) [[unlikely]] end = ~uint64_t{63};
  r.end = size ? (end + 63) & ~uint64_t{63} : r.start;
  bound_[slot] = r;
  const Range& d = dirty_[slot];
  if (r.start == r.end) return false;
  const uint64_t lo = d.start == d.end ? r.start : (d.start < r.start ? d.start : r.start);
  const uint64_t hi = d.start == d.end ? r.end : (d.end > r.end ? d.end : r.end);
  return hi - lo > k4G;
}

void VfCacheTracker::drawn(uint64_t slots) {
  slots &= (uint64_t{1} << kVfSlots) - 1;
  while (slots) {
    const uint32_t i = static_cast<uint32_t>(__builtin_ctzll(slots));
    slots &= slots - 1;
    const Range& b = bound_[i];
    if (b.start == b.end) continue;
    Range& d = dirty_[i];
    if (d.start == d.end) {
      d = b;
    } else {
      d.start = d.start < b.start ? d.start : b.start;
      d.end = d.end > b.end ? d.end : b.end;
    }
  }
}

void VfCacheTracker::invalidated() {
  for (Range& d : dirty_) d = Range{};
}

MemStatus emit_vf_invalidate(const IntelMemCommands& commands, IntelMemCommandWriter& w, uint64_t scratch, bool ggtt) {
  if (!aligned(scratch, 8)) [[unlikely]] return MemStatus::BadArgument;
  PacketBuilder b(w);
  b.raw(commands.pipe_control(w, 0));
  b.raw(commands.pipe_control(w, cmd::kPipeControlVfCacheInvalidate | cmd::kPipeControlCsStall | cmd::kPipeControlQwWrite, scratch, 0, ggtt));
  return b.status();
}

MemStatus emit_pipe_control_checked(const IntelMemCommands& commands, IntelMemCommandWriter& w, const PipeControlContext& c, uint32_t flags,
                                    uint64_t address, uint64_t value, bool ggtt) {
  const bool depth_stall = (flags & cmd::kPipeControlDepthStall) != 0;
  if (depth_stall && (flags & (cmd::kPipeControlStallAtScoreboard | cmd::kPipeControlRenderTargetCacheFlush)) != 0) [[unlikely]]
    return MemStatus::BadArgument;
  // The caller's own post-sync operation keeps its address; the ones the rules add go to the scratch dword.
  const bool caller_post_sync = (flags & cmd::kPipeControlPostSyncOpMask) != 0;
  const bool needs_write = (flags & (cmd::kPipeControlMmioWrite | kPipeControlFlushLlc |
                                     cmd::kPipeControlVfCacheInvalidate)) != 0;
  if (!caller_post_sync && needs_write) {
    if (!aligned(c.scratch, 8)) [[unlikely]] return MemStatus::BadArgument;
    flags |= cmd::kPipeControlQwWrite;
    address = c.scratch;
    value = 0;
    ggtt = c.scratch_ggtt;
  }
  const bool gpgpu = c.mode != Pipeline::ThreeD;
  const uint32_t op = flags & cmd::kPipeControlPostSyncOpMask;
  const bool query_write = op == cmd::kPipeControlWriteTimestamp || op == kPostSyncWriteDepthCount;
  const bool needs_stall = (flags & (cmd::kPipeControlTlbInvalidate | cmd::kPipeControlMediaStateClear | cmd::kPipeControlIndirectStateDisable)) != 0 ||
                           (gpgpu && (flags & cmd::kPipeControlTextureCacheInvalidate) != 0) || (c.skylake_gt4 && query_write);
  if (needs_stall) flags |= cmd::kPipeControlCsStall;

  PacketBuilder b(w);
  if (gpgpu && op != 0) b.raw(commands.pipe_control(w, cmd::kPipeControlCsStall));
  if ((flags & cmd::kPipeControlVfCacheInvalidate) != 0) b.raw(commands.pipe_control(w, 0));
  b.raw(commands.pipe_control(w, flags, address, value, ggtt));
  return b.status();
}

bool pma_fix_wanted(const PmaState& s) {
  const bool stencil = s.stencil_write | (s.stencil_test & s.ps_computes_stencil);
  const bool kills = s.ps_may_kill | s.ps_computes_depth;
  return s.hiz_enabled & s.pixel_shader & !s.ps_forces_early_tests & stencil & kills & !s.depth_operation;
}

MemStatus emit_pma_fix(const IntelMemCommands& commands, IntelMemCommandWriter& w, bool enable) {
  PacketBuilder b(w);
  b.raw(commands.pipe_control(w, cmd::kPipeControlDepthCacheFlush | cmd::kPipeControlRenderTargetCacheFlush | cmd::kPipeControlCsStall));
  b.raw(commands.load_register_imm(w, kCacheMode0, enable ? kPmaFixOn : kPmaFixOff));
  b.raw(commands.pipe_control(w, cmd::kPipeControlDepthStall | cmd::kPipeControlDepthCacheFlush));
  return b.status();
}

MemStatus PmaFixTracker::update(const IntelMemCommands& commands, IntelMemCommandWriter& w, const PmaState& state) {
  const bool want = pma_fix_wanted(state);
  if (known_ && want == on_) return MemStatus::Ok;
  const MemStatus st = emit_pma_fix(commands, w, want);
  if (st == MemStatus::Ok) {
    on_ = want;
    known_ = true;
  }
  return st;
}

uint32_t compute_threads_per_group(const ComputeDispatch& d) {
  const uint64_t invocations = uint64_t{d.group_size[0]} * d.group_size[1] * d.group_size[2];
  if (d.simd == 0) return 0;
  const uint64_t threads = (invocations + d.simd - 1) / d.simd;
  return threads > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(threads);
}

uint32_t compute_right_mask(const ComputeDispatch& d) {
  if (d.simd == 0 || d.simd > 32) return 0;
  const uint64_t invocations = uint64_t{d.group_size[0]} * d.group_size[1] * d.group_size[2];
  const uint32_t rem = static_cast<uint32_t>(invocations % d.simd);
  const uint32_t lanes = rem ? rem : d.simd;
  return lanes == 32 ? 0xFFFFFFFFu : (1u << lanes) - 1;
}

bool slm_size_code(uint32_t bytes, uint32_t* code) {
  if (!code) [[unlikely]] return false;
  if (bytes == 0) {
    *code = 0;
    return true;
  }
  if (bytes > 65536) [[unlikely]] return false;
  uint32_t c = 1;
  uint32_t size = 1024;
  while (size < bytes) {
    size <<= 1;
    ++c;
  }
  *code = c;
  return true;
}

namespace {

bool simd_ok(uint32_t simd) { return simd == 8 || simd == 16 || simd == 32; }

bool group_ok(const ComputeDispatch& d) {
  for (uint32_t g : d.group_size)
    if (g == 0 || g > 1024) return false;
  const uint32_t threads = compute_threads_per_group(d);
  return threads >= 1 && threads <= 64;
}

}  // namespace

MemStatus build_interface_descriptor(const ComputeDispatch& d, const InterfaceDescriptor& desc, const L3Config& l3, ArrayView<uint32_t> out) {
  using I = state::InterfaceDescriptorData;
  if (out.size() < I::kDwords || !simd_ok(d.simd) || !group_ok(d)) [[unlikely]] return MemStatus::BadArgument;
  if (!aligned(desc.kernel_offset, 64) || !aligned(desc.sampler_offset, 32) || !aligned(desc.binding_table_offset, 32) ||
      desc.sampler_count > 16 || desc.binding_table_entries > 31) [[unlikely]]
    return MemStatus::BadArgument;
  uint32_t slm = 0;
  if (!slm_size_code(d.slm_bytes, &slm) || (d.slm_bytes != 0 && l3.slm == 0)) [[unlikely]] return MemStatus::BadArgument;
  ArrayView<uint32_t> view = out.first(I::kDwords);
  view.fill(0u);
  bool ok = true;
  ok &= packet_set(view, I::kKernelStartPointer, desc.kernel_offset >> 6);
  ok &= packet_set(view, I::kSamplerStatePointer, desc.sampler_offset >> 5);
  ok &= packet_set(view, I::kSamplerCount, (desc.sampler_count + 3) / 4);
  ok &= packet_set(view, I::kBindingTablePointer, desc.binding_table_offset >> 5);
  ok &= packet_set(view, I::kBindingTableEntryCount, desc.binding_table_entries);
  ok &= packet_set(view, I::kConstantUrbEntryReadLength, desc.constant_read_length);
  ok &= packet_set(view, I::kCrossThreadConstantDataReadLength, desc.cross_thread_read_length);
  ok &= packet_set(view, I::kNumberOfThreadsInGpgpuThreadGroup, compute_threads_per_group(d));
  ok &= packet_set(view, I::kSharedLocalMemorySize, slm);
  ok &= packet_set(view, I::kBarrierEnable, desc.barrier ? 1 : 0);
  if (!ok) [[unlikely]] {
    view.fill(0u);
    return MemStatus::BadArgument;
  }
  return MemStatus::Ok;
}

MemStatus emit_compute_dispatch(const IntelMemCommands& commands, IntelMemCommandWriter& w, const ComputeDispatch& d, uint32_t vfe_max_threads) {
  if (!simd_ok(d.simd) || !group_ok(d)) [[unlikely]] return MemStatus::BadArgument;
  if (!d.indirect && (d.groups[0] == 0 || d.groups[1] == 0 || d.groups[2] == 0)) [[unlikely]] return MemStatus::BadArgument;
  if (d.indirect && !aligned(d.indirect_address, 4)) [[unlikely]] return MemStatus::BadArgument;
  if (!aligned(d.curbe_offset, 64) || (d.curbe_bytes & 31) != 0 || !aligned(d.descriptor_offset, 64) || !aligned(d.scratch_base, 1024))
      [[unlikely]]
    return MemStatus::BadArgument;
  using V = packet::MediaVfeState;
  using G = packet::GpgpuWalker;
  PacketBuilder b(w);
  if (d.vfe_changed) {
    // A stalling PIPE_CONTROL before MEDIA_VFE_STATE.
    b.raw(commands.pipe_control(w, cmd::kPipeControlCsStall));
    if (b.begin<V>()) {
      b.set(V::kMaximumNumberOfThreads, vfe_max_threads);
      b.set(V::kNumberOfUrbEntries, d.urb_entries);
      b.set(V::kUrbEntryAllocationSize, d.urb_entry_size);
      b.set(V::kCurbeAllocationSize, d.curbe_allocation);
      if (d.scratch_base) {
        b.set_address(V::kScratchSpaceBasePointer, d.scratch_base);
        b.set(V::kPerThreadScratchSpace, d.per_thread_scratch);
      }
    }
  }
  if (d.curbe_bytes && b.begin<packet::MediaCurbeLoad>()) {
    b.set(packet::MediaCurbeLoad::kCurbeTotalDataLength, d.curbe_bytes);
    b.set(packet::MediaCurbeLoad::kCurbeDataStartAddress, d.curbe_offset);
  }
  if (b.begin<packet::MediaInterfaceDescriptorLoad>()) {
    b.set(packet::MediaInterfaceDescriptorLoad::kInterfaceDescriptorTotalLength, state::InterfaceDescriptorData::kDwords * 4);
    b.set(packet::MediaInterfaceDescriptorLoad::kInterfaceDescriptorDataStartAddress, d.descriptor_offset);
  }
  if (d.indirect) {
    intel_mem::RegisterCommandFlags f;
    f.ggtt = d.indirect_ggtt;
    b.raw(commands.load_register_mem(w, kGpgpuDispatchDimX, d.indirect_address, f));
    b.raw(commands.load_register_mem(w, kGpgpuDispatchDimY, d.indirect_address + 4, f));
    b.raw(commands.load_register_mem(w, kGpgpuDispatchDimZ, d.indirect_address + 8, f));
  }
  if (b.begin<G>()) {
    b.set(G::kIndirectParameterEnable, d.indirect ? 1 : 0);
    b.set(G::kSimdSize, d.simd == 8 ? G::kSimdSizeSimd8 : (d.simd == 16 ? G::kSimdSizeSimd16 : G::kSimdSizeSimd32));
    b.set(G::kThreadWidthCounterMaximum, compute_threads_per_group(d) - 1);
    if (!d.indirect) {
      b.set(G::kThreadGroupIdXDimension, d.groups[0]);
      b.set(G::kThreadGroupIdYDimension, d.groups[1]);
      b.set(G::kThreadGroupIdZDimension, d.groups[2]);
    }
    b.set(G::kRightExecutionMask, compute_right_mask(d));
    b.set(G::kBottomExecutionMask, 0xFFFFFFFFu);
  }
  b.zero<packet::MediaStateFlush>();
  return b.status();
}

}  // namespace hardware::intel_skl
