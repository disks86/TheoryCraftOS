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
#include "Database/Mongo/Bson.hpp"
#include "Script/Number.hpp"

namespace database::mongo {

namespace {
uint32_t load32(ConstByteView b, uint64_t at) { return uint32_t{b[at]} | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24); }
uint64_t load64(ConstByteView b, uint64_t at) { return load32(b, at) | (uint64_t{load32(b, at + 4)} << 32); }
void store64(uint8_t* out, uint64_t v) {
  for (uint32_t i = 0; i < 8; ++i) out[i] = static_cast<uint8_t>(v >> (8 * i));
}
double bits_to_double(uint64_t bits) { return __builtin_bit_cast(double, bits); }

// How many bytes a "length, text, zero byte" takes at `at`, or 0 if it is not a good one.
uint64_t string_size(ConstByteView b, uint64_t at) {
  if (b.size() - at < 5) return 0;
  const uint32_t length = load32(b, at);
  if (length == 0 || length > 0x7FFFFFFF || b.size() - at - 4 < length || b[at + 4 + length - 1] != 0) return 0;
  return 4 + uint64_t{length};
}
uint64_t cstring_size(ConstByteView b, uint64_t at) {
  for (uint64_t i = at; i < b.size(); ++i)
    if (b[i] == 0) return i - at + 1;
  return 0;
}
uint64_t document_size(ConstByteView b, uint64_t at) {
  if (b.size() - at < 5) return 0;
  const uint32_t length = load32(b, at);
  return length < 5 || length > 0x7FFFFFFF || length > b.size() - at || b[at + length - 1] != 0 ? 0 : length;
}

// The size of a value of `type` at the front of `b`. False if it is not all there or not well formed.
bool value_size(BsonType type, ConstByteView b, uint64_t* size) {
  uint64_t n = 0, first = 0;
  switch (type) {
    case BsonType::Undefined: case BsonType::Null: case BsonType::MinKey: case BsonType::MaxKey: *size = 0; return true;
    case BsonType::Boolean: n = 1; break;
    case BsonType::Int32: n = 4; break;
    case BsonType::Double: case BsonType::Date: case BsonType::Timestamp: case BsonType::Int64: n = 8; break;
    case BsonType::ObjectId: n = 12; break;
    case BsonType::Decimal128: n = 16; break;
    case BsonType::String: case BsonType::Code: case BsonType::Symbol: n = string_size(b, 0); break;
    case BsonType::Document: case BsonType::Array: n = document_size(b, 0); break;
    case BsonType::Binary:
      if (b.size() < 5 || load32(b, 0) > 0x7FFFFFFF) return false;
      n = 5 + uint64_t{load32(b, 0)};
      break;
    case BsonType::Regex:
      first = cstring_size(b, 0);
      n = first ? cstring_size(b, first) : 0;
      n = n ? first + n : 0;
      break;
    case BsonType::DbPointer:
      first = string_size(b, 0);
      n = first ? first + 12 : 0;
      break;
    case BsonType::CodeWithScope: {   // its whole size, the code, the scope
      if (b.size() < 14) return false;
      n = load32(b, 0);
      if (n < 14 || n > b.size()) return false;
      first = string_size(b.first(n), 4);
      if (first == 0 || document_size(b.first(n), 4 + first) != n - 4 - first) return false;
      break;
    }
    default: return false;
  }
  *size = n;
  return n != 0 && n <= b.size();
}
}  // namespace

// --- Values

StringView BsonValue::string() const {
  uint64_t at = 0;
  if (type == BsonType::CodeWithScope) at = 4;
  else if (type != BsonType::String && type != BsonType::Symbol && type != BsonType::Code) return StringView();
  if (bytes.size() < at + 5) [[unlikely]] return StringView();
  return StringView(bytes.subview(at + 4, load32(bytes, at) - 1));
}

ConstByteView BsonValue::binary() const {
  if (type != BsonType::Binary || bytes.size() < 5) return ConstByteView();
  // (the old binary kind 2 has its length written a second time in front of its bytes)
  const ConstByteView data = bytes.subview(5);
  return subtype() == 2 && data.size() >= 4 && load32(data, 0) == data.size() - 4 ? data.subview(4) : data;
}

