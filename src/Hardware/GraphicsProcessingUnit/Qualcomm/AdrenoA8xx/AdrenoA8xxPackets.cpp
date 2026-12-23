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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxPackets.hpp"

namespace hardware::adreno_a8xx {

namespace pkt = adreno_cs::pkt;
namespace op = adreno_cs::op;

Optional<uint32_t> set_marker_render_mode(uint32_t mode, bool uses_gmem) {
  if (mode > kMarkerModeMask) [[unlikely]] return {};
  return mode | (uses_gmem ? kMarkerUsesGmem : 0u);
}

Optional<uint32_t> cond_write5_word(uint32_t function, bool signed_compare, uint32_t poll, bool write_memory) {
  if (function > 7 || poll > 7) [[unlikely]] return {};
  return pkt::cp_cond_write5::kFunction.place(function) | pkt::cp_cond_write5::kSignedCompare.place(signed_compare ? 1u : 0u) |
         pkt::cp_cond_write5::kPoll.place(poll) | pkt::cp_cond_write5::kWriteMemory.place(write_memory ? 1u : 0u);
}

Optional<uint32_t> wait_reg_mem_word(uint32_t function, bool signed_compare, uint32_t poll, bool write_memory) {
  if (function > 7 || poll > 3) [[unlikely]] return {};
  return pkt::cp_wait_reg_mem::kFunction.place(function) | pkt::cp_wait_reg_mem::kSignedCompare.place(signed_compare ? 1u : 0u) |
         pkt::cp_wait_reg_mem::kPoll.place(poll) | pkt::cp_wait_reg_mem::kWriteMemory.place(write_memory ? 1u : 0u);
}

Optional<DrawPiece> indirect_piece(uint32_t draw_count, uint32_t stride, uint32_t index) {
  if (index >= indirect_packet_count(draw_count, stride)) [[unlikely]] return {};
  const uint32_t per = draws_per_indirect_packet(stride);
  DrawPiece piece;
  piece.first = index * per;   // below draw_count: no wrap
  const uint32_t left = draw_count - piece.first;
  piece.count = left < per ? left : per;
  piece.argument_offset = uint64_t{piece.first} * stride;
  return piece;
}

void emit_counter_barrier(adreno_cs::StreamWriter& writer) {
  if (!writer.require_generation(adreno_cs::Generation::A8xx)) [[unlikely]] return;
  writer.wait_for_idle();
  writer.barrier();
}

void emit_mem_to_reg_then_rmw(adreno_cs::StreamWriter& writer, uint32_t reg, uint32_t count, uint64_t address, uint32_t rmw_reg, uint32_t and_mask,
                              uint32_t or_value) {
  if (!writer.require_generation(adreno_cs::Generation::A8xx)) [[unlikely]] return;
  writer.mem_to_reg(reg, count, address);
  writer.wait_for_idle();
  writer.reg_rmw(rmw_reg, and_mask, or_value);
}

const char* hazard_name(Hazard hazard) {
  switch (hazard) {
    case Hazard::None: return "none";
    case Hazard::RmwAfterMemToReg: return "CP_REG_RMW reads a register CP_MEM_TO_REG wrote without a wait-for-idle";
    case Hazard::IndirectAfterCpWrite: return "indirect draw after a CP memory write without CP_WAIT_FOR_ME";
    case Hazard::IndirectTooLarge: return "indirect multi-draw over the argument fetch limit";
  }
  return "?";
}

void AdrenoA8xxHazardChecker::found(Hazard hazard, uint64_t address) {
  if (first_ == Hazard::None) {
    first_ = hazard;
    first_address_ = address;
  }
  ++count_;
}

bool AdrenoA8xxHazardChecker::reg_written(uint32_t reg) const {
  for (uint32_t i = 0; i < span_count_; ++i)
    if (reg >= spans_[i].first && reg < spans_[i].end) return true;
  return false;
}

void AdrenoA8xxHazardChecker::note_mem_to_reg(uint32_t first, uint32_t count) {
  const Span span{first, first + count};   // first < 2^18, count < 2^11: no wrap
  if (span_count_ < kMaxTracked) {
    spans_[span_count_++] = span;
    return;
  }
  // Full: widen the last span to cover this one too (a superset never misses a hazard).
  Span& last = spans_[kMaxTracked - 1];
  last.first = span.first < last.first ? span.first : last.first;
  last.end = span.end > last.end ? span.end : last.end;
}

bool AdrenoA8xxHazardChecker::packet(const adreno_cs::StreamPacket& packet) {
  if (!packet.header.is_opcode()) return true;
  const ArrayView<const uint32_t> p = packet.payload;
  switch (packet.header.opcode) {
    case op::kCpWaitForIdle:
      span_count_ = 0;
      break;
    case op::kCpWaitForMe:
      cp_wrote_memory_ = false;
      break;
    case op::kCpMemToReg:
      if (p.size() >= 1) {
        const uint32_t reg = pkt::cp_mem_to_reg::kReg.take(p[0]);
        const bool one = pkt::cp_mem_to_reg::kOneRegWr.take(p[0]) != 0;
        const uint32_t count = pkt::cp_mem_to_reg::kCnt.take(p[0]);
        note_mem_to_reg(reg, one || count == 0 ? 1u : count);
      }
      break;
    case op::kCpRegRmw:
      if (p.size() >= 3) {
        bool reads = pkt::cp_reg_rmw::kDstScratch.take(p[0]) == 0 && reg_written(pkt::cp_reg_rmw::kDstReg.take(p[0]));
        if (pkt::cp_reg_rmw::kSrc0IsReg.take(p[0]) != 0) reads = reads || reg_written(p[1] & 0x3ffffu);
        if (pkt::cp_reg_rmw::kSrc1IsReg.take(p[0]) != 0) reads = reads || reg_written(p[2] & 0x3ffffu);
        if (reads) found(Hazard::RmwAfterMemToReg, packet.address);
      }
      break;
    case op::kCpMemWrite:
    case op::kCpMemToMem:
    case op::kCpRegToMem:
      cp_wrote_memory_ = true;
      break;
    case op::kCpEventWrite7:
      if (p.size() >= 3 && (p[0] & adreno_cs::kEvent7WriteEnabled) != 0 && (p[0] & adreno_cs::kEvent7DestinationOnChip) == 0) cp_wrote_memory_ = true;
      break;
    case op::kCpDrawIndirect:
    case op::kCpDrawIndxIndirect:
      if (cp_wrote_memory_) found(Hazard::IndirectAfterCpWrite, packet.address);
      break;
    case op::kCpDrawIndirectMulti: {
      if (cp_wrote_memory_) found(Hazard::IndirectAfterCpWrite, packet.address);
      if (p.size() < 3) break;
      namespace m = pkt::cp_draw_indirect_multi;
      namespace io = adreno_cs::enums::a6xx_draw_indirect_opcode;
      const uint32_t opcode = m::kOpcode.take(p[1]);
      uint32_t stride_dword = 0;
      if (opcode == io::kIndirectOpNormal) stride_dword = m::kStrideIndirectOpNormal.dword;
      else if (opcode == io::kIndirectOpIndexed) stride_dword = m::kStrideIndirectOpIndexed.dword;
      else if (opcode == io::kIndirectOpIndirectCount) stride_dword = m::kStrideIndirectOpIndirectCount.dword;
      else if (opcode == io::kIndirectOpIndirectCountIndexed) stride_dword = m::kStrideIndirectOpIndirectCountIndexed.dword;
      if (stride_dword == 0 || stride_dword >= p.size()) break;   // the mesh form has no single stride
      const uint64_t bytes = uint64_t{m::kDrawCount.take(p[2])} * p[stride_dword];
      if (bytes > kIndirectFetchLimitBytes) found(Hazard::IndirectTooLarge, packet.address);
      break;
    }
    default:
      break;
  }
  return true;
}

}  // namespace hardware::adreno_a8xx
