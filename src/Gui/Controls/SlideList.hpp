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

// The list of slides of a presentation program: every slide of a presentation (Presentation/Deck.hpp) as a small picture with its
// number, one under the other. One slide is selected: the one the slide editor shows.
//
// Keyboard: Up and Down select the slide before and after, Home and End the first and the last, Page Up and Page Down move by a
// screenful. Enter says the slide is wanted (the program moves the keyboard to the slide itself), Delete asks for it to be removed,
// Ctrl+Up and Ctrl+Down ask for it to be moved. Mouse: a click selects, a drag moves the slide to where the line shows (Escape gives
// the drag up), a double click is Enter, the wheel scrolls.
//
// The control changes nothing itself: removing and moving are requests (on_delete_requested, on_move_requested) the program carries
// out, so that they are undo steps of the presentation like every other change. Its context menu is the program's to give
// (Control::set_context_menu); a right click selects the slide under the pointer first.
#pragma once
#include "Gui/Control.hpp"
#include "Gui/Controls/ScrollBar.hpp"
#include "Presentation/Deck.hpp"
#include "Presentation/SlidePainter.hpp"

namespace gui {

class SlideList : public Control {
 public:
  static constexpr int32_t kBorder = 2, kPad = 8, kNumberWidth = 28, kThumbWidth = 160, kFrame = 3;
  static constexpr int32_t kDragSlack = 4;
  static constexpr uint32_t kMaxThumbs = 48;   // pictures kept; the least recently shown goes first
  static constexpr uint64_t kDoubleClickUs = 500000;

  // The deck and the fonts must outlive the list.
  SlideList(allocators::IAllocator& allocator, presentation::Deck& deck, font::FontSet& fonts);
  ~SlideList();

  uint32_t selected_index() const { return selected_; }
  // Selects a slide (the last one for an index past it) and brings it into view. No handler is fired.
  void select(uint32_t index);
  // The deck was changed (slides added, removed, moved, another file): the list makes sure of its selection and draws again.
  void deck_changed();

  // Fired when the user selected another slide / pressed Enter on one or double clicked it / asked for the selected slide to be removed /
  // asked for the slide move_from() to stand at move_to().
  void on_selection_changed(Handler handler) { UiGuard lock(this); selection_changed_ = handler; }
  void on_activated(Handler handler) { UiGuard lock(this); activated_ = handler; }
  void on_delete_requested(Handler handler) { UiGuard lock(this); delete_requested_ = handler; }
  void on_move_requested(Handler handler) { UiGuard lock(this); move_requested_ = handler; }
  uint32_t move_from() const { return move_from_; }
  uint32_t move_to() const { return move_to_; }
  void set_clock(const uint64_t* now_us) { UiGuard lock(this); clock_ = now_us; }

  // Where a slide's row is, in the control's coordinates (it may be scrolled out of view), and the slide whose row a point is in (-1: none).
  Rect2D item_rect(uint32_t index) const;
  int32_t index_at(int32_t x, int32_t y) const;
  // True while a slide is being dragged to another place.
  bool dragging() const { return dragging_; }
  ScrollBar& vertical_scroll_bar() { return vscroll_; }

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
  void describe(ControlDescription* out) const override;
  void reveal_part(uint32_t key) override { ensure_visible(key); }

 protected:
  Size default_size() const override { return {kNumberWidth + kThumbWidth + 2 * kPad + 2 * kBorder + ScrollBar::kThickness, 240}; }

 private:
  struct Thumb {
    ArrayView<uint32_t> pixels;
    uint64_t revision = 0, used = 0;
    uint32_t width = 0, height = 0;
  };
  int32_t thumb_height() const;
  int32_t row_height() const { return thumb_height() + kPad; }
  int32_t total_height() const { return kPad + static_cast<int32_t>(deck_.slide_count()) * row_height(); }
  Rect2D body_rect() const;
  void update_scroll_bar();
  void ensure_visible(uint32_t index);
  void pick(uint32_t index);   // the user's choice: selects and fires
  // The picture of a slide (null if it could not be made: the row then shows the slide's background alone).
  const Thumb* thumb_of(const presentation::Slide& slide);
  int32_t drop_index(int32_t y) const;   // the place between rows nearest to y: the row a dragged slide would stand before
  static void scrolled(void* self, Control&);

  presentation::Deck& deck_;
  presentation::SlidePainter painter_;
  uint32_t selected_ = 0;
  int32_t scroll_ = 0;
  bool show_bar_ = false, syncing_ = false;
  ScrollBar vscroll_;
  Handler selection_changed_, activated_, delete_requested_, move_requested_;
  uint32_t move_from_ = 0, move_to_ = 0;
  // A press that may become a drag.
  bool pressed_ = false, dragging_ = false;
  int32_t press_y_ = 0, drop_ = -1;
  const uint64_t* clock_ = nullptr;
  uint64_t last_click_us_ = 0;
  uint32_t last_click_index_ = UINT32_MAX;
  // The pictures.
  List<Thumb> thumbs_;
  ArrayView<uint32_t> scratch_;   // a slide drawn larger, to be made small
  uint32_t scratch_width_ = 0, scratch_height_ = 0;
  uint64_t tick_ = 0;
};

}  // namespace gui
