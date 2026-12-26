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

#include "Gui/AccessKey.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Window.hpp"
#include "Gui/Windows/TabFrame.hpp"
#include "Gui/Windows/WindowManager.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace gui {

namespace {
constexpr int32_t kCorner = 18;  // how far along an edge a corner grip reaches
constexpr uint64_t kDoubleClickUs = 500000;   // the system double click time
constexpr int32_t kDoubleClickReach = 4;      // pixels a double click may move
}

Frame* Frame::host() const { return host_; }
Frame* Frame::outer() const { return host_ ? host_ : holder_; }
Frame::State Frame::state() const { return outer() ? outer()->state() : state_; }
Rect2D Frame::normal_bounds() const {
  if (outer()) return outer()->normal_bounds();
  const Frame* f = this;
  const bool away = f->state_ == State::Maximized || (f->state_ == State::Minimized && f->before_minimize_ == State::Maximized) || f->docked_ != Dock::None;
  return away ? f->restore_bounds_ : f->bounds();
}
Frame::State Frame::state_before_minimize() const { return outer() ? outer()->state_before_minimize() : before_minimize_; }
bool Frame::active() const { return holder_ ? holder_->active() : host_ ? host_->active_ && host_->selected() == this : active_; }
void Frame::host_changed_title() { host_->tab_title_changed(this); }

void Frame::set_manager(WindowManager* manager) {
  __atomic_store_n(&manager_, manager, __ATOMIC_RELEASE);
  for (Frame* part : parts_.view()) part->set_manager(manager);
  manager_changed();
}

bool Frame::embed(Frame* part, Control* place) {
  UiGuard lock(this);
  for (const Frame* f = this; f; f = f->outer())
    if (f == part) return false;
  if (!part || part->outer() || part->manager_ || !parts_.push_back(part)) return false;
  if (!(place ? place : this)->add(part)) {
    parts_.remove_at(parts_.count() - 1);
    return false;
  }
  part->holder_ = this;
  part->set_manager(manager_);
  return true;
}

bool Frame::release(Frame* part) {
  UiGuard lock(this);
  for (uint64_t i = 0; i < parts_.count(); ++i)
    if (parts_[i] == part) {
      parts_.remove_at(i);
      if (part->parent()) part->parent()->remove(part);
      part->holder_ = nullptr;
      part->set_manager(nullptr);
      return true;
    }
  return false;
}

void Frame::run_closed_handler(Window* window) {
  const Handler closed = closed_;
  if (!closed) return;
  if (window) window->dispatch(closed, *this);
  else closed(*this);
}

void Frame::set_layer(Layer layer) {
  UiGuard lock(this);
  if (layer == layer_) return;
  layer_ = layer;
  if (WindowManager* m = manager_) {
    m->sort_layers();
    if (reserve_edge_ != Edge::None && reserve_size_ > 0) m->reserves_changed();
  }
}

void Frame::set_reserve(Edge edge, uint32_t size) {
  UiGuard lock(this);
  if (size == 0) edge = Edge::None;
  if (edge == Edge::None) size = 0;
  if (edge == reserve_edge_ && size == reserve_size_) return;
  reserve_edge_ = edge;
  reserve_size_ = size;
  if (WindowManager* m = manager_) m->reserves_changed();
}

bool Frame::fullscreen() const { return outer() ? outer()->fullscreen() : fullscreen_; }

void Frame::set_fullscreen(bool on) {
  UiGuard lock(this);
  if (host_) {
    host_->set_fullscreen(on);
    return;
  }
  if (holder_) return;
  if (on == fullscreen_) return;
  fullscreen_ = on;
  if (on) {
    fullscreen_maximized_ = state_ == State::Normal && manager_ != nullptr;
    if (fullscreen_maximized_) maximize();
  } else if (fullscreen_maximized_) {
    fullscreen_maximized_ = false;
    if (state_ == State::Maximized) restore();
  }
  layout();
  invalidate();
}

