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

#include "WordProcessor/FormatCommon.hpp"

#include "Utility/String.hpp"

namespace wordprocessor {

namespace {

constexpr char lower(char c) { return static_cast<uint8_t>(c - 'A') < 26 ? static_cast<char>(c + 32) : c; }

// True if `text` holds `word` (which is in lower case), whatever the case of its letters.
bool contains_word(StringView text, StringView word) {
  if (word.size() > text.size()) return false;
  for (uint64_t at = 0; at + word.size() <= text.size(); ++at) {
    uint64_t i = 0;
    while (i < word.size() && lower(text[at + i]) == word[i]) ++i;
    if (i == word.size()) return true;
  }
  return false;
}

constexpr int32_t hex_value(char c) {
  const uint8_t u = static_cast<uint8_t>(c);
  return static_cast<uint8_t>(u - '0') < 10 ? u - '0' : static_cast<uint8_t>((u | 0x20) - 'a') < 6 ? (u | 0x20) - 'a' + 10 : -1;
}

// Headings 1..6: 16, 14, 13, 12, 11 and 11 points, as Word's built-in heading styles have them.
constexpr uint16_t kHeadingSizes[6] = {32, 28, 26, 24, 22, 22};

}  // namespace

FontFamily family_for_font_name(StringView name) {
  constexpr StringView mono[] = {"courier", "mono", "consol", "typewriter", "fixed", "terminal", "menlo", "code"};
  constexpr StringView serif[] = {"times", "georgia", "garamond", "cambria", "book", "palatino", "roman", "minion", "century", "baskerville", "didot", "serif",
                                  "liberation serif", "dejavu serif", "constantia"};
  for (const StringView& word : mono)
    if (contains_word(name, word)) return FontFamily::Mono;
  if (contains_word(name, "sans")) return FontFamily::Sans;
  for (const StringView& word : serif)
    if (contains_word(name, word)) return FontFamily::Serif;
  return FontFamily::Sans;
}

StringView font_name_for(FontFamily family) {
  constexpr StringView names[] = {"Arial", "Times New Roman", "Courier New"};
  return names[static_cast<uint32_t>(family) % 3];
}

StringView css_family_for(FontFamily family) {
  constexpr StringView names[] = {"sans-serif", "serif", "monospace"};
  return names[static_cast<uint32_t>(family) % 3];
}

StringView font_class_for(FontFamily family) {
  constexpr StringView names[] = {"swiss", "roman", "modern"};
  return names[static_cast<uint32_t>(family) % 3];
}

uint16_t heading_size(uint32_t level) {
  const uint32_t index = level - 1u < 6 ? level - 1u : 5u;
  return kHeadingSizes[index];
}

uint32_t heading_level_of(const Paragraph& paragraph) {
  if (paragraph.size() == 0) return 0;
  const TextStyle first = paragraph.runs()[0].style;
  for (const Run& run : paragraph.runs())
    if (!run.style.bold() || run.style.size != first.size) return 0;
  for (uint32_t level = 1; level <= 3; ++level)
    if (first.size == kHeadingSizes[level - 1]) return level;
  return 0;
}

uint32_t next_code_point(StringView text, uint64_t* at) {
  const uint64_t i = *at;
  const uint8_t c = static_cast<uint8_t>(text[i]);
  if (c < 0x80) {
    *at = i + 1;
    return c;
  }
  const uint32_t length = c >= 0xF8 ? 0 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC2 ? 2 : 0;
  if (length == 0 || length > text.size() - i) [[unlikely]] {
    *at = i + 1;
    return 0xFFFD;
  }
  uint32_t code_point = c & (0xFFu >> (length + 1));
  for (uint32_t k = 1; k < length; ++k) {
    const uint8_t next = static_cast<uint8_t>(text[i + k]);
    if ((next & 0xC0) != 0x80) [[unlikely]] {
      *at = i + 1;
      return 0xFFFD;
    }
    code_point = (code_point << 6) | (next & 0x3F);
  }
  // Overlong forms, surrogates and values past U+10FFFF are not characters.
  constexpr uint32_t minimum[5] = {0, 0, 0x80, 0x800, 0x10000};
  if (code_point < minimum[length] || code_point > 0x10FFFF || (code_point >= 0xD800 && code_point <= 0xDFFF)) [[unlikely]] {
    *at = i + 1;
    return 0xFFFD;
  }
  *at = i + length;
  return code_point;
}

bool append_code_point(String* out, uint32_t code_point) {
  if (code_point > 0x10FFFF || (code_point >= 0xD800 && code_point <= 0xDFFF)) [[unlikely]] code_point = 0xFFFD;
  char bytes[4];
  uint32_t count;
  if (code_point < 0x80) {
    bytes[0] = static_cast<char>(code_point);
    count = 1;
  } else if (code_point < 0x800) {
    bytes[0] = static_cast<char>(0xC0 | (code_point >> 6));
    bytes[1] = static_cast<char>(0x80 | (code_point & 0x3F));
    count = 2;
  } else if (code_point < 0x10000) {
    bytes[0] = static_cast<char>(0xE0 | (code_point >> 12));
    bytes[1] = static_cast<char>(0x80 | ((code_point >> 6) & 0x3F));
    bytes[2] = static_cast<char>(0x80 | (code_point & 0x3F));
    count = 3;
  } else {
    bytes[0] = static_cast<char>(0xF0 | (code_point >> 18));
    bytes[1] = static_cast<char>(0x80 | ((code_point >> 12) & 0x3F));
    bytes[2] = static_cast<char>(0x80 | ((code_point >> 6) & 0x3F));
    bytes[3] = static_cast<char>(0x80 | (code_point & 0x3F));
    count = 4;
  }
  return out->append(StringView(bytes, count));
}

bool parse_hex_color(StringView text, uint32_t* color) {
  if (text.starts_with('#')) text = text.substr(1);
  if (text.size() != 6) return false;
  uint32_t value = 0;
  for (char c : text) {
    const int32_t digit = hex_value(c);
    if (digit < 0) return false;
    value = (value << 4) | static_cast<uint32_t>(digit);
  }
  *color = 0xFF000000u | value;
  return true;
}

bool append_hex_color(String* out, uint32_t color) {
  constexpr char digits[] = "0123456789ABCDEF";
  char text[6];
  for (uint32_t i = 0; i < 6; ++i) text[i] = digits[(color >> (20 - 4 * i)) & 0xF];
  return out->append(StringView(text, 6));
}

}  // namespace wordprocessor
