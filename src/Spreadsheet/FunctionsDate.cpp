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

// Dates and times. A date is the number of days since 1899-12-30, a time the fraction of a day (NumberFormat.hpp).
#include "FileSystem/FileSystemTypes.hpp"
#include "Spreadsheet/Functions.hpp"
#include "Spreadsheet/NumberFormat.hpp"

namespace spreadsheet {

namespace {

constexpr int64_t kLastDay = 2958465;   // 9999-12-31

bool is_leap(int64_t year) { return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0); }
uint32_t days_in_month(int64_t year, uint32_t month) {
  static constexpr uint8_t kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  return kDays[month - 1] + (month == 2 && is_leap(year));
}

struct Date {
  int64_t serial = 0;
  int64_t year = 0;
  uint32_t month = 1, day = 1;
};

// An argument that is a date, its time left out. A number that is none is the error #NUM!.
Date date_argument(Arguments& a, uint32_t i) {
  Date d;
  const double serial = floor_of(a.number(i));
  if (!a.failed() && !(serial >= 0 && serial <= static_cast<double>(kLastDay))) a.fail(ErrorKind::Number);
  if (a.failed()) return d;
  DateTime when;
  (void)date_of(serial, &when);
  d.serial = static_cast<int64_t>(serial);
  d.year = when.year;
  d.month = when.month;
  d.day = when.day;
  return d;
}
Date date_from(int64_t serial) {
  DateTime when;
  (void)date_of(static_cast<double>(serial), &when);
  return {serial, when.year, when.month, when.day};
}

// The date `months` later (earlier if negative), at the end of a shorter month if it has no such day.
bool months_later(const Date& from, int64_t months, bool month_end, int64_t* out) {
  const int64_t all = from.year * 12 + from.month - 1 + months;
  if (all < 0) return false;
  const int64_t year = all / 12;
  const uint32_t month = static_cast<uint32_t>(all % 12) + 1, length = days_in_month(year, month);
  return day_of_date(year, month, month_end || from.day > length ? length : from.day, out);
}

// 0 for Monday to 6 for Sunday.
uint32_t weekday_of(int64_t serial) { return static_cast<uint32_t>((serial + 5) % 7); }

}  // namespace

bool day_of_date(int64_t year, int64_t month, int64_t day, int64_t* out) {
  if (magnitude(static_cast<double>(month)) > 1e6 || magnitude(static_cast<double>(day)) > 1e8 || year < 0 || year > 100000) return false;
  const int64_t months = year * 12 + month - 1;
  if (months < 1800 * 12 || months >= 10400 * 12) return false;   // (far enough for days that run the other way)
  DateTime first;
  first.year = static_cast<int32_t>(months / 12);
  first.month = static_cast<uint32_t>(months % 12) + 1;
  *out = static_cast<int64_t>(serial_of(first)) + day - 1;
  return *out >= 0 && *out <= kLastDay;
}

double now() {
  const int64_t seconds = static_cast<int64_t>(filesystem::unix_time_now()) + filesystem::local_offset_seconds();
  return 25569.0 + static_cast<double>(seconds) / 86400.0;
}
double today() { return floor_of(now()); }
int32_t this_year() {
  DateTime when;
  return date_of(today(), &when) ? when.year : 1970;
}

Value fn_date(Arguments& a) {
  int64_t year = a.whole(0);
  const int64_t month = a.whole(1), day = a.whole(2);
  if (a.failed()) return a.failure();
  if (year >= 0 && year < 1900) year += 1900;
  int64_t serial = 0;
  if (year < 0 || year > 9999 || !day_of_date(year, month, day, &serial)) return a.e.error(ErrorKind::Number);
  return a.e.number(static_cast<double>(serial));
}

Value fn_time(Arguments& a) {
  const double seconds = truncated(a.number(0)) * 3600 + truncated(a.number(1)) * 60 + truncated(a.number(2));
  if (a.failed()) return a.failure();
  if (!(seconds >= 0 && seconds < 1e12)) return a.e.error(ErrorKind::Number);
  return a.e.number(static_cast<double>(static_cast<uint64_t>(seconds) % 86400) / 86400);
}

Value fn_now(Arguments& a) { return a.e.number(a.variant == 0 ? today() : now()); }