void Frame::minimize() {
  UiGuard lock(this);
  if (Frame* window = outer()) window->minimize();
  else if (manager_) manager_->minimize(this);
}
void Frame::maximize() {
  UiGuard lock(this);
  if (Frame* window = outer()) window->maximize();
  else if (manager_) manager_->maximize(this);
}
void Frame::set_icon(ArrayView<const uint32_t> argb, uint32_t width, uint32_t height) {
  UiGuard lock(this);
  icon_.clear();
  invalidate();
  if (width == 0 || height == 0 || argb.size() < uint64_t{width} * height) return;
  for (uint32_t y = 0; y < kIconSize; ++y)      // (nearest pixel: icons come in 16, 32, 48 ... squares)
    for (uint32_t x = 0; x < kIconSize; ++x)
      if (!icon_.push_back(argb[uint64_t{y * height / kIconSize} * width + x * width / kIconSize])) { icon_.clear(); return; }
}

bool Frame::icon(graphics::Surface* out) const {
  if (!has_icon()) return false;
  out->pixels = icon_.view();
  out->width = out->pitch = out->height = kIconSize;
  return true;
}

void Frame::restore() {
  UiGuard lock(this);
  if (Frame* window = outer()) window->restore();
  else if (manager_) manager_->restore(this);
}
void Frame::close() {
  UiGuard lock(this);
  if (holder_) return;
  if (host_) {   // (a tab is asked like a window: a document with unsaved changes keeps its tab until the question is answered)
    if (close_requested()) host_->close_tab(this);
  } else if (manager_ && close_requested()) {
    manager_->close_window(this);
  }
}
void Frame::dock(Dock edge) {
  UiGuard lock(this);
  if (Frame* window = outer()) window->dock(edge);
  else if (manager_) manager_->dock(this, edge);
}
void Frame::tile() {
  UiGuard lock(this);
  if (Frame* window = outer()) window->tile();
  else if (manager_) manager_->tile(this);
}
void Frame::activate() {
  UiGuard lock(this);
  if (host_) {
    host_->select_tab(this);
    host_->activate();
  } else if (holder_) {
    holder_->activate();
  } else if (manager_) {
    manager_->activate(this);
  }
}

Rect2D Frame::client_rect() const {
  if (outer()) {   // a tab or a part: the whole area, inside the padding
    const int32_t pw = static_cast<int32_t>(bounds_.width) - padding().left - padding().right, ph = static_cast<int32_t>(bounds_.height) - padding().top - padding().bottom;
    return {padding().left, padding().top, static_cast<uint32_t>(pw > 0 ? pw : 0), static_cast<uint32_t>(ph > 0 ? ph : 0)};
  }
  if (fullscreen_ || !decorated_) {   // nothing but the surface
    const int32_t fw = static_cast<int32_t>(bounds_.width) - padding().left - padding().right, fh = static_cast<int32_t>(bounds_.height) - padding().top - padding().bottom;
    return {padding().left, padding().top, static_cast<uint32_t>(fw > 0 ? fw : 0), static_cast<uint32_t>(fh > 0 ? fh : 0)};
  }
  const int32_t top = kBorder + kTitleHeight + 1;
  const int32_t w = static_cast<int32_t>(bounds_.width) - 2 * kBorder, h = static_cast<int32_t>(bounds_.height) - top - kBorder;
  return {kBorder + padding().left, top + padding().top,
          static_cast<uint32_t>(w - padding().left - padding().right > 0 ? w - padding().left - padding().right : 0),
          static_cast<uint32_t>(h - padding().top - padding().bottom > 0 ? h - padding().top - padding().bottom : 0)};
}

