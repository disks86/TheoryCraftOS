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
#include "Desktop/VpnTrayIcon.hpp"
#include "Gui/Painter.hpp"
#include "Gui/Theme.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace desktop {

using namespace gui;

void VpnTrayIcon::set_look(Look look) {
  UiGuard lock(this);
  if (look_ == look) return;
  look_ = look;
  invalidate();
}

void VpnTrayIcon::set_hint(StringView text) {
  UiGuard lock(this);
  if (hint_.view().equals(text)) return;
  if (!hint_.assign(text)) [[unlikely]] hint_.clear();
  fire(hint_changed_);   // (a tooltip that is showing follows it)
}

void VpnTrayIcon::click() {
  UiGuard lock(this);
  if (enabled()) fire(click_);
}

// A padlock in a 16 x 16 box: a body of 14 x 8 with a keyhole, under a shackle 10 wide. Closed, both legs of the shackle go into the body;
// open, the shackle is lifted and its right leg stands free above the body.
void VpnTrayIcon::paint(Painter& painter) {
  const Theme& t = painter.theme();
  const Rect2D all{0, 0, bounds_.width, bounds_.height};
  painter.fill(all, pressed_ ? t.light : t.face);
  if (pressed_) painter.bevel(all, true);
  const uint32_t ink = enabled() ? t.text : t.disabled_text;
  const int32_t x = (static_cast<int32_t>(bounds_.width) - 16) / 2 + (pressed_ ? 1 : 0), y = (static_cast<int32_t>(bounds_.height) - 16) / 2 + (pressed_ ? 1 : 0);
  auto bar = [&](int32_t left, int32_t top, int32_t width, int32_t height, uint32_t color) {
    painter.fill({x + left, y + top, static_cast<uint32_t>(width), static_cast<uint32_t>(height)}, color);
  };
  // The shackle: an arch two pixels thick and two legs. Closed, both legs reach the body; open, the shackle is a pixel higher and its
  // right leg stops three pixels short of the body.
  if (look_ == Look::Inside) {
    // A house in the same box: a roof of five rows, then the walls with a door (the inside of the corporate network, no lock).
    for (int32_t row = 0; row < 7; ++row) bar(7 - row, 1 + row, 2 + 2 * row, 1, ink);
    bar(2, 8, 12, 8, ink);
    bar(4, 9, 8, 6, t.face);
    bar(7, 11, 2, 5, ink);   // the door
    if (focused() && bounds_.width > 4 && bounds_.height > 4) painter.focus_frame({2, 2, bounds_.width - 4, bounds_.height - 4});
    return;
  }
  const bool closed = look_ == Look::Locked;
  const int32_t arch = closed ? 1 : 0;
  bar(5, arch, 6, 2, ink);
  bar(4, arch + 1, 1, 1, ink);
  bar(11, arch + 1, 1, 1, ink);
  bar(3, arch + 2, 2, 6 - arch, ink);
  bar(11, arch + 2, 2, closed ? 5 : 3, ink);
  // The body.
  bar(1, 8, 14, 8, ink);
  switch (look_) {
    case Look::Locked:
    case Look::Unlocked:   // a keyhole
      bar(7, 10, 2, 2, t.face);
      bar(7, 12, 2, 2, t.face);
      break;
    case Look::Connecting:   // three dots: on its way
      bar(3, 11, 2, 2, t.face);
      bar(7, 11, 2, 2, t.face);
      bar(11, 11, 2, 2, t.face);
      break;
    case Look::Blocked:      // a bar across: nothing gets through
      bar(2, 11, 12, 2, t.face);
      break;
    case Look::Inside:       // (drawn above)
      break;
  }
  if (focused() && bounds_.width > 4 && bounds_.height > 4) painter.focus_frame({2, 2, bounds_.width - 4, bounds_.height - 4});
}

void VpnTrayIcon::on_mouse_down(const MouseArgs& args) {
  if (args.button != MouseButton::Left) return;
  held_ = pressed_ = true;
  invalidate();
}

void VpnTrayIcon::on_mouse_move(const MouseArgs& args) {
  const bool now = held_ && inside(args);
  if (now == pressed_) return;
  pressed_ = now;
  invalidate();
}

void VpnTrayIcon::on_mouse_up(const MouseArgs& args) {
  const bool fire_it = held_ && args.button == MouseButton::Left && inside(args);
  held_ = pressed_ = false;
  invalidate();
  if (fire_it) click();
}

bool VpnTrayIcon::on_key(const KeyArgs& args) {
  if (args.usage != hardware::key::kSpace && args.usage != hardware::key::kEnter && args.usage != hardware::key::kKeypadEnter) return false;
  click();
  return true;
}

void VpnTrayIcon::on_mouse_enter() {
  hovering_ = true;
  fire(hint_changed_);
}

void VpnTrayIcon::on_mouse_leave() {
  hovering_ = false;
  if (held_ && pressed_) {
    pressed_ = false;
    invalidate();
  }
  fire(hint_changed_);
}

void VpnTrayIcon::on_focus_changed(bool) {
  invalidate();
  fire(hint_changed_);
}

void VpnTrayIcon::describe(gui::ControlDescription* out) const {
  out->is("icon", hint_);
}

}  // namespace desktop
