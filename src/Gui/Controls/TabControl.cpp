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

#include "Gui/Controls/TabControl.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Utility/Move.hpp"

namespace gui {

bool TabControl::set_page_title(uint32_t index, StringView title) {
  UiGuard lock(this);
  if (index >= titles_.count()) return false;
  if (titles_[index].view().equals(title)) return true;
  String name(allocator());
  if (!name.assign(title)) [[unlikely]] return false;
  titles_[index] = util::move(name);
  invalidate();
  return true;
}

int32_t TabControl::insert_page(uint32_t index, StringView title, Control* page) {
  UiGuard lock(this);
  if (!page || index > pages_.count()) return -1;
  String name(allocator());
  if (!name.assign(title) || !titles_.insert(index, util::move(name))) [[unlikely]] return -1;
  if (!pages_.insert(index, page)) [[unlikely]] {
    titles_.remove_at(index);
    return -1;
  }
  if (!add(page)) {   // (it is in a tree already, or memory ran out)
    titles_.remove_at(index);
    pages_.remove_at(index);
    return -1;
  }
  page->set_dock(DockStyle::Fill);
  const bool first = selected_ < 0;
  page->set_visible(first);
  if (first) selected_ = 0;
  else if (static_cast<int32_t>(index) <= selected_) ++selected_;
  show_selected();
  invalidate();
  return static_cast<int32_t>(index);
}

int32_t TabControl::index_of(const Control* page) const {
  for (uint32_t i = 0; i < pages_.count(); ++i)
    if (pages_[i] == page) return static_cast<int32_t>(i);
  return -1;
}

bool TabControl::remove_page(uint32_t index) {
  UiGuard lock(this);
  if (index >= pages_.count()) return false;
  Control* page = pages_[index];
  remove(page);
  page->set_visible(true);
  pages_.remove_at(index);
  titles_.remove_at(index);
  const int32_t gone = static_cast<int32_t>(index), left = static_cast<int32_t>(pages_.count());
  if (selected_ > gone) {
    --selected_;
  } else if (selected_ == gone) {
    selected_ = gone < left ? gone : left - 1;
    if (selected_ >= 0) pages_[static_cast<uint32_t>(selected_)]->set_visible(true);
    fire(changed_);
  }
  show_selected();
  invalidate();
  return true;
}

void TabControl::select_page(int32_t index) {
  UiGuard lock(this);
  if (index < 0 || index >= static_cast<int32_t>(pages_.count()) || index == selected_) return;
  selected_ = index;
  for (uint32_t i = 0; i < pages_.count(); ++i) pages_[i]->set_visible(static_cast<int32_t>(i) == selected_);
  show_selected();
  invalidate();
  fire(changed_);
}

void TabControl::cycle(int32_t direction) {
  const int32_t n = static_cast<int32_t>(pages_.count());
  if (n > 1) select_page(((selected_ + direction) % n + n) % n);
}

int32_t TabControl::tab_width(uint32_t index) const {
  return index < titles_.count() ? Painter::text_width(titles_[index].view()) + 2 * kTabPad + (closable_ ? kCloseSize + 2 : 0) : 0;
}

int32_t TabControl::tabs_width() const {
  int32_t total = 0;
  for (uint32_t i = 0; i < titles_.count(); ++i) total += tab_width(i);
  return total;
}

int32_t TabControl::row_width() const {
  const int32_t w = static_cast<int32_t>(bounds_.width) - 2 * kBorder - (overflows() ? 2 * kArrow : 0);
  return w > 0 ? w : 0;
}

void TabControl::scroll_to(int32_t offset) {
  const int32_t most = tabs_width() - row_width();
  offset = offset > most ? most : offset;
  offset = offset < 0 ? 0 : offset;
  if (offset == scroll_) return;
  scroll_ = offset;
  invalidate();
}

void TabControl::show_selected() {
  int32_t offset = scroll_;
  if (selected_ >= 0) {
    int32_t from = 0;
    for (int32_t i = 0; i < selected_; ++i) from += tab_width(static_cast<uint32_t>(i));
    const int32_t to = from + tab_width(static_cast<uint32_t>(selected_));
    if (to - offset > row_width()) offset = to - row_width();
    if (from < offset) offset = from;
  }
  scroll_to(offset);
}

void TabControl::layout() {
  if (shown_width_ != static_cast<int32_t>(bounds_.width)) {   // (resized: not on every layout, or the row could not be scrolled away from the selected tab)
    shown_width_ = static_cast<int32_t>(bounds_.width);
    show_selected();
  }
  Control::layout();
}

Rect2D TabControl::close_rect(uint32_t index) const {
  if (!closable_ || index >= titles_.count()) return {};
  const Rect2D tab = tab_rect(index);
  return {tab.x + static_cast<int32_t>(tab.width) - kCloseSize - 5, tab.y + (static_cast<int32_t>(tab.height) - kCloseSize) / 2, static_cast<uint32_t>(kCloseSize), static_cast<uint32_t>(kCloseSize)};
}

Rect2D TabControl::arrow_rect(bool right) const {
  if (!overflows()) return {};
  return {static_cast<int32_t>(bounds_.width) - kBorder - (right ? 1 : 2) * kArrow, 3, static_cast<uint32_t>(kArrow), static_cast<uint32_t>(kTabHeight - 6)};
}

void TabControl::ask_close(uint32_t index) {
  if (!close_ || index >= pages_.count()) return;
  if (Window* w = window()) w->dispatch(close_, *pages_[index]);
  else close_(*pages_[index]);
}

Rect2D TabControl::tab_rect(uint32_t index) const {
  int32_t x = kBorder - scroll_;
  for (uint32_t i = 0; i < index && i < titles_.count(); ++i) x += tab_width(i);
  const int32_t w = tab_width(index);
  const bool selected = static_cast<int32_t>(index) == selected_;
  return {x - (selected ? 2 : 0), selected ? 0 : 2, static_cast<uint32_t>(w + (selected ? 4 : 0)),
          static_cast<uint32_t>(selected ? kTabHeight : kTabHeight - 2)};
}

Rect2D TabControl::page_rect() const {
  const int32_t w = static_cast<int32_t>(bounds_.width) - 2 * kBorder, h = static_cast<int32_t>(bounds_.height) - kTabHeight - kBorder;
  return {kBorder, kTabHeight - 1 + kBorder, static_cast<uint32_t>(w > 0 ? w : 0), static_cast<uint32_t>(h - 1 > 0 ? h - 1 : 0)};
}

int32_t TabControl::tab_at(int32_t x, int32_t y) const {
  if (overflows() && x >= kBorder + row_width()) return -1;   // (the arrows are there)
  for (uint32_t i = 0; i < titles_.count(); ++i)
    if (contains(tab_rect(i), x, y)) return static_cast<int32_t>(i);
  return -1;
}

void TabControl::paint(Painter& painter) {
  const Theme& t = painter.theme();
  painter.fill({0, 0, bounds_.width, bounds_.height}, t.face);
  const int32_t body_top = kTabHeight - 1;
  painter.bevel({0, body_top, bounds_.width, bounds_.height > static_cast<uint32_t>(body_top) ? bounds_.height - body_top : 0}, false);
  const uint32_t ink = enabled() ? t.text : t.disabled_text;
  const bool scrolls = overflows();
  if (scrolls) painter.push_frame({0, 0, static_cast<uint32_t>(kBorder + row_width()), static_cast<uint32_t>(kTabHeight + 2)});
  for (uint32_t i = 0; i < titles_.count(); ++i) {
    const Rect2D r = tab_rect(i);
    const bool selected = static_cast<int32_t>(i) == selected_;
    painter.fill(r, t.face);
    painter.bevel(r, false);
    if (selected) painter.fill({r.x + 2, r.y + static_cast<int32_t>(r.height) - 2, r.width > 4 ? r.width - 4 : 0, 4}, t.face);  // joins the page
    const uint32_t cross = closable_ ? static_cast<uint32_t>(kCloseSize + 2) : 0;
    painter.text_centered({r.x, r.y, r.width > cross ? r.width - cross : 0, r.height - (selected ? 0u : 2u)}, titles_[i].view(), ink);
    if (closable_) {
      const Rect2D c = close_rect(i);
      for (int32_t two = 0; two < 2; ++two) {
        painter.line(c.x + 2 + two, c.y + 3, c.x + 7 + two, c.y + 8, ink);
        painter.line(c.x + 2 + two, c.y + 8, c.x + 7 + two, c.y + 3, ink);
      }
    }
    if (selected && focused()) painter.focus_frame({r.x + 4, r.y + 3, r.width > 8 ? r.width - 8 : 0, static_cast<uint32_t>(kTabHeight - 8)});
  }
  if (!scrolls) return;
  painter.pop_frame();
  for (int32_t side = 0; side < 2; ++side) {
    const bool right = side == 1, usable = right ? scroll_ < tabs_width() - row_width() : scroll_ > 0;
    const Rect2D r = arrow_rect(right);
    painter.fill(r, t.face);
    painter.bevel(r, false);
    const int32_t middle = r.y + static_cast<int32_t>(r.height) / 2;
    for (int32_t i = 0; i < 4; ++i) {
      const int32_t x = r.x + (right ? 9 - i : 6 + i);
      painter.line(x, middle - i, x, middle + i, usable ? t.text : t.disabled_text);
    }
  }
}

void TabControl::on_mouse_down(const MouseArgs& args) {
  UiGuard lock(this);
  const int32_t tab = tab_at(args.x, args.y);
  if (args.button == MouseButton::Middle && tab >= 0 && closable_) ask_close(static_cast<uint32_t>(tab));
  if (args.button != MouseButton::Left) return;
  if (contains(arrow_rect(false), args.x, args.y)) scroll_to(scroll_ - 80);
  else if (contains(arrow_rect(true), args.x, args.y)) scroll_to(scroll_ + 80);
  else if (tab >= 0 && contains(close_rect(static_cast<uint32_t>(tab)), args.x, args.y)) ask_close(static_cast<uint32_t>(tab));
  else if (tab >= 0) select_page(tab);
}

void TabControl::on_mouse_wheel(const MouseArgs& args) {
  UiGuard lock(this);
  if (args.y < kTabHeight && args.wheel != 0) scroll_to(scroll_ + (args.wheel > 0 ? -40 : 40));
}

bool TabControl::on_key(const KeyArgs& args) {
  using namespace hardware;
  if (args.usage == key::kTab && (args.modifiers & modifier::kControl)) {
    cycle((args.modifiers & modifier::kShift) ? -1 : 1);
    return true;
  }
  if (focused()) {
    if (args.usage == key::kLeft) { cycle(-1); return true; }
    if (args.usage == key::kRight) { cycle(1); return true; }
  }
  return false;
}

void TabControl::describe(ControlDescription* out) const {
  out->is("tabs");
  const Rect2D row{kBorder, 0, static_cast<uint32_t>(row_width() > 0 ? row_width() : 0), static_cast<uint32_t>(kTabHeight)};
  for (uint32_t i = 0; i < pages_.count() && out->wants_more(); ++i) {
    // (a tab that is scrolled out of the row has no place until reveal_part() brings it there)
    const auto shown = [](const Rect2D& area) { return area.width ? area : Rect2D{}; };
    if (ControlDescription::Part* p = out->add(titles_[i], shown(intersect(tab_rect(i), overflows() ? row : Rect2D{0, 0, bounds_.width, static_cast<uint32_t>(kTabHeight)})), i)) p->selected = static_cast<int32_t>(i) == selected_;
    if (closable_) (void)out->add(titles_[i], overflows() ? shown(intersect(close_rect(i), row)) : close_rect(i), i, StringView(), "close");
  }
}

void TabControl::reveal_part(uint32_t key) {
  int32_t from = 0;
  for (uint32_t i = 0; i < key && i < titles_.count(); ++i) from += tab_width(i);
  const int32_t to = from + tab_width(key);
  if (to - scroll_ > row_width()) scroll_to(to - row_width());
  if (from < scroll_) scroll_to(from);
}

}  // namespace gui