Rect2D Frame::button_rect(Part button) const {
  const int32_t y = kBorder + (kTitleHeight - kButtonHeight) / 2;
  const int32_t close_x = static_cast<int32_t>(bounds_.width) - kBorder - 2 - kButtonWidth;
  const int32_t max_x = close_x - 2 - kButtonWidth;
  const int32_t min_x = max_x - kButtonWidth;
  int32_t x = button == Part::Close ? close_x : button == Part::Maximize ? max_x : min_x;
  if (is_dock_part(button)) {   // left of Minimize, with a gap: Left, Right, Top, Bottom
    const int32_t index = static_cast<int32_t>(button) - static_cast<int32_t>(Part::DockLeft);   // 0..3
    x = min_x - 6 - (4 - index) * kButtonWidth;
  } else if (button == Part::Tile) {   // and left of those
    x = min_x - 6 - 5 * kButtonWidth - 4;
  }
  return {x, y, static_cast<uint32_t>(kButtonWidth), static_cast<uint32_t>(kButtonHeight)};
}

bool Frame::dock_buttons_shown() const {
  return dock_enabled() && button_rect(Part::Tile).x >= kBorder + 2;
}

Rect2D Frame::fit_into(const Rect2D& cell) const {
  if (resizable_) return cell;
  const Rect2D b = bounds_;
  const int32_t x = b.width < cell.width ? cell.x + static_cast<int32_t>((cell.width - b.width) / 2) : cell.x;
  const int32_t y = b.height < cell.height ? cell.y + static_cast<int32_t>((cell.height - b.height) / 2) : cell.y;
  return {x, y, b.width, b.height};
}

bool Frame::button_enabled(Part button) const {
  if (!enabled()) return false;
  if (is_dock_part(button) || button == Part::Tile) return dock_enabled();
  return button == Part::Minimize ? can_minimize_ : button == Part::Maximize ? can_maximize_ : can_close_;
}

Frame::Part Frame::part_at(int32_t x, int32_t y) const {
  const int32_t w = static_cast<int32_t>(bounds_.width), h = static_cast<int32_t>(bounds_.height);
  if (x < 0 || y < 0 || x >= w || y >= h) return Part::None;
  if (outer() || fullscreen_ || !decorated_) return Part::Client;
  static const Part kButtons[8] = {Part::Close, Part::Maximize, Part::Minimize, Part::DockLeft, Part::DockRight, Part::DockTop, Part::DockBottom, Part::Tile};
  for (Part b : kButtons) {
    if ((is_dock_part(b) || b == Part::Tile) && !dock_buttons_shown()) continue;
    if (contains(button_rect(b), x, y)) return b;
  }
  if (resizable_ && state_ == State::Normal) {
    const bool left = x < kBorder, right = x >= w - kBorder, top = y < kBorder, bottom = y >= h - kBorder;
    const bool near_left = x < kCorner, near_right = x >= w - kCorner, near_top = y < kCorner, near_bottom = y >= h - kCorner;
    if ((left && near_top) || (top && near_left)) return Part::TopLeft;
    if ((right && near_top) || (top && near_right)) return Part::TopRight;
    if ((left && near_bottom) || (bottom && near_left)) return Part::BottomLeft;
    if ((right && near_bottom) || (bottom && near_right)) return Part::BottomRight;
    if (left) return Part::Left;
    if (right) return Part::Right;
    if (top) return Part::Top;
    if (bottom) return Part::Bottom;
  }
  if (contains({kBorder, kBorder, bounds_.width - 2 * kBorder, static_cast<uint32_t>(kTitleHeight)}, x, y)) return Part::TitleBar;
  return Part::Client;
}

CursorShape Frame::cursor_shape(int32_t x, int32_t y) const {
  switch (dragging_ != Part::None ? dragging_ : part_at(x, y)) {
    case Part::Left:
    case Part::Right: return CursorShape::ResizeHorizontal;
    case Part::Top:
    case Part::Bottom: return CursorShape::ResizeVertical;
    case Part::TopLeft:
    case Part::BottomRight: return CursorShape::ResizeDiagonalDown;
    case Part::TopRight:
    case Part::BottomLeft: return CursorShape::ResizeDiagonalUp;
    default: return CursorShape::Arrow;
  }
}

