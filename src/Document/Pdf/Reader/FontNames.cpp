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

#include "Document/Pdf/Reader/FontNames.hpp"

#include "Document/Pdf/Reader/PdfObject.hpp"
#include "Utility/Utf8.hpp"

namespace document::pdf {

namespace {

// 4 to 6 hexadecimal digits; -1 if there is anything else.
int64_t hex_value(StringView digits) {
  if (digits.size() < 4 || digits.size() > 6) return -1;
  int64_t v = 0;
  for (const char c : digits) {
    const int32_t d = hex_digit(static_cast<uint8_t>(c));
    if (d < 0) return -1;
    v = v << 4 | d;
  }
  return v <= 0x10FFFF && (v < 0xD800 || v > 0xDFFF) ? v : -1;
}

uint32_t listed(StringView name) {
  uint32_t low = 0, high = font_names::kGlyphNameCount;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    const int order = StringView(font_names::kGlyphNames[middle].name).compare(name);
    if (order == 0) return font_names::kGlyphNames[middle].unicode;
    if (order < 0) low = middle + 1;
    else high = middle;
  }
  return 0;
}

StringView without_suffix(StringView name) {
  const uint64_t dot = name.find('.');
  return dot == StringView::npos || dot == 0 ? name : name.first(dot);
}

uint32_t one(StringView name) {
  if (const uint32_t known = listed(name)) return known;
  int64_t v = -1;
  if (name.starts_with("uni") && name.size() >= 7) v = hex_value(name.substr(3, 4));
  else if (name.starts_with('u')) v = hex_value(name.without_prefix(1));
  return v > 0 ? static_cast<uint32_t>(v) : 0;
}

}  // namespace

bool append_code_point(String* out, uint32_t code_point) {
  FixedString<4> bytes;
  return !append_utf8(&bytes, code_point) || out->append(bytes.view());
}

uint32_t unicode_for_glyph_name(StringView name) {
  if (const uint32_t known = listed(name)) return known;
  return one(without_suffix(name));
}

bool append_glyph_text(StringView name, String* out) {
  if (const uint32_t known = listed(name)) return append_code_point(out, known);
  StringView rest = without_suffix(name), part;
  while (rest.next_token('_', &part)) {
    if (part.starts_with("uni") && part.size() >= 11 && (part.size() - 3) % 4 == 0 && !listed(part)) {   // several characters in one name
      for (uint64_t i = 3; i < part.size(); i += 4) {
        const int64_t v = hex_value(part.substr(i, 4));
        if (v > 0 && !append_code_point(out, static_cast<uint32_t>(v))) [[unlikely]] return false;
      }
      continue;
    }
    const uint32_t v = one(part);
    if (v && !append_code_point(out, v)) [[unlikely]] return false;
  }
  return true;
}

}  // namespace document::pdf
