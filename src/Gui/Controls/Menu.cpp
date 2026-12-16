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

#include "Gui/Controls/Menu.hpp"
#include <new>
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace gui {

namespace {
template <class T>
void destroy(allocators::IAllocator& allocator, T* object) {
  object->~T();
  allocator.deallocate(object);
}
}  // namespace

// --- Menu ----------------------------------------------------------------------

Menu::~Menu() {
  for (uint64_t i = 0; i < items_.count(); ++i) destroy(allocator_, items_[i]);
}

MenuItem* Menu::add(uint64_t index, StringView text, StringView shortcut, bool separator, Handler on_click) {
  void* memory = allocator_.allocate(sizeof(MenuItem));
  if (!memory) [[unlikely]] return nullptr;
  UiGuard lock(owner_);
  MenuItem* item = new (memory) MenuItem(allocator_, owner_);
  item->separator = separator;
  item->on_click = on_click;
  if (index > items_.count()) index = items_.count();
  if (!item->text.assign(text) || !item->shortcut.assign(shortcut) || !items_.insert(index, item)) {
    destroy(allocator_, item);
    return nullptr;
  }
  if (owner_) owner_->invalidate();
  return item;
}

MenuItem* Menu::add_item(StringView text, Handler on_click, StringView shortcut) {
  return add(items_.count(), text, shortcut, false, on_click);
}

MenuItem* Menu::add_separator() { return add(items_.count(), StringView(), StringView(), true, {}); }

MenuItem* Menu::insert_item(uint32_t index, StringView text, Handler on_click) { return add(index, text, StringView(), false, on_click); }

MenuItem* Menu::insert_separator(uint32_t index) { return add(index, StringView(), StringView(), true, {}); }

int32_t Menu::index_of(const MenuItem* item) const {
  UiGuard lock(owner_);
  for (uint64_t i = 0; i < items_.count(); ++i)
    if (items_[i] == item) return static_cast<int32_t>(i);
  return -1;
}

bool Menu::remove_item(MenuItem* item) {
  UiGuard lock(owner_);
  const int32_t index = index_of(item);
  if (index < 0 || !items_.remove_at(static_cast<uint64_t>(index))) return false;
  destroy(allocator_, item);
  if (owner_) owner_->invalidate();
  return true;
}

void Menu::assign_access_keys() {
  UiGuard lock(owner_);
  AccessKeys keys;
  for (MenuItem* item : items_.view()) item->access_index = AccessKeys::kNone;
  for (MenuItem* item : items_.view())   // the letters that were asked for first
    if (!item->separator && item->access_key) item->access_index = keys.claim(item->text.view(), item->access_key);
  for (MenuItem* item : items_.view())
    if (!item->separator && item->access_index == AccessKeys::kNone) item->access_index = keys.pick(item->text.view());
}

MenuItem* Menu::item_for_access_key(char letter) const {
  const char wanted = AccessKeys::fold_key(letter);
  if (!wanted) return nullptr;
  for (MenuItem* item : items_.view())
    if (!item->separator && item->enabled() && AccessKeys::key_of(item->text.view(), item->access_index) == wanted) return item;
  return nullptr;
}

// --- MenuPopup -----------------------------------------------------------------

namespace {
char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; }
}  // namespace

bool MenuPopup::fuzzy_match(StringView query, StringView text) {
  uint64_t q = 0;
  for (uint64_t i = 0; i < text.size() && q < query.size(); ++i)
    if (lower(text[i]) == lower(query[q])) ++q;
  return q == query.size();
}

bool MenuPopup::visible(uint32_t index) const {
  const MenuItem* it = menu_ ? menu_->item(index) : nullptr;
  if (!it) return false;
  if (query_.empty()) return true;
  return !it->separator && fuzzy_match(query_.view(), it->text.view());
}

int32_t MenuPopup::row_height(uint32_t index) const { return menu_->item(index)->separator ? kSeparatorHeight : kRowHeight; }

