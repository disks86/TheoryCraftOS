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
#include "Process/DosWildcard.hpp"

namespace process {

namespace {

constexpr uint32_t kMaxExpression = 520, kMaxName = 300;

char upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; }

// The upper case of a code point, as RtlUpcaseUnicodeChar has it for the Latin, Greek and Cyrillic letters (the scripts file names are written in here).
uint32_t fold(uint32_t c) {
  if (c < 0x80) return c - 'a' < 26u ? c - 32 : c;
  if (c - 0xE0u < 0x1Fu && c != 0xF7) return c - 0x20;      // à..þ (not ÷)
  if (c == 0xFF) return 0x178;
  if (c - 0x100u < 0x38u || c - 0x14Au < 0x2Eu) return c & ~1u;      // Ā..ķ, Ŋ..ŷ: pairs, the upper case even
  if (c - 0x139u < 0x10u || c - 0x179u < 0x6u) return (c & 1u) ? c : c - 1;      // Ĺ..ň, Ź..ž: pairs, the upper case odd
  if (c - 0x3B1u < 0x19u && c != 0x3C2) return c - 0x20;      // α..ω (not the final ς)
  if (c - 0x430u < 0x20u) return c - 0x20;      // а..я
  if (c - 0x450u < 0x10u) return c - 0x50;      // ѐ..џ
  return c;
}

// UTF-8 to code points; the count, or -1 if it is malformed or longer than `capacity`.
int64_t decode(StringView text, uint32_t* out, uint32_t capacity) {
  uint32_t n = 0;
  for (uint64_t i = 0; i < text.size();) {
    const uint8_t b = static_cast<uint8_t>(text[i]);
    uint32_t cp = b, extra = 0;
    if (b >= 0x80) {
      if ((b & 0xE0) == 0xC0) cp = b & 0x1F, extra = 1;
      else if ((b & 0xF0) == 0xE0) cp = b & 0x0F, extra = 2;
      else if ((b & 0xF8) == 0xF0) cp = b & 0x07, extra = 3;
      else return -1;
    }
    if (extra >= text.size() - i) [[unlikely]] { if (extra != 0) return -1; }
    for (uint32_t k = 1; k <= extra; ++k) {
      const uint8_t c = static_cast<uint8_t>(text[i + k]);
      if ((c & 0xC0) != 0x80) [[unlikely]] return -1;
      cp = (cp << 6) | (c & 0x3F);
    }
    if (n >= capacity) [[unlikely]] return -1;
    out[n++] = cp;
    i += extra + 1;
  }
  return n;
}

// Trailing run of dots and spaces: dropped if it ends with a space, else reduced to one dot.
uint32_t normalise(StringView pattern, char* out, uint32_t capacity) {
  uint64_t end = pattern.size();
  while (end > 0 && (pattern[end - 1] == '.' || pattern[end - 1] == ' ')) --end;
  const bool run = end < pattern.size();
  const bool ends_with_space = run && pattern[pattern.size() - 1] == ' ';
  uint32_t n = 0;
  for (uint64_t i = 0; i < end; ++i) {
    if (n >= capacity) [[unlikely]] return 0;
    out[n++] = pattern[i];
  }
  if (run && !ends_with_space) {
    if (n >= capacity) [[unlikely]] return 0;
    out[n++] = '.';
  }
  return n;
}

// Matches `name` against an NT expression (both as code points, the expression already upper case).
bool match(const uint32_t* expr, uint32_t elen, const uint32_t* name, uint32_t nlen) {
  if (elen > kMaxExpression || nlen > kMaxName) return false;
  int64_t last_dot = -1;
  for (uint32_t i = 0; i < nlen; ++i) if (name[i] == '.') last_dot = i;
  // cur[pi]: the expression up to pi matches the name up to the current position; `until[pi]` is how far a '<' at pi that started earlier may still consume.
  bool cur[kMaxExpression + 2] = {}, next[kMaxExpression + 2] = {};
  int64_t until[kMaxExpression + 2];
  for (uint32_t i = 0; i < elen + 2; ++i) until[i] = -1;
  cur[0] = true;
  for (uint32_t ni = 0; ni <= nlen; ++ni) {
    for (uint32_t i = 0; i < elen + 2; ++i) next[i] = false;
    const bool at_end = ni >= nlen;
    const uint32_t c = at_end ? 0 : name[ni];
    for (uint32_t pi = 0; pi < elen; ++pi) {
      const uint32_t e = expr[pi];
      if (e == '<' && until[pi] >= static_cast<int64_t>(ni)) cur[pi + 1] = true;      // an earlier '<' reaches here
      if (!cur[pi]) continue;
      if (e == '*') {
        cur[pi + 1] = true;
        if (!at_end) next[pi] = true;
      } else if (e == '<') {
        cur[pi + 1] = true;
        const int64_t reach = last_dot >= static_cast<int64_t>(ni) ? last_dot + 1 : static_cast<int64_t>(nlen);
        if (reach > until[pi]) until[pi] = reach;
      } else if (e == '>') {
        if (!at_end && (c != '.' || ni + 1 == nlen)) next[pi + 1] = true;      // (a '.' that ends the name is a character for it too)
        if (at_end || c == '.') {
          uint32_t j = pi;
          while (j < elen && expr[j] == '>') ++j;
          cur[j] = true;
        }
      } else if (e == '"') {
        if (!at_end && c == '.') next[pi + 1] = true;
        if (at_end) cur[pi + 1] = true;
      } else if (e == '?') {
        if (!at_end) next[pi + 1] = true;
      } else if (!at_end && e == fold(c)) {
        next[pi + 1] = true;
      }
    }
    if (ni == nlen) return cur[elen];
    for (uint32_t i = 0; i < elen + 2; ++i) cur[i] = next[i];
  }
  return false;
}

}  // namespace

