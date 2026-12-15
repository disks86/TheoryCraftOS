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

#include "Database/Db2/DrdaNumbers.hpp"

namespace database::db2 {

namespace {

ValueText written(bool fits) { return fits ? ValueText::Ok : ValueText::OutOfMemory; }

// The text of `count` digits with the last `scale` of them behind the point: "0.05", "12.50", "7".
ValueText append_scaled(String* out, bool negative, StringView digits, uint32_t scale) {
  uint64_t first = 0;
  while (first + 1 + scale < digits.size() && digits[first] == '0') ++first;   // (one digit stays before the point)
  digits = digits.substr(first);
  bool zero = true;
  for (const char c : digits) zero &= c == '0';
  bool fits = !negative || zero || out->push_back('-');
  if (digits.size() <= scale) {
    fits = fits && out->append("0.");
    for (uint64_t i = digits.size(); i < scale; ++i) fits = fits && out->push_back('0');
    return written(fits && out->append(digits));
  }
  const uint64_t whole = digits.size() - scale;
  return written(fits && out->append(digits.first(whole)) && (scale == 0 || (out->push_back('.') && out->append(digits.substr(whole)))));
}

// Three digits of ten bits ("declet"), as IEEE 754-2008 packs them.
uint32_t unpack_declet(uint32_t b) {
  const auto bit = [b](uint32_t i) { return (b >> i) & 1; };
  const uint32_t pqr = b >> 7, stu = (b >> 4) & 7, wxy = b & 7;
  uint32_t high = pqr, middle = stu, low = wxy;   // each below 8, if bit 3 is not set
  if (bit(3)) {
    const uint32_t which = (b >> 1) & 3, more = (b >> 5) & 3;
    const uint32_t from_high = (pqr & 6) | bit(0), from_middle = (stu & 6) | bit(0), high_in_middle = (pqr & 6) | bit(4);
    if (which == 0) low = 8 | bit(0);
    else if (which == 1) middle = 8 | bit(4), low = from_middle;
    else if (which == 2) high = 8 | bit(7), low = from_high;
    else {
      low = 8 | bit(0), middle = 8 | bit(4), high = 8 | bit(7);
      if (more == 0) low = from_high;
      else if (more == 1) middle = high_in_middle;
      else if (more == 2) high = pqr;
    }
  }
  return high * 100 + middle * 10 + low;
}

}  // namespace

ValueText append_packed(String* out, ConstByteView packed, uint32_t scale) {
  char digits[64];
  uint32_t count = 0;
  if (packed.empty() || packed.size() > sizeof digits / 2) [[unlikely]] return ValueText::Malformed;
  for (const uint8_t b : packed) {
    digits[count++] = static_cast<char>('0' + (b >> 4));
    digits[count++] = static_cast<char>('0' + (b & 15));
  }
  const uint32_t sign = static_cast<uint32_t>(digits[--count] - '0');
  bool valid = sign >= 10 && scale <= count;
  for (uint32_t i = 0; i < count; ++i) valid &= digits[i] <= '9';
  if (!valid) [[unlikely]] return ValueText::Malformed;
  return append_scaled(out, sign == 0xB || sign == 0xD, StringView(digits, count), scale);
}

ValueText append_zoned(String* out, ConstByteView zoned, uint32_t scale) {
  char digits[64];
  uint32_t count = 0;
  if (zoned.empty() || zoned.size() > sizeof digits || scale > zoned.size()) [[unlikely]] return ValueText::Malformed;
  bool valid = true;
  for (const uint8_t b : zoned) {
    digits[count++] = static_cast<char>('0' + (b & 15));
    valid &= (b & 15) < 10;
  }
  if (!valid) [[unlikely]] return ValueText::Malformed;
  const uint32_t sign = zoned[zoned.size() - 1] >> 4;
  return append_scaled(out, sign == 0xB || sign == 0xD || sign == 0x7, StringView(digits, count), scale);   // (7: in ASCII, where the digits are 0x30 to 0x39)
}

ValueText append_decfloat(String* out, ConstByteView value) {
  const bool wide = value.size() == 16;
  if (!wide && value.size() != 8) [[unlikely]] return ValueText::Malformed;
  uint64_t high = 0, low = 0;
  for (uint32_t i = 0; i < 8; ++i) high = (high << 8) | value[i];
  for (uint32_t i = 8; i < value.size(); ++i) low = (low << 8) | value[i];
  const bool negative = high >> 63;
  // One bit of sign, five that hold the first digit and the start of the exponent, the rest of the exponent, then ten bits for every three digits.
  const uint32_t combination = (high >> 58) & 31, exponent_bits = wide ? 12 : 8, declets = wide ? 11 : 5;
  if (combination >= 0x1E) return written((!negative || combination == 0x1F || out->push_back('-')) && out->append(combination == 0x1F ? "NaN" : "Infinity"));
  const bool large = combination >= 0x18;
  const uint32_t leading = large ? 8 + (combination & 1) : combination & 7;
  const uint32_t exponent_high = large ? (combination >> 1) & 3 : combination >> 3;
  const uint32_t biased = (exponent_high << exponent_bits) | (static_cast<uint32_t>(high >> (58 - exponent_bits)) & ((1u << exponent_bits) - 1));
  const int32_t exponent = static_cast<int32_t>(biased) - (wide ? 6176 : 398);

  char digits[34];
  uint32_t count = 0;
  digits[count++] = static_cast<char>('0' + leading);
  for (uint32_t i = declets; i > 0; --i) {
    const uint32_t shift = 10 * (i - 1);
    const uint64_t source = !wide ? high >> shift : shift >= 64 ? high >> (shift - 64) : shift > 54 ? (low >> shift) | (high << (64 - shift)) : low >> shift;
    const uint32_t three = unpack_declet(source & 0x3FF);
    digits[count++] = static_cast<char>('0' + three / 100);
    digits[count++] = static_cast<char>('0' + three / 10 % 10);
    digits[count++] = static_cast<char>('0' + three % 10);
  }
  StringView number(digits, count);
  while (number.size() > 1 && number[0] == '0') number = number.substr(1);
  const int32_t adjusted = exponent + static_cast<int32_t>(number.size()) - 1;   // the exponent with one digit before the point
  bool fits = !negative || out->push_back('-');
  if (exponent <= 0 && adjusted >= -6) {
    const uint32_t scale = static_cast<uint32_t>(-exponent);
    return fits ? append_scaled(out, false, number, scale) : ValueText::OutOfMemory;
  }
  fits = fits && out->push_back(number[0]) && (number.size() == 1 || (out->push_back('.') && out->append(number.substr(1))));
  return written(fits && out->push_back('E') && out->push_back(adjusted < 0 ? '-' : '+') && out->append_uint(static_cast<uint64_t>(adjusted < 0 ? -adjusted : adjusted)));
}

uint64_t double_from_hex_float(uint64_t bits) {
  // 0.fraction * 16 ^ (characteristic - 64), with 56 bits of fraction.
  const uint64_t sign = bits & (uint64_t{1} << 63), fraction = bits & ((uint64_t{1} << 56) - 1);
  if (fraction == 0) return sign;
  const uint32_t zeros = static_cast<uint32_t>(__builtin_clzll(fraction));   // at least 8
  const uint64_t normal = fraction << zeros;                                 // the first bit is bit 63
  int32_t exponent = (static_cast<int32_t>((bits >> 56) & 0x7F) - 64) * 4 - 1 - static_cast<int32_t>(zeros - 8);
  uint64_t mantissa = normal >> 11;                                          // 53 bits
  const uint64_t rest = normal & 0x7FF;
  mantissa += rest > 0x400 || (rest == 0x400 && (mantissa & 1));
  if (mantissa >> 53) mantissa >>= 1, ++exponent;
  return sign | (static_cast<uint64_t>(exponent + 1023) << 52) | (mantissa & ((uint64_t{1} << 52) - 1));   // (16 ^ 63 is far inside of what a double can be)
}

uint64_t double_from_quad(uint64_t high, uint64_t low) {
  const uint64_t sign = high & (uint64_t{1} << 63), fraction = high & ((uint64_t{1} << 48) - 1);
  const int32_t biased = static_cast<int32_t>((high >> 48) & 0x7FFF), exponent = biased - 16383 + 1023;
  const uint64_t infinity = uint64_t{0x7FF} << 52;
  if (biased == 0x7FFF) return sign | infinity | (fraction || low ? uint64_t{1} << 51 : 0);
  if (exponent <= -52) return sign;                // (too small for a double)
  if (exponent >= 0x7FF) return sign | infinity;
  uint64_t mantissa = (uint64_t{1} << 52) | (fraction << 4) | (low >> 60);
  uint64_t rest = low << 4;
  if (exponent <= 0) {                             // one of the smallest numbers: fewer bits
    const uint32_t shift = static_cast<uint32_t>(1 - exponent);
    rest = (mantissa << (64 - shift)) | (rest != 0);
    mantissa >>= shift;
  }
  mantissa += rest > (uint64_t{1} << 63) || (rest == uint64_t{1} << 63 && (mantissa & 1));
  return sign | (exponent <= 0 ? mantissa : (static_cast<uint64_t>(exponent - 1) << 52) + mantissa);   // (a carry goes on into the exponent, as it should)
}

}  // namespace database::db2
