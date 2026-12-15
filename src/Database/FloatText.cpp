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

#include "Database/FloatText.hpp"

namespace database {

namespace {

// `value` with at least `digits` digits (of at most 20).
bool append_padded(String* out, uint64_t value, uint32_t digits) {
  char text[20];
  for (uint32_t i = digits; i > 0; --i) {
    text[i - 1] = static_cast<char>('0' + value % 10);
    value /= 10;
  }
  return out->append(StringView(text, digits));
}

// A whole number of up to 1280 bits, for append_shortest().
struct BigNumber {
  static constexpr uint32_t kWords = 40;
  uint32_t word[kWords] = {};
  uint32_t count = 0;   // words in use

  void set(uint64_t value, uint32_t shift) {
    const uint32_t at = shift / 32, bits = shift % 32;
    const uint64_t low = (value & 0xFFFFFFFFu) << bits, high = (value >> 32) << bits;
    const uint64_t middle = (low >> 32) + (high & 0xFFFFFFFFu);
    word[at] = static_cast<uint32_t>(low);
    word[at + 1] = static_cast<uint32_t>(middle);
    word[at + 2] = static_cast<uint32_t>((high >> 32) + (middle >> 32));
    count = at + 3;
    trim();
  }
  void trim() {
    while (count && word[count - 1] == 0) --count;
  }
  void times_ten() {
    uint64_t carry = 0;
    for (uint32_t i = 0; i < count; ++i) {
      const uint64_t v = uint64_t{word[i]} * 10 + carry;
      word[i] = static_cast<uint32_t>(v);
      carry = v >> 32;
    }
    if (carry && count < kWords) word[count++] = static_cast<uint32_t>(carry);
  }
  // This minus `other`, which is not larger.
  void subtract(const BigNumber& other) {
    uint64_t borrow = 0;
    for (uint32_t i = 0; i < count; ++i) {
      const uint64_t v = uint64_t{word[i]} - other.word[i] - borrow;
      word[i] = static_cast<uint32_t>(v);
      borrow = v >> 63;
    }
    trim();
  }
  // Compares a + b with c: below zero, zero, above zero.
  static int compare_sum(const BigNumber& a, const BigNumber& b, const BigNumber& c) {
    BigNumber sum;
    uint64_t carry = 0;
    for (uint32_t i = 0; i < kWords; ++i) {
      carry += uint64_t{a.word[i]} + b.word[i];
      sum.word[i] = static_cast<uint32_t>(carry);
      carry >>= 32;
    }
    for (uint32_t i = kWords; i > 0; --i)
      if (sum.word[i - 1] != c.word[i - 1]) return sum.word[i - 1] < c.word[i - 1] ? -1 : 1;
    return 0;
  }
};

}  // namespace

bool append_shortest(String* out, uint64_t bits, bool single) {
  const uint32_t fraction_bits = single ? 23 : 52;
  const uint64_t fraction = bits & ((uint64_t{1} << fraction_bits) - 1);
  const uint32_t exponent_mask = single ? 0xFF : 0x7FF;
  const uint32_t biased = static_cast<uint32_t>(bits >> fraction_bits) & exponent_mask;
  const bool negative = (bits >> (single ? 31 : 63)) & 1;
  if (biased == exponent_mask) return out->append(fraction ? "NaN" : negative ? "-Infinity" : "Infinity");
  if (biased == 0 && fraction == 0) return out->push_back('0');
  if (negative && !out->push_back('-')) [[unlikely]] return false;

  // The value is f * 2^e. "Printing Floating-Point Numbers Quickly and Accurately" (Burger and Dybvig), the plain form: the value is r / s, and every number
  // that is less than `below` / s under it or `above` / s over it reads back as it. Digits are made until what is left is inside of that.
  const uint64_t f = biased ? fraction | (uint64_t{1} << fraction_bits) : fraction;
  const int32_t e = static_cast<int32_t>(biased ? biased : 1) - static_cast<int32_t>(exponent_mask >> 1) - static_cast<int32_t>(fraction_bits);
  const bool uneven = fraction == 0 && biased > 1;   // a power of two: the next value under it is only half as far away as the next over it
  const uint32_t up = e > 0 ? static_cast<uint32_t>(e) : 0, down = e < 0 ? static_cast<uint32_t>(-e) : 0;
  BigNumber r, s, above, below;
  r.set(f, up + 1 + uneven);
  s.set(1, down + 1 + uneven);
  above.set(1, up + uneven);
  below.set(1, up);
  const bool inclusive = (f & 1) == 0;   // (a number halfway reads as the even one)
  const BigNumber zero;

  int32_t point = 0;   // how many digits are before the decimal point
  const auto too_big = [&] {
    const int c = BigNumber::compare_sum(r, above, s);
    return inclusive ? c >= 0 : c > 0;
  };
  while (too_big()) {
    s.times_ten();
    ++point;
  }
  for (;;) {
    BigNumber r10 = r, above10 = above;
    r10.times_ten();
    above10.times_ten();
    const int c = BigNumber::compare_sum(r10, above10, s);
    if (inclusive ? c >= 0 : c > 0) break;
    r = r10;
    above = above10;
    below.times_ten();
    --point;
  }
  char digits[20];
  uint32_t count = 0;
  for (;;) {
    r.times_ten();
    above.times_ten();
    below.times_ten();
    uint32_t digit = 0;
    while (BigNumber::compare_sum(r, zero, s) >= 0) {
      r.subtract(s);
      ++digit;
    }
    const int low = BigNumber::compare_sum(r, zero, below), high = BigNumber::compare_sum(r, above, s);
    const bool may_end = inclusive ? low <= 0 : low < 0, may_round_up = inclusive ? high >= 0 : high > 0;
    const bool last = may_end || may_round_up || count == 18;
    if (last) {
      const int half = BigNumber::compare_sum(r, r, s);   // (exactly between two digits: the even one, as others do it)
      digit += may_round_up && (!may_end || half > 0 || (half == 0 && (digit & 1)));
    }
    digits[count++] = static_cast<char>('0' + digit);
    if (last) break;
  }

  // As .NET and the tools that are made with it write it: plain from 0.0001 up to 15 digits (7 for real), else with an exponent of at least two digits.
  const int32_t exponent = point - 1;
  if (exponent < -4 || exponent >= (single ? 7 : 15)) {
    return out->push_back(digits[0]) && (count == 1 || (out->push_back('.') && out->append(StringView(digits, count).substr(1)))) && out->push_back('E') &&
           out->push_back(exponent < 0 ? '-' : '+') && append_padded(out, static_cast<uint64_t>(exponent < 0 ? -exponent : exponent), exponent > 99 || exponent < -99 ? 3 : 2);
  }
  if (point <= 0) {
    if (!out->append("0.")) [[unlikely]] return false;
    for (int32_t i = point; i < 0; ++i)
      if (!out->push_back('0')) [[unlikely]] return false;
    return out->append(StringView(digits, count));
  }
  for (uint32_t i = 0; i < count || i < static_cast<uint32_t>(point); ++i)
    if ((i == static_cast<uint32_t>(point) && !out->push_back('.')) || !out->push_back(i < count ? digits[i] : '0')) [[unlikely]] return false;
  return true;
}

}  // namespace database
