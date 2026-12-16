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

// Two controls side by side (or one above the other) with a bar between them that the user drags to share the room out: the tree and the document of a
// browser, an editor and its results. The bar can have the focus, where the arrow keys move it by a step (Shift: by a single pixel) and Home and End to
// the ends. The first pane keeps its length when the whole is resized; with set_proportional() both keep their share. Hiding a pane (set_visible)
// gives the other all the room, and the bar goes away with it.
#pragma once
#include "Gui/Control.hpp"

namespace gui {

class SplitView : public Control {
 public:
  static constexpr int32_t kBar = 6, kStep = 16, kMinPane = 48;

  // Horizontal: the panes are side by side and the bar is upright. Vertical: one above the other.
  SplitView(allocators::IAllocator& allocator, Orientation orientation) : Control(allocator), orientation_(orientation) {}

  // The two panes, not owned (like every control). Once. False if one is missing or in another tree already, or memory ran out.
  bool set_panes(Control* first, Control* second);
  Control* first() const { return first_; }
  Control* second() const { return second_; }

  // The length of the first pane in pixels. It is kept as it was asked for, and what is shown (position()) fits the room there is, with at least the
  // minimum for either pane.
  void set_position(int32_t pixels);
  int32_t position() const { return shown_position(length()); }
  void set_minimums(int32_t first, int32_t second) { UiGuard lock(this); min_first_ = first > 0 ? first : 0; min_second_ = second > 0 ? second : 0; invalidate(); }
  void set_proportional(bool proportional) { UiGuard lock(this); proportional_ = proportional; basis_ = 0; }
  // Fires when the user has moved the bar (at the end of a drag, and for each key).
  void on_moved(Handler handler) { UiGuard lock(this); moved_ = handler; }

  // The bar, in this control's coordinates (empty while a pane is hidden).
  Rect2D bar_rect() const;

  bool focusable() const override { return split(); }
  CursorShape cursor_shape(int32_t x, int32_t y) const override;
  void layout() override;
  void paint(Painter& painter) override;
  void on_mouse_down(const MouseArgs& args) override;
  void on_mouse_move(const MouseArgs& args) override;
  void on_mouse_up(const MouseArgs& args) override;
  bool on_key(const KeyArgs& args) override;
  void on_focus_changed(bool) override { invalidate(); }
  void describe(ControlDescription* out) const override;

 protected:
  Size default_size() const override { return {320, 200}; }

 private:
  bool horizontal() const { return orientation_ == Orientation::Horizontal; }
  bool split() const { return first_ && second_ && first_->visible() && second_->visible(); }
  int32_t length() const { return static_cast<int32_t>(horizontal() ? bounds_.width : bounds_.height); }
  int32_t shown_position(int32_t length) const;

  Orientation orientation_;
  Control *first_ = nullptr, *second_ = nullptr;
  int32_t position_ = 200;
  int32_t basis_ = 0;   // proportional: the length position_ belongs to (0: the next one that is laid out)
  int32_t min_first_ = kMinPane, min_second_ = kMinPane;
  int32_t grab_ = -1;   // where in the bar it is held (-1: it is not)
  bool proportional_ = false;
  Handler moved_;
};

}  // namespace gui