void Frame::draw_button(Painter& painter, Part button) {
  const Theme& t = painter.theme();
  const Rect2D r = button_rect(button);
  const bool on = button_enabled(button);
  const bool down = (pressed_ == button && pressed_inside_) || (is_dock_part(button) && dock_of(button) == docked_) || (button == Part::Tile && docked_ == Dock::Tile);
  const int32_t o = down ? 1 : 0;
  const uint32_t ink = on ? t.text : t.shadow;
  painter.fill(r, t.face);
  painter.bevel(r, down);
  const int32_t x = r.x + o, y = r.y + o;
  switch (button) {
    case Part::Minimize:
      painter.fill({x + 4, y + 9, 8, 2}, ink);   // (8 wide, like the other glyphs: centred in the 16-pixel button)
      break;
    case Part::Maximize:
      if (state_ == State::Maximized) {  // the restore glyph: two overlapping boxes
        painter.outline({x + 6, y + 3, 6, 5}, ink);
        painter.outline({x + 3, y + 5, 6, 5}, ink);
      } else {
        painter.outline({x + 3, y + 3, 10, 8}, ink);
      }
      break;
    case Part::DockLeft:   // a window with the docked half filled
    case Part::DockRight:
    case Part::DockTop:
    case Part::DockBottom: {
      painter.outline({x + 3, y + 3, 10, 8}, ink);
      if (button == Part::DockLeft) painter.fill({x + 4, y + 4, 4, 6}, ink);
      else if (button == Part::DockRight) painter.fill({x + 8, y + 4, 4, 6}, ink);
      else if (button == Part::DockTop) painter.fill({x + 4, y + 4, 8, 3}, ink);
      else painter.fill({x + 4, y + 7, 8, 3}, ink);
      break;
    }
    case Part::Tile: {   // a window cut in four
      painter.outline({x + 3, y + 3, 10, 8}, ink);
      painter.fill({x + 4, y + 4, 3, 2}, ink);
      painter.fill({x + 9, y + 4, 3, 2}, ink);
      painter.fill({x + 4, y + 8, 3, 2}, ink);
      painter.fill({x + 9, y + 8, 3, 2}, ink);
      break;
    }
    default:  // close: a bold X, 8 x 8 pixels in the middle of the button; each stroke is a row of 2 x 2 blocks, so both strokes are alike and the X is symmetric
      for (int32_t i = 0; i < 7; ++i) {
        painter.fill({x + 4 + i, y + 3 + i, 2, 2}, ink);
        painter.fill({x + 10 - i, y + 3 + i, 2, 2}, ink);
      }
      break;
  }
}

namespace {

// One pass over the labels of a frame: `explicit_pass` serves the labels that ask for a letter, the other pass the rest.
void assign_labels(Control& control, AccessKeys& keys, bool explicit_pass) {
  if (!control.visible()) return;
  const uint32_t labels = control.access_label_count();
  for (uint32_t i = 0; i < labels; ++i) {
    const char wanted = control.access_key_wanted(i);
    if (explicit_pass) control.set_access_index(i, wanted ? keys.claim(control.access_label(i), wanted) : AccessKeys::kNone);
    else if (control.access_index(i) == AccessKeys::kNone) control.set_access_index(i, keys.pick(control.access_label(i)));
  }
  for (uint32_t i = 0; i < control.child_count(); ++i) assign_labels(*control.child(i), keys, explicit_pass);
}

// Activates the label with the access key `letter`; false if there is none that is visible and enabled.
bool activate_label(Control& control, char letter) {
  if (!control.visible() || !control.enabled()) return false;
  const uint32_t labels = control.access_label_count();
  for (uint32_t i = 0; i < labels; ++i) {
    if (AccessKeys::key_of(control.access_label(i), control.access_index(i)) != letter) continue;
    control.access_activate(i);
    return true;
  }
  for (uint32_t i = 0; i < control.child_count(); ++i)
    if (activate_label(*control.child(i), letter)) return true;
  return false;
}

bool enter_first_menu(Control& control) {
  if (!control.visible() || !control.enabled()) return false;
  if (control.enter_menu()) return true;
  for (uint32_t i = 0; i < control.child_count(); ++i)
    if (enter_first_menu(*control.child(i))) return true;
  return false;
}

}  // namespace

