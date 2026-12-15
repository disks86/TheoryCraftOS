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

#include "Database/Sqlite/Json.hpp"
#include "Database/Sqlite/Value.hpp"

namespace database::sqlite {

namespace {

bool is_alphanumeric(char c) { return is_digit(c) || (lower(c) >= 'a' && lower(c) <= 'z'); }
bool is_json_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
bool is_high(char c) { return static_cast<uint8_t>(c) >= 0x80; }
bool begins_name(char c) { return is_alphanumeric(c) ? !is_digit(c) : c == '_' || c == '$' || is_high(c); }
bool goes_on_name(char c) { return is_alphanumeric(c) || c == '_' || c == '$' || is_high(c); }

// Writes the head of a value whose body has `size` bytes.
uint32_t make_head(JsonKind kind, uint64_t size, uint8_t* head) {
  const uint8_t k = static_cast<uint8_t>(kind);
  if (size <= 11) {
    head[0] = static_cast<uint8_t>(size << 4 | k);
    return 1;
  }
  const uint32_t bytes = size <= 0xFF ? 1 : size <= 0xFFFF ? 2 : size <= 0xFFFFFFFF ? 4 : 8;
  head[0] = static_cast<uint8_t>((bytes == 1 ? 12 : bytes == 2 ? 13 : bytes == 4 ? 14 : 15) << 4 | k);
  for (uint32_t i = 0; i < bytes; ++i) head[1 + i] = static_cast<uint8_t>(size >> (8 * (bytes - 1 - i)));
  return 1 + bytes;
}

class JsonReader {
 public:
  JsonReader(StringView text, ByteBuffer* out) : z_(text), out_(out) {}
  bool extended = false;
  uint64_t error = 0;
  bool no_memory = false;

  enum class Got : uint8_t { Value, End, CloseBrace, CloseBracket, Comma, Colon, Bad };

  // Reads what is at `i`. After a Value, *next is behind it; a mark (a '}', ...) is at `error`.
  Got read(uint64_t i, uint64_t* next) {
    for (;;) {
      const char c = at(i);
      switch (c) {
        case '{': return read_object(i, next);
        case '[': return read_array(i, next);
        case '\'':
          extended = true;
          [[fallthrough]];
        case '"': return read_text(i, next);
        case 't': if (word(i, "true", next)) return put(JsonKind::True); return bad(i);
        case 'f': if (word(i, "false", next)) return put(JsonKind::False); return bad(i);
        case 'n': case 'N': case 'i': case 'I': case 'Q': case 'q': case 'S': case 's': {
          if (word(i, "null", next)) return put(JsonKind::Null);
          struct Special {
            const char* name;
            JsonKind kind;
            const char* body;
          };
          static constexpr Special kSpecial[] = {{"inf", JsonKind::Real, "9e999"}, {"infinity", JsonKind::Real, "9e999"}, {"nan", JsonKind::Null, ""}, {"qnan", JsonKind::Null, ""}, {"snan", JsonKind::Null, ""}};
          for (const Special& s : kSpecial) {
            const uint64_t n = StringView(s.name).size();
            if (z_.size() - i < n || !same_name(z_.substr(i, n), s.name) || is_alphanumeric(at(i + n))) continue;
            extended = true;
            *next = i + n;
            return put(s.kind, s.body);
          }
          return bad(i);
        }
        case '+':
          extended = true;
          return read_number(i, next);
        case '.':
          if (!is_digit(at(i + 1))) return bad(i);
          extended = true;
          return read_number(i, next);
        case '-': case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': case '8': case '9': return read_number(i, next);
        case '}': error = i; return Got::CloseBrace;
        case ']': error = i; return Got::CloseBracket;
        case ',': error = i; return Got::Comma;
        case ':': error = i; return Got::Colon;
        case ' ': case '\t': case '\n': case '\r': ++i; continue;
        default: {
          if (i >= z_.size()) return Got::End;
          const uint64_t n = space(i);
          if (n == 0) return bad(i);
          extended = true;
          i += n;
          continue;
        }
      }
    }
  }

  // The whole text.
  bool read_all() {
    uint64_t next = 0;
    error = 0;
    const Got got = read(0, &next);
    if (got != Got::Value) {
      if (got != Got::Bad) error = 0;
      return false;
    }
    while (is_json_space(at(next))) ++next;
    if (at(next)) {   // (a zero byte ends the text, whatever follows)
      next += space(next);
      if (at(next)) {
        error = 0;
        return false;
      }
      extended = true;
    }
    return true;
  }

 private:
  char at(uint64_t i) const { return i < z_.size() ? z_[i] : '\0'; }
  Got bad(uint64_t i) {
    error = i;
    return Got::Bad;
  }
  // The `n` characters from `i`, or those that are left.
  StringView piece(uint64_t i, uint64_t n) const {
    const StringView left = z_.without_prefix(i);
    return left.first(n < left.size() ? n : left.size());
  }
  bool word(uint64_t i, const char* text, uint64_t* next) {
    const StringView w(text);
    if (!piece(i, w.size()).equals(w) || is_alphanumeric(at(i + w.size()))) return false;
    *next = i + w.size();
    return true;
  }
  Got put(JsonKind kind, StringView body = StringView()) {
    if (json_append(out_, kind, body.bytes())) return Got::Value;
    no_memory = true;
    return Got::Bad;
  }

