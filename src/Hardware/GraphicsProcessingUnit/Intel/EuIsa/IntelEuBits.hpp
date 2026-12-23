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

// The 128-bit native instruction word and the 64-bit compacted word, with access to split fields (docs/Hardware/Intel/ExecutionUnitIsa.md
// section 11.1; checklist item C1). Instructions are stored little-endian: bit 0 is the least significant bit of the first byte, so the
// word is two 64-bit halves, qw[0] holding bits 63:0.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuFieldTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_eu {

using fields::BitRange;
using fields::Field;

constexpr uint64_t low_mask(uint32_t width) { return width >= 64 ? ~uint64_t(0) : (uint64_t(1) << width) - 1; }

struct Word128 {
  uint64_t qw[2] = {0, 0};

  // Bits hi:lo (hi - lo < 64) of the word. A range may cross bit 64.
  constexpr uint64_t bits(uint32_t hi, uint32_t lo) const {
    const uint32_t width = hi - lo + 1;
    uint64_t value;
    if (lo >= 64) {
      value = qw[1] >> (lo - 64);
    } else if (hi < 64) {
      value = qw[0] >> lo;
    } else {
      value = (qw[0] >> lo) | (lo ? qw[1] << (64 - lo) : 0);
    }
    return value & low_mask(width);
  }
  // Writes `value` (already cut to the width) into bits hi:lo.
  constexpr void set_bits(uint32_t hi, uint32_t lo, uint64_t value) {
    const uint32_t width = hi - lo + 1;
    value &= low_mask(width);
    for (uint32_t half = 0; half < 2; ++half) {
      const int32_t base = static_cast<int32_t>(half * 64);
      const int32_t first = static_cast<int32_t>(lo) - base, last = static_cast<int32_t>(hi) - base;
      if (last < 0 || first > 63) continue;
      const uint32_t from = first < 0 ? 0u : static_cast<uint32_t>(first);
      const uint32_t to = last > 63 ? 63u : static_cast<uint32_t>(last);
      // Bits of `value` that belong below this half (placed by the previous iteration).
      const uint32_t shift_in = static_cast<uint32_t>(static_cast<int32_t>(from) + base - static_cast<int32_t>(lo));
      const uint64_t part = (value >> shift_in) & low_mask(to - from + 1);
      const uint64_t mask = low_mask(to - from + 1) << from;
      qw[half] = (qw[half] & ~mask) | (part << from);
    }
  }
  constexpr bool bit(uint32_t n) const { return bits(n, n) != 0; }
  constexpr bool operator==(const Word128& o) const { return qw[0] == o.qw[0] && qw[1] == o.qw[1]; }

  // Bit 29 of the first doubleword: 1 for a 64-bit compacted instruction (11.1).
  constexpr bool compacted() const { return bit(29); }
  constexpr uint32_t dword(uint32_t i) const { return static_cast<uint32_t>(qw[(i >> 1) & 1] >> ((i & 1) * 32)); }
  static constexpr Word128 from_dwords(uint32_t d0, uint32_t d1, uint32_t d2, uint32_t d3) {
    Word128 w;
    w.qw[0] = uint64_t(d0) | (uint64_t(d1) << 32);
    w.qw[1] = uint64_t(d2) | (uint64_t(d3) << 32);
    return w;
  }
};

// The value of a split field: its parts concatenated, the first part most significant. An absent field reads as 0.
constexpr uint64_t get_field(const Word128& word, const Field& field) {
  uint64_t value = 0;
  for (uint32_t i = 0; i < field.count; ++i) {
    const BitRange r = field.parts[i];
    const uint32_t width = r.hi - r.lo + 1u;
    value = (width >= 64 ? 0 : value << width) | word.bits(r.hi, r.lo);
  }
  return value;
}

// Whether `value` can be stored in `field`: it must not be wider than the field, and only 0 fits an absent field.
constexpr bool field_fits(const Field& field, uint64_t value) {
  const uint32_t width = field.width();
  return width >= 64 || (value >> width) == 0;
}

// Stores `value` in `field`, last part taking the least significant bits. False, and the word unchanged, when it does not fit.
[[nodiscard]] constexpr bool set_field(Word128& word, const Field& field, uint64_t value) {
  if (!field_fits(field, value)) [[unlikely]]
    return false;
  for (int32_t i = static_cast<int32_t>(field.count) - 1; i >= 0; --i) {
    const BitRange r = field.parts[i];
    const uint32_t width = r.hi - r.lo + 1u;
    word.set_bits(r.hi, r.lo, value);
    value = width >= 64 ? 0 : value >> width;
  }
  return true;
}

// Reads one instruction from a kernel at byte offset `offset`: 16 bytes, or 8 when bit 29 marks a compacted instruction (the upper half
// is then 0). False when the kernel ends inside the instruction.
[[nodiscard]] inline bool read_instruction(ArrayView<const uint8_t> kernel, uint32_t offset, Word128& out, uint32_t& size) {
  if (offset > kernel.size() || kernel.size() - offset < 8) [[unlikely]]
    return false;
  uint64_t q0 = 0;
  for (uint32_t i = 0; i < 8; ++i) q0 |= uint64_t(kernel[offset + i]) << (8 * i);
  out = Word128{};
  out.qw[0] = q0;
  if (out.compacted()) {
    size = 8;
    return true;
  }
  if (kernel.size() - offset < 16) [[unlikely]]
    return false;
  uint64_t q1 = 0;
  for (uint32_t i = 0; i < 8; ++i) q1 |= uint64_t(kernel[offset + 8 + i]) << (8 * i);
  out.qw[1] = q1;
  size = 16;
  return true;
}

}  // namespace hardware::intel_eu