void Frame::assign_access_keys() {
  UiGuard lock(this);
  AccessKeys keys;
  for (uint32_t i = 0; i < child_count(); ++i) assign_labels(*child(i), keys, true);
  for (uint32_t i = 0; i < child_count(); ++i) assign_labels(*child(i), keys, false);
}

bool Frame::on_access_key(char letter) {
  if (outer()) return false;   // the window that holds the tab or part looks, with all of its labels
  UiGuard lock(this);
  assign_access_keys();
  for (uint32_t i = 0; i < child_count(); ++i)
    if (activate_label(*child(i), letter)) return true;
  return false;
}

void Frame::paint(Painter& painter) {
  const Theme& t = painter.theme();
  if (!outer()) assign_access_keys();   // (the children are painted after this, with the letters they have now)
  if (outer() || fullscreen_ || !decorated_) {   // a tab (or a window in fullscreen, or an undecorated one) has only its surface
    if (!opaque_client_) painter.fill({0, 0, bounds_.width, bounds_.height}, t.face);
    return;
  }
  const Rect2D all{0, 0, bounds_.width, bounds_.height};
  if (!opaque_client_) {
    painter.fill(all, t.face);
  } else {   // the frame around the client area only
    const Rect2D c = client_rect();
    const uint32_t right = static_cast<uint32_t>(c.x) + c.width, bottom = static_cast<uint32_t>(c.y) + c.height;
    painter.fill({0, 0, bounds_.width, static_cast<uint32_t>(c.y)}, t.face);
    painter.fill({0, c.y, static_cast<uint32_t>(c.x), c.height}, t.face);
    if (bounds_.width > right) painter.fill({static_cast<int32_t>(right), c.y, bounds_.width - right, c.height}, t.face);
    if (bounds_.height > bottom) painter.fill({0, static_cast<int32_t>(bottom), bounds_.width, bounds_.height - bottom}, t.face);
  }
  painter.bevel(all, false);
  const Rect2D bar{kBorder, kBorder, bounds_.width - 2 * kBorder, static_cast<uint32_t>(kTitleHeight)};
  const bool lit = active_ && enabled();
  painter.fill(bar, lit ? t.title : t.inactive_title);
  const bool dock_buttons = dock_buttons_shown();
  const int32_t text_right = button_rect(dock_buttons ? Part::Tile : Part::Minimize).x - 2;
  painter.push_frame({bar.x, bar.y, static_cast<uint32_t>(text_right > bar.x ? text_right - bar.x : 0), bar.height});
  int32_t text_x = 4;
  graphics::Surface picture;
  if (icon(&picture)) {
    painter.image(picture, {0, 0, kIconSize, kIconSize}, 2, (kTitleHeight - static_cast<int32_t>(kIconSize)) / 2);
    text_x += static_cast<int32_t>(kIconSize);
  }
  painter.text(text_x, (kTitleHeight - Painter::kGlyphHeight) / 2, title_.view(), lit ? t.title_text : t.inactive_title_text);
  painter.pop_frame();
  if (dock_buttons) {
    draw_button(painter, Part::Tile);
    draw_button(painter, Part::DockLeft);
    draw_button(painter, Part::DockRight);
    draw_button(painter, Part::DockTop);
    draw_button(painter, Part::DockBottom);
  }
  draw_button(painter, Part::Minimize);
  draw_button(painter, Part::Maximize);
  draw_button(painter, Part::Close);
}

Frame::~Frame() = default;