Value fn_date_part(Arguments& a) {
  const Date d = date_argument(a, 0);
  if (a.failed()) return a.failure();
  return a.e.number(a.variant == 0 ? static_cast<double>(d.year) : a.variant == 1 ? d.month : d.day);
}

Value fn_time_part(Arguments& a) {
  const double value = a.number(0);
  if (a.failed()) return a.failure();
  if (!(value >= 0 && value <= static_cast<double>(kLastDay) + 1)) return a.e.error(ErrorKind::Number);
  const uint32_t seconds = static_cast<uint32_t>((value - floor_of(value)) * 86400 + 0.5) % 86400;
  return a.e.number(a.variant == 0 ? seconds / 3600 : a.variant == 1 ? seconds / 60 % 60 : seconds % 60);
}

namespace {
// Which day a week starts on, by the numbers WEEKDAY and WEEKNUM share: 1 and 17 Sunday, 2 and 11 Monday, 12 Tuesday ... 16 Saturday. False for others.
bool week_start(int64_t type, uint32_t* start) {
  if (type == 1) *start = 6;
  else if (type == 2) *start = 0;
  else if (type >= 11 && type <= 17) *start = static_cast<uint32_t>(type - 11);
  else return false;
  return true;
}
double iso_week(const Date& d) {
  const int64_t thursday = d.serial - weekday_of(d.serial) + 3;
  if (thursday < 2) return 52;   // (1899)
  int64_t first = 0;
  (void)day_of_date(thursday > kLastDay ? 9999 : date_from(thursday).year, 1, 1, &first);
  return static_cast<double>((thursday - first) / 7 + 1);
}
}  // namespace

Value fn_weekday(Arguments& a) {
  const Date d = date_argument(a, 0);
  const int64_t type = a.whole(1, 1);
  if (a.failed()) return a.failure();
  uint32_t start = 0;
  if (type != 3 && !week_start(type, &start)) return a.e.error(ErrorKind::Number);
  return a.e.number((weekday_of(d.serial) + 7 - start) % 7 + (type == 3 ? 0 : 1));
}

// WEEKNUM (0), ISOWEEKNUM (1).
Value fn_weeknum(Arguments& a) {
  const Date d = date_argument(a, 0);
  const int64_t type = a.variant == 1 ? 21 : a.whole(1, 1);
  if (a.failed()) return a.failure();
  if (type == 21) return a.e.number(iso_week(d));
  uint32_t start = 0;
  int64_t first = 0;
  if (!week_start(type, &start)) return a.e.error(ErrorKind::Number);
  if (!day_of_date(d.year, 1, 1, &first)) return a.e.number(1);   // (1899)
  return a.e.number(static_cast<double>((d.serial - first + (weekday_of(first) + 7 - start) % 7) / 7 + 1));
}

// EDATE (0), EOMONTH (1).
Value fn_months_later(Arguments& a) {
  const Date d = date_argument(a, 0);
  const int64_t months = a.whole(1);
  if (a.failed()) return a.failure();
  int64_t serial = 0;
  if (months < -200000 || months > 200000 || !months_later(d, months, a.variant == 1, &serial)) return a.e.error(ErrorKind::Number);
  return a.e.number(static_cast<double>(serial));
}

Value fn_datedif(Arguments& a) {
  const Date from = date_argument(a, 0), to = date_argument(a, 1);
  const StringView unit = a.text(2);
  if (a.failed()) return a.failure();
  if (from.serial > to.serial) return a.e.error(ErrorKind::Number);
  const int64_t months = (to.year - from.year) * 12 + to.month - from.month - (to.day < from.day);
  int64_t result = 0, start = 0;
  if (unit.equals_ignore_case("D")) {
    result = to.serial - from.serial;
  } else if (unit.equals_ignore_case("M")) {
    result = months;
  } else if (unit.equals_ignore_case("Y")) {
    result = months / 12;
  } else if (unit.equals_ignore_case("YM")) {
    result = months % 12;
  } else if (unit.equals_ignore_case("MD")) {   // from the day of the month of `from` that came last before `to`
    const bool passed = to.day >= from.day;
    if (!day_of_date(to.year, int64_t{to.month} - !passed, from.day, &start)) return a.e.error(ErrorKind::Number);
    result = to.serial - start;
  } else if (unit.equals_ignore_case("YD")) {   // the same for the day of the year
    const bool passed = to.month > from.month || (to.month == from.month && to.day >= from.day);
    if (!day_of_date(to.year - !passed, from.month, from.day, &start)) return a.e.error(ErrorKind::Number);
    result = to.serial - start;
  } else {
    return a.e.error(ErrorKind::Number);
  }
  return a.e.number(static_cast<double>(result));
}

