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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmPack.hpp"

namespace hardware::mali_valhall_jm::pack {

namespace {

constexpr uint64_t width_mask(uint32_t width) { return width >= 64 ? ~uint64_t{0} : (uint64_t{1} << width) - 1; }

// Whether bits [bit, bit + width) lie inside `bytes` bytes.
constexpr bool inside(uint64_t bytes, const desc::DescriptorField& field) {
  const uint64_t end_bit = uint64_t{field.bit} + field.width;
  return field.width != 0 && field.width <= 64 && end_bit <= bytes * 8;
}

}  // namespace

Optional<uint64_t> encode(const desc::DescriptorField& field, uint64_t value) {
  uint64_t stored = value;
  switch (field.store) {
    case desc::Store::Plain: break;
    case desc::Store::MinusOne:
      if (value == 0) [[unlikely]] return {};
      stored = value - 1;
      break;
    case desc::Store::Shift:
      if (field.shift >= 64 || (value & width_mask(field.shift)) != 0) [[unlikely]] return {};
      stored = value >> field.shift;
      break;
    case desc::Store::Log2:
      if (value == 0 || (value & (value - 1)) != 0) [[unlikely]] return {};
      stored = static_cast<uint64_t>(__builtin_ctzll(value));
      break;
  }
  if ((stored & ~width_mask(field.width)) != 0) [[unlikely]] return {};
  return stored;
}

uint64_t decode(const desc::DescriptorField& field, uint64_t stored) {
  switch (field.store) {
    case desc::Store::Plain: return stored;
    case desc::Store::MinusOne: return stored + 1;
    case desc::Store::Shift: return field.shift >= 64 ? 0 : stored << field.shift;
    case desc::Store::Log2: return stored >= 64 ? 0 : uint64_t{1} << stored;
  }
  return stored;
}

bool put_raw(ByteView record, const desc::DescriptorField& field, uint64_t stored) {
  if (!inside(record.size(), field) || (stored & ~width_mask(field.width)) != 0) [[unlikely]] return false;
  uint32_t bit = field.bit;
  uint32_t left = field.width;
  uint64_t value = stored;
  while (left != 0) {
    const uint32_t in_byte = bit & 7u;
    const uint32_t take = (8u - in_byte) < left ? (8u - in_byte) : left;
    const uint8_t mask = static_cast<uint8_t>(((1u << take) - 1u) << in_byte);
    uint8_t& byte = record[bit >> 3];
    byte = static_cast<uint8_t>((byte & ~mask) | ((static_cast<uint32_t>(value) << in_byte) & mask));
    value = take >= 64 ? 0 : value >> take;
    bit += take;
    left -= take;
  }
  return true;
}

bool put(ByteView record, const desc::DescriptorField& field, uint64_t value) {
  const Optional<uint64_t> stored = encode(field, value);
  if (!stored.has_value()) [[unlikely]] return false;
  return put_raw(record, field, *stored);
}

Optional<uint64_t> get_raw(ConstByteView record, const desc::DescriptorField& field) {
  if (!inside(record.size(), field)) [[unlikely]] return {};
  uint64_t value = 0;
  uint32_t bit = field.bit;
  uint32_t done = 0;
  while (done < field.width) {
    const uint32_t in_byte = bit & 7u;
    const uint32_t left = field.width - done;
    const uint32_t take = (8u - in_byte) < left ? (8u - in_byte) : left;
    const uint64_t part = (uint64_t{record[bit >> 3]} >> in_byte) & ((uint64_t{1} << take) - 1);
    value |= part << done;
    bit += take;
    done += take;
  }
  return value;
}

Optional<uint64_t> get(ConstByteView record, const desc::DescriptorField& field) {
  const Optional<uint64_t> stored = get_raw(record, field);
  if (!stored.has_value()) [[unlikely]] return {};
  return decode(field, *stored);
}

bool put_u32(ByteView record, uint64_t offset, uint32_t value) {
  if (offset > record.size() || record.size() - offset < 4) [[unlikely]] return false;
  for (uint32_t i = 0; i < 4; ++i) record[offset + i] = static_cast<uint8_t>(value >> (8 * i));
  return true;
}

bool put_u64(ByteView record, uint64_t offset, uint64_t value) {
  if (offset > record.size() || record.size() - offset < 8) [[unlikely]] return false;
  for (uint32_t i = 0; i < 8; ++i) record[offset + i] = static_cast<uint8_t>(value >> (8 * i));
  return true;
}

Optional<uint32_t> get_u32(ConstByteView record, uint64_t offset) {
  if (offset > record.size() || record.size() - offset < 4) [[unlikely]] return {};
  uint32_t value = 0;
  for (uint32_t i = 0; i < 4; ++i) value |= uint32_t{record[offset + i]} << (8 * i);
  return value;
}

Optional<uint64_t> get_u64(ConstByteView record, uint64_t offset) {
  if (offset > record.size() || record.size() - offset < 8) [[unlikely]] return {};
  uint64_t value = 0;
  for (uint32_t i = 0; i < 8; ++i) value |= uint64_t{record[offset + i]} << (8 * i);
  return value;
}

}  // namespace hardware::mali_valhall_jm::pack
