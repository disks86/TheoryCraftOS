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

#include "Database/SqlServer/TdsTypes.hpp"
#include "Database/SqlServer/TdsProtocol.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Utf16.hpp"

namespace database::sqlserver {

namespace {

constexpr uint64_t kPlpNull = ~uint64_t{0};

bool read_collation(TdsChannel& in, TdsType* out) {
  Collation c;
  if (!in.read(ByteView(c.bytes))) [[unlikely]] return false;
  out->code_page = code_page_of(c);
  return true;
}

// Reads over a name with its length (in characters) in one byte, or in two.
bool skip_short_name(TdsChannel& in) { return in.skip(uint64_t{in.get8()} * 2); }
bool skip_long_name(TdsChannel& in) { return in.skip(uint64_t{in.get16()} * 2); }

uint64_t little_endian(ConstByteView bytes) {
  uint64_t v = 0;
  for (uint64_t i = 0; i < bytes.size() && i < 8; ++i) v |= uint64_t{bytes[i]} << (8 * i);
  return v;
}
int64_t signed_number(ConstByteView bytes) {
  const uint32_t unused = 64 - 8 * static_cast<uint32_t>(bytes.size());   // (1 to 8 bytes)
  return static_cast<int64_t>(little_endian(bytes) << unused) >> unused;
}

// `value` with at least `digits` digits.
bool append_padded(String* out, uint64_t value, uint32_t digits) {
  char text[20];
  for (uint32_t i = digits; i > 0; --i) {
    text[i - 1] = static_cast<char>('0' + value % 10);
    value /= 10;
  }
  return out->append(StringView(text, digits));
}

// `magnitude` / 10^scale.
bool append_scaled(String* out, uint64_t magnitude, uint32_t scale, bool negative) {
  uint64_t unit = 1;
  for (uint32_t i = 0; i < scale; ++i) unit *= 10;
  return (!negative || out->push_back('-')) && out->append_uint(magnitude / unit) && (scale == 0 || (out->push_back('.') && append_padded(out, magnitude % unit, scale)));
}

// A day counted from 0001-01-01 as yyyy-mm-dd. False if it is not in the years 1 to 9999.
constexpr int64_t kDays = 3652059;   // in those years
constexpr int64_t kDay1900 = 693595;
bool append_date(String* out, int64_t day) {
  // Counted in 400 years from March 1st of the year 0, so that the leap day is the last of its year.
  const uint32_t z = static_cast<uint32_t>(day) + 306;
  const uint32_t era = z / 146097, doe = z % 146097;
  const uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const uint32_t mp = (5 * doy + 2) / 153;
  const uint32_t month = mp < 10 ? mp + 3 : mp - 9;
  const uint32_t year = era * 400 + yoe + (month <= 2);
  return append_padded(out, year, 4) && out->push_back('-') && append_padded(out, month, 2) && out->push_back('-') && append_padded(out, doy - (153 * mp + 2) / 5 + 1, 2);
}

// Seconds of a day as hh:mm:ss, with `fraction` in `digits` digits behind it.
bool append_time(String* out, uint32_t seconds, uint64_t fraction, uint32_t digits) {
  return append_padded(out, seconds / 3600, 2) && out->push_back(':') && append_padded(out, seconds / 60 % 60, 2) && out->push_back(':') && append_padded(out, seconds % 60, 2) &&
         (digits == 0 || (out->push_back('.') && append_padded(out, fraction, digits)));
}

constexpr uint64_t kPowersOfTen[8] = {1, 10, 100, 1000, 10000, 100000, 1000000, 10000000};
uint32_t time_bytes(uint8_t scale) { return scale <= 2 ? 3 : scale <= 4 ? 4 : 5; }

ValueText written(bool fitted) { return fitted ? ValueText::Ok : ValueText::OutOfMemory; }

ValueText append_date_and_time(const TdsType& type, ConstByteView raw, String* out) {
  if (type.id == type::kDateTimeN) {
    if (raw.size() == 8) {   // datetime: days from 1900-01-01, and 1/300 seconds
      const int64_t day = signed_number(raw.first(4)) + kDay1900;
      const uint64_t ticks = little_endian(raw.subview(4));
      if (day < 0 || day >= kDays || ticks >= 25920000) [[unlikely]] return ValueText::Malformed;
      const uint64_t ms = (ticks * 10 + 1) / 3;
      return written(append_date(out, day) && out->push_back(' ') && append_time(out, static_cast<uint32_t>(ms / 1000), ms % 1000, 3));
    }
    if (raw.size() != 4) [[unlikely]] return ValueText::Malformed;
    const uint64_t minutes = little_endian(raw.subview(2));   // smalldatetime: days and minutes
    if (minutes >= 1440) [[unlikely]] return ValueText::Malformed;
    return written(append_date(out, static_cast<int64_t>(little_endian(raw.first(2))) + kDay1900) && out->push_back(' ') && append_time(out, static_cast<uint32_t>(minutes) * 60, 0, 0));
  }
  const bool has_time = type.id != type::kDate, has_date = type.id != type::kTime, has_offset = type.id == type::kDateTimeOffset;
  const uint32_t time_size = has_time ? time_bytes(type.scale) : 0;
  if (raw.size() != time_size + (has_date ? 3u : 0u) + (has_offset ? 2u : 0u)) [[unlikely]] return ValueText::Malformed;
  const uint64_t unit = kPowersOfTen[type.scale & 7];
  const uint64_t time = little_endian(raw.first(time_size));   // since midnight, in the smallest units that the type has
  int64_t day = static_cast<int64_t>(little_endian(raw.subview(time_size, has_date ? 3 : 0)));
  if (time >= 86400 * unit) [[unlikely]] return ValueText::Malformed;
  int64_t seconds = static_cast<int64_t>(time / unit);
  int64_t offset = 0;
  if (has_offset) {   // the time is that of Greenwich, and is shown as that of the place
    offset = signed_number(raw.subview(raw.size() - 2));
    if (offset < -840 || offset > 840) [[unlikely]] return ValueText::Malformed;
    seconds += offset * 60;
    const int64_t shift = seconds < 0 ? -1 : seconds >= 86400 ? 1 : 0;
    seconds -= shift * 86400;
    day += shift;
  }
  if (day < 0 || day >= kDays) [[unlikely]] return ValueText::Malformed;
  if (has_date && (!append_date(out, day) || (has_time && !out->push_back(' ')))) [[unlikely]] return ValueText::OutOfMemory;
  if (has_time && !append_time(out, static_cast<uint32_t>(seconds), time % unit, type.scale)) [[unlikely]] return ValueText::OutOfMemory;
  if (!has_offset) return ValueText::Ok;
  const uint64_t minutes = static_cast<uint64_t>(offset < 0 ? -offset : offset);
  return written(out->push_back(' ') && out->push_back(offset < 0 ? '-' : '+') && append_padded(out, minutes / 60, 2) && out->push_back(':') && append_padded(out, minutes % 60, 2));
}

// decimal: a byte that is 0 for negative numbers, then the digits without their point as a whole number of 32, 64, 96 or 128 bits.
ValueText append_decimal(ConstByteView raw, uint32_t scale, String* out) {
  if (raw.size() != 5 && raw.size() != 9 && raw.size() != 13 && raw.size() != 17) [[unlikely]] return ValueText::Malformed;
  uint32_t words[4] = {};
  const uint64_t count = raw.size() / 4;
  for (uint64_t i = 0; i < count; ++i) words[i] = static_cast<uint32_t>(little_endian(raw.subview(1 + 4 * i, 4)));
  char digits[40];   // (2^128 has 39)
  uint32_t n = 0;
  while (words[0] | words[1] | words[2] | words[3]) {
    uint64_t rest = 0;
    for (uint32_t i = 4; i > 0; --i) {
      const uint64_t v = (rest << 32) | words[i - 1];
      words[i - 1] = static_cast<uint32_t>(v / 10);
      rest = v % 10;
    }
    digits[n++] = static_cast<char>('0' + rest);
  }
  if (n && raw[0] == 0 && !out->push_back('-')) [[unlikely]] return ValueText::OutOfMemory;
  for (uint32_t i = n > scale + 1 ? n : scale + 1; i > 0; --i)
    if (!out->push_back(i <= n ? digits[i - 1] : '0') || (i == scale + 1 && scale && !out->push_back('.'))) [[unlikely]] return ValueText::OutOfMemory;
  return ValueText::Ok;
}

bool append_hex(String* out, ConstByteView bytes, const char* digits) {
  char text[128];
  while (!bytes.empty()) {
    const uint64_t n = bytes.size() < 64 ? bytes.size() : 64;
    for (uint64_t i = 0; i < n; ++i) {
      text[2 * i] = digits[bytes[i] >> 4];
      text[2 * i + 1] = digits[bytes[i] & 15];
    }
    if (!out->append(StringView(text, 2 * n))) [[unlikely]] return false;
    bytes = bytes.subview(n);
  }
  return true;
}
constexpr const char* kLowerHex = "0123456789abcdef";
constexpr const char* kUpperHex = "0123456789ABCDEF";

// The first eight bytes are a number of 32 and two of 16 bits, little endian; the rest is in the order it is written.
bool append_guid(String* out, ConstByteView raw) {
  static constexpr uint8_t kOrder[16] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
  char text[36];
  uint32_t at = 0;
  for (uint32_t i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) text[at++] = '-';
    const uint8_t b = raw[kOrder[i]];
    text[at++] = kUpperHex[b >> 4];
    text[at++] = kUpperHex[b & 15];
  }
  return out->append(StringView(text, 36));
}

// The type of the value in a sql_variant, from its type byte and properties.
bool variant_type(uint8_t id, ConstByteView properties, TdsType* out) {
  ByteReader in(properties);
  out->id = id;
  switch (id) {
    case type::kInt1: case type::kInt2: case type::kInt4: case type::kInt8: out->id = type::kIntN; break;
    case type::kBit: out->id = type::kBitN; break;
    case type::kReal: case type::kFloat: out->id = type::kFloatN; break;
    case type::kMoney: case type::kSmallMoney: out->id = type::kMoneyN; break;
    case type::kDateTime: case type::kSmallDateTime: out->id = type::kDateTimeN; break;
    case type::kGuid: case type::kDate: break;
    case type::kTime: case type::kDateTime2: case type::kDateTimeOffset:
      out->scale = in.u8();
      if (out->scale > 7) [[unlikely]] return false;
      break;
    case type::kDecimalN: case type::kNumericN: case type::kDecimal: case type::kNumeric:
      in.skip(1);   // precision
      out->scale = in.u8();
      if (out->scale > 38) [[unlikely]] return false;
      break;
    case type::kVarBinary: case type::kBinary: in.skip(2); break;
    case type::kVarChar: case type::kChar: case type::kNVarChar: case type::kNChar: {
      Collation c;
      in.read_into(ByteView(c.bytes));
      in.skip(2);
      out->code_page = code_page_of(c);
      break;
    }
    default: return false;
  }
  return in.ok() && in.at_end();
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
  if (biased == exponent_mask) return out->append(fraction ? "NaN" : negative ? "-Infinity" : "Infinity");   // (SQL Server has no such values, but old versions could be made to store them)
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

bool read_type(TdsChannel& in, uint32_t fallback, TdsType* out) {
  *out = TdsType();
  out->code_page = fallback;
  const uint8_t id = in.get8();
  out->id = id;
  const auto fixed = [&](uint8_t as, uint32_t size) {
    out->id = as;
    out->size = size;
  };
  switch (id) {
    case type::kNull: break;
    case type::kInt1: fixed(type::kIntN, 1); break;
    case type::kInt2: fixed(type::kIntN, 2); break;
    case type::kInt4: fixed(type::kIntN, 4); break;
    case type::kInt8: fixed(type::kIntN, 8); break;
    case type::kBit: fixed(type::kBitN, 1); break;
    case type::kReal: fixed(type::kFloatN, 4); break;
    case type::kFloat: fixed(type::kFloatN, 8); break;
    case type::kSmallMoney: fixed(type::kMoneyN, 4); break;
    case type::kMoney: fixed(type::kMoneyN, 8); break;
    case type::kSmallDateTime: fixed(type::kDateTimeN, 4); break;
    case type::kDateTime: fixed(type::kDateTimeN, 8); break;
    case type::kGuid: case type::kIntN: case type::kBitN: case type::kFloatN: case type::kMoneyN: case type::kDateTimeN: case type::kOldVarBinary: case type::kOldVarChar:
    case type::kOldBinary: case type::kOldChar:
      out->form = ValueForm::Byte;
      in.get8();   // the longest there can be
      break;
    case type::kDate: out->form = ValueForm::Byte; break;
    case type::kTime: case type::kDateTime2: case type::kDateTimeOffset:
      out->form = ValueForm::Byte;
      out->scale = in.get8();
      if (out->scale > 7) [[unlikely]] in.fail_protocol("a time with too many digits from the server");
      break;
    case type::kDecimal: case type::kNumeric: case type::kDecimalN: case type::kNumericN:
      out->form = ValueForm::Byte;
      in.get16();   // longest, precision
      out->scale = in.get8();
      if (out->scale > 38) [[unlikely]] in.fail_protocol("a number with too many digits from the server");
      break;
    case type::kVarBinary: case type::kBinary: case type::kVarChar: case type::kChar: case type::kNVarChar: case type::kNChar:
      out->form = in.get16() == 0xFFFF ? ValueForm::Chunks : ValueForm::Short;
      if (id != type::kVarBinary && id != type::kBinary && !read_collation(in, out)) [[unlikely]] return false;
      break;
    case type::kImage: case type::kText: case type::kNText:
      out->form = ValueForm::Pointer;
      in.get32();
      if (id != type::kImage && !read_collation(in, out)) [[unlikely]] return false;
      break;
    case type::kVariant:
      out->form = ValueForm::Long;
      in.get32();
      break;
    case type::kXml:
      out->form = ValueForm::Chunks;
      if (in.get8() && (!skip_short_name(in) || !skip_short_name(in) || !skip_long_name(in))) [[unlikely]] return false;   // a schema: database, owner, name
      break;
    case type::kUdt:
      out->form = ValueForm::Chunks;
      in.get16();
      if (!skip_short_name(in) || !skip_short_name(in) || !skip_short_name(in) || !skip_long_name(in)) [[unlikely]] return false;   // database, schema, type, assembly
      break;
    default: in.fail_protocol("the server sent a type of column that this driver does not know"); break;
  }
  return in.ok();
}

DbType db_type_of(const TdsType& type) {
  switch (type.id) {
    case type::kIntN: return DbType::Integer;
    case type::kBitN: return DbType::Boolean;
    case type::kFloatN: return DbType::Real;
    case type::kMoneyN: case type::kDecimal: case type::kNumeric: case type::kDecimalN: case type::kNumericN: return DbType::Decimal;
    case type::kDateTimeN: case type::kDateTime2: case type::kDateTimeOffset: return DbType::Timestamp;
    case type::kDate: return DbType::Date;
    case type::kTime: return DbType::Time;
    case type::kGuid: return DbType::Uuid;
    case type::kVarBinary: case type::kBinary: case type::kOldVarBinary: case type::kOldBinary: case type::kImage: case type::kUdt: return DbType::Bytes;
    case type::kVarChar: case type::kChar: case type::kNVarChar: case type::kNChar: case type::kOldVarChar: case type::kOldChar: case type::kText: case type::kNText: case type::kXml:
      return DbType::Text;
    default: return DbType::Unknown;   // sql_variant: each value has its own; NULL without a type
  }
}

namespace {

// Reads the length of a value that is not in chunks. False for NULL.
bool read_length(TdsChannel& in, const TdsType& type, uint64_t* length) {
  switch (type.form) {
    case ValueForm::Byte: return (*length = in.get8()) != 0;
    case ValueForm::Short: return (*length = in.get16()) != 0xFFFF;
    case ValueForm::Long: return (*length = in.get32()) != 0;
    case ValueForm::Pointer: {
      const uint32_t pointer = in.get8();
      if (pointer == 0 || !in.skip(uint64_t{pointer} + 8)) return false;
      return (*length = in.get32()) != 0xFFFFFFFFu;
    }
    default: return (*length = type.size) != 0;   // (only the type that has no values but NULL has none)
  }
}

// Reads a value (into `raw`, up to `limit`) or over it (`raw` is nullptr).
ValueRead take_value(TdsChannel& in, const TdsType& type, uint64_t limit, ByteBuffer* raw) {
  if (type.form != ValueForm::Chunks) {
    uint64_t length = 0;
    const bool has_value = read_length(in, type, &length);
    if (!in.ok()) [[unlikely]] return ValueRead::Failed;
    if (!has_value) return ValueRead::Null;
    const bool keep = raw && length <= limit;
    if (keep ? !in.append_to(raw, length) : !in.skip(length)) [[unlikely]] return ValueRead::Failed;
    return keep ? ValueRead::Value : ValueRead::TooLarge;
  }
  if (in.get64() == kPlpNull) return in.ok() ? ValueRead::Null : ValueRead::Failed;   // (any other total only repeats what the chunks say)
  bool keep = raw != nullptr;
  for (;;) {
    const uint64_t length = in.get32();
    if (!in.ok()) [[unlikely]] return ValueRead::Failed;
    if (length == 0) return keep ? ValueRead::Value : ValueRead::TooLarge;
    keep = keep && raw->size() <= limit && length <= limit - raw->size();
    if (keep ? !in.append_to(raw, length) : !in.skip(length)) [[unlikely]] return ValueRead::Failed;
  }
}

}  // namespace

ValueRead read_value(TdsChannel& in, const TdsType& type, uint64_t limit, ByteBuffer* raw) {
  raw->clear();
  return take_value(in, type, limit, raw);
}

bool skip_value(TdsChannel& in, const TdsType& type) { return take_value(in, type, 0, nullptr) != ValueRead::Failed; }

ValueText append_value(const TdsType& type, ConstByteView raw, String* out) {
  const uint64_t n = raw.size();
  switch (type.id) {
    case type::kIntN:
      if (n != 1 && n != 2 && n != 4 && n != 8) [[unlikely]] return ValueText::Malformed;
      return written(n == 1 ? out->append_uint(raw[0]) : out->append_int(signed_number(raw)));   // (tinyint has no sign)
    case type::kBitN:
      if (n != 1) [[unlikely]] return ValueText::Malformed;
      return written(out->push_back(raw[0] ? '1' : '0'));
    case type::kFloatN:
      if (n != 4 && n != 8) [[unlikely]] return ValueText::Malformed;
      return written(append_shortest(out, little_endian(raw), n == 4));
    case type::kMoneyN: {
      if (n != 4 && n != 8) [[unlikely]] return ValueText::Malformed;
      const int64_t v = n == 4 ? signed_number(raw) : static_cast<int64_t>((little_endian(raw.first(4)) << 32) | little_endian(raw.subview(4)));   // (the upper half comes first)
      return written(append_scaled(out, v < 0 ? 0 - static_cast<uint64_t>(v) : static_cast<uint64_t>(v), 4, v < 0));
    }
    case type::kDecimal: case type::kNumeric: case type::kDecimalN: case type::kNumericN: return append_decimal(raw, type.scale, out);
    case type::kDateTimeN: case type::kDate: case type::kTime: case type::kDateTime2: case type::kDateTimeOffset: return append_date_and_time(type, raw, out);
    case type::kGuid:
      if (n != 16) [[unlikely]] return ValueText::Malformed;
      return written(append_guid(out, raw));
    case type::kVarBinary: case type::kBinary: case type::kOldVarBinary: case type::kOldBinary: case type::kImage: case type::kUdt:
      return written(out->append("\\x") && append_hex(out, raw, kLowerHex));
    case type::kVarChar: case type::kChar: case type::kOldVarChar: case type::kOldChar: case type::kText: return written(append_code_page_text(out, type.code_page, raw));
    case type::kNVarChar: case type::kNChar: case type::kNText: case type::kXml: {
      if (n % 2) [[unlikely]] return ValueText::Malformed;
      const bool mark = type.id == type::kXml && n >= 2 && raw[0] == 0xFF && raw[1] == 0xFE;   // (xml may start with a byte order mark)
      return written(util::append_utf8_from_utf16le(out, raw.subview(mark ? 2 : 0)));
    }
    case type::kVariant: {
      TdsType inner;
      if (n < 2 || raw[1] > n - 2 || !variant_type(raw[0], raw.subview(2, raw[1]), &inner)) [[unlikely]] return ValueText::Malformed;
      const ConstByteView value = raw.subview(uint64_t{2} + raw[1]);
      if (inner.id == type::kVarBinary || inner.id == type::kBinary) return written(out->append("0x") && append_hex(out, value, kUpperHex));
      return append_value(inner, value, out);
    }
    default: return ValueText::Malformed;
  }
}

bool append_type_name(String* out, StringView name, int64_t max_length, int64_t precision, int64_t scale) {
  if (!out->append(name)) [[unlikely]] return false;
  const bool wide = name.equals("nvarchar") || name.equals("nchar");
  if (wide || name.equals("varchar") || name.equals("char") || name.equals("varbinary") || name.equals("binary")) {
    if (max_length < 0) return out->append("(max)");
    return out->push_back('(') && out->append_int(wide ? max_length / 2 : max_length) && out->push_back(')');
  }
  if (name.equals("decimal") || name.equals("numeric")) return out->push_back('(') && out->append_int(precision) && out->push_back(',') && out->append_int(scale) && out->push_back(')');
  if (name.equals("datetime2") || name.equals("datetimeoffset") || name.equals("time")) return out->push_back('(') && out->append_int(scale) && out->push_back(')');
  if (name.equals("vector") && max_length >= 8) return out->push_back('(') && out->append_int((max_length - 8) / 4) && out->push_back(')');   // (eight bytes, then four for each number)
  return true;
}

}  // namespace database::sqlserver