Size MenuPopup::default_size() const {
  int32_t text = 0, shortcut = 0, height = 4;
  for (uint32_t i = 0; menu_ && i < menu_->item_count(); ++i) {  // the size of the whole menu: it does not shrink while filtered
    const MenuItem* it = menu_->item(i);
    height += row_height(i);
    const int32_t t = Painter::text_width(it->text.view()), s = show_shortcuts_ ? Painter::text_width(it->shortcut.view()) : 0;
    if (t > text) text = t;
    if (s > shortcut) shortcut = s;
  }
  if (searchable_) height += kSearchHeight;
  // Too tall for the room it has: as much as fits, with the arrows (at least three rows, whatever the room).
  const int32_t least = 4 + 2 * kArrowHeight + 3 * kRowHeight + (searchable_ ? kSearchHeight : 0);
  if (max_height_ > 0 && height > max_height_) height = max_height_ > least ? max_height_ : least;
  int32_t width = 26 + text + (shortcut ? 24 + shortcut : 0) + 14;
  if (width < min_width_) width = min_width_;
  return {width, height};
}

int32_t MenuPopup::content_height() const {
  int32_t height = 0;
  for (uint32_t i = 0; menu_ && i < menu_->item_count(); ++i)
    if (visible(i)) height += row_height(i);
  return height;
}

bool MenuPopup::overflows() const {
  return content_height() > static_cast<int32_t>(bounds_.height) - 4 - (searchable_ ? kSearchHeight : 0);
}

int32_t MenuPopup::list_top() const { return 2 + (overflows() ? kArrowHeight : 0); }

int32_t MenuPopup::list_bottom() const {
  return static_cast<int32_t>(bounds_.height) - 2 - (searchable_ ? kSearchHeight : 0) - (overflows() ? kArrowHeight : 0);
}

void MenuPopup::scroll(int32_t rows) {
  if (!menu_) return;
  const uint32_t n = menu_->item_count();
  // The last first item: the one from which the rest of the shown items fill the band.
  uint32_t last_first = n;
  int32_t room = list_bottom() - list_top();
  while (last_first > 0) {
    if (visible(last_first - 1)) {
      const int32_t h = row_height(last_first - 1);
      if (h > room) break;
      room -= h;
    }
    --last_first;
  }
  uint32_t first = first_;
  for (; rows < 0 && first > 0; ++rows) {
    do --first;
    while (first > 0 && !visible(first));
  }
  for (; rows > 0 && first < last_first; --rows) {
    do ++first;
    while (first < last_first && !visible(first));
  }
  if (first > last_first) first = last_first;
  if (first != first_) {
    first_ = first;
    invalidate();
  }
}

void MenuPopup::scroll_into_view(int32_t index) {
  if (index < 0 || !overflows()) return;
  const uint32_t target = static_cast<uint32_t>(index);
  if (target < first_) {
    first_ = target;
    invalidate();
    return;
  }
  // Down until the item's row ends inside the band.
  while (first_ < target) {
    int32_t bottom = list_top();
    for (uint32_t i = first_; i <= target; ++i)
      if (visible(i)) bottom += row_height(i);
    if (bottom <= list_bottom()) break;
    ++first_;
    invalidate();
  }
}

void MenuPopup::on_mouse_wheel(const MouseArgs& args) {
  if (args.wheel) scroll(args.wheel > 0 ? -3 : 3);   // (up shows the items above)
}

int32_t MenuPopup::row_top(int32_t index) const {
  int32_t y = list_top();
  for (int32_t i = static_cast<int32_t>(first_); i < index; ++i)
    if (visible(static_cast<uint32_t>(i))) y += row_height(static_cast<uint32_t>(i));
  return y;
}

int32_t MenuPopup::item_at(int32_t y) const {
  if (!menu_) return -1;
  int32_t top = list_top();
  const int32_t bottom = list_bottom();
  for (uint32_t i = first_; i < menu_->item_count(); ++i) {
    if (!visible(i)) continue;
    const int32_t h = row_height(i);
    if (top + h > bottom) break;   // (not shown: scrolled out below)
    if (y >= top && y < top + h) return static_cast<int32_t>(i);
    top += h;
  }
  return -1;
}

