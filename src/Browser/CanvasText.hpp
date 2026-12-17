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
//
// Text on a canvas (and in SVG drawings) with the page's fonts: the outlines of its glyphs become one path, which is filled or stroked like any other, so that
// colours, gradients, shadows, clips and transforms apply to it and it is sharp at every size.
#pragma once
#include "Browser/Canvas.hpp"
#include "Font/FontSet.hpp"

namespace browser {

// The fonts of the page, for text on canvases and in drawings.
class ICanvasFonts {
 public:
  // Null: there are none (the text is drawn in the screen font).
  virtual font::FontSet* canvas_fonts() = 0;
  // `text` is drawn with `font`: what that needs and is not loaded is to be loaded. (A canvas drawn before that has the text in another font, as in other browsers.)
  virtual void want_glyphs(font::FontHandle font, StringView text) = 0;
  // Changes when a drawing with text in it would look different with the fonts there are now.
  virtual uint64_t fonts_version() { return 0; }

 protected:
  constexpr ICanvasFonts() = default;
  ~ICanvasFonts() = default;
};

constexpr double kMostFontSize = 4096;   // pixels
constexpr font::Fixed canvas_font_size(double px) { return static_cast<font::Fixed>((px < kMostFontSize ? px : kMostFontSize) * font::kFixedOne + 0.5); }

// A font at a size, to draw with. Good until the next use of the set by someone else (a layout, another text).
struct CanvasFont {
  font::FontSet* set = nullptr;
  font::FontHandle handle;
  double size = 0;   // pixels
};

// What a context's `font` says: "italic bold 16px/20px Arial, sans-serif".
struct CanvasFontSpec {
  double size = 10;   // pixels
  uint16_t weight = 400, stretch = 100;
  bool italic = false;
  StringView families = "sans-serif";   // (a part of the text that was read)
};
// False if it is not a font (the property then keeps its value). `em`: the font size that em and % mean.
[[nodiscard]] bool parse_canvas_font(StringView text, double em, CanvasFontSpec* out);

// How far a text reaches, in pixels from the point it is drawn at (left and up of it are positive in `left` and `ascent`).
struct CanvasTextMetrics {
  double width = 0;
  double left = 0, right = 0, ascent = 0, descent = 0;    // of its ink
  double font_ascent = 0, font_descent = 0;               // of the font
};
// `align` and `baseline` as in CanvasState; `rtl`: the text is a paragraph that runs from right to left (and starts at the right). False if memory ran out.
[[nodiscard]] bool measure_canvas_text(allocators::IAllocator& allocator, const CanvasFont& font, StringView text, uint8_t align, uint8_t baseline, CanvasTextMetrics* out,
                                       bool rtl = false);

// Draws `text` at (x, y) with the context's state (alignment, baseline, styles, transform); wider than `max_width` it is squeezed. False if memory ran out.
[[nodiscard]] bool draw_canvas_text(CanvasBitmap& bitmap, allocators::IAllocator& allocator, const CanvasFont& font, StringView text, double x, double y, double max_width,
                                    bool stroke, bool rtl = false);

}  // namespace browser
