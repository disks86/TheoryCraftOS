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

#include "Document/Pdf/Reader/PdfDocument.hpp"
#include "Document/Pdf/Reader/PdfText.hpp"

#include "Document/Pdf/Reader/FontNames.hpp"
#include "Font/Shaper.hpp"

namespace document::pdf {

namespace {

constexpr uint32_t kEnd = 0xFFFFFFFF;

bool blank(uint32_t c) { return c == ' ' || (c >= 9 && c <= 13) || c == 0xA0 || (c >= 0x2000 && c <= 0x200A) || c == 0x202F || c == 0x3000; }
// What upper and lower case have in common, for the alphabets that have them one to one.
uint32_t folded(uint32_t c) {
  if (c < 0x80) return c >= 'A' && c <= 'Z' ? c + 32 : c;
  if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;
  if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177) || (c >= 0x1E00 && c <= 0x1EFF) || (c >= 0x460 && c <= 0x4FF && (c < 0x482 || c > 0x489) && (c < 0x4C0 || c > 0x4CF))) return c | 1;
  if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E) || (c >= 0x4C1 && c <= 0x4CE)) return c + (c & 1);
  if (c == 0x178) return 0xFF;
  if (c >= 0x391 && c <= 0x3A9) return c + 32;
  if (c == 0x3C2) return 0x3C3;
  if (c >= 0x410 && c <= 0x42F) return c + 32;
  if (c >= 0x400 && c <= 0x40F) return c + 80;
  if (c >= 0x531 && c <= 0x556) return c + 48;
  if (c == 0x2019 || c == 0x2018) return '\'';
  if (c == 0x201C || c == 0x201D) return '"';
  if (c == 0x2010 || c == 0x2011 || c == 0x2013) return '-';
  return c;
}

double dot(Point a, Point b) { return a.x * b.x + a.y * b.y; }
double length(Point a) { return xps::xps_sqrt(dot(a, a)); }

}  // namespace

void PageText::clear() {
  text_.clear();
  characters_.clear();
  failed_ = false;
  size_ = 0;
  line_ = 0;
}

void PageText::character(StringView said, const Matrix& m, double advance, double ascent, double descent, bool vertical) {
  if (said.empty() || failed_) return;
  if (characters_.count() >= kMaxCharacters) {
    failed_ = true;
    return;
  }
  Point corners[4] = {m.apply({0, descent}), m.apply({advance, descent}), m.apply({advance, ascent}), m.apply({0, ascent})};
  if (vertical) corners[0] = m.apply({-0.5, 0}), corners[1] = m.apply({0.5, 0}), corners[2] = m.apply({0.5, advance}), corners[3] = m.apply({-0.5, advance});
  Box box{corners[0].x, corners[0].y, corners[0].x, corners[0].y};
  for (const Point& p : corners) box = {p.x < box.x0 ? p.x : box.x0, p.y < box.y0 ? p.y : box.y0, p.x > box.x1 ? p.x : box.x1, p.y > box.y1 ? p.y : box.y1};
  const Point start = m.apply({0, 0}), end = vertical ? m.apply({0, advance}) : m.apply({advance, 0});
  Point along = vertical ? m.apply_vector({0, -1}) : m.apply_vector({1, 0});
  const double size = length(m.apply_vector({0, 1})), run = length(along);
  if (!(size > 0 && size < 1e7) || !(run > 0)) return;
  along = {along.x / run, along.y / run};
  // Letters drawn twice, a little apart, to look bold are there once.
  const uint64_t n = characters_.count();
  for (uint64_t i = n > 48 ? n - 48 : 0; i < n; ++i) {
    const Character& c = characters_[i];
    const double dx = c.box.x0 - box.x0, dy = c.box.y0 - box.y0;
    if (dx < size * 0.1 && dx > -size * 0.1 && dy < size * 0.1 && dy > -size * 0.1 && text_.view().without_prefix(c.offset).first(c.size).equals(said)) return;
  }
  const bool white = said.size() == 1 && blank(static_cast<uint8_t>(said[0]));
  if (size_ > 0) {
    const Point gap{start.x - end_.x, start.y - end_.y};
    const double bigger = size > size_ ? size : size_, forward = dot(gap, direction_), across = dot(gap, {-direction_.y, direction_.x});
    const bool turned = dot(along, direction_) < 0.9;
    const bool ends_blank = text_.size() != 0 && blank(static_cast<uint8_t>(text_[text_.size() - 1]));
    if (turned || across > bigger * 0.6 || across < -bigger * 0.6 || forward < -bigger * 1.5 || (forward > bigger * 6 && !white)) {
      // (the space a line ended with is not worth keeping)
      ++line_;
      if (!text_.push_back('\n')) [[unlikely]] failed_ = true;
    } else if (forward > (size < size_ ? size : size_) * 0.17 && !white && !ends_blank) {
      if (!text_.push_back(' ')) [[unlikely]] failed_ = true;
    }
  }
  Character c;
  c.offset = static_cast<uint32_t>(text_.size());
  c.line = line_;
  c.box = box;
  // Ligatures that the file gives as one character are written out, so that they can be found.
  constexpr StringView kLigatures[] = {"ff", "fi", "fl", "ffi", "ffl", "st", "st"};
  uint64_t at = 0;
  while (at < said.size()) {
    uint64_t next = at;
    const uint32_t code = font::decode_utf8(said, &next);
    const StringView part = code >= 0xFB00 && code <= 0xFB06 ? kLigatures[code - 0xFB00] : blank(code) ? StringView(" ") : said.without_prefix(at).first(next - at);
    if (code >= 0x20 || blank(code)) failed_ |= !text_.append(part);
    at = next;
  }
  c.size = static_cast<uint32_t>(text_.size() - c.offset);
  if (c.size != 0 && !characters_.push_back(c)) [[unlikely]] failed_ = true;
  end_ = end;
  direction_ = along;
  size_ = size;
}

