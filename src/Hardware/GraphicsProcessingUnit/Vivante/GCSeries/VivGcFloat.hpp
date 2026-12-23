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

// IEEE-754 binary32 arithmetic on bit patterns, for the 3D states that hold floats (viewport, depth range, line width, depth bias,
// uniforms). The AArch64 kernel is built without floating-point registers and the RISC-V image has no soft-float library, so the few
// operations the state programming needs are done here in integers: addition, subtraction, multiplication, scaling by a power of two,
// conversion from integers and to 16.16 fixed point. Every operation rounds to nearest, ties to even; a NaN result is the quiet NaN
// 0x7FC00000. Pure constexpr functions: safe anywhere.
#pragma once
#include <stdint.h>

namespace hardware::viv_gc::f32 {

inline constexpr uint32_t kZero = 0x00000000;
inline constexpr uint32_t kOne = 0x3F800000;
inline constexpr uint32_t kHalf = 0x3F000000;
inline constexpr uint32_t kTwo = 0x40000000;
inline constexpr uint32_t kNan = 0x7FC00000;
inline constexpr uint32_t kInfinity = 0x7F800000;
inline constexpr uint32_t kSign = 0x80000000;

constexpr bool is_nan(uint32_t a) { return (a & 0x7FFFFFFF) > kInfinity; }
constexpr bool is_infinite(uint32_t a) { return (a & 0x7FFFFFFF) == kInfinity; }
constexpr bool is_zero(uint32_t a) { return (a & 0x7FFFFFFF) == 0; }
constexpr uint32_t negate(uint32_t a) { return a ^ kSign; }

namespace detail {

// A finite non-zero value as sig x 2^exp (sig < 2^24).
struct Unpacked {
  uint64_t sig;
  int32_t exp;
};
constexpr Unpacked unpack(uint32_t a) {
  const uint32_t e = (a >> 23) & 0xFF, m = a & 0x7FFFFF;
  // A subnormal has no implicit bit and the exponent of the smallest normal.
  return e == 0 ? Unpacked{m, -149} : Unpacked{uint64_t{m} | 0x800000, int32_t(e) - 150};
}

// Shifts right by `s` rounding to nearest, ties to even.
constexpr uint64_t shift_round(uint64_t sig, uint32_t s) {
  if (s == 0) return sig;
  if (s > 64) return 0;
  if (s == 64) return sig > (uint64_t{1} << 63) ? 1 : 0;
  const uint64_t q = sig >> s, rem = sig & ((uint64_t{1} << s) - 1), half = uint64_t{1} << (s - 1);
  return q + uint64_t(rem > half || (rem == half && (q & 1) != 0));
}

// Rounds sign x sig x 2^exp (sig > 0) to binary32.
constexpr uint32_t pack(uint32_t sign, uint64_t sig, int32_t exp) {
  const int32_t top = 63 - __builtin_clzll(sig);       // sig is in [2^top, 2^(top+1))
  int32_t biased = top + exp + 127;
  if (biased >= 1) {
    uint64_t m = top > 23 ? shift_round(sig, uint32_t(top - 23)) : sig << (23 - top);
    if (m >> 24) {                                      // rounding carried into a new bit
      m >>= 1;
      ++biased;
    }
    if (biased >= 255) return sign | kInfinity;
    return sign | (uint32_t(biased) << 23) | (uint32_t(m) & 0x7FFFFF);
  }
  // Subnormal: the mantissa counts units of 2^-149. A result rounded up to 2^23 is the smallest normal, which the same bits encode.
  const int32_t shift = -149 - exp;
  const uint64_t m = shift > 0 ? shift_round(sig, uint32_t(shift)) : sig << uint32_t(-shift);
  return sign | uint32_t(m);
}

}  // namespace detail

// a + b.
constexpr uint32_t add(uint32_t a, uint32_t b) {
  if (is_nan(a) || is_nan(b)) return kNan;
  if (is_infinite(a)) return (is_infinite(b) && ((a ^ b) & kSign)) ? kNan : a;
  if (is_infinite(b)) return b;
  if (is_zero(a)) return is_zero(b) ? (a & b) : b;    // +0 + -0 = +0; -0 + -0 = -0
  if (is_zero(b)) return a;
  detail::Unpacked x = detail::unpack(a), y = detail::unpack(b);
  uint32_t sx = a & kSign, sy = b & kSign;
  if (x.exp < y.exp || (x.exp == y.exp && x.sig < y.sig)) {
    const detail::Unpacked t = x;
    x = y, y = t;
    const uint32_t s = sx;
    sx = sy, sy = s;
  }
  // Give the larger operand 39 bits of headroom below its 24, then bring the smaller one to that exponent with a sticky bit.
  x.sig <<= 39;
  x.exp -= 39;
  const int64_t diff = int64_t(x.exp) - y.exp;
  if (diff > 0) {
    const bool lost = diff >= 64 || (y.sig & ((uint64_t{1} << diff) - 1)) != 0;
    y.sig = (diff >= 64 ? 0 : y.sig >> diff) | uint64_t(lost);
  } else {
    y.sig <<= uint32_t(-diff);
  }
  const uint64_t sig = sx == sy ? x.sig + y.sig : x.sig - y.sig;
  if (sig == 0) return kZero;
  return detail::pack(sx, sig, x.exp);
}
constexpr uint32_t sub(uint32_t a, uint32_t b) { return add(a, is_nan(b) ? b : negate(b)); }

// a x b.
constexpr uint32_t mul(uint32_t a, uint32_t b) {
  if (is_nan(a) || is_nan(b)) return kNan;
  const uint32_t sign = (a ^ b) & kSign;
  if (is_infinite(a) || is_infinite(b)) return (is_zero(a) || is_zero(b)) ? kNan : (sign | kInfinity);
  if (is_zero(a) || is_zero(b)) return sign;
  const detail::Unpacked x = detail::unpack(a), y = detail::unpack(b);
  return detail::pack(sign, x.sig * y.sig, x.exp + y.exp);
}

// a x 2^n.
constexpr uint32_t scale(uint32_t a, int32_t n) {
  if (is_nan(a)) return kNan;
  if (is_infinite(a) || is_zero(a)) return a;
  const detail::Unpacked x = detail::unpack(a);
  return detail::pack(a & kSign, x.sig, x.exp + n);
}

constexpr uint32_t from_uint(uint64_t v) { return v == 0 ? kZero : detail::pack(0, v, 0); }
constexpr uint32_t from_int(int64_t v) {
  return v < 0 ? detail::pack(kSign, uint64_t(0) - uint64_t(v), 0) : from_uint(uint64_t(v));
}

// The value in signed 16.16 fixed point, rounded to nearest, saturated to the int32 range; NaN gives 0.
constexpr int32_t to_fixed16(uint32_t a) {
  if (is_nan(a)) return 0;
  const bool negative = (a & kSign) != 0;
  if (is_infinite(a)) return negative ? INT32_MIN : INT32_MAX;
  if (is_zero(a)) return 0;
  const detail::Unpacked x = detail::unpack(a);
  const int32_t exp = x.exp + 16;
  uint64_t magnitude = 0;
  if (exp >= 0) {
    if (exp > 31) return negative ? INT32_MIN : INT32_MAX;
    magnitude = x.sig << exp;
  } else {
    magnitude = detail::shift_round(x.sig, uint32_t(-exp));
  }
  if (negative) return magnitude >= uint64_t{1} << 31 ? INT32_MIN : -int32_t(magnitude);
  return magnitude > uint64_t(INT32_MAX) ? INT32_MAX : int32_t(magnitude);
}

// Ordering of two non-NaN values (a < b).
constexpr bool less(uint32_t a, uint32_t b) {
  if (is_zero(a) && is_zero(b)) return false;
  const bool na = (a & kSign) != 0, nb = (b & kSign) != 0;
  if (na != nb) return na;
  return na ? (a & 0x7FFFFFFF) > (b & 0x7FFFFFFF) : a < b;
}

}  // namespace hardware::viv_gc::f32
