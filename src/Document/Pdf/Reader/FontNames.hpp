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

// The names glyphs go by in fonts that are not found by Unicode: the encodings of ISO 32000-1, annex D, the Adobe Glyph List, and the standard strings of CFF.
// The tables are in FontNameData.cpp, which scripts/make_pdf_data.py makes.
#pragma once
#include <stdint.h>

#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace document::pdf {

struct GlyphName {
  const char* name;
  uint16_t unicode;
};

namespace font_names {

// Code to name; null where a code has none.
extern const char* const kStandard[256];
extern const char* const kWinAnsi[256];
extern const char* const kMacRoman[256];
extern const char* const kMacExpert[256];
extern const char* const kSymbol[256];
extern const char* const kZapfDingbats[256];
// In thousandths of the font size, by code.
extern const uint16_t kSymbolWidths[256];
extern const uint16_t kZapfDingbatsWidths[256];
extern const char* const kCffStrings[391];
extern const uint16_t kCffExpertEncoding[256];         // code to string
extern const uint16_t kCffExpertCharset[166];          // glyph to string
extern const uint16_t kCffExpertSubsetCharset[87];
extern const GlyphName kGlyphNames[];                  // sorted by the bytes of the names
extern const uint32_t kGlyphNameCount;

}  // namespace font_names

// The character a glyph name stands for: from the list, or said in the name ("uni20AC", "u1F600"), whatever follows a dot left out ("a.sc"). 0 for none.
uint32_t unicode_for_glyph_name(StringView name);
// Its text as UTF-8, which is several characters for a ligature ("f_f_i", "uni00660069"). Nothing is appended for a name that says nothing. False: no memory.
[[nodiscard]] bool append_glyph_text(StringView name, String* out);
[[nodiscard]] bool append_code_point(String* out, uint32_t code_point);

}  // namespace document::pdf
