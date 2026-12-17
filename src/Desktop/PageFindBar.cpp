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
#include "Desktop/PageFindBar.hpp"
#include "Desktop/Format.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace desktop {

using namespace gui;

namespace {
constexpr uint32_t kMaxWords = 200;
}

PageFindBar::PageFindBar(allocators::IAllocator& allocator, PageView& page)
    : Panel(allocator), page_(page), label_(allocator), status_(allocator), box_(allocator), previous_(allocator), next_(allocator), close_(allocator) {
  set_dock(DockStyle::Bottom);
  set_size(0, kHeight);
  set_padding(Insets::all(3));
  label_.set_text("Find on page:");
  previous_.set_text("Previous");
  next_.set_text("Next");
  close_.set_text("Close");
  box_.set_max_length(kMaxWords);
  box_.on_changed(Handler::immediate(&PageFindBar::on_text, this));
  previous_.on_click(Handler::immediate(&PageFindBar::on_previous, this));
  next_.on_click(Handler::immediate(&PageFindBar::on_next, this));
  close_.on_click(Handler::immediate(&PageFindBar::on_close, this));
  const auto put = [&](Control& c, int32_t width, DockStyle dock) {
    c.set_dock(dock);
    c.set_size(width, 0);
    add(&c);
  };
  put(label_, 108, DockStyle::Left);
  put(box_, 180, DockStyle::Left);
  put(previous_, 80, DockStyle::Left);
  put(next_, 60, DockStyle::Left);
  put(close_, 60, DockStyle::Right);
  put(status_, 0, DockStyle::Fill);
  set_visible(false);
}

void PageFindBar::open() {
  UiGuard lock(this);
  String selected(allocator());
  if (page_.has_selection() && page_.selected_text(&selected) && selected.size() <= kMaxWords && !selected.view().contains("\n") && !selected.view().trimmed().empty()) (void)box_.set_text(selected.view().trimmed());
  if (!visible()) {
    set_visible(true);
    if (parent()) parent()->layout();
  }
  if (Window* w = window()) w->set_focus(&box_);
  box_.select_all();
  if (!box_.text().empty()) (void)page_.find(box_.text());
  update();
}

void PageFindBar::close() {
  UiGuard lock(this);
  if (!visible()) return;
  if (Window* w = window()) w->set_focus(&page_);
  set_visible(false);
  if (parent()) parent()->layout();
  // (the last place found stays selected)
  page_.stop_finding();
}

void PageFindBar::find_next(bool forward) {
  UiGuard lock(this);
  if (!visible() || box_.text().empty()) return open();
  (void)page_.find_next(forward);
  update();
}

void PageFindBar::on_text(void* self, Control&) {
  auto* b = static_cast<PageFindBar*>(self);
  UiGuard lock(b);
  if (!b->visible()) return;
  (void)b->page_.find(b->box_.text());
  b->update();
}

void PageFindBar::update() {
  UiGuard lock(this);
  if (!visible()) return;
  const uint64_t count = page_.find_count();
  String text(allocator()), at(allocator()), all(allocator());
  if (box_.text().trimmed().empty()) {
    text.clear();
  } else if (count == 0) {
    (void)text.assign("Not found");
  } else {
    (void)(at.append_uint(page_.find_index() + 1) && all.append_uint(count) && (count < PageText::kMaxMatches || all.append("+")));
    (void)format_message(&text, page_.at_found() ? " %1 of %2" : " %2 found", at, all);
  }
  if (status_.text() != text.view()) status_.set_text(text);
  Button* const both[] = {&previous_, &next_};
  for (Button* b : both) {
    if (b->enabled() == (count > 0)) continue;
    if (count == 0 && b->focused() && window()) window()->set_focus(&box_);
    b->set_enabled(count > 0);
  }
}

bool PageFindBar::on_key(const KeyArgs& args) {
  namespace key = hardware::key;
  const bool shift = args.modifiers & hardware::modifier::kShift;
  if (args.modifiers & (hardware::modifier::kControl | hardware::modifier::kLeftAlt | hardware::modifier::kRightAlt)) return Panel::on_key(args);
  if (args.usage == key::kEscape) return close(), true;
  if (args.usage == key::kEnter || args.usage == key::kKeypadEnter) return find_next(!shift), true;
  return Panel::on_key(args);
}

}  // namespace desktop
