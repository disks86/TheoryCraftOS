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

// Bit-field helpers shared by the Mali instruction encoders. Plain integer code: no compiler builtin that could become a library call in the kernel
// (popcount is a library call on x86-64 without the POPCNT extension enabled).
#pragma once
#include <stdint.h>

namespace hardware::mali_isa::bits {

constexpr uint64_t ones(uint32_t width) { return width >= 64 ? ~uint64_t{0} : (uint64_t{1} << width) - 1; }

// Bits pos .. pos + width - 1 of `word`.
constexpr uint64_t field(uint64_t word, uint32_t pos, uint32_t width) { return pos >= 64 ? 0 : (word >> pos) & ones(width); }

// `word` with bits pos .. pos + width - 1 replaced by the low bits of `value`.
constexpr uint64_t insert(uint64_t word, uint32_t pos, uint32_t width, uint64_t value) {
  const uint64_t m = pos >= 64 ? 0 : ones(width) << pos;
  return (word & ~m) | ((value << (pos >= 64 ? 0 : pos)) & m);
}

constexpr int64_t sign_extend(uint64_t value, uint32_t width) {
  if (width == 0 || width >= 64) return static_cast<int64_t>(value);
  const uint64_t sign = uint64_t{1} << (width - 1);
  return static_cast<int64_t>(((value & ones(width)) ^ sign) - sign);
}

constexpr bool fits_unsigned(int64_t value, uint32_t width) {
  return value >= 0 && (width >= 63 || static_cast<uint64_t>(value) <= ones(width));
}

constexpr bool fits_signed(int64_t value, uint32_t width) {
  if (width == 0) return value == 0;
  if (width >= 64) return true;
  const int64_t limit = static_cast<int64_t>(uint64_t{1} << (width - 1));
  return value >= -limit && value < limit;
}

constexpr uint32_t popcount(uint64_t v) {
  v = v - ((v >> 1) & 0x5555555555555555ULL);
  v = (v & 0x3333333333333333ULL) + ((v >> 2) & 0x3333333333333333ULL);
  v = (v + (v >> 4)) & 0x0F0F0F0F0F0F0F0FULL;
  return static_cast<uint32_t>((v * 0x0101010101010101ULL) >> 56);
}

}  // namespace hardware::mali_isa::bits
