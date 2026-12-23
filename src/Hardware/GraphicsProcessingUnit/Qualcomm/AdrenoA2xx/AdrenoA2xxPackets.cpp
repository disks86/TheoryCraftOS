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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxPerfCounters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"

namespace hardware::adreno_a2xx {

using adreno_cs::WriterError;
namespace op = adreno_cs::op;

namespace {

bool refuse(StreamWriter& out) {
  out.reject(WriterError::BadArgument);
  return false;
}

// The range [offset, offset + count) lies in the space and its start in the 11-bit field.
bool constant_range_ok(ConstantSpace space, uint32_t offset, uint64_t count) {
  const uint32_t index = static_cast<uint32_t>(space);
  if (index > 4 || count == 0 || offset > kConstantOffsetMask) return false;
  const uint32_t limit = kConstantSpaceDwords[index];
  return offset < limit && count <= limit - offset;
}

bool source_is_dma(uint32_t initiator) { return ((initiator & kInitiatorSourceMask) >> kInitiatorSourceShift) == static_cast<uint32_t>(IndexSource::Dma); }

// The index buffer of a DMA draw must be given and hold `count` indices of the initiator's size; the other sources carry none.
bool index_buffer_ok(uint32_t initiator, uint32_t count, uint32_t address, uint32_t bytes) {
  if (!source_is_dma(initiator)) return address == 0 && bytes == 0;
  const uint32_t size_code = ((initiator >> 11) & 1u) | ((initiator >> 12) & 2u);
  if (size_code > 2) return false;
  const uint64_t needed = uint64_t{count} * index_bytes(static_cast<IndexSize>(size_code));
  return address != 0 && bytes != 0 && bytes >= needed;
}

}  // namespace

void set_constant(StreamWriter& out, ConstantSpace space, uint32_t offset, ArrayView<const uint32_t> values) {
  if (!out.ok()) [[unlikely]] return;
  if (!constant_range_ok(space, offset, values.size()) || values.size() >= adreno_cs::kPkt3MaxCount) [[unlikely]] {
    (void)refuse(out);
    return;
  }
  const uint32_t header = constant_header(space, offset);
  out.packet_parts(op::kCpSetConstant, ArrayView<const uint32_t>(&header, 1), values);
}

void set_context_registers(StreamWriter& out, uint32_t reg, ArrayView<const uint32_t> values) {
  if (reg < kContextRegisterFirst || reg >= kContextRegisterEnd) [[unlikely]] {
    (void)refuse(out);
    return;
  }
  set_constant(out, ConstantSpace::Register, reg - kContextRegisterFirst, values);
}

void load_constant_context(StreamWriter& out, uint32_t base_address, ConstantSpace space, uint32_t offset, uint32_t count) {
  if (!out.ok()) [[unlikely]] return;
  // The source dword is read at base + 4 x offset; bit 24 of the type/offset dword (shadowing) stays clear.
  if (!constant_range_ok(space, offset, count) || (base_address & 3) != 0 || base_address == 0) [[unlikely]] {
    (void)refuse(out);
    return;
  }
  out.packet(op::kCpLoadConstantContext, {base_address, constant_header(space, offset), count});
}

void im_load_immediate(StreamWriter& out, ShaderStage stage, uint32_t start, ArrayView<const uint32_t> program) {
  if (!out.ok()) [[unlikely]] return;
  const uint64_t dwords = program.size();
  if (dwords == 0 || dwords % kInstructionDwords != 0 || dwords > 0xFFFF || start > 0xFFFF || dwords + 2 >= adreno_cs::kPkt3MaxCount) [[unlikely]] {
    (void)refuse(out);
    return;
  }
  const uint32_t head[2] = {static_cast<uint32_t>(stage), start << 16 | static_cast<uint32_t>(dwords)};
  out.packet_parts(op::kCpImLoadImmediate, ArrayView<const uint32_t>(head, 2), program);
}

void im_load(StreamWriter& out, ShaderStage stage, uint32_t address, uint32_t start, uint32_t dwords) {
  if (!out.ok()) [[unlikely]] return;
  if ((address & 3) != 0 || address == 0 || dwords == 0 || dwords % kInstructionDwords != 0 || dwords > 0xFFFF || start > 0xFFFF) [[unlikely]] {
    (void)refuse(out);
    return;
  }
  out.packet(op::kCpImLoad, {address | static_cast<uint32_t>(stage), start << 16 | dwords});
}

void set_shader_bases(StreamWriter& out, uint32_t word) {
  if (!out.ok()) [[unlikely]] return;
  out.packet(op::kCpSetShaderBases, {word});
}

void set_draw_init_flags(StreamWriter& out, uint32_t value) {
  if (!out.ok()) [[unlikely]] return;
  out.packet(op::kCpSetDrawInitFlags, {value});
}

void draw_a22x(StreamWriter& out, uint32_t initiator, uint32_t count, uint32_t index_address, uint32_t index_buffer_bytes) {
  if (!out.ok()) [[unlikely]] return;
  if (count == 0 || !index_buffer_ok(initiator, count, index_address, index_buffer_bytes)) [[unlikely]] {
    (void)refuse(out);
    return;
  }
  if (source_is_dma(initiator)) return out.packet(op::kCpDrawIndx, {0u, initiator, count, index_address, index_buffer_bytes});
  out.packet(op::kCpDrawIndx, {0u, initiator, count});
}

void draw_a20x(StreamWriter& out, uint32_t initiator, uint32_t index_address, uint32_t index_buffer_bytes) {
  if (!out.ok()) [[unlikely]] return;
  const uint32_t count = initiator >> 16;
  if (count == 0 || !index_buffer_ok(initiator, count, index_address, index_buffer_bytes)) [[unlikely]] {
    (void)refuse(out);
    return;
  }
  if (source_is_dma(initiator)) return out.packet(op::kCpDrawIndx, {0u, initiator, index_address, index_buffer_bytes});
  out.packet(op::kCpDrawIndx, {0u, initiator});
}

void draw_bin_a20x(StreamWriter& out, uint32_t initiator, uint32_t bin_vertex_offset, uint32_t count, uint32_t index_address,
                   uint32_t index_buffer_bytes) {
  if (!out.ok()) [[unlikely]] return;
  if (count == 0 || count > kA20xMaxCount || !index_buffer_ok(initiator, count, index_address, index_buffer_bytes)) [[unlikely]] {
    (void)refuse(out);
    return;
  }
  const uint32_t word = initiator | kA20xPreFetchCullEnable | kA20xGrpCullEnable;
  if (source_is_dma(initiator)) return out.packet(op::kCpDrawIndxBin, {0u, word, bin_vertex_offset, count, index_address, index_buffer_bytes});
  out.packet(op::kCpDrawIndxBin, {0u, word, bin_vertex_offset, count});
}

void a20x_dma_workaround(StreamWriter& out, uint32_t dummy_indices_address) {
  if (!out.ok()) [[unlikely]] return;
  if (dummy_indices_address == 0 || (dummy_indices_address & 1) != 0) [[unlikely]] {
    (void)refuse(out);
    return;
  }
  out.wait_register_equal(reg::kRbbmStatus, 0, reg::kRbbmStatus_VgtBusyNoDma.mask(), 1);
  out.packet(op::kCpDrawIndxBin, {0u, kA20xDummyInitiator, 0u, 3u, dummy_indices_address, kA20xDummyIndexBytes});
}

DrawSplitter::DrawSplitter(Primitive prim, uint32_t first, uint32_t count) : first_(first), remaining_(count) {
  switch (prim) {
    case Primitive::LineStrip: overlap_ = 1; break;
    case Primitive::TriStrip: overlap_ = 2; break;
    case Primitive::PointListPsize:
    case Primitive::PointList:
    case Primitive::LineList:
    case Primitive::TriList:
    case Primitive::RectList: overlap_ = 0; break;   // 32766 is a multiple of 1, 2 and 3
    default: valid_ = count <= kMaxDrawVertices; break;   // fans, loops, adjacency: one draw or none
  }
  step_ = kMaxDrawVertices - overlap_;
  if (!valid_) remaining_ = 0;
}

bool DrawSplitter::next(DrawChunk& chunk) {
  if (remaining_ == 0) return false;
  chunk.first = first_;
  chunk.count = remaining_ < kMaxDrawVertices ? remaining_ : kMaxDrawVertices;
  if (remaining_ <= kMaxDrawVertices) {
    remaining_ = 0;
  } else {
    first_ += step_;
    remaining_ -= step_;
  }
  return true;
}

// --- The restore sequence ---

namespace {
// The absolute constants C0-C2 of step 14 as IEEE bit patterns: (0, 0, 0, 0), (20000.0, 1.0, 0.5, 0.0), (2.0, 0.75, 0.375, 0.25).
constexpr uint32_t kRestoreConstants[12] = {
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x469C4000, 0x3F800000, 0x3F000000, 0x00000000, 0x40000000, 0x3F400000, 0x3EC00000, 0x3E800000,
};
constexpr uint32_t kRbBcControlA20x = 0x1C004046;
constexpr uint32_t kPaScVizQueryA20x = 0x20;
constexpr uint32_t kVertexReuseA20x = 2, kOutDeallocA20x = 2, kVertexReuseA22x = 0x3B;
constexpr uint32_t kPmOverride1Perf = 0xFFFFFFFF, kPmOverride2Perf = 0x00000FFF;
constexpr uint32_t kTp0ChickenValue = 2;
constexpr uint32_t kInvalidateAll = 0x7FFF, kInvalidateShaders = 0x300;
constexpr uint32_t kSqVsConstValue = 0x00100020, kSqPsConstValue = 0x000E0120;
constexpr uint32_t kSamplePosValue = 0x88888888;
// Step 12: RBBM_STATUS bits 12, 21, 22, 24-28, 30 must read 0.
constexpr uint32_t kRestoreIdleMask = 0x5F601000;
constexpr uint32_t kInstStoreSplit = 0x180, kShaderBasesSplit = 0x80000180;
}  // namespace

void emit_restore_state(StreamWriter& out, const ChipInfo& chip, const RestoreOptions& options) {
  if (!out.ok()) [[unlikely]] return;
  // 1.
  if (chip.a20x) {
    out.write_register(reg::kRbBcControl, kRbBcControlA20x);
    set_context_register(out, reg::kPaScVizQuery, kPaScVizQueryA20x);
    set_context_register(out, reg::kVgtVertexReuseBlockCntl, kVertexReuseA20x);
    set_context_register(out, reg::kVgtOutDeallocCntl, kOutDeallocA20x);
  } else {
    set_context_register(out, reg::kVgtVertexReuseBlockCntl, kVertexReuseA22x);
  }
  // 2. Perf counters count only with the block clocks forced on.
  out.write_register(reg::kCpPerfmonCntl, options.performance_counters ? 1u : 0u);
  out.write_register(reg::kRbbmPmOverride1, kPmOverride1Perf);
  out.write_register(reg::kRbbmPmOverride2, kPmOverride2Perf);
  out.write_register(reg::kTp0Chicken, kTp0ChickenValue);
  // 3.
  out.invalidate_state(kInvalidateAll);
  // 4. The constant split: VS 32-287, PS 288-511.
  set_context_register(out, reg::kSqVsConst, kSqVsConstValue);
  set_context_register(out, reg::kSqPsConst, kSqPsConstValue);
  // 5.
  set_context_register(out, reg::kVgtMaxVtxIndx, 0xFFFFFFFFu);
  set_context_register(out, reg::kVgtMinVtxIndx, 0);
  set_context_register(out, reg::kVgtIndxOffset, 0);
  // 6.
  set_context_register(out, reg::kSqContextMisc, reg::kSqContextMisc_ScSampleCntl.place(reg::e::a2xx_sq_sample_cntl::kCentersOnly));
  set_context_register(out, reg::kSqInterpolatorCntl, 0xFFFFFFFFu);
  // 7.
  set_context_register(out, reg::kPaScAaConfig, 0);
  set_context_register(out, reg::kPaScLineCntl, 0);
  set_context_register(out, reg::kPaScWindowOffset, 0);
  // 8.
  set_context_register(out, reg::kRbModecontrol, reg::kRbModecontrol_EdramMode.place(reg::e::a2xx_rb_edram_mode::kColorDepth));
  set_context_register(out, reg::kRbSamplePos, kSamplePosValue);
  set_context_register(out, reg::kRbColorDestMask, 0xFFFFFFFFu);
  // 9.
  set_context_register(out, reg::kRbCopyDestInfo,
                       reg::kRbCopyDestInfo_Format.place(reg::e::a2xx_colorformatx::kColorx4_4_4_4) | reg::kRbCopyDestInfo_WriteRed.mask() |
                           reg::kRbCopyDestInfo_WriteGreen.mask() | reg::kRbCopyDestInfo_WriteBlue.mask() | reg::kRbCopyDestInfo_WriteAlpha.mask());
  // 10.
  set_context_register(out, reg::kSqWrapping0, 0);
  set_context_register(out, reg::kSqWrapping1, 0);
  // 11.
  set_draw_init_flags(out, 0);
  // 12.
  out.wait_register_equal(reg::kRbbmStatus, 0, kRestoreIdleMask, 1);
  // 13. The instruction store split (pixel programs from 0x180).
  out.write_register(reg::kSqInstStoreManagment, kInstStoreSplit);
  out.invalidate_state(kInvalidateShaders);
  set_shader_bases(out, kShaderBasesSplit);
  // 14. Absolute constants C0-C2.
  set_constant(out, ConstantSpace::Alu, 0, ArrayView<const uint32_t>(kRestoreConstants, 12));
  // 15.
  set_context_register(out, reg::kRbColorMask,
                       reg::kRbColorMask_WriteRed.mask() | reg::kRbColorMask_WriteGreen.mask() | reg::kRbColorMask_WriteBlue.mask() |
                           reg::kRbColorMask_WriteAlpha.mask());
  set_context_register(out, reg::kRbBlendRed, 0);
  set_context_register(out, reg::kRbBlendGreen, 0);
  set_context_register(out, reg::kRbBlendBlue, 0);
  set_context_register(out, reg::kRbBlendAlpha, 0xFF);
  // 16.
  set_context_register(out, reg::kPaClVteCntl,
                       reg::kPaClVteCntl_VtxW0Fmt.mask() | reg::kPaClVteCntl_VportXScaleEna.mask() | reg::kPaClVteCntl_VportXOffsetEna.mask() |
                           reg::kPaClVteCntl_VportYScaleEna.mask() | reg::kPaClVteCntl_VportYOffsetEna.mask() |
                           reg::kPaClVteCntl_VportZScaleEna.mask() | reg::kPaClVteCntl_VportZOffsetEna.mask());
}

// --- Performance counters ---

bool perf_selection_valid(const PerfSelection& s) {
  if (s.group >= perf::kGroupCount) return false;
  const perf::Group& group = perf::kGroups[s.group];
  if (s.counter >= group.counter_count) return false;
  for (uint32_t i = 0; i < group.countable_count; ++i)
    if (group.countables[i].value == s.countable) return true;
  return false;
}

namespace {
bool selections_ok(ArrayView<const PerfSelection> selections, uint32_t address) {
  if (selections.empty() || (address & 3) != 0 || address == 0 || selections.size() > (0xFFFFFFFFu - address) / 4) return false;
  for (const PerfSelection& s : selections)
    if (!perf_selection_valid(s)) return false;
  return true;
}
void sample(StreamWriter& out, ArrayView<const PerfSelection> selections, uint32_t address) {
  // CP_REG_TO_MEM [LO | ACCUMULATE, address]: Mesa's A2xx form with the count field 0.
  for (uint64_t i = 0; i < selections.size(); ++i) {
    const perf::Counter& counter = perf::kGroups[selections[i].group].counters[selections[i].counter];
    out.packet(op::kCpRegToMem, {counter.lo | 1u << 31, address + static_cast<uint32_t>(i * 4)});
  }
}
}  // namespace

void perf_query_begin(StreamWriter& out, ArrayView<const PerfSelection> selections, uint32_t start_address) {
  if (!out.ok()) [[unlikely]] return;
  if (!selections_ok(selections, start_address)) [[unlikely]] {
    (void)refuse(out);
    return;
  }
  out.wait_for_idle();
  for (const PerfSelection& s : selections) out.write_register(perf::kGroups[s.group].counters[s.counter].select, s.countable);
  sample(out, selections, start_address);
}

void perf_query_end(StreamWriter& out, ArrayView<const PerfSelection> selections, uint32_t end_address) {
  if (!out.ok()) [[unlikely]] return;
  if (!selections_ok(selections, end_address)) [[unlikely]] {
    (void)refuse(out);
    return;
  }
  out.wait_for_idle();
  sample(out, selections, end_address);
}

}  // namespace hardware::adreno_a2xx
