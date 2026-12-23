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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklGoldenState.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklContextBatches.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacket.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacketBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklStructures.hpp"

namespace hardware::intel_skl {

using intel_mem::IntelMemCommands;
using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
using packet::Field;
namespace cmd = intel_mem::cmd;

namespace {

constexpr uint32_t kCacheLineDwords = 16;
constexpr uint32_t kPageBytes = 4096;
// 7.4 step 1: a PIPE_CONTROL "flushing everything" (every flush bit of dword 1, behind a CS stall).
constexpr uint32_t kGoldenFlush = cmd::kPipeControlCsStall | cmd::kPipeControlRenderTargetCacheFlush | cmd::kPipeControlDepthCacheFlush |
                                  cmd::kPipeControlDcFlushEnable;

using Builder = PacketBuilder;

struct StateOffsets {
  uint32_t cc_viewport = 0;
  uint32_t zero = 0;
};

// 7.4 steps 1 to 10. `base` is the buffer's GPU address (the four relocated state bases); `state` the offsets of the indirect state.
void emit_golden_commands(const IntelMemCommands& commands, Builder& b, uint64_t base, const StateOffsets& state) {
  IntelMemCommandWriter& w = b.writer();
  // 1. Flush, then the 3D pipeline (PIPELINE_SELECT: mask bits 9:8, selection 0).
  b.raw(commands.pipe_control(w, kGoldenFlush));
  if (b.begin<packet::PipelineSelect>()) {
    b.set(packet::PipelineSelect::kMaskBits, 0x3);
    b.set(packet::PipelineSelect::kPipelineSelection, packet::PipelineSelect::kPipelineSelectionN3d);
  }

  // 2. Every stage disabled.
  b.zero<packet::State3dWm>();
  b.zero<packet::State3dPs>();
  b.zero<packet::State3dSf>();
  b.zero<packet::State3dSbe>();
  b.zero<packet::State3dSbeSwiz>();
  b.zero<packet::State3dVs>();
  b.zero<packet::State3dHs>();
  b.zero<packet::State3dGs>();
  b.zero<packet::State3dStreamout>();
  b.zero<packet::State3dDs>();
  b.zero<packet::State3dClip>();
  b.zero<packet::State3dRaster>();
  b.zero<packet::State3dTe>();
  b.zero<packet::State3dVf>();
  b.zero<packet::State3dWmHzOp>();

  // 3. URB: VS at 4 with 64 entries of size field 1; HS, DS, GS at 15 with none.
  if (b.begin<packet::State3dUrbVs>()) {
    b.set(packet::State3dUrbVs::kVsUrbStartingAddress, 4);
    b.set(packet::State3dUrbVs::kVsUrbEntryAllocationSize, 1);
    b.set(packet::State3dUrbVs::kVsNumberOfUrbEntries, 64);
  }
  if (b.begin<packet::State3dUrbHs>()) b.set(packet::State3dUrbHs::kHsUrbStartingAddress, 15);
  if (b.begin<packet::State3dUrbDs>()) b.set(packet::State3dUrbDs::kDsUrbStartingAddress, 15);
  if (b.begin<packet::State3dUrbGs>()) b.set(packet::State3dUrbGs::kGsUrbStartingAddress, 15);

  // 4. Pools disabled, no push constants, no constant buffers.
  b.zero<packet::State3dBindingTablePoolAlloc>();
  b.zero<packet::State3dGatherPoolAlloc>();
  b.zero<packet::State3dPushConstantAllocVs>();
  b.zero<packet::State3dPushConstantAllocHs>();
  b.zero<packet::State3dPushConstantAllocDs>();
  b.zero<packet::State3dPushConstantAllocGs>();
  b.zero<packet::State3dPushConstantAllocPs>();
  b.zero<packet::State3dConstantVs>();
  b.zero<packet::State3dConstantHs>();
  b.zero<packet::State3dConstantDs>();
  b.zero<packet::State3dConstantGs>();
  b.zero<packet::State3dConstantPs>();

  // 5. Vertex fetch extras, triangle lists, an empty stream-output declaration (one zeroed entry), four disabled SO buffers.
  b.zero<packet::State3dVfInstancing>();
  b.zero<packet::State3dVfSgvs>();
  if (b.begin<packet::State3dVfTopology>())
    b.set(packet::State3dVfTopology::kPrimitiveTopologyType, enums::PrimTopoType3d::kTrilist);
  b.zero<packet::State3dSoDeclList>(3 + state::SoDeclEntry::kDwords);
  for (uint32_t i = 0; i < 4; ++i)
    if (b.begin<packet::State3dSoBuffer>()) b.set(packet::State3dSoBuffer::kSoBufferIndex, i);

  // 6. State bases: general, surface, dynamic and instruction at the buffer, one page each; indirect object and bindless at 0; every
  //    modify-enable bit set. No system routine (SIP 0).
  if (b.begin<packet::StateBaseAddress>()) {
    using S = packet::StateBaseAddress;
    b.set(S::kGeneralStateBaseAddressModifyEnable, 1);
    b.set_address(S::kGeneralStateBaseAddress, base);
    b.set(S::kSurfaceStateBaseAddressModifyEnable, 1);
    b.set_address(S::kSurfaceStateBaseAddress, base);
    b.set(S::kDynamicStateBaseAddressModifyEnable, 1);
    b.set_address(S::kDynamicStateBaseAddress, base);
    b.set(S::kIndirectObjectBaseAddressModifyEnable, 1);
    b.set(S::kInstructionBaseAddressModifyEnable, 1);
    b.set_address(S::kInstructionBaseAddress, base);
    b.set(S::kGeneralStateBufferSizeModifyEnable, 1);
    b.set(S::kGeneralStateBufferSize, 1);
    b.set(S::kDynamicStateBufferSizeModifyEnable, 1);
    b.set(S::kDynamicStateBufferSize, 1);
    b.set(S::kIndirectObjectBufferSizeModifyEnable, 1);
    b.set(S::kIndirectObjectBufferSize, 1);
    b.set(S::kInstructionBufferSizeModifyEnable, 1);
    b.set(S::kInstructionBufferSize, 1);
    b.set(S::kBindlessSurfaceStateBaseAddressModifyEnable, 1);
  }
  b.zero<packet::StateSip>();

  // 7. Null depth buffer and the fixed-function odds and ends.
  b.zero<packet::State3dDrawingRectangle>();
  if (b.begin<packet::State3dDepthBuffer>()) {
    b.set(packet::State3dDepthBuffer::kSurfaceType, packet::State3dDepthBuffer::kSurfaceTypeSurftypeNull);
    b.set(packet::State3dDepthBuffer::kSurfaceFormat, packet::State3dDepthBuffer::kSurfaceFormatD32Float);
  }
  for (uint32_t i = 0; i < 4; ++i)
    if (b.begin<packet::State3dChromaKey>()) b.set(packet::State3dChromaKey::kChromakeyTableIndex, i);
  b.zero<packet::State3dLineStipple>();
  b.zero<packet::State3dAaLineParameters>();
  b.zero<packet::State3dStencilBuffer>();
  b.zero<packet::State3dHierDepthBuffer>();
  b.zero<packet::State3dClearParams>();
  b.zero<packet::State3dMonofilterSize>();
  b.zero<packet::State3dMultisample>();
  b.zero<packet::State3dPolyStippleOffset>();
  b.zero<packet::State3dPolyStipplePattern>();
  b.zero<packet::State3dSamplerPaletteLoad0>(2);   // one palette entry
  b.zero<packet::State3dSamplerPaletteLoad1>(2);
  b.zero<packet::State3dIndexBuffer>();

  // 8. All 33 vertex buffers null (address-modify set), 34 vertex elements, packing and statistics off.
  if (b.begin<packet::State3dVertexBuffers>(1 + kGoldenVertexBuffers * state::VertexBufferState::kDwords)) {
    constexpr packet::Group g = packet::State3dVertexBuffers::kGroup0;
    for (uint32_t i = 0; i < kGoldenVertexBuffers; ++i) {
      b.set_member(g, i, state::VertexBufferState::kVertexBufferIndex, i);
      b.set_member(g, i, state::VertexBufferState::kAddressModifyEnable, 1);
      b.set_member(g, i, state::VertexBufferState::kNullVertexBuffer, 1);
    }
  }
  if (b.begin<packet::State3dVertexElements>(1 + kGoldenVertexElements * state::VertexElementState::kDwords)) {
    constexpr packet::Group g = packet::State3dVertexElements::kGroup0;
    for (uint32_t i = 0; i < kGoldenVertexElements; ++i) {
      // A valid element of buffer 0 that stores constants (0, 0, 0, 1.0) and reads nothing.
      b.set_member(g, i, state::VertexElementState::kValid, 1);
      b.set_member(g, i, state::VertexElementState::kComponent0Control, enums::VertexComponentControl3d::kStore0);
      b.set_member(g, i, state::VertexElementState::kComponent1Control, enums::VertexComponentControl3d::kStore0);
      b.set_member(g, i, state::VertexElementState::kComponent2Control, enums::VertexComponentControl3d::kStore0);
      b.set_member(g, i, state::VertexElementState::kComponent3Control, enums::VertexComponentControl3d::kStore1Fp);
    }
  }
  b.zero<packet::State3dVfComponentPacking>();
  b.zero<packet::State3dVfStatistics>();

  // 9. State pointers at the zeroed block; the CC viewport at its own (depth range 0 to 1).
  if (b.begin<packet::State3dCcStatePointers>()) {
    b.set_address(packet::State3dCcStatePointers::kColorCalcStatePointer, state.zero);
    b.set(packet::State3dCcStatePointers::kColorCalcStatePointerValid, 1);
  }
  if (b.begin<packet::State3dBlendStatePointers>()) {
    b.set_address(packet::State3dBlendStatePointers::kBlendStatePointer, state.zero);
    b.set(packet::State3dBlendStatePointers::kBlendStatePointerValid, 1);
  }
  b.zero<packet::State3dPsExtra>();
  b.zero<packet::State3dPsBlend>();
  if (b.begin<packet::State3dSamplerStatePointersVs>()) b.set_address(packet::State3dSamplerStatePointersVs::kPointerToVsSamplerState, state.zero);
  if (b.begin<packet::State3dSamplerStatePointersHs>()) b.set_address(packet::State3dSamplerStatePointersHs::kPointerToHsSamplerState, state.zero);
  if (b.begin<packet::State3dSamplerStatePointersDs>()) b.set_address(packet::State3dSamplerStatePointersDs::kPointerToDsSamplerState, state.zero);
  if (b.begin<packet::State3dSamplerStatePointersGs>()) b.set_address(packet::State3dSamplerStatePointersGs::kPointerToGsSamplerState, state.zero);
  if (b.begin<packet::State3dSamplerStatePointersPs>()) b.set_address(packet::State3dSamplerStatePointersPs::kPointerToPsSamplerState, state.zero);
  if (b.begin<packet::State3dScissorStatePointers>()) b.set_address(packet::State3dScissorStatePointers::kScissorRectPointer, state.zero);
  if (b.begin<packet::State3dViewportStatePointersCc>())
    b.set_address(packet::State3dViewportStatePointersCc::kCcViewportPointer, state.cc_viewport);
  if (b.begin<packet::State3dViewportStatePointersSfClip>())
    b.set_address(packet::State3dViewportStatePointersSfClip::kSfClipViewportPointer, state.zero);
  if (b.begin<packet::State3dBindingTablePointersVs>()) b.set_address(packet::State3dBindingTablePointersVs::kPointerToVsBindingTable, state.zero);
  if (b.begin<packet::State3dBindingTablePointersHs>()) b.set_address(packet::State3dBindingTablePointersHs::kPointerToHsBindingTable, state.zero);
  if (b.begin<packet::State3dBindingTablePointersDs>()) b.set_address(packet::State3dBindingTablePointersDs::kPointerToDsBindingTable, state.zero);
  if (b.begin<packet::State3dBindingTablePointersGs>()) b.set_address(packet::State3dBindingTablePointersGs::kPointerToGsBindingTable, state.zero);
  if (b.begin<packet::State3dBindingTablePointersPs>()) b.set_address(packet::State3dBindingTablePointersPs::kPointerToPsBindingTable, state.zero);

  // 10. One primitive so that the state is latched, then the end.
  if (b.begin<packet::Primitive3d>()) {
    b.set(packet::Primitive3d::kPrimitiveTopologyType, enums::PrimTopoType3d::kTrilist);
    b.set(packet::Primitive3d::kVertexCountPerInstance, 1);
    b.set(packet::Primitive3d::kInstanceCount, 1);
  }
  b.raw(commands.batch_buffer_end(w));
}

constexpr uint32_t align_up(uint32_t value, uint32_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

}  // namespace

MemStatus build_golden_batch(const IntelMemCommands& commands, ArrayView<uint32_t> buffer, uint64_t gpu_address, bool pooled_eu,
                             GoldenBatchLayout* layout) {
  if (!layout || (gpu_address & (kPageBytes - 1)) != 0 || commands.version() < 900 || commands.version() >= 1000) [[unlikely]]
    return MemStatus::BadArgument;
  *layout = GoldenBatchLayout{};
  buffer.fill(0u);

  // Pass 1 learns the batch length (pointer values do not change it); pass 2 writes the real offsets.
  uint32_t batch_dwords = 0;
  {
    IntelMemCommandWriter w(buffer);
    Builder b(w);
    emit_golden_commands(commands, b, gpu_address, StateOffsets{});
    if (b.status() != MemStatus::Ok) [[unlikely]] return b.status();
    batch_dwords = static_cast<uint32_t>(w.count());
  }
  layout->batch_bytes = batch_dwords * 4;

  uint32_t end_dwords = batch_dwords;
  if (pooled_eu) {
    const uint32_t pool_dwords = align_up(static_cast<uint32_t>(sizeof(kMediaPoolState) / 4) + 1, 2);   // + MI_BATCH_BUFFER_END, 8 bytes
    layout->pool_offset = align_up(batch_dwords, kCacheLineDwords) * 4;
    layout->pool_bytes = pool_dwords * 4;
    end_dwords = layout->pool_offset / 4 + pool_dwords;
  }
  layout->state_offset = align_up(end_dwords, kCacheLineDwords) * 4;
  layout->cc_viewport_offset = layout->state_offset;
  layout->zero_state_offset = layout->state_offset + kCacheLineDwords * 4;
  layout->total_bytes = layout->zero_state_offset + kGoldenZeroStateBytes;
  // Binding-table pointers hold offset bits 15:5 only.
  if (layout->zero_state_offset >= (1u << 16)) [[unlikely]] return MemStatus::NoSpace;
  if (buffer.size() < layout->total_bytes / 4) [[unlikely]] return MemStatus::NoSpace;

  buffer.fill(0u);
  IntelMemCommandWriter w(buffer);
  Builder b(w);
  emit_golden_commands(commands, b, gpu_address, StateOffsets{layout->cc_viewport_offset, layout->zero_state_offset});
  if (b.status() != MemStatus::Ok) [[unlikely]] return b.status();
  if (w.count() != batch_dwords) [[unlikely]] return MemStatus::BadArgument;

  if (pooled_eu) {
    if (!w.pad_to(kCacheLineDwords) || !w.emit(ArrayView<const uint32_t>(kMediaPoolState))) [[unlikely]] return MemStatus::NoSpace;
    const MemStatus end = commands.batch_buffer_end(w);
    if (end != MemStatus::Ok) [[unlikely]] return end;
    if (!w.pad_to(2)) [[unlikely]] return MemStatus::NoSpace;
  }
  // The CC viewport: minimum depth 0.0, maximum 1.0. The rest of the state stays zero.
  buffer[layout->cc_viewport_offset / 4 + state::CcViewport::kMaximumDepth.dword] = kOneFloat;
  return MemStatus::Ok;
}

MemStatus emit_golden_start(const IntelMemCommands& commands, IntelMemCommandWriter& w, uint64_t gpu_address, const GoldenBatchLayout& layout) {
  if (layout.batch_bytes == 0 || (gpu_address & (kPageBytes - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t dwords = IntelMemCommands::batch_buffer_start_dwords(commands.version()) * (layout.pool_offset ? 2 : 1);
  if (!w.room(dwords)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  MemStatus status = commands.batch_buffer_start(w, gpu_address, intel_mem::BatchMode::Privileged);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  if (layout.pool_offset != 0) {
    status = commands.batch_buffer_start(w, gpu_address + layout.pool_offset, intel_mem::BatchMode::Privileged);
    if (status != MemStatus::Ok) [[unlikely]] return status;
  }
  return MemStatus::Ok;
}

}  // namespace hardware::intel_skl