bool BsonValue::get_int(int64_t* out) const {
  switch (type) {
    case BsonType::Int32: *out = static_cast<int32_t>(load32(bytes, 0)); return true;
    case BsonType::Int64: case BsonType::Date: *out = static_cast<int64_t>(load64(bytes, 0)); return true;
    case BsonType::Boolean: *out = bytes[0] != 0; return true;
    case BsonType::Double: {
      const double d = bits_to_double(load64(bytes, 0));
      if (!(d >= -9.2e18 && d <= 9.2e18)) return false;
      const int64_t whole = static_cast<int64_t>(d);
      if (static_cast<double>(whole) != d) return false;
      *out = whole;
      return true;
    }
    default: return false;
  }
}

bool BsonValue::get_double(double* out) const {
  if (type == BsonType::Double) {
    *out = bits_to_double(load64(bytes, 0));
    return true;
  }
  int64_t whole;
  if ((type != BsonType::Int32 && type != BsonType::Int64) || !get_int(&whole)) return false;
  *out = static_cast<double>(whole);
  return true;
}

bool BsonValue::truth() const {
  double d = 0;
  return type == BsonType::Boolean ? bytes[0] != 0 : get_double(&d) && d != 0;
}

// --- Reading

BsonReader::BsonReader(ConstByteView document) {
  if (document.size() < 5 || document_size(document, 0) != document.size()) return;
  rest_ = document.subview(4);
  ok_ = true;
}

bool BsonReader::next(BsonElement* element) {
  if (!ok_) return false;
  if (rest_.empty()) [[unlikely]] return fail();
  const BsonType type = static_cast<BsonType>(rest_[0]);
  if (type == BsonType::End) return rest_.size() == 1 ? false : fail();
  const uint64_t name = cstring_size(rest_, 1);
  if (name == 0) [[unlikely]] return fail();
  const ConstByteView after = rest_.subview(1 + name);
  uint64_t size = 0;
  if (after.empty() || !value_size(type, after, &size) || size >= after.size()) [[unlikely]] return fail();   // (at least the closing zero byte follows)
  element->name = StringView(rest_.subview(1, name - 1));
  element->value.type = type;
  element->value.bytes = after.first(size);
  rest_ = after.subview(size);
  return true;
}

bool bson_is_valid(ConstByteView document, allocators::IAllocator& allocator) {
  List<BsonReader> open(allocator);
  if (!open.push_back(BsonReader(document))) [[unlikely]] return false;
  while (open.count()) {
    BsonReader& top = open[open.count() - 1];
    BsonElement e;
    if (!top.next(&e)) {
      if (!top.ok()) return false;
      (void)open.remove_at(open.count() - 1);
      continue;
    }
    BsonReader inner;
    if (e.value.is_container()) inner = BsonReader(e.value);
    else if (e.value.type == BsonType::CodeWithScope) inner = BsonReader(e.value.bytes.subview(4 + string_size(e.value.bytes, 4)));
    else continue;
    if (open.count() >= kMaxBsonDepth || !open.push_back(inner)) return false;
  }
  return true;
}

bool bson_find(ConstByteView document, StringView name, BsonValue* out) {
  BsonReader reader(document);
  BsonElement e;
  while (reader.next(&e)) {
    if (e.name != name) continue;
    *out = e.value;
    return true;
  }
  return false;
}

uint32_t bson_count(const BsonValue& container) {
  BsonReader reader(container);
  BsonElement e;
  uint32_t n = 0;
  while (reader.next(&e)) ++n;
  return n;
}

// --- Writing

