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
#include "Font/FontSet.hpp"
#include "Font/Shaper.hpp"
#include "Script/UnicodeText.hpp"

namespace font {

uint32_t combining_class(uint32_t cp) { return script::unicode_text::combining_class(cp); }

bool is_invisible(uint32_t cp) {
  if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) return true;
  return cp == 0xAD || cp == 0x34F || cp == 0x61C || (cp >= 0x200B && cp <= 0x200F) || (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2060 && cp <= 0x206F) ||
         (cp >= 0xFE00 && cp <= 0xFE0F) || cp == 0xFEFF || (cp >= 0xE0100 && cp <= 0xE01EF);
}

namespace {

Fixed clamp_fixed(int64_t v) { return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : static_cast<Fixed>(v); }

}  // namespace

Fixed FontSet::advance_of(uint32_t face, uint32_t glyph, Fixed size) {
  if (face == kFaceBitmap) return size / 2;           // 8 of 16 em
  if (face == kFaceNone) return 0;
  if (face == kFaceTofu) return (size * 3 + 2) / 5;   // 0.6 em
  const TrueTypeFont* tt = load(face);
  return tt ? tt->advance(glyph, size) : 0;
}

Fixed FontSet::shape_into(FontHandle font, StringView text, const ShapeOptions& options, GlyphRun* run, Shaped* outcome) {
  *outcome = Shaped::Done;
  if (varied_.count() >= kMaxVariedFaces) forget_varied();   // (an animation of an axis asks for ever new ones)
  bool asked = false;   // whether the text has characters that run from right to left is asked once, at the first that could be one
  Instance* instance = instance_at(font.instance);
  int64_t width = 0;
  uint32_t previous_face = kUnresolved, previous_glyph = 0;
  uint64_t pos = 0;
  while (pos < text.size()) {
    const uint32_t cluster = static_cast<uint32_t>(pos);
    uint32_t cp = decode_utf8(text, &pos);
    if (cp >= 0x590 && !asked) {
      asked = true;
      if (bidi::may_run_right_to_left(text)) {
        *outcome = Shaped::Complex;
        return 0;
      }
    }
    if (cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f') cp = ' ';  // layout collapses white space before this; a stray one is a space
    if (is_invisible(cp)) continue;
    uint32_t glyph = 0;
    uint32_t face = resolve(*instance, cp, &glyph);
    // (a font that says how its glyphs go together is asked, and so is whoever puts marks on letters)
    if (face < faces_.count() && cp != ' ' && cp != 0xA0 && (!faces_[face]->loaded->layout.empty() || (cp >= 0x300 && combining_class(cp) != 0))) {
      *outcome = Shaped::Complex;
      return 0;
    }
    face = varied_face(*instance, face, font.size);
    int64_t advance = advance_of(face, glyph, font.size);
    if (options.kerning && instance->kerning != FontKerning::None && face == previous_face && face != kFaceBitmap && face != kFaceTofu) {
      if (const TrueTypeFont* tt = load(face)) {
        const Fixed k = tt->kerning(previous_glyph, glyph, font.size);
        if (k != 0) {
          width += k;
          if (run && run->glyphs.count()) run->glyphs[run->glyphs.count() - 1].advance = clamp_fixed(int64_t{run->glyphs[run->glyphs.count() - 1].advance} + k);
        }
      }
    }
    advance += options.letter_spacing;
    if (cp == ' ' || cp == 0xA0) advance += options.word_spacing;
    width += advance;
    if (run) {
      ShapedGlyph g;
      g.face = face;
      g.glyph = glyph;
      g.codepoint = cp;
      g.cluster = cluster;
      g.advance = clamp_fixed(advance);
      if (!run->glyphs.push_back(g)) {
        *outcome = Shaped::OutOfMemory;
        return clamp_fixed(width);
      }
    }
    previous_face = face;
    previous_glyph = glyph;
  }
  return clamp_fixed(width);
}

bool FontSet::shape(FontHandle font, StringView utf8, const ShapeOptions& options, GlyphRun* run) {
  run->clear();
  if (options.order == TextOrder::RightToLeft || options.order == TextOrder::LineRightToLeft) return shape_complex(font, utf8, options, run);
  Shaped outcome;
  const Fixed width = shape_into(font, utf8, options, run, &outcome);
  if (outcome == Shaped::Complex) {
    run->clear();
    return shape_complex(font, utf8, options, run);
  }
  run->width = width;
  return outcome == Shaped::Done;
}

Fixed FontSet::measure(FontHandle font, StringView utf8, const ShapeOptions& options) {
  Shaped outcome = Shaped::Complex;
  if (options.order != TextOrder::RightToLeft && options.order != TextOrder::LineRightToLeft) {
    const Fixed width = shape_into(font, utf8, options, nullptr, &outcome);
    if (outcome != Shaped::Complex) return width;
  }
  complex_.scratch.clear();
  return shape_complex(font, utf8, options, &complex_.scratch) ? complex_.scratch.width : 0;
}

Fixed caret_position(const GlyphRun& run, uint64_t offset) {
  // In front of the first character from `offset` on; behind the last one if there is none.
  const ShapedGlyph* next = nullptr;
  const ShapedGlyph* last = nullptr;
  Fixed next_x = 0, last_x = 0;
  int64_t pen = 0;
  for (const ShapedGlyph& g : run.glyphs.view()) {
    const Fixed left = clamp_fixed(pen);
    pen += g.advance;
    if (g.flags & ShapedGlyph::kMark) continue;
    const Fixed right = clamp_fixed(pen);
    const bool rtl = (g.flags & ShapedGlyph::kRightToLeft) != 0;
    if (g.cluster >= offset && (!next || g.cluster < next->cluster)) {
      next = &g;
      next_x = rtl ? right : left;
    }
    if (!last || g.cluster >= last->cluster) {
      last = &g;
      last_x = rtl ? left : right;
    }
  }
  return next ? next_x : last_x;
}

uint64_t offset_at(const GlyphRun& run, Fixed x, uint64_t size) {
  const ArrayView<const ShapedGlyph> glyphs = run.glyphs.view();
  // The character under `x` (the first or last one if it is outside the run).
  const ShapedGlyph* under = nullptr;
  int64_t pen = 0, under_left = 0;
  for (const ShapedGlyph& g : glyphs) {
    if (!(g.flags & ShapedGlyph::kMark) && (!under || x >= pen)) {
      under = &g;
      under_left = pen;
    }
    pen += g.advance;
  }
  if (!under) return 0;
  const bool left_half = x < under_left + under->advance / 2;
  if (left_half != ((under->flags & ShapedGlyph::kRightToLeft) != 0)) return under->cluster;
  uint64_t behind = size;   // the next character in reading order
  for (const ShapedGlyph& g : glyphs)
    if (!(g.flags & ShapedGlyph::kMark) && g.cluster > under->cluster && g.cluster < behind) behind = g.cluster;
  return behind;
}

}  // namespace font
