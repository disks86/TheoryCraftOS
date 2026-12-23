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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDescriptorPack.hpp"

namespace hardware::mali_bifrost::desc {

namespace {

constexpr uint64_t width_mask(uint32_t width) { return width >= 64 ? ~uint64_t{0} : (uint64_t{1} << width) - 1; }

[[nodiscard]] bool fits(uint64_t value, uint32_t width) { return (value & ~width_mask(width)) == 0; }

[[nodiscard]] bool span_ok(uint64_t bytes, uint32_t bit, uint32_t width) {
  if (width == 0 || width > 64) [[unlikely]] return false;
  const uint64_t end = uint64_t{bit} + width;   // (no wrap: both are 32-bit)
  return end <= bytes * 8;
}

}  // namespace

bool encode_padded(uint64_t value, uint32_t* stored) {
  if (value == 0) [[unlikely]] return false;
  const uint32_t shift = static_cast<uint32_t>(__builtin_ctzll(value));
  const uint64_t odd_part = value >> shift;   // odd by construction
  if (odd_part > 15 || shift > 31) [[unlikely]] return false;
  *stored = static_cast<uint32_t>((odd_part - 1) / 2) << 5 | shift;
  return true;
}

bool encode(const DescField& field, uint64_t value, uint64_t* stored) {
  uint64_t out = 0;
  switch (field.encoding) {
    case Encoding::Plain: out = value; break;
    case Encoding::MinusOne:
      if (value == 0) [[unlikely]] return false;
      out = value - 1;
      break;
    case Encoding::Shifted:
      if (field.shift >= 64 || (value & width_mask(field.shift)) != 0) [[unlikely]] return false;
      out = value >> field.shift;
      break;
    case Encoding::Log2:
      if (value == 0 || (value & (value - 1)) != 0) [[unlikely]] return false;
      out = static_cast<uint64_t>(__builtin_ctzll(value));
      break;
    case Encoding::Padded: {
      uint32_t padded = 0;
      if (!encode_padded(value, &padded)) [[unlikely]] return false;
      out = padded;
      break;
    }
  }
  if (!fits(out, field.width)) [[unlikely]] return false;
  *stored = out;
  return true;
}

bool decode(const DescField& field, uint64_t stored, uint64_t* value) {
  stored &= width_mask(field.width);
  switch (field.encoding) {
    case Encoding::Plain: *value = stored; return true;
    case Encoding::MinusOne: *value = stored + 1; return true;   // (a 64-bit field never stores value - 1)
    case Encoding::Shifted:
      if (field.shift >= 64 || (field.shift != 0 && (stored >> (64 - field.shift)) != 0)) [[unlikely]] return false;
      *value = stored << field.shift;
      return true;
    case Encoding::Log2:
      if (stored >= 64) [[unlikely]] return false;
      *value = uint64_t{1} << stored;
      return true;
    case Encoding::Padded: *value = decode_padded(static_cast<uint32_t>(stored)); return true;
  }
  return false;
}

bool read_bits(ConstByteView descriptor, uint32_t bit, uint32_t width, uint64_t* out) {
  if (!span_ok(descriptor.size(), bit, width)) [[unlikely]] return false;
  uint64_t value = 0;
  uint32_t done = 0;
  while (done < width) {
    const uint32_t position = bit + done;
    const uint32_t in_byte = position & 7;
    const uint32_t take = 8 - in_byte < width - done ? 8 - in_byte : width - done;
    const uint64_t piece = (uint64_t{descriptor[position >> 3]} >> in_byte) & width_mask(take);
    value |= piece << done;
    done += take;
  }
  *out = value;
  return true;
}

bool write_bits(ByteView descriptor, uint32_t bit, uint32_t width, uint64_t value) {
  if (!span_ok(descriptor.size(), bit, width) || !fits(value, width)) [[unlikely]] return false;
  uint32_t done = 0;
  while (done < width) {
    const uint32_t position = bit + done;
    const uint32_t in_byte = position & 7;
    const uint32_t take = 8 - in_byte < width - done ? 8 - in_byte : width - done;
    const uint8_t mask = static_cast<uint8_t>(width_mask(take) << in_byte);
    const uint8_t piece = static_cast<uint8_t>(((value >> done) & width_mask(take)) << in_byte);
    uint8_t& byte = descriptor[position >> 3];
    byte = static_cast<uint8_t>((byte & ~mask) | piece);
    done += take;
  }
  return true;
}

bool pack(ByteView descriptor, const DescField& field, uint64_t value) {
  uint64_t stored = 0;
  if (!encode(field, value, &stored)) [[unlikely]] return false;
  return write_bits(descriptor, field.bit, field.width, stored);
}

bool unpack(ConstByteView descriptor, const DescField& field, uint64_t* value) {
  uint64_t stored = 0;
  if (!read_bits(descriptor, field.bit, field.width, &stored)) [[unlikely]] return false;
  return decode(field, stored, value);
}

}  // namespace hardware::mali_bifrost::desc