Value fn_days(Arguments& a) {
  const Date to = date_argument(a, 0), from = date_argument(a, 1);
  return a.failed() ? a.failure() : a.e.number(static_cast<double>(to.serial - from.serial));
}

namespace {
// The days between two dates of a year of twelve months of 30 days, the American way or the European one.
int64_t days_360(const Date& from, const Date& to, bool european) {
  int64_t first = from.day, last = to.day, month = to.month;
  if (european) {
    first = first == 31 ? 30 : first;
    last = last == 31 ? 30 : last;
  } else {
    if (first == days_in_month(from.year, from.month)) first = 30;
    if (last == 31 && first < 30) last = 1, ++month;
    else if (last == 31) last = 30;
  }
  return (to.year - from.year) * 360 + (month - from.month) * 30 + last - first;
}
}  // namespace

Value fn_days360(Arguments& a) {
  const Date from = date_argument(a, 0), to = date_argument(a, 1);
  const bool european = a.truth(2);
  return a.failed() ? a.failure() : a.e.number(static_cast<double>(days_360(from, to, european)));
}

// How dates are counted: 30 days a month (0: American, 4: European), or the days there are, in years of their own length (1), of 360 (2) or of 365 days (3).
Value fn_yearfrac(Arguments& a) {
  Date from = date_argument(a, 0), to = date_argument(a, 1);
  const int64_t basis = a.whole(2);
  if (a.failed()) return a.failure();
  if (basis < 0 || basis > 4) return a.e.error(ErrorKind::Number);
  if (from.serial > to.serial) {
    const Date d = from;
    from = to;
    to = d;
  }
  const double days = static_cast<double>(to.serial - from.serial);
  if (basis == 2) return a.e.number(days / 360);
  if (basis == 3) return a.e.number(days / 365);
  if (basis == 4) return a.e.number(static_cast<double>(days_360(from, to, true)) / 360);
  if (basis == 0) {
    // (two ends of February count as the same day of the month)
    const bool february = from.month == 2 && from.day == days_in_month(from.year, 2);
    if (february && to.month == 2 && to.day == days_in_month(to.year, 2)) to.day = 30;
    if (from.day == 31 || february) from.day = 30;
    if (to.day == 31 && from.day == 30) to.day = 30;
    return a.e.number(static_cast<double>((to.year - from.year) * 360 + (int64_t{to.month} - from.month) * 30 + int64_t{to.day} - from.day) / 360);
  }
  // Up to a year: is there a 29th of February in it? Longer: the average length of the years.
  const bool within = to.year == from.year || (to.year == from.year + 1 && (from.month > to.month || (from.month == to.month && from.day >= to.day)));
  double length = 365;
  if (within) {
    int64_t leap_day = 0;
    if (from.year == to.year) length += is_leap(from.year);
    else if (is_leap(from.year) && day_of_date(from.year, 2, 29, &leap_day) && from.serial <= leap_day) ++length;
    else if (is_leap(to.year) && day_of_date(to.year, 2, 29, &leap_day) && to.serial >= leap_day) ++length;
  } else {
    double all = 0;
    for (int64_t y = from.year; y <= to.year; ++y) all += 365 + is_leap(y);
    length = all / static_cast<double>(to.year - from.year + 1);
  }
  return a.e.number(days / length);
}