  // How many bytes of blanks and comments JSON5 allows at `i`.
  uint64_t space(uint64_t i) const {
    const uint64_t start = i;
    for (;;) {
      const char c = at(i);
      const uint8_t a = static_cast<uint8_t>(c), b = static_cast<uint8_t>(at(i + 1)), d = static_cast<uint8_t>(at(i + 2));
      if (i < z_.size() && is_space(c)) {
        ++i;
      } else if (c == '/' && b == '*') {
        uint64_t k = i + 2;
        while (k + 1 < z_.size() && !(z_[k] == '*' && z_[k + 1] == '/')) ++k;
        if (k + 1 >= z_.size()) return i - start;   // not closed
        i = k + 2;
      } else if (c == '/' && b == '/') {
        i += 2;
        while (i < z_.size() && z_[i] != '\n' && z_[i] != '\r' && !(static_cast<uint8_t>(z_[i]) == 0xE2 && static_cast<uint8_t>(at(i + 1)) == 0x80 && (static_cast<uint8_t>(at(i + 2)) | 1) == 0xA9)) ++i;
        if (i < z_.size()) i += static_cast<uint8_t>(z_[i]) == 0xE2 ? 3 : 1;
      } else if (a == 0xC2 && b == 0xA0) {
        i += 2;
      } else if ((a == 0xE1 && b == 0x9A && d == 0x80) || (a == 0xE2 && b == 0x80 && ((d >= 0x80 && d <= 0x8A) || d == 0xA8 || d == 0xA9 || d == 0xAF)) || (a == 0xE2 && b == 0x81 && d == 0x9F) ||
                 (a == 0xE3 && b == 0x80 && d == 0x80) || (a == 0xEF && b == 0xBB && d == 0xBF)) {
        i += 3;
      } else {
        return i - start;
      }
    }
  }
  bool hex4(uint64_t i) const {
    for (uint64_t k = 0; k < 4; ++k)
      if (hex_digit(at(i + k)) < 0) return false;
    return true;
  }

  Got read_text(uint64_t i, uint64_t* next) {
    const char end = z_[i];
    JsonKind kind = JsonKind::Text;
    uint64_t j = i + 1;
    for (;; ++j) {
      const char c = at(j);
      if (j >= z_.size()) return bad(j);
      if (c == end) break;
      if (c == '\\') {
        const char e = at(++j);
        if (e == '"' || e == '\\' || e == '/' || e == 'b' || e == 'f' || e == 'n' || e == 'r' || e == 't' || (e == 'u' && hex4(j + 1))) {
          if (kind == JsonKind::Text) kind = JsonKind::TextEscaped;
        } else if (e == '\'' || e == 'v' || e == '\n' || (e == '0' && !is_digit(at(j + 1))) ||
                   (static_cast<uint8_t>(e) == 0xE2 && static_cast<uint8_t>(at(j + 1)) == 0x80 && (static_cast<uint8_t>(at(j + 2)) | 1) == 0xA9) ||
                   (e == 'x' && hex_digit(at(j + 1)) >= 0 && hex_digit(at(j + 2)) >= 0)) {
          kind = JsonKind::Text5;
          extended = true;
        } else if (e == '\r') {
          if (at(j + 1) == '\n') ++j;
          kind = JsonKind::Text5;
          extended = true;
        } else {
          return bad(j);
        }
      } else if (static_cast<uint8_t>(c) < 0x20) {
        if (c == '\0') return bad(j);
        kind = JsonKind::Text5;   // (JSON itself wants these escaped)
        extended = true;
      } else if (c == '"') {
        kind = JsonKind::Text5;
      }
    }
    *next = j + 1;
    return put(kind, z_.substr(i + 1, j - i - 1));
  }

  Got read_number(uint64_t i, uint64_t* next) {
    bool five = false, real = false, exponent = false;
    uint64_t j;
    const auto hex = [&](uint64_t digits) {
      extended = true;
      for (j = digits; hex_digit(at(j)) >= 0; ++j) {}
    };
    const auto finish = [&]() {
      if (z_[i] == '+') ++i;
      *next = j;
      return put(real ? (five ? JsonKind::Real5 : JsonKind::Real) : five ? JsonKind::Integer5 : JsonKind::Integer, z_.substr(i, j - i));
    };
    const char c = z_[i];
    if (c == '.') {
      five = real = true;
    } else if (c == '0') {
      if (lower(at(i + 1)) == 'x' && hex_digit(at(i + 2)) >= 0) {
        five = true;
        hex(i + 3);
        return finish();
      }
      if (is_digit(at(i + 1))) return bad(i + 1);
    } else if (c == '+' || c == '-') {
      if (!is_digit(at(i + 1))) {
        if (same_name(piece(i + 1, 3), "inf")) {
          extended = true;
          *next = i + (same_name(piece(i + 4, 5), "inity") ? 9 : 4);
          return put(JsonKind::Real, c == '-' ? "-9e999" : "9e999");
        }
        if (at(i + 1) != '.') return bad(i);
        extended = five = true;
      } else if (at(i + 1) == '0') {
        if (is_digit(at(i + 2))) return bad(i + 1);
        if (lower(at(i + 2)) == 'x' && hex_digit(at(i + 3)) >= 0) {
          five = true;
          hex(i + 4);
          return finish();
        }
      }
    }
    const auto digit_then_point = [&](uint64_t k) { return at(k - 1) == '.' && k >= i + 2 && is_digit(at(k - 2)); };
    for (j = i + 1;; ++j) {
      char x = at(j);
      if (is_digit(x)) continue;
      if (x == '.') {
        if (real) return bad(j);
        real = true;
        continue;
      }
      if (x != 'e' && x != 'E') break;
      if (!is_digit(at(j - 1))) {
        if (!digit_then_point(j)) return bad(j);
        extended = five = true;
      }
      if (exponent) return bad(j);
      real = exponent = true;
      x = at(j + 1);
      if (x == '+' || x == '-') x = at(++j + 1);
      if (!is_digit(x)) return bad(j);
    }
    if (!is_digit(at(j - 1))) {
      if (!digit_then_point(j)) return bad(j);
      extended = five = true;
    }
    return finish();
  }

