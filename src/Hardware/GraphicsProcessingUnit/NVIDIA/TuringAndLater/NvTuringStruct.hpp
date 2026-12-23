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

// Bit fields of the in-memory structures the GPU reads (QMDs, texture headers, samplers, shader program headers): the companions of
// docs/Hardware/Nvidia/TuringAndLater.md give every field as an absolute bit range of a little-endian array of 32-bit words ("bit n is
// bit n % 32 of word n / 32"), indexed fields as the position of index 0 plus a stride. StructField is that description (the generated
// NvTuringQmd.hpp and NvTuringDescriptors.hpp hold one per field); nv_turing_struct_set / _get write and read a field of a word view.
//
// Both refuse instead of truncating: a value wider than the field, an index on a field without stride, or a field (at its index) that
// does not lie inside the view. A field may cross a word boundary and may be up to 64 bits wide.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::nv_turing {

struct StructField {
  uint16_t lo;       // absolute low bit of index 0
  uint8_t bits;      // width, 1 to 64
  uint16_t stride;   // bits between consecutive indices; 0 for a field that is not indexed
};

namespace detail {
// The absolute low bit of `field` at `index`, or false when the index is not allowed or the field leaves a view of `words` words.
[[nodiscard]] constexpr bool struct_field_position(StructField field, uint32_t index, uint64_t words, uint64_t* lo) {
  if (field.bits == 0 || field.bits > 64) [[unlikely]] return false;
  if (field.stride == 0 && index != 0) [[unlikely]] return false;
  const uint64_t start = uint64_t{field.lo} + uint64_t{field.stride} * index;
  const uint64_t capacity = words * 32u;
  if (start > capacity || field.bits > capacity - start) [[unlikely]] return false;
  *lo = start;
  return true;
}
}  // namespace detail

// Writes `value` into the field; false (nothing written) when the value does not fit or the field does not lie inside `words`.
[[nodiscard]] constexpr bool nv_turing_struct_set(ArrayView<uint32_t> words, StructField field, uint64_t value, uint32_t index = 0) {
  uint64_t lo = 0;
  if (!detail::struct_field_position(field, index, words.size(), &lo)) [[unlikely]] return false;
  if (field.bits < 64 && (value >> field.bits) != 0) [[unlikely]] return false;
  uint32_t remaining = field.bits;
  uint64_t bit = lo;
  while (remaining != 0) {
    const uint32_t shift = static_cast<uint32_t>(bit & 31u);
    const uint32_t take = remaining < 32u - shift ? remaining : 32u - shift;
    const uint32_t mask = take == 32 ? 0xffffffffu : ((1u << take) - 1u) << shift;
    uint32_t& word = words[bit >> 5];
    word = (word & ~mask) | ((static_cast<uint32_t>(value) << shift) & mask);
    value >>= take;
    remaining -= take;
    bit += take;
  }
  return true;
}

// Reads the field into `out`; false when it does not lie inside `words` (or the index is not allowed).
[[nodiscard]] constexpr bool nv_turing_struct_get(ArrayView<const uint32_t> words, StructField field, uint64_t* out, uint32_t index = 0) {
  uint64_t lo = 0;
  if (!detail::struct_field_position(field, index, words.size(), &lo)) [[unlikely]] return false;
  uint64_t value = 0;
  uint32_t done = 0;
  uint64_t bit = lo;
  while (done < field.bits) {
    const uint32_t shift = static_cast<uint32_t>(bit & 31u);
    const uint32_t take = (field.bits - done) < 32u - shift ? (field.bits - done) : 32u - shift;
    const uint32_t mask = take == 32 ? 0xffffffffu : (1u << take) - 1u;
    value |= uint64_t{(words[bit >> 5] >> shift) & mask} << done;
    done += take;
    bit += take;
  }
  *out = value;
  return true;
}

// Builds one structure: each set() that fails marks the builder failed, so a sequence of writes is checked once at the end.
class NvTuringStructWriter {
 public:
  explicit NvTuringStructWriter(ArrayView<uint32_t> words) : words_(words) {}
  void set(StructField field, uint64_t value, uint32_t index = 0) {
    if (!nv_turing_struct_set(words_, field, value, index)) [[unlikely]] ok_ = false;
  }
  [[nodiscard]] bool ok() const { return ok_; }

 private:
  ArrayView<uint32_t> words_;
  bool ok_ = true;
};

}  // namespace hardware::nv_turing
