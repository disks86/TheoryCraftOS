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

#include "Presentation/Xml.hpp"

namespace presentation::xml {

namespace {

constexpr bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
constexpr bool is_digit(char c) { return static_cast<uint8_t>(c - '0') < 10; }
constexpr int32_t hex_value(char c) {
  const uint8_t lower = static_cast<uint8_t>(c | 0x20);
  return is_digit(c) ? c - '0' : static_cast<uint8_t>(lower - 'a') < 6 ? lower - 'a' + 10 : -1;
}

[[nodiscard]] bool append_utf8(String* out, uint32_t code_point) {
  if (code_point == 0 || code_point > 0x10FFFF || code_point - 0xD800 <= 0x7FFu) code_point = 0xFFFD;
  char bytes[4];
  uint32_t count = 0;
  if (code_point < 0x80) {
    bytes[count++] = static_cast<char>(code_point);
  } else if (code_point < 0x800) {
    bytes[count++] = static_cast<char>(0xC0 | (code_point >> 6));
    bytes[count++] = static_cast<char>(0x80 | (code_point & 0x3F));
  } else if (code_point < 0x10000) {
    bytes[count++] = static_cast<char>(0xE0 | (code_point >> 12));
    bytes[count++] = static_cast<char>(0x80 | ((code_point >> 6) & 0x3F));
    bytes[count++] = static_cast<char>(0x80 | (code_point & 0x3F));
  } else {
    bytes[count++] = static_cast<char>(0xF0 | (code_point >> 18));
    bytes[count++] = static_cast<char>(0x80 | ((code_point >> 12) & 0x3F));
    bytes[count++] = static_cast<char>(0x80 | ((code_point >> 6) & 0x3F));
    bytes[count++] = static_cast<char>(0x80 | (code_point & 0x3F));
  }
  return out->append(StringView(bytes, count));
}

// The reference that starts at text[at] (a '&'): its character in `*code_point` and its length in `*length`. False if it is none.
bool reference_at(StringView text, uint64_t at, uint32_t* code_point, uint64_t* length) {
  constexpr uint64_t kLongest = 16;   // "&#x10FFFF;" and some leading zeros
  const uint64_t limit = text.size() - at < kLongest ? text.size() : at + kLongest;
  const uint64_t end = text.find(';', at + 1);
  if (end == StringView::npos || end >= limit) return false;
  const StringView name = text.substr(at + 1, end - at - 1);
  *length = end - at + 1;
  struct Named {
    StringView name;
    char character;
  };
  constexpr Named kNamed[] = {{"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}};
  for (const Named& named : kNamed) {
    if (name.equals(named.name)) {
      *code_point = static_cast<uint8_t>(named.character);
      return true;
    }
  }
  if (name.size() < 2 || name[0] != '#') return false;
  const bool hex = name[1] == 'x';
  const StringView digits = name.substr(hex ? 2 : 1);
  if (digits.empty()) return false;
  uint32_t value = 0;
  for (const char c : digits) {
    const int32_t digit = hex ? hex_value(c) : is_digit(c) ? c - '0' : -1;
    if (digit < 0) return false;
    value = value * (hex ? 16 : 10) + static_cast<uint32_t>(digit);
    if (value > 0x10FFFF) value = 0x110000;   // (no character; and the number cannot wrap)
  }
  *code_point = value;
  return true;
}

// The attribute that starts at or after `*at` in the inside of a start tag: its name and its value as written. Moves `*at` past it.
// False when there are no more.
bool attribute_at(StringView text, uint64_t* at, StringView* name, StringView* value) {
  uint64_t i = *at;
  for (;;) {
    while (i < text.size() && (is_space(text[i]) || text[i] == '/')) ++i;
    if (i >= text.size()) {
      *at = i;
      return false;
    }
    const uint64_t name_start = i;
    while (i < text.size() && !is_space(text[i]) && text[i] != '=' && text[i] != '/') ++i;
    const StringView found = text.substr(name_start, i - name_start);
    while (i < text.size() && is_space(text[i])) ++i;
    if (i >= text.size() || text[i] != '=') {
      if (found.empty()) ++i;   // (a stray '=' cannot be here; whatever it is, it is passed)
      continue;                 // a name without a value: not an attribute
    }
    ++i;
    while (i < text.size() && is_space(text[i])) ++i;
    if (i >= text.size()) {
      *at = i;
      return false;
    }
    uint64_t value_start = i, value_end;
    if (text[i] == '"' || text[i] == '\'') {
      const uint64_t close = text.find(text[i], i + 1);
      value_start = i + 1;
      value_end = close == StringView::npos ? text.size() : close;
      i = close == StringView::npos ? text.size() : close + 1;
    } else {   // (not XML, but harmless to take: a value without quotes ends at a blank)
      while (i < text.size() && !is_space(text[i])) ++i;
      value_end = i;
    }
    *at = i;
    if (found.empty()) continue;
    *name = found;
    *value = text.substr(value_start, value_end - value_start);
    return true;
  }
}

}  // namespace

StringView local_name(StringView qualified) {
  const uint64_t colon = qualified.find(':');
  return colon == StringView::npos ? qualified : qualified.substr(colon + 1);
}

bool append_decoded(String* out, StringView raw) {
  uint64_t from = 0;
  for (;;) {
    const uint64_t amp = raw.find('&', from);
    if (amp == StringView::npos) return out->append(raw.substr(from));
    if (!out->append(raw.substr(from, amp - from))) [[unlikely]] return false;
    uint32_t code_point = 0;
    uint64_t length = 0;
    if (reference_at(raw, amp, &code_point, &length)) {
      if (!append_utf8(out, code_point)) [[unlikely]] return false;
      from = amp + length;
    } else {
      if (!out->push_back('&')) [[unlikely]] return false;
      from = amp + 1;
    }
  }
}

bool append_escaped(String* out, StringView text, bool attribute) {
  uint64_t from = 0;
  for (uint64_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    StringView with;
    switch (c) {
      case '&': with = "&amp;"; break;
      case '<': with = "&lt;"; break;
      case '>': with = "&gt;"; break;
      case '"':
        if (!attribute) continue;
        with = "&quot;";
        break;
      case '\t':
        if (!attribute) continue;
        with = "&#9;";
        break;
      case '\n':
        if (!attribute) continue;
        with = "&#10;";
        break;
      case '\r': with = "&#13;"; break;   // (a reader makes a bare CR a line feed, in text too)
      default:
        if (static_cast<uint8_t>(c) >= 0x20) continue;
        break;   // a control character: left out
    }
    if (!out->append(text.substr(from, i - from)) || !out->append(with)) [[unlikely]] return false;
    from = i + 1;
  }
  return out->append(text.substr(from));
}

Reader::Reader(StringView document) : document_(document) {
  if (document_.starts_with("\xEF\xBB\xBF")) at_ = 3;   // the byte order mark
}

Event Reader::next() {
  if (event_ == Event::Eof) return event_;
  if (event_ == Event::End && depth_ != 0) --depth_;
  if (event_ == Event::Start && self_closing_) {
    self_closing_ = false;
    attributes_ = StringView();
    return event_ = Event::End;
  }
  cdata_ = false;
  text_ = StringView();
  const StringView doc = document_;
  for (;;) {
    if (at_ >= doc.size()) return event_ = Event::Eof;
    if (doc[at_] != '<') {
      const uint64_t end = doc.find('<', at_);
      const uint64_t stop = end == StringView::npos ? doc.size() : end;
      text_ = doc.substr(at_, stop - at_);
      at_ = stop;
      return event_ = Event::Text;
    }
    const StringView rest = doc.substr(at_);
    if (rest.starts_with("<!--")) {
      const uint64_t end = doc.find("-->", at_ + 4);
      at_ = end == StringView::npos ? doc.size() : end + 3;
      continue;
    }
    if (rest.starts_with("<![CDATA[")) {
      const uint64_t start = at_ + 9, end = doc.find("]]>", start);
      const uint64_t stop = end == StringView::npos ? doc.size() : end;
      text_ = doc.substr(start, stop - start);
      at_ = end == StringView::npos ? doc.size() : end + 3;
      cdata_ = true;
      return event_ = Event::Text;
    }
    if (rest.starts_with("<?")) {
      const uint64_t end = doc.find("?>", at_ + 2);
      at_ = end == StringView::npos ? doc.size() : end + 2;
      continue;
    }
    if (rest.starts_with("<!")) {
      // A DOCTYPE (or another declaration): up to its '>', which is not one inside quotes or inside the [ ] of an internal subset.
      uint32_t brackets = 0;
      char quote = 0;
      uint64_t i = at_ + 2;
      for (; i < doc.size(); ++i) {
        const char c = doc[i];
        if (quote != 0) {
          if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
          quote = c;
        } else if (c == '[') {
          ++brackets;
        } else if (c == ']') {
          brackets -= brackets != 0;
        } else if (c == '>' && brackets == 0) {
          break;
        }
      }
      at_ = i < doc.size() ? i + 1 : doc.size();
      continue;
    }
    if (rest.starts_with("</")) {
      const uint64_t end = doc.find('>', at_ + 2);
      if (end == StringView::npos) {   // cut short
        at_ = doc.size();
        return event_ = Event::Eof;
      }
      const StringView name = doc.substr(at_ + 2, end - at_ - 2).trimmed();
      at_ = end + 1;
      if (depth_ == 0) continue;   // an end tag that ends nothing
      name_ = name;
      attributes_ = StringView();
      self_closing_ = false;
      return event_ = Event::End;
    }
    // A start tag: up to its '>', which is not one inside an attribute's quotes.
    uint64_t i = at_ + 1;
    char quote = 0;
    for (; i < doc.size(); ++i) {
      const char c = doc[i];
      if (quote != 0) {
        if (c == quote) quote = 0;
      } else if (c == '"' || c == '\'') {
        quote = c;
      } else if (c == '>') {
        break;
      }
    }
    if (i >= doc.size()) {   // cut short
      at_ = doc.size();
      return event_ = Event::Eof;
    }
    StringView inside = doc.substr(at_ + 1, i - at_ - 1);
    at_ = i + 1;
    const bool empty_tag = inside.ends_with('/');
    if (empty_tag) inside = inside.without_suffix(1);
    uint64_t name_end = 0;
    while (name_end < inside.size() && !is_space(inside[name_end]) && inside[name_end] != '/') ++name_end;
    if (name_end == 0) continue;   // "<>" or "< x": not a tag
    if (depth_ >= kMaxDepth) [[unlikely]] {
      too_deep_ = true;
      at_ = doc.size();
      return event_ = Event::Eof;
    }
    ++depth_;
    name_ = inside.first(name_end);
    attributes_ = inside.substr(name_end);
    self_closing_ = empty_tag;
    return event_ = Event::Start;
  }
}

bool Reader::next_attribute(uint64_t* cursor, StringView* qualified_name, StringView* raw_value) const {
  if (event_ != Event::Start) return false;
  return attribute_at(attributes_, cursor, qualified_name, raw_value);
}

bool Reader::attribute(StringView qualified_name, StringView* raw_value) const {
  uint64_t cursor = 0;
  StringView name, value;
  while (next_attribute(&cursor, &name, &value)) {
    if (name.equals(qualified_name)) {
      *raw_value = value;
      return true;
    }
  }
  return false;
}

bool Reader::attribute_local(StringView wanted, StringView* raw_value) const {
  if (attribute(wanted, raw_value)) return true;
  uint64_t cursor = 0;
  StringView name, value;
  while (next_attribute(&cursor, &name, &value)) {
    if (xml::local_name(name).equals(wanted) && !name.starts_with("xmlns:")) {
      *raw_value = value;
      return true;
    }
  }
  return false;
}

bool Reader::attribute_int(StringView wanted, int64_t* value) const {
  StringView raw;
  if (!attribute_local(wanted, &raw)) return false;
  raw = raw.trimmed();
  const bool negative = raw.starts_with('-');
  if (negative || raw.starts_with('+')) raw = raw.substr(1);
  if (raw.empty()) return false;
  constexpr int64_t kLimit = int64_t{1} << 62;
  int64_t number = 0;
  for (const char c : raw) {
    if (!is_digit(c)) return false;
    number = number >= kLimit / 10 ? kLimit : number * 10 + (c - '0');
  }
  if (number > kLimit) number = kLimit;
  *value = negative ? -number : number;
  return true;
}

bool Reader::append_text(String* out) const {
  if (event_ != Event::Text) return true;
  return cdata_ ? out->append(text_) : append_decoded(out, text_);
}

void Reader::skip_element() {
  if (event_ != Event::Start) return;
  const uint32_t depth = depth_;
  for (;;) {
    const Event event = next();
    if (event == Event::Eof || (event == Event::End && depth_ <= depth)) return;
  }
}

bool Reader::next_child(uint32_t parent_depth) {
  for (;;) {
    if (event_ == Event::Eof) return false;
    // (an element that was not read through - this one's child, or something inside one - is passed over)
    if (event_ == Event::Start && depth_ > parent_depth) skip_element();
    if (event_ == Event::End && depth_ <= parent_depth) return false;   // (the parent itself was an empty tag, or was read to its end)
    const Event event = next();
    if (event == Event::Eof) return false;
    if (event == Event::Start && depth_ == parent_depth + 1) return true;
    if (event == Event::End && depth_ <= parent_depth) return false;
  }
}

bool Reader::read_text(String* out) {
  if (event_ != Event::Start) return true;
  const uint32_t depth = depth_;
  for (;;) {
    const Event event = next();
    if (event == Event::Eof || (event == Event::End && depth_ <= depth)) return true;
    if (event == Event::Text && !append_text(out)) [[unlikely]] return false;
  }
}

}  // namespace presentation::xml