uint64_t PageText::match(StringView words, uint64_t at) const {
  const StringView text = text_.view();
  uint64_t w = 0;
  while (w < words.size()) {
    uint64_t w_next = w, at_next = at;
    const uint32_t want = font::decode_utf8(words, &w_next), have = font::decode_utf8(text, &at_next);
    if (have == kEnd) return 0;
    if (blank(want)) {
      if (!blank(have)) return 0;
      while (w < words.size() && (w_next = w, blank(font::decode_utf8(words, &w_next)))) w = w_next;
      while (at < text.size() && (at_next = at, blank(font::decode_utf8(text, &at_next)))) at = at_next;
      continue;
    }
    if (folded(want) == folded(have)) {
      w = w_next;
      at = at_next;
      continue;
    }
    // A word divided at the end of a line.
    uint64_t after = at_next;
    if (w != 0 && (have == '-' || have == 0xAD || have == 0x2010) && font::decode_utf8(text, &after) == '\n') {
      at = after;
      continue;
    }
    return 0;
  }
  return at;
}

bool PageText::find(StringView words, uint64_t from, bool backwards, uint64_t* begin, uint64_t* end) const {
  words = words.trimmed();
  if (words.empty()) return false;
  const StringView text = text_.view();
  const auto inside = [&](uint64_t i) { return (static_cast<uint8_t>(text[i]) & 0xC0) == 0x80; };   // of a character
  if (!backwards) {
    for (uint64_t i = from; i < text.size(); ++i) {
      if (inside(i)) continue;
      if (const uint64_t e = match(words, i)) {
        *begin = i;
        *end = e;
        return true;
      }
    }
    return false;
  }
  for (uint64_t i = from < text.size() ? from : text.size(); i-- > 0;) {
    if (inside(i)) continue;
    if (const uint64_t e = match(words, i)) {
      *begin = i;
      *end = e;
      return true;
    }
  }
  return false;
}

uint64_t PageText::place_at(double x, double y) const {
  uint64_t best = 0;
  double least = 1e300;
  for (uint64_t i = 0; i < characters_.count(); ++i) {
    const Box& b = characters_[i].box;
    const double dx = x < b.x0 ? b.x0 - x : x > b.x1 ? x - b.x1 : 0, dy = y < b.y0 ? b.y0 - y : y > b.y1 ? y - b.y1 : 0;
    const double d = dx + dy * 8;   // the line the point is on counts for more
    if (d < least) {
      least = d;
      best = i + (x > (b.x0 + b.x1) / 2);
    }
  }
  return best;
}

void PageText::word_at(uint64_t place, uint64_t* first, uint64_t* last) const {
  const uint64_t n = characters_.count();
  if (n == 0) {
    *first = *last = 0;
    return;
  }
  if (place >= n) place = n - 1;
  const auto in_word = [&](uint64_t i) {
    uint64_t at = characters_[i].offset;
    const uint32_t c = font::decode_utf8(text_.view(), &at);
    return c >= 0x80 ? !blank(c) && !(c >= 0x2000 && c < 0x2070) : (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '\'';
  };
  const auto joined = [&](uint64_t i) { return characters_[i].offset + characters_[i].size == characters_[i + 1].offset; };   // no space between this and the next
  *first = place;
  *last = place + 1;
  if (!in_word(place)) return;
  while (*first > 0 && in_word(*first - 1) && joined(*first - 1)) --*first;
  while (*last < n && in_word(*last) && joined(*last - 1)) ++*last;
}

void PageText::line_at(uint64_t place, uint64_t* first, uint64_t* last) const {
  const uint64_t n = characters_.count();
  if (n == 0) {
    *first = *last = 0;
    return;
  }
  if (place >= n) place = n - 1;
  const uint32_t line = characters_[place].line;
  *first = place;
  *last = place + 1;
  while (*first > 0 && characters_[*first - 1].line == line) --*first;
  while (*last < n && characters_[*last].line == line) ++*last;
}

StringView PageText::between(uint64_t first, uint64_t last) const {
  const uint64_t n = characters_.count();
  if (last > n) last = n;
  if (first >= last) return {};
  const uint64_t from = characters_[first].offset, to = uint64_t{characters_[last - 1].offset} + characters_[last - 1].size;
  return text_.view().without_prefix(from).first(to - from);
}

void PageText::characters_of(uint64_t begin, uint64_t end, uint64_t* first, uint64_t* last) const {
  const auto before = [&](uint64_t offset) {   // the first character that begins at or after it
    uint64_t low = 0, high = characters_.count();
    while (low < high) {
      const uint64_t middle = low + (high - low) / 2;
      if (characters_[middle].offset < offset) low = middle + 1;
      else high = middle;
    }
    return low;
  };
  *first = before(begin);
  if (*first > 0 && uint64_t{characters_[*first - 1].offset} + characters_[*first - 1].size > begin) --*first;
  *last = before(end);
}

}  // namespace document::pdf
