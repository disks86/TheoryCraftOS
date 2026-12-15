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
#include "Database/Oracle/OracleValues.hpp"
#include "Database/Oracle/OracleProtocol.hpp"
#include "Database/SqlServer/TdsText.hpp"
#include "Database/SqlServer/TdsTypes.hpp"
#include "Dom/LegacyEncodings.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Utf16.hpp"

namespace database::oracle {

namespace {

constexpr char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr int32_t kPlainDigits = 40;   // so many digits are written out before or behind the point

// `v` with zeros in front up to `width` digits.
bool append_padded(String* out, uint64_t v, uint32_t width) {
  char digits[20];
  uint32_t n = 0;
  do digits[n++] = static_cast<char>('0' + v % 10);
  while ((v /= 10) && n < sizeof(digits));
  for (uint32_t i = n; i < width; ++i)
    if (!out->push_back('0')) [[unlikely]] return false;
  while (n)
    if (!out->push_back(digits[--n])) [[unlikely]] return false;
  return true;
}

// ".123456" of a number of nanoseconds.
bool append_fraction(String* out, uint32_t nanoseconds, int32_t digits) {
  if (digits == kAsNeeded) {
    digits = nanoseconds ? 9 : 0;
    for (uint32_t v = nanoseconds; v && v % 10 == 0; v /= 10) --digits;
  }
  if (digits <= 0) return true;
  for (int32_t i = digits; i < 9; ++i) nanoseconds /= 10;
  return out->push_back('.') && append_padded(out, nanoseconds, static_cast<uint32_t>(digits));
}

// (Oracle counts by the Julian calendar up to October 1582)
int32_t days_in_month(int32_t year, int32_t month) {
  static constexpr int8_t kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = year % 4 == 0 && (year <= 1582 || year % 100 != 0 || year % 400 == 0);
  return kDays[month - 1] + (month == 2 && leap);
}

bool append_base64(String* out, uint32_t v, uint32_t characters) {
  for (uint32_t i = characters; i > 0; --i)
    if (!out->push_back(kBase64[(v >> (6 * (i - 1))) & 63])) [[unlikely]] return false;
  return true;
}

// The encoding behind a character set's number. False for those that nothing here can read.
bool encoding_of(uint16_t set, dom::Encoding* out) {
  struct Known {
    uint16_t set;
    dom::Encoding encoding;
  };
  using E = dom::Encoding;
  static constexpr Known kKnown[] = {
      {31, E::Windows1252}, {178, E::Windows1252}, {39, E::Windows1254}, {177, E::Windows1254}, {32, E::Iso8859_2}, {33, E::Iso8859_3}, {34, E::Iso8859_4}, {35, E::Iso8859_5},
      {36, E::Iso8859_6}, {37, E::Iso8859_7}, {38, E::Iso8859_8}, {40, E::Iso8859_10}, {41, E::Windows874}, {45, E::Windows1258}, {46, E::Iso8859_15}, {47, E::Iso8859_13}, {48, E::Iso8859_14},
      {152, E::Ibm866}, {170, E::Windows1250}, {171, E::Windows1251}, {174, E::Windows1253}, {175, E::Windows1255}, {179, E::Windows1257}, {560, E::Windows1256}, {830, E::EucJp},
      {832, E::ShiftJis}, {837, E::EucJp}, {838, E::ShiftJis}, {840, E::EucKr}, {846, E::EucKr}, {852, E::Gbk}, {854, E::Gb18030}, {865, E::Big5}, {867, E::Big5}, {868, E::Big5},
      {charset::kUtf8Old, E::Utf8}, {charset::kUtf8, E::Utf8}};
  for (const Known& k : kKnown)
    if (k.set == set) {
      *out = k.encoding;
      return true;
    }
  return false;
}

}  // namespace

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Numbers

// The first byte is the sign and the power of 100 of the first digit, the others are digits in base 100, plus 1. For a negative number the first byte is inverted and
// the digits are taken from 101, with a 102 behind them when there is room.
Decoded append_number(String* out, ConstByteView raw) {
  if (raw.empty() || raw.size() > kMaxNumber) [[unlikely]] return Decoded::Malformed;
  const uint8_t first = raw[0];
  if (raw.size() == 1) {
    if (first == 0x80) return decoded(out->push_back('0'));
    return first == 0 ? decoded(out->append("-Infinity")) : Decoded::Malformed;
  }
  const bool positive = first & 0x80;
  if (first == 0xFF && raw.size() == 2 && raw[1] == 101) return decoded(out->append("Infinity"));
  ConstByteView mantissa = raw.subview(1);
  if (!positive && mantissa.back() == 102) mantissa = mantissa.first(mantissa.size() - 1);
  char digits[2 * kMaxNumber];
  uint32_t count = 0;
  for (const uint8_t b : mantissa) {
    const uint32_t pair = positive ? uint32_t{b} - 1 : 101u - b;
    if (pair > 99) [[unlikely]] return Decoded::Malformed;
    digits[count++] = static_cast<char>('0' + pair / 10);
    digits[count++] = static_cast<char>('0' + pair % 10);
  }
  if (count == 0) [[unlikely]] return Decoded::Malformed;
  int32_t point = (static_cast<int32_t>(positive ? first : static_cast<uint8_t>(~first)) - 192) * 2;   // how many digits are before the decimal point
  uint32_t start = 0;
  while (start < count && digits[start] == '0') ++start, --point;
  while (count > start && digits[count - 1] == '0') --count;
  const StringView text(digits + start, count - start);
  if (text.empty()) return decoded(out->push_back('0'));
  if (!positive && !out->push_back('-')) [[unlikely]] return Decoded::OutOfMemory;
  const int32_t size = static_cast<int32_t>(text.size());
  if (point > kPlainDigits || point < -kPlainDigits) {
    const int32_t exponent = point - 1;
    return decoded(out->push_back(text[0]) && (size == 1 || (out->push_back('.') && out->append(text.substr(1)))) && out->append(exponent < 0 ? "E-" : "E+") &&
                   append_padded(out, static_cast<uint64_t>(exponent < 0 ? -exponent : exponent), 2));
  }
  bool fits = true;
  if (point <= 0) {
    fits = out->append("0.");
    for (int32_t i = point; i < 0 && fits; ++i) fits = out->push_back('0');
    return decoded(fits && out->append(text));
  }
  if (point < size) return decoded(out->append(text.first(static_cast<uint64_t>(point))) && out->push_back('.') && out->append(text.substr(static_cast<uint64_t>(point))));
  fits = out->append(text);
  for (int32_t i = size; i < point && fits; ++i) fits = out->push_back('0');
  return decoded(fits);
}

bool append_oracle_number(ByteBuffer* out, int64_t v) {
  if (v == 0) return out->put8(0x80);
  const bool negative = v < 0;
  uint64_t left = negative ? 0 - static_cast<uint64_t>(v) : static_cast<uint64_t>(v);
  uint8_t pairs[10];
  uint32_t count = 0;
  while (left) {
    pairs[count++] = static_cast<uint8_t>(left % 100);
    left /= 100;
  }
  uint32_t last = 0;   // (zeros at the end are not stored)
  while (pairs[last] == 0) ++last;
  const uint8_t exponent = static_cast<uint8_t>(192 + count);
  if (!out->put8(negative ? static_cast<uint8_t>(~exponent) : exponent)) [[unlikely]] return false;
  for (uint32_t i = count; i > last; --i)
    if (!out->put8(static_cast<uint8_t>(negative ? 101 - pairs[i - 1] : pairs[i - 1] + 1))) [[unlikely]] return false;
  return !negative || out->put8(102);   // (an int64 has at most ten pairs, so there is always room)
}

bool append_oracle_double(ByteBuffer* out, double v) {
  uint64_t bits = __builtin_bit_cast(uint64_t, v);
  bits = bits >> 63 ? ~bits : bits | uint64_t{1} << 63;
  for (uint32_t i = 8; i > 0; --i)
    if (!out->put8(static_cast<uint8_t>(bits >> (8 * (i - 1))))) [[unlikely]] return false;
  return true;
}

bool read_binary_float(ConstByteView raw, uint64_t* bits) {
  if (raw.size() != 4 && raw.size() != 8) [[unlikely]] return false;
  uint64_t v = 0;
  for (const uint8_t b : raw) v = v << 8 | b;
  const uint32_t top = static_cast<uint32_t>(raw.size()) * 8 - 1;
  v = v >> top ? v ^ uint64_t{1} << top : ~v;
  *bits = raw.size() == 4 ? v & 0xFFFFFFFF : v;
  return true;
}

Decoded append_binary_float(String* out, ConstByteView raw) {
  uint64_t bits;
  if (!read_binary_float(raw, &bits)) [[unlikely]] return Decoded::Malformed;
  return decoded(sqlserver::append_shortest(out, bits, raw.size() == 4));
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Dates

Decoded append_date(String* out, ConstByteView raw, bool with_fraction, int32_t digits, bool local) {
  if (raw.size() != 7 && raw.size() != 11 && raw.size() != 13) [[unlikely]] return Decoded::Malformed;
  int32_t year = (static_cast<int32_t>(raw[0]) - 100) * 100 + static_cast<int32_t>(raw[1]) - 100;
  int32_t month = raw[2], day = raw[3], hour = static_cast<int32_t>(raw[4]) - 1, minute = static_cast<int32_t>(raw[5]) - 1;
  const int32_t second = static_cast<int32_t>(raw[6]) - 1;
  if (month < 1 || month > 12 || day < 1 || day > 31 || hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59) [[unlikely]] return Decoded::Malformed;
  uint32_t nanoseconds = 0;
  if (raw.size() >= 11) {
    ByteReader in(raw.subview(7));
    nanoseconds = in.be32();
    if (nanoseconds > 999999999) [[unlikely]] return Decoded::Malformed;
  }
  int32_t offset = 0;   // in minutes
  const bool zone = raw.size() == 13 || local;
  if (raw.size() == 13 && (raw[11] & 0x80) == 0 && raw[11] != 0) {   // (with that bit it is the number of a region; the time is in UTC in any case)
    offset = (static_cast<int32_t>(raw[11]) - 20) * 60 + static_cast<int32_t>(raw[12]) - 60;
    if (offset < -15 * 60 - 59 || offset > 15 * 60 + 59) [[unlikely]] return Decoded::Malformed;
    int32_t minutes = hour * 60 + minute + offset;
    if (minutes < 0) {
      minutes += 24 * 60;
      if (--day == 0) {
        if (--month == 0) month = 12, --year;
        day = days_in_month(year, month);
      }
    } else if (minutes >= 24 * 60) {
      minutes -= 24 * 60;
      if (++day > days_in_month(year, month)) {
        day = 1;
        if (++month == 13) month = 1, ++year;
      }
    }
    hour = minutes / 60;
    minute = minutes % 60;
  }
  if (year < 0 && !out->push_back('-')) [[unlikely]] return Decoded::OutOfMemory;
  const auto put = [&](int32_t v, uint32_t width, char behind) { return append_padded(out, static_cast<uint64_t>(v), width) && (behind == '\0' || out->push_back(behind)); };
  if (!put(year < 0 ? -year : year, 4, '-') || !put(month, 2, '-') || !put(day, 2, ' ') || !put(hour, 2, ':') || !put(minute, 2, ':') || !put(second, 2, '\0')) [[unlikely]]
    return Decoded::OutOfMemory;
  if (with_fraction && !append_fraction(out, nanoseconds, digits)) [[unlikely]] return Decoded::OutOfMemory;
  if (!zone) return Decoded::Ok;
  const int32_t size = offset < 0 ? -offset : offset;
  return decoded(out->append(offset < 0 ? " -" : " +") && put(size / 60, 2, ':') && put(size % 60, 2, '\0'));
}

Decoded append_interval_days(String* out, ConstByteView raw, int32_t digits) {
  if (raw.size() != 11) [[unlikely]] return Decoded::Malformed;
  ByteReader in(raw);
  const int64_t days = int64_t{in.be32()} - 0x80000000ll, hours = int64_t{in.u8()} - 60, minutes = int64_t{in.u8()} - 60, seconds = int64_t{in.u8()} - 60, nanoseconds = int64_t{in.be32()} - 0x80000000ll;
  const bool negative = days < 0 || hours < 0 || minutes < 0 || seconds < 0 || nanoseconds < 0;
  const auto size = [](int64_t v) { return static_cast<uint64_t>(v < 0 ? -v : v); };
  if (size(hours) > 23 || size(minutes) > 59 || size(seconds) > 59 || size(nanoseconds) > 999999999) [[unlikely]] return Decoded::Malformed;
  return decoded((!negative || out->push_back('-')) && out->append_uint(size(days)) && out->push_back(' ') && append_padded(out, size(hours), 2) && out->push_back(':') &&
                 append_padded(out, size(minutes), 2) && out->push_back(':') && append_padded(out, size(seconds), 2) && append_fraction(out, static_cast<uint32_t>(size(nanoseconds)), digits));
}

Decoded append_interval_years(String* out, ConstByteView raw) {
  if (raw.size() != 5) [[unlikely]] return Decoded::Malformed;
  ByteReader in(raw);
  const int64_t years = int64_t{in.be32()} - 0x80000000ll, months = int64_t{in.u8()} - 60;
  if (months < -11 || months > 11) [[unlikely]] return Decoded::Malformed;
  const bool negative = years < 0 || months < 0;
  return decoded((!negative || out->push_back('-')) && out->append_uint(static_cast<uint64_t>(years < 0 ? -years : years)) && out->push_back('-') &&
                 append_padded(out, static_cast<uint64_t>(months < 0 ? -months : months), 2));
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Bytes and rows

bool append_hex(String* out, ConstByteView raw) {
  constexpr char kDigits[] = "0123456789abcdef";
  if (raw.size() > (~uint64_t{0} - out->size()) / 4 || !out->reserve(out->size() + raw.size() * 2)) [[unlikely]] return false;
  for (const uint8_t b : raw) {
    const char pair[2] = {kDigits[b >> 4], kDigits[b & 15]};
    if (!out->append(StringView(pair, 2))) [[unlikely]] return false;
  }
  return true;
}

bool append_rowid(String* out, const Rowid& r) { return append_base64(out, r.object, 6) && append_base64(out, r.file, 3) && append_base64(out, r.block, 6) && append_base64(out, r.slot, 3); }

Decoded append_universal_rowid(String* out, ConstByteView raw) {
  if (raw.empty()) [[unlikely]] return Decoded::Malformed;
  ByteReader in(raw);
  if (in.u8() == 1) {
    Rowid r;
    r.object = in.be32();
    r.file = in.be16();
    r.block = in.be32();
    r.slot = in.be16();
    return in.ok() ? decoded(append_rowid(out, r)) : Decoded::Malformed;
  }
  if (!out->push_back('*')) [[unlikely]] return Decoded::OutOfMemory;
  for (ConstByteView left = in.rest(); !left.empty();) {
    const uint64_t n = left.size() < 3 ? left.size() : 3;
    uint32_t v = 0;
    for (uint64_t i = 0; i < 3; ++i) v = v << 8 | (i < n ? left[i] : 0u);
    for (uint64_t i = 0; i <= n; ++i)
      if (!out->push_back(kBase64[(v >> (18 - 6 * i)) & 63])) [[unlikely]] return Decoded::OutOfMemory;
    left = left.subview(n);
  }
  return Decoded::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Text

bool append_utf8_from_utf16be(String* out, ConstByteView raw) {
  // (turned around in pieces; a pair of surrogates is not split)
  uint8_t piece[512];
  while (raw.size() >= 2) {
    uint64_t n = raw.size() < sizeof(piece) ? raw.size() & ~uint64_t{1} : sizeof(piece);
    if (n < (raw.size() & ~uint64_t{1}) && (raw[n - 2] & 0xFC) == 0xD8) n -= 2;
    for (uint64_t i = 0; i < n; i += 2) {
      piece[i] = raw[i + 1];
      piece[i + 1] = raw[i];
    }
    if (!util::append_utf8_from_utf16le(out, ConstByteView(piece, n))) [[unlikely]] return false;
    raw = raw.subview(n);
  }
  return true;
}

bool append_utf8_from_utf16le(String* out, ConstByteView raw) { return util::append_utf8_from_utf16le(out, raw); }

bool append_utf16be(ByteBuffer* out, StringView text) {
  const uint64_t before = out->size();
  if (!util::append_utf16le(out, text)) [[unlikely]] return false;
  const ByteView written = out->writable_view().subview(before);
  for (uint64_t i = 0; i + 1 < written.size(); i += 2) {
    const uint8_t low = written[i];
    written[i] = written[i + 1];
    written[i + 1] = low;
  }
  return true;
}

bool append_text(String* out, uint16_t set, ConstByteView raw) {
  if (set == charset::kUtf16) return append_utf8_from_utf16be(out, raw);
  if (set == 4 || set == 10) return sqlserver::append_code_page_text(out, set == 4 ? 437 : 850, raw);
  const StringView text(raw);
  if ((set == charset::kUtf8 || set == 0) && sqlserver::valid_utf8(text)) return out->append(text);
  uint8_t high = 0;
  for (const uint8_t b : raw) high |= b;
  if (high < 0x80) return out->append(text);   // (every set a database can have on these machines has ASCII where ASCII is)
  if (raw.size() > (~uint64_t{0} - out->size()) / 4 || !out->reserve(out->size() + raw.size() * 3)) [[unlikely]] return false;   // no byte becomes more than three
  if (set == charset::kUtf8Old) {   // two surrogates of three bytes each where UTF-8 has four
    for (uint64_t i = 0; i < raw.size();) {
      const auto unit = [&](uint64_t at, uint32_t* v) {
        if (raw.size() - at < 3 || raw[at] != 0xED || (raw[at + 1] & 0xE0) != 0xA0 || (raw[at + 2] & 0xC0) != 0x80) return false;
        *v = 0xD000u | (raw[at + 1] & 0x3Fu) << 6 | (raw[at + 2] & 0x3Fu);
        return true;
      };
      uint32_t lead, trail;
      if (unit(i, &lead) && lead < 0xDC00 && raw.size() - i >= 6 && unit(i + 3, &trail) && trail >= 0xDC00) {
        const uint32_t c = 0x10000 + ((lead - 0xD800) << 10) + (trail - 0xDC00);
        const char four[4] = {static_cast<char>(0xF0 | c >> 18), static_cast<char>(0x80 | (c >> 12 & 0x3F)), static_cast<char>(0x80 | (c >> 6 & 0x3F)), static_cast<char>(0x80 | (c & 0x3F))};
        if (!out->append(StringView(four, 4))) [[unlikely]] return false;
        i += 6;
        continue;
      }
      uint64_t end = i + 1;
      while (end < raw.size() && raw[end] != 0xED) ++end;
      dom::DecoderState state;
      (void)dom::decode_legacy(dom::Encoding::Utf8, &state, raw.subview(i, end - i), true, false, out);   // (there is room, and bad bytes are replaced: it cannot fail)
      i = end;
    }
    return true;
  }
  dom::Encoding encoding;
  if (set == 0) set = charset::kUtf8;
  if (encoding_of(set, &encoding)) {
    dom::DecoderState state;
    (void)dom::decode_legacy(encoding, &state, raw, true, false, out);
    return true;
  }
  for (const uint8_t b : raw) {
    const char c = static_cast<char>(b);
    if (!out->append(b < 0x80 ? StringView(&c, 1) : StringView("\xEF\xBF\xBD"))) [[unlikely]] return false;
  }
  return true;
}

}  // namespace database::oracle
