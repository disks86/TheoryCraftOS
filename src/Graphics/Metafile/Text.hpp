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

// Text for the metafile players, through the font engine (Font/FontSet.hpp): a family name, weight and slant pick the faces (with the
// font set's fallback for characters the face lacks), and glyphs are drawn as their outlines (TrueType quadratic contours), so that text
// goes through any transform as the shapes do. Units here are ems: advances and metrics are fractions of the em, outlines come in a space
// of one unit to the em with y down and the origin on the baseline.
//  - shape(): UTF-8 text to glyphs (face, glyph, advance with kerning).
//  - layout(): GDI+'s DrawString layout in a rectangle: line breaks at spaces and hyphens (or anywhere in a word too long for a line),
//    new lines at CR, LF and CR LF, tab stops, the hot key prefix '&' (shown, hidden or left in), tracking, the leading and trailing
//    margins, horizontal and vertical alignment (near, centre, far; mirrored for right-to-left), no wrapping, the line limit, and trimming
//    (character, word, and the three ellipsis forms) of what does not fit.
#pragma once
#include "Graphics/Metafile/Raster.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace font {
class FontSet;
}

namespace graphics::metafile {

struct ShapedChar {
  uint32_t face = 0, glyph = 0, codepoint = 0;
  double advance = 0;   // ems
  bool underline = false;   // (a hot key)
  double x_offset = 0, y_offset = 0;   // ems, to the right and up: how far from the pen it is drawn (marks on Arabic and Hebrew letters)
};

struct FaceMetrics {
  double ascent = 0.9, descent = 0.25, line_gap = 0;   // ems
  double line_spacing() const { return ascent + descent + line_gap; }
};

// A laid out glyph: its face and glyph, where its origin (on the baseline) sits in the layout's ems from the rectangle's top left.
struct PlacedGlyph {
  uint32_t face = 0, glyph = 0;
  double x = 0, y = 0;
  double advance = 0;
  bool underline = false;
};

struct LayoutParams {
  double width = 0, height = 0;      // the rectangle in ems (0: no limit in that direction)
  uint32_t alignment = 0, line_alignment = 0;   // StringAlignment: near 0, centre 1, far 2
  bool no_wrap = false, right_to_left = false, line_limit = false, vertical = false;
  bool measure_trailing_spaces = false;
  uint32_t hotkey = 0;               // HotkeyPrefix: none 0, show 1, hide 2
  double leading = 0, trailing = 0;  // margins in ems
  double tracking = 1;
  uint32_t trimming = 0;             // StringTrimming: none, character, word, ellipsis character, ellipsis word, ellipsis path
  double first_tab = 0;
  ArrayView<const double> tabs;      // in ems
};

struct LayoutLine {
  double y = 0;               // baseline, ems from the top
  double x = 0, width = 0;    // where it starts and how wide it is
};

class TextEngine {
 public:
  TextEngine(allocators::IAllocator& allocator, font::FontSet* fonts);
  bool available() const { return fonts_ != nullptr; }
  void set_fonts(font::FontSet* fonts) { fonts_ = fonts; }

  // Picks the font; false if there is no font set.
  [[nodiscard]] bool select(StringView family, bool bold, bool italic);
  // The selected font's metrics, and its main face (that of 'x', for glyph indices).
  FaceMetrics metrics() const { return metrics_; }
  uint32_t primary_face() const { return primary_face_; }
  [[nodiscard]] bool shape(StringView utf8, List<ShapedChar>* out);
  // The advance of a glyph of a face, in ems.
  double glyph_advance(uint32_t face, uint32_t glyph) const;
  uint32_t glyph_for(uint32_t face, uint32_t codepoint) const;
  // The outline of a glyph through `em_to_device` (ems, y down, origin on the baseline) added to `out`; a missing glyph is a box.
  [[nodiscard]] bool outline(uint32_t face, uint32_t glyph, const Matrix& em_to_device, double tolerance, Polygons* out);

  // GDI+'s layout of `text` (UTF-8) with `p`; the glyphs and lines in ems. False if memory ran out.
  [[nodiscard]] bool layout(StringView text, const LayoutParams& p, List<PlacedGlyph>* glyphs, List<LayoutLine>* lines);

 private:
  allocators::IAllocator& allocator_;
  font::FontSet* fonts_;
  uint32_t instance_ = 0;
  uint32_t primary_face_ = 0;
  bool selected_ = false;
  FaceMetrics metrics_;
};

}  // namespace graphics::metafile
