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

// Static text of several lines, word-wrapped to the control's width: the explanations on the pages of a wizard. A line break in the text
// starts a new line; a word longer than a line is broken where it reaches the edge. Text that does not fit in the height is cut off at the
// last whole line. Not a tab stop. set_lines() says how many lines it asks for in a layout (StackColumn).
#pragma once
#include "Gui/Control.hpp"
#include "Utility/String.hpp"

namespace gui {

class Paragraph : public Control {
 public:
  static constexpr int32_t kLineHeight = Painter::kGlyphHeight + 3;

  explicit Paragraph(allocators::IAllocator& allocator) : Control(allocator), text_(allocator) {}
  void set_text(StringView text) { UiGuard lock(this); text_.assign(text); invalidate(); }
  StringView text() const { return text_.view(); }
  // The number of lines it asks for (default 2).
  void set_lines(uint32_t lines) { UiGuard lock(this); lines_ = lines; invalidate(); }
  void paint(Painter& painter) override;
  bool wheel_to_parent() const override { return true; }

  // How high a paragraph `width` wide must be to show the whole text, and how high one of so many lines is.
  static int32_t height_for(StringView text, int32_t width) { return height_of(wrap(text, columns_in(width), 0, nullptr, nullptr)); }
  static int32_t height_of(uint32_t lines) { return static_cast<int32_t>(lines) * kLineHeight + 2; }

  // Splits `text` into lines of at most `columns` characters (UTF-8 aware): calls `line(context, piece)` for each, at most `max_lines` times.
  // Returns the number of lines the whole text takes.
  static uint32_t wrap(StringView text, uint32_t columns, uint32_t max_lines, void (*line)(void* context, StringView piece), void* context);
  void describe(ControlDescription* out) const override;

 protected:
  Size default_size() const override { return {0, static_cast<int32_t>(lines_) * kLineHeight + 2}; }

 private:
  static constexpr int32_t kSide = 4;      // left and right of the text
  static uint32_t columns_in(int32_t width) { return width - 2 * kSide > Painter::kGlyphWidth ? static_cast<uint32_t>((width - 2 * kSide) / Painter::kGlyphWidth) : 1; }

  String text_;
  uint32_t lines_ = 2;
};

}  // namespace gui
