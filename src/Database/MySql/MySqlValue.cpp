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

#include "Database/MySql/MySqlValue.hpp"

namespace database::mysql {

namespace {

bool is_string(FieldType type) {
  switch (type) {
    case FieldType::VarChar: case FieldType::Enum: case FieldType::Set: case FieldType::TinyBlob: case FieldType::MediumBlob: case FieldType::LongBlob:
    case FieldType::Blob: case FieldType::VarString: case FieldType::String:
      return true;
    default: return false;
  }
}

// --- Floating point numbers as decimal digits, exactly (Steele and White's free-format algorithm on big integers).

// A non-negative integer of up to 1280 bits: more than the largest and the smallest double need (2^1074 and 10^324 times a few bits).
class Big {
 public:
  static constexpr uint32_t kWords = 40;

  explicit Big(uint64_t v) {
    words_[0] = static_cast<uint32_t>(v);
    words_[1] = static_cast<uint32_t>(v >> 32);
    count_ = words_[1] ? 2 : 1;
  }
  void multiply(uint32_t by) {
    uint64_t carry = 0;
    for (uint32_t i = 0; i < count_; ++i) {
      carry += uint64_t{words_[i]} * by;
      words_[i] = static_cast<uint32_t>(carry);
      carry >>= 32;
    }
    if (carry && count_ < kWords) words_[count_++] = static_cast<uint32_t>(carry);
  }
  void multiply_power_of_ten(uint32_t n) {
    for (; n >= 9; n -= 9) multiply(1000000000u);
    for (; n; --n) multiply(10);
  }
  void shift_left(uint32_t bits) {
    for (; bits >= 31; bits -= 31) multiply(1u << 31);
    multiply(1u << bits);
  }
  // -1, 0, 1 for a + b compared with c.
  static int compare_sum(const Big& a, const Big& b, const Big& c) {
    Big sum = a;
    sum.add(b);
    return compare(sum, c);
  }
  static int compare(const Big& a, const Big& b) {
    for (uint32_t i = kWords; i-- > 0;)
      if (a.words_[i] != b.words_[i]) return a.words_[i] < b.words_[i] ? -1 : 1;
    return 0;
  }
  // Takes `other` off as often as it fits (fewer than ten times here) and says how often that was.
  uint32_t divide_small(const Big& other) {
    uint32_t times = 0;
    while (times < 10 && compare(*this, other) >= 0) {
      subtract(other);
      ++times;
    }
    return times;
  }