uint32_t dos_short_name(StringView name, char* out, uint32_t capacity) {
  if (name.empty() || name.size() > 255 || capacity < 16) return 0;
  if (name.equals(".") || name.equals("..")) return 0;
  if (name[name.size() - 1] == '.' || name[name.size() - 1] == ' ') return 0;      // (a name only the NT names reach, with its trailing dots or spaces, gets no alias that matches like one: Windows' "a.." does not answer ">>>")
  auto bad = [](char c) { return c == ' ' || c == '"' || c == '/' || c == '\\' || c == '[' || c == ']' || c == ':' || c == ';' || c == '=' || c == ',' || c == '+' || c == '*' ||
                                 c == '?' || c == '<' || c == '>' || c == '|' || static_cast<uint8_t>(c) >= 0x80; };
  for (uint64_t i = 0; i < name.size(); ++i) if (static_cast<uint8_t>(name[i]) >= 0x80) return 0;      // (no alias is made for names outside ASCII)
  uint64_t first = 0;
  while (first < name.size() && name[first] == '.') ++first;
  const bool leading_dot = first > 0;
  int64_t dot = -1;
  uint32_t dots = 0;
  for (uint64_t i = 0; i < name.size(); ++i) if (name[i] == '.') { ++dots; if (i >= first) dot = static_cast<int64_t>(i); }
  const uint64_t base_end = dot >= 0 ? static_cast<uint64_t>(dot) : name.size();
  const uint64_t base_len = base_end - first, ext_len = dot >= 0 ? name.size() - static_cast<uint64_t>(dot) - 1 : 0;
  bool clean = true;
  for (uint64_t i = 0; i < name.size(); ++i) if (bad(name[i])) clean = false;
  if (dots <= 1 && !leading_dot && base_len >= 1 && base_len <= 8 && ext_len <= 3 && clean) return 0;      // already a valid 8.3 name
  uint32_t n = 0;
  char base[8];
  uint32_t b = 0;
  const uint32_t base_limit = leading_dot ? 2 : 6;
  for (uint64_t i = first; i < base_end && b < base_limit; ++i) if (!bad(name[i]) && name[i] != '.') base[b++] = upper(name[i]);
  for (uint32_t i = 0; i < b; ++i) out[n++] = base[i];
  if (leading_dot) for (uint32_t i = 0; i < 4; ++i) out[n++] = '0';      // (the alias of such a name carries a hash)
  out[n++] = '~';
  out[n++] = '1';
  if (dot >= 0) {
    uint32_t e = 0;
    char ext[3];
    for (uint64_t i = static_cast<uint64_t>(dot) + 1; i < name.size() && e < 3; ++i) if (!bad(name[i]) && name[i] != '.') ext[e++] = upper(name[i]);
    if (e > 0) {
      out[n++] = '.';
      for (uint32_t i = 0; i < e; ++i) out[n++] = ext[i];
    }
  }
  return n;
}

