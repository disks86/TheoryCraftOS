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

// Text functions, and text that reads as a number.
#include "Script/Number.hpp"
#include "Spreadsheet/Functions.hpp"
#include "Spreadsheet/NumberFormat.hpp"
#include "Utility/FixedString.hpp"

namespace spreadsheet {

// ----------------------------------------------------------------------------------------------------------------------------------------------------
// Text as a number

namespace {

constexpr const char* kCurrencies[] = {"$", "\xE2\x82\xAC", "\xC2\xA3", "\xC2\xA5"};   // $ EUR GBP JPY

bool take(StringView* text, StringView what) {
  if (!text->starts_with(what)) return false;
  *text = text->substr(what.size()).trimmed();
  return true;
}
bool take_end(StringView* text, StringView what) {
  if (!text->ends_with(what)) return false;
  *text = text->first(text->size() - what.size()).trimmed();
  return true;
}

// "1,234,567.5": the commas stand where thousands end. The digits without them go to `plain`.
bool without_commas(StringView text, FixedString<64>* plain) {
  uint32_t run = 0, groups = 0;
  bool in_front = true;
  for (const char c : text) {
    if (c == ',' && in_front) {
      if (run == 0 || run > 3 || (groups > 0 && run != 3)) return false;
      ++groups;
      run = 0;
      continue;
    }
    if (in_front && !is_digit(c)) {
      in_front = false;
      if (groups > 0 && run != 3) return false;
    }
    run += is_digit(c);
    if (!plain->append(StringView(&c, 1))) return false;
  }
  return groups == 0 || !in_front || run == 3;
}

bool whole_number(StringView text, double* out) {
  if (text.empty() || text.size() > 9) return false;
  double n = 0;
  for (const char c : text) {
    if (!is_digit(c)) return false;
    n = n * 10 + (c - '0');
  }
  *out = n;
  return true;
}

// Money, percentages, thousands and fractions: "$1,234.50", "(5)", "12 %", "-1 1/2".
bool amount_of_text(StringView text, double* out) {
  bool negative = false, bracket = false, money = false, sign = false, percent = false;
  for (bool more = true; more;) {
    more = false;
    if (!bracket && take(&text, "(")) more = bracket = true;
    if (!sign && text.starts_with('-')) negative = true;
    if (!sign && (take(&text, "-") || take(&text, "+"))) more = sign = true;
    for (const char* currency : kCurrencies)
      if (!money && take(&text, currency)) more = money = true;
  }
  if (bracket && (sign || !take_end(&text, ")"))) return false;
  if (take_end(&text, "%")) percent = true;
  for (const char* currency : kCurrencies)
    if (!money && take_end(&text, currency)) money = true;
  if (text.empty() || !(is_digit(text[0]) || text[0] == '.')) return false;
  double value = 0;
  StringView front, fraction, top, bottom;
  if (text.split_once(' ', &front, &fraction)) {   // 1 1/2
    double whole = 0, n = 0, d = 0;
    if (!fraction.trimmed().split_once('/', &top, &bottom) || !whole_number(front, &whole) || !whole_number(top, &n) || !whole_number(bottom, &d) || d == 0) return false;
    value = whole + n / d;
  } else {
    FixedString<64> plain;
    if (!without_commas(text, &plain) || !Sheet::parse_number(plain.view(), &value)) return false;
  }
  if (percent) value /= 100;
  *out = negative || bracket ? -value : value;
  return true;
}

// 12:30, 12:30:15.5, 1:30 PM, 5 PM: part of a day. `alone`: more than 24 hours are fine too.
bool time_of_text(StringView text, bool alone, double* out) {
  bool morning = false, evening = false;
  if (text.size() > 2) {
    const StringView end = text.last(2);
    morning = end.equals_ignore_case("AM");
    evening = end.equals_ignore_case("PM");
    if (morning || evening) text = text.first(text.size() - 2).trimmed();
  }
  const bool half = morning || evening;
  double parts[3] = {0, 0, 0};
  uint32_t count = 0;
  StringView part;
  while (text.next_token(':', &part)) {
    if (count == 3) return false;
    if (count == 2) {
      if (part.empty() || !is_digit(part[0]) || part.contains('e') || part.contains('E') || !Sheet::parse_number(part, &parts[2])) return false;
    } else if (!whole_number(part, &parts[count])) {
      return false;
    }
    ++count;
  }
  if (count < (half ? 1 : 2) || parts[1] >= 60 || parts[2] >= 60) return false;
  if (half ? parts[0] < 1 || parts[0] > 12 : parts[0] > (alone ? 9999 : 23)) return false;
  if (half) parts[0] = (parts[0] == 12 ? 0 : parts[0]) + (evening ? 12 : 0);
  *out = (parts[0] * 3600 + parts[1] * 60 + parts[2]) / 86400;
  return true;
}

// The month a word names: January, Jan. 0: none.
uint32_t month_of(StringView word) {
  static constexpr const char* kMonths[12] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
  for (uint32_t m = 0; m < 12; ++m)
    if (word.equals_ignore_case(kMonths[m]) || word.equals_ignore_case(StringView(kMonths[m]).first(3))) return m + 1;
  return 0;
}

// 5/1/2024 (the month first), 2024-05-01, 1-May-24, May 1, 2024, May 2024, 5/1.
bool date_of_text(StringView text, double* out) {
  double numbers[3] = {0, 0, 0};
  uint64_t digits[3] = {0, 0, 0};
  uint32_t count = 0, month = 0, month_at = 0;
  char between = 0;   // what stands between the numbers
  for (uint64_t at = 0; at < text.size();) {
    const uint64_t start = at;
    if (is_digit(text[at])) {
      while (at < text.size() && is_digit(text[at])) ++at;
      if (count == 3 || at - start > 4 || !whole_number(text.substr(start, at - start), &numbers[count])) return false;
      digits[count++] = at - start;
    } else if (is_letter(text[at])) {
      while (at < text.size() && is_letter(text[at])) ++at;
      if (month != 0) return false;
      month = month_of(text.substr(start, at - start));
      month_at = count;
      if (month == 0) return false;
    } else {
      char separator = ' ';
      for (; at < text.size() && !is_digit(text[at]) && !is_letter(text[at]); ++at) {
        if (text[at] == ' ') continue;
        if (separator != ' ' || (text[at] != '-' && text[at] != '/' && text[at] != ',')) return false;
        separator = text[at];
      }
      if (start == 0 || at >= text.size()) return false;
      if (between != 0 && between != separator && separator != ',' && between != ' ') return false;
      between = separator;
    }
  }
  if (month == 0 && between != '-' && between != '/') return false;
  double year = this_year(), day = 1;
  uint64_t year_digits = 4;
  if (month != 0) {
    if (count == 0 || month_at > 1 || count > 2) return false;
    if (count == 2 || (digits[0] <= 2 && numbers[0] <= 31)) day = numbers[0];
    else year = numbers[0], year_digits = digits[0];
    if (count == 2) year = numbers[1], year_digits = digits[1];
  } else if (count == 3 && digits[0] == 4) {
    year = numbers[0];
    month = static_cast<uint32_t>(numbers[1]);
    day = numbers[2];
  } else if (count == 3) {
    month = static_cast<uint32_t>(numbers[0]);
    day = numbers[1];
    year = numbers[2];
    year_digits = digits[2];
  } else if (count == 2) {
    const bool year_first = digits[0] == 4;
    month = static_cast<uint32_t>(numbers[year_first ? 1 : 0]);
    if (year_first) year = numbers[0];
    else if (digits[1] == 4) year = numbers[1];
    else day = numbers[1];
  } else {
    return false;
  }
  if (year_digits == 3) return false;
  if (year_digits <= 2) year += year < 30 ? 2000 : 1900;
  int64_t first = 0, next = 0;
  if (month < 1 || month > 12 || day < 1 || year < 1900) return false;
  if (!day_of_date(static_cast<int64_t>(year), month, 1, &first)) return false;
  if (!day_of_date(static_cast<int64_t>(year), int64_t{month} + 1, 1, &next)) next = first + 31;
  if (first + static_cast<int64_t>(day) > next) return false;
  *out = static_cast<double>(first) + day - 1;
  return true;
}

bool moment_of_text(StringView text, double* out) {
  // The time is what has a ':' in it, or AM or PM at the end.
  uint64_t at = text.find(':');
  const bool half = text.size() > 2 && (text.last(2).equals_ignore_case("AM") || text.last(2).equals_ignore_case("PM"));
  if (at == StringView::npos && half) {
    at = text.size() - 2;
    while (at > 0 && text[at - 1] == ' ') --at;
  }
  if (at == StringView::npos) return date_of_text(text, out);
  while (at > 0 && is_digit(text[at - 1])) --at;
  double day = 0, time = 0;
  StringView date = text.first(at);
  if (date.ends_with('T')) date = date.first(date.size() - 1);   // 2024-05-01T12:30
  else if (!date.empty() && !date.ends_with(' ')) return false;
  date = date.trimmed();
  if (!time_of_text(text.substr(at), date.empty(), &time) || (!date.empty() && !date_of_text(date, &day))) return false;
  *out = day + time;
  return true;
}

}  // namespace

bool number_of_text(StringView text, double* out) {
  text = text.trimmed();
  if (text.empty() || text.size() > 64) return false;
  return Sheet::parse_number(text, out) || amount_of_text(text, out) || moment_of_text(text, out);
}

// DATEVALUE (0: the day only), TIMEVALUE (1).
Value fn_datevalue(Arguments& a) {
  const StringView text = a.text(0).trimmed();
  if (a.failed()) return a.failure();
  double value = 0;
  if (!a[0].one.is_text() || text.size() > 64 || !moment_of_text(text, &value)) return a.e.error(ErrorKind::Value);
  return a.e.number(a.variant == 0 ? floor_of(value) : value - floor_of(value));
}

Value fn_value(Arguments& a) {
  if (a[0].one.is_truth()) return a.e.error(ErrorKind::Value);
  const double value = a.number(0);
  return a.failed() ? a.failure() : a.e.number(value);
}

Value fn_numbervalue(Arguments& a) {
  const StringView text = a.text(0), decimal = a.text(1, "."), group = a.text(2, ",");
  if (a.failed()) return a.failure();
  if (decimal.empty() || (a.given(2) && group.empty())) return a.e.error(ErrorKind::Value);
  TextBuilder plain(a.e.allocator());
  uint32_t percents = 0;
  bool point = false, bad = false;
  for (uint64_t at = 0; at < text.size();) {
    const uint64_t start = at;
    const uint32_t c = next_character(text, &at);
    uint64_t zero = 0, first = 0;
    if (c == next_character(decimal, &zero)) {
      bad = bad || point;
      point = true;
      plain.add('.');
    } else if (c == ' ' || (!group.empty() && c == next_character(group, &first))) {
      bad = bad || (point && c != ' ');   // (no thousands after the point)
    } else if (c == '%') {
      ++percents;
    } else {
      bad = bad || percents > 0;
      plain.add(text.substr(start, at - start));
    }
  }
  double value = 0;
  if (bad || (!plain.view().empty() && !Sheet::parse_number(plain.view(), &value))) return a.e.error(ErrorKind::Value);
  for (; percents > 0; --percents) value /= 100;
  return a.e.number(value);
}

// ----------------------------------------------------------------------------------------------------------------------------------------------------
// Building text

namespace {
constexpr uint64_t kMaxBytes = FormulaEvaluator::kMaxText * 4;   // a text with more has too many characters for a cell

Value built(FormulaEvaluator& e, const TextBuilder& text) {
  if (!text.ok()) [[unlikely]] e.memory().set_failed();
  return e.text(text.view());
}
}  // namespace

Value fn_concat(Arguments& a) {
  TextBuilder out(a.e.allocator());
  for (const Value& value : a.values) {
    a.e.each(value, [&](const Scalar& s, uint64_t times, const Area*, uint32_t, uint32_t) {
      if (s.is_error()) a.fail(s.error());
      const StringView part = a.e.to_text(s);
      for (uint64_t i = 0; i < times && !part.empty() && out.view().size() <= kMaxBytes; ++i) out.add(part);
      return !a.failed() && out.view().size() <= kMaxBytes;
    });
    if (a.failed()) return a.failure();
  }
  return built(a.e, out);
}

Value fn_textjoin(Arguments& a) {
  const bool skip_empty = a.truth(1);
  if (a.failed()) return a.failure();
  // What goes between: one text, or several that take turns.
  List<StringView> between(a.e.allocator());
  auto go_through = [&](const Value& value, auto f) {   // with the empty cells, along the rows
    if (value.is_areas() && value.areas.size() != 1) a.fail(ErrorKind::Value);
    const uint32_t rows = a.e.rows(value), columns = a.e.columns(value);
    for (uint32_t r = 0; r < rows && !a.failed() && !a.e.stopped(); ++r) {
      for (uint32_t c = 0; c < columns && !a.failed(); ++c) {
        const Scalar s = a.e.at(value, c, r);
        if (s.is_error() && !(s.error() == ErrorKind::Pending)) a.fail(s.error());
        else f(a.e.to_text(s));
      }
    }
  };
  go_through(a[0], [&](StringView s) {
    if (!between.push_back(s)) [[unlikely]] a.e.memory().set_failed();
  });
  TextBuilder out(a.e.allocator());
  uint64_t count = 0;
  for (uint32_t i = 2; i < a.count() && !a.failed(); ++i) {
    auto add = [&](StringView s) {
      if ((skip_empty && s.empty()) || between.count() == 0) return;
      if (count > 0) out.add(between[(count - 1) % between.count()]);
      out.add(s);
      ++count;
      if (out.view().size() > kMaxBytes) a.fail(ErrorKind::Value);
    };
    if (skip_empty && !a[i].is_one()) {
      a.e.each(a[i], [&](const Scalar& s, uint64_t times, const Area*, uint32_t, uint32_t) {
        if (s.is_error()) a.fail(s.error());
        const StringView part = a.e.to_text(s);
        for (uint64_t k = 0; k < times && !part.empty() && !a.failed(); ++k) add(part);
        return !a.failed();
      });
    } else {
      go_through(a[i], add);
    }
  }
  return a.failed() ? a.failure() : built(a.e, out);
}

// LEFT (0), RIGHT (1).
Value fn_left_right(Arguments& a) {
  const StringView text = a.text(0);
  const double wanted = a.number(1, 1);
  if (a.failed()) return a.failure();
  if (wanted < 0) return a.e.error(ErrorKind::Value);
  const uint64_t count = wanted > 1e9 ? 1000000000 : static_cast<uint64_t>(wanted);
  if (a.variant == 0) return a.e.text(text.first(character_offset(text, count)));
  const uint64_t length = character_count(text);
  return a.e.text(text.substr(character_offset(text, length > count ? length - count : 0)));
}

Value fn_mid(Arguments& a) {
  const StringView text = a.text(0);
  const double start = truncated(a.number(1)), wanted = truncated(a.number(2));
  if (a.failed()) return a.failure();
  if (start < 1 || wanted < 0) return a.e.error(ErrorKind::Value);
  const StringView rest = text.substr(character_offset(text, start > 1e9 ? 1000000000 : static_cast<uint64_t>(start) - 1));
  return a.e.text(rest.first(character_offset(rest, wanted > 1e9 ? 1000000000 : static_cast<uint64_t>(wanted))));
}

// FIND (0), SEARCH (1: without regard to case, with wildcards).
Value fn_find(Arguments& a) {
  const StringView wanted = a.text(0), text = a.text(1);
  const double start = truncated(a.number(2, 1));
  if (a.failed()) return a.failure();
  const uint64_t length = character_count(text);
  if (!(start >= 1 && start <= static_cast<double>(length) + 1)) return a.e.error(ErrorKind::Value);
  uint64_t place = static_cast<uint64_t>(start), at = character_offset(text, place - 1), steps = 0;
  bool found = false;
  for (;; ++place) {
    const StringView rest = text.substr(at);
    found = a.variant == 0 ? rest.starts_with(wanted) : fits_pattern(wanted, rest, false, &steps);
    if (found || at >= text.size()) break;
    (void)next_character(text, &at);
  }
  a.e.spend(steps / 8 + length / 8);
  return found ? a.e.number(static_cast<double>(place)) : a.e.error(ErrorKind::Value);
}

Value fn_substitute(Arguments& a) {
  const StringView text = a.text(0), old = a.text(1), fresh = a.text(2);
  const double which = truncated(a.number(3, 0));
  if (a.failed()) return a.failure();
  if (a.count() > 3 && which < 1) return a.e.error(ErrorKind::Value);
  if (old.empty()) return a.e.text(text);
  TextBuilder out(a.e.allocator());
  uint64_t at = 0;
  double met = 0;
  while (at < text.size() && out.view().size() <= kMaxBytes) {
    const uint64_t next = text.find(old, at);
    if (next == StringView::npos) break;
    ++met;
    out.add(text.substr(at, next - at));
    out.add(which == 0 || met == which ? fresh : old);
    at = next + old.size();
  }
  out.add(text.substr(at));
  return built(a.e, out);
}

Value fn_replace(Arguments& a) {
  const StringView text = a.text(0), fresh = a.text(3);
  const double start = truncated(a.number(1)), wanted = truncated(a.number(2));
  if (a.failed()) return a.failure();
  if (start < 1 || wanted < 0) return a.e.error(ErrorKind::Value);
  const uint64_t from = character_offset(text, start > 1e9 ? 1000000000 : static_cast<uint64_t>(start) - 1);
  const StringView rest = text.substr(from);
  TextBuilder out(a.e.allocator());
  out.add(text.first(from));
  out.add(fresh);
  out.add(rest.substr(character_offset(rest, wanted > 1e9 ? 1000000000 : static_cast<uint64_t>(wanted))));
  return built(a.e, out);
}

// TRIM (0: one blank between words, none around them), UPPER (1), LOWER (2), PROPER (3), CLEAN (4: without control characters).
Value fn_change_text(Arguments& a) {
  const StringView text = a.text(0);
  if (a.failed()) return a.failure();
  TextBuilder out(a.e.allocator());
  bool blank = false, inside = false;
  for (uint64_t at = 0; at < text.size();) {
    const uint32_t c = next_character(text, &at);
    switch (a.variant) {
      case 0:
        if (c == ' ') {
          blank = inside;
          continue;
        }
        if (blank) out.add(' ');
        blank = false;
        inside = true;
        out.add_character(c);
        break;
      case 1: out.add_character(upper_character(c)); break;
      case 2: out.add_character(lower_character(c)); break;
      case 3:
        out.add_character(inside ? lower_character(c) : upper_character(c));
        inside = upper_character(c) != lower_character(c);
        break;
      default:
        if (c >= 32) out.add_character(c);
        break;
    }
  }
  return built(a.e, out);
}

Value fn_len(Arguments& a) {
  const StringView text = a.text(0);
  return a.failed() ? a.failure() : a.e.number(static_cast<double>(character_count(text)));
}

Value fn_exact(Arguments& a) {
  const StringView first = a.text(0), second = a.text(1);
  return a.failed() ? a.failure() : a.e.truth(first.equals(second));
}

Value fn_rept(Arguments& a) {
  const StringView text = a.text(0);
  const double times = truncated(a.number(1));
  if (a.failed()) return a.failure();
  if (times < 0 || times * static_cast<double>(character_count(text)) > static_cast<double>(FormulaEvaluator::kMaxText)) return a.e.error(ErrorKind::Value);
  TextBuilder out(a.e.allocator());
  for (double i = 0; i < times && !text.empty(); ++i) out.add(text);
  return built(a.e, out);
}

Value fn_text(Arguments& a) {
  const Scalar& value = a[0].one;
  const StringView code = a.text(1);
  if (a.failed()) return a.failure();
  if (value.is_truth()) return a.e.text(a.e.to_text(value));
  if (code.empty()) return Scalar::of_text(StringView());
  double number = 0;
  String out(a.e.allocator());
  bool ok;
  if (a.e.to_number(value, &number) != ErrorKind::None) {
    ok = append_formatted_text(&out, code, value.text());
  } else if (code.equals_ignore_case("General")) {
    return Scalar::of_text(a.e.to_text(Scalar::of_number(number)));
  } else {
    ok = append_formatted(&out, code, number);
    if (out.view().equals("#####")) return a.e.error(ErrorKind::Value);   // (no such date)
  }
  if (!ok) [[unlikely]] a.e.memory().set_failed();
  return a.e.text(out.view());
}

// FIXED (0), DOLLAR (1).
Value fn_fixed(Arguments& a) {
  const double value = a.number(0);
  const int64_t digits = a.whole(1, 2);
  const bool plain = a.variant == 0 && a.truth(2);
  if (a.failed()) return a.failure();
  if (digits > 127) return a.e.error(ErrorKind::Value);
  TextBuilder code(a.e.allocator());
  auto number_code = [&] {
    if (a.variant == 1) code.add('$');
    code.add(plain ? StringView("0") : StringView("#,##0"));
    if (digits > 0) code.add('.');
    for (int64_t i = 0; i < digits; ++i) code.add('0');
  };
  number_code();
  if (a.variant == 1) {
    code.add(";(");
    number_code();
    code.add(')');
  }
  String out(a.e.allocator());
  if (!code.ok() || !append_formatted(&out, code.view(), rounded(value, digits, Rounding::Nearest))) [[unlikely]] a.e.memory().set_failed();
  return a.e.text(out.view());
}

namespace {
// The characters Windows-1252 has where Latin-1 has control characters (0: none).
constexpr uint16_t kWindows1252[32] = {0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017D, 0,
                                       0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178};
}  // namespace

// CHAR (0), UNICHAR (1).
Value fn_char(Arguments& a) {
  const int64_t code = a.whole(0);
  if (a.failed()) return a.failure();
  if (code < 1 || code > (a.variant == 0 ? 255 : 0x10FFFF)) return a.e.error(ErrorKind::Value);
  uint32_t c = static_cast<uint32_t>(code);
  if (a.variant == 1 && c >= 0xD800 && c < 0xE000) return a.e.error(ErrorKind::NotAvailable);
  if (a.variant == 0 && c >= 0x80 && c < 0xA0 && kWindows1252[c - 0x80] != 0) c = kWindows1252[c - 0x80];
  TextBuilder out(a.e.allocator());
  out.add_character(c);
  return built(a.e, out);
}

// CODE (0), UNICODE (1).
Value fn_code(Arguments& a) {
  const StringView text = a.text(0);
  if (a.failed()) return a.failure();
  if (text.empty()) return a.e.error(ErrorKind::Value);
  uint64_t at = 0;
  uint32_t c = next_character(text, &at);
  if (a.variant == 0 && c >= 0x80) {
    uint32_t code = c < 0x100 ? c : '?';   // (a character the code page does not have)
    for (uint32_t i = 0; i < 32; ++i) code = kWindows1252[i] == c ? 0x80 + i : code;
    c = code;
  }
  return a.e.number(c);
}

// The text the link shows. (There is no way to follow it here.)
Value fn_hyperlink(Arguments& a) { return a.given(1) ? a[1] : a[0]; }

}  // namespace spreadsheet
