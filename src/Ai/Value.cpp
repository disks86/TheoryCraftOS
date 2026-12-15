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

#include "Ai/Value.hpp"
#include "Script/Number.hpp"

namespace ai {

namespace {
const Value kUndefined;
constexpr uint32_t kMaxDepth = 64;
constexpr double kInt64Limit = 9223372036854775808.0;      // 2^63
}  // namespace

Value Value::boolean(bool b) {
  Value v = of_kind(Kind::Bool);
  v.integer_ = b;
  return v;
}

Value Value::integer(int64_t i) {
  Value v = of_kind(Kind::Int);
  v.integer_ = i;
  return v;
}

Value Value::number(double d) {
  Value v = of_kind(Kind::Float);
  v.number_ = d;
  return v;
}

Value Value::with_node(Kind kind, allocators::IAllocator& allocator) {
  Value v;
  v.node_ = SharedPointer<Node>::make(allocator, allocator);
  if (v.node_) v.kind_ = kind;
  return v;
}

Value Value::text(allocators::IAllocator& allocator, StringView text) {
  Value v = with_node(Kind::Text, allocator);
  if (v.defined() && !v.node_->text.assign(text)) [[unlikely]] return Value();
  return v;
}
Value Value::array(allocators::IAllocator& allocator) { return with_node(Kind::Array, allocator); }
Value Value::object(allocators::IAllocator& allocator) { return with_node(Kind::Object, allocator); }

int64_t Value::as_int(int64_t fallback) const {
  if (kind_ == Kind::Int || kind_ == Kind::Bool) return integer_;
  if (kind_ == Kind::Float && number_ > -kInt64Limit && number_ < kInt64Limit) return static_cast<int64_t>(number_);
  return fallback;
}

double Value::as_number(double fallback) const {
  if (kind_ == Kind::Float) return number_;
  return kind_ == Kind::Int || kind_ == Kind::Bool ? static_cast<double>(integer_) : fallback;
}

bool Value::truthy() const {
  switch (kind_) {
    case Kind::Undefined:
    case Kind::Null: return false;
    case Kind::Bool:
    case Kind::Int: return integer_ != 0;
    case Kind::Float: return number_ != 0;
    default: return size() != 0;
  }
}

uint64_t Value::size() const {
  if (is_text()) return node_->text.size();
  return is_array() || is_object() ? node_->items.count() : 0;
}

const Value& Value::at(uint64_t index) const {
  if (!is_array() && !is_object()) return kUndefined;
  const Value* item = static_cast<const Node&>(*node_).items.get(index);
  return item ? *item : kUndefined;
}

StringView Value::key_at(uint64_t index) const { return is_object() && index < node_->keys.count() ? node_->keys[index].view() : StringView(); }

uint64_t Value::find(StringView key) const {
  if (is_object())
    for (uint64_t i = 0; i < node_->keys.count(); ++i)
      if (node_->keys[i].equals(key)) return i;
  return ~uint64_t{0};
}

const Value& Value::get(StringView key) const { return at(find(key)); }

bool Value::push(const Value& item) { return is_array() && node_->items.push_back(item); }

bool Value::set(StringView key, const Value& value) {
  if (!is_object()) return false;
  const uint64_t at = find(key);
  if (at != ~uint64_t{0}) {
    node_->items[at] = value;
    return true;
  }
  String name(node_->allocator);
  if (!name.assign(key) || !node_->keys.push_back(static_cast<String&&>(name))) [[unlikely]] return false;
  if (!node_->items.push_back(value)) [[unlikely]] {
    node_->keys.remove_at(node_->keys.count() - 1);
    return false;
  }
  return true;
}

bool Value::set_text(StringView key, StringView text) {
  if (!is_object()) return false;
  const Value v = Value::text(node_->allocator, text);
  return v.defined() && set(key, v);
}

bool Value::remove(StringView key) {
  const uint64_t at = find(key);
  return at != ~uint64_t{0} && node_->items.remove_at(at) && node_->keys.remove_at(at);
}

Value Value::copy(allocators::IAllocator& allocator) const {
  if (is_text()) return text(allocator, as_text());
  if (!is_array() && !is_object()) return *this;
  Value v = with_node(kind_, allocator);
  for (uint64_t i = 0; i < size(); ++i) {
    const Value item = at(i).copy(allocator);
    if (!(is_array() ? v.push(item) : v.set(key_at(i), item))) [[unlikely]] return Value();
  }
  return v;
}

bool Value::equals(const Value& other) const {
  if ((is_number() || is_bool()) && (other.is_number() || other.is_bool())) {
    return kind_ == Kind::Float || other.kind_ == Kind::Float ? as_number() == other.as_number() : integer_ == other.integer_;
  }
  if (kind_ != other.kind_) return false;
  if (is_text()) return as_text() == other.as_text();
  if (size() != other.size()) return false;
  for (uint64_t i = 0; i < size(); ++i)
    if (!at(i).equals(is_array() ? other.at(i) : other.get(key_at(i)))) return false;
  return true;
}

// ---- reading ---------------------------------------------------------------------------------------------------------------------------------------

namespace {

class JsonReader {
 public:
  JsonReader(allocators::IAllocator& allocator, StringView text) : allocator_(allocator), text_(text) {}