void MenuPopup::paint(Painter& painter) {
  if (!menu_) return;
  const Theme& t = painter.theme();
  const Rect2D all{0, 0, bounds_.width, bounds_.height};
  painter.fill(all, t.face);
  painter.bevel(all, false);
  const int32_t bottom = list_bottom();
  if (overflows()) {   // the arrow strips: a triangle pointing up and one pointing down, grey where there is nothing more that way
    const int32_t cx = static_cast<int32_t>(bounds_.width) / 2;
    const bool more_above = first_ > 0;
    bool more_below = false;
    int32_t y = list_top();
    for (uint32_t i = first_; i < menu_->item_count(); ++i) {
      if (!visible(i)) continue;
      y += row_height(i);
      if (y > bottom) {
        more_below = true;
        break;
      }
    }
    for (int32_t r = 0; r < 4; ++r) {
      painter.line(cx - r, 2 + 5 + r, cx + r, 2 + 5 + r, more_above ? t.text : t.disabled_text);
      painter.line(cx - r, bottom + kArrowHeight - 5 - r, cx + r, bottom + kArrowHeight - 5 - r, more_below ? t.text : t.disabled_text);
    }
  }
  for (uint32_t i = first_; i < menu_->item_count(); ++i) {
    if (!visible(i)) continue;
    const MenuItem* it = menu_->item(i);
    const int32_t top = row_top(static_cast<int32_t>(i)), w = static_cast<int32_t>(bounds_.width);
    if (top + row_height(i) > bottom) break;   // (the rest is scrolled out below)
    if (it->separator) {
      painter.line(4, top + kSeparatorHeight / 2 - 1, w - 5, top + kSeparatorHeight / 2 - 1, t.shadow);
      painter.line(4, top + kSeparatorHeight / 2, w - 5, top + kSeparatorHeight / 2, t.highlight);
      continue;
    }
    const bool hot = static_cast<int32_t>(i) == highlighted_ && it->enabled();
    if (hot) painter.fill({3, top, bounds_.width - 6, static_cast<uint32_t>(kRowHeight)}, t.selection);
    const uint32_t color = !it->enabled() ? t.disabled_text : hot ? t.selection_text : t.text;
    const int32_t ty = top + (kRowHeight - Painter::kGlyphHeight) / 2;
    if (it->checked() && it->radio) {  // a bullet: the chosen one of a set
      painter.fill({10, top + 7, 4, 6}, color);
      painter.fill({9, top + 8, 6, 4}, color);
    } else if (it->checked()) {  // a check mark
      painter.line(8, top + 9, 10, top + 11, color);
      painter.line(10, top + 11, 15, top + 5, color);
      painter.line(8, top + 10, 10, top + 12, color);
      painter.line(10, top + 12, 15, top + 6, color);
    }
    painter.text(22, ty, it->text.view(), color);
    if (!searchable_) painter.underline(22, ty, it->text.view(), it->access_index, color);
    if (show_shortcuts_ && !it->shortcut.empty()) painter.text(w - 10 - Painter::text_width(it->shortcut.view()), ty, it->shortcut.view(), color);
  }
  if (searchable_) {
    const int32_t w = static_cast<int32_t>(bounds_.width), top = static_cast<int32_t>(bounds_.height) - kSearchHeight;
    const Rect2D box{4, top + 2, static_cast<uint32_t>(w - 8), static_cast<uint32_t>(kSearchHeight - 6)};
    painter.fill(box, t.field);
    painter.bevel(box, true);
    const int32_t ty = box.y + (static_cast<int32_t>(box.height) - Painter::kGlyphHeight) / 2;
    if (query_.empty()) {
      painter.text(box.x + 4, ty, StringView("Type to search"), t.disabled_text);
      if (caret_visible()) painter.line(box.x + 3, ty, box.x + 3, ty + Painter::kGlyphHeight - 1, t.text);  // the caret
    } else {
      const int32_t room = (static_cast<int32_t>(box.width) - 10) / Painter::kGlyphWidth;  // keeps the end of long text in view
      const StringView q = query_.view();
      const StringView shown = static_cast<int32_t>(q.size()) > room && room > 0 ? q.substr(q.size() - static_cast<uint64_t>(room)) : q;
      painter.text(box.x + 4, ty, shown, t.text);
      const int32_t cx = box.x + 4 + Painter::text_width(shown);
      if (caret_visible()) painter.line(cx, ty, cx, ty + Painter::kGlyphHeight - 1, t.text);
    }
  }
}