namespace {

// Which days of a week are free (bit 0: Monday), and the holidays.
struct Calendar {
  explicit Calendar(allocators::IAllocator& allocator) : holidays(allocator) {}
  uint32_t weekend = 0x60;
  List<double> holidays;   // in order, each once
  bool is_free(int64_t day) const { return weekend >> weekday_of(day) & 1; }
  bool is_holiday(int64_t day) const {
    uint64_t low = 0, high = holidays.count();
    while (low < high) {
      const uint64_t middle = (low + high) / 2;
      if (holidays[middle] < static_cast<double>(day)) low = middle + 1;
      else high = middle;
    }
    return low < holidays.count() && holidays[low] == static_cast<double>(day);
  }
};

// The weekend and the holidays given in arguments `weekend` (0: there is none) and `holidays`.
bool read_calendar(Arguments& a, uint32_t weekend, uint32_t holidays, Calendar* out) {
  if (weekend != 0 && a.given(weekend)) {
    const Scalar& s = a[weekend].one;
    if (s.is_text()) {   // "0000011": the days from Monday on, 1 for a free one
      const StringView days = s.text();
      if (days.size() != 7) a.fail(ErrorKind::Value);
      out->weekend = 0;
      for (uint32_t i = 0; i < 7 && i < days.size(); ++i) {
        if (days[i] != '0' && days[i] != '1') a.fail(ErrorKind::Value);
        out->weekend |= static_cast<uint32_t>(days[i] == '1') << i;
      }
    } else {
      const int64_t which = a.whole(weekend);
      if (which >= 1 && which <= 7) out->weekend = which == 1 ? 0x60u : which == 2 ? 0x41u : 3u << (which - 3);   // Saturday and Sunday, Sunday and Monday ...
      else if (which >= 11 && which <= 17) out->weekend = 1u << (which + 2) % 7;                                    // Sunday only, Monday only ...
      else a.fail(ErrorKind::Number);
    }
  }
  if (a.failed()) return false;
  if (a.given(holidays)) {
    ErrorKind wrong = ErrorKind::None;
    if (!collect_numbers(a.e, a.values.subview(holidays, 1), &out->holidays, &wrong)) {
      a.fail(wrong);
      return false;
    }
    for (double& day : out->holidays.view()) day = floor_of(day);
    sort_numbers(out->holidays.view());
    uint64_t kept = 0;
    for (uint64_t i = 0; i < out->holidays.count(); ++i) {
      const double day = out->holidays[i];
      if (kept == 0 || out->holidays[kept - 1] != day) out->holidays[kept++] = day;
    }
    while (out->holidays.count() > kept) (void)out->holidays.remove_at(out->holidays.count() - 1);
  }
  return true;
}

}  // namespace

// NETWORKDAYS (0), NETWORKDAYS.INTL (1).
Value fn_networkdays(Arguments& a) {
  int64_t from = date_argument(a, 0).serial, to = date_argument(a, 1).serial;
  Calendar calendar(a.e.allocator());
  if (a.failed() || !read_calendar(a, a.variant == 1 ? 2 : 0, a.variant == 1 ? 3 : 2, &calendar)) return a.failure();
  const bool backwards = from > to;
  if (backwards) {
    const int64_t t = from;
    from = to;
    to = t;
  }
  const int64_t weeks = (to - from + 1) / 7;
  int64_t count = weeks * (7 - __builtin_popcount(calendar.weekend));
  for (int64_t day = from + weeks * 7; day <= to; ++day) count += !calendar.is_free(day);
  for (const double holiday : calendar.holidays.view())
    if (holiday >= static_cast<double>(from) && holiday <= static_cast<double>(to)) count -= !calendar.is_free(static_cast<int64_t>(holiday));
  return a.e.number(static_cast<double>(backwards ? -count : count));
}

// WORKDAY (0), WORKDAY.INTL (1).
Value fn_workday(Arguments& a) {
  int64_t day = date_argument(a, 0).serial, left = a.whole(1);
  Calendar calendar(a.e.allocator());
  if (a.failed() || !read_calendar(a, a.variant == 1 ? 2 : 0, a.variant == 1 ? 3 : 2, &calendar)) return a.failure();
  if (calendar.weekend == 0x7F) return a.e.error(ErrorKind::Value);
  const int64_t step = left < 0 ? -1 : 1;
  while (left != 0) {
    day += step;
    if (day < 0 || day > kLastDay) return a.e.error(ErrorKind::Number);
    a.e.spend(1);
    if (a.e.stopped()) [[unlikely]] return a.e.no_room();
    if (!calendar.is_free(day) && !calendar.is_holiday(day)) left -= step;
  }
  return a.e.number(static_cast<double>(day));
}

}  // namespace spreadsheet
