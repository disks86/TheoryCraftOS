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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"
#include <initializer_list>

namespace hardware::adreno_a3xx {

using adreno_cs::StreamWriter;
using adreno_cs::WriterError;
namespace pe = pkt_enums;

namespace {

constexpr uint32_t kRbbmClockCtlBatchMask = 0xfffcffff;     // 11.2 step 1, 16: bits 17:16 cleared on A320
constexpr uint32_t kInvalidateAll = 0x7fff;
constexpr uint32_t kVertexReuse = 0x0000000b;
constexpr uint32_t kUcheInvalidateAll = 0x90000000;         // OPCODE INVALIDATE (1 << 28) | ENTIRE_CACHE (bit 31)
constexpr uint32_t kPointMinMax = 0xffc00010;               // min 1.0, max 4092.0 (12.4)
constexpr uint32_t kPointSizeHalf = 8;                      // 0.5 in 12.4
constexpr uint32_t kHalfOne = 0x3c00;                       // 1.0 as a half float

// write_registers of a short literal list.
void write_regs(StreamWriter& out, uint32_t reg, std::initializer_list<uint32_t> values) {
  out.write_registers(reg, ArrayView<const uint32_t>(values.begin(), values.size()));
}

bool check(StreamWriter& out, bool condition) {
  if (!condition) [[unlikely]] out.reject(WriterError::BadArgument);
  return condition;
}

uint32_t stage_block(ShaderStage stage) { return stage == ShaderStage::Vertex ? pe::adreno_state_block::kSbVertShader : pe::adreno_state_block::kSbFragShader; }

// CP_LOAD_STATE dword 0.
uint32_t load_state_0(uint32_t dst_off, uint32_t source, uint32_t block, uint32_t units) {
  return pkt::kLoadState_0_DstOff.place(dst_off) | pkt::kLoadState_0_StateSrc.place(source) | pkt::kLoadState_0_StateBlock.place(block) |
         pkt::kLoadState_0_NumUnit.place(units);
}

uint32_t saturating_add(uint32_t value, int32_t bias) {
  const int64_t sum = int64_t{value} + bias;
  return sum < 0 ? 0u : sum > 0xffffffffll ? 0xffffffffu : static_cast<uint32_t>(sum);
}

}  // namespace

// --- 11.2 ---

void emit_dummy_draw(StreamWriter& out, bool use_visibility) {
  const uint32_t initiator = pkt::kDrawIndx_1_PrimType.place(pe::pc_di_primtype::kDiPtPointlistPsize) |
                             pkt::kDrawIndx_1_SourceSelect.place(pe::pc_di_src_sel::kDiSrcSelAutoIndex) |
                             pkt::kDrawIndx_1_VisCull.place(use_visibility ? pe::pc_di_vis_cull_mode::kUseVisibility : pe::pc_di_vis_cull_mode::kIgnoreVisibility) |
                             pkt::kDrawIndx_1_PreDrawInitiatorEnable.place(1);
  out.packet(pkt::kOpDrawIndx, {0, initiator, 0});
}

void emit_state_restore(StreamWriter& out, const ChipConfig& chip, uint32_t query_base) {
  if (!check(out, chip.valid())) [[unlikely]] return;
  // 1.
  if (chip.a320()) out.reg_rmw(reg::kRbbmClockCtl, kRbbmClockCtlBatchMask, 0);
  // 2.
  out.wait_for_idle();
  out.invalidate_state(kInvalidateAll);
  // 3-6.
  out.write_register(reg::kPcVertexReuseBlockCntl, kVertexReuse);
  out.write_register(reg::kGrasScControl, reg::kGrasScControl_RenderMode.place(0) | reg::kGrasScControl_MsaaSamples.place(0) |
                                              reg::kGrasScControl_RasterMode.place(0));
  out.write_register(reg::kRbMsaaControl, reg::kRbMsaaControl_Disable.place(1) | reg::kRbMsaaControl_Samples.place(0) |
                                              reg::kRbMsaaControl_SampleMask.place(0xffff));
  out.write_register(reg::kRbAlphaRef, 0);
  out.write_register(reg::kGrasClGbClipAdj, 0);
  out.write_register(reg::kGrasTseDebugEco, 1);
  // 7: VS textures in state slots 0-15, FS in 16-31; 14 mip addresses per texture.
  out.write_register(reg::kTpl1TpVsTexOffset, 0);
  out.write_register(reg::kTpl1TpFsTexOffset, reg::kTpl1TpFsTexOffset_Sampleroffset.place(16) | reg::kTpl1TpFsTexOffset_Memobjoffset.place(16) |
                                                  reg::kTpl1TpFsTexOffset_Basetableptr.place(224));
  // 8.
  write_regs(out, reg::kVpcVaryCylwrapEnable0, {0, 0});
  out.write_register(reg::kUnknown0e43, 1);
  out.write_register(reg::kUnknown0f03, 1);
  out.write_register(reg::kUnknown0ee0, 3);
  out.write_register(reg::kUnknown0c3d, 1);
  out.write_register(reg::kHlsqPerfcounter0Select, 0);
  write_regs(out, reg::kHlsqConstVspresvRangeReg, {0, 0});
  // 9.
  out.wait_for_idle();
  write_regs(out, reg::kUcheCacheInvalidate0Reg, {0, kUcheInvalidateAll});
  // 10.
  out.write_register(reg::kGrasClClipCntl, 0);
  out.write_register(reg::kGrasSuPointMinmax, kPointMinMax);
  out.write_register(reg::kGrasSuPointSize, kPointSizeHalf);
  out.write_register(reg::kPcRestartIndex, 0xffffffff);
  out.write_register(reg::kRbWindowOffset, 0);
  write_regs(out, reg::kRbBlendRed, {0, 0, 0, reg::kRbBlendAlpha_Uint.place(0xff) | reg::kRbBlendAlpha_Float.place(kHalfOne)});
  for (uint32_t plane = 0; plane < reg::kGrasClUserPlaneX.count; ++plane) write_regs(out, reg::kGrasClUserPlaneX.at(plane), {0, 0, 0, 0});
  out.write_register(reg::kPcVstreamControl, 0);
  // 11.
  out.event_write(pkt::kEventCacheFlush);
  // 12.
  if (chip.p0()) emit_dummy_draw(out, false);
  // 13.
  out.nop(4);
  out.wait_for_idle();
  if (query_base != 0) out.write_register(reg::kCpScratchReg4, query_base);
}

// --- 11.4 ---

bool plan_private_memory(uint32_t per_fiber_bytes, const ChipConfig& chip, PrivateMemoryPlan* out) {
  *out = PrivateMemoryPlan();
  if (!chip.valid()) [[unlikely]] return false;
  if (per_fiber_bytes == 0) return true;
  if (per_fiber_bytes > 255u * kPrivateFiberAlignment) [[unlikely]] return false;   // MEMSIZEPERITEM: 8 bits of 128 bytes
  const uint32_t fiber = (per_fiber_bytes + kPrivateFiberAlignment - 1) & ~(kPrivateFiberAlignment - 1);
  const uint64_t sp = (uint64_t{fiber} * kFibersPerSp + 4095) & ~uint64_t{4095};
  if ((sp >> 7) > 0xffff || (sp >> 10) > 0x7fff) [[unlikely]] return false;           // HWSTACKOFFSET, TOTALPVTMEMSIZE
  out->per_fiber = fiber;
  out->per_sp = static_cast<uint32_t>(sp);
  out->total = static_cast<uint32_t>(sp * chip.info->shader_cores);
  return true;
}

void emit_private_memory(StreamWriter& out, ShaderStage stage, const PrivateMemoryPlan& plan, uint32_t address) {
  if (!check(out, (address & 31) == 0 && (plan.per_fiber != 0 || address == 0))) [[unlikely]] return;
  const uint32_t param = reg::kSpVsPvtMemParam_Memsizeperitem.place(plan.per_fiber >> reg::kSpVsPvtMemParam_MemsizeperitemShift) |
                         reg::kSpVsPvtMemParam_Hwstackoffset.place(plan.per_sp >> reg::kSpVsPvtMemParam_HwstackoffsetShift);
  const uint32_t size = reg::kSpVsPvtMemSize_Totalpvtmemsize.place(plan.per_sp >> reg::kSpVsPvtMemSize_TotalpvtmemsizeShift);
  const uint32_t base = stage == ShaderStage::Vertex ? reg::kSpVsPvtMemParam : reg::kSpFsPvtMemParam;
  write_regs(out, base, {param, plan.per_fiber ? address : 0u, size});
}

// --- 11.5 ---

void emit_hlsq_flush(StreamWriter& out) { out.event_write(pkt::kEventHlsqFlush); }

void emit_constants(StreamWriter& out, ShaderStage stage, uint32_t first, ArrayView<const uint32_t> values) {
  const uint32_t vec4 = static_cast<uint32_t>(values.size() / 4);
  if (!check(out, !values.empty() && values.size() % 4 == 0 && first <= kStageConstantVec4 && vec4 <= kStageConstantVec4 - first)) [[unlikely]]
    return;
  const uint32_t head[] = {load_state_0(first * 2, pe::adreno_state_src::kSsDirect, stage_block(stage), vec4 * 2),
                           pkt::kLoadState_1_StateType.place(pe::adreno_state_type::kStConstants)};
  out.packet_parts(pkt::kOpLoadState, ArrayView<const uint32_t>(head, 2), values);
}

void emit_constants_indirect(StreamWriter& out, ShaderStage stage, uint32_t first, uint32_t vec4_count, uint32_t address) {
  if (!check(out, vec4_count != 0 && first % 8 == 0 && first <= kStageConstantVec4 && vec4_count <= kStageConstantVec4 - first &&
                      (address & 3) == 0 && address != 0)) [[unlikely]]
    return;
  out.wait_for_idle();   // 16: an indirect constant load after other loads can hang the 0x03000600 part; done everywhere
  out.packet(pkt::kOpLoadState, {load_state_0(first * 2, pe::adreno_state_src::kSsIndirect, stage_block(stage), vec4_count * 2),
                                 address | pkt::kLoadState_1_StateType.place(pe::adreno_state_type::kStConstants)});
}

void emit_address_table(StreamWriter& out, ShaderStage stage, uint32_t first, ArrayView<const uint32_t> addresses) {
  const uint32_t padded = static_cast<uint32_t>((addresses.size() + 3) / 4 * 4);
  const uint32_t vec4 = padded / 4;
  if (!check(out, !addresses.empty() && addresses.size() <= kMaxAddressTable && first <= kStageConstantVec4 && vec4 <= kStageConstantVec4 - first))
    [[unlikely]] return;
  const uint32_t head[] = {load_state_0(first * 2, pe::adreno_state_src::kSsDirect, stage_block(stage), vec4 * 2),
                           pkt::kLoadState_1_StateType.place(pe::adreno_state_type::kStConstants)};
  uint32_t body[kMaxAddressTable];
  ArrayView<uint32_t> view(body, padded);
  view.fill(0xffffffff);   // the padding
  (void)view.first(addresses.size()).copy_from(addresses);   // (fits: padded >= size)
  out.packet_parts(pkt::kOpLoadState, ArrayView<const uint32_t>(head, 2), ArrayView<const uint32_t>(body, padded));
}

// --- 11.6 ---

uint32_t vertex_input_components(const VertexInputs& inputs) {
  if (inputs.attributes.empty()) return 1;
  uint32_t total = 0;
  for (const VertexAttribute& a : inputs.attributes) {
    const uint32_t mask = a.write_mask & 0xfu;
    total += mask ? 32u - static_cast<uint32_t>(__builtin_clz(mask)) : 0u;   // highest written component + 1
  }
  return total;
}

void emit_vertex_fetch(StreamWriter& out, const VertexInputs& inputs) {
  const bool system_values = inputs.vertex_id_regid != kRegidNone || inputs.instance_id_regid != kRegidNone || inputs.vertex_count_regid != kRegidNone;
  const uint32_t slots = inputs.attributes.empty() ? 1u : static_cast<uint32_t>(inputs.attributes.size());
  if (!check(out, slots <= kMaxVertexSlots)) [[unlikely]] return;
  uint32_t fetch[2 * kMaxVertexSlots];
  uint32_t decode[kMaxVertexSlots];
  if (inputs.attributes.empty()) {
    // The hardware needs at least one slot.
    if (!check(out, inputs.dummy_address != 0)) [[unlikely]] return;
    fetch[0] = reg::kVfdFetchInstr0_Fetchsize.place(0) | reg::kVfdFetchInstr0_Bufstride.place(0) | reg::kVfdFetchInstr0_Indexcode.place(0) |
               reg::kVfdFetchInstr0_Steprate.place(1) | reg::kVfdFetchInstr0_Switchnext.place(system_values);
    fetch[1] = inputs.dummy_address;
    decode[0] = reg::kVfdDecodeInstr_Constfill.place(1) | reg::kVfdDecodeInstr_Writemask.place(1) |
                reg::kVfdDecodeInstr_Format.place(enums::a3xx_vtx_fmt::kVfmt8Unorm) | reg::kVfdDecodeInstr_Swap.place(0) |
                reg::kVfdDecodeInstr_Regid.place(regid(0, 0)) | reg::kVfdDecodeInstr_Shiftcnt.place(1) | reg::kVfdDecodeInstr_Lastcompvalid.place(1) |
                reg::kVfdDecodeInstr_Switchnext.place(system_values);
  } else {
    uint32_t j = 0;
    for (const VertexAttribute& a : inputs.attributes) {
      const bool last = j + 1 == slots;
      const bool next = !last || system_values;
      // SHIFTCNT (= element bytes) is 5 bits wide, FETCHSIZE (element bytes - 1) 7 bits: SHIFTCNT bounds the element at 31 bytes.
      if (!check(out, a.element_bytes >= 1 && a.element_bytes <= 31 && a.stride <= 511 && (a.write_mask & 0xf) != 0 && a.divisor <= 255 &&
                          a.format < 64 && a.swap < 4)) [[unlikely]]
        return;
      fetch[2 * j] = reg::kVfdFetchInstr0_Fetchsize.place(a.element_bytes - 1) | reg::kVfdFetchInstr0_Bufstride.place(a.stride) |
                     reg::kVfdFetchInstr0_Switchnext.place(next) | reg::kVfdFetchInstr0_Indexcode.place(j) |
                     reg::kVfdFetchInstr0_Instanced.place(a.instanced) | reg::kVfdFetchInstr0_Steprate.place(a.divisor > 1 ? a.divisor : 1u);
      fetch[2 * j + 1] = a.address;
      decode[j] = reg::kVfdDecodeInstr_Constfill.place(1) | reg::kVfdDecodeInstr_Writemask.place(a.write_mask) |
                  reg::kVfdDecodeInstr_Format.place(a.format) | reg::kVfdDecodeInstr_Swap.place(a.swap) | reg::kVfdDecodeInstr_Regid.place(a.regid) |
                  reg::kVfdDecodeInstr_Shiftcnt.place(a.element_bytes) | reg::kVfdDecodeInstr_Lastcompvalid.place(1) |
                  reg::kVfdDecodeInstr_Int.place(a.integer) | reg::kVfdDecodeInstr_Switchnext.place(next);
      ++j;
    }
  }
  out.write_registers(reg::kVfdFetchInstr0.at(0), ArrayView<const uint32_t>(fetch, 2 * slots));
  out.write_registers(reg::kVfdDecodeInstr.at(0), ArrayView<const uint32_t>(decode, slots));
  write_regs(out, reg::kVfdControl0,
                      {reg::kVfdControl0_Totalattrtovs.place(vertex_input_components(inputs)) | reg::kVfdControl0_Packetsize.place(2) |
                           reg::kVfdControl0_Strmdecinstrcnt.place(slots) | reg::kVfdControl0_Strmfetchinstrcnt.place(slots),
                       reg::kVfdControl1_Maxstorage.place(1) | reg::kVfdControl1_Regid4vtx.place(inputs.vertex_id_regid) |
                           reg::kVfdControl1_Regid4inst.place(inputs.instance_id_regid)});
  out.write_register(reg::kVfdVsThreadingThreshold, reg::kVfdVsThreadingThreshold_RegidThreshold.place(15) |
                                                        reg::kVfdVsThreadingThreshold_RegidVtxcnt.place(inputs.vertex_count_regid));
}

// --- 11.9 ---

uint32_t draw_initiator(const Draw& draw) {
  const bool indexed = draw.index_size != IndexSize::None;
  // 16-bit 0, 32-bit bit 11, 8-bit bit 13 (SMALL_INDEX).
  const uint32_t size_bits = draw.index_size == IndexSize::U32 ? pkt::kDrawIndx_1_IndexSize.place(1)
                             : draw.index_size == IndexSize::U8 ? pkt::kDrawIndx_1_SmallIndex.place(1)
                                                                 : 0u;
  const uint32_t instances = draw.instances ? draw.instances - 1 : 0;
  return pkt::kDrawIndx_1_PrimType.place(static_cast<uint32_t>(draw.primitive)) |
         pkt::kDrawIndx_1_SourceSelect.place(indexed ? pe::pc_di_src_sel::kDiSrcSelDma : pe::pc_di_src_sel::kDiSrcSelAutoIndex) |
         pkt::kDrawIndx_1_VisCull.place(draw.use_visibility ? pe::pc_di_vis_cull_mode::kUseVisibility : pe::pc_di_vis_cull_mode::kIgnoreVisibility) |
         size_bits | pkt::kDrawIndx_1_PreDrawInitiatorEnable.place(1) | pkt::kDrawIndx_1_NumInstances.place(instances);
}

void emit_draw(StreamWriter& out, const ChipConfig& chip, const Draw& draw) {
  const bool indexed = draw.index_size != IndexSize::None;
  const uint32_t index_bytes = draw.index_size == IndexSize::U8 ? 1u : draw.index_size == IndexSize::U16 ? 2u : 4u;
  if (!check(out, chip.valid() && draw.count != 0 && draw.instances >= 1 && draw.instances <= 256 && (indexed || !draw.restart))) [[unlikely]] return;
  uint64_t index_base = 0, index_size = 0;
  if (indexed) {
    index_base = uint64_t{draw.index_address} + uint64_t{draw.first_index} * index_bytes;
    index_size = uint64_t{draw.count} * index_bytes;
    if (!check(out, draw.index_address != 0 && index_base + index_size <= (uint64_t{1} << 32))) [[unlikely]] return;
  }
  // 16: the dummy draw before every draw on patch level 0.
  if (chip.p0()) {
    emit_dummy_draw(out, true);
    out.write_register(reg::kHlsqConstVspresvRangeReg, 0);
  }
  out.write_register(reg::kPcVertexReuseBlockCntl, kVertexReuse);
  uint32_t min_index, max_index;
  if (indexed) {
    const bool unknown = draw.min_index == 0 && draw.max_index == 0xffffffff;
    const int32_t bias = static_cast<int32_t>(draw.first_vertex);
    min_index = unknown ? 0u : saturating_add(draw.min_index, bias);
    max_index = unknown ? 0xffffffffu : saturating_add(draw.max_index, bias);
  } else {
    min_index = draw.first_vertex;
    const uint64_t last = uint64_t{draw.first_vertex} + draw.count - 1;
    max_index = last > 0xffffffffull ? 0xffffffffu : static_cast<uint32_t>(last);   // saturating
  }
  // VFD_INDEX_MIN, MAX, VFD_INSTANCEID_OFFSET, VFD_INDEX_OFFSET are consecutive.
  write_regs(out, reg::kVfdIndexMin, {min_index, max_index, draw.first_instance, draw.first_vertex});
  out.write_register(reg::kPcRestartIndex, draw.restart ? draw.restart_index : 0xffffffffu);
  const uint32_t initiator = draw_initiator(draw);
  if (indexed) {
    out.packet(pkt::kOpDrawIndx, {0, initiator, draw.count, static_cast<uint32_t>(index_base), static_cast<uint32_t>(index_size)});
  } else {
    out.packet(pkt::kOpDrawIndx, {0, initiator, draw.count});
  }
}

}  // namespace hardware::adreno_a3xx