void MenuPopup::on_mouse_move(const MouseArgs& args) {
  armed_ = true;
  const int32_t i = item_at(args.y);
  const bool inside = contains({0, 0, bounds_.width, bounds_.height}, args.x, args.y);
  const int32_t now = inside && i >= 0 && !menu_->item(static_cast<uint32_t>(i))->separator ? i : -1;
  if (inside && now != highlighted_) {
    highlighted_ = now;
    invalidate();
  }
}

void MenuPopup::run(int32_t index) {
  if (index < 0) return;
  MenuItem* it = menu_->item(static_cast<uint32_t>(index));
  if (it && it->enabled() && !it->separator) host_.activate(it);
}

void MenuPopup::on_mouse_up(const MouseArgs& args) {
  if (overflows() && args.x >= 0 && args.x < static_cast<int32_t>(bounds_.width)) {   // a click on an arrow scrolls by a row
    if (args.y >= 2 && args.y < list_top()) return scroll(-1);
    const int32_t bottom = list_bottom();
    if (args.y >= bottom && args.y < bottom + kArrowHeight) return scroll(1);
  }
  if (armed_) run(item_at(args.y));
}

void MenuPopup::step(int32_t direction, int32_t from) {
  const int32_t n = static_cast<int32_t>(menu_->item_count());
  if (n == 0) return;
  int32_t i = from;
  for (int32_t tries = 0; tries < n; ++tries) {
    i = (i + direction + n) % n;
    const MenuItem* it = menu_->item(static_cast<uint32_t>(i));
    if (visible(static_cast<uint32_t>(i)) && !it->separator && it->enabled()) {
      highlighted_ = i;
      scroll_into_view(i);
      invalidate();
      return;
    }
  }
}

void MenuPopup::edit_query(bool erase, char c) {
  if (erase) {
    if (query_.empty()) return;
    query_.truncate(query_.size() - 1);
  } else if (!query_.push_back(c)) {
    return;
  }
  highlighted_ = -1;
  first_ = 0;   // (the matches from the top)
  step(1, -1);  // the first match is the one Enter runs
  invalidate();
}

bool MenuPopup::on_key(const KeyArgs& args) {
  using namespace hardware;
  if (searchable_) {
    const bool printable = args.character >= 0x20 && args.character < 0x7F && !(args.modifiers & (modifier::kControl | modifier::kLeftAlt | modifier::kRightAlt));
    if (args.usage == key::kBackspace) {
      edit_query(true, 0);
      return true;
    }
    if (printable && (args.usage != key::kSpace || !query_.empty())) {  // a first space still runs the highlighted item
      edit_query(false, args.character);
      return true;
    }
    if (args.usage == key::kEnter && highlighted_ < 0 && !query_.empty()) step(1, -1);
  }
  switch (args.usage) {
    case key::kDown:
      step(1, highlighted_);
      break;
    case key::kUp:
      step(-1, highlighted_ < 0 ? 0 : highlighted_);
      break;
    case key::kLeft:
      host_.switch_menu(-1);
      break;
    case key::kRight:
      host_.switch_menu(1);
      break;
    case key::kEnter:
    case key::kSpace:
      run(highlighted_);
      break;
    case key::kEscape:
      host_.close_menu();
      break;
    default:
      // the access key of an item runs it
      if (!searchable_ && menu_ && !(args.modifiers & modifier::kControl) && args.usage >= key::kA && args.usage < key::kA + 26) {
        if (MenuItem* item = menu_->item_for_access_key(static_cast<char>('a' + (args.usage - key::kA)))) host_.activate(item);
      } else if (!searchable_ && menu_ && !(args.modifiers & modifier::kControl) && args.usage >= key::k1 && args.usage <= key::k1 + 9) {
        // a digit (the numbered items of a list of recent things); the top row's 1..9 then 0
        const char digit = args.usage == key::k1 + 9 ? '0' : static_cast<char>('1' + (args.usage - key::k1));
        if (MenuItem* item = menu_->item_for_access_key(digit)) host_.activate(item);
      }
      break;
  }
  return true;
}

