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

// The fonts a page brings with it (@font-face), as something its threads can share: the page's thread declares the faces and loads the files that the text on
// show needs; the thread that measures and the ones that paint each have a FontSet of their own (FontSet::use_web_fonts) that reads the same files. A list and
// what it holds never change once it has been handed out: loading a file makes a new list.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Font/FontTypes.hpp"
#include "Font/OpenTypeLayout.hpp"
#include "Font/TrueType.hpp"
#include "Font/Variations.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace font {

// An inclusive code point interval, as in @font-face unicode-range.
struct CodepointRange {
  uint32_t first = 0;
  uint32_t last = 0;
};

// The contents of one font file, unpacked (an sfnt).
struct WebFontFile {
  explicit WebFontFile(allocators::IAllocator& allocator) : sfnt(allocator) {}
  ByteBuffer sfnt;
};

struct WebFontFace {
  explicit WebFontFace(allocators::IAllocator& allocator) : family(allocator), ranges(allocator), features(allocator), variations(allocator) {}
  String family;
  uint16_t weight_min = 400, weight_max = 400;      // 1..1000
  uint16_t stretch_min = 100, stretch_max = 100;    // percent
  FontStyle style = FontStyle::Normal;
  float slant_min = 14, slant_max = 14;              // Oblique: the angles it serves, in degrees
  // Nothing was said about them: a variable font serves everything its axes reach.
  bool weight_auto = false, stretch_auto = false, style_auto = false;
  FontAdjustment adjustment;                        // size-adjust, ascent-override ...
  bool failed = false;                              // none of its sources could be had: the next family stands in
  List<CodepointRange> ranges;                      // empty: all of Unicode
  List<FontFeature> features;                       // font-feature-settings and font-variation-settings of the rule: what the text asks for comes on top
  List<FontVariation> variations;
  SharedPointer<const WebFontFile> file;            // null: not loaded (yet)
};

struct WebFontList {
  explicit WebFontList(allocators::IAllocator& allocator) : faces(allocator), scopes(allocator) {}
  List<SharedPointer<const WebFontFace>> faces;
  // A page that shows others in its frames has their fonts in its list too. Each page draws with its own only: the scope of each face, matched with
  // FontQuery::scope (empty: all are of scope 0, the page itself).
  List<uint16_t> scopes;
};

// Unpacks and checks a downloaded font (what FontSet::add_web_font takes); null if it is not a font this system can use or is larger than `max_bytes` unpacked.
SharedPointer<const WebFontFile> load_web_font(allocators::IAllocator& allocator, ConstByteView data, uint64_t max_bytes);

// The font of this system that a page means with local("name"): `name` is the full name or the PostScript name of one face ("Arial Bold", "Arial-BoldMT"), in any
// case. The system has its own faces, which answer to the names of the fonts they have the same widths as too (Arial, Helvetica, Times New Roman, Courier New and
// their free equivalents); other names, also of fonts that only look alike, are not there: the next source of the rule is then the better one. Null: no such font.
SharedPointer<const WebFontFile> load_local_font(allocators::IAllocator& allocator, StringView name, uint64_t max_bytes);

}  // namespace font
