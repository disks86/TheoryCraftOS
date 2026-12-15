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

// Text as characters (code points) rather than bytes, for the functions that count, compare and search text. Bytes that are not UTF-8 count as one
// character each and are never changed.
#pragma once
#include <stdint.h>

#include "Regex/CaseFold.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace spreadsheet {

// The character that starts at text[*at] (*at < size), moving *at past it. A byte that starts no valid character reads as 0xDC00 + the byte (no character is
// that), so that different ones stay different.
inline uint32_t next_character(StringView text, uint64_t* at) {
  const uint8_t lead = static_cast<uint8_t>(text[(*at)++]);
  if (lead < 0x80) return lead;
  const uint32_t more = lead >= 0xC2 && lead < 0xE0 ? 1 : lead >= 0xE0 && lead < 0xF0 ? 2 : lead >= 0xF0 && lead < 0xF5 ? 3 : 0;
  if (more == 0 || more > text.size() - *at) return 0xDC00u + lead;
  uint32_t value = lead & (0x3Fu >> more);
  for (uint32_t i = 0; i < more; ++i) {
    const uint8_t next = static_cast<uint8_t>(text[*at + i]);
    if ((next & 0xC0) != 0x80) return 0xDC00u + lead;
    value = value << 6 | (next & 0x3Fu);
  }
  static constexpr uint32_t kLeast[4] = {0, 0x80, 0x800, 0x10000};
  if (value < kLeast[more] || value > 0x10FFFF || (value >= 0xD800 && value < 0xE000)) return 0xDC00u + lead;
  *at += more;
  return value;
}

[[nodiscard]] inline bool append_character(String* out, uint32_t c) {
  if (c < 0x80) return out->push_back(static_cast<char>(c));
  if (c >= 0xDC00 && c < 0xDD00) return out->push_back(static_cast<char>(c - 0xDC00));   // (see next_character)
  if (c >= 0x10000 && !out->push_back(static_cast<char>(0xF0 | c >> 18))) [[unlikely]] return false;
  if (c >= 0x800 && !out->push_back(static_cast<char>(c >= 0x10000 ? 0x80 | (c >> 12 & 0x3F) : 0xE0 | c >> 12))) [[unlikely]] return false;
  return out->push_back(static_cast<char>(c >= 0x800 ? 0x80 | (c >> 6 & 0x3F) : 0xC0 | c >> 6)) && out->push_back(static_cast<char>(0x80 | (c & 0x3F)));
}

inline uint64_t character_count(StringView text) {
  uint64_t count = 0;
  for (uint64_t at = 0; at < text.size(); ++count) (void)next_character(text, &at);
  return count;
}

// Where character number `index` (from 0) starts; the end of the text if it has fewer.
inline uint64_t character_offset(StringView text, uint64_t index) {
  uint64_t at = 0;
  for (; index > 0 && at < text.size(); --index) (void)next_character(text, &at);
  return at;
}

inline uint32_t lower_character(uint32_t c) { return c < 0x80 ? c + (static_cast<uint32_t>(c - 'A') < 26 ? 32 : 0) : regex::casefold::simple_lower(c); }
inline uint32_t upper_character(uint32_t c) { return c < 0x80 ? c - (static_cast<uint32_t>(c - 'a') < 26 ? 32 : 0) : regex::casefold::simple_upper(c); }
// The same for characters that differ in their case only.
inline uint32_t fold_character(uint32_t c) { return c < 0x80 ? lower_character(c) : regex::casefold::canonical(c, true); }

// -1, 0 or 1, without regard to case.
inline int compare_text(StringView a, StringView b) {
  uint64_t i = 0, k = 0;
  while (i < a.size() && k < b.size()) {
    const uint32_t x = fold_character(next_character(a, &i)), y = fold_character(next_character(b, &k));
    if (x != y) return x < y ? -1 : 1;
  }
  return static_cast<int>(i < a.size()) - static_cast<int>(k < b.size());
}

// Has the text a wildcard (or something a '~' keeps from being one)?
inline bool has_wildcards(StringView pattern) { return pattern.contains('*') || pattern.contains('?') || pattern.contains('~'); }

// Does the pattern fit the text, without regard to case? '?' stands for any character, '*' for any number of them, '~' takes the meaning from the one after
// it. `whole`: all of the text; otherwise its beginning is enough. *steps counts the work.
inline bool fits_pattern(StringView pattern, StringView text, bool whole, uint64_t* steps) {
  uint64_t p = 0, t = 0, star_p = StringView::npos, star_t = 0;
  for (;;) {
    ++*steps;
    if (p >= pattern.size() && (!whole || t >= text.size())) return true;
    if (p < pattern.size()) {
      uint64_t next = p;
      uint32_t want = next_character(pattern, &next);
      if (want == '*') {
        star_p = p = next;
        star_t = t;
        continue;
      }
      const bool any = want == '?';
      if (want == '~' && next < pattern.size() && (pattern[next] == '*' || pattern[next] == '?' || pattern[next] == '~')) want = next_character(pattern, &next);
      if (t < text.size()) {
        uint64_t after = t;
        const uint32_t have = next_character(text, &after);
        if (any || fold_character(want) == fold_character(have)) {
          p = next;
          t = after;
          continue;
        }
      }
    }
    if (star_p == StringView::npos || star_t >= text.size()) return false;
    (void)next_character(text, &star_t);   // the last '*' takes one more
    p = star_p;
    t = star_t;
  }
}

// Text put together piece by piece; ok() says whether there was memory for all of it.
class TextBuilder {
 public:
  explicit TextBuilder(allocators::IAllocator& allocator) : text_(allocator) {}
  void add(StringView text) { ok_ = ok_ && text_.append(text); }
  void add(char c) { ok_ = ok_ && text_.push_back(c); }
  void add_character(uint32_t c) { ok_ = ok_ && append_character(&text_, c); }
  bool ok() const { return ok_; }
  StringView view() const { return text_.view(); }

 private:
  String text_;
  bool ok_ = true;
};

}  // namespace spreadsheet
