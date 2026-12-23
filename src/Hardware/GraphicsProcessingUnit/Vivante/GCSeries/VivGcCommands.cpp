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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

namespace hardware::viv_gc {

using cmd::Opcode;

namespace {

// Section 10: the address-carrying states of the 2D and 3D pipes (byte offset, count).
constexpr AddressState kAddressStates[] = {
    // 2D
    {0x01200, 1}, {0x01228, 1}, {0x01238, 1}, {0x01284, 1}, {0x0128C, 1}, {0x01304, 1}, {0x01310, 1}, {0x01318, 1},
    {0x12800, 4}, {0x128A0, 4}, {0x128C0, 4}, {0x12970, 4}, {0x12A00, 8}, {0x12B40, 8}, {0x12B80, 8}, {0x12CE0, 8},
    // 3D
    {0x00644, 1}, {0x0064C, 1}, {0x00680, 8}, {0x0086C, 1}, {0x01028, 1}, {0x01410, 1}, {0x01430, 1}, {0x01458, 1},
    {0x01460, 8}, {0x01480, 8}, {0x01500, 8}, {0x01520, 8}, {0x01540, 8}, {0x01608, 1}, {0x01610, 1}, {0x01658, 1},
    {0x0165C, 1}, {0x01664, 1}, {0x01668, 1}, {0x016A4, 1}, {0x016C0, 8}, {0x016E0, 8}, {0x01740, 8}, {0x017C0, 8},
    {0x017E0, 8}, {0x02400, 224}, {0x03824, 1}, {0x10800, 512}, {0x14600, 16}, {0x14800, 64},
};

constexpr uint32_t align2(uint32_t words) { return (words + 1) & ~1u; }

}  // namespace

// --- Writer -------------------------------------------------------------------------------------------------------------------------------

ArrayView<uint32_t> VivGcCommandWriter::reserve(uint32_t words) {
  words = align2(words);
  if (!ok_ || words > room()) [[unlikely]] {
    ok_ = false;
    return ArrayView<uint32_t>();
  }
  ArrayView<uint32_t> at = words_.subview(position_, words);
  at.fill(0);
  position_ += words;
  return at;
}

void VivGcCommandWriter::simple(uint32_t header_word) {
  if (ArrayView<uint32_t> at = reserve(2); !at.empty()) at[0] = header_word;
}

void VivGcCommandWriter::put(uint32_t index, uint32_t value) {
  if (index >= position_) [[unlikely]] {
    ok_ = false;
    return;
  }
  words_[index] = value;
}

ArrayView<uint32_t> VivGcCommandWriter::load_states_reserve(uint32_t state_offset, uint32_t count, bool fixp) {
  if ((state_offset & 3) != 0 || (state_offset >> 2) > 0xFFFF || count == 0 || count > cmd::kMaxLoadStateCount) [[unlikely]] {
    ok_ = false;
    return ArrayView<uint32_t>();
  }
  ArrayView<uint32_t> at = reserve(1 + count);
  if (at.empty()) [[unlikely]] return at;
  at[0] = cmd::header(Opcode::LoadState) | (fixp ? cmd::kLoadStateFixp : 0u) | (count << 16) | (state_offset >> 2);
  return at.subview(1, count);
}

void VivGcCommandWriter::load_states(uint32_t state_offset, ArrayView<const uint32_t> values, bool fixp) {
  const uint32_t count = values.size() > cmd::kMaxLoadStateCount ? 0 : static_cast<uint32_t>(values.size());   // (0 fails below)
  ArrayView<uint32_t> slots = load_states_reserve(state_offset, count, fixp);
  if (slots.empty()) [[unlikely]] return;
  (void)slots.copy_from(values);
}

void VivGcCommandWriter::end_with_event(uint32_t event_id) {
  if (event_id > 0x1F) [[unlikely]] {
    ok_ = false;
    return;
  }
  simple(cmd::header(Opcode::End) | cmd::kEndEventEnable | event_id);
}

void VivGcCommandWriter::wait(uint32_t delay_cycles) {
  if (delay_cycles > 0xFFFF) [[unlikely]] {
    ok_ = false;
    return;
  }
  simple(cmd::header(Opcode::Wait) | delay_cycles);
}

void VivGcCommandWriter::link(uint32_t prefetch_words64, uint32_t address) {
  if (prefetch_words64 > 0xFFFF || (address & 7) != 0) [[unlikely]] {
    ok_ = false;
    return;
  }
  if (ArrayView<uint32_t> at = reserve(2); !at.empty()) {
    at[0] = cmd::header(Opcode::Link) | prefetch_words64;
    at[1] = address;
  }
}

void VivGcCommandWriter::stall(cmd::Unit from, cmd::Unit to) {
  if (ArrayView<uint32_t> at = reserve(2); !at.empty()) {
    at[0] = cmd::header(Opcode::Stall);
    at[1] = cmd::sync_token(from, to);
  }
}

void VivGcCommandWriter::semaphore_stall(cmd::Unit from, cmd::Unit to) {
  load_state(reg::kGlSemaphoreToken, cmd::sync_token(from, to));
  if (from == cmd::Unit::Fe) {
    stall(from, to);
  } else {
    load_state(reg::kGlStallToken, cmd::sync_token(from, to));
  }
}

void VivGcCommandWriter::call(uint32_t prefetch_words64, uint32_t address, uint32_t return_prefetch, uint32_t return_address) {
  if (prefetch_words64 > 0xFFFF || (address & 7) != 0 || (return_address & 7) != 0) [[unlikely]] {
    ok_ = false;
    return;
  }
  if (ArrayView<uint32_t> at = reserve(4); !at.empty()) {
    at[0] = cmd::header(Opcode::Call) | prefetch_words64;
    at[1] = address;
    at[2] = return_prefetch;
    at[3] = return_address;
  }
}

void VivGcCommandWriter::draw_2d(ArrayView<const VivGcRect> rectangles) {
  if (rectangles.empty() || rectangles.size() > 256) [[unlikely]] {
    ok_ = false;
    return;
  }
  const uint32_t count = static_cast<uint32_t>(rectangles.size());
  ArrayView<uint32_t> at = reserve(2 + 2 * count);
  if (at.empty()) [[unlikely]] return;
  at[0] = cmd::header(Opcode::Draw2d) | ((count & 0xFF) << 8);   // 256 is written as 0
  uint32_t out = 2;
  for (const VivGcRect& r : rectangles) {
    at[out++] = uint32_t(r.left) | (uint32_t(r.top) << 16);
    at[out++] = uint32_t(r.right) | (uint32_t(r.bottom) << 16);
  }
}

void VivGcCommandWriter::draw_primitives(cmd::Primitive type, uint32_t start, uint32_t primitive_count) {
  if (ArrayView<uint32_t> at = reserve(4); !at.empty()) {
    at[0] = cmd::header(Opcode::DrawPrimitives);
    at[1] = uint32_t(type);
    at[2] = start;
    at[3] = primitive_count;
  }
}

void VivGcCommandWriter::draw_indexed_primitives(cmd::Primitive type, uint32_t start, uint32_t primitive_count, uint32_t base_vertex) {
  if (ArrayView<uint32_t> at = reserve(5); !at.empty()) {
    at[0] = cmd::header(Opcode::DrawIndexedPrimitives);
    at[1] = uint32_t(type);
    at[2] = start;
    at[3] = primitive_count;
    at[4] = base_vertex;
  }
}

void VivGcCommandWriter::draw_instanced(cmd::Primitive type, bool indexed, uint32_t vertex_count, uint32_t instance_count, uint32_t start_index) {
  if (vertex_count > 0xFFFFFF || instance_count > 0xFFFFFF || uint32_t(type) > 0xF) [[unlikely]] {
    ok_ = false;
    return;
  }
  if (ArrayView<uint32_t> at = reserve(3); !at.empty()) {
    at[0] = cmd::header(Opcode::DrawInstanced) | (instance_count & 0xFFFF) | (uint32_t(type) << 16) | (uint32_t(indexed) << 20);
    at[1] = vertex_count | ((instance_count >> 16) << 24);
    at[2] = start_index;
  }
}

void VivGcCommandWriter::chip_select(uint32_t core_mask) {
  if (core_mask > 0xFFFF) [[unlikely]] {
    ok_ = false;
    return;
  }
  simple(cmd::header(Opcode::ChipSelect) | core_mask);
}

void VivGcCommandWriter::wait_fence(uint32_t wait_cycles, uint32_t fence_address) {
  if (wait_cycles > 0xFFFF || (fence_address & 7) != 0) [[unlikely]] {
    ok_ = false;
    return;
  }
  if (ArrayView<uint32_t> at = reserve(2); !at.empty()) {
    at[0] = cmd::header(Opcode::WaitFence) | cmd::kWaitFenceGreaterOrEqual | wait_cycles;
    at[1] = fence_address;
  }
}

void VivGcCommandWriter::draw_indirect(cmd::Primitive type, bool indexed, uint32_t parameters_address) {
  if (uint32_t(type) > 0xF || (parameters_address & 3) != 0) [[unlikely]] {
    ok_ = false;
    return;
  }
  if (ArrayView<uint32_t> at = reserve(2); !at.empty()) {
    at[0] = cmd::header(Opcode::DrawIndirect) | uint32_t(type) | (uint32_t(indexed) << 8);
    at[1] = parameters_address;
  }
}

void VivGcCommandWriter::compute_indirect(uint32_t parameters_address) {
  if ((parameters_address & 3) != 0) [[unlikely]] {
    ok_ = false;
    return;
  }
  if (ArrayView<uint32_t> at = reserve(2); !at.empty()) {
    at[0] = cmd::header(Opcode::ComputeIndirect);
    at[1] = parameters_address;
  }
}

void VivGcCommandWriter::snap_pages(uint32_t units) {
  if (units > 0x1F) [[unlikely]] {
    ok_ = false;
    return;
  }
  simple(cmd::header(Opcode::SnapPages) | units);
}

void VivGcCommandWriter::multi_channel(cmd::MultiChannelOp op, uint32_t argument) {
  const bool event = op == cmd::MultiChannelOp::Event;
  if ((event && argument > 0x1F) || (!event && argument >= 0xFFFF)) [[unlikely]] {
    ok_ = false;
    return;
  }
  if (ArrayView<uint32_t> at = reserve(2); !at.empty()) {
    at[0] = cmd::header(Opcode::MultiChannel) | (uint32_t(op) << 16) | argument;
    at[1] = cmd::kNopWord;
  }
}

// --- Validation ---------------------------------------------------------------------------------------------------------------------------

const char* stream_error_name(StreamError error) {
  switch (error) {
    case StreamError::None: return "ok";
    case StreamError::Misaligned: return "relocations not ascending or not 4-aligned";
    case StreamError::ForbiddenCommand: return "command not allowed in a user stream";
    case StreamError::Overrun: return "command runs past the end of the stream";
    case StreamError::MissingRelocation: return "address state without relocation";
    case StreamError::KernelState: return "state owned by the kernel";
  }
  return "unknown";
}

ArrayView<const AddressState> address_states() { return ArrayView<const AddressState>(kAddressStates); }

bool is_address_state(uint32_t state_offset) {
  for (const AddressState& range : kAddressStates) {
    if (state_offset >= range.offset && state_offset - range.offset < range.count * 4 && ((state_offset - range.offset) & 3) == 0) return true;
  }
  return false;
}

uint32_t user_command_words(uint32_t header_word) {
  switch (cmd::opcode_of(header_word)) {
    case Opcode::LoadState: return align2(1 + ((header_word >> 16) & 0x3FF));
    case Opcode::Draw2d: {
      uint32_t count = (header_word >> 8) & 0xFF;
      if (count == 0) count = 256;
      const uint32_t data = (header_word >> 16) & 0x7FF;
      return align2(2 + 2 * count + data);
    }
    case Opcode::DrawPrimitives: return 4;
    case Opcode::DrawIndexedPrimitives: return 6;
    case Opcode::DrawInstanced: return 4;
    case Opcode::Nop: return 2;
    case Opcode::Stall: return 2;
    default: return 0;
  }
}

StreamCheck check_user_stream(ArrayView<const uint32_t> stream, ArrayView<const uint32_t> relocations) {
  StreamCheck result;
  // The relocations must be ascending and 4-aligned (the uAPI rule), so they can be walked once beside the stream.
  for (uint64_t i = 0; i < relocations.size(); ++i) {
    if ((relocations[i] & 3) != 0 || (i > 0 && relocations[i] <= relocations[i - 1])) [[unlikely]] {
      result.error = StreamError::Misaligned;
      result.word = static_cast<uint32_t>(i);
      return result;
    }
  }
  uint64_t next_relocation = 0;
  uint64_t word = 0;
  const uint64_t total = stream.size();
  while (word < total) {
    const uint32_t header_word = stream[word];
    const uint32_t length = user_command_words(header_word);
    if (length == 0) [[unlikely]] {
      result.error = StreamError::ForbiddenCommand;
      result.word = static_cast<uint32_t>(word);
      return result;
    }
    if (length > total - word) [[unlikely]] {
      result.error = StreamError::Overrun;
      result.word = static_cast<uint32_t>(word);
      return result;
    }
    if (cmd::opcode_of(header_word) == Opcode::LoadState) {
      const uint32_t first = (header_word & 0xFFFF) << 2;
      const uint32_t count = (header_word >> 16) & 0x3FF;
      for (uint32_t i = 0; i < count; ++i) {
        const uint32_t state = first + 4 * i;
        if (!is_address_state(state)) continue;
        const uint64_t value_byte = (word + 1 + i) * 4;
        while (next_relocation < relocations.size() && relocations[next_relocation] < value_byte) ++next_relocation;
        if (next_relocation >= relocations.size() || relocations[next_relocation] != value_byte) [[unlikely]] {
          result.error = StreamError::MissingRelocation;
          result.word = static_cast<uint32_t>(word + 1 + i);
          result.state = state;
          return result;
        }
      }
    }
    word += length;
  }
  return result;
}

}  // namespace hardware::viv_gc
