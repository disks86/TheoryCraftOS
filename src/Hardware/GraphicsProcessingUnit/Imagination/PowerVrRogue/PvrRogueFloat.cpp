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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFloat.hpp"

namespace hardware::pvr_rogue::f32 {

namespace {

constexpr uint32_t kSign = 0x80000000u, kExpMask = 0x7F800000u, kFracMask = 0x007FFFFFu, kQuiet = 0x00400000u;
constexpr int32_t kMinExp = -149;   // exponent of the smallest denormal's unit

struct Finite {
  bool negative;
  uint32_t mant;   // value = mant * 2^exp
  int32_t exp;
};

constexpr bool nan_bits(uint32_t a) { return (a & kExpMask) == kExpMask && (a & kFracMask) != 0; }
constexpr bool inf_bits(uint32_t a) { return (a & ~kSign) == kExpMask; }

constexpr Finite decode(uint32_t a) {
  const uint32_t e = (a >> 23) & 0xFF, f = a & kFracMask;
  if (e == 0) return {(a & kSign) != 0, f, kMinExp};
  return {(a & kSign) != 0, f | 0x00800000u, static_cast<int32_t>(e) - 150};
}

constexpr uint32_t bit_length(uint64_t v) { return v == 0 ? 0 : 64 - static_cast<uint32_t>(__builtin_clzll(v)); }

// mant * 2^exp (plus, when `sticky`, something positive below mant's unit), rounded to nearest even.
uint32_t round_pack(bool negative, uint64_t mant, int32_t exp, bool sticky) {
  const uint32_t sign = negative ? kSign : 0;
  if (mant == 0) return sign;   // a sticky remainder alone is below every denormal's half: rounds to zero
  const int32_t natural = exp + static_cast<int32_t>(bit_length(mant)) - 24;
  const int32_t final_exp = natural > kMinExp ? natural : kMinExp;
  const int32_t shift = final_exp - exp;
  uint64_t m;
  if (shift <= 0) {
    m = mant << -shift;   // exact (shift >= -23 since bit_length(mant) >= 1)
  } else {
    bool round = false, rest = sticky;
    if (shift > 64) {
      m = 0;
      rest = true;
    } else if (shift == 64) {
      m = 0;
      round = (mant >> 63) != 0;
      rest |= (mant << 1) != 0;
    } else {
      m = mant >> shift;
      round = (mant >> (shift - 1)) & 1;
      rest |= shift > 1 && (mant & ((uint64_t{1} << (shift - 1)) - 1)) != 0;
    }
    m += round & (rest | (m & 1));
  }
  int32_t e = final_exp;
  if (m >> 24) {   // rounding carried into a new binade
    m >>= 1;
    ++e;
  }
  if (m < 0x00800000u) return sign | static_cast<uint32_t>(m);   // denormal (e is kMinExp)
  const int32_t biased = e + 150;
  if (biased >= 255) return sign | kExpMask;                       // overflow: infinity
  return sign | static_cast<uint32_t>(biased) << 23 | (static_cast<uint32_t>(m) & kFracMask);
}

uint32_t quiet(uint32_t a) { return a | kQuiet; }

}  // namespace

bool is_nan(uint32_t a) { return nan_bits(a); }

uint32_t add(uint32_t a, uint32_t b) {
  if (nan_bits(a)) return quiet(a);
  if (nan_bits(b)) return quiet(b);
  if (inf_bits(a) || inf_bits(b)) {
    if (inf_bits(a) && inf_bits(b) && a != b) return kDefaultNaN;   // inf - inf
    return inf_bits(a) ? a : b;
  }
  Finite x = decode(a), y = decode(b);
  if (x.exp < y.exp || (x.exp == y.exp && x.mant < y.mant)) {
    const Finite t = x;
    x = y;
    y = t;
  }
  // |x| >= |y|. Bring both to one exponent; a far smaller y only decides the rounding (a sticky unit below x's 39 extra zero bits).
  const int32_t gap = x.exp - y.exp;
  uint64_t big, small;
  int32_t exp;
  if (gap > 38) {
    big = uint64_t{x.mant} << 39;
    small = y.mant != 0;
    exp = x.exp - 39;
  } else {
    big = uint64_t{x.mant} << gap;
    small = y.mant;
    exp = y.exp;
  }
  if (x.negative == y.negative) return round_pack(x.negative, big + small, exp, false);
  const uint64_t difference = big - small;
  if (difference == 0) return 0;   // exact cancellation: +0 when rounding to nearest
  return round_pack(x.negative, difference, exp, false);
}

uint32_t sub(uint32_t a, uint32_t b) { return add(a, nan_bits(b) ? b : b ^ kSign); }

uint32_t half(uint32_t a) {
  if (nan_bits(a)) return quiet(a);
  if (inf_bits(a)) return a;
  const Finite x = decode(a);
  return round_pack(x.negative, x.mant, x.exp - 1, false);
}

bool from_ratio(uint64_t num, uint64_t den, int32_t exp2, bool negative, uint32_t* out) {
  if (den == 0 || (den >> 32) != 0 || exp2 > 4096 || exp2 < -4096) [[unlikely]] return false;
  if (num == 0) {
    *out = negative ? kSign : 0;
    return true;
  }
  // Scale num so that the quotient has at least 27 significant bits (24 kept, a round bit and more), without overflowing 64 bits.
  const int32_t want = static_cast<int32_t>(bit_length(den)) + 27 - static_cast<int32_t>(bit_length(num));
  const int32_t shift = want > 0 ? want : 0;
  const uint64_t scaled = num << shift;   // bit_length(num) + shift <= bit_length(den) + 27 <= 59
  const uint64_t q = scaled / den, r = scaled % den;
  *out = round_pack(negative, q, exp2 - shift, r != 0);
  return true;
}

uint32_t from_uint(uint64_t value) {
  uint32_t out = 0;
  if (bit_length(value) <= 59) {
    (void)from_ratio(value, 1, 0, false, &out);   // den 1: cannot fail
    return out;
  }
  // Keep the top 59 bits and the rest as sticky.
  const uint32_t drop = bit_length(value) - 59;
  return round_pack(false, value >> drop, static_cast<int32_t>(drop), (value & ((uint64_t{1} << drop) - 1)) != 0);
}

uint32_t div(uint32_t a, uint32_t b) {
  if (nan_bits(a)) return quiet(a);
  if (nan_bits(b)) return quiet(b);
  const bool negative = ((a ^ b) & kSign) != 0;
  const uint32_t sign = negative ? kSign : 0;
  const bool a_inf = inf_bits(a), b_inf = inf_bits(b);
  const bool a_zero = (a & ~kSign) == 0, b_zero = (b & ~kSign) == 0;
  if ((a_inf && b_inf) || (a_zero && b_zero)) return kDefaultNaN;
  if (a_inf || b_zero) return sign | kExpMask;
  if (b_inf || a_zero) return sign;
  const Finite x = decode(a), y = decode(b);
  uint32_t out = 0;
  (void)from_ratio(x.mant, y.mant, x.exp - y.exp, negative, &out);   // y.mant is not zero and below 2^24
  return out;
}

}  // namespace hardware::pvr_rogue::f32