  bool value(Value* out, uint32_t depth = 0) {
    skip_blanks();
    char c;
    if (depth > kMaxDepth || !text_.try_get(at_, &c)) [[unlikely]] return false;
    if (c == '{' || c == '[') return container(c == '{', depth, out);
    if (c == '"') {
      String text(allocator_);
      if (!quoted(&text)) return false;
      *out = Value::text(allocator_, text);
      return out->defined();
    }
    if (word("true")) *out = Value::boolean(true);
    else if (word("false")) *out = Value::boolean(false);
    else if (word("null")) *out = Value::null();
    else return number(out);
    return true;
  }
  void skip_blanks() {
    char c;
    while (text_.try_get(at_, &c) && (c == ' ' || c == '\t' || c == '\n' || c == '\r')) ++at_;
  }
  uint64_t position() const { return at_; }
  bool at_end() const { return at_ == text_.size(); }

 private:
  bool take(char wanted) {
    skip_blanks();
    char c;
    if (!text_.try_get(at_, &c) || c != wanted) return false;
    ++at_;
    return true;
  }
  bool word(StringView w) {
    StringView here;
    if (!text_.try_substr(at_, w.size(), &here) || here != w) return false;
    at_ += w.size();
    return true;
  }
  bool container(bool object, uint32_t depth, Value* out) {
    ++at_;
    const char close = object ? '}' : ']';
    Value result = object ? Value::object(allocator_) : Value::array(allocator_);
    if (!result.defined()) [[unlikely]] return false;
    if (!take(close)) {
      do {
        Value item;
        String key(allocator_);
        if (object) {
          skip_blanks();
          if (!quoted(&key) || !take(':')) return false;
        }
        if (!value(&item, depth + 1) || !(object ? result.set(key, item) : result.push(item))) return false;
      } while (take(','));
      if (!take(close)) return false;
    }
    *out = result;
    return true;
  }
  bool hex4(uint32_t* out) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
      char c;
      if (!text_.try_get(at_, &c)) return false;
      ++at_;
      const uint32_t digit = static_cast<uint8_t>(c) - '0', letter = (static_cast<uint8_t>(c) | 0x20u) - 'a';
      if (digit < 10) v = v << 4 | digit;
      else if (letter < 6) v = v << 4 | (letter + 10);
      else return false;
    }
    *out = v;
    return true;
  }
  static bool append_code_point(uint32_t c, String* out) {
    char b[4];
    uint32_t n = 0;
    if (c < 0x80) b[n++] = static_cast<char>(c);
    else if (c < 0x800) b[n++] = static_cast<char>(0xC0 | c >> 6);
    else if (c < 0x10000) b[n++] = static_cast<char>(0xE0 | c >> 12), b[n++] = static_cast<char>(0x80 | (c >> 6 & 63));
    else b[n++] = static_cast<char>(0xF0 | c >> 18), b[n++] = static_cast<char>(0x80 | (c >> 12 & 63)), b[n++] = static_cast<char>(0x80 | (c >> 6 & 63));
    if (c >= 0x80) b[n++] = static_cast<char>(0x80 | (c & 63));
    return out->append(StringView(b, n));
  }
  bool quoted(String* out) {
    char c;
    if (!text_.try_get(at_, &c) || c != '"') return false;
    ++at_;
    for (;;) {
      uint64_t run = at_;
      while (text_.try_get(run, &c) && c != '"' && c != '\\' && static_cast<uint8_t>(c) >= 0x20) ++run;
      if (!out->append(text_.substr(at_, run - at_))) [[unlikely]] return false;
      at_ = run;
      if (!text_.try_get(at_, &c)) return false;
      ++at_;
      if (c == '"') return true;
      if (c == '\n' || c == '\t' || c == '\r') {      // (small models put real line breaks into their strings: taken as meant)
        if (!out->push_back(c)) [[unlikely]] return false;
        continue;
      }
      if (c != '\\' || !text_.try_get(at_, &c)) return false;
      ++at_;
      uint32_t code = 0;
      switch (c) {
        case 'n': code = '\n'; break;
        case 't': code = '\t'; break;
        case 'r': code = '\r'; break;
        case 'b': code = '\b'; break;
        case 'f': code = '\f'; break;
        case '"': case '\\': case '/': case '\'': code = static_cast<uint8_t>(c); break;
        case 'u':
          if (!hex4(&code)) return false;
          if (code - 0xD800u < 0x400u) {      // a surrogate pair; a half one becomes the replacement character
            const uint64_t back = at_;
            uint32_t low = 0;
            if (word("\\u") && hex4(&low) && low - 0xDC00u < 0x400u) {
              code = 0x10000 + ((code - 0xD800u) << 10) + (low - 0xDC00u);
            } else {
              at_ = back;
              code = 0xFFFD;
            }
          } else if (code - 0xDC00u < 0x400u) {
            code = 0xFFFD;
          }
          break;
        default: return false;
      }
      if (!append_code_point(code, out)) [[unlikely]] return false;
    }
  }
  bool number(Value* out) {
    const uint64_t start = at_;
    const bool negative = word("-");
    const uint64_t digits = at_;
    bool whole = true;
    char c;
    while (text_.try_get(at_, &c)) {
      const bool digit = static_cast<uint8_t>(c - '0') < 10, exponent = c == 'e' || c == 'E';
      if (!digit && c != '.' && !exponent && !(at_ > start && (c == '+' || c == '-'))) break;
      whole &= digit;
      ++at_;
    }
    const StringView text = text_.substr(digits, at_ - digits);
    uint64_t magnitude = 0;
    if (whole && text.parse_uint(&magnitude) && magnitude <= (uint64_t{1} << 63) - !negative) {
      *out = Value::integer(static_cast<int64_t>(negative ? 0 - magnitude : magnitude));
      return true;
    }
    double d = 0;
    if (text.empty() || static_cast<uint8_t>(text[0] - '0') >= 10 || !script::parse_decimal(text, &d)) return false;
    *out = Value::number(negative ? -d : d);
    return true;
  }