uint64_t BsonWriter::begin() {
  const uint64_t start = out_.size();
  ok_ = out_.put32(0) && ok_;
  return start;
}
uint64_t BsonWriter::begin(StringView name, BsonType type) {
  header(type, name);
  return begin();
}
void BsonWriter::end(uint64_t start) {
  ok_ = out_.put8(0) && ok_;
  const uint64_t size = out_.size() - start;
  ok_ = size <= 0x7FFFFFFF && out_.patch32(start, static_cast<uint32_t>(size)) && ok_;
}
void BsonWriter::header(BsonType type, StringView name) {
  ok_ = !name.contains('\0') && out_.put8(static_cast<uint8_t>(type)) && out_.append(name.bytes()) && out_.put8(0) && ok_;
}
void BsonWriter::put(StringView name, const BsonValue& value) {
  header(value.type, name);
  bytes(value.bytes);
}
void BsonWriter::put_string(StringView name, StringView text) {
  header(BsonType::String, name);
  ok_ = text.size() < 0x7FFFFFFF && out_.put32(static_cast<uint32_t>(text.size() + 1)) && out_.append(text.bytes()) && out_.put8(0) && ok_;
}
void BsonWriter::put_int32(StringView name, int32_t value) {
  header(BsonType::Int32, name);
  ok_ = out_.put32(static_cast<uint32_t>(value)) && ok_;
}
void BsonWriter::put_int64(StringView name, int64_t value) {
  header(BsonType::Int64, name);
  uint8_t b[8];
  store64(b, static_cast<uint64_t>(value));
  bytes(ConstByteView(b, 8));
}
void BsonWriter::put_bool(StringView name, bool value) {
  header(BsonType::Boolean, name);
  ok_ = out_.put8(value ? 1 : 0) && ok_;
}
void BsonWriter::put_binary(StringView name, ConstByteView data) {
  header(BsonType::Binary, name);
  ok_ = data.size() <= 0x7FFFFFFF && out_.put32(static_cast<uint32_t>(data.size())) && out_.put8(0) && out_.append(data) && ok_;
}
void BsonWriter::put_elements_of(ConstByteView document) {
  if (document.size() > 5) bytes(document.subview(4, document.size() - 5));
}
void BsonWriter::put_indexed(uint32_t index, const BsonValue& value) {
  char digits[10];
  uint32_t at = sizeof digits;
  do digits[--at] = static_cast<char>('0' + index % 10); while (index /= 10);
  put(StringView(digits + at, sizeof digits - at), value);
}

// --- Text

namespace {
bool append_json_string(String* out, StringView text) {
  static const char kHex[] = "0123456789abcdef";
  if (!out->push_back('"')) [[unlikely]] return false;
  uint64_t from = 0;   // what has not been copied yet
  for (uint64_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (static_cast<uint8_t>(c) >= 0x20 && c != '"' && c != '\\' && c != 0x7F) continue;
    if (!out->append(text.substr(from, i - from))) [[unlikely]] return false;
    from = i + 1;
    const char escape = c == '\n' ? 'n' : c == '\r' ? 'r' : c == '\t' ? 't' : c == '\b' ? 'b' : c == '\f' ? 'f' : c == '"' || c == '\\' ? c : '\0';
    if (escape ? !out->push_back('\\') || !out->push_back(escape)
               : !out->append("\\u00") || !out->push_back(kHex[static_cast<uint8_t>(c) >> 4]) || !out->push_back(kHex[static_cast<uint8_t>(c) & 15])) [[unlikely]]
      return false;
  }
  return out->append(text.substr(from)) && out->push_back('"');
}

// {"$name": "text"}
bool append_wrapped(String* out, StringView name, StringView text) {
  return out->append("{\"") && out->append(name) && out->append("\": ") && append_json_string(out, text) && out->push_back('}');
}

bool append_number(String* out, double d, bool json) {
  String text(out->allocator());
  if (d != d || d > 1.7976931348623157e308 || d < -1.7976931348623157e308) {
    const StringView name = d != d ? "NaN" : d > 0 ? "Infinity" : "-Infinity";
    return json ? append_wrapped(out, "$numberDouble", name) : out->append(name);
  }
  if (d == 0 && __builtin_signbit(d)) return out->append(json ? "-0.0" : "-0");
  script::number_to_string(d, &text);
  // (a whole number gets its ".0": without it, it would read back as an integer)
  return !text.empty() && out->append(text.view()) && (!json || text.view().contains('.') || text.view().contains('e') || out->append(".0"));
}

bool append_uuid(String* out, ConstByteView b) {
  for (uint64_t i = 0; i < b.size(); ++i)
    if (((i == 4 || i == 6 || i == 8 || i == 10) && !out->push_back('-')) || !append_hex(out, b.subview(i, 1))) [[unlikely]] return false;
  return true;
}

// Every value that has no others inside it.
bool append_json_scalar(String* out, const BsonValue& v) {
  int64_t n = 0;
  switch (v.type) {
    case BsonType::Double: return append_number(out, bits_to_double(load64(v.bytes, 0)), true);
    case BsonType::String: return append_json_string(out, v.string());
    case BsonType::Binary:
      if (v.subtype() == 4 && v.binary().size() == 16) return out->append("{\"$uuid\": \"") && append_uuid(out, v.binary()) && out->append("\"}");
      {
        const uint8_t subtype = v.subtype();
        return out->append("{\"$binary\": {\"base64\": \"") && append_base64(out, v.binary()) && out->append("\", \"subType\": \"") && append_hex(out, ConstByteView(&subtype, 1)) && out->append("\"}}");
      }
    case BsonType::Undefined: return out->append("{\"$undefined\": true}");
    case BsonType::ObjectId: return out->append("{\"$oid\": \"") && append_hex(out, v.bytes) && out->append("\"}");
    case BsonType::Boolean: return out->append(v.truth() ? "true" : "false");
    case BsonType::Date: {
      if (!v.get_int(&n)) [[unlikely]] return false;
      constexpr int64_t kYear10000 = 253402300800000;
      if (n < 0 || n >= kYear10000) return out->append("{\"$date\": {\"$numberLong\": \"") && out->append_int(n) && out->append("\"}}");
      return out->append("{\"$date\": \"") && append_iso_date(out, n) && out->append("\"}");
    }
    case BsonType::Null: return out->append("null");
    case BsonType::Regex: {
      const uint64_t pattern = cstring_size(v.bytes, 0);
      return out->append("{\"$regularExpression\": {\"pattern\": ") && append_json_string(out, StringView(v.bytes.first(pattern - 1))) && out->append(", \"options\": ") &&
             append_json_string(out, StringView(v.bytes.subview(pattern, v.bytes.size() - pattern - 1))) && out->append("}}");
    }
    case BsonType::DbPointer: {
      const uint64_t name = v.bytes.size() - 12;
      return out->append("{\"$dbPointer\": {\"$ref\": ") && append_json_string(out, StringView(v.bytes.subview(4, name - 5))) && out->append(", \"$id\": {\"$oid\": \"") &&
             append_hex(out, v.bytes.subview(name)) && out->append("\"}}}");
    }
    case BsonType::Code: return append_wrapped(out, "$code", v.string());
    case BsonType::Symbol: return append_wrapped(out, "$symbol", v.string());
    case BsonType::Int32: case BsonType::Int64: return v.get_int(&n) && out->append_int(n);
    case BsonType::Timestamp:
      return out->append("{\"$timestamp\": {\"t\": ") && out->append_uint(load32(v.bytes, 4)) && out->append(", \"i\": ") && out->append_uint(load32(v.bytes, 0)) && out->append("}}");
    case BsonType::Decimal128: return out->append("{\"$numberDecimal\": \"") && append_decimal128(out, load64(v.bytes, 0), load64(v.bytes, 8)) && out->append("\"}");
    case BsonType::MinKey: return out->append("{\"$minKey\": 1}");
    case BsonType::MaxKey: return out->append("{\"$maxKey\": 1}");
    default: return false;
  }
}
}  // namespace

