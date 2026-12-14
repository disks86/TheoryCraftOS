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

// Drawing for controls: an IRenderer2D with a coordinate origin and clip that
// follow the control being painted, plus the bevels and text helpers the
// classic look needs. Controls draw in their own coordinates (0,0 = top left).
#pragma once
#include "Graphics/Graphics2D/IRenderer2D.hpp"
#include "Gui/GuiTypes.hpp"
#include "Gui/Theme.hpp"
#include "Utility/StringView.hpp"

namespace gui {

class Painter {
 public:
  static constexpr int32_t kGlyphWidth = 8, kGlyphHeight = 16;
  // Layout units (docs/UserInterfaceGuidelines.md section 12): a quarter of the character width across, an eighth of the line height down.
  static constexpr int32_t kUnitX = kGlyphWidth / 4, kUnitY = kGlyphHeight / 8;
  // The height of a single-line control (button, text box, drop-down): 14 units.
  static constexpr int32_t kControlHeight = 14 * kUnitY;
  // The least height of a bevelled control with a line of text and a focus frame inside. On each side of the text: the 2-pixel bevel, a
  // pixel, the dotted focus frame (kFocusInset pixels in) and a pixel between that frame and the text.
  static constexpr int32_t kFocusInset = 3;
  static constexpr int32_t kTextControlMinHeight = kGlyphHeight + 2 * (kFocusInset + 1);

  Painter(graphics::IRenderer2D& renderer, const Theme& theme);

  const Theme& theme() const { return theme_; }
  graphics::IRenderer2D& renderer() { return renderer_; }

  // Enters a child area: `bounds` is in the current coordinates; drawing is then relative to its
  // top left and clipped to it (and to everything outside). Pair with pop_frame().
  void push_frame(const Rect2D& bounds);
  void pop_frame();
  bool clip_empty() const;
  // Where the current frame's top left is on the render target, and its clip (absolute), for drawing that goes to the renderer directly.
  int32_t origin_x() const { return frames_[depth_].origin_x; }
  int32_t origin_y() const { return frames_[depth_].origin_y; }
  const Rect2D& clip_rect() const { return frames_[depth_].clip; }

  void fill(const Rect2D& r, uint32_t color);
  void outline(const Rect2D& r, uint32_t color);
  void line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t color);
  // A two-pixel 3D edge; `sunken` swaps the light and dark sides. Leaves the inside (r shrunk by 2) alone.
  void bevel(const Rect2D& r, bool sunken);
  // Copies `source_rect` of `source` with its top left at (x, y) (see IRenderer2D::draw_image).
  void image(const graphics::Surface& source, const Rect2D& source_rect, int32_t x, int32_t y);
  // The same for an image that lives on a graphics device (see IRenderer2D::draw_device_image); false, and nothing drawn, if the renderer cannot take it where it is.
  bool device_image(graphics::IGraphicsDevice& owner, graphics::IImage& image, const Rect2D& source_rect, int32_t x, int32_t y);
  void text(int32_t x, int32_t y, StringView text, uint32_t color);
  // Centered in `r`, both ways. `access_index` (a byte offset into the text, -1: none) is the letter to underline as the access key.
  void text_centered(const Rect2D& r, StringView text, uint32_t color, int32_t access_index = -1);
  // The line under the access key of a text drawn at (x, y): the character at byte offset `index` (nothing if it is outside the text).
  void underline(int32_t x, int32_t y, StringView text, int32_t index, uint32_t color);
  // A dotted-looking focus frame.
  void focus_frame(const Rect2D& r);

  // (UTF-8: a character, not a byte, is a glyph wide)
  static int32_t text_width(StringView text) {
    int32_t n = 0;
    for (uint64_t i = 0; i < text.size(); ++i) n += (static_cast<uint8_t>(text[i]) & 0xC0) != 0x80;
    return n * kGlyphWidth;
  }

 private:
  struct Frame {
    int32_t origin_x, origin_y;
    Rect2D clip;  // absolute
  };
  static constexpr uint32_t kMaxDepth = 48;

  void apply_clip();
  Rect2D absolute(const Rect2D& r) const;

  graphics::IRenderer2D& renderer_;
  const Theme& theme_;
  Frame frames_[kMaxDepth];
  uint32_t depth_ = 0;  // frames_[depth_] is current
};

}  // namespace gui
