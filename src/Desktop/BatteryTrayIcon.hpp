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

// The battery's indicator in the taskbar's status area, right of the VPN's padlock: a battery lying on its side, filled from the left as far
// as it is charged. While it charges a lightning bolt crosses it, with clear space round it; while its charge is not known it is empty with a bar across it. The shapes
// differ, not only the colours, and the tooltip says the same in words ("Battery: 85% - Charging", and where the charge limit stops it).
//
// A click (or Space or Enter) opens Battery Settings; the secondary click, Shift+F10 and the Menu key open its menu (the owner sets it with
// set_context_menu(): Battery Settings, then Properties, the same as the battery's menu in the computer manager's hardware tree).
#pragma once
#include "Desktop/BatteryStatus.hpp"
#include "Gui/Control.hpp"
#include "Utility/String.hpp"

namespace desktop {

class BatteryTrayIcon : public gui::Control {
 public:
  static constexpr int32_t kWidth = 28;
  // How the icon is drawn: the 16 rows of the 16 x 16 picture, bit x of a row set where it has ink.
  struct Picture {
    uint16_t rows[16] = {};
    bool ink(int32_t x, int32_t y) const { return x >= 0 && x < 16 && y >= 0 && y < 16 && ((rows[y] >> x) & 1); }
  };

  explicit BatteryTrayIcon(allocators::IAllocator& allocator) : Control(allocator), hint_(allocator) {}

  // What the battery does now, and the charge limit (for the tooltip). Repaints and updates the tooltip when either changed.
  void set_status(const TaskBattery& battery, const BatteryChargeLimit& limit);
  const TaskBattery& battery() const { return battery_; }
  // The picture for a battery (what paint() draws).
  static Picture picture(const TaskBattery& battery);
  // The tooltip, and the icon's name for assistive tools.
  StringView hint() const { return hint_.view(); }
  void on_click(gui::Handler handler) { gui::UiGuard lock(this); click_ = handler; }
  void click();
  // Fired when the pointer comes over the icon or leaves it, when it gets or loses the keyboard, and when the text changes.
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
  TaskBattery battery_;
  bool hovering_ = false, held_ = false, pressed_ = false;
};

}  // namespace desktop