bool append_json(String* out, StringView text) { return append_json_string(out, text); }

bool append_json(String* out, const BsonValue& value) {
  struct Level {
    BsonReader reader;
    bool array = false, any = false;
    bool scope = false;   // the scope of a piece of code: one more bracket closes with it
  };
  List<Level> open(out->allocator());
  // Writes a value, or its opening bracket and leaves the rest to the loop below.
  auto start = [&](const BsonValue& v) {
    Level level;
    if (v.type == BsonType::CodeWithScope) {
      level.reader = BsonReader(v.bytes.subview(4 + string_size(v.bytes, 4)));
      level.scope = true;
      if (!out->append("{\"$code\": ") || !append_json_string(out, v.string()) || !out->append(", \"$scope\": ")) [[unlikely]] return false;
    } else if (v.is_container()) {
      level.reader = BsonReader(v);
      level.array = v.is_array();
    } else {
      return append_json_scalar(out, v);
    }
    return open.count() < kMaxBsonDepth + 1 && out->push_back(level.array ? '[' : '{') && open.push_back(level);
  };
  if (!start(value)) return false;
  while (open.count()) {
    Level& top = open[open.count() - 1];
    BsonElement e;
    if (!top.reader.next(&e)) {
      if (!out->push_back(top.array ? ']' : '}') || (top.scope && !out->push_back('}'))) [[unlikely]] return false;
      (void)open.remove_at(open.count() - 1);
      continue;
    }
    if (top.any && !out->append(", ")) [[unlikely]] return false;
    top.any = true;
    if (!top.array && (!append_json_string(out, e.name) || !out->append(": "))) [[unlikely]] return false;
    if (!start(e.value)) return false;   // (`top` may have moved: it is not used after this)
  }
  return true;
}

