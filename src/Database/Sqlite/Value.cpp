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

#include "Database/Sqlite/Value.hpp"
#include "Database/Sqlite/Numeric.hpp"
#include "ObjectContainer/Hashing.hpp"

namespace database::sqlite {

bool SharedBytes::create(allocators::IAllocator& allocator, uint64_t size) {
  release();
  if (size > kMaxValueBytes + 4096) [[unlikely]] return false;
  void* memory = allocator.allocate((sizeof(Head) + size + 15) & ~uint64_t{15});
  if (!memory) [[unlikely]] return false;
  head_ = new (memory) Head{&allocator, size, 1};
  return true;
}

void SharedBytes::release() {
  Head* head = head_;
  head_ = nullptr;
  if (head && --head->references == 0) head->allocator->deallocate(head);
}

bool Value::copy(allocators::IAllocator& allocator, ValueType type, StringView v) {
  if (v.empty()) {
    borrow(type, StringView("", 0));
    return true;
  }
  SharedBytes bytes;
  if (!bytes.create(allocator, v.size())) [[unlikely]] return false;
  (void)bytes.bytes().copy_from(v.bytes());
  share(type, bytes, 0, v.size());
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Conversions

bool append_value_text(String* out, const Value& v) {
  switch (v.type()) {
    case ValueType::Null: return true;
    case ValueType::Integer: return out->append_int(v.integer());
    case ValueType::Real: return append_real(out, v.real());
    default: return out->append(v.text());
  }
}

bool value_text(const Value& v, String* scratch, StringView* out, TextEncoding encoding) {
  if (v.is_blob() && encoding != TextEncoding::Utf8) {
    scratch->clear();
    if (!utf16_to_utf8(v.bytes(), encoding == TextEncoding::Utf16Be, scratch)) [[unlikely]] return false;
    *out = scratch->view();
    return true;
  }
  if (v.has_bytes()) {
    *out = v.text();
    return true;
  }
  scratch->clear();
  if (!append_value_text(scratch, v)) [[unlikely]] return false;
  *out = scratch->view();
  return true;
}

bool make_text(allocators::IAllocator& allocator, Value* v) {
  if (v->is_null() || v->is_text()) return true;
  if (v->is_blob()) {
    v->relabel(ValueType::Text);
    return true;
  }
  String text(allocator);
  return append_value_text(&text, *v) && v->copy_text(allocator, text.view());
}

int64_t value_integer(const Value& v) {
  switch (v.type()) {
    case ValueType::Null: return 0;
    case ValueType::Integer: return v.integer();
    case ValueType::Real: return real_to_integer(v.real());
    default: {
      int64_t out;
      (void)read_integer(v.text(), &out);
      return out;
    }
  }
}

double value_real(const Value& v) {
  switch (v.type()) {
    case ValueType::Null: return 0;
    case ValueType::Integer: return static_cast<double>(v.integer());
    case ValueType::Real: return v.real();
    default: {
      double out;
      (void)read_real(v.text(), &out);
      return out;
    }
  }
}

namespace {
// The text of a number that is in a blob: its bytes are text in the encoding of the database.
struct NumberBytes {
  char wide[400];
  StringView text;
  NumberBytes(const Value& v, TextEncoding encoding) : text(v.text()) {
    if (!v.is_blob() || encoding == TextEncoding::Utf8) return;
    const ConstByteView bytes = v.bytes();
    const uint64_t high = encoding == TextEncoding::Utf16Be ? 0 : 1;
    uint64_t n = 0;
    for (uint64_t i = 0; i + 1 < bytes.size() && n < sizeof wide && bytes[i + high] == 0; i += 2) wide[n++] = static_cast<char>(bytes[i + 1 - high]);
    text = StringView(wide, n);
  }
};
}  // namespace

int64_t value_integer(const Value& v, TextEncoding encoding) {
  if (!v.is_blob() || encoding == TextEncoding::Utf8) return value_integer(v);
  const NumberBytes bytes(v, encoding);
  return value_integer(Value::borrowed_text(bytes.text));
}

double value_real(const Value& v, TextEncoding encoding) {
  if (!v.is_blob() || encoding == TextEncoding::Utf8) return value_real(v);
  const NumberBytes bytes(v, encoding);
  return value_real(Value::borrowed_text(bytes.text));
}

Value numeric_operand(const Value& v, TextEncoding encoding) {
  if (!v.has_bytes()) return v;
  const NumberBytes bytes(v, encoding);
  double r;
  int64_t i;
  const NumberText kind = read_real(bytes.text, &r);
  if (static_cast<int>(kind) <= 0) {
    if (kind == NumberText::None && static_cast<int>(read_integer(bytes.text, &i)) <= 1) return Value::of(i);
    return Value::of_real(r);
  }
  if (kind == NumberText::Integer && read_integer(bytes.text, &i) == IntegerText::Whole) return Value::of(i);
  return Value::of_real(r);
}

bool value_truth(const Value& v, bool null_result, TextEncoding encoding) {
  if (v.type() == ValueType::Integer) return v.integer() != 0;
  if (v.is_null()) return null_result;
  return value_real(v.is_blob() && encoding != TextEncoding::Utf8 ? numeric_operand(v, encoding) : v) != 0.0;
}

namespace {
// A real number that is a whole one becomes it.
void integer_affinity(Value* v) {
  if (v->type() != ValueType::Real) return;
  const double r = v->real();
  const int64_t i = real_to_integer(r);
  if (static_cast<double>(i) == r && i > INT64_MIN && i < INT64_MAX) v->set_integer(i);
}

void numeric_affinity(Value* v, bool try_integer) {
  double r;
  const NumberText kind = read_real(v->text(), &r);
  if (static_cast<int>(kind) <= 0) return;
  if (kind == NumberText::Integer) {
    const int64_t whole = real_to_integer(r);
    int64_t i;
    if (real_is_integer(r, whole)) return v->set_integer(whole);
    if (read_integer(v->text(), &i) == IntegerText::Whole) return v->set_integer(i);
  }
  v->set_real(r);
  if (try_integer) integer_affinity(v);
}
}  // namespace

bool apply_affinity(allocators::IAllocator& allocator, Value* v, Affinity affinity) {
  switch (affinity) {
    case Affinity::None:
    case Affinity::Blob: return true;
    case Affinity::Text: return !v->is_number() || make_text(allocator, v);
    default: break;
  }
  if (v->is_text()) numeric_affinity(v, true);
  if (affinity != Affinity::Real) {
    integer_affinity(v);
  } else if (v->type() == ValueType::Integer) {
    v->set_real(static_cast<double>(v->integer()));
  }
  return true;
}

void apply_comparison_numeric(Value* v) {
  if (v->is_text()) numeric_affinity(v, false);
}

bool cast_value(allocators::IAllocator& allocator, Value* v, Affinity affinity, TextEncoding encoding) {
  if (v->is_null()) return true;
  if (affinity != Affinity::Text) v->mark_json(false);   // (text that is cast to text stays what it is, JSON too)
  switch (affinity) {
    case Affinity::None: return true;
    case Affinity::Blob:
      if (v->is_blob()) return true;
      if (!make_text(allocator, v)) [[unlikely]] return false;
      if (encoding != TextEncoding::Utf8) {
        ByteBuffer wide(allocator);
        return utf8_to_utf16(v->text(), encoding == TextEncoding::Utf16Be, &wide) && v->copy(allocator, ValueType::Blob, StringView(wide.view()));
      }
      v->relabel(ValueType::Blob);
      return true;
    case Affinity::Text:
      if (v->is_blob() && encoding != TextEncoding::Utf8) {
        String text(allocator);
        return utf16_to_utf8(v->bytes(), encoding == TextEncoding::Utf16Be, &text) && v->copy_text(allocator, text.view());
      }
      return make_text(allocator, v);
    case Affinity::Numeric: {
      if (!v->has_bytes()) return true;
      const NumberBytes bytes(*v, encoding);
      double r;
      int64_t i;
      const NumberText kind = read_real(bytes.text, &r);
      if ((kind == NumberText::None || kind == NumberText::Integer) && static_cast<int>(read_integer(bytes.text, &i)) <= 1) {
        v->set_integer(i);
        return true;
      }
      i = real_to_integer(r);
      if (real_is_integer(r, i)) v->set_integer(i);
      else v->set_real(r);
      return true;
    }
    case Affinity::Integer: case Affinity::Real:
      if (v->is_blob() && encoding != TextEncoding::Utf8) *v = numeric_operand(*v, encoding);
      if (affinity == Affinity::Integer) v->set_integer(value_integer(*v));
      else v->set_real(value_real(*v));
      return true;
  }
  return true;
}

Affinity affinity_of_type(StringView declared) {
  Affinity found = Affinity::Numeric;
  uint32_t h = 0;
  for (char c : declared) {
    h = (h << 8) + static_cast<uint8_t>(lower(c));
    constexpr auto word = [](const char* w) { return (uint32_t{static_cast<uint8_t>(w[0])} << 24) | (uint32_t{static_cast<uint8_t>(w[1])} << 16) | (uint32_t{static_cast<uint8_t>(w[2])} << 8) | static_cast<uint8_t>(w[3]); };
    if (h == word("char") || h == word("clob") || h == word("text")) found = Affinity::Text;
    else if (h == word("blob") && (found == Affinity::Numeric || found == Affinity::Real)) found = Affinity::Blob;
    else if ((h == word("real") || h == word("floa") || h == word("doub")) && found == Affinity::Numeric) found = Affinity::Real;
    else if ((h & 0xFFFFFF) == (word("xint") & 0xFFFFFF)) return Affinity::Integer;
  }
  return found;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Comparing

namespace {
int compare_bytes(StringView a, StringView b) {
  const uint64_t n = a.size() < b.size() ? a.size() : b.size();
  const int c = n ? __builtin_memcmp(a.data(), b.data(), n) : 0;
  if (c) return c;
  return a.size() < b.size() ? -1 : a.size() > b.size() ? 1 : 0;
}

// The bytes that a text has in UTF-16, one at a time.
class Utf16Bytes {
 public:
  Utf16Bytes(StringView text, bool big_endian) : text_(text), big_endian_(big_endian) {}
  // -1 at the end.
  int32_t next() {
    if (left_ == 0) {
      if (at_ >= text_.size()) return -1;
      uint32_t c = read_utf8(text_, &at_);
      if (c >= 0x10000) {
        c -= 0x10000;
        put(0xD800 + ((c >> 10) & 0x3FF));
        put(0xDC00 + (c & 0x3FF));
      } else {
        put(c);
      }
      position_ = 0;
    }
    --left_;
    return bytes_[position_++];
  }

 private:
  void put(uint32_t unit) {
    bytes_[left_ + (big_endian_ ? 0 : 1)] = static_cast<uint8_t>(unit >> 8);
    bytes_[left_ + (big_endian_ ? 1 : 0)] = static_cast<uint8_t>(unit);
    left_ += 2;
  }
  StringView text_;
  uint64_t at_ = 0;
  bool big_endian_;
  uint8_t bytes_[4] = {};
  uint32_t left_ = 0, position_ = 0;
};
}  // namespace

int compare_text(StringView a, StringView b, Collation collation, TextEncoding encoding) {
  switch (collation) {
    case Collation::NoCase: {
      const uint64_t n = a.size() < b.size() ? a.size() : b.size();
      for (uint64_t i = 0; i < n; ++i) {
        const int d = static_cast<int>(static_cast<uint8_t>(lower(a.data()[i]))) - static_cast<int>(static_cast<uint8_t>(lower(b.data()[i])));
        if (d) return d;
        if (!a.data()[i]) break;   // (SQLite looks no further than a NUL, only at the lengths)
      }
      return a.size() < b.size() ? -1 : a.size() > b.size() ? 1 : 0;
    }
    case Collation::RTrim: {
      while (a.ends_with(' ')) a = a.without_suffix(1);
      while (b.ends_with(' ')) b = b.without_suffix(1);
      return compare_bytes(a, b);
    }
    case Collation::Binary: break;
  }
  if (encoding == TextEncoding::Utf8) return compare_bytes(a, b);
  Utf16Bytes x(a, encoding == TextEncoding::Utf16Be), y(b, encoding == TextEncoding::Utf16Be);
  for (;;) {
    const int32_t p = x.next(), q = y.next();
    if (p != q) return p < q ? -1 : 1;
    if (p < 0) return 0;
  }
}

int compare_values(const Value& a, const Value& b, Collation collation, TextEncoding encoding) {
  const ValueType s = a.type(), t = b.type();
  if (s == ValueType::Integer && t == ValueType::Integer) return a.integer() < b.integer() ? -1 : a.integer() > b.integer() ? 1 : 0;
  const auto rank = [](ValueType v) { return v == ValueType::Real ? 1 : static_cast<int>(v); };   // (both kinds of number are one)
  if (rank(s) != rank(t)) return rank(s) < rank(t) ? -1 : 1;
  switch (s) {
    case ValueType::Null: return 0;
    case ValueType::Integer: return compare_integer_real(a.integer(), b.real());
    case ValueType::Real:
      if (t == ValueType::Integer) return -compare_integer_real(b.integer(), a.real());
      return a.real() < b.real() ? -1 : a.real() > b.real() ? 1 : 0;
    case ValueType::Text: return compare_text(a.text(), b.text(), collation, encoding);
    case ValueType::Blob: return compare_bytes(a.text(), b.text());
  }
  return 0;
}

StringView until_nul(StringView s) {
  for (uint64_t i = 0; i < s.size(); ++i)
    if (s[i] == '\0') return s.first(i);
  return s;
}

uint64_t hash_value(const Value& v, Collation collation, uint64_t seed) {
  switch (v.type()) {
    case ValueType::Null: return mix_hash(seed + 1);
    case ValueType::Integer: return mix_hash(seed ^ real_bits(static_cast<double>(v.integer())));
    case ValueType::Real: return mix_hash(seed ^ real_bits(v.real() == 0 ? 0.0 : v.real()));
    default: break;
  }
  StringView text = v.text();
  const bool fold = v.is_text() && collation == Collation::NoCase;
  if (v.is_text() && collation == Collation::RTrim)
    while (text.ends_with(' ')) text = text.without_suffix(1);
  uint64_t h = seed ^ 0xCBF29CE484222325ull ^ (v.is_text() ? 0 : 0x55);
  if (fold) {
    const uint64_t length = text.size();
    text = until_nul(text);
    h ^= length << 1;
  }
  for (char c : text) h = (h ^ static_cast<uint8_t>(fold ? lower(c) : c)) * 0x100000001B3ull;
  return mix_hash(h);
}

bool find_collation(StringView name, Collation* out) {
  static constexpr Collation kAll[] = {Collation::Binary, Collation::NoCase, Collation::RTrim};
  for (const Collation c : kAll)
    if (same_name(name, collation_name(c))) {
      *out = c;
      return true;
    }
  return false;
}

const char* collation_name(Collation c) { return c == Collation::NoCase ? "NOCASE" : c == Collation::RTrim ? "RTRIM" : "BINARY"; }

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Unicode

uint32_t read_utf8(StringView text, uint64_t* at) {
  const uint64_t n = text.size();
  const auto byte = [&](uint64_t i) { return static_cast<uint8_t>(text.data()[i]); };   // (i < n wherever it is called)
  uint32_t c = byte((*at)++);
  if (c < 0xC0) return c;
  c = c < 0xE0 ? c & 0x1F : c < 0xF0 ? c & 0x0F : c < 0xF8 ? c & 0x07 : c < 0xFC ? c & 0x03 : c < 0xFE ? c & 0x01 : 0;
  while (*at < n && (byte(*at) & 0xC0) == 0x80) c = (c << 6) + (byte((*at)++) & 0x3F);
  if (c < 0x80 || (c & 0xFFFFF800) == 0xD800 || (c & 0xFFFFFFFE) == 0xFFFE) c = 0xFFFD;
  return c;
}

bool append_utf8(String* out, uint32_t c) {
  char b[4];
  uint32_t n;
  if (c < 0x80) {
    b[0] = static_cast<char>(c);
    n = 1;
  } else if (c < 0x800) {
    b[0] = static_cast<char>(0xC0 | (c >> 6));
    b[1] = static_cast<char>(0x80 | (c & 0x3F));
    n = 2;
  } else if (c < 0x10000) {
    b[0] = static_cast<char>(0xE0 | (c >> 12));
    b[1] = static_cast<char>(0x80 | ((c >> 6) & 0x3F));
    b[2] = static_cast<char>(0x80 | (c & 0x3F));
    n = 3;
  } else {
    b[0] = static_cast<char>(0xF0 | ((c >> 18) & 0x07));
    b[1] = static_cast<char>(0x80 | ((c >> 12) & 0x3F));
    b[2] = static_cast<char>(0x80 | ((c >> 6) & 0x3F));
    b[3] = static_cast<char>(0x80 | (c & 0x3F));
    n = 4;
  }
  return out->append(StringView(b, n));
}

bool utf16_to_utf8(ConstByteView text, bool big_endian, String* out) {
  const auto unit = [&](uint64_t i) { return big_endian ? (uint32_t{text[i]} << 8) | text[i + 1] : (uint32_t{text[i + 1]} << 8) | text[i]; };
  if (!out->reserve(out->size() + text.size() / 2)) [[unlikely]] return false;
  const uint64_t high = big_endian ? 0 : 1;
  for (uint64_t i = 0; i + 1 < text.size(); i += 2) {
    // Most text is ASCII: in runs.
    char plain[256];
    uint64_t n = 0;
    while (n < sizeof plain && i + 2 * n + 1 < text.size() && text[i + 2 * n + high] == 0 && text[i + 2 * n + 1 - high] < 0x80) {
      plain[n] = static_cast<char>(text[i + 2 * n + 1 - high]);
      ++n;
    }
    if (n) {
      if (!out->append(StringView(plain, n))) [[unlikely]] return false;
      i += 2 * n - 2;
      continue;
    }
    uint32_t c = unit(i);
    if (c >= 0xD800 && c < 0xE000 && i + 3 < text.size()) {   // (a lone surrogate is paired with whatever comes next, as SQLite does)
      const uint32_t d = unit(i + 2);
      c = (d & 0x3FF) + ((c & 0x3F) << 10) + (((c & 0x3C0) + 0x40) << 10);
      i += 2;
    } else if (c >= 0xD800 && c < 0xE000) {
      c = 0xFFFD;
    }
    if (!append_utf8(out, c)) [[unlikely]] return false;
  }
  return true;
}

bool utf8_to_utf16(StringView text, bool big_endian, ByteBuffer* out) {
  const auto put = [&](uint32_t u) { return big_endian ? out->put8(static_cast<uint8_t>(u >> 8)) && out->put8(static_cast<uint8_t>(u)) : out->put16(u); };
  for (uint64_t at = 0; at < text.size();) {
    const uint32_t c = read_utf8(text, &at);
    if (c < 0x10000) {
      if (!put(c)) [[unlikely]] return false;
    } else {
      const uint32_t d = c - 0x10000;
      if (!put(0xD800 + ((d >> 10) & 0x3FF)) || !put(0xDC00 + (d & 0x3FF))) [[unlikely]] return false;
    }
  }
  return true;
}

}  // namespace database::sqlite