bool nt_expression_matches(StringView expression, StringView name) {
  if (expression.size() > kMaxExpression || name.size() > 4 * 255) return false;
  uint32_t expr[kMaxExpression], text[kMaxName];
  const int64_t elen = decode(expression, expr, kMaxExpression);
  if (elen < 0) [[unlikely]] return false;
  for (int64_t i = 0; i < elen; ++i) expr[i] = fold(expr[i]);
  const uint32_t e = static_cast<uint32_t>(elen);
  if (name.equals(".") || name.equals("..")) {      // (as NTFS answers for them: they stand for the empty name and ".")
    const uint32_t dot = '.';
    return match(expr, e, &dot, 0) || match(expr, e, &dot, 1);   // (the empty name: nothing of it is read)
  }
  const int64_t nlen = decode(name, text, kMaxName);
  if (nlen < 0) [[unlikely]] return false;
  if (match(expr, e, text, static_cast<uint32_t>(nlen))) return true;
  char alias[16];
  const uint32_t alias_length = dos_short_name(name, alias, sizeof(alias));
  if (alias_length == 0) return false;
  for (uint32_t i = 0; i < alias_length; ++i) text[i] = static_cast<uint8_t>(alias[i]);
  return match(expr, e, text, alias_length);
}

int nt_compare_names(StringView a, StringView b) {
  uint32_t x[kMaxName], y[kMaxName];
  const int64_t xn = decode(a, x, kMaxName), yn = decode(b, y, kMaxName);
  if (xn < 0 || yn < 0) [[unlikely]] return a.compare(b);      // (not UTF-8: by the bytes)
  // The UTF-16 code units one after the other: a code point above the BMP is its two surrogates (and has no case).
  auto unit = [](const uint32_t* cps, int64_t count, int64_t index, bool low) -> uint32_t {
    if (index >= count) return 0;
    const uint32_t c = cps[index];
    if (c < 0x10000) return fold(c);
    return low ? 0xDC00 + ((c - 0x10000) & 0x3FF) : 0xD800 + ((c - 0x10000) >> 10);
  };
  int64_t i = 0, j = 0;
  bool i_low = false, j_low = false;
  while (i < xn && j < yn) {
    const uint32_t u = unit(x, xn, i, i_low), v = unit(y, yn, j, j_low);
    if (u != v) return u < v ? -1 : 1;
    if (x[i] >= 0x10000 && !i_low) i_low = true; else { ++i; i_low = false; }
    if (y[j] >= 0x10000 && !j_low) j_low = true; else { ++j; j_low = false; }
  }
  return (i < xn) - (j < yn);
}

uint32_t dos_pattern_to_expression(StringView pattern, char* out, uint32_t capacity) {
  if (pattern.size() > kMaxExpression || capacity == 0) return 0;
  char plain[kMaxExpression];
  const uint32_t n = normalise(pattern, plain, kMaxExpression);
  if (n > capacity) return 0;
  for (uint32_t i = 0; i < n; ++i) {
    const char c = plain[i], next = i + 1 < n ? plain[i + 1] : 0;
    out[i] = c == '?' ? '>' : c == '.' && (next == '?' || next == '*' || next == 0) ? '"' : c == '*' && next == '.' ? '<' : c;
  }
  return n;
}

bool dos_wildcard_matches(StringView pattern, StringView name) {
  if (pattern.size() > 255 || name.size() > 255) return false;
  char expression[kMaxExpression];
  const uint32_t length = dos_pattern_to_expression(pattern, expression, kMaxExpression);
  if (length == 0) return false;
  return nt_expression_matches(StringView(expression, length), name);
}

}  // namespace process
