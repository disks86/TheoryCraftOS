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

// A button of a tool bar: a small picture instead of a caption, and a state it can show (a "Bold" button is down while the text at the
// caret is bold). It takes the focus like any button, and Space or Enter presses it. What it does has a menu item too, so its name is
// not an access key.
#pragma once
#include "Gui/Control.hpp"

namespace gui {

enum class ToolGlyph : uint8_t {
  Bold, Italic, Underline, Strike, AlignLeft, AlignCenter, AlignRight, Justify, Bullets, Numbers, Outdent, Indent,   // text (the word processor's format bar)
  NewSlide, TextBox, Rectangle, Ellipse, Line, Play,                                                                   // slides (the presentation program's tool bar)
  NewConnection, NewQuery, Open, Save, RunStatement, RunScript, Stop, Refresh,                                          // databases (the database browser's tool bar)
  AddMedia, VideoPlay, GoToStart, PreviousFrame, NextFrame, GoToEnd, SplitClip, Export,                                 // video (the video editor's tool bar; VideoPlay shows Pause while checked)
};

class ToolButton : public Control {
 public:
  static constexpr int32_t kSize = 24;

  ToolButton(allocators::IAllocator& allocator, ToolGlyph icon) : Control(allocator), icon_(icon) {}

  ToolGlyph icon() const { return icon_; }
  // What the button does, in the words of its menu item ("Bold"): a picture alone does not say.
  StringView name() const;
  // Fired when the pointer comes over the button or leaves it, and when it gets or loses the keyboard: the time to show name() or take it away.
  void on_hint_changed(Handler handler) { UiGuard lock(this); hint_ = handler; }
  bool wants_hint() const { return hovering_ || focused(); }
  bool checked() const { return checked_; }
  void set_checked(bool checked) {
    UiGuard lock(this);
    if (checked_ == checked) return;
    checked_ = checked;
    invalidate();
  }
  void on_click(Handler handler) { UiGuard lock(this); click_ = handler; }
  void click() {
    UiGuard lock(this);
    if (enabled()) fire(click_);
  }

  bool focusable() const override { return true; }
  void paint(Painter& painter) override;
  void on_mouse_down(const MouseArgs& args) override;
  void on_mouse_move(const MouseArgs& args) override;
  void on_mouse_up(const MouseArgs& args) override;
  bool on_key(const KeyArgs& args) override;
  void on_mouse_enter() override { hovering_ = true; fire(hint_); }
  void on_mouse_leave() override { hovering_ = false; fire(hint_); }
  void on_focus_changed(bool) override { invalidate(); fire(hint_); }
  void describe(ControlDescription* out) const override;

 protected:
  Size default_size() const override { return {kSize, kSize}; }

 private:
  bool inside(const MouseArgs& a) const { return contains({0, 0, bounds_.width, bounds_.height}, a.x, a.y); }

  Handler click_, hint_;
  bool hovering_ = false;
  ToolGlyph icon_;
  bool checked_ = false;
  bool held_ = false;     // the left button went down on it and is still down
  bool pressed_ = false;  // held_ and the pointer is over it
};

}  // namespace gui