// --- MenuBar -------------------------------------------------------------------

MenuBar::~MenuBar() {
  for (uint64_t i = 0; i < menus_.count(); ++i) destroy(allocator(), menus_[i]);
}

Menu* MenuBar::add_menu(StringView title) {
  void* memory = allocator().allocate(sizeof(Menu));
  if (!memory) [[unlikely]] return nullptr;
  UiGuard lock(this);
  Menu* m = new (memory) Menu(allocator(), this);
  if (!m->title_.assign(title) || !menus_.push_back(m)) [[unlikely]] {
    destroy(allocator(), m);
    return nullptr;
  }
  invalidate();
  return m;
}

MenuItem* MenuBar::find_item(StringView menu_title, StringView item_text) const {
  for (uint32_t m = 0; m < menus_.count(); ++m) {
    if (!menus_[m]->title().equals(menu_title)) continue;
    for (uint32_t i = 0; i < menus_[m]->item_count(); ++i)
      if (menus_[m]->item(i)->text.view().equals(item_text)) return menus_[m]->item(i);
  }
  return nullptr;
}

int32_t MenuBar::title_width(int32_t index) const {
  return Painter::text_width(menus_[static_cast<uint64_t>(index)]->title()) + 2 * kTitlePad;
}

int32_t MenuBar::title_x(int32_t index) const {
  int32_t x = 2;
  for (int32_t i = 0; i < index; ++i) x += title_width(i);
  return x;
}

int32_t MenuBar::title_at(int32_t x) const {
  for (int32_t i = 0; i < static_cast<int32_t>(menus_.count()); ++i)
    if (x >= title_x(i) && x < title_x(i) + title_width(i)) return i;
  return -1;
}

void MenuBar::paint(Painter& painter) {
  const Theme& t = painter.theme();
  painter.fill({0, 0, bounds_.width, bounds_.height}, t.face);
  painter.line(0, static_cast<int32_t>(bounds_.height) - 1, static_cast<int32_t>(bounds_.width) - 1,
               static_cast<int32_t>(bounds_.height) - 1, t.shadow);
  for (int32_t i = 0; i < static_cast<int32_t>(menus_.count()); ++i) {
    const Rect2D r{title_x(i), 1, static_cast<uint32_t>(title_width(i)), bounds_.height - 3};
    const bool lit = i == open_;
    if (lit) painter.fill(r, t.selection);
    else if (i == hot_ && open_ < 0) painter.bevel(r, false);
    painter.text_centered(r, menus_[static_cast<uint64_t>(i)]->title(), lit ? t.selection_text : t.text, menus_[static_cast<uint64_t>(i)]->title_access_index_);
  }
}

void MenuBar::open_menu(int32_t index) {
  UiGuard lock(this);
  Window* w = window();
  if (!w || index < 0 || index >= static_cast<int32_t>(menus_.count()) || index == open_) return;
  if (opening_) opening_(*this);   // (the program brings its items up to date)
  popup_.show(menus_[static_cast<uint64_t>(index)]);
  const Point o = window_origin();
  if (w->open_popup(&popup_, this, o.x + title_x(index), o.y + static_cast<int32_t>(bounds_.height) - 1))
    open_ = index;  // after open_popup: it closes the previous popup, which resets open_
  invalidate();
}

