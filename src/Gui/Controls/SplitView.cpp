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

#include "Gui/Controls/SplitView.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace gui {

bool SplitView::set_panes(Control* first, Control* second) {
  UiGuard lock(this);
  if (first_ || !first || !second || first == second) return false;
  if (!add(first)) return false;
  if (!add(second)) {
    remove(first);
    return false;
  }
  first_ = first;
  second_ = second;
  return true;
}

void SplitView::set_position(int32_t pixels) {
  UiGuard lock(this);
  position_ = pixels > 0 ? pixels : 0;
  basis_ = length();
  invalidate();
}

int32_t SplitView::shown_position(int32_t length) const {
  int32_t at = position_;
  if (proportional_ && basis_ > 0 && length != basis_) at = static_cast<int32_t>(static_cast<int64_t>(position_) * length / basis_);
  const int32_t most = length - kBar - min_second_;
  at = at > most ? most : at;
  at = at < min_first_ ? min_first_ : at;   // (too little room for both: the first one keeps its minimum)
  const int32_t end = length > kBar ? length - kBar : 0;
  return at > end ? end : at;
}

Rect2D SplitView::bar_rect() const {
  if (!split()) return {};
  const int32_t at = position();
  return horizontal() ? Rect2D{at, 0, static_cast<uint32_t>(kBar), bounds_.height} : Rect2D{0, at, bounds_.width, static_cast<uint32_t>(kBar)};
}

void SplitView::layout() {
  if (!first_ || !second_) return;
  const int32_t whole = length();
  if (proportional_ && basis_ == 0 && whole > 0) basis_ = whole;
  if (!split()) {
    const Rect2D all{0, 0, bounds_.width, bounds_.height};
    if (first_->visible()) place(*first_, all);
    if (second_->visible()) place(*second_, all);
  } else {
    const int32_t at = shown_position(whole), from = at + kBar, rest = whole > from ? whole - from : 0;
    if (horizontal()) {
      place(*first_, {0, 0, static_cast<uint32_t>(at), bounds_.height});
      place(*second_, {from, 0, static_cast<uint32_t>(rest), bounds_.height});
    } else {
      place(*first_, {0, 0, bounds_.width, static_cast<uint32_t>(at)});
      place(*second_, {0, from, bounds_.width, static_cast<uint32_t>(rest)});
    }
  }
  if (first_->visible()) first_->layout();
  if (second_->visible()) second_->layout();
}

void SplitView::paint(Painter& painter) {
  const Theme& t = painter.theme();
  const Rect2D bar = bar_rect();
  if (bar.width == 0 || bar.height == 0) return;
  painter.fill(bar, t.face);
  // A short grip in the middle says that the bar can be moved.
  const int32_t cx = bar.x + static_cast<int32_t>(bar.width) / 2, cy = bar.y + static_cast<int32_t>(bar.height) / 2;
  if (horizontal()) {
    painter.line(cx - 1, cy - 10, cx - 1, cy + 10, t.highlight);
    painter.line(cx, cy - 10, cx, cy + 10, t.shadow);
  } else {
    painter.line(cx - 10, cy - 1, cx + 10, cy - 1, t.highlight);
    painter.line(cx - 10, cy, cx + 10, cy, t.shadow);
  }
  if (focused()) painter.focus_frame(bar);
}

CursorShape SplitView::cursor_shape(int32_t x, int32_t y) const {
  if (grab_ < 0 && !contains(bar_rect(), x, y)) return CursorShape::Arrow;
  return horizontal() ? CursorShape::ResizeHorizontal : CursorShape::ResizeVertical;
}

void SplitView::on_mouse_down(const MouseArgs& args) {
  const Rect2D bar = bar_rect();
  if (args.button != MouseButton::Left || !contains(bar, args.x, args.y)) return;
  grab_ = horizontal() ? args.x - bar.x : args.y - bar.y;
}

void SplitView::on_mouse_move(const MouseArgs& args) {
  if (grab_ < 0) return;
  const int32_t at = (horizontal() ? args.x : args.y) - grab_;
  if (at != position()) set_position(at);
}

void SplitView::on_mouse_up(const MouseArgs& args) {
  if (args.button != MouseButton::Left || grab_ < 0) return;
  grab_ = -1;
  set_position(position());   // (the place it is in, not one beyond the ends that the pointer reached)
  fire(moved_);
}

bool SplitView::on_key(const KeyArgs& args) {
  using namespace hardware;
  if (!focused()) return false;   // (a key that a pane did not want)
  UiGuard lock(this);
  const int32_t step = args.modifiers & modifier::kShift ? 1 : kStep;
  const uint8_t back = horizontal() ? key::kLeft : key::kUp, on = horizontal() ? key::kRight : key::kDown;
  int32_t to = position();
  if (args.usage == back) to -= step;
  else if (args.usage == on) to += step;
  else if (args.usage == 0x4A) to = 0;           // Home
  else if (args.usage == 0x4D) to = length();    // End
  else return false;
  set_position(to);
  set_position(position());
  fire(moved_);
  return true;
}

void SplitView::describe(ControlDescription* out) const {
  out->is("split view");
  out->plumbing = true;
}

}  // namespace gui