bool Frame::show_window_menu(int32_t x, int32_t y, bool from_keyboard) {
  UiGuard lock(this);
  Window* w = window();
  if (!w || outer()) return false;
  if (!window_menu_) {
    window_menu_ = UniquePointer<ContextMenu>::make(allocator(), allocator());
    if (!window_menu_) return false;
    restore_item_ = window_menu_->add_item("Restore", {&Frame::menu_restore, this});
    minimize_item_ = window_menu_->add_item("Minimize", {&Frame::menu_minimize, this});
    maximize_item_ = window_menu_->add_item("Maximize", {&Frame::menu_maximize, this});
    window_menu_->add_separator();
    close_item_ = window_menu_->add_item("Close", {&Frame::menu_close, this}, "Alt+F4");
    window_menu_->on_opening(Handler::immediate(&Frame::menu_opening, this));
  }
  const Point o = window_origin();
  return window_menu_->show(*w, o.x + x, o.y + y, from_keyboard);
}

void Frame::menu_opening(void* self, Control&) {
  auto* f = static_cast<Frame*>(self);
  const State s = f->state();
  f->restore_item_->set_enabled(s != State::Normal);
  f->minimize_item_->set_enabled(f->can_minimize_ && s != State::Minimized);
  f->maximize_item_->set_enabled(f->can_maximize_ && s != State::Maximized);
  f->close_item_->set_enabled(f->can_close_);
}
void Frame::menu_restore(void* self, Control&) {
  auto* f = static_cast<Frame*>(self);
  f->restore();
  f->activate();
}
void Frame::menu_minimize(void* self, Control&) { static_cast<Frame*>(self)->minimize(); }
void Frame::menu_maximize(void* self, Control&) {
  auto* f = static_cast<Frame*>(self);
  f->maximize();
  f->activate();
}
void Frame::menu_close(void* self, Control&) { static_cast<Frame*>(self)->close(); }

void Frame::on_mouse_down(const MouseArgs& args) {
  if (args.button == MouseButton::Right) {      // the title bar's right click: the window menu where it was clicked
    if (decorated_ && !fullscreen_ && part_at(args.x, args.y) == Part::TitleBar) show_window_menu(args.x, args.y);
    return;
  }
  if (args.button != MouseButton::Left) return;
  const Part part = part_at(args.x, args.y);
  const Point o = window_origin();
  grab_x_ = o.x + args.x;
  grab_y_ = o.y + args.y;
  grab_bounds_ = bounds_;
  if (part == Part::Minimize || part == Part::Maximize || part == Part::Close || is_dock_part(part) || part == Part::Tile) {
    title_click_valid_ = false;
    if (button_enabled(part)) {
      pressed_ = part;
      pressed_inside_ = true;
    }
  } else if (part == Part::TitleBar) {
    const uint64_t now = window() ? window()->now_us() : 0;
    const bool again = now != 0 && title_click_valid_ && now - last_title_click_us_ <= kDoubleClickUs &&
                       grab_x_ - last_title_click_x_ <= kDoubleClickReach && last_title_click_x_ - grab_x_ <= kDoubleClickReach &&
                       grab_y_ - last_title_click_y_ <= kDoubleClickReach && last_title_click_y_ - grab_y_ <= kDoubleClickReach;
    last_title_click_us_ = now;
    last_title_click_x_ = grab_x_;
    last_title_click_y_ = grab_y_;
    title_click_valid_ = now != 0 && can_maximize_;
    if (again && can_maximize_) {      // a double click on the title bar maximizes, or restores a maximized window
      title_click_valid_ = false;
      dragging_ = Part::None;
      maximize();
      invalidate();
      return;
    }
    if (state_ == State::Normal) dragging_ = Part::TitleBar;
  } else {
    title_click_valid_ = false;
    if (part != Part::Client && part != Part::None) dragging_ = part;
  }
  invalidate();
}

