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

#include "Browser/DatePicker.hpp"

#include "Gui/Date.hpp"

namespace browser {

namespace {

using dom::InputType;
using paint::IRect;

constexpr int64_t kDayMs = 86400000;
constexpr int32_t kPad = 6, kRows = 6, kTimeRows = 7, kMonthRows = 4, kMonthColumns = 3;
constexpr const char* kMonthNames[12] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
constexpr const char* kDayNames[7] = {"Su", "Mo", "Tu", "We", "Th", "Fr", "Sa"};
constexpr int64_t kFirstDay = gui::days_from_date({1, 1, 1}), kLastDay = gui::days_from_date({9999, 12, 31});
constexpr int64_t kFirstMonth = (1 - 1970) * 12, kLastMonth = (9999 - 1970) * 12 + 11;

constexpr int64_t floor_div(int64_t a, int64_t b) { return a / b - (a % b < 0); }
constexpr int64_t wrapped(int64_t a, int64_t b) { return a - floor_div(a, b) * b; }
constexpr int64_t held(int64_t v, int64_t lo, int64_t hi) { return v < lo ? lo : v > hi ? hi : v; }
constexpr int32_t limit_of(DatePicker::Role role) { return role == DatePicker::Role::Hour ? 24 : 60; }
constexpr int32_t slot_of(DatePicker::Role role) { return static_cast<int32_t>(role) - static_cast<int32_t>(DatePicker::Role::Hour); }
constexpr int64_t week_of(int64_t day) { return floor_div(day + 3, 7); }          // (dom::date_number: the week of 1970-01-01 is 0)
constexpr int64_t monday_of(int64_t week) { return week * 7 - 3; }

void write(DatePicker::Item* item, StringView words) {
  uint64_t i = 0;
  for (; i + 1 < sizeof(item->text) && i < words.size(); ++i) item->text[i] = words[i];
  item->text[i] = 0;
}
void write_number(char* out, int64_t v, int32_t digits) {
  for (int32_t i = digits; i-- > 0; v /= 10) out[i] = static_cast<char>('0' + v % 10);
  out[digits] = 0;
}

StringView attribute(const dom::Node* n, StringView name) {
  StringView v;
  return dom::get_attribute(n, name, &v) ? v.trimmed() : StringView();
}

}  // namespace

void DatePicker::open(const dom::Node* input, int64_t now_ms) {
  type_ = dom::input_type(input);
  open_for_ = input->serial;
  zoomed_ = false;
  dom::get_value(input, &original_);
  (void)value_.assign(original_.view());
  has_value_ = dom::date_number(type_, original_.view(), &number_);
  has_min_ = dom::date_number(type_, attribute(input, "min"), &min_);
  has_max_ = dom::date_number(type_, attribute(input, "max"), &max_);
  required_ = dom::has_attribute(input, "required");
  step_ = dom::date_step(input);   // (0: any)
  base_ = has_min_ ? min_ : 0;
  if (!has_min_) (void)dom::date_number(type_, attribute(input, "value"), &base_);
  now_ms_ = now_ms;
  now_day_ = floor_div(now_ms, kDayMs);

  int64_t start = number_;
  if (!has_value_) {   // now, or what is allowed and closest to it
    start = type_ == InputType::Date ? now_day_ : type_ == InputType::Week ? week_of(now_day_) : type_ == InputType::Month ? month_of(now_day_) : type_ == InputType::Time ? wrapped(now_ms, kDayMs) : now_ms;
    if (has_min_ && start < min_) start = min_;
    if (has_max_ && start > max_) start = max_;
  }
  if (has_time()) {
    const int64_t of_day = wrapped(start, kDayMs) / 1000;
    clock_[0] = static_cast<int32_t>(of_day / 3600);
    clock_[1] = static_cast<int32_t>(of_day / 60 % 60);
    clock_[2] = has_value_ ? static_cast<int32_t>(of_day % 60) : 0;
  }
  day_ = now_day_;
  if (type_ == InputType::Date) day_ = start;
  else if (type_ == InputType::Week) day_ = monday_of(start);
  else if (type_ == InputType::DateTimeLocal) day_ = floor_div(start, kDayMs);
  day_ = held(day_, kFirstDay, kLastDay);
  month_ = held(type_ == InputType::Month ? start : month_of(day_), kFirstMonth, kLastMonth);
  shown_ = month_;
  part_ = type_ == InputType::Time ? Role::Hour : type_ == InputType::Month ? Role::Month : Role::Day;
}

// --- What is where --------------------------------------------------------------------------------------------------------------------------

DatePicker::Columns DatePicker::columns() const {
  Columns c;
  if (!has_time()) return c;
  c.roles[c.count++] = Role::Hour;
  c.roles[c.count++] = Role::Minute;
  if ((step_ != 0 && step_ % 60000 != 0) || clock_[2] != 0) c.roles[c.count++] = Role::Second;
  return c;
}

int64_t DatePicker::month_of(int64_t day) const {
  const gui::Date d = gui::date_from_days(day);
  return (d.year - 1970) * 12 + d.month - 1;
}

// The day in the top left cell: the first day of the week that has the first of the month in it.
int64_t DatePicker::first_cell() const {
  const int64_t first = gui::days_from_date({static_cast<int32_t>(1970 + floor_div(shown_, 12)), static_cast<int32_t>(wrapped(shown_, 12)) + 1, 1});
  return type_ == InputType::Week ? monday_of(week_of(first)) : first - wrapped(first + 4, 7);
}

void DatePicker::place(const IRect& field, int32_t row, int32_t width, int32_t top, int32_t bottom, bool in_window) {
  in_window_ = in_window;
  row_ = row < 16 ? 16 : row > 60 ? 60 : row;
  cell_ = row_ + 8;
  column_ = cell_ + 8;
  calendar_ = has_calendar() ? 7 * cell_ + (type_ == InputType::Week ? cell_ : 0) : 0;
  const int32_t times = static_cast<int32_t>(columns().count) * column_, gap = calendar_ && times ? kPad : 0;
  int32_t wide = calendar_ + gap + times;
  if (wide < 6 * cell_) wide = 6 * cell_;   // (room for the buttons)
  panel_.width = wide + 2 * kPad;
  panel_.height = (has_calendar() ? 2 + kRows : 1 + kTimeRows) * row_ + row_ + kPad + 2 * kPad;
  panel_.x = field.x + panel_.width > width ? width - panel_.width : field.x;
  if (panel_.x < 0) panel_.x = 0;
  panel_.y = field.bottom();
  if (panel_.bottom() > bottom && field.y - panel_.height >= top) panel_.y = field.y - panel_.height;
}

bool DatePicker::items(List<Item>* out) const {
  bool ok = true;
  const auto add = [&](Role role, const IRect& rect, int64_t value, StringView words) -> Item* {
    Item item;
    item.rect = rect;
    item.role = role;
    item.value = value;
    write(&item, words);
    ok = out->push_back(item) && ok;
    return ok ? &(*out)[out->count() - 1] : nullptr;
  };
  const int32_t left = panel_.x + kPad;
  int32_t y = panel_.y + kPad;
  if (has_calendar()) {
    const bool months = shows_months();
    const int64_t year = 1970 + floor_div(shown_, 12);
    char title[24], digits[8];
    uint32_t at = 0;
    if (!months) {
      for (const char* c = kMonthNames[wrapped(shown_, 12)]; *c; ++c) title[at++] = *c;
      title[at++] = ' ';
    }
    write_number(digits, year, 4);
    for (uint32_t i = 0; i < 4; ++i) title[at++] = digits[i];
    const int64_t by = months ? 12 : 1;
    if (Item* i = add(Role::Previous, {left, y, cell_, row_}, 0, "<")) i->enabled = shown_ - by >= kFirstMonth, i->focused = part_ == Role::Previous;
    if (Item* i = add(Role::Title, {left + cell_, y, calendar_ - 2 * cell_, row_}, 0, StringView(title, at))) i->enabled = type_ != InputType::Month, i->focused = part_ == Role::Title;
    if (Item* i = add(Role::Next, {left + calendar_ - cell_, y, cell_, row_}, 0, ">")) i->enabled = shown_ + by <= kLastMonth, i->focused = part_ == Role::Next;
    y += row_;
    if (months) {
      const int32_t wide = calendar_ / kMonthColumns, high = (kRows + 1) * row_ / kMonthRows;
      for (int32_t m = 0; m < 12; ++m) {
        const int64_t month = floor_div(shown_, 12) * 12 + m;
        Item* i = add(Role::Month, {left + m % kMonthColumns * wide, y + m / kMonthColumns * high, wide, high}, month, StringView(kMonthNames[m]).substr(0, 3));
        if (!i) break;
        i->enabled = month_allowed(month);
        i->chosen = type_ == InputType::Month ? has_value_ && month == number_ : month == month_of(day_);
        i->focused = part_ == Role::Month && month == month_;
        i->today = month == month_of(now_day_);
      }
    } else {
      const bool weeks = type_ == InputType::Week;
      const int32_t grid = left + (weeks ? cell_ : 0);
      if (weeks)
        if (Item* i = add(Role::Label, {left, y, cell_, row_}, 0, "Wk")) i->quiet = true;
      for (int32_t d = 0; d < 7; ++d)
        if (Item* i = add(Role::Label, {grid + d * cell_, y, cell_, row_}, 0, kDayNames[(d + (weeks ? 1 : 0)) % 7])) i->quiet = true;
      y += row_;
      const int64_t first = first_cell();
      for (int32_t k = 0; k < 7 * kRows; ++k) {
        const int64_t day = first + k;
        const int32_t top = y + k / 7 * row_;
        if (weeks && k % 7 == 0) {
          String words(value_.allocator());
          ok = dom::date_text(type_, week_of(day), &words) && ok;
          if (Item* i = add(Role::Label, {left, top, cell_, row_}, 0, words.view().substr(words.size() > 2 ? words.size() - 2 : 0))) i->quiet = true;
        }
        if (day < kFirstDay || day > kLastDay) continue;
        char text[4];
        const int32_t number = gui::date_from_days(day).day;
        write_number(text, number, number < 10 ? 1 : 2);
        Item* i = add(Role::Day, {grid + k % 7 * cell_, top, cell_, row_}, day, text);
        if (!i) break;
        i->enabled = day_allowed(day);
        i->chosen = has_value_ && (weeks ? week_of(day) == number_ : type_ == InputType::Date ? day == number_ : day == floor_div(number_, kDayMs));
        i->focused = part_ == Role::Day && (weeks ? week_of(day) == week_of(day_) : day == day_);
        i->quiet = month_of(day) != shown_;
        i->today = day == now_day_;
      }
    }
  }
  const Columns times = columns();
  int32_t x = left + calendar_ + (calendar_ ? kPad : 0);
  for (uint32_t c = 0; c < times.count; ++c, x += column_) {
    const Role role = times.roles[c];
    const int32_t top = panel_.y + kPad, now = clock_[slot_of(role)];
    if (Item* i = add(Role::Label, {x, top, column_, row_}, 0, role == Role::Hour ? "Hour" : role == Role::Minute ? "Min" : "Sec")) i->quiet = true;
    for (int32_t k = 0; k < kTimeRows; ++k) {   // (the one that is set is in the middle)
      const int32_t v = static_cast<int32_t>(wrapped(now + k - kTimeRows / 2, limit_of(role)));
      char text[4];
      write_number(text, v, 2);
      Item* i = add(role, {x, top + (k + 1) * row_, column_, row_}, v, text);
      if (!i) break;
      i->enabled = time_allowed(role, v);
      i->chosen = v == now;
      i->focused = v == now && part_ == role;
    }
  }
  const int32_t foot = panel_.bottom() - kPad - row_, third = (panel_.width - 2 * kPad) / 3;
  if (Item* i = add(Role::Clear, {left, foot, third, row_}, 0, "Clear")) i->enabled = !required_, i->focused = part_ == Role::Clear;
  const char* now = type_ == InputType::Date ? "Today" : type_ == InputType::Week ? "This week" : type_ == InputType::Month ? "This month" : "Now";
  const int32_t wide = has_time() ? third : 2 * third;
  if (Item* i = add(Role::Now, {left + third, foot, wide, row_}, 0, now)) {
    i->focused = part_ == Role::Now;
    i->enabled = type_ == InputType::Date || type_ == InputType::Week ? day_allowed(now_day_) : type_ == InputType::Month ? month_allowed(month_of(now_day_)) : in_range(type_ == InputType::Time ? wrapped(now_ms_, kDayMs) : now_ms_, type_ == InputType::Time ? wrapped(now_ms_, kDayMs) : now_ms_);
  }
  if (has_time())
    if (Item* i = add(Role::Done, {left + 2 * third, foot, third, row_}, 0, "Done")) i->focused = part_ == Role::Done;
  return ok;
}

// --- What may be chosen ---------------------------------------------------------------------------------------------------------------------

// Is something between `first` and `last` (both included) allowed by min and max?
bool DatePicker::in_range(int64_t first, int64_t last) const {
  const bool from = !has_min_ || last >= min_, until = !has_max_ || first <= max_;
  return type_ == InputType::Time && has_min_ && has_max_ && max_ < min_ ? from || until : from && until;   // (times can go on past midnight)
}
bool DatePicker::fits_step(int64_t value) const { return step_ <= 1 || wrapped(value - base_, step_) == 0; }

bool DatePicker::day_allowed(int64_t day) const {
  if (type_ == InputType::DateTimeLocal) return in_range(day * kDayMs, day * kDayMs + kDayMs - 1);
  const int64_t v = type_ == InputType::Week ? week_of(day) : day;
  return in_range(v, v) && fits_step(v);
}

bool DatePicker::month_allowed(int64_t month) const {
  if (type_ == InputType::Month) return in_range(month, month) && fits_step(month);
  const int64_t first = gui::days_from_date({static_cast<int32_t>(1970 + floor_div(month, 12)), static_cast<int32_t>(wrapped(month, 12)) + 1, 1}), last = first + 27;
  if (type_ == InputType::DateTimeLocal) return in_range(first * kDayMs, (last + 1) * kDayMs - 1);
  return type_ == InputType::Week ? in_range(week_of(first), week_of(last)) : in_range(first, last);
}

// Could the time be one with this hour, or with this minute (second) of the hour (and minute) that is set?
bool DatePicker::time_allowed(Role role, int32_t value) const {
  const int64_t day = type_ == InputType::DateTimeLocal ? day_ * kDayMs : 0;
  const int64_t size = role == Role::Hour ? 3600000 : role == Role::Minute ? 60000 : 1000;
  const int64_t above = role == Role::Hour ? 0 : role == Role::Minute ? static_cast<int64_t>(clock_[0]) * 3600000 : static_cast<int64_t>(clock_[0]) * 3600000 + clock_[1] * 60000;
  const int64_t first = day + above + value * size;
  if (!in_range(first, first + size - 1)) return false;
  if (step_ <= 1) return true;
  return wrapped(base_ - first, step_) < size;   // (the first one from there on that fits is still in it)
}

// --- Keys and clicks ------------------------------------------------------------------------------------------------------------------------

// The parts that Tab goes through.
int32_t DatePicker::parts(Role out[12]) const {
  int32_t n = 0;
  if (has_calendar()) {
    out[n++] = Role::Previous;
    if (type_ != InputType::Month) out[n++] = Role::Title;
    out[n++] = Role::Next;
    out[n++] = shows_months() ? Role::Month : Role::Day;
  }
  const Columns times = columns();
  for (uint32_t i = 0; i < times.count; ++i) out[n++] = times.roles[i];
  if (!required_) out[n++] = Role::Clear;
  out[n++] = Role::Now;
  if (has_time()) out[n++] = Role::Done;
  return n;
}

void DatePicker::move_months(int64_t by) {
  month_ = held(month_ + by, kFirstMonth, kLastMonth);
  if (has_days()) {
    const gui::Date d = gui::add_months(gui::date_from_days(day_), static_cast<int32_t>(month_ - month_of(day_)));
    day_ = gui::days_from_date(d);
  }
  shown_ = month_;
}

void DatePicker::move_day(int64_t by) {
  day_ = held(day_ + by, kFirstDay, kLastDay);
  shown_ = month_ = month_of(day_);
}

// The field gets this value. False if it is not allowed.
bool DatePicker::take(int64_t number) {
  if (!in_range(number, number) || !dom::date_text(type_, number, &value_)) return false;
  has_value_ = true;
  number_ = number;
  return true;
}

bool DatePicker::take_time() { return take((type_ == InputType::DateTimeLocal ? day_ * kDayMs : 0) + time_ms()); }

// Sets the hour, minute or second, and what is under it to the closest that is allowed with it.
void DatePicker::set_clock(Role role, int32_t value) {
  clock_[slot_of(role)] = value;
  for (int32_t slot = slot_of(role) + 1; slot < 3; ++slot) {
    const Role below = static_cast<Role>(static_cast<int32_t>(Role::Hour) + slot);
    const int32_t now = clock_[slot];
    for (int32_t away = 0; away < 60; ++away) {
      if (now + away < 60 && time_allowed(below, now + away)) clock_[slot] = now + away;
      else if (now - away >= 0 && time_allowed(below, now - away)) clock_[slot] = now - away;
      else continue;
      break;
    }
  }
}

DatePicker::Outcome DatePicker::choose(Role role, int64_t value) {
  Outcome out;
  switch (role) {
    case Role::Label: break;
    case Role::Previous:
    case Role::Next: {
      const int64_t by = (shows_months() ? 12 : 1) * (role == Role::Next ? 1 : -1);
      if (shown_ + by >= kFirstMonth && shown_ + by <= kLastMonth) month_ = shown_, move_months(by);
      break;
    }
    case Role::Title:
      if (type_ == InputType::Month) break;
      zoomed_ = !zoomed_;
      month_ = shown_;
      part_ = zoomed_ ? Role::Month : Role::Day;
      break;
    case Role::Month:
      if (!month_allowed(value)) break;
      month_ = value;
      if (type_ == InputType::Month) {
        out.changed = out.close = take(value);
        break;
      }
      move_months(0);
      zoomed_ = false;
      part_ = Role::Day;
      break;
    case Role::Day:
      if (!day_allowed(value)) break;
      day_ = value;
      shown_ = month_ = month_of(day_);
      if (type_ == InputType::DateTimeLocal) {
        set_clock(Role::Hour, clock_[0]);
        out.changed = take_time();
        break;
      }
      out.changed = out.close = take(type_ == InputType::Week ? week_of(value) : value);
      break;
    case Role::Hour:
    case Role::Minute:
    case Role::Second:
      if (!time_allowed(role, static_cast<int32_t>(value))) break;
      set_clock(role, static_cast<int32_t>(value));
      out.changed = take_time();
      break;
    case Role::Clear:
      if (required_) break;
      value_.clear();
      has_value_ = false;
      out.changed = out.close = true;
      break;
    case Role::Now:
      if (!has_time()) return type_ == InputType::Month ? choose(Role::Month, month_of(now_day_)) : choose(Role::Day, now_day_);
      if (type_ == InputType::DateTimeLocal) day_ = now_day_, shown_ = month_ = month_of(day_);
      clock_[2] = 0;
      clock_[1] = static_cast<int32_t>(wrapped(now_ms_, kDayMs) / 60000 % 60);
      set_clock(Role::Hour, static_cast<int32_t>(wrapped(now_ms_, kDayMs) / 3600000));
      out.changed = take_time();
      break;
    case Role::Done: out.close = true; break;
  }
  return out;
}

DatePicker::Outcome DatePicker::click(allocators::IAllocator& allocator, int32_t x, int32_t y) {
  List<Item> all(allocator);
  if (!items(&all)) [[unlikely]] return {};
  for (const Item& item : all) {
    if (item.role == Role::Label || !item.enabled) continue;
    if (x < item.rect.x || y < item.rect.y || x >= item.rect.right() || y >= item.rect.bottom()) continue;
    part_ = item.role;
    return choose(item.role, item.value);
  }
  return {};
}

DatePicker::Outcome DatePicker::key(Key key, char character, bool shift) {
  Outcome out;
  const bool column = part_ == Role::Hour || part_ == Role::Minute || part_ == Role::Second;
  if (key == Key::Character && character == ' ') key = Key::Enter;
  switch (key) {
    case Key::Escape:
      if (zoomed_) {
        zoomed_ = false;
        part_ = Role::Day;
        return out;
      }
      out.close = true;
      out.changed = !value_.view().equals(original_.view());
      (void)value_.assign(original_.view());
      return out;
    case Key::Tab: {
      Role all[12];
      const int32_t count = parts(all);
      int32_t at = 0;
      while (at < count && all[at] != part_) ++at;
      part_ = at == count ? all[0] : all[(at + (shift ? count - 1 : 1)) % count];
      return out;
    }
    case Key::Enter:
      if (column) {
        out.changed = character != ' ' && take_time();
        out.close = character != ' ';
        return out;
      }
      return choose(part_, part_ == Role::Month ? month_ : day_);
    case Key::PageUp:
    case Key::PageDown: {
      const int64_t way = key == Key::PageUp ? -1 : 1;
      if (has_calendar()) move_months(way * (shift || shows_months() ? 12 : 1));
      return out;
    }
    case Key::Character: {
      const uint32_t digit = static_cast<uint8_t>(character) - '0';
      if (!column || digit > 9) return out;
      const int32_t longer = clock_[slot_of(part_)] * 10 + static_cast<int32_t>(digit), next = longer < limit_of(part_) ? longer : static_cast<int32_t>(digit);
      return choose(part_, next);
    }
    default: break;
  }
  if (column) {
    const int32_t size = limit_of(part_), now = clock_[slot_of(part_)];
    if (key == Key::Left || key == Key::Right) {   // (to the column beside it)
      const Columns times = columns();
      const int32_t to = slot_of(part_) + (key == Key::Right ? 1 : -1);
      if (to >= 0 && to < static_cast<int32_t>(times.count)) part_ = times.roles[to];
      else if (to < 0 && has_calendar()) part_ = shows_months() ? Role::Month : Role::Day;
      return out;
    }
    const bool down = key == Key::Down || key == Key::Home;
    const int32_t from = key == Key::Home ? size - 1 : key == Key::End ? 0 : now;
    for (int32_t k = 1; k <= size; ++k) {          // (what is not allowed is passed over)
      const int32_t v = static_cast<int32_t>(wrapped(from + (down ? k : -k), size));
      if (time_allowed(part_, v)) return choose(part_, v);
    }
    return out;
  }
  if (part_ == Role::Month) {
    const int64_t of_row = wrapped(month_, kMonthColumns);
    const int64_t by = key == Key::Left ? -1 : key == Key::Right ? 1 : key == Key::Up ? -kMonthColumns : key == Key::Down ? kMonthColumns : key == Key::Home ? -of_row : kMonthColumns - 1 - of_row;
    move_months(by);
  } else if (part_ == Role::Day) {
    const bool weeks = type_ == InputType::Week;
    const int64_t of_row = weeks ? day_ - monday_of(week_of(day_)) : wrapped(day_ + 4, 7);
    const int64_t by = key == Key::Left ? (weeks ? -7 : -1) : key == Key::Right ? (weeks ? 7 : 1) : key == Key::Up ? -7 : key == Key::Down ? 7 : key == Key::Home ? -of_row : 6 - of_row;
    move_day(by);
  }
  return out;
}

}  // namespace browser
