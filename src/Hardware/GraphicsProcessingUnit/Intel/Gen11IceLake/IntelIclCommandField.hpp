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

// The field descriptors of the generated command tables (IntelIclCommands.hpp) and the helpers that place a value in them. A field is
// counted from bit 0 of dword `dword` of a command or structure; a width above 32 runs on into the following dwords (a 48-bit address
// at DW1[47:2] takes DW1 and DW2), as in the companions.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::intel_icl {

struct CommandField {
  uint16_t dword;
  uint16_t lo;      // low bit inside `dword` (0 to 31)
  uint16_t width;   // bits

  // The field lies in one dword.
  constexpr bool single() const { return lo + width <= 32; }
  // The mask of the field in its dword (single-dword fields only).
  constexpr uint32_t mask() const { return width >= 32 ? 0xFFFFFFFFu : ((1u << width) - 1u) << lo; }
  // `value` in its position (single-dword fields); bits that do not fit are dropped.
  constexpr uint32_t place(uint32_t value) const { return (value << lo) & mask(); }
  constexpr uint32_t get(uint32_t dword_value) const { return (dword_value & mask()) >> lo; }
  // The value fits the field (single-dword or up to 64 bits).
  constexpr bool fits(uint64_t value) const { return width >= 64 || (value >> width) == 0; }
};

// A repeated part of a command (the GROUP lines of the companions): `count` entries (0: as many as the command's length holds) of
// `bits` bits each, the first at bit `bit` of dword `dword`. The group's fields are relative to one entry.
struct CommandGroup {
  uint16_t dword;
  uint16_t bit;
  uint16_t bits;
  uint16_t count;
};

inline constexpr uint32_t kEngineRender = 1u << 0;
inline constexpr uint32_t kEngineBlitter = 1u << 1;
inline constexpr uint32_t kEngineVideo = 1u << 2;
inline constexpr uint32_t kEngineVideoEnhance = 1u << 3;
inline constexpr uint32_t kEngineAll = 0xFu;

// The DWord Length value of a command `total` dwords long with bias `bias` (the companions' Bias column).
constexpr uint32_t command_length(uint32_t total, uint32_t bias) { return total - bias; }

// Writes `value` into field `f` of the item in `dwords`, across dword boundaries for wide fields. False (nothing written) when the
// field lies outside `dwords`, is wider than 64 bits, or `value` does not fit.
[[nodiscard]] inline bool put_field(ArrayView<uint32_t> dwords, CommandField f, uint64_t value) {
  if (f.width == 0 || f.width > 64 || f.lo >= 32 || !f.fits(value)) [[unlikely]] return false;
  const uint32_t last_bit = f.lo + f.width - 1u;
  const uint32_t span = last_bit / 32u + 1u;
  if (f.dword >= dwords.size() || span > dwords.size() - f.dword) [[unlikely]] return false;
  // Up to three dwords (low bit up to 31 plus 64 bits), filled from the low end.
  uint32_t bit = f.lo;
  uint32_t remaining = f.width;
  uint32_t index = f.dword;
  while (remaining > 0) {
    const uint32_t take = remaining < 32u - bit ? remaining : 32u - bit;
    const uint32_t mask = take >= 32 ? 0xFFFFFFFFu : ((1u << take) - 1u) << bit;
    const uint32_t part = static_cast<uint32_t>(value << bit) & mask;
    dwords[index] = (dwords[index] & ~mask) | part;
    value >>= take;
    remaining -= take;
    bit = 0;
    ++index;
  }
  return true;
}

// An `address` field: the bits below `f.lo` are implied zero, so the address must be aligned to 1 << f.lo and fit lo + width bits.
[[nodiscard]] inline bool put_address(ArrayView<uint32_t> dwords, CommandField f, uint64_t address) {
  if (f.lo >= 32 || (address & ((uint64_t{1} << f.lo) - 1u)) != 0) [[unlikely]] return false;
  return put_field(dwords, f, address >> f.lo);
}

// Reads field `f` (up to 64 bits) from `dwords`; false when it lies outside.
[[nodiscard]] inline bool get_field(ArrayView<const uint32_t> dwords, CommandField f, uint64_t* out) {
  if (f.width == 0 || f.width > 64 || f.lo >= 32) [[unlikely]] return false;
  const uint32_t span = (f.lo + f.width - 1u) / 32u + 1u;
  if (f.dword >= dwords.size() || span > dwords.size() - f.dword) [[unlikely]] return false;
  uint64_t value = 0;
  uint32_t got = 0;
  uint32_t bit = f.lo;
  uint32_t index = f.dword;
  while (got < f.width) {
    const uint32_t take = f.width - got < 32u - bit ? f.width - got : 32u - bit;
    const uint32_t part = take >= 32 ? dwords[index] : (dwords[index] >> bit) & ((1u << take) - 1u);
    value |= static_cast<uint64_t>(part) << got;
    got += take;
    bit = 0;
    ++index;
  }
  *out = value;
  return true;
}

}  // namespace hardware::intel_icl