void MenuBar::close_menu() {
  UiGuard lock(this);
  if (open_ >= 0 && window()) window()->close_popup();
  open_ = -1;
  invalidate();
}

void MenuBar::switch_menu(int32_t direction) {
  const int32_t n = static_cast<int32_t>(menus_.count());
  if (n == 0 || open_ < 0) return;
  open_menu((open_ + direction + n) % n);
  popup_.highlight_first();
}

void MenuBar::access_activate(uint32_t label) {
  UiGuard lock(this);
  if (label >= menus_.count()) return;
  open_menu(static_cast<int32_t>(label));
  if (open_ == static_cast<int32_t>(label)) popup_.highlight_first();
}

bool MenuBar::enter_menu() {
  UiGuard lock(this);
  if (menus_.count() == 0 || !window() || !effectively_enabled()) return false;
  access_activate(0);
  return open_ == 0;
}

void MenuBar::activate(MenuItem* item) {
  const Handler handler = item->on_click;
  close_menu();
  fire(handler);
}

void MenuBar::on_mouse_move(const MouseArgs& args) {
  const int32_t i = title_at(args.x);
  if (i != hot_) {
    hot_ = i;
    invalidate();
  }
  if (open_ >= 0 && i >= 0 && i != open_) open_menu(i);  // sliding across the bar while a menu is open
}

void MenuBar::on_mouse_down(const MouseArgs& args) {
  if (args.button != MouseButton::Left) return;
  const int32_t i = title_at(args.x);
  if (i >= 0) open_menu(i);
}

void MenuPopup::describe(ControlDescription* out) const {
  out->is("menu");
  if (!menu_) return;
  String after(allocator());
  const int32_t bottom = list_bottom();
  for (uint32_t i = 0; i < menu_->item_count() && out->wants_more(); ++i) {
    const MenuItem* it = menu_->item(i);
    if (it->separator || !visible(i)) continue;
    after.clear();
    if (show_shortcuts_ && !it->shortcut.empty()) (void)(after.append(" (") && after.append(it->shortcut) && after.append(")"));
    const int32_t y = i >= first_ ? row_top(static_cast<int32_t>(i)) : -1;
    const bool shown = y >= 0 && y + kRowHeight <= bottom;
    ControlDescription::Part* p = out->add(it->text, shown ? Rect2D{1, y, bounds_.width > 2 ? bounds_.width - 2 : 0, static_cast<uint32_t>(kRowHeight)} : Rect2D{}, i, after);
    if (!p) continue;
    p->enabled = it->enabled();
    if (it->checked()) p->mark = ControlDescription::Mark::On;
  }
}

void MenuBar::describe(ControlDescription* out) const {
  out->is("menu bar");
  String after(allocator());
  for (uint32_t m = 0; m < menus_.count() && out->wants_more(); ++m) {
    const Menu& menu = *menus_[m];
    const int32_t index = static_cast<int32_t>(m), opener = static_cast<int32_t>(out->parts.count());
    if (ControlDescription::Part* p = out->add(menu.title(), {title_x(index), 0, static_cast<uint32_t>(title_width(index)), bounds_.height}, m)) p->opens = index == open_ ? ControlDescription::Opens::Open : ControlDescription::Opens::Closed;
    for (uint32_t i = 0; i < menu.item_count(); ++i) {
      const MenuItem* it = menu.item(i);
      if (it->separator) continue;
      after.clear();
      if (!it->shortcut.empty()) (void)(after.append(" (") && after.append(it->shortcut) && after.append(")"));
      ControlDescription::Part* p = out->add(it->text, {}, m, after, menu.title());
      if (!p) continue;
      p->from = opener;
      p->enabled = it->enabled();
      if (it->checked()) p->mark = ControlDescription::Mark::On;
    }
  }
}

}  // namespace gui
