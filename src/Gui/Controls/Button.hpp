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

#pragma once
#include "Gui/Control.hpp"
#include "Utility/String.hpp"

namespace gui {

// A push button: pressed with the left mouse button (the click happens when it is released over the
// button) or with Space/Enter while it has the focus, or with Alt and its access key (the underlined letter: see AccessKey.hpp; OK and Cancel have
// none, Enter and Escape are their keys). The default button of a dialog (set_default) has a heavier outline: it is the one Enter presses.
class Button : public Control {
 public:
  explicit Button(allocators::IAllocator& allocator) : Control(allocator), text_(allocator) {}
  void set_text(StringView text) { UiGuard lock(this); text_.assign(text); invalidate(); }
  StringView text() const { return text_.view(); }
  void on_click(Handler handler) { UiGuard lock(this); click_ = handler; }
  // Does what a click does (also used by keyboard handling and by tests).
  void click() {
    UiGuard lock(this);
    if (enabled()) fire(click_);
  }

  // Marks the button as the one Enter presses in its dialog (drawn with a heavier outline). The dialog still does the pressing.
  void set_default(bool is_default) { UiGuard lock(this); default_ = is_default; invalidate(); }
  bool is_default() const { return default_; }

  bool focusable() const override { return true; }
  // The label, with room for the bevel and the focus frame around it.
  Size minimum_size() const override { return minimum_size_for(text_.view()); }
  static Size minimum_size_for(StringView text) { return {Painter::text_width(text) + 2 * (Painter::kFocusInset + 1), Painter::kTextControlMinHeight}; }
  // The size a layout should give a button with this label: the standard control height, and the label with a margin each side.
  static Size standard_size_for(StringView text) {
    const int32_t wide = Painter::text_width(text) + 2 * 3 * Painter::kGlyphWidth / 2;
    return {wide > kStandardWidth ? wide : kStandardWidth, Painter::kControlHeight};
  }
  // The least width of a command button (37.5 units, as wide as "Cancel" with its margins).
  static constexpr int32_t kStandardWidth = 75;
  void paint(Painter& painter) override;
  void on_mouse_down(const MouseArgs& args) override;
  void on_mouse_move(const MouseArgs& args) override;
  void on_mouse_up(const MouseArgs& args) override;
  void on_mouse_leave() override {}
  bool on_key(const KeyArgs& args) override;
  void access_activate(uint32_t label) override;
  void describe(ControlDescription* out) const override;

 protected:
  Size default_size() const override { return standard_size_for(text_.view()); }
  StringView access_text() const override {
    return text_.view().equals("OK") || text_.view().equals("Cancel") ? StringView() : text_.view();
  }

 private:
  bool inside(const MouseArgs& a) const { return contains({0, 0, bounds_.width, bounds_.height}, a.x, a.y); }

  String text_;
  Handler click_;
  bool held_ = false;     // the left button went down on us and is still down
  bool pressed_ = false;  // held_ and the pointer is over us
  bool default_ = false;
};

}  // namespace gui