  // The head is written once the size is known.
  Got close(uint64_t start, JsonKind kind, uint64_t end, uint64_t* next) {
    --depth_;
    uint8_t head[9];
    const uint64_t size = out_->size() - start - 9;
    const uint32_t n = make_head(kind, size, head);
    const ByteView all = out_->writable_view().subview(start);
    for (uint32_t k = 0; k < n; ++k) all[k] = head[k];
    all.subview(n, size).copy_from(all.subview(9, size));
    out_->truncate(start + n + size);
    *next = end;
    return Got::Value;
  }

  Got read_array(uint64_t i, uint64_t* next) {
    if (++depth_ > kJsonDepth) return bad(i);
    const uint64_t start = out_->size();
    if (!out_->put_zeros(9)) [[unlikely]] return no_memory = true, Got::Bad;
    uint64_t j = i + 1, x = 0;
    for (;; ++j) {
      Got got = read(j, &x);
      if (got == Got::Bad) return got;
      if (got == Got::CloseBracket) {
        j = error;
        if (out_->size() != start + 9) extended = true;
        break;
      }
      if (got != Got::Value) return bad(j);
      j = x;
      while (is_json_space(at(j))) ++j;
      if (at(j) == ',') continue;
      if (at(j) == ']') break;
      got = next_mark(j);
      if (got == Got::Comma || got == Got::CloseBracket) {
        j = error;
        if (got == Got::Comma) continue;
        break;
      }
      return bad(j);
    }
    return close(start, JsonKind::Array, j + 1, next);
  }

  // What comes after a value, when JSON5 blanks are in between. Nothing of it is kept.
  Got next_mark(uint64_t j) {
    const uint64_t n = space(j);
    if (n) extended = true;
    j += n;
    error = j;
    const char c = at(j);
    return c == ',' ? Got::Comma : c == ']' ? Got::CloseBracket : c == '}' ? Got::CloseBrace : c == ':' ? Got::Colon : Got::Bad;
  }

  Got read_object(uint64_t i, uint64_t* next) {
    if (++depth_ > kJsonDepth) return bad(i);
    const uint64_t start = out_->size();
    if (!out_->put_zeros(9)) [[unlikely]] return no_memory = true, Got::Bad;
    uint64_t j = i + 1, x = 0;
    for (;; ++j) {
      const uint64_t name = out_->size();
      while (is_json_space(at(j))) ++j;
      const uint64_t blanks = space(j);
      const char first = at(j + blanks);
      const bool bare = begins_name(first) || (first == '\\' && at(j + blanks + 1) == 'u' && hex4(j + blanks + 2));
      if (bare) {   // a name without quotes
        if (read(j, &x) == Got::Value) return bad(j);   // (true, null, NaN and the like are values and no names)
        out_->truncate(name);
        extended = true;
        j += blanks;
        JsonKind kind = JsonKind::Text;
        uint64_t k = j;
        for (;;) {
          if (at(k) == '\\' && at(k + 1) == 'u' && hex4(k + 2)) {
            kind = JsonKind::TextEscaped;
            k += 6;
          } else if (k < z_.size() && goes_on_name(z_[k]) && space(k) == 0) {
            ++k;
          } else {
            break;
          }
        }
        if (put(kind, z_.substr(j, k - j)) != Got::Value) [[unlikely]] return Got::Bad;
        x = k;
      } else {
        const Got got = read(j, &x);
        if (got == Got::CloseBrace) {
          j = error;
          if (out_->size() != start + 9) extended = true;
          break;
        }
        if (got != Got::Value) return got == Got::Bad ? got : bad(j);
      }
      const uint8_t kind = out_->view()[name] & 15;
      if (!is_json_text(static_cast<JsonKind>(kind))) return bad(j);
      j = x;
      while (is_json_space(at(j))) ++j;
      if (at(j) != ':') {
        if (next_mark(j) != Got::Colon) return bad(j);
        j = error;
      }
      ++j;
      Got got = read(j, &x);
      if (got != Got::Value) return got == Got::Bad ? got : bad(j);
      j = x;
      while (is_json_space(at(j))) ++j;
      if (at(j) == ',') continue;
      if (at(j) == '}') break;
      got = next_mark(j);
      if (got == Got::Comma || got == Got::CloseBrace) {
        j = error;
        if (got == Got::Comma) continue;
        break;
      }
      return bad(j);
    }
    return close(start, JsonKind::Object, j + 1, next);
  }

