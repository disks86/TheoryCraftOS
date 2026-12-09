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
// numbers of lists, and the selection. The word processor's view draws its pages with it, and printing draws the same pages into a
// picture, so what is printed is what was shown.
#pragma once
#include "Graphics/Graphics2D/IRenderer2D.hpp"
#include "WordProcessor/DocumentLayout.hpp"
#include "WordProcessor/FontMeasurer.hpp"

namespace wordprocessor {

class PagePainter {
 public:
  struct Selection {
    Range range;                       // (ordered; empty: nothing is selected)
    uint32_t color = 0xFF000080;       // behind the selected text
    uint32_t text_color = 0xFFFFFFFF;  // of the selected text
  };

  PagePainter(allocators::IAllocator& allocator, FontMeasurer& measurer) : measurer_(measurer), run_(allocator), xs_(allocator) {}

  // Draws the lines of `page` whose boxes touch the rows [clip_top, clip_bottom) of the target. (x, y) is where the page's top left
  // corner stands on the target. The paper itself is the caller's to draw.
  void paint(graphics::IRenderer2D& renderer, const Document& document, const DocumentLayout& layout, uint32_t page, int32_t x, int32_t y, int32_t clip_top,
             int32_t clip_bottom, const Selection& selection);

 private:
  void paint_line(graphics::IRenderer2D& renderer, const Document& document, const DocumentLayout& layout, const PlacedLine& placed, int32_t left, int32_t top,
                  const Selection& selection);
  // Draws text from a pen position (26.6) on a baseline. With `xs`, the glyph of the character at byte i of the text stands at xs[i]
  // instead of where the pen came to, and the bytes [selected_from, selected_to) are drawn in `selected_color`.
  void draw_text(graphics::IRenderer2D& renderer, font::FontHandle font, StringView text, int64_t pen, int32_t baseline, uint32_t color, ArrayView<const int64_t> xs,
                 uint32_t selected_from, uint32_t selected_to, uint32_t selected_color);

  FontMeasurer& measurer_;
  font::GlyphRun run_;
  List<int64_t> xs_;   // of the line being drawn: where each of its bytes starts, and where the last one ends (26.6, on the target)
};

}  // namespace wordprocessor
