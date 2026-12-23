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

// The integer helpers the descriptor rules of docs/Hardware/Arm/MaliMidgard.md sections 10 and 11 are written in: ceil_log2, floor_log2,
// next_pow2, alignment and ceiling division. Integers only (the AArch64 kernel has no floating point); every helper is defined for 0.
#pragma once
#include <stdint.h>

namespace hardware::mali_midgard::math {

// floor(log2(v)); 0 for v = 0 and v = 1.
constexpr uint32_t floor_log2(uint64_t v) { return v <= 1 ? 0 : 63 - static_cast<uint32_t>(__builtin_clzll(v)); }
// ceil(log2(v)); 0 for v = 0 and v = 1 (the documents' "ceil_log2").
constexpr uint32_t ceil_log2(uint64_t v) { return v <= 1 ? 0 : 64 - static_cast<uint32_t>(__builtin_clzll(v - 1)); }
constexpr bool is_pow2(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }
// The smallest power of two >= v; 1 for v = 0. Values above 2^63 have none: 0.
constexpr uint64_t next_pow2(uint64_t v) {
  const uint32_t shift = ceil_log2(v);
  return shift >= 64 ? 0 : uint64_t{1} << shift;
}
constexpr uint64_t div_round_up(uint64_t a, uint64_t b) { return b == 0 ? 0 : a / b + (a % b != 0); }
// `v` rounded up to a multiple of the power of two `align`; false when that does not fit 64 bits.
[[nodiscard]] constexpr bool align_up(uint64_t v, uint64_t align, uint64_t* out) {
  if (!is_pow2(align) || v > ~uint64_t{0} - (align - 1)) return false;
  *out = (v + align - 1) & ~(align - 1);
  return true;
}
constexpr uint64_t align_up_unchecked(uint64_t v, uint64_t align) { return (v + align - 1) & ~(align - 1); }   // callers bound v

static_assert(ceil_log2(1) == 0 && ceil_log2(2) == 1 && ceil_log2(3) == 2 && ceil_log2(4) == 2 && ceil_log2(5) == 3);
static_assert(floor_log2(7) == 2 && floor_log2(8) == 3 && next_pow2(0) == 1 && next_pow2(9) == 16 && next_pow2(16) == 16);

}  // namespace hardware::mali_midgard::math
