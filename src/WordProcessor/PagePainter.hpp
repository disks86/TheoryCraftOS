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

// Draws a page of a document as DocumentLayout set it: the text in its fonts and colours, underlines and strikethroughs, the bullets and
// numbers of lists, and the selection. The word processor's view draws its pages with it, printing draws the same pages into a picture,
// and PDF export (WordProcessor/PdfExport.hpp) writes them as a PDF page, so what is printed and exported is what was shown.
//
// The walk over a page's lines is one; what it finds goes to an IPageSink: a glyph of a face of the font set at a place on a baseline, or
// a filled rectangle. The renderer's sink draws the glyph's picture; the PDF sink writes the glyph as text.
#pragma once
#include "Graphics/Graphics2D/IRenderer2D.hpp"
#include "WordProcessor/DocumentLayout.hpp"
#include "WordProcessor/FontMeasurer.hpp"

namespace wordprocessor {

// A glyph where the layout put it. Lengths are pixels of the target at the layout's zoom.
struct PageGlyph {
  font::FontHandle font;   // the style's font at the layout's zoom (its size)
  uint32_t face = 0;       // of the font set, or font::FontSet::kFaceBitmap / kFaceTofu
  uint32_t glyph = 0;      // in that face (for the two special faces: the code point)
  int64_t x = 0;           // 26.6: the pen, where the glyph's origin stands
  int32_t baseline = 0;
  uint32_t color = 0;      // 0xAARRGGBB
  // The text the glyph stands for: the bytes of its character (its cluster). Empty for the second and later glyphs of one character.
  StringView text;
};

class IPageSink {
 public:
  virtual void glyph(const PageGlyph& glyph) = 0;
  virtual void fill_rect(const graphics::Rect2D& rect, uint32_t color) = 0;

 protected:
  constexpr IPageSink() = default;
  ~IPageSink() = default;
};

class PagePainter {
 public:
  struct Selection {
    Range range;                       // (ordered; empty: nothing is selected)
    uint32_t color = 0xFF000080;       // behind the selected text
    uint32_t text_color = 0xFFFFFFFF;  // of the selected text
  };

  PagePainter(allocators::IAllocator& allocator, FontMeasurer& measurer) : measurer_(measurer), run_(allocator), mirrored_(allocator), xs_(allocator) {}

  // Draws the lines of `page` whose boxes touch the rows [clip_top, clip_bottom) of the target. (x, y) is where the page's top left
  // corner stands on the target. The paper itself is the caller's to draw.
  void paint(graphics::IRenderer2D& renderer, const Document& document, const DocumentLayout& layout, uint32_t page, int32_t x, int32_t y, int32_t clip_top,
             int32_t clip_bottom, const Selection& selection);
  // The same into any sink.
  void paint(IPageSink& sink, const Document& document, const DocumentLayout& layout, uint32_t page, int32_t x, int32_t y, int32_t clip_top, int32_t clip_bottom,
             const Selection& selection);

 private:
  void paint_line(IPageSink& sink, const Document& document, const DocumentLayout& layout, const PlacedLine& placed, int32_t left, int32_t top,
                  const Selection& selection);
  // The boxes of the bytes [from, to) (of the line) of a line, in pixels of the target, where neighbours join: one for text that runs left
  // to right, one for every stretch of it in a bidirectional paragraph.
  template <typename Emit>
  void for_each_span(const DocumentLayout& layout, const PlacedLine& placed, uint32_t from, uint32_t to, Emit&& emit) const;
  // Text from a pen position (26.6) on a baseline. With `xs`, the glyph of the character at byte i of the text stands at xs[i] instead of
  // where the pen came to, and the bytes [selected_from, selected_to) are drawn in `selected_color`.
  // `shown` is the text with what is drawn in place of it (mirrored brackets), byte for byte; the glyphs carry the characters of `text`.
  void draw_text(IPageSink& sink, font::FontHandle font, StringView text, StringView shown, int64_t pen, int32_t baseline, uint32_t color, ArrayView<const int64_t> xs,
                 uint32_t selected_from, uint32_t selected_to, uint32_t selected_color);

  FontMeasurer& measurer_;
  font::GlyphRun run_;
  String mirrored_;    // a right-to-left run with its brackets turned round
  List<int64_t> xs_;   // of the line being drawn: where each of its bytes starts, and where the last one ends (26.6, on the target)
};

}  // namespace wordprocessor