bool append_plain(String* out, const BsonValue& v) {
  int64_t n = 0;
  switch (v.type) {
    case BsonType::Double: return append_number(out, bits_to_double(load64(v.bytes, 0)), false);
    case BsonType::String: case BsonType::Symbol: case BsonType::Code: return out->append(v.string());
    case BsonType::Binary:
      if (v.subtype() == 4 && v.binary().size() == 16) return append_uuid(out, v.binary());
      return out->append("\\x") && append_hex(out, v.binary());
    case BsonType::ObjectId: return append_hex(out, v.bytes);
    case BsonType::Date:
      if (!v.get_int(&n)) [[unlikely]] return false;
      return append_iso_date(out, n) || (out->append("Date(") && out->append_int(n) && out->push_back(')'));
    case BsonType::Regex: {
      const uint64_t pattern = cstring_size(v.bytes, 0);
      return out->push_back('/') && out->append(StringView(v.bytes.first(pattern - 1))) && out->push_back('/') && out->append(StringView(v.bytes.subview(pattern, v.bytes.size() - pattern - 1)));
    }
    case BsonType::Timestamp: return out->append("Timestamp(") && out->append_uint(load32(v.bytes, 4)) && out->append(", ") && out->append_uint(load32(v.bytes, 0)) && out->push_back(')');
    case BsonType::Decimal128: return append_decimal128(out, load64(v.bytes, 0), load64(v.bytes, 8));
    case BsonType::MinKey: return out->append("MinKey");
    case BsonType::MaxKey: return out->append("MaxKey");
    default: return append_json(out, v);
  }
}

DbType db_type_of(const BsonValue& v) {
  switch (v.type) {
    case BsonType::Double: return DbType::Real;
    case BsonType::Document: case BsonType::Array: case BsonType::CodeWithScope: case BsonType::DbPointer: return DbType::Json;
    case BsonType::Binary: return v.subtype() == 4 && v.binary().size() == 16 ? DbType::Uuid : DbType::Bytes;
    case BsonType::Boolean: return DbType::Boolean;
    case BsonType::Date: return DbType::Timestamp;
    case BsonType::Int32: case BsonType::Int64: return DbType::Integer;
    case BsonType::Decimal128: return DbType::Decimal;
    default: return DbType::Text;
  }
}

const char* bson_type_name(BsonType type) {
  static constexpr const char* kNames[] = {"", "double", "string", "object", "array", "binData", "undefined", "objectId", "bool", "date", "null", "regex", "dbPointer", "javascript", "symbol", "javascriptWithScope", "int",
                                           "timestamp", "long", "decimal"};
  if (type == BsonType::MinKey) return "minKey";
  if (type == BsonType::MaxKey) return "maxKey";
  const uint32_t n = static_cast<uint32_t>(type);
  return n < sizeof kNames / sizeof kNames[0] ? kNames[n] : "";
}

// --- Dates

namespace {
constexpr int64_t kDayMs = 86400000;

// The days from 1970-01-01 to a day of the (proleptic Gregorian) calendar: years are counted from March, so that the leap day is the last of one.
int64_t days_from_civil(int64_t year, int64_t month, int64_t day) {
  year -= month <= 2;
  const int64_t era = (year >= 0 ? year : year - 399) / 400;
  const int64_t of_era = year - era * 400;
  const int64_t of_year = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  return era * 146097 + of_era * 365 + of_era / 4 - of_era / 100 + of_year - 719468;
}

bool append_digits(String* out, int64_t value, uint32_t width) {
  char digits[8];
  for (uint32_t i = width; i > 0; --i, value /= 10) digits[i - 1] = static_cast<char>('0' + value % 10);
  return out->append(StringView(digits, width));
}

// Exactly `count` digits from text[*at].
bool take_digits(StringView text, uint64_t* at, uint32_t count, int64_t* value) {
  if (text.size() - *at < count) return false;
  int64_t v = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t digit = static_cast<uint32_t>(text[*at + i] - '0');
    if (digit > 9) return false;
    v = v * 10 + digit;
  }
  *at += count;
  *value = v;
  return true;
}
bool take(StringView text, uint64_t* at, char c) {
  if (*at >= text.size() || text[*at] != c) return false;
  ++*at;
  return true;
}
}  // namespace

int64_t date_from_parts(int64_t year, int64_t month, int64_t day, int64_t hour, int64_t minute, int64_t second, int64_t millisecond) {
  month -= 1;
  int64_t years = month / 12, rest = month % 12;
  if (rest < 0) rest += 12, --years;
  return (days_from_civil(year + years, rest + 1, 1) + day - 1) * kDayMs + hour * 3600000 + minute * 60000 + second * 1000 + millisecond;
}

