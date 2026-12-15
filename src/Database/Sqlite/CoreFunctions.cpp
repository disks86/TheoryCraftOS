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

// The functions for texts, numbers and values, and the list in which all functions are found.
#include "Database/Sqlite/Engine.hpp"
#include "Database/Sqlite/Format.hpp"
#include "Database/Sqlite/Functions.hpp"
#include "Database/Sqlite/Numeric.hpp"
#include "Database/Sqlite/SharedFile.hpp"

namespace database::sqlite {

namespace {

bool is_continuation(char c) { return (static_cast<uint8_t>(c) & 0xC0) == 0x80; }

// How many bytes the character at `at` takes.
uint64_t character_bytes(StringView s, uint64_t at) {
  uint64_t n = 1;
  if (static_cast<uint8_t>(s[at]) >= 0xC0)
    while (at + n < s.size() && is_continuation(s[at + n])) ++n;
  return n;
}
uint64_t count_characters(StringView s) {
  uint64_t n = 0;
  for (uint64_t at = 0; at < s.size(); at += character_bytes(s, at)) ++n;
  return n;
}

// An argument as text. The text lives as long as the argument and this do.
struct TextArgument {
  explicit TextArgument(Call& c) : scratch(c.allocator), encoding(c.engine.encoding()) {}
  String scratch;
  TextEncoding encoding;
  StringView text;
  [[nodiscard]] bool load(const Value& v) { return value_text(v, &scratch, &text, encoding); }
};

Value as_number(const Value& v) {
  Value n = v;
  if (n.is_text()) apply_comparison_numeric(&n);
  return n;
}

bool fn_abs(Call& c) {
  const Value& v = c.arg(0);
  if (v.is_null()) return true;
  if (v.type() == ValueType::Integer) {
    if (v.integer() == INT64_MIN) return c.fail("integer overflow");
    c.result.set_integer(v.integer() < 0 ? -v.integer() : v.integer());
    return true;
  }
  const double r = value_real(v, c.engine.encoding());
  c.result.set_real(r < 0 ? -r : r);
  return true;
}

bool fn_sign(Call& c) {
  const Value n = as_number(c.arg(0));
  if (!n.is_number()) return true;
  const double r = value_real(n);
  c.result.set_integer((r > 0) - (r < 0));
  return true;
}

bool fn_char(Call& c) {
  String s(c.allocator);
  for (const Value& v : c.arguments) {
    const int64_t x = value_integer(v, c.engine.encoding());
    uint32_t u = x < 0 || x > 0x10FFFF ? 0xFFFD : static_cast<uint32_t>(x);
    char bytes[4];
    uint32_t n;
    if (u < 0x80) {
      bytes[0] = static_cast<char>(u);
      n = 1;
    } else if (u < 0x800) {
      bytes[0] = static_cast<char>(0xC0 | u >> 6);
      n = 2;
    } else if (u < 0x10000) {
      bytes[0] = static_cast<char>(0xE0 | u >> 12);
      n = 3;
    } else {
      bytes[0] = static_cast<char>(0xF0 | u >> 18);
      n = 4;
    }
    for (uint32_t i = n; i-- > 1; u >>= 6) bytes[i] = static_cast<char>(0x80 | (u & 0x3F));
    if (!s.append(StringView(bytes, n))) [[unlikely]] return false;
  }
  return c.give_text(s);
}

// concat() and concat_ws(): data 1 with a separator.
bool fn_concat(Call& c) {
  TextArgument separator(c);
  if (c.info.data) {
    if (c.arg(0).is_null()) return true;
    if (!separator.load(c.arg(0))) [[unlikely]] return false;
  }
  String s(c.allocator);
  for (uint64_t i = c.info.data; i < c.count(); ++i) {
    if (c.arg(i).is_null() || (c.arg(i).has_bytes() && c.arg(i).bytes().empty())) continue;   // (an empty text is left out like NULL)
    if ((!s.empty() && !s.append(separator.text)) || !append_value_text(&s, c.arg(i))) [[unlikely]] return false;
    if (s.size() > kMaxValueBytes) [[unlikely]] return c.fault.set(Code::TooBig);
  }
  return c.give_text(s);
}

bool fn_hex(Call& c) {
  TextArgument t(c);
  ByteBuffer wide(c.allocator);
  t.encoding = TextEncoding::Utf8;   // (a blob's bytes as they are)
  if (!t.load(c.arg(0))) [[unlikely]] return false;
  ConstByteView bytes = t.text.bytes();
  if (c.arg(0).is_text() && c.engine.encoding() != TextEncoding::Utf8) {
    if (!utf8_to_utf16(t.text, c.engine.encoding() == TextEncoding::Utf16Be, &wide)) [[unlikely]] return false;
    bytes = wide.view();
  }
  static constexpr char kDigits[] = "0123456789ABCDEF";
  String s(c.allocator);
  if (bytes.size() > kMaxValueBytes / 2) [[unlikely]] return c.fault.set(Code::TooBig);
  if (!s.reserve(bytes.size() * 2)) [[unlikely]] return false;
  for (uint8_t b : bytes)
    if (!s.push_back(kDigits[b >> 4]) || !s.push_back(kDigits[b & 15])) [[unlikely]] return false;
  return c.give_text(s);
}

bool fn_unhex(Call& c) {
  TextArgument t(c), skip(c);
  if (c.arg(0).is_null() || (c.count() > 1 && c.arg(1).is_null())) return true;
  if (!t.load(c.arg(0)) || (c.count() > 1 && !skip.load(c.arg(1)))) [[unlikely]] return false;
  String out(c.allocator);
  const StringView s = until_nul(t.text);
  for (uint64_t i = 0; i < s.size();) {
    const int32_t high = hex_digit(s[i]);
    if (high >= 0) {   // (what may be passed over stands between the pairs only)
      const int32_t low = i + 1 < s.size() ? hex_digit(s[i + 1]) : -1;
      if (low < 0) return true;
      if (!out.push_back(static_cast<char>(high << 4 | low))) [[unlikely]] return false;
      i += 2;
      continue;
    }
    const uint64_t n = character_bytes(s, i);
    bool known = false;
    for (uint64_t k = 0; k < skip.text.size() && !known; k += character_bytes(skip.text, k))
      known = skip.text.substr(k, character_bytes(skip.text, k)).equals(s.substr(i, n));
    if (!known) return true;
    i += n;
  }
  return c.result.copy(c.allocator, ValueType::Blob, out.view());
}

bool fn_instr(Call& c) {
  const Value& hay = c.arg(0);
  const Value& needle = c.arg(1);
  if (hay.is_null() || needle.is_null()) return true;
  TextArgument a(c), b(c);
  if (hay.is_blob() && needle.is_blob()) a.encoding = b.encoding = TextEncoding::Utf8;
  if (!a.load(hay) || !b.load(needle)) [[unlikely]] return false;
  const bool bytes = hay.is_blob() && needle.is_blob();
  int64_t place = 1;
  const StringView s = a.text, n = b.text;
  if (n.size() > s.size()) return c.result.set_integer(0), true;
  for (uint64_t i = 0; i + n.size() <= s.size(); ++i) {
    if (!bytes && i && is_continuation(s[i])) continue;
    if (i) ++place;
    if (s.substr(i, n.size()).equals(n)) return c.result.set_integer(place), true;
  }
  c.result.set_integer(0);
  return true;
}

bool fn_length(Call& c) {
  const Value& v = c.arg(0);
  if (v.is_null()) return true;
  if (v.is_blob()) return c.result.set_integer(static_cast<int64_t>(v.text().size())), true;
  TextArgument t(c);
  if (!t.load(v)) [[unlikely]] return false;
  c.result.set_integer(static_cast<int64_t>(count_characters(until_nul(t.text))));
  return true;
}

bool fn_octet_length(Call& c) {
  const Value& v = c.arg(0);
  if (v.is_null()) return true;
  TextArgument t(c);
  t.encoding = TextEncoding::Utf8;
  if (!t.load(v)) [[unlikely]] return false;
  uint64_t size = t.text.size();
  if (!v.is_blob() && c.engine.encoding() != TextEncoding::Utf8) {
    ByteBuffer wide(c.allocator);
    if (!utf8_to_utf16(t.text, false, &wide)) [[unlikely]] return false;
    size = wide.size();
  }
  c.result.set_integer(static_cast<int64_t>(size));
  return true;
}

bool fn_case(Call& c) {
  if (c.arg(0).is_null()) return true;
  TextArgument t(c);
  String s(c.allocator);
  if (!t.load(c.arg(0)) || !s.reserve(t.text.size())) [[unlikely]] return false;
  for (char x : t.text)
    if (!s.push_back(c.info.data ? upper(x) : lower(x))) [[unlikely]] return false;
  return c.give_text(s);
}

// trim (3), ltrim (1), rtrim (2)
bool fn_trim(Call& c) {
  if (c.arg(0).is_null() || (c.count() > 1 && c.arg(1).is_null())) return true;
  TextArgument t(c), set(c);
  if (!t.load(c.arg(0)) || (c.count() > 1 && !set.load(c.arg(1)))) [[unlikely]] return false;
  const StringView chars = c.count() > 1 ? until_nul(set.text) : StringView(" ");
  StringView s = t.text;
  for (bool again = (c.info.data & 1) && !chars.empty(); again && !s.empty();) {
    again = false;
    for (uint64_t k = 0; k < chars.size() && !again; k += character_bytes(chars, k)) {
      const StringView one = chars.substr(k, character_bytes(chars, k));
      if (!s.starts_with(one)) continue;
      s = s.substr(one.size());
      again = true;
    }
  }
  for (bool again = (c.info.data & 2) && !chars.empty(); again && !s.empty();) {
    again = false;
    for (uint64_t k = 0; k < chars.size() && !again; k += character_bytes(chars, k)) {
      const StringView one = chars.substr(k, character_bytes(chars, k));
      if (one.size() > s.size() || !s.substr(s.size() - one.size()).equals(one)) continue;
      s = s.first(s.size() - one.size());
      again = true;
    }
  }
  return c.give_text(s);
}

bool fn_replace(Call& c) {
  if (c.arg(0).is_null() || c.arg(1).is_null()) return true;
  TextArgument s(c), from(c), to(c);
  if (!s.load(c.arg(0)) || !from.load(c.arg(1)) || !to.load(c.arg(2))) [[unlikely]] return false;
  if (from.text.empty() || from.text[0] == '\0') return c.give_text(s.text);
  if (c.arg(2).is_null()) return true;
  String out(c.allocator);
  uint64_t start = 0;
  const uint64_t n = from.text.size();
  for (uint64_t i = 0; i + n <= s.text.size();) {
    if (s.text[i] != from.text[0] || !s.text.substr(i, n).equals(from.text)) {
      ++i;
      continue;
    }
    if (!out.append(s.text.substr(start, i - start)) || !out.append(to.text)) [[unlikely]] return false;
    if (out.size() > kMaxValueBytes) [[unlikely]] return c.fault.set(Code::TooBig);
    start = i += n;
  }
  return out.append(s.text.substr(start)) && c.give_text(out);
}

bool fn_substr(Call& c) {
  for (const Value& v : c.arguments)
    if (v.is_null()) return true;
  TextArgument t(c);
  t.encoding = TextEncoding::Utf8;   // (of a blob the bytes are meant)
  if (!t.load(c.arg(0))) [[unlikely]] return false;
  const bool blob = c.arg(0).is_blob();
  const StringView s = blob ? t.text : until_nul(t.text);
  if (blob && s.empty()) return true;   // (nothing of nothing is NULL)
  const auto low_half = [&](const Value& v) { return static_cast<int64_t>(static_cast<int32_t>(value_integer(v, c.engine.encoding()))); };   // (SQLite takes the lower 32 bits)
  int64_t from = low_half(c.arg(1)), count = static_cast<int64_t>(kMaxValueBytes);
  const int64_t length = blob ? static_cast<int64_t>(s.size()) : from < 0 ? static_cast<int64_t>(count_characters(s)) : 0;
  bool backwards = false;
  if (c.count() > 2) {
    count = low_half(c.arg(2));
    if (count < 0) {
      count = -count;
      backwards = true;
    }
  }
  if (from < 0) {
    from += length;
    if (from < 0) {
      count += from;
      if (count < 0) count = 0;
      from = 0;
    }
  } else if (from > 0) {
    --from;
  } else if (count > 0) {
    --count;
  }
  if (backwards) {
    from -= count;
    if (from < 0) {
      count += from;
      from = 0;
    }
  }
  uint64_t at = 0, end;
  if (blob) {
    at = static_cast<uint64_t>(from) < s.size() ? static_cast<uint64_t>(from) : s.size();
    end = static_cast<uint64_t>(count) < s.size() - at ? at + static_cast<uint64_t>(count) : s.size();
    return c.result.copy(c.allocator, ValueType::Blob, s.substr(at, end - at));
  }
  for (; from > 0 && at < s.size(); --from) at += character_bytes(s, at);
  for (end = at; count > 0 && end < s.size(); --count) end += character_bytes(s, end);
  return c.give_text(s.substr(at, end - at));
}

bool fn_unicode(Call& c) {
  if (c.arg(0).is_null()) return true;
  TextArgument t(c);
  if (!t.load(c.arg(0))) [[unlikely]] return false;
  uint64_t at = 0;
  if (!t.text.empty() && t.text[0] != '\0') c.result.set_integer(read_utf8(t.text, &at));
  return true;
}

bool fn_quote(Call& c) {
  const Value& v = c.arg(0);
  String s(c.allocator);
  switch (v.type()) {
    case ValueType::Null: return c.give_text("NULL");
    case ValueType::Integer: return s.append_int(v.integer()) && c.give_text(s);
    case ValueType::Real: {
      FormatSpec spec;
      spec.type = 'g';
      spec.precision = 15;
      spec.more_digits = spec.zero_pad = true;
      if (!append_formatted_real(&s, v.real(), spec)) [[unlikely]] return false;
      double back = 0;
      (void)read_real(s.view(), &back);
      if (back != v.real()) {
        s.clear();
        spec.type = 'e';
        spec.precision = 20;
        if (!append_formatted_real(&s, v.real(), spec)) [[unlikely]] return false;
      }
      return c.give_text(s);
    }
    case ValueType::Text: {
      FormatSpec spec;
      spec.type = 'Q';
      return append_formatted_text(&s, until_nul(v.text()), false, spec) && c.give_text(s);
    }
    case ValueType::Blob: {
      static constexpr char kDigits[] = "0123456789ABCDEF";
      if (v.text().size() > kMaxValueBytes / 2) [[unlikely]] return c.fault.set(Code::TooBig);
      if (!s.append("X'")) [[unlikely]] return false;
      for (uint8_t b : v.bytes())
        if (!s.push_back(kDigits[b >> 4]) || !s.push_back(kDigits[b & 15])) [[unlikely]] return false;
      return s.push_back('\'') && c.give_text(s);
    }
  }
  return true;
}

bool fn_round(Call& c) {
  int64_t digits = 0;
  if (c.count() > 1) {
    if (c.arg(1).is_null()) return true;
    digits = value_integer(c.arg(1), c.engine.encoding());
    digits = digits < 0 ? 0 : digits > 30 ? 30 : digits;
  }
  if (c.arg(0).is_null()) return true;
  const double r = value_real(c.arg(0), c.engine.encoding());
  if (r < -4503599627370496.0 || r > 4503599627370496.0) return c.result.set_real(r), true;   // (there is nothing behind the point)
  if (digits == 0) return c.result.set_real(static_cast<double>(static_cast<int64_t>(r + (r < 0 ? -0.5 : 0.5)))), true;
  String s(c.allocator);
  FormatSpec spec;
  spec.type = 'f';
  spec.precision = static_cast<int32_t>(digits);
  spec.more_digits = true;
  if (!append_formatted_real(&s, r, spec)) [[unlikely]] return false;
  double out = 0;
  (void)read_real(s.view(), &out);
  c.result.set_real(out);
  return true;
}

bool fn_soundex(Call& c) {
  static constexpr uint8_t kCode[26] = {0, 1, 2, 3, 0, 1, 2, 0, 0, 2, 2, 4, 5, 5, 0, 1, 2, 6, 2, 3, 0, 1, 0, 2, 0, 2};
  TextArgument t(c);
  if (!t.load(c.arg(0))) [[unlikely]] return false;
  const auto letter = [](char x) { return lower(x) >= 'a' && lower(x) <= 'z'; };
  const StringView s = until_nul(t.text);
  uint64_t i = 0;
  while (i < s.size() && !letter(s[i])) ++i;
  if (i == s.size()) return c.give_text("?000");
  char out[4] = {upper(s[i]), '0', '0', '0'};
  uint8_t before = kCode[lower(s[i]) - 'a'];
  for (uint32_t n = 1; n < 4 && i < s.size(); ++i) {
    const uint8_t code = letter(s[i]) ? kCode[lower(s[i]) - 'a'] : 0;
    if (code > 0 && code != before) out[n++] = static_cast<char>('0' + code);
    before = code;
  }
  return c.give_text(StringView(out, 4));
}

bool fn_zeroblob(Call& c) {
  const int64_t n = value_integer(c.arg(0), c.engine.encoding());
  if (n > static_cast<int64_t>(kMaxValueBytes)) return c.fault.set(Code::TooBig);
  SharedBytes bytes;
  if (n <= 0) return c.result.borrow(ValueType::Blob, ""), true;
  if (!bytes.create(c.allocator, static_cast<uint64_t>(n))) [[unlikely]] return false;
  bytes.bytes().fill(0);
  c.result.share(ValueType::Blob, bytes, 0, static_cast<uint64_t>(n));
  return true;
}

bool fn_random(Call& c) {
  c.result.set_integer(static_cast<int64_t>(random_number()));
  return true;
}

bool fn_randomblob(Call& c) {
  int64_t n = value_integer(c.arg(0), c.engine.encoding());
  if (n > static_cast<int64_t>(kMaxValueBytes)) return c.fault.set(Code::TooBig);
  if (n < 1) n = 1;
  SharedBytes bytes;
  if (!bytes.create(c.allocator, static_cast<uint64_t>(n))) [[unlikely]] return false;
  uint64_t left = 0, have = 0;
  for (uint8_t& b : bytes.bytes()) {
    if (have == 0) {
      left = random_number();
      have = 8;
    }
    b = static_cast<uint8_t>(left);
    left >>= 8;
    --have;
  }
  c.result.share(ValueType::Blob, bytes, 0, static_cast<uint64_t>(n));
  return true;
}

bool fn_typeof(Call& c) {
  static constexpr const char* kNames[] = {"null", "integer", "real", "text", "blob"};
  c.result.borrow(ValueType::Text, kNames[static_cast<uint8_t>(c.arg(0).type())]);
  return true;
}

bool fn_same(Call& c) {
  c.result = c.arg(0);
  return true;
}

bool fn_nullif(Call& c) {
  if (compare_values(c.arg(0), c.arg(1), c.collation, c.engine.encoding()) != 0) c.result = c.arg(0);
  return true;
}

// min() and max() of several values: data 0 and 1.
bool fn_extreme(Call& c) {
  uint64_t best = 0;
  for (const Value& v : c.arguments)
    if (v.is_null()) return true;
  for (uint64_t i = 1; i < c.count(); ++i) {
    const int order = compare_values(c.arg(best), c.arg(i), c.collation, c.engine.encoding());
    if (c.info.data ? order < 0 : order >= 0) best = i;
  }
  c.result = c.arg(best);
  return true;
}

bool fn_like(Call& c) {
  if (c.arg(0).is_blob() || c.arg(1).is_blob()) return c.result.set_integer(0), true;
  TextArgument pattern(c), text(c), escape(c);
  if (!pattern.load(c.arg(0)) || !text.load(c.arg(1))) [[unlikely]] return false;
  if (pattern.text.size() > 50000) return c.fail("LIKE or GLOB pattern too complex");
  uint32_t special = 0;
  if (c.count() > 2) {
    if (c.arg(2).is_null()) return true;
    if (!escape.load(c.arg(2))) [[unlikely]] return false;
    uint64_t at = 0;
    if (count_characters(escape.text) != 1) return c.fail("ESCAPE expression must be a single character");
    special = read_utf8(escape.text, &at);
  }
  if (c.arg(0).is_null() || c.arg(1).is_null()) return true;
  const StringView p = until_nul(pattern.text), t = until_nul(text.text);
  c.result.set_bool(c.info.data ? glob_match(p, t) : like_match(p, t, special, !c.engine.settings().case_sensitive_like));
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// printf

class Formatter {
 public:
  explicit Formatter(Call& call) : c_(call), out_(call.allocator) {}

  bool run(StringView format) {
    uint64_t at = 0;
    while (at < format.size()) {
      uint64_t end = at;
      while (end < format.size() && format[end] != '%') ++end;
      if (!out_.append(format.substr(at, end - at))) [[unlikely]] return false;
      if (end == format.size()) break;
      at = end + 1;
      if (at == format.size()) return out_.push_back('%');
      bool go_on = true;
      if (!one(format, &at, &go_on)) return false;
      if (out_.size() > kMaxValueBytes) [[unlikely]] return c_.fault.set(Code::TooBig);
      if (!go_on) break;
    }
    return true;
  }
  String& out() { return out_; }

 private:
  const Value* next() { return used_ < c_.count() ? &c_.arg(used_++) : nullptr; }
  int64_t next_integer() {
    const Value* v = next();
    return v ? value_integer(*v, c_.engine.encoding()) : 0;
  }
  bool one(StringView f, uint64_t* at, bool* go_on) {
    FormatSpec spec;
    const auto peek = [&] { return *at < f.size() ? f[*at] : '\0'; };
    for (bool flags = true; flags;) {
      switch (peek()) {
        case '-': spec.left = true; break;
        case '+': spec.sign = '+'; break;
        case ' ': spec.sign = ' '; break;
        case '#': spec.alternate = true; break;
        case '!': spec.more_digits = true; break;
        case '0': spec.zero_pad = true; break;
        case ',': spec.thousands = true; break;
        default: flags = false; break;
      }
      *at += flags;
    }
    const auto number = [&] {
      uint32_t n = 0;
      for (; is_digit(peek()); ++*at) n = n * 10 + static_cast<uint32_t>(peek() - '0');
      return static_cast<int32_t>(n & 0x7FFFFFFF);
    };
    if (peek() == '*') {
      ++*at;
      const int32_t width = static_cast<int32_t>(next_integer());
      spec.left |= width < 0;
      spec.width = width >= 0 ? width : width >= -2147483647 ? -width : 0;
    } else {
      spec.width = number();
    }
    if (peek() == '.') {
      ++*at;
      if (peek() == '*') {
        ++*at;
        const int32_t precision = static_cast<int32_t>(next_integer());
        spec.precision = precision >= 0 ? precision : precision >= -2147483647 ? -precision : -1;
      } else {
        spec.precision = number();
      }
    }
    for (uint32_t i = 0; i < 2 && peek() == 'l'; ++i) ++*at;
    spec.type = peek();
    if (*at >= f.size()) return *go_on = false, true;
    ++*at;
    if (static_cast<uint32_t>(spec.width) > kMaxValueBytes || (spec.precision > 0 && static_cast<uint32_t>(spec.precision) > kMaxValueBytes)) return c_.fault.set(Code::TooBig);
    switch (spec.type) {
      case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'p':
        return append_formatted_integer(&out_, next_integer(), spec);
      case 'r': {
        const int64_t v = next_integer();
        static constexpr const char* kEndings[] = {"th", "st", "nd", "rd"};
        const uint64_t size = v < 0 ? 0 - static_cast<uint64_t>(v) : static_cast<uint64_t>(v);
        uint64_t x = size % 10;
        if (x >= 4 || size / 10 % 10 == 1) x = 0;
        String digits(c_.allocator);
        spec.type = 'd';
        FormatSpec plain = spec;
        plain.width = 0;
        if (!append_formatted_integer(&digits, v, plain) || !digits.append(kEndings[x])) [[unlikely]] return false;
        spec.type = 's';
        spec.precision = -1;
        return append_formatted_text(&out_, digits.view(), false, spec);
      }
      case 'f': case 'e': case 'E': case 'g': case 'G': {
        const Value* v = next();
        return append_formatted_real(&out_, v ? value_real(*v, c_.engine.encoding()) : 0, spec);
      }
      case 's': case 'z': case 'q': case 'Q': case 'w': {
        const Value* v = next();
        TextArgument t(c_);
        if (v && !v->is_null() && !t.load(*v)) [[unlikely]] return false;
        if (spec.type == 'z') spec.type = 's';
        return append_formatted_text(&out_, until_nul(t.text), !v || v->is_null(), spec);
      }
      case 'c': {
        const Value* v = next();
        TextArgument t(c_);
        if (v && !t.load(*v)) [[unlikely]] return false;
        const StringView text = until_nul(t.text);
        const StringView one = text.empty() ? StringView("\0", 1) : text.first(character_bytes(text, 0));
        String many(c_.allocator);
        const int32_t times = spec.precision > 1 ? spec.precision : 1;
        for (int32_t i = 0; i < times; ++i)
          if (!many.append(one)) [[unlikely]] return false;
        spec.type = 's';
        spec.precision = -1;
        spec.more_digits = true;   // (the width counts characters)
        return append_formatted_text(&out_, many.view(), false, spec);
      }
      case '%':
        spec.type = 's';
        spec.precision = -1;
        return append_formatted_text(&out_, "%", false, spec);
      case 'n': return true;
      default:
        *go_on = false;   // (nobody knows what is meant: SQLite stops here)
        return true;
    }
  }

  Call& c_;
  String out_;
  uint64_t used_ = 1;
};

bool fn_printf(Call& c) {
  if (c.count() == 0 || c.arg(0).is_null()) return true;
  TextArgument format(c);
  if (!format.load(c.arg(0))) [[unlikely]] return false;
  Formatter f(c);
  if (!f.run(until_nul(format.text))) return false;
  return f.out().empty() || c.give_text(f.out());
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The engine itself

bool fn_changes(Call& c) {
  c.result.set_integer(c.info.data == 0 ? c.engine.changes() : c.info.data == 1 ? c.engine.total_changes() : c.engine.last_rowid());
  return true;
}

constexpr StringView kOptions[] = {"ENABLE_JSON1", "ENABLE_MATH_FUNCTIONS", "LIKE_DOESNT_MATCH_BLOBS", "MAX_ATTACHED=10", "MAX_EXPR_DEPTH=1000", "SOUNDEX", "THREADSAFE=0"};
bool fn_option_get(Call& c) {
  const int64_t n = value_integer(c.arg(0), c.engine.encoding());
  if (n >= 0 && n < static_cast<int64_t>(sizeof(kOptions) / sizeof(kOptions[0]))) c.result.borrow(ValueType::Text, kOptions[n]);
  return true;
}
bool fn_option_used(Call& c) {
  if (c.arg(0).is_null()) return true;
  TextArgument t(c);
  if (!t.load(c.arg(0))) [[unlikely]] return false;
  StringView name = t.text;
  if (name.size() > 7 && same_name(name.first(7), "SQLITE_")) name = name.substr(7);
  bool used = false;
  for (StringView o : kOptions) used |= o.size() >= name.size() && same_name(o.first(name.size()), name) && (o.size() == name.size() || o[name.size()] == '=');
  c.result.set_bool(used);
  return true;
}
bool fn_version(Call& c) { return c.result.borrow(ValueType::Text, c.info.data ? "2024-08-13 09:16:08 TheoryCraftOS" : "3.46.1"), true; }
bool fn_load_extension(Call& c) { return c.fault.set(Code::Error, "not authorized"); }
bool fn_match(Call& c) { return c.fail("unable to use function MATCH in the requested context"); }
bool fn_subtype(Call& c) { return c.result.set_integer(c.arg(0).is_json() ? 74 : 0), true; }
bool no_call(Call&) { return true; }

constexpr FunctionInfo kCore[] = {
    {"abs", 1, 1, 0, Aggregate::None, fn_abs, 0},
    {"avg", 1, 1, 0, Aggregate::Average, no_call, 0},
    {"changes", 0, 0, kVaries, Aggregate::None, fn_changes, 0},
    {"char", 0, -1, 0, Aggregate::None, fn_char, 0},
    {"coalesce", 2, -1, 0, Aggregate::None, nullptr, kCoalesceFunction},
    {"concat", 1, -1, 0, Aggregate::None, fn_concat, 0},
    {"concat_ws", 2, -1, 0, Aggregate::None, fn_concat, 1},
    {"count", 0, 1, 0, Aggregate::Count, no_call, 0},
    {"cume_dist", 0, 0, 0, Aggregate::CumeDist, no_call, 0},
    {"dense_rank", 0, 0, 0, Aggregate::DenseRank, no_call, 0},
    {"first_value", 1, 1, 0, Aggregate::FirstValue, no_call, 0},
    {"format", 0, -1, 0, Aggregate::None, fn_printf, 0},
    {"glob", 2, 2, 0, Aggregate::None, fn_like, 1},
    {"group_concat", 1, 2, 0, Aggregate::GroupConcat, no_call, 0},
    {"hex", 1, 1, 0, Aggregate::None, fn_hex, 0},
    {"if", 2, -1, 0, Aggregate::None, nullptr, kIfFunction},
    {"ifnull", 2, 2, 0, Aggregate::None, nullptr, kCoalesceFunction},
    {"iif", 2, -1, 0, Aggregate::None, nullptr, kIfFunction},
    {"instr", 2, 2, 0, Aggregate::None, fn_instr, 0},
    {"lag", 1, 3, 0, Aggregate::Lag, no_call, 0},
    {"last_insert_rowid", 0, 0, kVaries, Aggregate::None, fn_changes, 2},
    {"last_value", 1, 1, 0, Aggregate::LastValue, no_call, 0},
    {"lead", 1, 3, 0, Aggregate::Lead, no_call, 0},
    {"length", 1, 1, 0, Aggregate::None, fn_length, 0},
    {"like", 2, 3, 0, Aggregate::None, fn_like, 0},
    {"likelihood", 2, 2, 0, Aggregate::None, fn_same, 0},
    {"likely", 1, 1, 0, Aggregate::None, fn_same, 0},
    {"load_extension", 1, 2, kVaries, Aggregate::None, fn_load_extension, 0},
    {"lower", 1, 1, 0, Aggregate::None, fn_case, 0},
    {"ltrim", 1, 2, 0, Aggregate::None, fn_trim, 1},
    {"match", 2, 2, 0, Aggregate::None, fn_match, 0},
    {"max", 1, 1, 0, Aggregate::Max, no_call, 0},
    {"max", 2, -1, 0, Aggregate::None, fn_extreme, 1},
    {"min", 1, 1, 0, Aggregate::Min, no_call, 0},
    {"min", 2, -1, 0, Aggregate::None, fn_extreme, 0},
    {"nth_value", 2, 2, 0, Aggregate::NthValue, no_call, 0},
    {"ntile", 1, 1, 0, Aggregate::Ntile, no_call, 0},
    {"nullif", 2, 2, 0, Aggregate::None, fn_nullif, 0},
    {"octet_length", 1, 1, 0, Aggregate::None, fn_octet_length, 0},
    {"percent_rank", 0, 0, 0, Aggregate::PercentRank, no_call, 0},
    {"printf", 0, -1, 0, Aggregate::None, fn_printf, 0},
    {"quote", 1, 1, 0, Aggregate::None, fn_quote, 0},
    {"random", 0, 0, kVaries, Aggregate::None, fn_random, 0},
    {"randomblob", 1, 1, kVaries, Aggregate::None, fn_randomblob, 0},
    {"rank", 0, 0, 0, Aggregate::Rank, no_call, 0},
    {"replace", 3, 3, 0, Aggregate::None, fn_replace, 0},
    {"round", 1, 2, 0, Aggregate::None, fn_round, 0},
    {"row_number", 0, 0, 0, Aggregate::RowNumber, no_call, 0},
    {"rtrim", 1, 2, 0, Aggregate::None, fn_trim, 2},
    {"sign", 1, 1, 0, Aggregate::None, fn_sign, 0},
    {"soundex", 1, 1, 0, Aggregate::None, fn_soundex, 0},
    {"sqlite_compileoption_get", 1, 1, 0, Aggregate::None, fn_option_get, 0},
    {"sqlite_compileoption_used", 1, 1, 0, Aggregate::None, fn_option_used, 0},
    {"sqlite_source_id", 0, 0, 0, Aggregate::None, fn_version, 1},
    {"sqlite_version", 0, 0, 0, Aggregate::None, fn_version, 0},
    {"string_agg", 2, 2, 0, Aggregate::GroupConcat, no_call, 0},
    {"substr", 2, 3, 0, Aggregate::None, fn_substr, 0},
    {"substring", 2, 3, 0, Aggregate::None, fn_substr, 0},
    {"subtype", 1, 1, 0, Aggregate::None, fn_subtype, 0},
    {"sum", 1, 1, 0, Aggregate::Sum, no_call, 0},
    {"total", 1, 1, 0, Aggregate::Total, no_call, 0},
    {"total_changes", 0, 0, kVaries, Aggregate::None, fn_changes, 1},
    {"trim", 1, 2, 0, Aggregate::None, fn_trim, 3},
    {"typeof", 1, 1, 0, Aggregate::None, fn_typeof, 0},
    {"unhex", 1, 2, 0, Aggregate::None, fn_unhex, 0},
    {"unicode", 1, 1, 0, Aggregate::None, fn_unicode, 0},
    {"unlikely", 1, 1, 0, Aggregate::None, fn_same, 0},
    {"upper", 1, 1, 0, Aggregate::None, fn_case, 1},
    {"zeroblob", 1, 1, 0, Aggregate::None, fn_zeroblob, 0},
};

}  // namespace

ArrayView<const FunctionInfo> core_functions() { return ArrayView<const FunctionInfo>(kCore); }

const FunctionInfo* find_function(StringView name, uint32_t arguments, bool* wrong_count) {
  *wrong_count = false;
  for (uint32_t group = 0; group < 4; ++group) {
    const ArrayView<const FunctionInfo> functions = group == 0 ? core_functions() : group == 1 ? math_functions() : group == 2 ? date_functions() : json_functions();
    for (const FunctionInfo& f : functions) {
      if (!same_name(f.name, name)) continue;
      if (static_cast<int64_t>(arguments) >= f.least && (f.most < 0 || static_cast<int64_t>(arguments) <= f.most)) return &f;
      *wrong_count = true;
    }
  }
  return nullptr;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Patterns. When something does not fit, it is enough to let the last '%' (or '*') take one character more: what the ones before it took may stay.

bool like_match(StringView pattern, StringView text, uint32_t escape, bool ignore_case) {
  uint64_t p = 0, t = 0, star_p = 0, star_t = 0;
  bool star = false;
  for (;;) {
    bool fits = false;
    if (p < pattern.size()) {
      uint64_t next = p;
      uint32_t c = read_utf8(pattern, &next);
      if (c == '%' && c != escape) {
        star = true;
        star_p = p = next;
        star_t = t;
        continue;
      }
      if (t < text.size()) {
        uint64_t after = t;
        uint32_t x = read_utf8(text, &after);
        if (c == escape && escape) {
          if (next >= pattern.size()) return false;
          c = read_utf8(pattern, &next);
          fits = c == x;
        } else {
          fits = c == '_' || c == x;
        }
        if (!fits && ignore_case && c < 0x80 && x < 0x80) fits = lower(static_cast<char>(c)) == lower(static_cast<char>(x));
        if (fits) {
          p = next;
          t = after;
        }
      } else {
        return false;
      }
    } else if (t == text.size()) {
      return true;
    }
    if (fits) continue;
    if (!star || star_t >= text.size()) return false;
    (void)read_utf8(text, &star_t);
    t = star_t;
    p = star_p;
  }
}

bool glob_match(StringView pattern, StringView text) {
  uint64_t p = 0, t = 0, star_p = 0, star_t = 0;
  bool star = false;
  for (;;) {
    bool fits = false;
    if (p < pattern.size()) {
      uint64_t next = p;
      uint32_t c = read_utf8(pattern, &next);
      if (c == '*') {
        star = true;
        star_p = p = next;
        star_t = t;
        continue;
      }
      if (t >= text.size()) return false;
      uint64_t after = t;
      const uint32_t x = read_utf8(text, &after);
      if (c == '[') {
        const auto read = [&]() -> uint32_t { return next < pattern.size() ? read_utf8(pattern, &next) : 0; };
        bool seen = false, inverted = false;
        uint32_t before = 0;
        c = read();
        if (c == '^') {
          inverted = true;
          c = read();
        }
        if (c == ']') {
          seen = x == ']';
          c = read();
        }
        while (c && c != ']') {
          if (c == '-' && next < pattern.size() && pattern[next] != ']' && before > 0) {
            c = read();
            seen |= x >= before && x <= c;
            before = 0;
          } else {
            seen |= x == c;
            before = c;
          }
          c = read();
        }
        if (!c) return false;   // the ']' is missing
        fits = seen != inverted;
      } else {
        fits = c == '?' || c == x;
      }
      if (fits) {
        p = next;
        t = after;
      }
    } else if (t == text.size()) {
      return true;
    }
    if (fits) continue;
    if (!star || star_t >= text.size()) return false;
    (void)read_utf8(text, &star_t);
    t = star_t;
    p = star_p;
  }
}

}  // namespace database::sqlite