void Frame::on_mouse_move(const MouseArgs& args) {
  if (pressed_ != Part::None) {
    const bool inside = part_at(args.x, args.y) == pressed_;
    if (inside != pressed_inside_) {
      pressed_inside_ = inside;
      invalidate();
    }
    return;
  }
  if (dragging_ == Part::None) return;
  docked_ = Dock::None;   // moving or resizing frees a docked window
  const Point o = window_origin();
  const int32_t dx = o.x + args.x - grab_x_, dy = o.y + args.y - grab_y_;
  if (dx || dy) title_click_valid_ = false;   // a drag is not the first half of a double click
  int32_t x = grab_bounds_.x, y = grab_bounds_.y, w = static_cast<int32_t>(grab_bounds_.width), h = static_cast<int32_t>(grab_bounds_.height);
  const Rect2D area = parent() ? parent()->bounds() : Rect2D{0, 0, 1 << 20, 1 << 20};
  const int32_t area_w = static_cast<int32_t>(area.width), area_h = static_cast<int32_t>(area.height);
  const bool west = dragging_ == Part::Left || dragging_ == Part::TopLeft || dragging_ == Part::BottomLeft;
  const bool east = dragging_ == Part::Right || dragging_ == Part::TopRight || dragging_ == Part::BottomRight;
  const bool north = dragging_ == Part::Top || dragging_ == Part::TopLeft || dragging_ == Part::TopRight;
  const bool south = dragging_ == Part::Bottom || dragging_ == Part::BottomLeft || dragging_ == Part::BottomRight;
  if (dragging_ == Part::TitleBar) {
    x += dx;
    y += dy;
    // Keep a grip on screen: the title bar stays inside the area and a strip of it stays reachable.
    if (y < 0) y = 0;
    if (y > area_h - kBorder - kTitleHeight) y = area_h - kBorder - kTitleHeight;
    if (x + w < 80) x = 80 - w;
    if (x > area_w - 80) x = area_w - 80;
  } else {
    if (east) w += dx;
    if (south) h += dy;
    if (west) {
      w -= dx;
      x += dx;
    }
    if (north) {
      h -= dy;
      y += dy;
    }
    if (w < kMinWidth) {
      if (west) x -= kMinWidth - w;
      w = kMinWidth;
    }
    if (h < kMinHeight) {
      if (north) y -= kMinHeight - h;
      h = kMinHeight;
    }
  }
  set_bounds({x, y, static_cast<uint32_t>(w), static_cast<uint32_t>(h)});
}

void Frame::on_mouse_up(const MouseArgs& args) {
  const Part pressed = pressed_;
  const bool fire = pressed != Part::None && pressed_inside_ && part_at(args.x, args.y) == pressed;
  pressed_ = Part::None;
  pressed_inside_ = false;
  dragging_ = Part::None;
  invalidate();
  if (!fire) return;
  if (pressed == Part::Minimize) minimize();
  else if (pressed == Part::Maximize) maximize();
  else if (pressed == Part::Close) close();
  else if (is_dock_part(pressed)) dock(dock_of(pressed));
  else if (pressed == Part::Tile) tile();
}

bool Frame::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEscape && escape_closes_ && can_close_) {
    close();
    return true;
  }
  // Alt+Space: the window menu below the title bar's left end
  if (args.usage == hardware::key::kSpace && (args.modifiers & (hardware::modifier::kLeftAlt | hardware::modifier::kRightAlt)) &&
      !(args.modifiers & (hardware::modifier::kLeftControl | hardware::modifier::kRightControl)) && !outer())
    return show_window_menu(kBorder, kBorder + kTitleHeight, true);
  // F10: into the menu bar (the first menu opens)
  if (args.usage == hardware::key::kF1 + 9 && !(args.modifiers & (hardware::modifier::kShift | hardware::modifier::kControl | hardware::modifier::kLeftAlt | hardware::modifier::kRightAlt)) && !outer()) {
    for (uint32_t i = 0; i < child_count(); ++i)
      if (enter_first_menu(*child(i))) return true;
  }
  return false;
}

void Frame::describe(ControlDescription* out) const {
  out->is("window", title_);
}

}  // namespace gui