bool append_iso_date(String* out, int64_t ms) {
  int64_t days = ms / kDayMs, time = ms % kDayMs;
  if (time < 0) time += kDayMs, --days;
  if (days < -719528 || days > 2932896) return false;   // (0000-01-01 to 9999-12-31)
  days += 719468;
  const int64_t era = (days >= 0 ? days : days - 146096) / 146097;
  const int64_t of_era = days - era * 146097;
  const int64_t year_of_era = (of_era - of_era / 1460 + of_era / 36524 - of_era / 146096) / 365;
  const int64_t of_year = of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
  const int64_t shifted = (5 * of_year + 2) / 153;
  const int64_t day = of_year - (153 * shifted + 2) / 5 + 1, month = shifted < 10 ? shifted + 3 : shifted - 9;
  const int64_t year = year_of_era + era * 400 + (month <= 2);
  return append_digits(out, year, 4) && out->push_back('-') && append_digits(out, month, 2) && out->push_back('-') && append_digits(out, day, 2) && out->push_back('T') &&
         append_digits(out, time / 3600000, 2) && out->push_back(':') && append_digits(out, time / 60000 % 60, 2) && out->push_back(':') && append_digits(out, time / 1000 % 60, 2) &&
         (time % 1000 == 0 || (out->push_back('.') && append_digits(out, time % 1000, 3))) && out->push_back('Z');
}

bool parse_iso_date(StringView text, int64_t* out) {
  text = text.trimmed();
  static constexpr int64_t kMonthDays[] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  uint64_t at = 0;
  int64_t year = 0, month = 1, day = 1, hour = 0, minute = 0, second = 0, ms = 0, zone = 0;
  if (!take_digits(text, &at, 4, &year)) return false;
  if (at < text.size()) {
    if (!take(text, &at, '-') || !take_digits(text, &at, 2, &month)) return false;
    if (at < text.size() && (!take(text, &at, '-') || !take_digits(text, &at, 2, &day))) return false;
  }
  if (month < 1 || month > 12 || day < 1 || day > kMonthDays[month - 1]) return false;
  if (month == 2 && day == 29 && (year % 4 != 0 || (year % 100 == 0 && year % 400 != 0))) return false;
  if (at < text.size()) {
    if (!take(text, &at, 'T') && !take(text, &at, 't') && !take(text, &at, ' ')) return false;
    if (!take_digits(text, &at, 2, &hour) || !take(text, &at, ':') || !take_digits(text, &at, 2, &minute)) return false;
    if (take(text, &at, ':')) {
      if (!take_digits(text, &at, 2, &second)) return false;
      if (take(text, &at, '.') || take(text, &at, ',')) {
        uint32_t digits = 0;
        for (; at < text.size() && static_cast<uint32_t>(text[at] - '0') < 10; ++at, ++digits)
          if (digits < 3) ms = ms * 10 + (text[at] - '0');
        if (digits == 0) return false;
        for (; digits < 3; ++digits) ms *= 10;
      }
    }
    if (hour > 24 || minute > 59 || second > 59 || (hour == 24 && (minute || second || ms))) return false;
    if (at < text.size() && !take(text, &at, 'Z') && !take(text, &at, 'z')) {
      const bool west = text[at] == '-';
      if (!take(text, &at, '+') && !take(text, &at, '-')) return false;
      int64_t hours = 0, minutes = 0;
      if (!take_digits(text, &at, 2, &hours)) return false;
      (void)take(text, &at, ':');
      if (at < text.size() && !take_digits(text, &at, 2, &minutes)) return false;
      if (hours > 23 || minutes > 59) return false;
      zone = (hours * 60 + minutes) * (west ? -60000 : 60000);
    }
    if (at != text.size()) return false;
  }
  *out = date_from_parts(year, month, day, hour, minute, second, ms) - zone;
  return true;
}

// --- Decimal128

namespace {
constexpr int32_t kDecimalBias = 6176, kDecimalMaxExponent = 6111;
constexpr uint32_t kDecimalDigits = 34;
constexpr uint64_t kDecimalNan = 0x7C00000000000000, kDecimalInfinity = 0x7800000000000000, kDecimalSign = 0x8000000000000000;
// 10^34 - 1, the largest coefficient.
constexpr uint64_t kMaxCoefficientHigh = 0x0001ED09BEAD87C0, kMaxCoefficientLow = 0x378D8E63FFFFFFFF;
}  // namespace

