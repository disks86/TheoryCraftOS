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
// Rich text to read: a document of the word processor (fonts, sizes, colours, lists, right-to-left text) that flows to the width of the
// control and scrolls, with links in it. It is not edited; the text can be selected and copied. The program fills the document it gives out
// and says where the links are: the view only shows them and tells which one was followed.
//
// A view can have a current paragraph (set_paragraph_cursor): one that is marked with a bar at its left edge, moved by a click and by Up and
// Down, for text whose paragraphs are things to choose (the verses of a chapter).
//
// Mouse: a click on a link follows it, a drag selects, a double click selects a word, the wheel scrolls.
// Keyboard: Up and Down scroll by a line (or move the current paragraph), Page Up, Page Down and Space by a screenful, Home and End go to
// the ends. Left and Right go from link to link, beginning with those in view, and Enter follows the one that is framed. Shift with
// the arrows, Home or End selects, with Ctrl by words; Ctrl+A selects everything, Ctrl+C or Ctrl+Insert copies the selection (or, with
// nothing selected, the current paragraph), Escape takes the selection and the frame away.
#pragma once
#include "Gui/Control.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/ScrollBar.hpp"
#include "WordProcessor/Document.hpp"
#include "WordProcessor/DocumentLayout.hpp"
#include "WordProcessor/FontMeasurer.hpp"
#include "WordProcessor/PagePainter.hpp"

namespace gui {

class ReadingView : public Control {
 public:
  using Position = wordprocessor::Position;
  using Range = wordprocessor::Range;

  static constexpr int32_t kBorder = 2, kMargin = 10, kMark = 4;
  static constexpr uint32_t kNone = ~0u;
  static constexpr uint64_t kDoubleClickUs = 500000;

  ReadingView(allocators::IAllocator& allocator, font::FontSet& fonts);

  // --- The text. With the UI lock held (UiGuard): begin() empties the document (nullptr: memory ran out), the program fills it, and show()
  // puts it on view from the top. The links are ranges of the document inside one paragraph each, in order; they are known by their index.
  [[nodiscard]] wordprocessor::Document* begin();
  void show(ArrayView<const Range> links);
  const wordprocessor::Document& document() const { return document_; }
  uint32_t link_count() const { return static_cast<uint32_t>(links_.count()); }

  // Fired when a link is followed; followed_link() is its index.
  void on_link(Handler handler) { UiGuard lock(this); link_handler_ = handler; }
  uint32_t followed_link() const { return followed_; }
  void follow(uint32_t link);

  // --- The current paragraph
  void set_paragraph_cursor(bool on) { UiGuard lock(this); cursor_on_ = on; invalidate(); }
  uint32_t current_paragraph() const { return current_; }
  // Marks a paragraph and brings it into view (near the top if it was not there). Does not fire the handler.
  void set_current_paragraph(uint32_t paragraph);
  // Fired when the user chose another paragraph.
  void on_paragraph_changed(Handler handler) { UiGuard lock(this); paragraph_handler_ = handler; }

  // --- Selection
  bool has_selection() const { return !(anchor_ == caret_); }
  Range selection() const { return document_.ordered(Range{anchor_, caret_}); }
  void select(Range range);
  void select_all();
  void clear_selection();
  // False if nothing is selected or memory ran out.
  [[nodiscard]] bool selected_text(String* out) const;
  bool can_copy() const { return has_selection() || (cursor_on_ && document_.paragraph_count() != 0); }
  bool copy();

  // --- The view
  uint32_t zoom() const { return zoom_; }
  void set_zoom(uint32_t percent);
  void set_clock(const uint64_t* now_us) { UiGuard lock(this); clock_ = now_us; }
  Rect2D body_rect() const;
  int32_t scroll_position() const { return scroll_; }
  void set_scroll_position(int32_t y) { UiGuard lock(this); scroll_to(y); }
  int32_t text_height() const { return total_; }
  ScrollBar& vertical_scroll_bar() { return vscroll_; }
  Position position_at(int32_t x, int32_t y) const;
  // The link under a point of the control (kNone: none), and where a link begins (its box on its first line; not cut to what is in view).
  uint32_t link_at(int32_t x, int32_t y) const;
  Rect2D link_rect(uint32_t link) const;
  // The paragraph's box in the control's coordinates, likewise.
  Rect2D paragraph_rect(uint32_t paragraph) const;

  // The context menu: Copy and Select All. The program may add items of its own, and prepare them when it opens.
  ContextMenu& menu() { return context_; }
  void on_menu_opening(Handler handler) { UiGuard lock(this); menu_handler_ = handler; }

  bool focusable() const override { return true; }
  void layout() override;
  void paint(Painter& painter) override;
  void on_mouse_down(const MouseArgs& args) override;
  void on_mouse_move(const MouseArgs& args) override;
  void on_mouse_up(const MouseArgs& args) override;
  void on_mouse_wheel(const MouseArgs& args) override;
  bool on_key(const KeyArgs& args) override;
  void on_focus_changed(bool) override { invalidate(); }
  void prepare_context_menu(int32_t x, int32_t y) override;
  CursorShape cursor_shape(int32_t x, int32_t y) const override;
  void describe(ControlDescription* out) const override;
  void reveal_part(uint32_t key) override;

 protected:
  Size default_size() const override { return {320, 240}; }

 private:
  [[nodiscard]] bool sync();                 // the layout follows the document and the width
  void update_scroll_bar();
  void scroll_to(int32_t y);
  void reveal(int32_t top, int32_t bottom, bool near_top);
  int32_t line_top(uint32_t line) const;     // in the rows of the whole text
  uint32_t first_line_in_view() const;
  int32_t text_left() const;                 // of the text area, in the control
  bool link_span(uint32_t link, uint32_t line, int32_t* left, int32_t* right) const;   // pixels from the text area's left edge
  void focus_link(int32_t step);
  bool choose_paragraph(uint32_t paragraph);
  void extend(Position to);
  static void scrolled(void* self, Control&);
  static void opening(void* self, Control&);
  static void run_copy(void* self, Control&) { static_cast<ReadingView*>(self)->copy(); }
  static void run_select_all(void* self, Control&) { static_cast<ReadingView*>(self)->select_all(); }

  wordprocessor::Document document_;
  wordprocessor::FontMeasurer measurer_;
  wordprocessor::DocumentLayout layout_;
  wordprocessor::PagePainter painter_;
  List<Range> links_;
  List<int32_t> page_tops_;                  // the layout's pages stand under each other without a gap
  int32_t total_ = 0, scroll_ = 0, laid_width_ = -1;
  uint32_t zoom_ = 100;
  Position caret_, anchor_;                  // the selection (the caret is not drawn)
  uint32_t current_ = 0, focused_link_ = kNone, pressed_link_ = kNone, followed_ = kNone;
  bool cursor_on_ = false, syncing_ = false, dragging_ = false;
  ScrollBar vscroll_;
  Handler link_handler_, paragraph_handler_, menu_handler_;
  ContextMenu context_;
  MenuItem *copy_item_ = nullptr, *select_item_ = nullptr;
  String clipboard_fallback_;
  const uint64_t* clock_ = nullptr;
  uint64_t last_click_us_ = 0;
  Position last_click_;
};

}  // namespace gui
