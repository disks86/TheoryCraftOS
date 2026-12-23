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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

namespace hardware::adreno_a5xx {

using adreno_cs::StreamWriter;
namespace src = penum::pc_di_src_sel;

const char* draw_error_name(DrawError error) {
  switch (error) {
    case DrawError::None: return "none";
    case DrawError::BadArgument: return "bad argument";
    case DrawError::Stream: return "command stream";
  }
  return "?";
}

namespace {

constexpr uint32_t kMaxPrimitive = penum::pc_di_primtype::kDiPtPatches31;

DrawError finish(const StreamWriter& out) { return out.ok() ? DrawError::None : DrawError::Stream; }

uint32_t index_size_field(IndexSize index) {
  return index == IndexSize::U8 ? penum::a4xx_index_size::kIndex4Size8Bit
         : index == IndexSize::U16 ? penum::a4xx_index_size::kIndex4Size16Bit
                                   : penum::a4xx_index_size::kIndex4Size32Bit;
}

bool primitive_ok(uint32_t primitive) { return primitive != penum::pc_di_primtype::kDiPtNone && primitive <= kMaxPrimitive; }

}  // namespace

uint32_t draw_initiator(uint32_t primitive, uint32_t source, bool use_visibility, IndexSize index) {
  using namespace packet::cp_draw_indx_offset;
  return kDword0_PrimType.place(primitive) | kDword0_SourceSelect.place(source) |
         kDword0_VisCull.place(use_visibility ? penum::pc_di_vis_cull_mode::kUseVisibility : penum::pc_di_vis_cull_mode::kIgnoreVisibility) |
         (index != IndexSize::None ? kDword0_IndexSize.place(index_size_field(index)) : 0u);
}

DrawError emit_draw(StreamWriter& out, const DrawDesc& d) {
  if (!primitive_ok(d.primitive) || d.count == 0 || d.instances == 0) [[unlikely]] return DrawError::BadArgument;
  const bool indexed = d.index != IndexSize::None;
  if (indexed) {
    const uint32_t bytes = index_bytes(d.index);
    if (d.index_address == 0 || (d.index_address & (bytes - 1)) != 0 || d.count > d.max_indices) [[unlikely]] return DrawError::BadArgument;
  }
  out.write_register(reg::kVfdIndexOffset, static_cast<uint32_t>(d.vertex_offset));
  out.write_register(reg::kVfdInstanceStartOffset, d.first_instance);
  const uint32_t word = draw_initiator(d.primitive, indexed ? src::kDiSrcSelDma : src::kDiSrcSelAutoIndex, d.use_visibility, d.index);
  if (!indexed) {
    out.packet(op::kCpDrawIndxOffset, {word, d.instances, d.count});
  } else {
    out.packet(op::kCpDrawIndxOffset, {word, d.instances, d.count, 0, static_cast<uint32_t>(d.index_address), static_cast<uint32_t>(d.index_address >> 32),
                                       d.max_indices});
  }
  return finish(out);
}

DrawError emit_draw_indirect(StreamWriter& out, const IndirectDraw& d) {
  if (!primitive_ok(d.primitive) || d.arguments == 0 || (d.arguments & 3) != 0) [[unlikely]] return DrawError::BadArgument;
  const uint32_t lo = static_cast<uint32_t>(d.arguments), hi = static_cast<uint32_t>(d.arguments >> 32);
  if (d.index == IndexSize::None) {
    out.packet(op::kCpDrawIndirect, {draw_initiator(d.primitive, src::kDiSrcSelAutoIndex, d.use_visibility, d.index), lo, hi});
    return finish(out);
  }
  if (d.index_buffer == 0 || (d.index_buffer & (index_bytes(d.index) - 1)) != 0) [[unlikely]] return DrawError::BadArgument;
  out.packet(op::kCpDrawIndxIndirect, {draw_initiator(d.primitive, src::kDiSrcSelDma, d.use_visibility, d.index), static_cast<uint32_t>(d.index_buffer),
                                       static_cast<uint32_t>(d.index_buffer >> 32), d.max_indices, lo, hi});
  return finish(out);
}

DrawError emit_draw_auto(StreamWriter& out, const AutoDraw& d) {
  using namespace packet::cp_draw_auto;
  if (!primitive_ok(d.primitive) || d.instances == 0 || d.counter_address == 0 || (d.counter_address & 3) != 0 || d.stride == 0 ||
      kDword5_Stride.place(d.stride) != d.stride) [[unlikely]]
    return DrawError::BadArgument;
  out.wait_mem_writes();
  out.wait_for_me();
  out.packet(op::kCpDrawAuto, {draw_initiator(d.primitive, src::kDiSrcSelAutoXfb, d.use_visibility, IndexSize::None), d.instances,
                               static_cast<uint32_t>(d.counter_address), static_cast<uint32_t>(d.counter_address >> 32), d.counter_offset,
                               kDword5_Stride.place(d.stride)});
  return finish(out);
}

DrawError emit_dispatch(StreamWriter& out, const Dispatch& d) {
  uint64_t global[3];
  for (uint32_t i = 0; i < 3; ++i) {
    if (d.local[i] == 0 || d.local[i] > kMaxLocalSize) [[unlikely]] return DrawError::BadArgument;
    global[i] = uint64_t{d.local[i]} * d.groups[i];
    if (d.indirect == 0 && (d.groups[i] == 0 || global[i] > 0xFFFFFFFFull)) [[unlikely]] return DrawError::BadArgument;
  }
  if (d.indirect != 0 && (d.indirect & 3) != 0) [[unlikely]] return DrawError::BadArgument;
  const uint32_t local = reg::kHlsqCsNdrange0_Kerneldim.place(3) | reg::kHlsqCsNdrange0_Localsizex.place(d.local[0] - 1) |
                         reg::kHlsqCsNdrange0_Localsizey.place(d.local[1] - 1) | reg::kHlsqCsNdrange0_Localsizez.place(d.local[2] - 1);
  // Global sizes come from the indirect buffer's group counts in the indirect case: the CP fills them, the values here are the direct ones.
  const uint32_t ndrange[7] = {local,
                               d.indirect == 0 ? static_cast<uint32_t>(global[0]) : 0u, d.offset[0],
                               d.indirect == 0 ? static_cast<uint32_t>(global[1]) : 0u, d.offset[1],
                               d.indirect == 0 ? static_cast<uint32_t>(global[2]) : 0u, d.offset[2]};
  out.write_registers(reg::kHlsqCsNdrange0, ArrayView<const uint32_t>(ndrange, 7));
  const uint32_t one[3] = {1, 1, 1};
  out.write_registers(reg::kHlsqCsKernelGroupX, ArrayView<const uint32_t>(one, 3));
  if (d.indirect == 0) {
    out.packet(op::kCpExecCs, {0, d.groups[0], d.groups[1], d.groups[2]});
  } else {
    using namespace packet::cp_exec_cs_indirect;
    out.packet(op::kCpExecCsIndirect, {0, static_cast<uint32_t>(d.indirect), static_cast<uint32_t>(d.indirect >> 32),
                                       kDword3_Localsizex.place(d.local[0] - 1) | kDword3_Localsizey.place(d.local[1] - 1) |
                                           kDword3_Localsizez.place(d.local[2] - 1)});
  }
  return finish(out);
}

}  // namespace hardware::adreno_a5xx
