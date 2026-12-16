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

#include "Gui/Controls/Button.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace gui {

void Button::paint(Painter& painter) {
  const Theme& t = painter.theme();
  const Rect2D all{0, 0, bounds_.width, bounds_.height};
  painter.fill(all, t.face);
  painter.bevel(all, pressed_);
  if (default_ && enabled()) painter.outline(all, t.dark);
  const int32_t nudge = pressed_ ? 1 : 0;
  painter.text_centered({nudge, nudge, bounds_.width, bounds_.height}, text_.view(),
                        enabled() ? t.text : t.disabled_text, access_index(0));
  if (focused() && bounds_.width > 2 * Painter::kFocusInset && bounds_.height > 2 * Painter::kFocusInset)
    painter.focus_frame({Painter::kFocusInset, Painter::kFocusInset, bounds_.width - 2 * Painter::kFocusInset, bounds_.height - 2 * Painter::kFocusInset});
}

void Button::on_mouse_down(const MouseArgs& args) {
  if (args.button == MouseButton::Left) {
    held_ = pressed_ = true;
    invalidate();
  }
}

void Button::on_mouse_move(const MouseArgs& args) {
  // The window keeps delivering moves while the button is held, even outside the bounds.
  const bool now = held_ && inside(args);
  if (now != pressed_) {
    pressed_ = now;
    invalidate();
  }
}

void Button::on_mouse_up(const MouseArgs& args) {
  const bool fire = held_ && args.button == MouseButton::Left && inside(args);
  held_ = pressed_ = false;
  invalidate();
  if (fire) click();
}

void Button::access_activate(uint32_t) {
  if (Window* w = window()) w->set_focus(this);
  click();
}

bool Button::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kSpace || args.usage == hardware::key::kEnter) {
    click();
    return true;
  }
  return false;
}

void Button::describe(ControlDescription* out) const {
  out->is("button", text_);
}

}  // namespace gui