  allocators::IAllocator& allocator_;
  StringView text_;
  uint64_t at_ = 0;
};

bool new_line(const JsonStyle& style, uint32_t depth, String* out) {
  if (!style.indent) return true;
  if (!out->push_back('\n')) [[unlikely]] return false;
  for (uint32_t i = 0; i < style.indent * depth; ++i)
    if (!out->push_back(' ')) [[unlikely]] return false;
  return true;
}

bool write_value(const Value& v, const JsonStyle& style, uint32_t depth, String* out) {
  switch (v.kind()) {
    case Value::Kind::Undefined:
    case Value::Kind::Null: return out->append("null");
    case Value::Kind::Bool: return out->append(v.as_bool() ? "true" : "false");
    case Value::Kind::Int: return out->append_int(v.as_int());
    case Value::Kind::Float: {
      const double d = v.as_number();
      if (d != d || d - d != 0) return out->append("null");      // (JSON has no NaN or infinity)
      String digits(out->allocator());
      script::number_to_string(d, &digits);
      // (a whole double keeps its point, as Python writes it)
      return out->append(digits) && (digits.view().contains('.') || digits.view().contains('e') || out->append(".0"));
    }
    case Value::Kind::Text: return write_json_text(v.as_text(), out);
    default: break;
  }
  if (depth > kMaxDepth) [[unlikely]] return false;
  const bool object = v.is_object();
  if (!out->push_back(object ? '{' : '[')) [[unlikely]] return false;
  for (uint64_t i = 0; i < v.size(); ++i) {
    if (i && !out->append(style.spaces && !style.indent ? ", " : ",")) [[unlikely]] return false;
    if (!new_line(style, depth + 1, out)) [[unlikely]] return false;
    if (object && (!write_json_text(v.key_at(i), out) || !out->append(style.spaces || style.indent ? ": " : ":"))) [[unlikely]] return false;
    if (!write_value(v.at(i), style, depth + 1, out)) [[unlikely]] return false;
  }
  return (v.size() == 0 || new_line(style, depth, out)) && out->push_back(object ? '}' : ']');
}

}  // namespace

Value parse_json_prefix(allocators::IAllocator& allocator, StringView text, uint64_t* used) {
  JsonReader reader(allocator, text);
  Value v;
  const bool ok = reader.value(&v);
  *used = ok ? reader.position() : 0;
  return ok ? v : Value();
}

Value parse_json(allocators::IAllocator& allocator, StringView text) {
  JsonReader reader(allocator, text);
  Value v;
  if (!reader.value(&v)) return Value();
  reader.skip_blanks();
  return reader.at_end() ? v : Value();
}

bool write_json_text(StringView text, String* out) {
  constexpr char kHex[] = "0123456789abcdef";
  if (!out->push_back('"')) [[unlikely]] return false;
  uint64_t done = 0;
  for (uint64_t i = 0; i <= text.size(); ++i) {
    const uint8_t c = i < text.size() ? static_cast<uint8_t>(text[i]) : 0;
    if (i < text.size() && c >= 0x20 && c != '"' && c != '\\') continue;
    if (!out->append(text.substr(done, i - done))) [[unlikely]] return false;
    done = i + 1;
    if (i == text.size()) break;
    char escape[6] = {'\\', 'u', '0', '0', kHex[c >> 4], kHex[c & 15]};
    uint32_t length = 6;
    const char letter = c == '\n' ? 'n' : c == '\t' ? 't' : c == '\r' ? 'r' : c == '"' ? '"' : c == '\\' ? '\\' : '\0';
    if (letter) escape[1] = letter, length = 2;
    if (!out->append(StringView(escape, length))) [[unlikely]] return false;
  }
  return out->push_back('"');
}

bool write_json(const Value& value, const JsonStyle& style, String* out) { return write_value(value, style, 0, out); }

}  // namespace ai
