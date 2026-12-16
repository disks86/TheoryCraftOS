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

#pragma once
#include <stdint.h>
#include "Utility/StringView.hpp"

namespace font {

// Decodes the Unicode scalar at `*pos` and advances past it. Malformed input (stray continuation byte, overlong
// form, surrogate, beyond U+10FFFF, truncation) yields U+FFFD and consumes one byte. Returns 0xFFFFFFFF at the end.
inline uint32_t decode_utf8(StringView text, uint64_t* pos) {
  if (*pos >= text.size()) return 0xFFFFFFFFu;
  const uint8_t lead = static_cast<uint8_t>(text[*pos]);
  ++*pos;
  if (lead < 0x80) return lead;
  uint32_t length, cp, minimum;
  if (lead >= 0xC2 && lead <= 0xDF) {
    length = 2;
    cp = lead & 0x1F;
    minimum = 0x80;
  } else if (lead >= 0xE0 && lead <= 0xEF) {
    length = 3;
    cp = lead & 0x0F;
    minimum = 0x800;
  } else if (lead >= 0xF0 && lead <= 0xF4) {
    length = 4;
    cp = lead & 0x07;
    minimum = 0x10000;
  } else {
    return 0xFFFD;
  }
  if (text.size() - (*pos - 1) < length) return 0xFFFD;
  for (uint32_t i = 1; i < length; ++i) {
    const uint8_t c = static_cast<uint8_t>(text[*pos - 1 + i]);
    if ((c & 0xC0) != 0x80) return 0xFFFD;
    cp = (cp << 6) | (c & 0x3F);
  }
  if (cp < minimum || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0xFFFD;
  *pos += length - 1;
  return cp;
}

}  // namespace font
