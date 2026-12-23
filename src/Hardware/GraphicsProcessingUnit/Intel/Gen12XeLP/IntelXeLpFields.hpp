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

// A bit field of a packet, structure or register as the companions of docs/Hardware/Intel/Gen12XeLP.md give it (IntelXeLpPackets.hpp is
// generated from them), and the checked accessors that write and read one in a dword array.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xelp {

struct Field {
  uint8_t dword;   // first dword
  uint8_t shift;   // lowest bit, counted from bit 0 of the first dword (below 64; a field may continue into the next dword)
  uint8_t width;   // 1 to 64
  bool address;    // the value is an address whose low `shift` bits must be zero, placed as it is
};

// The mask of a field inside its 64-bit dword pair.
constexpr uint64_t field_mask(Field f) {
  const uint64_t ones = f.width >= 64 ? ~uint64_t{0} : (uint64_t{1} << f.width) - 1;
  return ones << f.shift;
}

// Writes `value` into the field, replacing what it held. False (nothing written) when the field lies outside `dwords`, or the value does
// not fit: a plain value of more than `width` bits, an address with set bits below `shift` or above shift + width.
[[nodiscard]] constexpr bool put_field(ArrayView<uint32_t> dwords, Field f, uint64_t value) {
  if (f.width == 0 || f.width > 64 || f.shift + f.width > 64) [[unlikely]] return false;
  const bool two = f.shift + f.width > 32;
  if (f.dword >= dwords.size() || (two && uint64_t{f.dword} + 1 >= dwords.size())) [[unlikely]] return false;
  const uint64_t mask = field_mask(f);
  uint64_t placed = 0;
  if (f.address) {
    if ((value & ~mask) != 0) [[unlikely]] return false;
    placed = value;
  } else {
    if (f.width < 64 && (value >> f.width) != 0) [[unlikely]] return false;
    placed = value << f.shift;
  }
  dwords[f.dword] = static_cast<uint32_t>((dwords[f.dword] & ~static_cast<uint32_t>(mask)) | static_cast<uint32_t>(placed));
  if (two) {
    const uint32_t high_mask = static_cast<uint32_t>(mask >> 32);
    dwords[f.dword + 1u] = (dwords[f.dword + 1u] & ~high_mask) | static_cast<uint32_t>(placed >> 32);
  }
  return true;
}

// The field's value (an address as it is, a plain value shifted down). 0 when the field lies outside `dwords`.
constexpr uint64_t get_field(ArrayView<const uint32_t> dwords, Field f) {
  if (f.width == 0 || f.width > 64 || f.shift + f.width > 64) [[unlikely]] return 0;
  const bool two = f.shift + f.width > 32;
  if (f.dword >= dwords.size() || (two && uint64_t{f.dword} + 1 >= dwords.size())) [[unlikely]] return 0;
  uint64_t pair = dwords[f.dword];
  if (two) pair |= uint64_t{dwords[f.dword + 1u]} << 32;
  const uint64_t masked = pair & field_mask(f);
  return f.address ? masked : masked >> f.shift;
}

// A masked register's value that sets the field to `value` and its mask field (`mask` is the mask bit field of 31:16): both in one dword.
constexpr uint32_t masked_field(Field field, Field mask, uint32_t value) {
  return static_cast<uint32_t>(((uint64_t{value} << field.shift) & field_mask(field)) | field_mask(mask));
}

}  // namespace hardware::intel_xelp
