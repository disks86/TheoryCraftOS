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

#include "Database/Sqlite/Numeric.hpp"
#include "Database/Sqlite/Common.hpp"
#include "Database/Sqlite/Format.hpp"

namespace database::sqlite {

namespace {

using uint128 = unsigned __int128;

// An 80-bit number of a PC's floating point unit: mantissa * 2^exponent, with the mantissa's top bit set (or all zero).
struct Extended {
  uint64_t mantissa;
  int32_t exponent;
};

constexpr Extended kTen = {0xA000000000000000ull, -60};
constexpr Extended kTen10 = {0x9502F90000000000ull, -30};
constexpr Extended kTen100 = {0x924D692CA61BE758ull, 269};
constexpr Extended kTenth = {0xCCCCCCCCCCCCCCCDull, -67};
constexpr Extended kTenMinus10 = {0xDBE6FECEBDEDD5BFull, -97};
constexpr Extended kTenMinus100 = {0xDFF9772470297EBDull, -396};
constexpr Extended kTen119 = {0x9E9F11C4014DDA7Eull, 332};
constexpr Extended kTen29 = {0xA18F07D736B90BE5ull, 33};
constexpr Extended kTen19 = {0x8AC7230489E80000ull, 0};
constexpr Extended kTenMinus97 = {0xDAB99E59958885C5ull, -386};
constexpr Extended kTen7 = {0x9896800000000000ull, -40};
constexpr Extended kTen17 = {0xB1A2BC2EC5000000ull, -7};

Extended from_integer(uint64_t v) {
  if (v == 0) return {0, 0};
  const int32_t shift = __builtin_clzll(v);
  return {v << shift, -shift};
}

Extended multiply(Extended a, Extended b) {
  const uint128 product = uint128{a.mantissa} * b.mantissa;
  // 2^126 <= product < 2^128: keep 64 bits, round the rest to the nearest (to the even one when it is in the middle).
  const uint32_t shift = (product >> 127) ? 64 : 63;
  uint64_t kept = static_cast<uint64_t>(product >> shift);
  const uint128 rest = product & ((uint128{1} << shift) - 1), half = uint128{1} << (shift - 1);
  int32_t exponent = a.exponent + b.exponent + static_cast<int32_t>(shift);
  if (rest > half || (rest == half && (kept & 1))) {
    if (++kept == 0) {
      kept = uint64_t{1} << 63;
      ++exponent;
    }
  }
  return {kept, exponent};
}

bool at_least(Extended a, Extended b) { return a.exponent != b.exponent ? a.exponent > b.exponent : a.mantissa >= b.mantissa; }

Extended from_real(double r) {   // r > 0 and finite
  const uint64_t bits = real_bits(r);
  const uint32_t e = static_cast<uint32_t>(bits >> 52) & 0x7FF;
  const uint64_t fraction = bits & 0xFFFFFFFFFFFFFull;
  Extended x = from_integer(e ? fraction | (uint64_t{1} << 52) : fraction);
  x.exponent += static_cast<int32_t>(e ? e : 1) - 1075;
  return x;
}

double to_real(Extended x) {
  if (x.mantissa == 0) return 0;
  const int32_t top = x.exponent + 63;   // 2^top <= x < 2^(top+1)
  if (top > 1023) return __builtin_inf();
  int32_t drop = 11;                     // bits that a double has no room for
  if (top < -1022) drop += -1022 - top;
  if (drop > 64) return 0;
  uint64_t kept = drop == 64 ? 0 : x.mantissa >> drop;
  const uint64_t half = uint64_t{1} << (drop - 1);
  const uint64_t rest = drop == 64 ? x.mantissa : x.mantissa & ((uint64_t{1} << drop) - 1);
  kept += rest > half || (rest == half && (kept & 1));
  // (a carry out of the mantissa moves into the exponent, which is right)
  const uint64_t biased = top < -1022 ? 0 : static_cast<uint64_t>(top + 1022);
  return bits_real((biased << 52) + kept);
}

// v * 10^e
double scale(uint64_t v, int32_t e) {
  Extended x = from_integer(v);
  for (; e >= 100; e -= 100) x = multiply(x, kTen100);
  for (; e >= 10; e -= 10) x = multiply(x, kTen10);
  for (; e >= 1; --e) x = multiply(x, kTen);
  for (; e <= -100; e += 100) x = multiply(x, kTenMinus100);
  for (; e <= -10; e += 10) x = multiply(x, kTenMinus10);
  for (; e <= -1; ++e) x = multiply(x, kTenth);
  return to_real(x);
}

}  // namespace

NumberText read_real(StringView text, double* out) {
  *out = 0;
  const uint64_t n = text.size();
  uint64_t i = 0;
  while (i < n && is_space(text[i])) ++i;
  if (i >= n) return NumberText::None;
  bool negative = false;
  if (text[i] == '-' || text[i] == '+') negative = text[i++] == '-';
  constexpr uint64_t kFull = (~uint64_t{0} - 9) / 10;
  uint64_t significand = 0;
  int32_t shift = 0, exponent = 0, exponent_sign = 1;
  bool digits = false, exponent_valid = true;
  int kind = 1;
  for (; i < n && is_digit(text[i]); ++i) {
    digits = true;
    if (significand < kFull) significand = significand * 10 + static_cast<uint64_t>(text[i] - '0');
    else ++shift;
  }
  if (i < n && text[i] == '.') {
    ++i;
    ++kind;
    for (; i < n && is_digit(text[i]); ++i) {
      digits = true;   // (SQLite counts only the digits it keeps, but the first is always kept)
      if (significand < kFull) {
        significand = significand * 10 + static_cast<uint64_t>(text[i] - '0');
        --shift;
      }
    }
  }
  if (i < n && (text[i] == 'e' || text[i] == 'E')) {
    ++i;
    ++kind;
    exponent_valid = false;
    if (i < n && (text[i] == '-' || text[i] == '+')) exponent_sign = text[i++] == '-' ? -1 : 1;
    for (; i < n && is_digit(text[i]); ++i) {
      exponent = exponent < 10000 ? exponent * 10 + (text[i] - '0') : 10000;
      exponent_valid = true;
    }
  }
  while (i < n && is_space(text[i])) ++i;

  double value = 0;
  if (significand != 0) {
    int32_t e = exponent * exponent_sign + shift;
    while (e > 0 && significand < ~uint64_t{0} / 10) {
      significand *= 10;
      --e;
    }
    while (e < 0 && significand % 10 == 0) {
      significand /= 10;
      ++e;
    }
    value = e == 0 ? static_cast<double>(significand) : scale(significand, e > 400 ? 400 : e < -800 ? -800 : e);
  }
  *out = negative ? -value : value;
  if (i == n && digits && exponent_valid) return static_cast<NumberText>(kind);
  if (kind >= 2 && (kind == 3 || exponent_valid) && digits) return NumberText::Prefix;
  return NumberText::None;
}

IntegerText read_integer(StringView text, int64_t* out) {
  const uint64_t n = text.size();
  uint64_t i = 0;
  while (i < n && is_space(text[i])) ++i;
  bool negative = false;
  if (i < n && (text[i] == '-' || text[i] == '+')) negative = text[i++] == '-';
  const uint64_t start = i;
  uint64_t value = 0;
  bool over = false;
  for (; i < n && is_digit(text[i]); ++i) {
    const uint64_t digit = static_cast<uint64_t>(text[i] - '0');
    over |= value > (~uint64_t{0} - digit) / 10;
    value = value * 10 + digit;
  }
  constexpr uint64_t kLimit = uint64_t{1} << 63;
  IntegerText result = IntegerText::Whole;
  if (i == start) result = IntegerText::None;
  for (uint64_t k = i; k < n; ++k)
    if (!is_space(text[k])) {
      if (result == IntegerText::Whole) result = IntegerText::Prefix;
      break;
    }
  if (over || value >= kLimit) {
    *out = negative ? INT64_MIN : INT64_MAX;
    if (over || value > kLimit) return IntegerText::TooBig;
    return negative ? result : IntegerText::Limit;
  }
  *out = negative ? -static_cast<int64_t>(value) : static_cast<int64_t>(value);
  return result;
}

int64_t real_to_integer(double r) {
  if (is_nan(r)) return 0;
  if (r < -9223372036854774784.0) return INT64_MIN;
  if (r > 9223372036854774784.0) return INT64_MAX;
  return static_cast<int64_t>(r);
}

bool real_is_integer(double r, int64_t i) {
  const double back = static_cast<double>(i);
  return r == 0.0 || (real_bits(back) == real_bits(r) && i >= -2251799813685248ll && i < 2251799813685248ll);
}

int compare_integer_real(int64_t i, double r) {
  if (is_nan(r)) return 1;   // (SQLite treats NaN as NULL, which is smaller)
  if (r < -9223372036854775808.0) return 1;
  if (r >= 9223372036854775808.0) return -1;
  const int64_t whole = static_cast<int64_t>(r);
  if (i != whole) return i < whole ? -1 : 1;
  const double s = static_cast<double>(i);
  return s < r ? -1 : s > r ? 1 : 0;
}

void decompose(double r, int32_t round, int32_t most, Decimal* out) {
  *out = Decimal();
  out->negative = r < 0;
  if (r < 0) r = -r;
  if (is_nan(r)) {
    out->nan = true;
    return;
  }
  if (r == 0) {
    out->digits[0] = '0';
    out->count = 1;
    out->point = 1;
    return;
  }
  if (is_infinite(r)) {
    out->infinite = true;
    return;
  }
  int32_t exponent = 0;
  Extended x = from_real(r);
  if (at_least(x, kTen19)) {
    while (at_least(x, kTen119)) { exponent += 100; x = multiply(x, kTenMinus100); }
    while (at_least(x, kTen29)) { exponent += 10; x = multiply(x, kTenMinus10); }
    while (at_least(x, kTen19)) { ++exponent; x = multiply(x, kTenth); }
  } else {
    while (!at_least(x, kTenMinus97)) { exponent -= 100; x = multiply(x, kTen100); }
    while (!at_least(x, kTen7)) { exponent -= 10; x = multiply(x, kTen10); }
    while (!at_least(x, kTen17)) { --exponent; x = multiply(x, kTen); }
  }
  // 10^17 <= x < 10^19 fits in 64 bits: the whole part.
  uint64_t v = x.exponent >= 0 ? x.mantissa << x.exponent : x.mantissa >> -x.exponent;
  char reversed[24];
  int32_t n = 0;
  for (; v; v /= 10) reversed[n++] = static_cast<char>('0' + v % 10);
  char* z = out->digits;
  for (int32_t i = 0; i < n; ++i) z[i] = reversed[n - 1 - i];
  out->point = n + exponent;
  if (round <= 0) {
    round = out->point - round;
    if (round == 0 && z[0] >= '5') {   // rounds up to a digit in front of all others
      for (int32_t i = n; i > 0; --i) z[i] = z[i - 1];
      z[0] = '0';
      ++n;
      ++out->point;
      round = 1;
    }
  }
  if (round > 0 && (round < n || n > most)) {
    if (round > most) round = most;
    const bool up = z[round] >= '5';
    n = round;
    if (up) {
      int32_t j = round - 1;
      for (;;) {
        if (++z[j] <= '9') break;
        z[j] = '0';
        if (j == 0) {
          for (int32_t i = n; i > 0; --i) z[i] = z[i - 1];
          z[0] = '1';
          ++n;
          ++out->point;
          break;
        }
        --j;
      }
    }
  }
  while (n > 0 && z[n - 1] == '0') --n;
  out->count = n;
}

bool append_real(String* out, double r) {
  FormatSpec spec;
  spec.type = 'g';
  spec.precision = 15;
  spec.more_digits = true;
  return append_formatted_real(out, r, spec);
}

}  // namespace database::sqlite
