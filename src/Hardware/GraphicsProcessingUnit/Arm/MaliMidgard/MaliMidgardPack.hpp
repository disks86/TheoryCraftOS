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

// Packing and reading of descriptor fields (MaliMidgardDescriptors.hpp, docs/Hardware/Arm/MaliMidgard.Descriptors.md). A descriptor is an
// array of little-endian 32-bit words; a field is {word, shift, bits} and may cross into the next word (64-bit addresses and fields that
// straddle a word boundary). Every access is checked against the view: a field outside it, a value wider than the field, or a field wider
// than 64 bits (the whole-descriptor union members) is refused and nothing is written.
//
//   uint32_t words[desc::JobHeader::kBytes / 4] = {};
//   bool ok = pack(ArrayView<uint32_t>(words, 8), desc::JobHeader::kType, desc::enums::JobType::kFragment);
//   uint64_t type = 0;  ok &= unpack(ConstWords(words, 8), desc::JobHeader::kType, &type);
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardDescriptors.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_midgard {

using Words = ArrayView<uint32_t>;
using ConstWords = ArrayView<const uint32_t>;

namespace pack_detail {
constexpr uint64_t field_mask(uint32_t bits) { return bits >= 64 ? ~uint64_t{0} : (uint64_t{1} << bits) - 1; }
// The words the field touches: first..last (last = first or first + 1 or first + 2 for a 64-bit field at a non-zero shift).
constexpr uint32_t last_word(desc::DescriptorField f) { return f.word + (f.shift + f.bits - 1) / 32; }
}  // namespace pack_detail

// True if `value` fits `field` (unsigned).
constexpr bool fits(desc::DescriptorField field, uint64_t value) {
  return field.bits != 0 && field.bits <= 64 && (value & ~pack_detail::field_mask(field.bits)) == 0;
}

// Writes `value` into `field` of `words`, keeping every other bit.
[[nodiscard]] inline bool pack(Words words, desc::DescriptorField field, uint64_t value) {
  if (!fits(field, value) || field.shift >= 32) [[unlikely]] return false;
  if (pack_detail::last_word(field) >= words.size()) [[unlikely]] return false;
  uint32_t remaining = field.bits;
  uint32_t word = field.word;
  uint32_t shift = field.shift;
  while (remaining != 0) {
    const uint32_t take = remaining < 32 - shift ? remaining : 32 - shift;
    const uint32_t mask = static_cast<uint32_t>(pack_detail::field_mask(take)) << shift;
    words[word] = (words[word] & ~mask) | ((static_cast<uint32_t>(value) << shift) & mask);
    value = take >= 64 ? 0 : value >> take;
    remaining -= take;
    ++word;
    shift = 0;
  }
  return true;
}

// Reads `field` of `words`.
[[nodiscard]] inline bool unpack(ConstWords words, desc::DescriptorField field, uint64_t* out) {
  if (field.bits == 0 || field.bits > 64 || field.shift >= 32) [[unlikely]] return false;
  if (pack_detail::last_word(field) >= words.size()) [[unlikely]] return false;
  uint64_t value = 0;
  uint32_t done = 0;
  uint32_t word = field.word;
  uint32_t shift = field.shift;
  while (done < field.bits) {
    const uint32_t take = field.bits - done < 32 - shift ? field.bits - done : 32 - shift;
    const uint64_t part = (words[word] >> shift) & static_cast<uint32_t>(pack_detail::field_mask(take));
    value |= part << done;
    done += take;
    ++word;
    shift = 0;
  }
  *out = value;
  return true;
}

// Packs a signed value in two's complement within the field's width (the descriptors' "int" fields).
[[nodiscard]] inline bool pack_signed(Words words, desc::DescriptorField field, int64_t value) {
  if (field.bits == 0 || field.bits > 64) [[unlikely]] return false;
  if (field.bits < 64) {
    const int64_t limit = int64_t{1} << (field.bits - 1);
    if (value < -limit || value >= limit) [[unlikely]] return false;
  }
  return pack(words, field, static_cast<uint64_t>(value) & pack_detail::field_mask(field.bits));
}

}  // namespace hardware::mali_midgard
