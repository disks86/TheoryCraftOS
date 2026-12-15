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
#include "Database/Mongo/MongoScript.hpp"
#include "Database/NumberText.hpp"
#include "Script/Number.hpp"
#include "Utility/Move.hpp"

namespace database::mongo {

namespace {
constexpr uint32_t kMaxConstructors = 4;

bool is_digit(char c) { return static_cast<uint32_t>(c - '0') < 10; }
bool is_name_start(char c) { return static_cast<uint32_t>((c | 32) - 'a') < 26 || c == '_' || c == '$' || static_cast<uint8_t>(c) >= 0x80; }
bool is_name(char c) { return is_name_start(c) || is_digit(c); }
int hex_value(char c) { return is_digit(c) ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

bool append_character(String* out, uint32_t c) {
  char b[4];
  uint32_t n = 0;
  if (c < 0x80) {
    b[n++] = static_cast<char>(c);
  } else {
    const uint32_t more = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
    b[n++] = static_cast<char>((0xFF00 >> (more + 1)) | (c >> (6 * more)));
    for (uint32_t i = more; i > 0; --i) b[n++] = static_cast<char>(0x80 | ((c >> (6 * (i - 1))) & 0x3F));
  }
  return out->append(StringView(b, n));
}

void store64(uint8_t* out, uint64_t v) {
  for (uint32_t i = 0; i < 8; ++i) out[i] = static_cast<uint8_t>(v >> (8 * i));
}

bool argument(const BsonValue& arguments, uint32_t index, BsonValue* out) {
  BsonReader reader(arguments);
  BsonElement e;
  for (uint32_t i = 0; reader.next(&e); ++i) {
    if (i != index) continue;
    *out = e.value;
    return true;
  }
  return false;
}
}  // namespace

bool new_object_id(const MongoClock& clock, uint8_t out[12]) {
  if (!clock.random || !clock.random->fill(ByteView(out, 12))) return false;
  const uint32_t seconds = static_cast<uint32_t>(clock.now / 1000);
  for (uint32_t i = 0; i < 4; ++i) out[i] = static_cast<uint8_t>(seconds >> (24 - 8 * i));
  return true;
}

void MongoStatement::clear() {
  kind = Kind::Calls;
  name.clear();
  database.clear();
  collection.clear();
  calls.clear();
  arguments.clear();
}

// --- Characters

bool MongoParser::bad(StringView why) {
  if (!error_.empty()) return false;   // (what went wrong first counts)
  uint64_t line = 1, column = 1;
  for (uint64_t i = 0; i < at_ && i < text_.size(); ++i) {
    const bool end = text_[i] == '\n';
    line += end;
    column = end ? 1 : column + ((static_cast<uint8_t>(text_[i]) & 0xC0) != 0x80);
  }
  if (!error_.assign(why) || !error_.append(" (line ") || !error_.append_uint(line) || !error_.append(", column ") || !error_.append_uint(column) || !error_.push_back(')')) [[unlikely]] return no_memory();
  return false;
}

void MongoParser::skip_space(bool* line) {
  bool ended = false;
  while (!at_end()) {
    const char c = text_[at_];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v') {
      ended |= c == '\n';
      ++at_;
    } else if (c == '/' && peek(1) == '/') {
      while (!at_end() && text_[at_] != '\n') ++at_;
    } else if (c == '/' && peek(1) == '*') {
      const uint64_t end = text_.find(StringView("*/"), at_ + 2);
      at_ = end == StringView::npos ? text_.size() : end + 2;
    } else if (c == '\xC2' && peek(1) == '\xA0') {   // (a no-break space, which comes along when text is copied from a page)
      at_ += 2;
    } else {
      break;
    }
  }
  if (line) *line = ended;
}

StringView MongoParser::word() {
  if (at_end() || !is_name_start(text_[at_])) return StringView();
  const uint64_t from = at_;
  while (!at_end() && is_name(text_[at_]) && !(text_[at_] == '\xC2' && peek(1) == '\xA0')) ++at_;
  return text_.substr(from, at_ - from);
}

bool MongoParser::escape(String* out) {   // behind the backslash
  if (at_end()) return bad("the quotes are not closed");
  const char c = text_[at_++];
  auto hex = [&](uint32_t digits, uint32_t* value) {
    if (text_.size() - at_ < digits) return false;
    *value = 0;
    for (uint32_t i = 0; i < digits; ++i) {
      const int v = hex_value(text_[at_ + i]);
      if (v < 0) return false;
      *value = *value * 16 + static_cast<uint32_t>(v);
    }
    at_ += digits;
    return true;
  };
  uint32_t code = 0;
  switch (c) {
    case 'n': code = '\n'; break;
    case 'r': code = '\r'; break;
    case 't': code = '\t'; break;
    case 'b': code = '\b'; break;
    case 'f': code = '\f'; break;
    case 'v': code = '\v'; break;
    case '0': code = 0; break;
    case '\r':
      (void)take('\n');
      return true;
    case '\n': return true;   // (the text goes on in the next line)
    case 'x':
      if (!hex(2, &code)) return bad("\\x needs two hex digits");
      break;
    case 'u':
      if (take('{')) {
        const uint64_t from = at_;
        while (!at_end() && hex_value(text_[at_]) >= 0 && at_ - from < 6) code = code * 16 + static_cast<uint32_t>(hex_value(text_[at_++]));
        if (at_ == from || !take('}') || code > 0x10FFFF) return bad("\\u{...} needs the hex digits of a character");
      } else {
        uint32_t low = 0;
        if (!hex(4, &code)) return bad("\\u needs four hex digits");
        if (code >= 0xD800 && code < 0xDC00 && peek() == '\\' && peek(1) == 'u') {   // two halves of one character
          at_ += 2;
          if (!hex(4, &low) || low < 0xDC00 || low > 0xDFFF) return bad("half a character in \\u");
          code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
        }
      }
      if (code >= 0xD800 && code < 0xE000) return bad("half a character in \\u");
      break;
    default: return out->push_back(c) || no_memory();
  }
  return append_character(out, code) || no_memory();
}

bool MongoParser::quoted(String* out) {
  const char quote = text_[at_++];
  while (!at_end()) {
    const char c = text_[at_];
    if (c == quote) {
      ++at_;
      return true;
    }
    if (c == '\n' && quote != '`') return bad("the quotes are not closed");
    if (quote == '`' && c == '$' && peek(1) == '{') return bad("${...} is not worked out here: write the value itself");
    ++at_;
    if (c == '\\' ? !escape(out) : !out->push_back(c) && !no_memory()) return false;
  }
  return bad("the quotes are not closed");
}

// --- Writing values

bool MongoParser::put(ByteBuffer* out, uint64_t type_at, BsonType type, ConstByteView bytes) { return (out->patch8(type_at, static_cast<uint8_t>(type)) && out->append(bytes)) || no_memory(); }
bool MongoParser::put_text(ByteBuffer* out, uint64_t type_at, BsonType type, StringView text) {
  if (text.size() >= 0x7FFFFFFF) return bad("the text is too long");
  return (out->patch8(type_at, static_cast<uint8_t>(type)) && out->put32(static_cast<uint32_t>(text.size() + 1)) && out->append(text.bytes()) && out->put8(0)) || no_memory();
}
bool MongoParser::put_int64(ByteBuffer* out, uint64_t type_at, BsonType type, int64_t value) {
  uint8_t b[8];
  store64(b, static_cast<uint64_t>(value));
  return put(out, type_at, type, ConstByteView(b, 8));
}
bool MongoParser::put_int(ByteBuffer* out, uint64_t type_at, int64_t value) {
  if (value < INT32_MIN || value > INT32_MAX) return put_int64(out, type_at, BsonType::Int64, value);
  uint8_t b[8];
  store64(b, static_cast<uint64_t>(value));
  return put(out, type_at, BsonType::Int32, ConstByteView(b, 4));
}
bool MongoParser::put_double(ByteBuffer* out, uint64_t type_at, double value) { return put_int64(out, type_at, BsonType::Double, __builtin_bit_cast(int64_t, value)); }
bool MongoParser::put_binary(ByteBuffer* out, uint64_t type_at, uint8_t subtype, ConstByteView bytes) {
  if (bytes.size() > 0x7FFFFFF0) return bad("too many bytes");
  const uint32_t inner = subtype == 2 ? 4 : 0;   // (the old kind 2 has its length a second time)
  const uint32_t size = static_cast<uint32_t>(bytes.size());
  return (out->patch8(type_at, static_cast<uint8_t>(BsonType::Binary)) && out->put32(size + inner) && out->put8(subtype) && (!inner || out->put32(size)) && out->append(bytes)) || no_memory();
}
bool MongoParser::put_decimal(ByteBuffer* out, uint64_t type_at, StringView text) {
  uint64_t low, high;
  if (!parse_decimal128(text, &low, &high)) return bad("this is not a decimal number of at most 34 digits");
  uint8_t b[16];
  store64(b, low);
  store64(b + 8, high);
  return put(out, type_at, BsonType::Decimal128, ConstByteView(b, 16));
}
bool MongoParser::put_regex(ByteBuffer* out, uint64_t type_at, StringView pattern, StringView options) {
  if (pattern.contains('\0')) return bad("a regular expression cannot hold a zero byte");
  for (const char c : options)
    if (!StringView("ilmsuxgyd").contains(c)) return bad("unknown flag of a regular expression");
  if (!out->patch8(type_at, static_cast<uint8_t>(BsonType::Regex)) || !out->append(pattern.bytes()) || !out->put8(0)) [[unlikely]] return no_memory();
  // (the options are kept in the order of the alphabet; those that only mean something to JavaScript are left out)
  for (const char c : StringView("ilmsux"))
    if (options.contains(c) && !out->put8(static_cast<uint8_t>(c))) [[unlikely]] return no_memory();
  return out->put8(0) || no_memory();
}

// --- Values

bool MongoParser::number(ByteBuffer* out, uint64_t type_at) {
  const bool negative = peek() == '-';
  if (negative || peek() == '+') {
    ++at_;
    skip_space();
  }
  const uint64_t from = at_;
  if (is_name_start(peek())) {
    const StringView name = word();
    if (name == StringView("Infinity")) return put_double(out, type_at, negative ? -__builtin_inf() : __builtin_inf());
    if (name == StringView("NaN")) return put_double(out, type_at, __builtin_nan(""));
    at_ = from;
    return bad("expected a number");
  }
  if (peek() == '0' && (peek(1) | 32) >= 'a' && StringView("xob").contains(static_cast<char>(peek(1) | 32))) {
    const uint32_t base = (peek(1) | 32) == 'x' ? 16 : (peek(1) | 32) == 'o' ? 8 : 2;
    at_ += 2;
    uint64_t v = 0;
    const uint64_t digits = at_;
    for (; !at_end() && is_name(text_[at_]); ++at_) {
      const int digit = hex_value(text_[at_]);
      if (digit < 0 || static_cast<uint32_t>(digit) >= base || v > (uint64_t{INT64_MAX} - 15) / base) return bad("this is not a number that can be held");
      v = v * base + static_cast<uint32_t>(digit);
    }
    if (at_ == digits) return bad("expected a number");
    return put_int(out, type_at, negative ? -static_cast<int64_t>(v) : static_cast<int64_t>(v));
  }
  bool whole = true;
  while (is_digit(peek())) ++at_;
  if (peek() == '.') {
    whole = false;
    ++at_;
    while (is_digit(peek())) ++at_;
  }
  if ((peek() | 32) == 'e' && (is_digit(peek(1)) || ((peek(1) == '+' || peek(1) == '-') && is_digit(peek(2))))) {
    whole = false;
    at_ += 2;
    while (is_digit(peek())) ++at_;
  }
  const StringView text = text_.substr(from, at_ - from);
  if (text.empty() || is_name(peek())) return bad("expected a number");
  if (whole) {
    int64_t v;
    if (!negative && parse_int64(text, &v)) return put_int(out, type_at, v);
    uint64_t magnitude;
    if (negative && text.parse_uint(&magnitude) && magnitude != 0 && magnitude <= uint64_t{1} << 63) return put_int(out, type_at, static_cast<int64_t>(0 - magnitude));
    if (negative && text == StringView("0")) return put_double(out, type_at, -0.0);
  }
  double d;
  if (!script::parse_decimal(text, &d)) return bad("expected a number");
  return put_double(out, type_at, negative ? -d : d);
}

bool MongoParser::regex(ByteBuffer* out, uint64_t type_at) {
  const uint64_t from = ++at_;
  bool in_class = false;
  for (;; ++at_) {
    if (at_end() || text_[at_] == '\n') return bad("the regular expression is not closed");
    const char c = text_[at_];
    if (c == '\\') {
      ++at_;
      if (at_end() || text_[at_] == '\n') return bad("the regular expression is not closed");
    } else if (c == '[') {
      in_class = true;
    } else if (c == ']') {
      in_class = false;
    } else if (c == '/' && !in_class) {
      break;
    }
  }
  const StringView pattern = text_.substr(from, at_ - from);
  ++at_;
  return put_regex(out, type_at, pattern, word());
}

bool MongoParser::parameter(ByteBuffer* out, uint64_t type_at) {
  ++at_;
  if (next_param_ >= params_.size()) return bad("there is no value for this parameter marker (?)");
  const DbParam& p = params_[next_param_++];
  switch (p.kind) {
    case DbParam::Kind::Null: return put(out, type_at, BsonType::Null, ConstByteView());
    case DbParam::Kind::Boolean: {
      const uint8_t b = p.boolean;
      return put(out, type_at, BsonType::Boolean, ConstByteView(&b, 1));
    }
    case DbParam::Kind::Integer: return put_int(out, type_at, p.integer);
    case DbParam::Kind::Real: return put_double(out, type_at, p.real);
    case DbParam::Kind::Text: return put_text(out, type_at, BsonType::String, p.text);
    case DbParam::Kind::Bytes: return put_binary(out, type_at, 0, p.bytes);
  }
  return bad("a parameter of an unknown kind");
}

// What goes between the brackets of Date(...): nothing (now), a text, milliseconds, another date, or the parts of one with the month from 0.
bool MongoParser::date(const BsonValue& arguments, int64_t* ms) {
  const uint32_t count = bson_count(arguments);
  if (count == 0) {
    wants_time_ = wants_time_ || !clock_.known;
    *ms = clock_.now;
    return true;
  }
  BsonValue first;
  (void)argument(arguments, 0, &first);
  if (count == 1) {
    if (first.type == BsonType::String) return parse_iso_date(first.string(), ms) || bad("this is not a date: write it as 2024-05-06T07:08:09Z");
    return first.get_int(ms) || bad("a date is made from a text or a number of milliseconds");
  }
  int64_t parts[7] = {0, 0, 1, 0, 0, 0, 0};
  BsonReader reader(arguments);
  BsonElement e;
  for (uint32_t i = 0; reader.next(&e); ++i)
    if (i >= 7 || !e.value.get_int(&parts[i]) || parts[i] > 100000000 || parts[i] < -100000000) return bad("a date is made from at most seven whole numbers");
  if (parts[0] >= 0 && parts[0] < 100) parts[0] += 1900;   // (as JavaScript has it)
  *ms = date_from_parts(parts[0], parts[1] + 1, parts[2], parts[3], parts[4], parts[5], parts[6]);
  return true;
}

// Name(...), with or without `new` in front: the caller has read the name and sees a bracket.
bool MongoParser::constructed(StringView name, ByteBuffer* out, uint64_t type_at) {
  if (constructors_ >= kMaxConstructors) return bad("these calls are nested too deeply");
  const uint64_t name_at = at_;
  ++at_;
  ByteBuffer list(allocator_);
  ++constructors_;
  const bool read = values(')', &list);
  --constructors_;
  if (!read) return false;
  const BsonValue arguments{BsonType::Array, list.view()};
  const uint32_t count = bson_count(arguments);
  BsonValue first, second;
  (void)argument(arguments, 0, &first);
  (void)argument(arguments, 1, &second);
  auto is = [&](const char* a, const char* b = "") { return name == StringView(a) || (b[0] && name == StringView(b)); };
  ByteBuffer bytes(allocator_);
  int64_t n = 0, m = 0;

  if (is("ObjectId", "ObjectID")) {
    if (count == 0) {
      uint8_t id[12] = {};
      wants_time_ = wants_time_ || !clock_.known;
      if (clock_.known && !new_object_id(clock_, id)) return bad("there are no random numbers to make an ObjectId from: write one out");
      return put(out, type_at, BsonType::ObjectId, ConstByteView(id, 12));
    }
    if (count != 1 || first.type != BsonType::String || first.string().size() != 24 || !parse_hex(first.string(), &bytes)) return bad("an ObjectId is 24 hex digits: ObjectId(\"...\")");
    return put(out, type_at, BsonType::ObjectId, bytes.view());
  }
  if (is("ISODate", "Date")) return date(arguments, &n) && put_int64(out, type_at, BsonType::Date, n);
  if (is("NumberInt", "Int32") || is("NumberLong", "Long")) {
    const bool narrow = is("NumberInt", "Int32");
    if (count > 1) return bad("this takes one number");
    if (count == 1 && !(first.type == BsonType::String ? parse_int64(first.string(), &n) : first.get_int(&n))) return bad("this is not a whole number that fits");
    if (!narrow) return put_int64(out, type_at, BsonType::Int64, n);
    if (n < INT32_MIN || n > INT32_MAX) return bad("this number does not fit in 32 bits");
    return put_int(out, type_at, n);
  }
  if (is("NumberDecimal", "Decimal128")) {
    String text(allocator_);
    if (count > 1 || (count == 1 && first.type != BsonType::String && !first.get_int(&n) && first.type != BsonType::Double)) return bad("this takes one number");
    if (count == 0 ? !text.assign("0") : !append_plain(&text, first)) [[unlikely]] return no_memory();
    return put_decimal(out, type_at, text.view());
  }
  if (is("Double")) {
    double d = 0;
    if (count != 1 || !(first.type == BsonType::String ? script::string_to_number(first.string(), &d) : first.get_double(&d))) return bad("this takes one number");
    return put_double(out, type_at, d);
  }
  if (is("UUID", "GUID")) {
    if (count == 0) {
      uint8_t id[16] = {};
      if (clock_.known && (!clock_.random || !clock_.random->fill(ByteView(id, 16)))) return bad("there are no random numbers to make a UUID from: write one out");
      wants_time_ = wants_time_ || !clock_.known;   // (only to know that this is not just a look at the text)
      id[6] = static_cast<uint8_t>((id[6] & 0x0F) | 0x40);   // version 4: random
      id[8] = static_cast<uint8_t>((id[8] & 0x3F) | 0x80);
      return put_binary(out, type_at, 4, ConstByteView(id, 16));
    }
    String digits(allocator_);
    for (const char c : first.string())
      if (c != '-' && !digits.push_back(c)) [[unlikely]] return no_memory();
    if (count != 1 || digits.size() != 32 || !parse_hex(digits.view(), &bytes)) return bad("a UUID is 32 hex digits: UUID(\"01234567-89ab-cdef-0123-456789abcdef\")");
    return put_binary(out, type_at, 4, bytes.view());
  }
  if (is("BinData", "HexData")) {
    if (count != 2 || !first.get_int(&n) || n < 0 || n > 255 || second.type != BsonType::String) return bad("this takes a kind (0 to 255) and a text");
    if (is("BinData") ? !parse_base64(second.string(), &bytes) : !parse_hex(second.string(), &bytes)) return bad(is("BinData") ? "this is not Base64" : "these are not pairs of hex digits");
    return put_binary(out, type_at, static_cast<uint8_t>(n), bytes.view());
  }
  if (is("Timestamp")) {
    if (count == 1 && first.is_document()) {
      BsonValue t, i;
      if (!bson_find(first, "t", &t) || !bson_find(first, "i", &i) || !t.get_int(&n) || !i.get_int(&m)) return bad("this takes {t: seconds, i: number}");
    } else if (count != 0 && (count != 2 || !first.get_int(&n) || !second.get_int(&m))) {
      return bad("this takes seconds and a number");
    }
    if (n < 0 || n > UINT32_MAX || m < 0 || m > UINT32_MAX) return bad("these numbers do not fit in 32 bits");
    return put_int64(out, type_at, BsonType::Timestamp, static_cast<int64_t>((static_cast<uint64_t>(n) << 32) | static_cast<uint64_t>(m)));
  }
  if (is("RegExp")) {
    if (count < 1 || count > 2 || first.type != BsonType::String || (count == 2 && second.type != BsonType::String)) return bad("this takes a pattern and its flags");
    return put_regex(out, type_at, first.string(), second.string());
  }
  if (is("Code")) {
    if (count < 1 || count > 2 || first.type != BsonType::String || (count == 2 && !second.is_document())) return bad("this takes the code as a text, and a document of its variables");
    if (count == 1) return put_text(out, type_at, BsonType::Code, first.string());
    const uint64_t total = 4 + first.bytes.size() + second.bytes.size();
    if (total > 0x7FFFFFFF) return bad("the text is too long");
    return (out->patch8(type_at, static_cast<uint8_t>(BsonType::CodeWithScope)) && out->put32(static_cast<uint32_t>(total)) && out->append(first.bytes) && out->append(second.bytes)) || no_memory();
  }
  if (is("Symbol", "BSONSymbol")) return count == 1 && first.type == BsonType::String ? put_text(out, type_at, BsonType::Symbol, first.string()) : bad("this takes a text");
  if (is("DBRef")) {
    BsonValue third;
    const bool with_database = argument(arguments, 2, &third);
    if (count < 2 || count > 3 || first.type != BsonType::String || (with_database && third.type != BsonType::String)) return bad("this takes a collection, an _id, and a database");
    if (!out->patch8(type_at, static_cast<uint8_t>(BsonType::Document))) [[unlikely]] return no_memory();
    BsonWriter w(out);
    const uint64_t start = w.begin();
    w.put("$ref", first);
    w.put("$id", second);
    if (with_database) w.put("$db", third);
    w.end(start);
    return w.ok() || no_memory();
  }
  if (is("MinKey") && count == 0) return put(out, type_at, BsonType::MinKey, ConstByteView());
  if (is("MaxKey") && count == 0) return put(out, type_at, BsonType::MaxKey, ConstByteView());
  at_ = name_at;
  return bad("there is no function of this name for values");
}

bool MongoParser::named(StringView name, ByteBuffer* out, uint64_t type_at) {
  const uint64_t behind = at_;
  skip_space();
  if (name == StringView("new")) {
    const StringView type = word();
    skip_space();
    if (type.empty() || peek() != '(') return bad("expected a type and its values after new");
    return constructed(type, out, type_at);
  }
  if (peek() == '(') return constructed(name, out, type_at);
  at_ = behind;
  const uint8_t yes = 1, no = 0;
  if (name == StringView("true")) return put(out, type_at, BsonType::Boolean, ConstByteView(&yes, 1));
  if (name == StringView("false")) return put(out, type_at, BsonType::Boolean, ConstByteView(&no, 1));
  if (name == StringView("null")) return put(out, type_at, BsonType::Null, ConstByteView());
  if (name == StringView("undefined")) return put(out, type_at, BsonType::Undefined, ConstByteView());
  if (name == StringView("NaN")) return put_double(out, type_at, __builtin_nan(""));
  if (name == StringView("Infinity")) return put_double(out, type_at, __builtin_inf());
  if (name == StringView("MinKey")) return put(out, type_at, BsonType::MinKey, ConstByteView());
  if (name == StringView("MaxKey")) return put(out, type_at, BsonType::MaxKey, ConstByteView());
  at_ = behind - name.size();
  return bad("expected a value (texts need quotes, and there are no variables or functions here)");
}

// Any value that does not hold others.
bool MongoParser::scalar(ByteBuffer* out, uint64_t type_at) {
  const char c = peek();
  if (c == '"' || c == '\'' || c == '`') {
    String text(allocator_);
    return quoted(&text) && put_text(out, type_at, BsonType::String, text.view());
  }
  if (is_digit(c) || c == '-' || c == '+' || c == '.') return number(out, type_at);
  if (c == '/') return regex(out, type_at);
  if (c == '?') return parameter(out, type_at);
  const StringView name = word();
  if (name.empty()) return bad("expected a value");
  return named(name, out, type_at);
}

bool MongoParser::key(ByteBuffer* out) {
  String name(allocator_);
  const char c = peek();
  if (c == '"' || c == '\'') {
    if (!quoted(&name)) return false;
  } else if (is_digit(c)) {
    while (is_digit(peek()))
      if (!name.push_back(text_[at_++])) [[unlikely]] return no_memory();
  } else {
    const StringView plain = word();
    if (plain.empty()) return bad("expected a name or '}'");
    if (!name.assign(plain)) [[unlikely]] return no_memory();
  }
  if (name.view().contains('\0')) return bad("a name cannot hold a zero byte");
  skip_space();
  if (!take(':')) return bad("expected ':' after a name");
  skip_space();
  return (out->append(name.view().bytes()) && out->put8(0)) || no_memory();
}

bool MongoParser::values(char close, ByteBuffer* out) {
  const uint64_t base = open_.count();
  Level top;
  top.start = out->size();
  top.close = close;
  top.array = true;
  if (!out->put32(0) || !open_.push_back(top)) [[unlikely]] return no_memory();
  for (;;) {
    Level& level = open_[open_.count() - 1];
    const bool outermost = open_.count() == base + 1;
    const bool only = outermost && close == 0;   // (the end of its line may be the end of the statement: that stays unread)
    if (!only) skip_space();
    if (only ? level.after_value : peek() == level.close) {   // the end of this one
      if (level.close) ++at_;
      const Level done = level;
      (void)open_.remove_at(open_.count() - 1);
      const uint64_t size = out->size() + 1 - done.start;
      if (size > 0x7FFFFFFF) return bad("the document is too large");
      if (!out->put8(0) || !out->patch32(done.start, static_cast<uint32_t>(size))) [[unlikely]] return no_memory();
      if (outermost) return true;
      if (!done.array && !unwrap(out, done.type_at, done.start)) return false;
      open_[open_.count() - 1].after_value = true;
      continue;
    }
    if (level.after_value) {
      if (!take(',')) return bad(level.close == ')' ? "expected ',' or ')'" : level.close == ']' ? "expected ',' or ']'" : "expected ',' or '}'");
      level.after_value = false;
      continue;
    }
    if (at_end()) return bad(level.close == ')' ? "expected ')'" : level.close == ']' ? "expected ']'" : "expected '}'");
    const uint64_t type_at = out->size();
    if (!out->put8(0)) [[unlikely]] return no_memory();
    if (level.array) {
      String index(allocator_);
      if (!index.append_uint(level.index++) || !out->append(index.view().bytes()) || !out->put8(0)) [[unlikely]] return no_memory();
    } else if (!key(out)) {
      return false;
    }
    if (peek() != '{' && peek() != '[') {
      if (!scalar(out, type_at)) return false;
      open_[open_.count() - 1].after_value = true;   // (`level` may have moved: a constructor has lists of its own)
      continue;
    }
    if (open_.count() >= kMaxBsonDepth) return bad("this is nested too deeply");
    Level inner;
    inner.array = text_[at_++] == '[';
    inner.close = inner.array ? ']' : '}';
    inner.type_at = type_at;
    inner.start = out->size();
    if (!out->patch8(type_at, static_cast<uint8_t>(inner.array ? BsonType::Array : BsonType::Document)) || !out->put32(0) || !open_.push_back(inner)) [[unlikely]] return no_memory();
  }
}

bool MongoParser::unwrap(ByteBuffer* out, uint64_t type_at, uint64_t start) {
  const ConstByteView document = out->view().subview(start);
  BsonReader reader(document);
  BsonElement first, second;
  if (!reader.next(&first) || !first.name.starts_with('$')) return true;
  const bool two = reader.next(&second);
  BsonElement more;
  if (two && reader.next(&more)) return true;
  auto is = [&](const char* name) { return !two && first.name == StringView(name); };
  const BsonValue v = first.value;
  const bool text = v.type == BsonType::String;
  // The values are views of what is about to be replaced: the new value is made aside, with its type in front.
  ByteBuffer made(allocator_);
  if (!made.put8(0)) [[unlikely]] return no_memory();
  ByteBuffer bytes(allocator_);
  int64_t n = 0, m = 0;
  bool ok = false;
  BsonValue a, b;

  if (is("$oid")) {
    if (!text || v.string().size() != 24 || !parse_hex(v.string(), &bytes)) return bad("$oid wants 24 hex digits");
    ok = put(&made, 0, BsonType::ObjectId, bytes.view());
  } else if (is("$date")) {
    if (!(text ? parse_iso_date(v.string(), &n) : v.get_int(&n))) return bad("$date wants a text like 2024-05-06T07:08:09Z or milliseconds");
    ok = put_int64(&made, 0, BsonType::Date, n);
  } else if (is("$numberInt") || is("$numberLong")) {
    const bool narrow = is("$numberInt");
    if (!text || !parse_int64(v.string(), &n) || (narrow && (n < INT32_MIN || n > INT32_MAX))) return bad("this wants a whole number, as a text");
    ok = narrow ? put_int(&made, 0, n) : put_int64(&made, 0, BsonType::Int64, n);
  } else if (is("$numberDouble")) {
    double d;
    if (!text || !parse_double(v.string(), &d)) return bad("$numberDouble wants a number, as a text");
    if (d == d && d - d == 0 && !script::string_to_number(v.string(), &d)) return bad("$numberDouble wants a number, as a text");   // (the more exact of the two)
    ok = put_double(&made, 0, d);
  } else if (is("$numberDecimal")) {
    if (!text) return bad("$numberDecimal wants a number, as a text");
    ok = put_decimal(&made, 0, v.string());
  } else if (is("$uuid")) {
    String digits(allocator_);
    for (const char c : v.string())
      if (c != '-' && !digits.push_back(c)) [[unlikely]] return no_memory();
    if (digits.size() != 32 || !parse_hex(digits.view(), &bytes)) return bad("$uuid wants 32 hex digits");
    ok = put_binary(&made, 0, 4, bytes.view());
  } else if (is("$binary") || (two && first.name == StringView("$binary") && second.name == StringView("$type"))) {
    const bool nested = v.is_document();
    if (nested) {
      if (!bson_find(v, "base64", &a) || !bson_find(v, "subType", &b)) return bad("$binary wants base64 and subType");
    } else {
      if (!two) return true;
      a = v, b = second.value;
    }
    ByteBuffer kind(allocator_);
    String digits(allocator_);
    if (!digits.assign(b.string()) || (digits.size() == 1 && !digits.insert(0, "0"))) [[unlikely]] return no_memory();
    if (a.type != BsonType::String || !parse_base64(a.string(), &bytes) || digits.size() != 2 || !parse_hex(digits.view(), &kind)) return bad("$binary wants Base64 and two hex digits");
    ok = put_binary(&made, 0, kind.view()[0], bytes.view());
  } else if (is("$timestamp")) {
    if (!bson_find(v, "t", &a) || !bson_find(v, "i", &b) || !a.get_int(&n) || !b.get_int(&m) || n < 0 || n > UINT32_MAX || m < 0 || m > UINT32_MAX) return bad("$timestamp wants t and i");
    ok = put_int64(&made, 0, BsonType::Timestamp, static_cast<int64_t>((static_cast<uint64_t>(n) << 32) | static_cast<uint64_t>(m)));
  } else if (is("$regularExpression")) {
    if (!bson_find(v, "pattern", &a) || a.type != BsonType::String || (bson_find(v, "options", &b) && b.type != BsonType::String)) return bad("$regularExpression wants pattern and options");
    ok = put_regex(&made, 0, a.string(), b.string());
  } else if (is("$dbPointer")) {
    if (!bson_find(v, "$ref", &a) || !bson_find(v, "$id", &b) || a.type != BsonType::String || b.type != BsonType::ObjectId) return bad("$dbPointer wants $ref and $id");
    ok = (made.patch8(0, static_cast<uint8_t>(BsonType::DbPointer)) && made.append(a.bytes) && made.append(b.bytes)) || no_memory();
  } else if (is("$symbol") && text) {
    ok = put_text(&made, 0, BsonType::Symbol, v.string());
  } else if (is("$code") && text) {
    ok = put_text(&made, 0, BsonType::Code, v.string());
  } else if (two && text && first.name == StringView("$code") && second.name == StringView("$scope") && second.value.is_document()) {
    ok = (made.patch8(0, static_cast<uint8_t>(BsonType::CodeWithScope)) && made.put32(static_cast<uint32_t>(4 + v.bytes.size() + second.value.bytes.size())) && made.append(v.bytes) &&
          made.append(second.value.bytes)) || no_memory();
  } else if (is("$minKey") || is("$maxKey")) {
    ok = put(&made, 0, is("$minKey") ? BsonType::MinKey : BsonType::MaxKey, ConstByteView());
  } else if (is("$undefined")) {
    ok = put(&made, 0, BsonType::Undefined, ConstByteView());
  } else {
    return true;   // (an operator: $gt, $in, $set, ...)
  }
  if (!ok) return false;
  out->truncate(start);
  return (out->patch8(type_at, made.view()[0]) && out->append(made.view().subview(1))) || no_memory();
}

// --- Statements

bool MongoParser::rest_of_line(String* out) {
  uint64_t end = at_;
  while (end < text_.size() && text_[end] != '\n' && text_[end] != ';') ++end;
  StringView rest = text_.substr(at_, end - at_);
  const uint64_t comment = rest.find(StringView("//"));
  if (comment != StringView::npos) rest = rest.first(comment);
  rest = rest.trimmed();
  if (rest.size() >= 2 && (rest[0] == '"' || rest[0] == '\'') && rest[rest.size() - 1] == rest[0]) rest = rest.substr(1, rest.size() - 2);
  if (rest.empty()) return bad("expected a name");
  at_ = end;
  return out->assign(rest) || no_memory();
}

// ".name" or ["name"] behind db or a collection. False (and nothing is read) when neither is there, or on a mistake.
bool MongoParser::path_part(String* part, bool* bracket) {
  const uint64_t before = at_;
  skip_space();
  part->clear();
  *bracket = peek() == '[';
  if (*bracket) {
    ++at_;
    skip_space();
    if (peek() != '"' && peek() != '\'' && peek() != '`') return bad("expected the name of a collection in quotes");
    if (!quoted(part)) return false;
    skip_space();
    return take(']') || bad("expected ']'");
  }
  if (peek() != '.') {
    at_ = before;
    return false;
  }
  ++at_;
  skip_space();
  const StringView name = word();
  if (name.empty()) return bad("expected a name after '.'");
  return part->assign(name) || no_memory();
}

bool MongoParser::one_call(StringView name, MongoStatement* out) {   // at its '('
  ++at_;
  MongoStatement::Call call{String(allocator_)};
  if (!call.name.assign(name)) [[unlikely]] return no_memory();
  call.begin = out->arguments.size();
  if (!values(')', &out->arguments)) return false;
  call.end = out->arguments.size();
  return out->calls.push_back(util::move(call)) || no_memory();
}

bool MongoParser::calls(MongoStatement* out) {
  String part(allocator_);
  bool bracket = false;
  auto append_path = [&](StringView name) { return ((out->collection.empty() || out->collection.push_back('.')) && out->collection.append(name)) || no_memory(); };
  bool any = false;
  while (path_part(&part, &bracket)) {
    any = true;
    const uint64_t behind = at_;
    if (!bracket) skip_space();
    if (bracket || peek() != '(') {
      at_ = behind;
      if (out->calls.count()) return bad("expected a call");
      if (part.empty()) return bad("a collection needs a name");
      if (!append_path(part.view())) return false;
      continue;
    }
    if (!one_call(part.view(), out)) return false;
    // db.getCollection("x") and db.getSiblingDB("y") only say what the calls after them are about.
    const bool collection = part.view() == StringView("getCollection"), database = part.view() == StringView("getSiblingDB");
    if (!out->collection.empty() || out->calls.count() != 1 || (!collection && !database)) continue;
    BsonValue name;
    const BsonValue arguments = out->arguments_of(out->calls[0]);
    if (bson_count(arguments) != 1 || !argument(arguments, 0, &name) || name.type != BsonType::String || name.string().empty()) return bad("expected one name in quotes");
    if (!(collection ? append_path(name.string()) : out->database.assign(name.string()) || no_memory())) return false;
    out->calls.clear();
    out->arguments.clear();
  }
  if (!error_.empty() || !memory_) return false;
  if (!any || (out->calls.count() == 0 && out->collection.empty() && !out->database.empty())) {   // (db.getSiblingDB("x") alone is a database, like db)
    out->kind = MongoStatement::Kind::Current;
    return true;
  }
  return out->calls.count() || bad("expected a call, such as .find({})");
}

bool MongoParser::statement(MongoStatement* out) {
  if (peek() == '{') {
    out->kind = MongoStatement::Kind::Command;
    MongoStatement::Call call{String(allocator_)};
    if (!values(0, &out->arguments)) return false;
    call.end = out->arguments.size();
    if (!out->calls.push_back(util::move(call))) [[unlikely]] return no_memory();
    BsonValue command;
    return (argument(out->command(), 0, &command) && command.is_document() && bson_count(command) > 0) || bad("a command is a document with the command's name first: {\"ping\": 1}");
  }
  const uint64_t from = at_;
  const StringView name = word();
  if (name == StringView("db")) return calls(out);
  if (name == StringView("show") || name == StringView("use")) {
    out->kind = name == StringView("show") ? MongoStatement::Kind::Show : MongoStatement::Kind::Use;
    return rest_of_line(&out->name);
  }
  at_ = from;
  return bad("expected db.collection.find(...) or another call on db, show dbs, show collections, use <database>, or a {\"command\": ...}");
}

MongoParser::Result MongoParser::next(const MongoClock& clock, MongoStatement* out) {
  if (!memory_) [[unlikely]] return Result::NoMemory;
  if (!error_.empty()) return Result::Bad;
  out->clear();
  do skip_space(); while (take(';'));
  if (at_end()) return Result::End;
  const uint64_t from = at_, param = next_param_;
  clock_ = clock;
  wants_time_ = false;
  bool ok = statement(out);
  if (ok) {   // it ends with ';', or with its line
    bool line = false;
    skip_space(&line);
    if (!line && !at_end() && peek() != ';') ok = bad("expected the end of the statement");
  }
  if (!memory_) [[unlikely]] return Result::NoMemory;
  if (!ok) return Result::Bad;
  if (!wants_time_) return Result::Statement;
  at_ = from;
  next_param_ = param;
  out->clear();
  return Result::WantsTime;
}

}  // namespace database::mongo