  StringView z_;
  ByteBuffer* out_;
  uint32_t depth_ = 0;
};

// One character of an escaped text at `*at` (which is at a '\'). *none: it stands for nothing (the end of a line).
bool read_escape(StringView s, uint64_t* at, uint32_t* out, bool* none) {
  *none = false;
  uint64_t i = *at + 1;
  const auto peek = [&](uint64_t k) { return k < s.size() ? s[k] : '\0'; };
  const auto hex = [&](uint64_t from, uint32_t digits, uint32_t* value) {
    *value = 0;
    for (uint32_t k = 0; k < digits; ++k) {
      const int32_t h = hex_digit(peek(from + k));
      if (h < 0) return false;
      *value = *value << 4 | static_cast<uint32_t>(h);
    }
    return true;
  };
  if (i >= s.size()) return false;
  const char c = s[i++];
  switch (c) {
    case 'u': {
      uint32_t v, low;
      if (!hex(i, 4, &v)) return false;
      i += 4;
      if ((v & 0xFC00) == 0xD800 && peek(i) == '\\' && peek(i + 1) == 'u' && hex(i + 2, 4, &low) && (low & 0xFC00) == 0xDC00) {
        v = ((v & 0x3FF) << 10) + (low & 0x3FF) + 0x10000;
        i += 6;
      }
      *out = v;
      break;
    }
    case 'b': *out = 8; break;
    case 'f': *out = 12; break;
    case 'n': *out = 10; break;
    case 'r': *out = 13; break;
    case 't': *out = 9; break;
    case 'v': *out = 11; break;
    case '0':
      if (is_digit(peek(i))) return false;
      *out = 0;
      break;
    case '\'': case '"': case '/': case '\\': *out = static_cast<uint8_t>(c); break;
    case 'x':
      if (!hex(i, 2, out)) return false;
      i += 2;
      break;
    case '\r':
      if (peek(i) == '\n') ++i;
      [[fallthrough]];
    case '\n': *none = true; break;
    default:
      if (static_cast<uint8_t>(c) != 0xE2 || static_cast<uint8_t>(peek(i)) != 0x80 || (static_cast<uint8_t>(peek(i + 1)) | 1) != 0xA9) return false;
      *none = true;
      i += 2;
      break;
  }
  *at = i;
  return true;
}

bool append_code(String* out, uint32_t c) {   // (halves of pairs that stand alone are written as they are)
  if (c < 0xD800 || c > 0xDFFF) return append_utf8(out, c);
  return out->push_back(static_cast<char>(0xE0 | c >> 12)) && out->push_back(static_cast<char>(0x80 | (c >> 6 & 63))) && out->push_back(static_cast<char>(0x80 | (c & 63)));
}

StringView body_of(ConstByteView json, const JsonNode& n) { return StringView(json.subview(n.body, n.end - n.body)); }

bool unescape(StringView s, JsonKind kind, String* out) {
  if (kind == JsonKind::Text || kind == JsonKind::TextRaw) return out->append(s);
  for (uint64_t i = 0; i < s.size();) {
    if (s[i] != '\\') {
      uint64_t end = i;
      while (end < s.size() && s[end] != '\\') ++end;
      if (!out->append(s.substr(i, end - i))) [[unlikely]] return false;
      i = end;
      continue;
    }
    uint32_t c;
    bool none;
    if (!read_escape(s, &i, &c, &none)) return false;
    if (!none && !append_code(out, c)) [[unlikely]] return false;
  }
  return true;
}

// The first step of a path: ".name", "."name"" or "[n]". *rest is what comes behind it.
struct Step {
  bool member = false;
  StringView name;
  bool escaped = false;
  bool from_end = false;
  uint64_t number = 0;
  StringView rest;
};
// `kind`: of the value it starts from; an index is looked at only when that is an array.
JsonFind read_step(StringView path, JsonKind kind, Step* out) {
  const auto peek = [&](uint64_t i) { return i < path.size() ? path[i] : '\0'; };
  if (path[0] == '.') {
    out->member = true;
    uint64_t i = 1;
    if (peek(1) == '"') {
      for (i = 2; i < path.size() && path[i] != '"'; ++i) {}
      if (i >= path.size()) return JsonFind::BadPath;
      out->name = path.substr(2, i - 2);
      for (char c : out->name) out->escaped |= c == '\\';
      ++i;
    } else {
      while (i < path.size() && path[i] != '.' && path[i] != '[') ++i;
      if (i == 1) return JsonFind::BadPath;
      out->name = path.substr(1, i - 1);
    }
    out->rest = path.substr(i);
    return kind == JsonKind::Object ? JsonFind::Found : JsonFind::Missing;
  }
  if (path[0] != '[') return JsonFind::BadPath;
  if (kind != JsonKind::Array) return JsonFind::Missing;
  uint64_t i = 1;
  const auto number = [&] {
    uint64_t n = 0;
    for (; is_digit(peek(i)); ++i) n = n > (uint64_t{1} << 50) ? n : n * 10 + static_cast<uint64_t>(path[i] - '0');
    return n;
  };
  out->number = number();
  if (i == 1) {
    if (peek(1) != '#') return JsonFind::BadPath;
    out->from_end = true;
    i = 2;
    if (peek(2) == '-' && is_digit(peek(3))) {
      i = 3;
      out->number = number();
    }
  }
  if (peek(i) != ']') return JsonFind::BadPath;
  out->rest = path.substr(i + 1);
  return JsonFind::Found;
}

}  // namespace

bool json_parse(StringView text, ByteBuffer* out, bool* extended, uint64_t* error) {
  out->clear();
  JsonReader r(text, out);
  const bool ok = r.read_all();
  *extended = r.extended;
  *error = r.no_memory ? UINT64_MAX : r.error;
  return ok;
}

bool json_node(ConstByteView json, uint64_t at, uint64_t limit, JsonNode* out) {
  if (limit > json.size() || at >= limit) [[unlikely]] return false;
  const uint8_t head = json[at];
  if ((head & 15) > static_cast<uint8_t>(JsonKind::Object)) [[unlikely]] return false;
  uint64_t size = head >> 4;
  uint32_t more = 0;
  if (size > 11) {
    more = 1u << (size - 12);
    if (more > limit - at - 1) [[unlikely]] return false;
    size = 0;
    for (uint32_t i = 0; i < more; ++i) size = size << 8 | json[at + 1 + i];
  }
  out->kind = static_cast<JsonKind>(head & 15);
  out->start = at;
  out->body = at + 1 + more;
  if (size > limit - out->body) [[unlikely]] return false;
  out->end = out->body + size;
  return true;
}

bool json_is_binary(ConstByteView json) {
  JsonNode n;
  return json_node(json, 0, json.size(), &n) && n.end == json.size() && (n.kind > JsonKind::False || n.body == n.end);
}

namespace {
bool valid_node(ConstByteView json, uint64_t at, uint64_t limit, const StackLimit& stack, JsonNode* n) {
  if (!stack.enough() || !json_node(json, at, limit, n)) return false;
  const StringView s = body_of(json, *n);
  const auto peek = [&](uint64_t i) { return i < s.size() ? s[i] : '\0'; };
  switch (n->kind) {
    case JsonKind::Null: case JsonKind::True: case JsonKind::False: return s.empty();
    case JsonKind::Integer: {
      uint64_t i = peek(0) == '-';
      if (i == s.size()) return false;
      for (; i < s.size(); ++i)
        if (!is_digit(s[i])) return false;
      return true;
    }
    case JsonKind::Integer5: {
      uint64_t i = peek(0) == '-' || peek(0) == '+';
      if (s.size() < i + 3 || s[i] != '0' || lower(s[i + 1]) != 'x') return false;
      for (i += 2; i < s.size(); ++i)
        if (hex_digit(s[i]) < 0) return false;
      return true;
    }
    case JsonKind::Real: case JsonKind::Real5: {
      const bool five = n->kind == JsonKind::Real5;
      uint64_t i = peek(0) == '-' || (five && peek(0) == '+');
      bool point = false, exponent = false, digits = false;
      if (i == s.size()) return false;
      if (s[i] == '0' && is_digit(peek(i + 1))) return false;
      for (; i < s.size(); ++i) {
        const char c = s[i];
        if (is_digit(c)) {
          digits = true;
        } else if (c == '.') {
          if (point || exponent || (!five && (i == 0 || !is_digit(s[i - 1]) || !is_digit(peek(i + 1))))) return false;
          point = true;
        } else if (lower(c) == 'e') {
          if (exponent || !digits) return false;
          exponent = true;
          if (peek(i + 1) == '+' || peek(i + 1) == '-') ++i;
          if (!is_digit(peek(i + 1))) return false;
        } else {
          return false;
        }
      }
      return digits && (point || exponent);
    }
    case JsonKind::Text:
      for (char c : s)
        if (static_cast<uint8_t>(c) < 0x20 || c == '"' || c == '\\') return false;
      return true;
    case JsonKind::TextEscaped: case JsonKind::Text5:
      for (uint64_t i = 0; i < s.size();) {
        const char c = s[i];
        if (c != '\\') {
          if (n->kind == JsonKind::TextEscaped && (static_cast<uint8_t>(c) < 0x20 || c == '"')) return false;
          ++i;
          continue;
        }
        uint32_t code;
        bool none;
        const char e = peek(i + 1);
        if (n->kind == JsonKind::TextEscaped && (e == '\'' || e == 'v' || e == 'x' || e == '0' || e == '\n' || e == '\r' || static_cast<uint8_t>(e) >= 0x80)) return false;
        if (!read_escape(s, &i, &code, &none)) return false;
      }
      return true;
    case JsonKind::TextRaw: return true;
    case JsonKind::Array: case JsonKind::Object: {
      uint64_t count = 0;
      for (uint64_t i = n->body; i < n->end; ++count) {
        JsonNode child;
        if (!valid_node(json, i, n->end, stack, &child)) return false;
        if (n->kind == JsonKind::Object && count % 2 == 0 && !is_json_text(child.kind)) return false;
        i = child.end;
      }
      return n->kind == JsonKind::Array || count % 2 == 0;
    }
  }
  return false;
}
}  // namespace

bool json_is_valid_binary(ConstByteView json, const StackLimit& stack) {
  JsonNode n;
  return valid_node(json, 0, json.size(), stack, &n) && n.end == json.size();
}

bool json_quote(StringView text, String* out) {
  static constexpr char kDigits[] = "0123456789abcdef";
  if (!out->push_back('"')) [[unlikely]] return false;
  uint64_t start = 0;
  for (uint64_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (static_cast<uint8_t>(c) >= 0x20 && c != '"' && c != '\\') continue;
    if (!out->append(text.substr(start, i - start)) || !out->push_back('\\')) [[unlikely]] return false;
    start = i + 1;
    const char short_form = c == '"' || c == '\\' ? c : c == '\b' ? 'b' : c == '\f' ? 'f' : c == '\n' ? 'n' : c == '\r' ? 'r' : c == '\t' ? 't' : '\0';
    if (short_form) {
      if (!out->push_back(short_form)) [[unlikely]] return false;
    } else if (!out->append("u00") || !out->push_back(kDigits[c >> 4]) || !out->push_back(kDigits[c & 15])) {
      return false;
    }
  }
  return out->append(text.substr(start)) && out->push_back('"');
}

bool json_unescape(ConstByteView json, const JsonNode& node, String* out) { return unescape(body_of(json, node), node.kind, out); }

bool json_text(ConstByteView json, const JsonNode& n, const StackLimit& stack, String* out) {
  if (!stack.enough()) [[unlikely]] return false;
  const StringView s = body_of(json, n);
  static constexpr char kDigits[] = "0123456789abcdef";
  switch (n.kind) {
    case JsonKind::Null: return out->append("null");
    case JsonKind::True: return out->append("true");
    case JsonKind::False: return out->append("false");
    case JsonKind::Integer: case JsonKind::Real: return !s.empty() && out->append(s);
    case JsonKind::Integer5: {
      uint64_t i = 2, v = 0;
      bool big = false;
      if (s.empty()) return false;
      if (s[0] == '-' || s[0] == '+') ++i;
      if (s[0] == '-' && !out->push_back('-')) [[unlikely]] return false;
      for (; i < s.size(); ++i) {
        const int32_t h = hex_digit(s[i]);
        if (h < 0) return false;
        if (v >> 60) big = true;
        else v = v << 4 | static_cast<uint32_t>(h);
      }
      return big ? out->append("9.0e999") : out->append_uint(v);
    }
    case JsonKind::Real5: {
      uint64_t i = 0;
      if (s.empty()) return false;
      if (s[0] == '-') {
        if (!out->push_back('-')) [[unlikely]] return false;
        ++i;
      }
      if (i < s.size() && s[i] == '.' && !out->push_back('0')) [[unlikely]] return false;
      for (; i < s.size(); ++i)
        if (!out->push_back(s[i]) || (s[i] == '.' && (i + 1 == s.size() || !is_digit(s[i + 1])) && !out->push_back('0'))) [[unlikely]] return false;
      return true;
    }
    case JsonKind::Text: case JsonKind::TextEscaped: return out->push_back('"') && out->append(s) && out->push_back('"');
    case JsonKind::Text5: {
      if (!out->push_back('"')) [[unlikely]] return false;
      for (uint64_t i = 0; i < s.size();) {
        const char c = s[i];
        if (c != '\\') {
          const bool low = static_cast<uint8_t>(c) < 0x20;
          if (c == '"' ? !out->append("\\\"") : c == '\t' ? !out->append("\\t") : low ? !out->append("\\u00") || !out->push_back(kDigits[c >> 4]) || !out->push_back(kDigits[c & 15]) : !out->push_back(c)) [[unlikely]] return false;
          ++i;
          continue;
        }
        uint32_t code;
        bool none;
        const uint64_t start = i;
        const char e = i + 1 < s.size() ? s[i + 1] : '\0';
        if (!read_escape(s, &i, &code, &none)) return false;
        if (none) continue;
        bool ok;
        if (e == '\'') ok = out->push_back('\'');
        else if (e == 'v') ok = out->append("\\u000b");
        else if (e == '0') ok = out->append("\\u0000");
        else if (e == 'x') ok = out->append("\\u00") && out->append(s.substr(start + 2, 2));
        else if (e == 'u') ok = out->append(s.substr(start, i - start));
        else ok = out->append(s.substr(start, 2));
        if (!ok) [[unlikely]] return false;
      }
      return out->push_back('"');
    }
    case JsonKind::TextRaw: return json_quote(s, out);
    case JsonKind::Array: case JsonKind::Object: {
      const bool object = n.kind == JsonKind::Object;
      if (!out->push_back(object ? '{' : '[')) [[unlikely]] return false;
      uint64_t count = 0;
      for (uint64_t i = n.body; i < n.end; ++count) {
        JsonNode child;
        if (count && !out->push_back(object && count % 2 ? ':' : ',')) [[unlikely]] return false;
        if (!json_node(json, i, n.end, &child) || !json_text(json, child, stack, out)) return false;
        i = child.end;
      }
      return (!object || count % 2 == 0) && out->push_back(object ? '}' : ']');
    }
  }
  return false;
}

bool json_pretty(ConstByteView json, const JsonNode& n, const StackLimit& stack, StringView indent, uint32_t level, String* out) {
  if (n.kind < JsonKind::Array) return json_text(json, n, stack, out);
  if (!stack.enough()) [[unlikely]] return false;
  const bool object = n.kind == JsonKind::Object;
  const auto line = [&](uint32_t depth) {
    bool ok = out->push_back('\n');
    for (uint32_t i = 0; i < depth && ok; ++i) ok = out->append(indent);
    return ok;
  };
  if (!out->push_back(object ? '{' : '[')) [[unlikely]] return false;
  uint64_t count = 0;
  for (uint64_t i = n.body; i < n.end; ++count) {
    JsonNode child;
    const bool value = object && count % 2;
    if (value ? !out->append(": ") : (count && !out->push_back(',')) || !line(level + 1)) [[unlikely]] return false;
    if (!json_node(json, i, n.end, &child) || !(object && !value ? json_text(json, child, stack, out) : json_pretty(json, child, stack, indent, level + 1, out))) return false;
    i = child.end;
  }
  if (object && count % 2) return false;
  return (count == 0 || line(level)) && out->push_back(object ? '}' : ']');
}

bool json_count(ConstByteView json, const JsonNode& node, uint64_t* out) {
  *out = 0;
  for (uint64_t i = node.body; i < node.end; ++*out) {
    JsonNode child;
    if (!json_node(json, i, node.end, &child)) return false;
    i = child.end;
  }
  return true;
}

JsonFind json_find(ConstByteView json, const JsonNode& root, StringView path, JsonNode* out, uint64_t* label) {
  *out = root;
  *label = 0;
  while (!path.empty()) {
    Step step;
    const JsonFind how = read_step(path, out->kind, &step);
    if (how != JsonFind::Found) return how;
    const JsonNode parent = *out;
    bool found = false;
    if (step.member) {
      for (uint64_t i = parent.body; i < parent.end && !found;) {
        JsonNode name, value;
        if (!json_node(json, i, parent.end, &name) || !is_json_text(name.kind) || !json_node(json, name.end, parent.end, &value)) return JsonFind::Malformed;
        i = value.end;
        const bool plain = !step.escaped && (name.kind == JsonKind::Text || name.kind == JsonKind::TextRaw);
        if (plain) {
          found = body_of(json, name).equals(step.name);
        } else {
          // Compare character by character, without writing either out.
          const StringView a = body_of(json, name), b = step.name;
          const bool ea = name.kind == JsonKind::TextEscaped || name.kind == JsonKind::Text5;
          uint64_t x = 0, y = 0;
          const auto next = [](StringView s, bool escaped, uint64_t* at) -> int64_t {
            while (*at < s.size()) {
              if (escaped && s[*at] == '\\') {
                uint32_t c;
                bool nothing;
                if (!read_escape(s, at, &c, &nothing)) return -2;
                if (!nothing) return c;
                continue;
              }
              return read_utf8(s, at);
            }
            return -1;
          };
          for (;;) {
            const int64_t p = next(a, ea, &x), q = next(b, step.escaped, &y);
            if (p != q || p == -2) break;
            if (p == -1) {
              found = true;
              break;
            }
          }
        }
        if (found) {
          *out = value;
          *label = name.start;
        }
      }
    } else {
      uint64_t number = step.number;
      if (step.from_end) {
        uint64_t count;
        if (!json_count(json, parent, &count)) return JsonFind::Malformed;
        if (number > count) return JsonFind::Missing;
        number = count - number;
      }
      for (uint64_t i = parent.body; i < parent.end && !found; --number) {
        JsonNode value;
        if (!json_node(json, i, parent.end, &value)) return JsonFind::Malformed;
        i = value.end;
        if (number) continue;
        found = true;
        *out = value;
        *label = 0;
        break;
      }
    }
    if (!found) return JsonFind::Missing;
    path = step.rest;
  }
  return JsonFind::Found;
}

bool json_append(ByteBuffer* out, JsonKind kind, ConstByteView body) {
  uint8_t head[9];
  return out->append(ConstByteView(head, make_head(kind, body.size(), head))) && out->append(body);
}

namespace {
// Appends the value at `node` with the change made. *removed: nothing was appended since it is to go.
bool edit_node(ConstByteView json, const JsonNode& node, StringView path, JsonEdit how, ConstByteView value, ByteBuffer* out, JsonFind* result, bool* removed, uint32_t depth);

// What has to be made for the rest of a path that nothing is at.
bool make_rest(StringView path, ConstByteView value, ByteBuffer* out, JsonFind* result, uint32_t depth) {
  if (path.empty()) return out->append(value);
  const uint8_t empty = static_cast<uint8_t>(path[0] == '.' ? JsonKind::Object : JsonKind::Array);
  const ConstByteView json(&empty, 1);
  JsonNode root;
  bool removed;
  return json_node(json, 0, 1, &root) && edit_node(json, root, path, JsonEdit::Insert, value, out, result, &removed, depth + 1);
}

bool edit_node(ConstByteView json, const JsonNode& node, StringView path, JsonEdit how, ConstByteView value, ByteBuffer* out, JsonFind* result, bool* removed, uint32_t depth) {
  *removed = false;
  if (path.empty()) {
    *result = JsonFind::Found;
    if (how == JsonEdit::Remove) return *removed = true;
    if (how == JsonEdit::Insert) return out->append(json.subview(node.start, node.end - node.start));
    return out->append(value);
  }
  Step step;
  *result = depth > 200 ? JsonFind::BadPath : read_step(path, node.kind, &step);
  if (*result != JsonFind::Found) return true;
  const bool adds = how == JsonEdit::Insert || how == JsonEdit::Set;
  // Where the value is, then the body around it.
  JsonNode child;
  uint64_t label = 0;
  const StringView first = path.first(path.size() - step.rest.size());
  *result = json_find(json, node, first, &child, &label);
  ByteBuffer body(out->allocator());
  if (*result == JsonFind::Found) {
    const uint64_t from = step.member ? label : child.start;
    if (!body.append(json.subview(node.body, child.start - node.body))) [[unlikely]] return false;
    bool gone;
    if (!edit_node(json, child, step.rest, how, value, &body, result, &gone, depth + 1)) return false;
    if (*result != JsonFind::Found) return true;
    if (gone) body.truncate(from - node.body);
    if (!body.append(json.subview(child.end, node.end - child.end))) [[unlikely]] return false;
    return json_append(out, node.kind, body.view());
  }
  if (*result != JsonFind::Missing || !adds) return true;
  if (!body.append(json.subview(node.body, node.end - node.body))) [[unlikely]] return false;
  if (step.member) {
    if (!json_append(&body, step.escaped ? JsonKind::TextEscaped : JsonKind::TextRaw, step.name.bytes())) [[unlikely]] return false;
  } else {
    uint64_t count;
    if (!json_count(json, node, &count)) return *result = JsonFind::Malformed, true;
    if (step.from_end ? step.number != 0 : step.number != count) return true;   // only the place right behind the last one can be filled
  }
  *result = JsonFind::Found;
  if (!make_rest(step.rest, value, &body, result, depth)) return false;
  return *result != JsonFind::Found || json_append(out, node.kind, body.view());
}
}  // namespace

bool json_edit(ConstByteView json, StringView path, JsonEdit how, ConstByteView value, ByteBuffer* out, JsonFind* result) {
  out->clear();
  JsonNode root;
  bool removed;
  if (!json_node(json, 0, json.size(), &root)) return *result = JsonFind::Malformed, true;
  if (!edit_node(json, root, path, how, value, out, result, &removed, 0)) return false;
  if (*result != JsonFind::Found) out->clear();
  return *result != JsonFind::Missing || out->append(json);
}

bool json_merge(ConstByteView target, const JsonNode* at, ConstByteView patch, const JsonNode& with, const StackLimit& stack, ByteBuffer* out) {
  if (!stack.enough()) [[unlikely]] return false;
  if (with.kind != JsonKind::Object) return out->append(patch.subview(with.start, with.end - with.start));
  ByteBuffer body(out->allocator());
  String a(out->allocator()), b(out->allocator());
  const auto same = [&](ConstByteView x, const JsonNode& p, ConstByteView y, const JsonNode& q) {
    a.clear();
    b.clear();
    return json_unescape(x, p, &a) && json_unescape(y, q, &b) && a.view().equals(b.view());
  };
  const bool object = at && at->kind == JsonKind::Object;
  if (object) {
    for (uint64_t i = at->body; i < at->end;) {
      JsonNode name, value;
      if (!json_node(target, i, at->end, &name) || !is_json_text(name.kind) || !json_node(target, name.end, at->end, &value)) return false;
      i = value.end;
      bool found = false;
      JsonNode fresh;
      for (uint64_t k = with.body; k < with.end && !found;) {
        JsonNode label;
        if (!json_node(patch, k, with.end, &label) || !is_json_text(label.kind) || !json_node(patch, label.end, with.end, &fresh)) return false;
        k = fresh.end;
        found = same(target, name, patch, label);
      }
      if (found && fresh.kind == JsonKind::Null) continue;
      if (!body.append(target.subview(name.start, (found ? value.start : value.end) - name.start))) [[unlikely]] return false;
      if (found && !json_merge(target, &value, patch, fresh, stack, &body)) return false;
    }
  }
  for (uint64_t k = with.body; k < with.end;) {
    JsonNode label, fresh, name;
    if (!json_node(patch, k, with.end, &label) || !is_json_text(label.kind) || !json_node(patch, label.end, with.end, &fresh)) return false;
    k = fresh.end;
    bool found = false;
    for (uint64_t i = object ? at->body : 0; object && i < at->end && !found;) {
      JsonNode value;
      if (!json_node(target, i, at->end, &name) || !json_node(target, name.end, at->end, &value)) return false;
      i = value.end;
      found = same(target, name, patch, label);
    }
    if (found || fresh.kind == JsonKind::Null) continue;
    if (!body.append(patch.subview(label.start, label.end - label.start)) || !json_merge(target, nullptr, patch, fresh, stack, &body)) return false;
  }
  return json_append(out, JsonKind::Object, body.view());
}

}  // namespace database::sqlite