bool append_decimal128(String* out, uint64_t low, uint64_t high) {
  const bool negative = high & kDecimalSign;
  if ((high & kDecimalNan) == kDecimalNan) return out->append("NaN");
  if (negative && !out->push_back('-')) [[unlikely]] return false;
  if ((high & kDecimalInfinity) == kDecimalInfinity) return out->append("Infinity");
  int32_t exponent;
  uint64_t top = 0;
  if (((high >> 61) & 3) == 3) {   // (the form for larger coefficients, which 34 digits never need: such a number is 0)
    exponent = static_cast<int32_t>((high >> 47) & 0x3FFF) - kDecimalBias;
    low = 0;
  } else {
    exponent = static_cast<int32_t>((high >> 49) & 0x3FFF) - kDecimalBias;
    top = high & 0x0001FFFFFFFFFFFF;
  }
  if (top > kMaxCoefficientHigh || (top == kMaxCoefficientHigh && low > kMaxCoefficientLow)) top = low = 0;
  // The digits, nine at a time (a division of 128 bits would need a library function).
  uint32_t limbs[4] = {static_cast<uint32_t>(top >> 32), static_cast<uint32_t>(top), static_cast<uint32_t>(low >> 32), static_cast<uint32_t>(low)};
  char buffer[36];
  for (uint32_t group = 4; group > 0; --group) {
    uint64_t rest = 0;
    for (uint32_t& limb : limbs) {
      rest = (rest << 32) | limb;
      limb = static_cast<uint32_t>(rest / 1000000000);
      rest %= 1000000000;
    }
    for (uint32_t i = 9; i > 0; --i, rest /= 10) buffer[(group - 1) * 9 + i - 1] = static_cast<char>('0' + rest % 10);
  }
  uint32_t first = 0;
  while (first < 35 && buffer[first] == '0') ++first;
  const StringView digits(buffer + first, 36 - first);
  const int32_t count = static_cast<int32_t>(digits.size());
  const int32_t scientific = exponent + count - 1;
  if (exponent <= 0 && scientific >= -6) {
    if (exponent == 0) return out->append(digits);
    const int32_t whole = count + exponent;   // digits before the point
    if (whole > 0) return out->append(digits.first(static_cast<uint64_t>(whole))) && out->push_back('.') && out->append(digits.substr(static_cast<uint64_t>(whole)));
    if (!out->append("0.")) [[unlikely]] return false;
    for (int32_t i = whole; i < 0; ++i)
      if (!out->push_back('0')) [[unlikely]] return false;
    return out->append(digits);
  }
  return out->push_back(digits[0]) && (count == 1 || (out->push_back('.') && out->append(digits.substr(1)))) && out->push_back('E') && (scientific < 0 || out->push_back('+')) && out->append_int(scientific);
}

bool parse_decimal128(StringView text, uint64_t* low, uint64_t* high) {
  uint64_t at = 0;
  uint64_t sign = 0;
  if (!text.empty() && (text[0] == '-' || text[0] == '+')) {
    sign = text[0] == '-' ? kDecimalSign : 0;
    ++at;
  }
  const StringView word = text.without_prefix(at);
  *low = 0;
  if (word.equals_ignore_case("inf") || word.equals_ignore_case("infinity")) {
    *high = sign | kDecimalInfinity;
    return true;
  }
  if (word.equals_ignore_case("nan")) {
    *high = kDecimalNan;
    return true;
  }
  uint8_t digits[kDecimalDigits];
  uint32_t count = 0;         // how many of them are used, leading zeros not counted
  int64_t exponent = 0, zeros = 0;   // zeros: those at the end, held back until another digit follows
  bool any = false, point = false;
  for (; at < text.size(); ++at) {
    const char c = text[at];
    if (c == '.' && !point) {
      point = true;
      continue;
    }
    const uint32_t digit = static_cast<uint32_t>(c - '0');
    if (digit > 9) break;
    any = true;
    exponent -= point;
    if (digit == 0) {
      zeros += count != 0;
      continue;
    }
    if (static_cast<uint64_t>(zeros) >= kDecimalDigits - count) [[unlikely]] return false;   // more digits than it can hold
    for (; zeros > 0; --zeros) digits[count++] = 0;
    digits[count++] = static_cast<uint8_t>(digit);
  }
  if (!any) return false;
  if (at < text.size()) {
    if (text[at] != 'e' && text[at] != 'E') return false;
    ++at;
    const bool down = at < text.size() && text[at] == '-';
    if (at < text.size() && (text[at] == '-' || text[at] == '+')) ++at;
    if (at >= text.size()) return false;
    int64_t e = 0;
    for (; at < text.size(); ++at) {
      const uint32_t digit = static_cast<uint32_t>(text[at] - '0');
      if (digit > 9) return false;
      if (e < 100000000) e = e * 10 + digit;
    }
    exponent += down ? -e : e;
  }
  if (count == 0) {   // zero keeps its exponent, as far as there is one
    exponent = exponent < -kDecimalBias ? -kDecimalBias : exponent > kDecimalMaxExponent ? kDecimalMaxExponent : exponent;
    zeros = 0;
  }
  // Zeros at the end are digits as long as there is room ("1.50" stays so); the others go to the exponent, and so do those that bring it into its range.
  while (zeros > 0 && count < kDecimalDigits && exponent >= -kDecimalBias) digits[count++] = 0, --zeros;
  exponent += zeros;
  while (exponent < -kDecimalBias && count > 0 && digits[count - 1] == 0) --count, ++exponent;
  while (exponent > kDecimalMaxExponent && count > 0 && count < kDecimalDigits) digits[count++] = 0, --exponent;
  if (exponent < -kDecimalBias || exponent > kDecimalMaxExponent) return false;
  unsigned __int128 coefficient = 0;
  for (uint32_t i = 0; i < count; ++i) coefficient = coefficient * 10 + digits[i];
  *low = static_cast<uint64_t>(coefficient);
  *high = sign | (static_cast<uint64_t>(exponent + kDecimalBias) << 49) | static_cast<uint64_t>(coefficient >> 64);
  return true;
}

