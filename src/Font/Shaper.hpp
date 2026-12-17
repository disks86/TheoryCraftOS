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
#include "Allocators/IAllocator.hpp"
#include "Font/FontTypes.hpp"
#include "Font/Utf8Decode.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/StringView.hpp"

// Text -> positioned glyphs. UTF-8 is decoded to code points, each code point is mapped to a glyph of the first font in the CSS fallback chain that has
// one, advances come from the font, adjacent glyphs of the same font are kerned from its 'kern' table, and letter-spacing / word-spacing are added.
// Text goes another way (ComplexShaper.cpp) if it has characters that run from right to left or marks that stand on letters, or if its font says with GSUB and
// GPOS tables how its glyphs go together (OpenTypeLayout.hpp): ligatures, kerning, forms and marks are then the font's. Without such tables Arabic letters
// take the form their neighbours ask for if the font has it as a character, lam and alef become one glyph, and marks are put where they usually are. The glyphs
// come out in the order they are seen in. The scripts whose letters change places (the Indic ones, Khmer, Myanmar) are not put in that order.
// The entry points are FontSet::shape() and FontSet::measure() (FontSet.hpp).
namespace font {

// How the characters of a text follow each other.
enum class TextOrder : uint8_t {
  LeftToRight,       // one run from left to right (or a piece of text whose place the caller finds himself)
  RightToLeft,       // one run from right to left: an odd level of the bidirectional algorithm
  LineLeftToRight,   // a whole line, put in order by the bidirectional algorithm: of a left-to-right paragraph,
  LineRightToLeft,   // ... of a right-to-left one,
  LineAuto,          // ... of one that runs as its first strong character does
};

struct ShapeOptions {
  Fixed letter_spacing = 0;  // CSS letter-spacing, added after every glyph (can be negative)
  Fixed word_spacing = 0;    // CSS word-spacing, added after every U+0020 and U+00A0
  bool kerning = true;       // font-kerning: normal (true) / none (false)
  TextOrder order = TextOrder::LeftToRight;
  bool join_before = false;  // the text goes on from a letter that joins its first one (a word in several pieces)
  bool join_after = false;   // ... and the letter behind its end joins its last one
};

// One glyph of a run, from left to right. The glyph is drawn with its origin at the sum of the advances before it, moved by its offsets.
struct ShapedGlyph {
  uint32_t face = 0;       // FontSet face id, or FontSet::kFaceBitmap / FontSet::kFaceTofu
  uint32_t glyph = 0;      // glyph index in that face (for the two special faces: the code point)
  uint32_t codepoint = 0;  // the Unicode scalar this glyph stands for
  uint32_t cluster = 0;    // byte offset of that character in the UTF-8 text (for caret and selection mapping)
  Fixed advance = 0;       // distance to the next glyph: font advance + kerning + letter/word-spacing
  Fixed x_offset = 0;      // to the right
  Fixed y_offset = 0;      // up
  static constexpr uint8_t kRightToLeft = 1;   // the character starts at the right edge of its advance
  static constexpr uint8_t kMark = 2;          // a mark on the character before it: no place of its own for the caret
  static constexpr uint8_t kLigature = 4;      // it shows the next characters too, whose own glyphs are FontSet::kFaceNone
  uint8_t flags = 0;
};

class GlyphRun {
 public:
  explicit GlyphRun(allocators::IAllocator& allocator) : glyphs(allocator) {}
  void clear() {
    glyphs.clear();
    width = 0;
  }
  List<ShapedGlyph> glyphs;
  Fixed width = 0;  // sum of the advances
};

// Where the caret stands, from the left edge of a run, in front of the character at byte `offset` (or behind the last one).
Fixed caret_position(const GlyphRun& run, uint64_t offset);
// The place between characters nearest to `x`: the byte offset of the character behind it. `size` is the length of the text.
uint64_t offset_at(const GlyphRun& run, Fixed x, uint64_t size);

// Code points that produce no glyph and no advance: controls and invisible formatting characters.
bool is_invisible(uint32_t codepoint);
// Unicode's canonical combining class: 0 for characters that stand by themselves.
uint32_t combining_class(uint32_t codepoint);

}  // namespace font
