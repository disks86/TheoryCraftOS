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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPacket.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklBlitter.hpp"

namespace hardware::intel_skl {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

constexpr uint64_t width_mask(uint32_t bits) { return bits >= 64 ? ~uint64_t{0} : (uint64_t{1} << bits) - 1; }

// The dwords a field touches: from its first dword to the one holding its top bit.
constexpr uint32_t field_span(packet::Field f) { return (static_cast<uint32_t>(f.shift) + f.bits + 31) / 32; }

bool field_ok(uint64_t size, packet::Field f) {
  if (f.bits == 0 || f.bits > 64 || f.shift > 31) [[unlikely]] return false;
  return static_cast<uint64_t>(f.dword) + field_span(f) <= size;
}

}  // namespace

bool packet_set(ArrayView<uint32_t> packet, packet::Field f, uint64_t value) {
  if (!field_ok(packet.size(), f) || (value & ~width_mask(f.bits)) != 0) [[unlikely]] return false;
  // A field covers at most three dwords (64 bits starting at bit 31 of the first). Walk them low to high.
  uint32_t remaining = f.bits;
  uint32_t shift = f.shift;
  uint32_t dword = f.dword;
  while (remaining != 0) {
    const uint32_t take = remaining < 32 - shift ? remaining : 32 - shift;
    const uint32_t mask = static_cast<uint32_t>(width_mask(take)) << shift;
    packet[dword] = (packet[dword] & ~mask) | ((static_cast<uint32_t>(value) << shift) & mask);
    value = take >= 64 ? 0 : value >> take;
    remaining -= take;
    shift = 0;
    ++dword;
  }
  return true;
}

bool packet_get(ArrayView<const uint32_t> packet, packet::Field f, uint64_t* value) {
  if (!value || !field_ok(packet.size(), f)) [[unlikely]] return false;
  uint64_t out = 0;
  uint32_t got = 0;
  uint32_t shift = f.shift;
  uint32_t dword = f.dword;
  while (got < f.bits) {
    const uint32_t take = f.bits - got < 32 - shift ? f.bits - got : 32 - shift;
    const uint64_t part = (packet[dword] >> shift) & width_mask(take);
    out |= part << got;
    got += take;
    shift = 0;
    ++dword;
  }
  *value = out;
  return true;
}

bool group_field(packet::Group group, uint32_t index, packet::Field member, packet::Field* out) {
  if (!out || group.element_bits == 0) [[unlikely]] return false;
  if (group.count != 0 && index >= group.count) [[unlikely]] return false;
  const uint64_t member_low = uint64_t{member.dword} * 32 + member.shift;
  if (member.bits == 0 || member_low + member.bits > group.element_bits) [[unlikely]] return false;
  const uint64_t bit = uint64_t{group.dword} * 32 + uint64_t{index} * group.element_bits + member_low;
  if (bit / 32 > 0xFF) [[unlikely]] return false;
  *out = packet::Field{static_cast<uint8_t>(bit / 32), static_cast<uint8_t>(bit % 32), member.bits};
  return true;
}

namespace {

// The entries of a header-sorted table with DW0's identity: the one for `engine`, or null (and *other set when an entry exists for
// another engine).
const packet::CommandInfo* find_in(ArrayView<const packet::CommandInfo> table, uint32_t key, uint32_t mask, uint8_t engine, bool* other) {
  // Lower bound on the sorted header column, then the (at most two) entries with this header.
  uint32_t low = 0, high = static_cast<uint32_t>(table.size());
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    const bool before = table[middle].header < key;
    low = before ? middle + 1 : low;
    high = before ? high : middle;
  }
  for (uint32_t i = low; i < table.size() && table[i].header == key; ++i) {
    const packet::CommandInfo& info = table[i];
    if (info.mask != mask) continue;
    if (info.engines == 0 || (info.engines & engine) != 0) return &info;
    if (other) *other = true;
  }
  return nullptr;
}

}  // namespace

const packet::CommandInfo* find_command(uint32_t dw0, uint8_t engine, bool* other_engine) {
  if (other_engine) *other_engine = false;
  const uint32_t mask = command_identity_mask(dw0);
  if (mask == 0) [[unlikely]] return nullptr;
  const uint32_t key = dw0 & mask;
  // The 2D client's XY_* commands are in the Blitter companion's table (IntelSklBlitter.hpp), the rest in the Commands companion's.
  if ((dw0 >> 29) == 2) return find_in(ArrayView<const packet::CommandInfo>(blt::kCommands), key, mask, engine, other_engine);
  return find_in(ArrayView<const packet::CommandInfo>(packet::kCommands), key, mask, engine, other_engine);
}

uint32_t command_dwords(const packet::CommandInfo& info, uint32_t dw0) {
  if (info.length_bits == 0) return info.dwords;
  return (dw0 & static_cast<uint32_t>(width_mask(info.length_bits))) + info.bias;
}

MemStatus begin_packet(IntelMemCommandWriter& w, uint32_t header, uint32_t length_bits, uint32_t bias, uint32_t dwords,
                       ArrayView<uint32_t>* packet) {
  if (!packet || dwords == 0) [[unlikely]] return MemStatus::BadArgument;
  uint32_t length = 0;
  if (length_bits == 0) {
    if (dwords != 1) [[unlikely]] return MemStatus::BadArgument;
  } else {
    if (length_bits > 16 || dwords < bias || dwords - bias > width_mask(length_bits)) [[unlikely]] return MemStatus::BadArgument;
    length = dwords - bias;
  }
  if (!w.room(dwords)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const uint64_t start = w.count();
  if (!w.emit(header | length)) [[unlikely]] return MemStatus::NoSpace;
  for (uint32_t i = 1; i < dwords; ++i)
    if (!w.emit(0u)) [[unlikely]] return MemStatus::NoSpace;
  *packet = w.space().subview(start, dwords);
  return MemStatus::Ok;
}

bool IntelSklCommandWalker::next(WalkedCommand* out) {
  if (!out || error_ != WalkError::None || offset_ >= stream_.size()) return false;
  const uint32_t dw0 = stream_[offset_];
  bool other = false;
  const packet::CommandInfo* info = find_command(dw0, engine_, &other);
  if (!info) [[unlikely]] {
    error_ = other ? WalkError::WrongEngine : WalkError::UnknownCommand;
    error_offset_ = offset_;
    return false;
  }
  const uint32_t dwords = command_dwords(*info, dw0);
  if (dwords > stream_.size() - offset_) [[unlikely]] {
    error_ = WalkError::Truncated;
    error_offset_ = offset_;
    return false;
  }
  *out = WalkedCommand{info, offset_, dwords};
  offset_ += dwords;
  return true;
}

}  // namespace hardware::intel_skl
