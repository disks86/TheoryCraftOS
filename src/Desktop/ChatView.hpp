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

// Shows a conversation: who said what, one below the other, wrapped to the width, with the few marks language models write (headings, bold, lists and code)
// drawn instead of shown. The text is read-only; it can be selected with the mouse or Ctrl+A and copied (Ctrl+C, the context menu). It scrolls with the wheel,
// the bar, the arrow keys, Page Up/Down, Home and End, and follows what is being written as long as its end is in view.
#pragma once
#include "Gui/Control.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/ScrollBar.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace desktop {

class ChatView : public gui::Control {
 public:
  static constexpr int32_t kBorder = 2, kPad = 6, kLineHeight = gui::Painter::kGlyphHeight + 2;

  explicit ChatView(allocators::IAllocator& allocator);

  // The content is given anew each time: begin(), the parts, end(). What is still the same keeps its selection, and the view its place. A part that did not
  // fit into memory is left out.
  void begin();
  void add_heading(StringView text);                 // who speaks
  void add_text(StringView text, bool markup);       // with `markup`, as models write it
  void add_note(StringView text);                    // quietly: what a tool did, what was thought
  void end();

  StringView text() const { return text_; }          // as shown
  uint32_t line_count() const { return static_cast<uint32_t>(lines_.count()); }
  bool has_selection() const { return anchor_ != caret_; }
  StringView selection() const;
  bool copy_selection();
  void select_all();
  bool at_end() const { return bar_.value() >= bar_.maximum_value(); }
  gui::ScrollBar& scroll_bar() { return bar_; }

  bool focusable() const override { return true; }
  void layout() override;
  void paint(gui::Painter& painter) override;
  void on_mouse_down(const gui::MouseArgs& args) override;
  void on_mouse_move(const gui::MouseArgs& args) override;
  void on_mouse_up(const gui::MouseArgs& args) override;
  void on_mouse_wheel(const gui::MouseArgs& args) override { bar_.on_mouse_wheel(args); }
  void on_focus_changed(bool) override { invalidate(); }
  bool on_key(const gui::KeyArgs& args) override;
  gui::CursorShape cursor_shape(int32_t x, int32_t y) const override;
  void describe(gui::ControlDescription* out) const override;

 protected:
  gui::Size default_size() const override { return {320, 200}; }

 private:
  enum Style : uint8_t { kPlain = 0, kBold = 1, kCode = 2, kQuiet = 4 };
  struct Line {
    uint32_t start = 0, length = 0;
  };
  bool put(StringView text, uint8_t style);
  void put_line(StringView line, uint8_t style);
  void wrap();
  uint32_t offset_at(int32_t x, int32_t y) const;
  gui::Rect2D body() const;
  void update_bar();
  static void on_scrolled(void* self, gui::Control&);
  static void on_copy(void* self, gui::Control&);
  static void on_select_all(void* self, gui::Control&);
  static void on_menu(void* self, gui::Control&);

  gui::ScrollBar bar_;
  gui::ContextMenu menu_;
  gui::MenuItem *copy_item_ = nullptr, *all_item_ = nullptr;
  String text_, fresh_, copied_;
  ByteBuffer styles_, fresh_styles_;      // a Style for each byte of the text
  List<Line> lines_;
  uint32_t columns_ = 0;                  // the lines are wrapped for
  uint32_t anchor_ = 0, caret_ = 0;
  bool dragging_ = false, follow_ = true, syncing_ = false;
};

}  // namespace desktop