// --- Bytes as text

bool append_base64(String* out, ConstByteView data) {
  static const char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  for (uint64_t i = 0; i < data.size(); i += 3) {
    const uint64_t have = data.size() - i;
    const uint32_t triple = (uint32_t{data[i]} << 16) | (have > 1 ? uint32_t{data[i + 1]} << 8 : 0) | (have > 2 ? data[i + 2] : 0);
    const char quad[4] = {kAlphabet[(triple >> 18) & 63], kAlphabet[(triple >> 12) & 63], have > 1 ? kAlphabet[(triple >> 6) & 63] : '=', have > 2 ? kAlphabet[triple & 63] : '='};
    if (!out->append(StringView(quad, 4))) [[unlikely]] return false;
  }
  return true;
}

bool parse_base64(StringView text, ByteBuffer* out) {
  // The = at the end may be left out, but not only some of them.
  const bool padded = text.ends_with('=');
  if (padded && text.size() % 4 != 0) return false;
  for (uint32_t i = 0; i < 2 && text.ends_with('='); ++i) text = text.without_suffix(1);
  if (text.size() % 4 == 1 || (padded && text.size() % 4 == 0)) return false;
  uint32_t bits = 0, have = 0;
  for (const char c : text) {
    uint32_t v;
    if (c >= 'A' && c <= 'Z') v = static_cast<uint32_t>(c - 'A');
    else if (c >= 'a' && c <= 'z') v = static_cast<uint32_t>(c - 'a') + 26;
    else if (c >= '0' && c <= '9') v = static_cast<uint32_t>(c - '0') + 52;
    else if (c == '+' || c == '-') v = 62;
    else if (c == '/' || c == '_') v = 63;
    else return false;
    bits = (bits << 6) | v;
    have += 6;
    if (have < 8) continue;
    have -= 8;
    if (!out->put8(static_cast<uint8_t>(bits >> have))) [[unlikely]] return false;
  }
  return true;
}

bool append_hex(String* out, ConstByteView data) {
  static const char kHex[] = "0123456789abcdef";
  for (const uint8_t b : data)
    if (!out->push_back(kHex[b >> 4]) || !out->push_back(kHex[b & 15])) [[unlikely]] return false;
  return true;
}

bool parse_hex(StringView text, ByteBuffer* out) {
  if (text.size() % 2) return false;
  uint32_t value = 0;
  for (uint64_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    const uint32_t v = c >= '0' && c <= '9' ? static_cast<uint32_t>(c - '0') : c >= 'a' && c <= 'f' ? static_cast<uint32_t>(c - 'a') + 10 : c >= 'A' && c <= 'F' ? static_cast<uint32_t>(c - 'A') + 10 : 16;
    if (v > 15) return false;
    value = (value << 4) | v;
    if (i % 2 && !out->put8(static_cast<uint8_t>(value))) [[unlikely]] return false;
  }
  return true;
}

}  // namespace database::mongo
