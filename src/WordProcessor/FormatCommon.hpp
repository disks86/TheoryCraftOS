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

// What the readers and writers of the word processor's file formats share (Rtf.hpp, Docx.hpp, Odt.hpp, Doc.hpp, Html.hpp, Markdown.hpp):
// the way a font's name maps onto the three families the system has, the names written for those families, the sizes and indents a
// heading and a list item get, and UTF-8 walking.
#pragma once
#include <stdint.h>

#include "Utility/StringView.hpp"
#include "WordProcessor/Document.hpp"

namespace wordprocessor {

// The family that stands in for a font of that name: "Courier New" and its kind are fixed-pitch (Mono), "Times New Roman" and its kind
// have serifs (Serif), everything else is Sans. The case of the letters does not matter.
FontFamily family_for_font_name(StringView name);

// The font written into a file for a family: "Arial", "Times New Roman", "Courier New" (the fonts every system has a match for).
StringView font_name_for(FontFamily family);
// The generic CSS family ("sans-serif", "serif", "monospace") and the font's pitch class as Office and ODF name it ("swiss", "roman", "modern").
StringView css_family_for(FontFamily family);
StringView font_class_for(FontFamily family);

// Headings (Word's and LibreOffice's "Heading 1" .. "Heading 6", HTML's <h1> .. <h6>, Markdown's #) are bold text of these sizes (half points)
// in the model, which has no paragraph styles of its own. Level 1..6; anything else gives the level-6 size.
uint16_t heading_size(uint32_t level);
// The heading level (1..3) a paragraph is written as by the formats that have headings and no font sizes (Markdown): all of its text is bold
// in one size, and that size is heading_size() of the level. 0 for a paragraph that is not one.
uint32_t heading_level_of(const Paragraph& paragraph);

// A list item's text stands this far (twips) right of the paragraph's left indent, with its bullet or number hanging in the space before it,
// as the RTF writer and the layout place it.
inline constexpr uint16_t kListHang = 360;

// The code point that starts at text[*at] (UTF-8), moving *at past it. Bytes that are not UTF-8 come back as U+FFFD one at a time.
uint32_t next_code_point(StringView text, uint64_t* at);
// Appends the code point as UTF-8 (U+FFFD for a surrogate or a value past U+10FFFF). False if memory ran out.
[[nodiscard]] bool append_code_point(String* out, uint32_t code_point);

// Parses a colour written as "RRGGBB" or "#RRGGBB" (hex digits, either case) into 0xFFRRGGBB. False for anything else.
bool parse_hex_color(StringView text, uint32_t* color);
// Appends "RRGGBB" (upper-case hex, no '#') for the colour's red, green and blue. False if memory ran out.
[[nodiscard]] bool append_hex_color(String* out, uint32_t color);

}  // namespace wordprocessor
