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

// date(), time(), datetime(), julianday(), unixepoch(), strftime() and timediff(). Days are counted as in astronomy, from noon of November 24th, 4714 BC, here in
// milliseconds; the steps and their rounding are those of SQLite, so that odd inputs give the same odd answers.
#include "Database/Sqlite/Engine.hpp"
#include "Database/Sqlite/Format.hpp"
#include "Database/Sqlite/Functions.hpp"
#include "Database/Sqlite/Numeric.hpp"
#include "FileSystem/FileSystemTypes.hpp"

namespace database::sqlite {

namespace {

constexpr int64_t kDay = 86400000, kHalfDay = 43200000, kUnixStart = 210866760000000;
constexpr int64_t kLastMoment = 464269060799999;   // the end of the year 9999

struct DateTime {
  int64_t ms = 0;                // since the first day
  int32_t year = 0, month = 0, day = 0, hour = 0, minute = 0;
  int32_t zone = 0;              // minutes
  double second = 0;             // (or the number that was given, when `raw`)
  bool has_ms = false, has_date = false, has_time = false;
  bool raw = false, bad = false, subseconds = false, utc = false, local = false;
  int32_t over = 0;              // days that the day of the month is too many for its month
};

bool in_range(int64_t ms) { return ms >= 0 && ms <= kLastMoment; }
void fail(DateTime* p) {
  *p = DateTime();
  p->bad = true;
}

void need_ms(DateTime* p) {
  if (p->has_ms) return;
  int32_t y = 2000, m = 1, d = 1;
  if (p->has_date) {
    y = p->year;
    m = p->month;
    d = p->day;
  }
  if (y < -4713 || y > 9999 || p->raw) return fail(p);
  if (m <= 2) {
    --y;
    m += 12;
  }
  const int32_t a = y / 100, b = 2 - a + a / 4;
  const int32_t x1 = 36525 * (y + 4716) / 100, x2 = 306001 * (m + 1) / 10000;
  p->ms = static_cast<int64_t>((x1 + x2 + d + b - 1524.5) * 86400000);
  p->has_ms = true;
  if (!p->has_time) return;
  p->ms += p->hour * int64_t{3600000} + p->minute * int64_t{60000} + static_cast<int64_t>(p->second * 1000 + 0.5);
  if (p->zone) {
    p->ms -= p->zone * int64_t{60000};
    p->has_date = p->has_time = false;
    p->zone = 0;
    p->utc = true;
    p->local = false;
  }
}

void need_date(DateTime* p) {
  if (p->has_date) return;
  if (!p->has_ms) {
    p->year = 2000;
    p->month = p->day = 1;
  } else if (!in_range(p->ms)) {
    return fail(p);
  } else {
    const int32_t z = static_cast<int32_t>((p->ms + kHalfDay) / kDay);
    const int32_t alpha = static_cast<int32_t>((z - 1867216.25) / 36524.25);
    const int32_t a = z + 1 + alpha - alpha / 4;
    const int32_t b = a + 1524;
    const int32_t c = static_cast<int32_t>((b - 122.1) / 365.25);
    const int32_t d = 36525 * (c & 32767) / 100;
    const int32_t e = static_cast<int32_t>((b - d) / 30.6001);
    p->day = b - d - static_cast<int32_t>(30.6001 * e);
    p->month = e < 14 ? e - 1 : e - 13;
    p->year = p->month > 2 ? c - 4716 : c - 4715;
  }
  p->has_date = true;
}

void need_time(DateTime* p) {
  if (p->has_time) return;
  need_ms(p);
  const int32_t of_day = static_cast<int32_t>((p->ms + kHalfDay) % kDay);
  p->second = (of_day % 60000) / 1000.0;
  p->minute = of_day / 60000 % 60;
  p->hour = of_day / 3600000;
  p->raw = false;
  p->has_time = true;
}
void need_both(DateTime* p) {
  need_date(p);
  need_time(p);
}
void only_ms(DateTime* p) {
  p->has_date = p->has_time = false;
  p->zone = 0;
}
void find_over(DateTime* p) {
  const bool leap = p->year % 4 == 0 && (p->year % 100 != 0 || p->year % 400 == 0);
  if (p->day <= 28 || (1 << p->month & 0x15AA)) p->over = 0;
  else if (p->month != 2) p->over = p->day == 31;
  else p->over = p->day - (leap ? 29 : 28);
}
void normal_month(DateTime* p) {
  const int32_t years = p->month > 0 ? (p->month - 1) / 12 : (p->month - 12) / 12;
  p->year += years;
  p->month -= years * 12;
}

// --- Reading
struct Reader {
  StringView text;
  uint64_t at = 0;
  char peek(uint64_t ahead = 0) const { return at + ahead < text.size() ? text[at + ahead] : '\0'; }
  bool end() const { return peek() == '\0'; }
  void blanks() { while (is_space(peek())) ++at; }
  // A number with exactly so many digits.
  bool number(uint32_t digits, int32_t least, int32_t most, int32_t* out) {
    int32_t n = 0;
    for (uint32_t i = 0; i < digits; ++i) {
      if (!is_digit(peek(i))) return false;
      n = n * 10 + (peek(i) - '0');
    }
    if (n < least || n > most) return false;
    at += digits;
    *out = n;
    return true;
  }
  bool take(char c) {
    if (peek() != c) return false;
    ++at;
    return true;
  }
};

bool read_zone(Reader& r, DateTime* p) {
  r.blanks();
  p->zone = 0;
  if (r.end()) return true;
  const char c = r.peek();
  if (c == 'Z' || c == 'z') {
    ++r.at;
    p->local = false;
    p->utc = true;
  } else if (c == '+' || c == '-') {
    ++r.at;
    int32_t h, m;
    if (!r.number(2, 0, 14, &h) || !r.take(':') || !r.number(2, 0, 59, &m)) return false;
    p->zone = (c == '-' ? -1 : 1) * (m + h * 60);
    if (p->zone == 0) {
      p->local = false;
      p->utc = true;
    }
  } else {
    return false;
  }
  r.blanks();
  return r.end();
}

bool read_time(Reader& r, DateTime* p) {
  int32_t h, m, s = 0;
  double part = 0;
  if (!r.number(2, 0, 24, &h) || !r.take(':') || !r.number(2, 0, 59, &m)) return false;
  if (r.take(':')) {
    if (!r.number(2, 0, 59, &s)) return false;
    if (r.peek() == '.' && is_digit(r.peek(1))) {
      double scale = 1;
      for (++r.at; is_digit(r.peek()); ++r.at) {
        part = part * 10 + (r.peek() - '0');
        scale *= 10;
      }
      part /= scale;
    }
  }
  p->has_ms = p->raw = false;
  p->has_time = true;
  p->hour = h;
  p->minute = m;
  p->second = s + part;
  return read_zone(r, p);
}

bool read_date(Reader r, DateTime* p) {
  const bool negative = r.take('-');
  int32_t y, m, d;
  if (!r.number(4, 0, 9999, &y) || !r.take('-') || !r.number(2, 1, 12, &m) || !r.take('-') || !r.number(2, 1, 31, &d)) return false;
  while (is_space(r.peek()) || r.peek() == 'T') ++r.at;
  DateTime keep = *p;
  const Reader start = r;
  if (!read_time(r, p)) {
    if (!start.end()) {
      *p = keep;
      return false;
    }
    p->has_time = false;
  }
  p->has_ms = false;
  p->has_date = true;
  p->year = negative ? -y : y;
  p->month = m;
  p->day = d;
  find_over(p);
  if (p->zone) need_ms(p);
  return true;
}

bool impure(Call& c) {
  if (!c.engine.pure_use) return false;
  (void)c.fail("non-deterministic use of ", c.info.name, "() in ", c.engine.pure_use);
  return true;
}
bool set_now(Call& c, DateTime* p) {
  if (impure(c)) return false;
  int64_t ms;
  const int64_t seconds = c.engine.seconds_now(&ms);
  p->ms = seconds * 1000 + ms + kUnixStart;
  p->has_ms = p->utc = true;
  p->local = false;
  only_ms(p);
  return true;
}
void set_number(DateTime* p, double r) {
  p->second = r;
  p->raw = true;
  if (r >= 0 && r < 5373484.5) {
    p->ms = static_cast<int64_t>(r * 86400000.0 + 0.5);
    p->has_ms = true;
  }
}
void from_unix(DateTime* p, double seconds) {
  only_ms(p);
  p->ms = static_cast<int64_t>(seconds * 1000.0 + static_cast<double>(kUnixStart) + 0.5);
  p->has_ms = true;
  p->raw = false;
}

bool read_moment(Call& c, StringView text, DateTime* p) {
  double r;
  if (read_date(Reader{text}, p)) return true;
  Reader time{text};
  if (read_time(time, p)) return true;
  *p = DateTime();
  if (same_name(text, "now")) return set_now(c, p);
  if (static_cast<int8_t>(read_real(text, &r)) > 0) return set_number(p, r), true;
  if (same_name(text, "subsec") || same_name(text, "subsecond")) {
    p->subseconds = true;
    return set_now(c, p);
  }
  return false;
}

// One modifier ("+1 day", "start of month", ...), the `index`th argument.
bool modify(Call& c, StringView z, DateTime* p, uint64_t index) {
  const auto begins = [&](const char* with) { return z.size() >= StringView(with).size() && same_name(z.first(StringView(with).size()), with); };
  if (z.empty()) return false;
  switch (lower(z[0])) {
    case 'a':
      if (!same_name(z, "auto") || index > 1) return false;
      if (p->raw && !p->has_ms && p->second >= -210866760000.0 && p->second <= 253402300799.0) from_unix(p, p->second);
      else if (!p->raw || p->has_ms) p->raw = false;
      return true;
    case 'c': case 'f':
      if (!same_name(z, "ceiling") && !same_name(z, "floor")) return false;
      need_ms(p);
      if (lower(z[0]) == 'f') p->ms -= p->over * kDay;
      else p->over = 0;
      only_ms(p);
      return true;
    case 'j':
      if (!same_name(z, "julianday") || index > 1 || !p->has_ms || !p->raw) return false;
      p->raw = false;
      return true;
    case 'l': {
      if (!same_name(z, "localtime")) return false;
      if (impure(c)) return false;
      if (!p->local) {
        need_ms(p);
        p->ms += filesystem::local_offset_seconds() * int64_t{1000};
        only_ms(p);
      }
      p->utc = false;
      p->local = true;
      return true;
    }
    case 'u':
      if (same_name(z, "unixepoch") && p->raw) {
        if (index > 1) return false;
        const double r = p->second * 1000.0 + static_cast<double>(kUnixStart);
        if (!(r >= 0 && r < static_cast<double>(kLastMoment + 1))) return false;
        from_unix(p, p->second);
        return true;
      }
      if (!same_name(z, "utc") || impure(c)) return false;
      if (!p->utc) {
        need_ms(p);
        p->ms -= filesystem::local_offset_seconds() * int64_t{1000};
        only_ms(p);
        p->utc = true;
        p->over = 0;
        p->local = p->subseconds = false;   // (SQLite forgets what was asked for before)
      }
      return true;
    case 'w': {
      double r;
      if (!begins("weekday ") || static_cast<int8_t>(read_real(z.substr(8), &r)) <= 0 || !(r >= 0 && r < 7) || static_cast<double>(static_cast<int32_t>(r)) != r) return false;
      need_both(p);
      p->zone = 0;
      p->has_ms = false;
      need_ms(p);
      const int32_t wanted = static_cast<int32_t>(r);
      int64_t have = (p->ms + 129600000) / kDay % 7;
      if (have > wanted) have -= 7;
      p->ms += (wanted - have) * kDay;
      only_ms(p);
      return true;
    }
    case 's': {
      if (same_name(z, "subsec") || same_name(z, "subsecond")) return p->subseconds = true;
      if (!begins("start of ") || (!p->has_ms && !p->has_date && !p->has_time)) return false;
      const StringView what = z.substr(9);
      need_date(p);
      p->has_time = true;
      p->hour = p->minute = 0;
      p->second = 0;
      p->raw = p->has_ms = false;
      p->zone = 0;
      if (same_name(what, "month")) p->day = 1;
      else if (same_name(what, "year")) p->month = p->day = 1;
      else if (!same_name(what, "day")) return false;
      return true;
    }
    default: break;
  }
  const char sign = z[0];
  if (sign != '+' && sign != '-' && !is_digit(sign)) return false;
  uint64_t n = 1;
  for (; n < z.size() && z[n] != ':' && !is_space(z[n]); ++n) {
    int32_t ignored;
    Reader year{z, 1};
    if (z[n] == '-' && n == 5 && year.number(4, 0, 9999, &ignored)) break;
  }
  double r;
  if (static_cast<int8_t>(read_real(z.first(n), &r)) <= 0) return false;
  uint64_t clock = sign == '+' || sign == '-' ? 1 : 0;   // where the HH:MM is
  bool has_clock = n < z.size() && z[n] == ':';
  if (n < z.size() && z[n] == '-') {   // +YYYY-MM-DD
    Reader d{z, 1};
    int32_t years, months, days;
    if (sign != '+' && sign != '-') return false;
    if (!d.number(4, 0, 9999, &years) || !d.take('-') || !d.number(2, 0, 11, &months) || !d.take('-') || !d.number(2, 0, 30, &days)) return false;
    need_both(p);
    p->has_ms = false;
    if (sign == '-') {
      p->year -= years;
      p->month -= months;
      days = -days;
    } else {
      p->year += years;
      p->month += months;
    }
    normal_month(p);
    find_over(p);
    need_ms(p);
    p->has_date = p->has_time = false;
    p->ms += days * kDay;
    if (d.end()) return true;
    if (!is_space(d.peek())) return false;
    ++d.at;
    clock = d.at;
    int32_t h, m;
    if (!d.number(2, 0, 24, &h) || !d.take(':') || !d.number(2, 0, 59, &m)) return false;
    has_clock = true;
  }
  if (has_clock) {
    Reader t{z, clock};
    DateTime span;
    if (!read_time(t, &span)) return false;
    need_ms(&span);
    span.ms -= kHalfDay;
    span.ms %= kDay;
    if (sign == '-') span.ms = -span.ms;
    need_ms(p);
    only_ms(p);
    p->ms += span.ms;
    return true;
  }
  Reader unit{z, n};
  unit.blanks();
  StringView name = z.substr(unit.at);
  if (name.size() > 10 || name.size() < 3) return false;
  if (lower(name[name.size() - 1]) == 's') name = name.first(name.size() - 1);
  need_ms(p);
  p->over = 0;
  struct Unit {
    const char* name;
    double limit, seconds;
  };
  static constexpr Unit kUnits[] = {{"second", 4.6427e+14, 1}, {"minute", 7.7379e+12, 60}, {"hour", 1.2897e+11, 3600}, {"day", 5373485, 86400}, {"month", 176546, 2592000}, {"year", 14713, 31536000}};
  bool done = false;
  const double rounder = r < 0 ? -0.5 : 0.5;
  for (uint32_t i = 0; i < 6 && !done; ++i) {
    const Unit& u = kUnits[i];
    if (!same_name(name, u.name) || !(r > -u.limit && r < u.limit)) continue;
    if (i >= 4) {
      need_both(p);
      if (i == 4) {
        p->month += static_cast<int32_t>(r);
        normal_month(p);
      } else {
        p->year += static_cast<int32_t>(r);
      }
      find_over(p);
      p->has_ms = false;
      r -= static_cast<int32_t>(r);
    }
    need_ms(p);
    p->ms += static_cast<int64_t>(r * 1000.0 * u.seconds + rounder);
    done = true;
  }
  only_ms(p);
  return done;
}

// Reads the arguments from `first` on. False: the answer is NULL (or the fault says what went wrong).
bool read_arguments(Call& c, uint64_t first, uint64_t end, DateTime* p) {
  *p = DateTime();
  if (first >= end) return set_now(c, p);
  for (uint64_t i = first; i < end; ++i) {
    const Value& v = c.arg(i);
    if (i == first && v.is_number()) {
      set_number(p, value_real(v));
      continue;
    }
    if (v.is_null()) return false;
    String scratch(c.allocator);
    StringView text;
    if (!value_text(v, &scratch, &text, c.engine.encoding())) [[unlikely]] return c.fault.set(Code::NoMem);
    for (uint64_t k = 0; k < text.size(); ++k)
      if (text[k] == '\0') text = text.first(k);
    if (i == first ? !read_moment(c, text, p) : !modify(c, text, p, i - first)) return false;
  }
  need_ms(p);
  if (p->bad || !in_range(p->ms)) return false;
  if (end - first == 1 && p->has_date && p->day > 28) p->has_date = false;   // (February 30th is March 1st)
  return true;
}

// --- Writing
bool put(String* out, int64_t value, int32_t width, bool zeros = true) {
  FormatSpec spec;
  spec.type = 'd';
  spec.width = width;
  spec.zero_pad = zeros;
  return append_formatted_integer(out, value, spec);
}
bool put_real(String* out, double value, int32_t width, int32_t precision, char type) {
  FormatSpec spec;
  spec.type = type;
  spec.width = width;
  spec.precision = precision;
  spec.zero_pad = width > 0;
  return append_formatted_real(out, value, spec);
}
bool put_date(String* out, const DateTime& d) {
  return (d.year >= 0 || out->push_back('-')) && put(out, d.year < 0 ? -d.year : d.year, 4) && out->push_back('-') && put(out, d.month, 2) && out->push_back('-') && put(out, d.day, 2);
}
bool put_time(String* out, const DateTime& d) {
  if (!put(out, d.hour, 2) || !out->push_back(':') || !put(out, d.minute, 2) || !out->push_back(':')) return false;
  if (!d.subseconds) return put(out, static_cast<int32_t>(d.second), 2);
  const int32_t ms = static_cast<int32_t>(1000 * d.second + 0.5);
  return put(out, ms / 1000, 2) && out->push_back('.') && put(out, ms % 1000, 3);
}

enum : uint32_t { kDate = 1, kTime = 2, kJulian = 4, kUnix = 8, kNoArguments = 16 };

bool fn_moment(Call& c) {
  DateTime d;
  if (!read_arguments(c, 0, c.count(), &d)) return !c.fault.any();
  const uint32_t what = c.info.data;
  if (what & kJulian) return c.result.set_real(static_cast<double>(d.ms) / 86400000.0), true;
  if (what & kUnix) {
    if (d.subseconds) c.result.set_real(static_cast<double>(d.ms - kUnixStart) / 1000.0);
    else c.result.set_integer(d.ms / 1000 - kUnixStart / 1000);
    return true;
  }
  need_both(&d);
  if (d.bad) return true;
  String s(c.allocator);
  if ((what & kDate) && !put_date(&s, d)) [[unlikely]] return false;
  if ((what & kDate) && (what & kTime) && !s.push_back(' ')) [[unlikely]] return false;
  if ((what & kTime) && !put_time(&s, d)) [[unlikely]] return false;
  return c.give_text(s);
}

int32_t days_after_monday(const DateTime& d) { return static_cast<int32_t>((d.ms + kHalfDay) / kDay % 7); }
int32_t days_after_sunday(const DateTime& d) { return static_cast<int32_t>((d.ms + 129600000) / kDay % 7); }
int32_t days_after_new_year(const DateTime& d) {
  DateTime first = d;
  first.has_ms = false;
  first.month = first.day = 1;
  need_ms(&first);
  return static_cast<int32_t>((d.ms - first.ms + kHalfDay) / kDay);
}

bool fn_strftime(Call& c) {
  if (c.count() == 0 || c.arg(0).is_null()) return true;
  String scratch(c.allocator), s(c.allocator);
  StringView f;
  DateTime d;
  if (!value_text(c.arg(0), &scratch, &f)) [[unlikely]] return false;
  if (!read_arguments(c, 1, c.count(), &d)) return !c.fault.any();
  need_ms(&d);
  need_both(&d);
  if (d.bad) return true;
  for (uint64_t i = 0; i < f.size() && f[i] != '\0'; ++i) {
    if (f[i] != '%') {
      if (!s.push_back(f[i])) [[unlikely]] return false;
      continue;
    }
    if (++i == f.size()) return true;
    const int32_t half = d.hour > 12 ? d.hour - 12 : d.hour == 0 ? 12 : d.hour;
    bool ok = true;
    switch (f[i]) {
      case 'd': ok = put(&s, d.day, 2); break;
      case 'e': ok = put(&s, d.day, 2, false); break;
      case 'f': ok = put_real(&s, d.second > 59.999 ? 59.999 : d.second, 6, 3, 'f'); break;
      case 'F': ok = put(&s, d.year, 4) && s.push_back('-') && put(&s, d.month, 2) && s.push_back('-') && put(&s, d.day, 2); break;
      case 'G': case 'g': case 'V': {
        DateTime thursday = d;   // (the week belongs to the year its Thursday is in)
        thursday.ms += (3 - days_after_monday(d)) * kDay;
        thursday.has_date = false;
        need_date(&thursday);
        ok = f[i] == 'V' ? put(&s, days_after_new_year(thursday) / 7 + 1, 2) : f[i] == 'g' ? put(&s, thursday.year % 100, 2) : put(&s, thursday.year, 4);
        break;
      }
      case 'H': ok = put(&s, d.hour, 2); break;
      case 'k': ok = put(&s, d.hour, 2, false); break;
      case 'I': ok = put(&s, half, 2); break;
      case 'l': ok = put(&s, half, 2, false); break;
      case 'j': ok = put(&s, days_after_new_year(d) + 1, 3); break;
      case 'J': ok = put_real(&s, static_cast<double>(d.ms) / 86400000.0, 0, 16, 'g'); break;
      case 'm': ok = put(&s, d.month, 2); break;
      case 'M': ok = put(&s, d.minute, 2); break;
      case 'p': ok = s.append(d.hour >= 12 ? "PM" : "AM"); break;
      case 'P': ok = s.append(d.hour >= 12 ? "pm" : "am"); break;
      case 'R': ok = put(&s, d.hour, 2) && s.push_back(':') && put(&s, d.minute, 2); break;
      case 's':
        if (d.subseconds) ok = put_real(&s, static_cast<double>(d.ms - kUnixStart) / 1000.0, 0, 3, 'f');
        else ok = s.append_int(d.ms / 1000 - kUnixStart / 1000);
        break;
      case 'S': ok = put(&s, static_cast<int32_t>(d.second), 2); break;
      case 'T': ok = put(&s, d.hour, 2) && s.push_back(':') && put(&s, d.minute, 2) && s.push_back(':') && put(&s, static_cast<int32_t>(d.second), 2); break;
      case 'u': ok = s.append_int(days_after_monday(d) + 1); break;
      case 'w': ok = s.append_int(days_after_sunday(d)); break;
      case 'U': ok = put(&s, (days_after_new_year(d) - days_after_sunday(d) + 7) / 7, 2); break;
      case 'W': ok = put(&s, (days_after_new_year(d) - days_after_monday(d) + 7) / 7, 2); break;
      case 'Y': ok = put(&s, d.year, 4); break;
      case '%': ok = s.push_back('%'); break;
      default: return true;
    }
    if (!ok) [[unlikely]] return false;
  }
  return c.give_text(s);
}

bool fn_timediff(Call& c) {
  DateTime a, b;
  if (!read_arguments(c, 0, 1, &a) || !read_arguments(c, 1, 2, &b)) return !c.fault.any();
  need_both(&a);
  need_both(&b);
  const bool minus = a.ms < b.ms;
  int32_t years = minus ? b.year - a.year : a.year - b.year;
  if (years) {
    b.year = a.year;
    b.has_ms = false;
    need_ms(&b);
  }
  int32_t months = minus ? b.month - a.month : a.month - b.month;
  if (months < 0) {
    --years;
    months += 12;
  }
  if (months) {
    b.month = a.month;
    b.has_ms = false;
    need_ms(&b);
  }
  while (minus ? a.ms > b.ms : a.ms < b.ms) {
    if (--months < 0) {
      months = 11;
      --years;
    }
    b.month += minus ? 1 : -1;
    if (b.month < 1) {
      b.month = 12;
      --b.year;
    } else if (b.month > 12) {
      b.month = 1;
      ++b.year;
    }
    b.has_ms = false;
    need_ms(&b);
    if (b.bad) return true;
  }
  a.ms = (minus ? b.ms - a.ms : a.ms - b.ms) + int64_t{148699540800000};   // (the first of a month, at midnight)
  only_ms(&a);
  need_both(&a);
  String s(c.allocator);
  return s.push_back(minus ? '-' : '+') && put(&s, years, 4) && s.push_back('-') && put(&s, months, 2) && s.push_back('-') && put(&s, a.day - 1, 2) && s.push_back(' ') && put(&s, a.hour, 2) &&
         s.push_back(':') && put(&s, a.minute, 2) && s.push_back(':') && put_real(&s, a.second, 6, 3, 'f') && c.give_text(s);
}

constexpr FunctionInfo kDates[] = {
    {"current_date", 0, 0, kConstantInStatement, Aggregate::None, fn_moment, kDate},
    {"current_time", 0, 0, kConstantInStatement, Aggregate::None, fn_moment, kTime},
    {"current_timestamp", 0, 0, kConstantInStatement, Aggregate::None, fn_moment, kDate | kTime},
    {"date", 0, -1, kConstantInStatement, Aggregate::None, fn_moment, kDate},
    {"datetime", 0, -1, kConstantInStatement, Aggregate::None, fn_moment, kDate | kTime},
    {"julianday", 0, -1, kConstantInStatement, Aggregate::None, fn_moment, kJulian},
    {"strftime", 1, -1, kConstantInStatement, Aggregate::None, fn_strftime, 0},
    {"time", 0, -1, kConstantInStatement, Aggregate::None, fn_moment, kTime},
    {"timediff", 2, 2, kConstantInStatement, Aggregate::None, fn_timediff, 0},
    {"unixepoch", 0, -1, kConstantInStatement, Aggregate::None, fn_moment, kUnix},
};

}  // namespace

ArrayView<const FunctionInfo> date_functions() { return ArrayView<const FunctionInfo>(kDates); }

}  // namespace database::sqlite
