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

#include "Database/Sqlite/Format.hpp"
#include "Database/Sqlite/Common.hpp"
#include "Database/Sqlite/Numeric.hpp"

namespace database::sqlite {

namespace {
constexpr int32_t kMostDigits = 100000000;

bool repeat(String* out, char c, int64_t count) {
  if (count <= 0) return true;
  if (!out->reserve(out->size() + static_cast<uint64_t>(count))) [[unlikely]] return false;
  for (int64_t i = 0; i < count; ++i)
    if (!out->push_back(c)) [[unlikely]] return false;
  return true;
}

// Puts `text` in a field of the width asked for, which counts `characters`.
bool append_padded(String* out, StringView text, int64_t characters, const FormatSpec& spec) {
  const int64_t pad = int64_t{spec.width} - characters;
  return (spec.left || repeat(out, ' ', pad)) && out->append(text) && (!spec.left || repeat(out, ' ', pad));
}

bool is_continuation(char c) { return (static_cast<uint8_t>(c) & 0xC0) == 0x80; }
}  // namespace

bool append_formatted_real(String* out, double r, const FormatSpec& spec) {
  int32_t precision = spec.precision < 0 ? 6 : spec.precision > kMostDigits ? kMostDigits : spec.precision;
  char type = lower(spec.type);
  if (type == 'g' && precision == 0) precision = 1;
  Decimal d;
  decompose(r, type == 'f' ? -precision : type == 'g' ? precision : precision + 1, spec.more_digits ? 26 : 16, &d);
  if (d.nan) return append_padded(out, spec.zero_pad ? "null" : "NaN", spec.zero_pad ? 4 : 3, spec);
  if (d.infinite) {
    if (spec.zero_pad) {
      d.digits[0] = '9';
      d.count = 1;
      d.point = 1000;
    } else {
      String text(out->allocator());
      if ((d.negative && !text.push_back('-')) || (!d.negative && spec.sign && !text.push_back(spec.sign)) || !text.append("Inf")) [[unlikely]] return false;
      return append_padded(out, text.view(), static_cast<int64_t>(text.size()), spec);
    }
  }
  const char prefix = d.negative ? '-' : spec.sign;
  bool strip_zeros = spec.more_digits;
  const int32_t exponent = d.point - 1;
  if (type == 'g') {
    --precision;
    strip_zeros = !spec.alternate;
    if (exponent < -4 || exponent > precision) type = 'e';
    else {
      precision -= exponent;
      type = 'f';
    }
  }
  String text(out->allocator());
  int32_t e = type == 'e' ? 0 : d.point - 1;
  const bool point = precision > 0 || spec.alternate || spec.more_digits;
  if (!text.reserve(static_cast<uint64_t>((e > 0 ? int64_t{e} + e / 3 : 0) + precision + 16))) [[unlikely]] return false;
  if (prefix && !text.push_back(prefix)) [[unlikely]] return false;
  int32_t j = 0;
  const auto digit = [&] { return j < d.count ? d.digits[j++] : '0'; };
  if (e < 0) {
    if (!text.push_back('0')) [[unlikely]] return false;
  } else {
    for (; e >= 0; --e) {
      if (!text.push_back(digit())) [[unlikely]] return false;
      if (spec.thousands && e % 3 == 0 && e > 1 && !text.push_back(',')) [[unlikely]] return false;
    }
  }
  if (point && !text.push_back('.')) [[unlikely]] return false;
  for (++e; e < 0 && precision > 0; --precision, ++e)
    if (!text.push_back('0')) [[unlikely]] return false;
  for (; precision > 0; --precision)
    if (!text.push_back(digit())) [[unlikely]] return false;
  if (strip_zeros && point) {
    uint64_t n = text.size();
    while (n && text[n - 1] == '0') --n;
    if (n && text[n - 1] == '.') n = spec.more_digits ? n + 1 : n - 1;
    if (n > text.size()) {
      if (!text.push_back('0')) [[unlikely]] return false;
    } else {
      text.truncate(n);
    }
  }
  if (type == 'e') {
    int32_t x = d.point - 1;
    if (!text.push_back(spec.type == 'E' || spec.type == 'G' ? 'E' : 'e') || !text.push_back(x < 0 ? '-' : '+')) [[unlikely]] return false;
    if (x < 0) x = -x;
    if (x >= 100) {
      if (!text.push_back(static_cast<char>('0' + x / 100))) [[unlikely]] return false;
      x %= 100;
    }
    if (!text.push_back(static_cast<char>('0' + x / 10)) || !text.push_back(static_cast<char>('0' + x % 10))) [[unlikely]] return false;
  }
  const int64_t length = static_cast<int64_t>(text.size());
  if (spec.zero_pad && !spec.left && length < spec.width) {
    const uint64_t at = prefix ? 1 : 0;
    return out->append(text.view().first(at)) && repeat(out, '0', spec.width - length) && out->append(text.view().without_prefix(at));
  }
  return append_padded(out, text.view(), length, spec);
}

bool append_formatted_integer(String* out, int64_t value, const FormatSpec& spec) {
  const bool is_signed = spec.type == 'd' || spec.type == 'i';
  const bool negative = is_signed && value < 0;
  uint64_t v = negative ? 0 - static_cast<uint64_t>(value) : static_cast<uint64_t>(value);
  const bool zero = v == 0;
  const char prefix = !is_signed ? 0 : negative ? '-' : spec.sign;
  const uint32_t base = spec.type == 'x' || spec.type == 'X' || spec.type == 'p' ? 16 : spec.type == 'o' ? 8 : 10;
  const char* alphabet = spec.type == 'X' || spec.type == 'p' ? "0123456789ABCDEF" : "0123456789abcdef";
  char reversed[24];
  int32_t n = 0;
  do reversed[n++] = alphabet[v % base]; while (v /= base);
  int32_t precision = spec.precision;
  if (precision > kMostDigits) precision = kMostDigits;
  if (spec.zero_pad && precision < spec.width - (prefix != 0)) precision = spec.width - (prefix != 0);
  String digits(out->allocator());
  const int32_t total = precision > n ? precision : n;
  for (int32_t i = total; i-- > 0;) {
    if (!digits.push_back(i < n ? reversed[i] : '0')) [[unlikely]] return false;
    if (spec.thousands && base == 10 && i && i % 3 == 0 && !digits.push_back(',')) [[unlikely]] return false;
  }
  String text(out->allocator());
  if (prefix && !text.push_back(prefix)) [[unlikely]] return false;
  if (spec.alternate && !zero) {
    if (base == 16 && !text.append(spec.type == 'X' ? "0X" : "0x")) [[unlikely]] return false;
    if (base == 8 && !text.push_back('0')) [[unlikely]] return false;
  }
  if (!text.append(digits.view())) [[unlikely]] return false;
  return append_padded(out, text.view(), static_cast<int64_t>(text.size()), spec);
}

bool append_formatted_text(String* out, StringView text, bool null, const FormatSpec& spec) {
  const bool quoting = spec.type == 'q' || spec.type == 'Q' || spec.type == 'w';
  if (null) text = quoting ? (spec.type == 'Q' ? StringView("NULL") : StringView("(NULL)")) : StringView();
  // The precision is how many bytes to take, or characters with '!'.
  if (spec.precision >= 0) {
    uint64_t length = 0;
    if (spec.more_digits) {
      for (int32_t left = spec.precision; left > 0 && length < text.size(); --left) {
        ++length;
        while (length < text.size() && is_continuation(text[length])) ++length;
      }
    } else {
      length = static_cast<uint64_t>(spec.precision) < text.size() ? static_cast<uint64_t>(spec.precision) : text.size();
    }
    text = text.first(length);
  }
  String made(out->allocator());
  if (quoting) {
    const char quote = spec.type == 'w' ? '"' : '\'';
    const bool around = spec.type == 'Q' && !null;
    if (around && !made.push_back(quote)) [[unlikely]] return false;
    for (char c : text) {
      if (!made.push_back(c) || (c == quote && !made.push_back(c))) [[unlikely]] return false;
    }
    if (around && !made.push_back(quote)) [[unlikely]] return false;
    text = made.view();
  }
  int64_t characters = static_cast<int64_t>(text.size());
  if (spec.more_digits)
    for (char c : text) characters -= is_continuation(c);
  return append_padded(out, text, characters, spec);
}

}  // namespace database::sqlite
