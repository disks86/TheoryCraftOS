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
// The VPN's indicator in the taskbar's status area, left of the clock: a padlock that is closed while a VPN connection is up and open while
// there is none. While a connection is being made the open padlock has three dots in it; while the kill switch keeps everything out (the
// connection dropped and is being made again) it has a bar across it. While the connection found this computer inside the corporate network
// and keeps a session without a tunnel (VpnState::Inside: nothing goes through a VPN, so nothing is locked), it is a house, as the
// GlobalProtect app shows that state. The shapes differ, not only the colours, and the tooltip says the same in words.
//
// A click (or Space or Enter) opens the VPN Connections window; the secondary click, Shift+F10 and the Menu key open its menu (the
// owner sets it with set_context_menu()). Everything the menu does can also be done in the window.
#pragma once
#include "Gui/Control.hpp"
#include "Utility/String.hpp"

namespace desktop {

class VpnTrayIcon : public gui::Control {
 public:
  enum class Look : uint8_t { Unlocked, Connecting, Locked, Blocked, Inside };
  static constexpr int32_t kWidth = 28;

  explicit VpnTrayIcon(allocators::IAllocator& allocator) : Control(allocator), hint_(allocator) {}

  Look look() const { return look_; }
  void set_look(Look look);
  // What the icon says about the connection ("VPN: connected to Office"): the tooltip, and the icon's name for assistive tools.
  void set_hint(StringView text);
  StringView hint() const { return hint_.view(); }
  void on_click(gui::Handler handler) { gui::UiGuard lock(this); click_ = handler; }
  void click();
  // Fired when the pointer comes over the icon or leaves it, and when it gets or loses the keyboard: the time to show hint() or hide it.
  void on_hint_changed(gui::Handler handler) { gui::UiGuard lock(this); hint_changed_ = handler; }
  bool wants_hint() const { return hovering_ || focused(); }

  bool focusable() const override { return true; }
  void paint(gui::Painter& painter) override;
  void on_mouse_down(const gui::MouseArgs& args) override;
  void on_mouse_move(const gui::MouseArgs& args) override;
  void on_mouse_up(const gui::MouseArgs& args) override;
  bool on_key(const gui::KeyArgs& args) override;
  void on_mouse_enter() override;
  void on_mouse_leave() override;
  void on_focus_changed(bool) override;
  void describe(gui::ControlDescription* out) const override;

 protected:
  gui::Size default_size() const override { return {kWidth, 0}; }

 private:
  bool inside(const gui::MouseArgs& a) const { return gui::contains({0, 0, bounds_.width, bounds_.height}, a.x, a.y); }

  String hint_;
  gui::Handler click_, hint_changed_;
  Look look_ = Look::Unlocked;
  bool hovering_ = false, held_ = false, pressed_ = false;
};

}  // namespace desktop
