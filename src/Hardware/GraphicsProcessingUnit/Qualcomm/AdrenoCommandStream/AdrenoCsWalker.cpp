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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWalker.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"

namespace hardware::adreno_cs {

const char* stream_level_name(StreamLevel level) {
  static constexpr const char* kNames[] = {"RB", "IB1", "IB2", "DRAW_STATE"};
  const uint8_t index = static_cast<uint8_t>(level);
  return index < 4 ? kNames[index] : "?";
}

const char* walk_error_name(WalkError error) {
  static constexpr const char* kNames[] = {"none",          "bad header",         "packet past the end of its buffer", "short payload",
                                           "IB nested too deep", "IB address not dword aligned", "IB size out of range",
                                           "IB not readable", "chain not the last packet", "chain not allowed here", "too many buffers",
                                           "out of memory", "RPTR or WPTR outside the ring"};
  const uint8_t index = static_cast<uint8_t>(error);
  return index < 13 ? kNames[index] : "unknown";
}

namespace {

bool is_ib_call(Generation generation, uint8_t opcode) {
  (void)generation;
  return opcode == op::kCpIndirectBuffer || opcode == op::kCpIndirectBufferPfd;
}

bool is_chain(Generation generation, uint8_t opcode) { return uses_pkt4_pkt7(generation) && opcode == op::kCpIndirectBufferChain; }

bool is_set_draw_state(Generation generation, uint8_t opcode) { return generation >= Generation::A4xx && opcode == op::kCpSetDrawState; }

// The address and size of an IB call or chain; false when the payload is too short.
bool ib_target(Generation generation, ArrayView<const uint32_t> payload, uint64_t* address, uint32_t* dwords) {
  if (uses_pkt4_pkt7(generation)) {
    if (payload.size() < 3) [[unlikely]] return false;
    *address = uint64_t{payload[0]} | (uint64_t{payload[1]} << 32);
    *dwords = pkt::cp_indirect_buffer::kIbSize.take(payload[2]);
    return true;
  }
  if (payload.size() < 2) [[unlikely]] return false;
  *address = payload[0];
  *dwords = payload[1];
  return true;
}

}  // namespace

bool StreamWalker::load(uint64_t address, uint32_t dwords, List<uint32_t>& storage, StreamLevel level, uint64_t packet_address, WalkReport* report) {
  if ((address & 3) != 0) [[unlikely]] return fail(report, WalkError::IbMisaligned, level, packet_address);
  if (dwords == 0 || dwords > kMaxIbDwords) [[unlikely]] return fail(report, WalkError::IbBadSize, level, packet_address);
  if (report->buffers >= options_.max_buffers) [[unlikely]] return fail(report, WalkError::TooManyBuffers, level, packet_address);
  ++report->buffers;
  if (!storage.resize(dwords)) [[unlikely]] return fail(report, WalkError::OutOfMemory, level, packet_address);
  if (!memory_->read(address, words_as_writable_bytes(storage.view()))) [[unlikely]] return fail(report, WalkError::IbUnreadable, level, address);
  return true;
}

bool StreamWalker::call(uint64_t address, uint32_t dwords, StreamLevel level, uint64_t packet_address, WalkReport* report, uint32_t depth) {
  List<uint32_t> storage(allocator_);
  if (!load(address, dwords, storage, level, packet_address, report)) [[unlikely]] return false;
  Buffer buffer;
  buffer.dwords = storage.view();
  buffer.address = address;
  return walk_buffer(buffer, level, report, depth + 1);
}

bool StreamWalker::walk_buffer(Buffer buffer, StreamLevel level, WalkReport* report, uint32_t depth) {
  List<uint32_t> chained(allocator_);   // the buffer a chain moved to (owned here while it is walked)
  uint64_t index = 0;
  while (index < buffer.dwords.size() && !stop_) {
    const uint64_t address = buffer.address_of(index);
    const PacketHeader header = decode_header(generation_, buffer.dwords[index]);
    if (!header.ok()) [[unlikely]] {
      report->header = header.error;
      return fail(report, WalkError::BadHeader, level, address);
    }
    const uint64_t total = header.total_dwords();
    const uint64_t left = buffer.dwords.size() - index;
    if (total > left) [[unlikely]] return fail(report, WalkError::PacketPastEnd, level, address);
    StreamPacket packet;
    packet.level = level;
    packet.address = address;
    packet.header = header;
    packet.payload = buffer.dwords.subview(index + 1, total - 1);
    ++report->packets;
    if (!visitor_.packet(packet)) {
      stop_ = true;
      report->stopped = true;
      return true;
    }
    if (header.is_opcode()) {
      const uint8_t opcode = header.opcode;
      if (is_ib_call(generation_, opcode)) {
        if (level == StreamLevel::Ib2 || level == StreamLevel::DrawState) [[unlikely]] return fail(report, WalkError::IbTooDeep, level, address);
        uint64_t target = 0;
        uint32_t dwords = 0;
        if (!ib_target(generation_, packet.payload, &target, &dwords)) [[unlikely]] return fail(report, WalkError::ShortPayload, level, address);
        if (options_.follow_ibs && memory_) {
          if (!call(target, dwords, level == StreamLevel::Ring ? StreamLevel::Ib1 : StreamLevel::Ib2, address, report, depth)) [[unlikely]] return false;
        }
      } else if (is_chain(generation_, opcode)) {
        if (level == StreamLevel::Ring || level == StreamLevel::DrawState) [[unlikely]] return fail(report, WalkError::ChainNotAllowed, level, address);
        if (total != left) [[unlikely]] return fail(report, WalkError::ChainNotLast, level, address);
        uint64_t target = 0;
        uint32_t dwords = 0;
        if (!ib_target(generation_, packet.payload, &target, &dwords)) [[unlikely]] return fail(report, WalkError::ShortPayload, level, address);
        if (options_.follow_ibs && memory_) {
          List<uint32_t> next(allocator_);
          if (!load(target, dwords, next, level, address, report)) [[unlikely]] return false;
          if (!chained.swap(next)) [[unlikely]] return fail(report, WalkError::OutOfMemory, level, address);
          buffer = Buffer();
          buffer.dwords = chained.view();
          buffer.address = target;
          index = 0;
          continue;
        }
      } else if (is_set_draw_state(generation_, opcode)) {
        const uint32_t stride = generation_ == Generation::A4xx ? 2 : 3;
        if (packet.payload.size() % stride != 0) [[unlikely]] return fail(report, WalkError::ShortPayload, level, address);
        if (options_.follow_draw_state && memory_ && level != StreamLevel::DrawState) {
          for (uint64_t entry = 0; entry < packet.payload.size(); entry += stride) {
            const uint32_t control = packet.payload[entry];
            const uint32_t count = pkt::cp_set_draw_state::kCount.take(control);
            const bool off = pkt::cp_set_draw_state::kDisable.take(control) != 0 || pkt::cp_set_draw_state::kDisableAllGroups.take(control) != 0;
            if (count == 0 || off) continue;
            const uint64_t target = stride == 3 ? uint64_t{packet.payload[entry + 1]} | (uint64_t{packet.payload[entry + 2]} << 32) : packet.payload[entry + 1];
            if (!call(target, count, StreamLevel::DrawState, address, report, depth)) [[unlikely]] return false;
            if (stop_) return true;
          }
        }
      }
    }
    index += total;
  }
  return true;
}

bool StreamWalker::walk(ArrayView<const uint32_t> dwords, uint64_t address, StreamLevel level, WalkReport* report) {
  *report = WalkReport();
  stop_ = false;
  Buffer buffer;
  buffer.dwords = dwords;
  buffer.address = address;
  return walk_buffer(buffer, level, report, 0);
}

bool StreamWalker::walk_ring(ArrayView<const uint32_t> ring, uint64_t ring_address, uint32_t rptr, uint32_t wptr, WalkReport* report) {
  *report = WalkReport();
  stop_ = false;
  const uint64_t size = ring.size();
  if (size == 0 || size > 0xFFFFFFFFull || rptr >= size || wptr >= size) [[unlikely]] return fail(report, WalkError::BadRing, StreamLevel::Ring, ring_address);
  const uint64_t pending = (wptr + size - rptr) % size;
  List<uint32_t> linear(allocator_);
  if (!linear.resize(pending)) [[unlikely]] return fail(report, WalkError::OutOfMemory, StreamLevel::Ring, ring_address);
  for (uint64_t i = 0; i < pending; ++i) linear[i] = ring[(rptr + i) % size];
  Buffer buffer;
  buffer.dwords = linear.view();
  buffer.wrap_dwords = static_cast<uint32_t>(size);
  buffer.ring_base = ring_address;
  buffer.ring_start = rptr;
  return walk_buffer(buffer, StreamLevel::Ring, report, 0);
}

void format_stream_packet(Generation generation, const StreamPacket& packet, FixedString<192>& out) {
  out.clear();
  (void)out.append(stream_level_name(packet.level));
  (void)out.append(" 0x");
  uint32_t digits = 1;
  while (digits < 16 && (packet.address >> (4 * digits)) != 0) ++digits;
  for (uint32_t i = digits; i-- > 0;) (void)out.push_back("0123456789abcdef"[(packet.address >> (4 * i)) & 0xF]);
  (void)out.append(": ");
  FixedString<128> header;
  format_header(generation, packet.header, header);
  (void)out.append(header.view());
}

}  // namespace hardware::adreno_cs
