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

// The toasts of the desktop: small notices that appear at the bottom right corner, stack upwards (the newest at the bottom), and go away by
// themselves after a few seconds or when clicked. They are how a program tells the user something without taking the focus or stopping
// them (a modal NoticeDialog does that): "copy finished", "printer out of paper", "download complete".
// The center is one control that sits over the other controls of its parent (add it after them); it shrinks to the toasts it shows, so everything
// else stays reachable, and it paints nothing while it has none. post() may be called from any thread. The time comes from tick(), which the
// desktop calls with the uptime: a toast's time starts at the first tick after it was posted. Clicking a toast fires its handler (if it
// has one) and removes it; clicking its [x] only removes it. A toast may carry up to kMaxActions buttons (a row of small labelled buttons under the text):
// clicking one runs the toast's action handler instead (last_action() then says which, counting from 0) and removes the toast; clicking elsewhere on the toast
// sets last_action() to -1. When more than kMaxToasts are showing, the oldest goes.
#pragma once
#include "Gui/Control.hpp"
#include "Utility/ArrayView.hpp"
#include "Gui/NoticeDialog.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"

namespace gui {

class ToastCenter : public Control {
 public:
  static constexpr uint32_t kMaxToasts = 5, kMaxLines = 3, kTitleChars = 36, kDefaultDurationMs = 5000, kMaxActions = 2, kActionChars = 14;
  static constexpr int32_t kActionHeight = 20, kActionGap = 6, kActionPad = 8;
  static constexpr int32_t kWidth = 340, kMargin = 8, kGap = 6, kPad = 6, kStripe = 4;

  explicit ToastCenter(allocators::IAllocator& allocator) : Control(allocator), toasts_(allocator), missed_(allocator) {}

  // Shows a toast: a title (one line, cut at kTitleChars) and a message (word-wrapped over up to kMaxLines lines, longer text ends in "...").
  // It stays `duration_ms` (0: until clicked). `on_click` runs when the toast is clicked, with the center as its sender. Returns the toast's
  // number (never 0), or 0 if memory ran out or both texts are empty.
  uint32_t post(StringView title, StringView message, NoticeKind kind = NoticeKind::Information, uint32_t duration_ms = kDefaultDurationMs,
                Handler on_click = Handler(), ArrayView<const StringView> actions = ArrayView<const StringView>(), Handler on_action = Handler());
  // The button the last click on a toast hit (0 is the first), -1 if it was on the toast itself. Read it in the handler that click fired.
  int32_t last_action() const { return last_action_; }
  // The buttons of a toast: how many, and their texts ("" past the last).
  uint32_t action_count(uint32_t id) const;
  StringView action_of(uint32_t id, uint32_t index) const;
  // Where button `index` of toast number `toast` (0 is the oldest) is, in the parent's coordinates; an empty rectangle if there is none.
  Rect2D action_bounds(uint32_t toast, uint32_t index) const;
  // Removes a toast (false: there is none with that number - it timed out or was clicked already).
  bool dismiss(uint32_t id);
  void clear();
  // Removes the toasts whose time is up; `uptime_us` is the current uptime. Returns how many went.
  uint32_t tick(uint64_t uptime_us);

  uint32_t count() const { return static_cast<uint32_t>(toasts_.count()); }
  bool showing(uint32_t id) const;
  // The texts of the toast with that number, "" if it is gone. (`message` has the lines of the wrapped text joined by '\n'.)
  StringView title_of(uint32_t id) const;
  StringView message_of(uint32_t id) const;
  NoticeKind kind_of(uint32_t id) const;
  // The rectangle toasts are stacked in the corner of, in the parent's coordinates (default: the whole parent). The desktop gives the work area of
  // the primary monitor.
  void set_area(const Rect2D& area) { UiGuard lock(this); area_ = area; has_area_ = true; invalidate(); }
  void clear_area() { UiGuard lock(this); has_area_ = false; invalidate(); }
  // The bounds of toast number `index` (0 is the oldest, at the top) in the parent's coordinates; an empty rectangle if there is none.
  Rect2D toast_bounds(uint32_t index) const;

  // --- The record of what was missed. A toast that goes away by itself (its time is up, or newer ones pushed it out) before it was clicked may never have
  // been seen, so its texts are kept: the newest kMaxMissed of them, the oldest first, until clear_missed(). The desktop shows them in its Notifications
  // window. A toast that was clicked, closed with its [x] or taken back with dismiss() is not recorded, and neither is one marked set_transient() (feedback
  // that is only worth something at the moment, such as the volume level while its key is held). Read the texts with the UI lock held.
  static constexpr uint32_t kMaxMissed = 50;
  void set_transient(uint32_t id);
  uint32_t missed_count() const { return static_cast<uint32_t>(missed_.count()); }
  StringView missed_title(uint32_t index) const { return index < missed_.count() ? missed_[index].title.view() : StringView(); }
  StringView missed_message(uint32_t index) const { return index < missed_.count() ? missed_[index].body.view() : StringView(); }
  NoticeKind missed_kind(uint32_t index) const { return index < missed_.count() ? missed_[index].kind : NoticeKind::Information; }
  // Counts every toast ever recorded (it does not go back when the record is cleared): whoever shows the record sees from it that there is something new.
  uint32_t missed_serial() const { return missed_serial_; }
  void clear_missed();

  void layout() override;
  void paint(Painter& painter) override;
  void on_mouse_down(const MouseArgs& args) override;

  static constexpr uint32_t kInfoColor = 0xFF2060C0, kWarningColor = 0xFFE0A000, kErrorColor = 0xFFC02020, kBackground = 0xFFF8F8F8, kActionBackground = 0xFFE4E4E4;
  void describe(ControlDescription* out) const override;

 private:
  struct Toast {
    explicit Toast(allocators::IAllocator& allocator) : title(allocator), body(allocator), actions{String(allocator), String(allocator)} {}
    uint32_t id = 0;
    NoticeKind kind = NoticeKind::Information;
    String title, body;     // body: the wrapped lines joined by '\n'
    uint32_t lines = 0;
    uint64_t duration_us = 0, deadline_us = 0;   // deadline 0: the clock has not been seen yet
    Handler on_click, on_action;
    String actions[kMaxActions];   // the texts of the buttons
    uint32_t action_count = 0;
    bool transient = false;   // not recorded when it times out
  };
  struct Missed {
    explicit Missed(allocators::IAllocator& allocator) : title(allocator), body(allocator) {}
    String title, body;
    NoticeKind kind = NoticeKind::Information;
  };

  static int32_t height_of(const Toast& toast);
  // The button `index` of a toast, relative to the toast's top left corner.
  static Rect2D action_rect(const Toast& toast, uint32_t index);
  static uint32_t color_of(NoticeKind kind);
  int32_t stack_height() const;
  // The toast whose rectangle holds y (this control's coordinates), or count() if none.
  uint32_t toast_at(int32_t y) const;
  // Records toast `index`, which is about to go away unseen (see missed_count()).
  void remember(uint64_t index);

  List<Toast> toasts_;
  List<Missed> missed_;
  uint32_t missed_serial_ = 0;
  Rect2D area_;
  bool has_area_ = false;
  uint32_t next_id_ = 1;
  int32_t last_action_ = -1;
};

}  // namespace gui