 private:
  void add(const Big& other) {
    uint64_t carry = 0;
    for (uint32_t i = 0; i < kWords; ++i) {
      carry += uint64_t{words_[i]} + other.words_[i];
      words_[i] = static_cast<uint32_t>(carry);
      carry >>= 32;
    }
    trim();
  }
  void subtract(const Big& other) {
    uint64_t borrow = 0;
    for (uint32_t i = 0; i < kWords; ++i) {
      const uint64_t d = uint64_t{words_[i]} - other.words_[i] - borrow;
      words_[i] = static_cast<uint32_t>(d);
      borrow = (d >> 32) & 1;
    }
    trim();
  }
  void trim() {
    count_ = kWords;
    while (count_ > 1 && words_[count_ - 1] == 0) --count_;
  }
  uint32_t words_[kWords] = {};
  uint32_t count_ = 1;
};

// 0.DIGITS * 10^point
struct Digits {
  char text[20];
  uint32_t count = 0;
  int32_t point = 0;
  StringView view() const { return StringView(text, count); }
};

constexpr int32_t kNoLimit = 1000;

// The shortest digits that identify `value` (positive and finite) among all doubles, cut off (and rounded) after `max_digits` digits or after `max_places`
// places behind the point, whichever comes first.
Digits to_digits(double value, int32_t max_digits, int32_t max_places) {
  const uint64_t bits = __builtin_bit_cast(uint64_t, value);
  const uint32_t biased = static_cast<uint32_t>(bits >> 52) & 0x7FF;
  const uint64_t fraction = bits & ((uint64_t{1} << 52) - 1);
  const uint64_t mantissa = biased ? fraction | (uint64_t{1} << 52) : fraction;
  const int32_t exponent = static_cast<int32_t>(biased ? biased : 1) - 1075;   // value = mantissa * 2^exponent
  const bool even = (mantissa & 1) == 0;
  const bool lower_is_closer = fraction == 0 && biased > 1;   // at a power of two the next smaller double is only half as far away

  // value = r / s; `low` and `high` (over s) are half the distances to the doubles next to it.
  Big r(mantissa), s(1), low(1), high(1);
  const uint32_t extra = lower_is_closer ? 2 : 1;
  if (exponent >= 0) {
    r.shift_left(static_cast<uint32_t>(exponent) + extra);
    s.shift_left(extra);
    low.shift_left(static_cast<uint32_t>(exponent));
    high.shift_left(static_cast<uint32_t>(exponent) + extra - 1);
  } else {
    r.shift_left(extra);
    s.shift_left(static_cast<uint32_t>(-exponent) + extra);
    high.shift_left(extra - 1);
  }
  // Scale with a power of ten so that r / s is in [0.1, 1): estimated from the position of the highest bit (log10(2) = 0.30103), then put right.
  const int32_t top_bit = 63 - __builtin_clzll(mantissa) + exponent;
  int32_t point = static_cast<int32_t>((int64_t{top_bit} * 30103) / 100000) - (top_bit < 0);
  if (point >= 0) {
    s.multiply_power_of_ten(static_cast<uint32_t>(point));
  } else {
    r.multiply_power_of_ten(static_cast<uint32_t>(-point));
    low.multiply_power_of_ten(static_cast<uint32_t>(-point));
    high.multiply_power_of_ten(static_cast<uint32_t>(-point));
  }
  while (Big::compare(r, s) >= 0) {
    s.multiply(10);
    ++point;
  }

  Digits out;
  out.point = point;
  int32_t wanted = max_places >= kNoLimit ? max_digits : point + max_places;
  wanted = wanted < max_digits ? wanted : max_digits;
  if (wanted < 0) return out;   // less than half of the last place: nothing is left
  bool up = false;
  if (wanted == 0) {
    up = Big::compare_sum(r, r, s) > 0;
  } else {
    for (;;) {
      r.multiply(10);
      low.multiply(10);
      high.multiply(10);
      const uint32_t digit = r.divide_small(s);
      out.text[out.count++] = static_cast<char>('0' + digit);
      const int below = Big::compare(r, low), above = Big::compare_sum(r, high, s);
      const bool can_stop_low = below < 0 || (even && below == 0), can_stop_high = above > 0 || (even && above == 0);
      const bool last = static_cast<int32_t>(out.count) >= wanted || out.count >= 17;
      if (!can_stop_low && !can_stop_high && !last) continue;
      const int half = Big::compare_sum(r, r, s);
      up = can_stop_low == can_stop_high ? half > 0 || (half == 0 && (digit & 1)) : can_stop_high;
      break;
    }
  }
  if (up) {
    while (out.count && out.text[out.count - 1] == '9') --out.count;
    if (out.count) {
      ++out.text[out.count - 1];
    } else {
      out.text[out.count++] = '1';
      ++out.point;
    }
  }
  while (out.count && out.text[out.count - 1] == '0') --out.count;
  return out;
}

bool append_repeated(String* out, char c, int64_t count) {
  for (; count > 0; --count)
    if (!out->push_back(c)) [[unlikely]] return false;
  return true;
}

// The digits without an exponent, with at least `places` places behind the point.
bool append_plain(String* out, const Digits& d, uint32_t places) {
  const int32_t count = static_cast<int32_t>(d.count);
  const int32_t whole = d.count == 0 || d.point < 0 ? 0 : d.point;
  const int32_t before = whole < count ? whole : count;
  if (whole == 0 ? !out->push_back('0') : !out->append(d.view().first(static_cast<uint64_t>(before))) || !append_repeated(out, '0', whole - before)) [[unlikely]] return false;
  const int32_t zeros = d.count && d.point < 0 ? -d.point : 0;
  const int32_t behind = count - before + zeros;
  if (behind == 0 && places == 0) return true;
  return out->push_back('.') && append_repeated(out, '0', zeros) && out->append(d.view().substr(static_cast<uint64_t>(before))) && append_repeated(out, '0', int64_t{places} - behind);
}

bool append_special(String* out, double value) { return out->append(value != value ? "nan" : value < 0 ? "-inf" : "inf"); }
bool is_finite(double value) { return value - value == 0; }

// --- Other types

constexpr char kHex[] = "0123456789abcdef";

bool append_hex(String* out, ConstByteView raw) {
  if (!out->reserve(out->size() + 2 + raw.size() * 2) || !out->append("\\x")) [[unlikely]] return false;
  for (const uint8_t b : raw) {
    const char pair[2] = {kHex[b >> 4], kHex[b & 15]};
    if (!out->append(StringView(pair, 2))) [[unlikely]] return false;
  }
  return true;
}

// Digits of `value`, at least `width` of them.
bool append_padded(String* out, uint64_t value, uint32_t width) {
  uint32_t digits = 1;
  for (uint64_t v = value; v >= 10; v /= 10) ++digits;
  return append_repeated(out, '0', int64_t{width} - digits) && out->append_uint(value);
}

// The fraction of a second: as many digits as the column has.
bool append_micros(String* out, uint32_t micros, uint32_t decimals) {
  const uint32_t digits = decimals > 0 && decimals <= 6 ? decimals : micros ? 6 : 0;
  if (digits == 0) return true;
  uint32_t value = micros % 1000000;
  for (uint32_t i = digits; i < 6; ++i) value /= 10;
  return out->push_back('.') && append_padded(out, value, digits);
}

bool append_clock(String* out, uint64_t hours, uint32_t minutes, uint32_t seconds) {
  return append_padded(out, hours, 2) && out->push_back(':') && append_padded(out, minutes, 2) && out->push_back(':') && append_padded(out, seconds, 2);
}

// DATE, DATETIME and TIMESTAMP: a length (0, 4, 7 or 11) and as many of the fields.
ValueStatus append_date(const ColumnFormat& column, PayloadReader* in, String* out) {
  const uint8_t size = in->get8();
  PayloadReader r(in->get_bytes(size));
  if (!in->ok() || (size != 0 && size != 4 && size != 7 && size != 11)) [[unlikely]] return ValueStatus::Malformed;
  uint32_t year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0, micros = 0;
  if (size >= 4) {
    year = r.get16();
    month = r.get8();
    day = r.get8();
  }
  if (size >= 7) {
    hour = r.get8();
    minute = r.get8();
    second = r.get8();
  }
  if (size >= 11) micros = r.get32();
  bool ok = append_padded(out, year, 4) && out->push_back('-') && append_padded(out, month, 2) && out->push_back('-') && append_padded(out, day, 2);
  if (column.type == FieldType::DateTime || column.type == FieldType::Timestamp)
    ok = ok && out->push_back(' ') && append_clock(out, hour, minute, second) && append_micros(out, micros, column.decimals);
  return ok ? ValueStatus::Ok : ValueStatus::OutOfMemory;
}

// TIME: a length (0, 8 or 12), the sign, days, hours, minutes, seconds and microseconds.
ValueStatus append_time(const ColumnFormat& column, PayloadReader* in, String* out) {
  const uint8_t size = in->get8();
  PayloadReader r(in->get_bytes(size));
  if (!in->ok() || (size != 0 && size != 8 && size != 12)) [[unlikely]] return ValueStatus::Malformed;
  bool negative = false;
  uint64_t hours = 0;
  uint32_t minutes = 0, seconds = 0, micros = 0;
  if (size) {
    negative = r.get8() != 0;
    hours = uint64_t{r.get32()} * 24;
    hours += r.get8();
    minutes = r.get8();
    seconds = r.get8();
    if (size == 12) micros = r.get32();
  }
  const bool ok = (!negative || out->push_back('-')) && append_clock(out, hours, minutes, seconds) && append_micros(out, micros, column.decimals);
  return ok ? ValueStatus::Ok : ValueStatus::OutOfMemory;
}

// A whole number of `bytes` bytes.
ValueStatus append_integer(const ColumnFormat& column, uint32_t bytes, PayloadReader* in, String* out) {
  const uint64_t raw = bytes == 1 ? in->get8() : bytes == 2 ? in->get16() : bytes == 4 ? in->get32() : in->get64();
  if (!in->ok()) [[unlikely]] return ValueStatus::Malformed;
  bool ok;
  if (column.type == FieldType::Year) {
    ok = append_padded(out, raw, 4);
  } else if (column.flags & kColumnZerofill) {   // (always unsigned; the text protocol fills up to the display width)
    ok = append_padded(out, raw, column.length < 255 ? column.length : 255);
  } else if (column.flags & kColumnUnsigned) {
    ok = out->append_uint(raw);
  } else {
    const uint32_t unused = 64 - bytes * 8;
    ok = out->append_int(static_cast<int64_t>(raw << unused) >> unused);
  }
  return ok ? ValueStatus::Ok : ValueStatus::OutOfMemory;
}

}  // namespace

bool append_real(String* out, double value, bool single) {
  if (!is_finite(value)) [[unlikely]] return append_special(out, value);
  if (__builtin_signbit(value) && !out->push_back('-')) [[unlikely]] return false;
  if (value == 0) return out->push_back('0');
  const Digits d = to_digits(__builtin_fabs(value), single ? 6 : 17, kNoLimit);
  if (d.point >= -14 && d.point <= 15) return append_plain(out, d, 0);
  const StringView digits = d.view();
  if (!out->append(digits.first(1)) || (digits.size() > 1 && (!out->push_back('.') || !out->append(digits.substr(1))))) [[unlikely]] return false;
  return out->push_back('e') && out->append_int(d.point - 1);
}

bool append_fixed(String* out, double value, uint32_t decimals) {
  if (!is_finite(value)) [[unlikely]] return append_special(out, value);
  if (__builtin_signbit(value) && !out->push_back('-')) [[unlikely]] return false;
  const uint32_t places = decimals < 30 ? decimals : 30;
  return append_plain(out, value == 0 ? Digits() : to_digits(__builtin_fabs(value), 17, static_cast<int32_t>(places)), places);
}

DbType db_type_for(const ColumnFormat& column) {
  switch (column.type) {
    case FieldType::Tiny: case FieldType::Short: case FieldType::Long: case FieldType::LongLong: case FieldType::Int24: case FieldType::Year: return DbType::Integer;
    case FieldType::Bit: return column.length == 1 ? DbType::Boolean : DbType::Integer;
    case FieldType::Float: case FieldType::Double: return DbType::Real;
    case FieldType::Decimal: case FieldType::NewDecimal: return DbType::Decimal;
    case FieldType::Date: case FieldType::NewDate: return DbType::Date;
    case FieldType::Time: return DbType::Time;
    case FieldType::DateTime: case FieldType::Timestamp: return DbType::Timestamp;
    case FieldType::Json: return DbType::Json;
    case FieldType::Geometry: case FieldType::Vector: return DbType::Bytes;
    default: break;
  }
  if (!is_string(column.type)) return DbType::Unknown;
  return column.charset == kBinaryCharset ? DbType::Bytes : DbType::Text;
}

bool text_value(const ColumnFormat& column, ConstByteView raw, String* scratch, StringView* out) {
  *out = StringView(raw);
  scratch->clear();
  if (column.type == FieldType::Bit && raw.size() <= 8) {   // the bits, highest byte first
    uint64_t value = 0;
    for (const uint8_t b : raw) value = (value << 8) | b;
    if (!scratch->append_uint(value)) [[unlikely]] return false;
    *out = scratch->view();
  } else if (db_type_for(column) == DbType::Bytes) {
    if (!append_hex(scratch, raw)) [[unlikely]] return false;
    *out = scratch->view();
  }
  return true;
}

ValueStatus binary_value(const ColumnFormat& column, PayloadReader* in, String* scratch, StringView* out) {
  scratch->clear();
  ValueStatus status;
  switch (column.type) {
    case FieldType::Tiny: status = append_integer(column, 1, in, scratch); break;
    case FieldType::Short: case FieldType::Year: status = append_integer(column, 2, in, scratch); break;
    case FieldType::Long: case FieldType::Int24: status = append_integer(column, 4, in, scratch); break;
    case FieldType::LongLong: status = append_integer(column, 8, in, scratch); break;
    case FieldType::Float: case FieldType::Double: {
      const bool single = column.type == FieldType::Float;
      const double value = single ? static_cast<double>(__builtin_bit_cast(float, in->get32())) : __builtin_bit_cast(double, in->get64());
      if (!in->ok()) [[unlikely]] return ValueStatus::Malformed;
      const uint64_t width = column.flags & kColumnZerofill ? (column.length < 255 ? column.length : 255) : 0;
      if (!(column.decimals > 30 ? append_real(scratch, value, single) : append_fixed(scratch, value, column.decimals))) [[unlikely]] return ValueStatus::OutOfMemory;
      while (scratch->size() < width)
        if (!scratch->insert(0, "0")) [[unlikely]] return ValueStatus::OutOfMemory;
      status = ValueStatus::Ok;
      break;
    }
    case FieldType::Date: case FieldType::NewDate: case FieldType::DateTime: case FieldType::Timestamp: status = append_date(column, in, scratch); break;
    case FieldType::Time: status = append_time(column, in, scratch); break;
    default: {   // everything else comes as its text, with a length
      const ConstByteView raw = in->get_lenenc_bytes();
      if (!in->ok()) [[unlikely]] return ValueStatus::Malformed;
      return text_value(column, raw, scratch, out) ? ValueStatus::Ok : ValueStatus::OutOfMemory;
    }
  }
  *out = scratch->view();
  return status;
}

}  // namespace database::mysql
