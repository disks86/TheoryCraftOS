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

// Draw and query packets of the A4xx user-side driver; see AdrenoA4xxDraw.hpp and docs/Hardware/Qualcomm/AdrenoA4xx.md 10 and 11.
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

namespace hardware::adreno_a4xx {

using adreno_cs::StreamWriter;
using adreno_cs::WriterError;

namespace {

constexpr uint32_t kSourceDma = 0, kSourceAutoIndex = 2;
constexpr uint8_t kDrawIndxOffset = adreno_cs::op::kCpDrawIndxOffset, kDrawIndirect = adreno_cs::op::kCpDrawIndirect,
                  kDrawIndxIndirect = adreno_cs::op::kCpDrawIndxIndirect;

// Bytes per index, 0 for a non-indexed draw.
constexpr uint32_t index_bytes(IndexSize s) {
  constexpr uint32_t kBytes[4] = {0, 1, 2, 4};
  return kBytes[static_cast<uint32_t>(s) & 3];
}

bool valid_primitive(Primitive p) {
  const uint32_t v = static_cast<uint32_t>(p);
  return v >= 1 && v <= 0xd;
}

// The index-buffer address and the bytes left from it, with the first index applied. False when the draw does not fit the buffer or
// the address is not aligned to the index size.
bool index_range(IndexSize size, uint32_t address, uint32_t bytes, uint32_t first, uint32_t count, uint32_t& start, uint32_t& left) {
  const uint64_t isize = index_bytes(size);
  if (address == 0 || (address & (isize - 1)) != 0) [[unlikely]] return false;
  const uint64_t skip = static_cast<uint64_t>(first) * isize;
  const uint64_t needed = skip + static_cast<uint64_t>(count) * isize;
  if (needed > bytes || static_cast<uint64_t>(address) + bytes > 0x100000000ull) [[unlikely]] return false;
  start = address + static_cast<uint32_t>(skip);
  left = bytes - static_cast<uint32_t>(skip);
  return true;
}

void record(StreamWriter& out, DrawPositions* positions) {
  if (positions == nullptr) return;
  // The header is the next dword; the initiator follows it.
  if (!positions->push_back(out.dwords() + 1)) [[unlikely]] out.reject(WriterError::OutOfMemory);
}

}  // namespace

uint32_t draw_initiator(Primitive primitive, IndexSize index, Visibility visibility) {
  const bool indexed = index != IndexSize::None;
  // INDEX_SIZE: 0 8-bit, 1 16-bit, 2 32-bit; 0 for an auto-indexed draw.
  const uint32_t size_code = indexed ? static_cast<uint32_t>(index) - 1 : 0;
  return (static_cast<uint32_t>(primitive) & 0x3f) | ((indexed ? kSourceDma : kSourceAutoIndex) << 6) | (static_cast<uint32_t>(visibility) << 8) |
         (size_code << 10);
}

void emit_draw(StreamWriter& out, const Draw& draw, DrawPositions* positions) {
  if (!out.ok()) [[unlikely]] return;
  const bool indexed = draw.index_size != IndexSize::None;
  if (!valid_primitive(draw.primitive) || draw.count == 0 || draw.instances == 0 || (draw.restart && !indexed)) [[unlikely]] {
    out.reject(WriterError::BadArgument);
    return;
  }
  uint32_t start = 0, left = 0;
  if (indexed && !index_range(draw.index_size, draw.index_address, draw.index_buffer_bytes, draw.first_index, draw.count, start, left)) [[unlikely]] {
    out.reject(WriterError::BadArgument);
    return;
  }
  const uint32_t offsets[2] = {draw.first_vertex, draw.first_instance};
  out.write_registers(reg::kVfdIndexOffset, ArrayView<const uint32_t>(offsets, 2));
  out.write_register(reg::kPcRestartIndex, draw.restart ? draw.restart_index : 0xffffffffu);
  record(out, positions);
  const uint32_t initiator = draw_initiator(draw.primitive, draw.index_size, draw.visibility);
  if (indexed) {
    out.packet(kDrawIndxOffset, {initiator, draw.instances, draw.count, 0, start, left});
  } else {
    // Without an index buffer the packet ends after the count.
    out.packet(kDrawIndxOffset, {initiator, draw.instances, draw.count});
  }
}

void emit_draw_indirect(StreamWriter& out, const IndirectDraw& draw, DrawPositions* positions) {
  if (!out.ok()) [[unlikely]] return;
  const bool indexed = draw.index_size != IndexSize::None;
  if (!valid_primitive(draw.primitive) || draw.arguments == 0 || (draw.arguments & 3) != 0 || (draw.restart && !indexed)) [[unlikely]] {
    out.reject(WriterError::BadArgument);
    return;
  }
  uint32_t start = 0, left = 0;
  if (indexed && !index_range(draw.index_size, draw.index_address, draw.index_buffer_bytes, 0, 0, start, left)) [[unlikely]] {
    out.reject(WriterError::BadArgument);
    return;
  }
  out.write_register(reg::kPcRestartIndex, draw.restart ? draw.restart_index : 0xffffffffu);
  record(out, positions);
  const uint32_t initiator = draw_initiator(draw.primitive, draw.index_size, draw.visibility);
  if (indexed) {
    out.packet(kDrawIndxIndirect, {initiator, start, left, draw.arguments});
  } else {
    out.packet(kDrawIndirect, {initiator, draw.arguments});
  }
}

bool patch_draw_visibility(ArrayView<uint32_t> buffer, ArrayView<const uint32_t> positions, Visibility visibility) {
  for (uint32_t at : positions) {
    if (at >= buffer.size()) [[unlikely]] return false;
  }
  for (uint32_t at : positions) buffer[at] = with_visibility(buffer[at], visibility);
  return true;
}

void emit_rect_draw(StreamWriter& out) {
  out.packet(kDrawIndxOffset, {draw_initiator(Primitive::Rectangles, IndexSize::None, Visibility::Ignore), 1, 2});
}

void emit_query_base(StreamWriter& out, uint32_t base) {
  if (!out.ok()) [[unlikely]] return;
  if ((base & 3) != 0) [[unlikely]] {
    out.reject(WriterError::BadArgument);
    return;
  }
  out.wait_for_idle();
  out.write_register(reg::kCpScratch(4), base);
}

void emit_occlusion_sample(StreamWriter& out, uint32_t offset) {
  if (!out.ok()) [[unlikely]] return;
  // The low two bits of RB_SAMPLE_COUNT_CONTROL are control bits.
  if ((offset & 3) != 0) [[unlikely]] {
    out.reject(WriterError::BadArgument);
    return;
  }
  // CP_SET_CONSTANT with bit 31: RB_SAMPLE_COUNT_CONTROL = the value plus CP_SCRATCH_REG4.
  out.packet(adreno_cs::op::kCpSetConstant,
             {(4u << 16) | (reg::kRbSampleCountControl - 0x2000) | (1u << 31), reg::kCpScratch(4), reg::kRbSampleCountControl_Copy.place(1) | offset});
  out.packet(kDrawIndxOffset, {draw_initiator(Primitive::PointsWithSize, IndexSize::None, Visibility::Use), 1, 0});
  out.event_write(adreno_cs::event::kZpassDone);
}

uint64_t occlusion_result(ArrayView<const uint64_t> start_end_pairs) {
  uint64_t total = 0;
  const uint64_t pairs = start_end_pairs.size() / 2;
  for (uint64_t i = 0; i < pairs; ++i) total += start_end_pairs[2 * i + 1] - start_end_pairs[2 * i];
  return total;
}

void emit_timestamp_sample(StreamWriter& out, uint32_t offset, uint32_t scratch) {
  if (!out.ok()) [[unlikely]] return;
  if ((offset & 3) != 0 || scratch == 0 || (scratch & 7) != 0 || scratch > 0xffffffffu - 16) [[unlikely]] {
    out.reject(WriterError::BadArgument);
    return;
  }
  // The 64-bit counter to scratch + 0.
  out.reg_to_mem(reg::kRbbmPerfctrCp0Lo, 1, scratch, true);
  // The destination: the offset, plus the per-tile base held in scratch 4.
  out.mem_write(scratch + 8, ArrayView<const uint32_t>(&offset, 1));
  out.reg_to_mem(reg::kCpScratch(4), 1, scratch + 8, false, true);
  out.mem_to_reg(reg::kCpMeNrtAddr, 1, scratch + 8);
  out.mem_to_reg(reg::kCpMeNrtData, 1, scratch);
  out.mem_to_reg(reg::kCpMeNrtData, 1, scratch + 4);
}

uint64_t cycles_to_nanoseconds(uint64_t cycles, uint64_t max_frequency_hz) {
  if (max_frequency_hz == 0) [[unlikely]] return 0;
  // Split to keep cycles x 1e9 from overflowing.
  const uint64_t seconds = cycles / max_frequency_hz;
  const uint64_t rest = cycles % max_frequency_hz;
  return seconds * 1000000000ull + (rest * 1000000000ull) / max_frequency_hz;
}

}  // namespace hardware::adreno_a4xx
