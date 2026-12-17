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

// The calendar and clock that open from a date, month, week, time or datetime-local field. This is the model: what is in the panel and where (items()), and what
// keys and clicks do to it. The painter draws the items over the page (PaintBuilder::paint_picker), and the page hands it the keys and clicks while it is open.
//
//   date            a month of days; choosing one closes the panel
//   week            the same with Monday first and the number of each week; a whole week is chosen
//   month           the twelve months of a year
//   time            columns of hours and minutes (and seconds, if the step of the field asks for them); each choice is taken at once
//   datetime-local  the days with the columns beside them
//
// Keys: arrows move in the part that has the focus, Page Up and Page Down by a month (with Shift by a year), Home and End to the ends of a row, digits type a time,
// Tab goes from part to part, Enter and Space choose, Escape closes it and gives the field back what it had. A click on the title shows the months of the year.
// What min, max and step do not allow is shown grey and cannot be chosen.
#pragma once
#include <stdint.h>

#include "Dom/Form.hpp"
#include "ObjectContainer/List.hpp"
#include "Paint/DisplayList.hpp"
#include "Utility/String.hpp"

namespace browser {

class DatePicker {
 public:
  enum class Role : uint8_t { Label, Title, Previous, Next, Day, Month, Hour, Minute, Second, Clear, Now, Done };
  enum class Key : uint8_t { Left, Right, Up, Down, Home, End, PageUp, PageDown, Tab, Enter, Escape, Character };
  struct Item {
    paint::IRect rect;       // in page coordinates (the window's for a field that is fixed to it)
    Role role = Role::Label;
    bool enabled = true;     // it can be chosen
    bool chosen = false;     // it is (part of) the value
    bool focused = false;    // keys go to it
    bool quiet = false;      // a day of another month, a heading
    bool today = false;
    int64_t value = 0;       // the day (since 1970-01-01), the month (since January 1970), the hour, minute or second
    char text[24] = {};
  };
  // What a key or click did.
  struct Outcome {
    bool changed = false;    // the field has a new value: value()
    bool close = false;
  };

  explicit DatePicker(allocators::IAllocator& allocator) : value_(allocator), original_(allocator) {}
  DatePicker(const DatePicker&) = delete;
  DatePicker& operator=(const DatePicker&) = delete;

  // Opens it for a field. `now_ms` is the time on the clock in the room (milliseconds since 1970-01-01, local).
  void open(const dom::Node* input, int64_t now_ms);
  void close() { open_for_ = 0; }
  uint32_t open_for() const { return open_for_; }   // the serial of the field, 0: closed
  StringView value() const { return value_.view(); }

  static constexpr int32_t kButton = 22;   // the width of the place with the button that opens it, at the end of the field

  // Puts the panel below the field, or above it if it would not fit below and does there, between `top` and `bottom` (what the window shows) and not past `width`.
  // `row` is the height of a line of text with some room around it. `in_window`: the field is fixed, and all this is in the coordinates of the window.
  void place(const paint::IRect& field, int32_t row, int32_t width, int32_t top, int32_t bottom, bool in_window);
  bool in_window() const { return in_window_; }
  const paint::IRect& panel() const { return panel_; }
  // Everything in the panel, in reading order. False if memory ran out.
  [[nodiscard]] bool items(List<Item>* out) const;

  Outcome key(Key key, char character, bool shift);
  Outcome click(allocators::IAllocator& allocator, int32_t x, int32_t y);

 private:
  struct Columns {
    Role roles[3];
    uint32_t count = 0;
  };
  bool has_days() const { return type_ != dom::InputType::Month && type_ != dom::InputType::Time; }
  bool has_calendar() const { return type_ != dom::InputType::Time; }
  bool has_time() const { return type_ == dom::InputType::Time || type_ == dom::InputType::DateTimeLocal; }
  bool shows_months() const { return type_ == dom::InputType::Month || zoomed_; }
  Columns columns() const;
  int64_t first_cell() const;
  int64_t month_of(int64_t day) const;
  bool in_range(int64_t first, int64_t last) const;
  bool fits_step(int64_t value) const;
  bool day_allowed(int64_t day) const;
  bool month_allowed(int64_t month) const;
  bool time_allowed(Role role, int32_t value) const;
  int64_t time_ms() const { return (static_cast<int64_t>(clock_[0]) * 3600 + clock_[1] * 60 + clock_[2]) * 1000; }
  int32_t parts(Role out[12]) const;
  void move_months(int64_t by);
  void move_day(int64_t by);
  bool take(int64_t number);
  bool take_time();
  Outcome choose(Role role, int64_t value);
  void set_clock(Role role, int32_t value);

  dom::InputType type_ = dom::InputType::Date;
  uint32_t open_for_ = 0;
  String value_, original_;
  bool has_value_ = false, required_ = false, zoomed_ = false, has_min_ = false, has_max_ = false;
  int64_t number_ = 0, min_ = 0, max_ = 0, step_ = 1, base_ = 0;   // (dom::date_number)
  int64_t now_day_ = 0, now_ms_ = 0;
  int64_t day_ = 0, month_ = 0;       // where the keys are in the calendar
  int64_t shown_ = 0;                 // the month on show (or a month of the year on show)
  int32_t clock_[3] = {};             // hours, minutes, seconds
  Role part_ = Role::Day;             // the part the keys go to
  paint::IRect panel_;
  bool in_window_ = false;
  int32_t row_ = 22, cell_ = 30, calendar_ = 0, column_ = 0;
};

}  // namespace browser
