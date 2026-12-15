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

#include "Spreadsheet/NumberFormat.hpp"

#include "Script/Number.hpp"
#include "Spreadsheet/Reference.hpp"
#include "Spreadsheet/Sheet.hpp"

namespace spreadsheet {

namespace {

constexpr const char* kBuiltin[50] = {
    "General", "0", "0.00", "#,##0", "#,##0.00", "$#,##0_);($#,##0)", "$#,##0_);[Red]($#,##0)", "$#,##0.00_);($#,##0.00)", "$#,##0.00_);[Red]($#,##0.00)",
    "0%", "0.00%", "0.00E+00", "# ?/?", "# ?" "?/?" "?", "mm-dd-yy", "d-mmm-yy", "d-mmm", "mmm-yy", "h:mm AM/PM", "h:mm:ss AM/PM", "h:mm", "h:mm:ss", "m/d/yy h:mm",
    "", "", "", "", "", "", "", "", "", "", "", "", "", "",
    "#,##0_);(#,##0)", "#,##0_);[Red](#,##0)", "#,##0.00_);(#,##0.00)", "#,##0.00_);[Red](#,##0.00)",
    "_(* #,##0_);_(* (#,##0);_(* \"-\"_);_(@_)", "_($* #,##0_);_($* (#,##0);_($* \"-\"_);_(@_)",
    "_(* #,##0.00_);_(* (#,##0.00);_(* \"-\"??_);_(@_)", "_($* #,##0.00_);_($* (#,##0.00);_($* \"-\"??_);_(@_)",
    "mm:ss", "[h]:mm:ss", "mm:ss.0", "##0.0E+0", "@"};

constexpr const char* kMonths[12] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
constexpr const char* kDays[7] = {"Saturday", "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday"};   // (serial number 0 is a Saturday)

// Days since 1970-01-01 of a date of the Gregorian calendar, and back (Howard Hinnant's algorithms).
int64_t days_from_civil(int64_t y, uint32_t m, uint32_t d) {
  y -= m <= 2;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const uint32_t yoe = static_cast<uint32_t>(y - era * 400);
  const uint32_t doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  return era * 146097 + static_cast<int64_t>(yoe * 365 + yoe / 4 - yoe / 100 + doy) - 719468;
}
void civil_from_days(int64_t z, int32_t* year, uint32_t* month, uint32_t* day) {
  z += 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const uint32_t doe = static_cast<uint32_t>(z - era * 146097);
  const uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const uint32_t mp = (5 * doy + 2) / 153;
  *day = doy - (153 * mp + 2) / 5 + 1;
  *month = mp < 10 ? mp + 3 : mp - 9;
  *year = static_cast<int32_t>(static_cast<int64_t>(yoe) + era * 400 + (*month <= 2));
}
constexpr int64_t kEpochDays = -25569;            // 1899-12-30
constexpr double kLastSerial = 2958466;           // the first day of the year 10000

// The places of a code that is made of pieces: each call gives the next piece, with quoting, escapes and brackets taken as one.
struct Piece {
  enum Kind : uint8_t { Literal, Bracket, Character, Skip, End } kind = End;
  StringView text;   // Literal: what to show; Bracket: what is inside; Character: the character
};
Piece next_piece(StringView code, uint64_t* at) {
  Piece p;
  if (*at >= code.size()) return p;
  const uint64_t start = *at;
  const char c = code[start];
  if (c == '"') {
    const uint64_t close = code.find('"', start + 1);
    const uint64_t stop = close == StringView::npos ? code.size() : close;
    p.kind = Piece::Literal;
    p.text = code.substr(start + 1, stop - start - 1);
    *at = close == StringView::npos ? stop : stop + 1;
    return p;
  }
  if (c == '\\' || c == '_' || c == '*') {   // \x is x, _x a blank as wide as x, *x fills the cell with x (nothing here)
    uint64_t stop = start + 1;
    if (stop < code.size()) ++stop;
    while (stop < code.size() && (static_cast<uint8_t>(code[stop]) & 0xC0) == 0x80) ++stop;
    p.kind = c == '*' ? Piece::Skip : Piece::Literal;
    p.text = c == '\\' ? code.substr(start + 1, stop - start - 1) : StringView(" ");
    *at = stop;
    return p;
  }
  if (c == '[') {
    const uint64_t close = code.find(']', start);
    if (close != StringView::npos) {
      p.kind = Piece::Bracket;
      p.text = code.substr(start + 1, close - start - 1);
      *at = close + 1;
      return p;
    }
  }
  p.kind = Piece::Character;
  p.text = code.substr(start, 1);
  *at = start + 1;
  return p;
}

// [h], [mm], [s]: time that does not wrap at the day, hour or minute.
bool is_elapsed(StringView bracket, char* unit) {
  if (bracket.empty()) return false;
  const char u = static_cast<char>(bracket[0] | 0x20);
  if (u != 'h' && u != 'm' && u != 's') return false;
  for (const char c : bracket)
    if ((c | 0x20) != u) return false;
  *unit = u;
  return true;
}

struct Section {
  StringView code;
  char op = 0;          // a condition [<100]: '<' '>' '=' 'l' (<=) 'g' (>=) 'n' (<>); 0: none
  double operand = 0;
};

uint32_t split_sections(StringView code, Section (&sections)[4]) {
  uint32_t count = 0;
  uint64_t start = 0, at = 0;
  while (count < 4) {
    const Piece p = next_piece(code, &at);
    if (p.kind == Piece::Bracket && p.text.size() > 1 && (p.text[0] == '<' || p.text[0] == '>' || p.text[0] == '=')) {
      uint64_t k = 1;
      char op = p.text[0];
      if (p.text[1] == '=' && op != '=') { op = op == '<' ? 'l' : 'g'; k = 2; }
      else if (op == '<' && p.text[1] == '>') { op = 'n'; k = 2; }
      if (Sheet::parse_number(p.text.substr(k), &sections[count].operand)) sections[count].op = op;
    }
    const bool end = p.kind == Piece::End;
    if (!end && !(p.kind == Piece::Character && p.text[0] == ';')) continue;
    sections[count++].code = code.substr(start, (end ? code.size() : at - 1) - start);
    if (end) break;
    start = at;
  }
  return count;
}

bool holds(const Section& s, double v) {
  switch (s.op) {
    case '<': return v < s.operand;
    case '>': return v > s.operand;
    case '=': return v == s.operand;
    case 'l': return v <= s.operand;
    case 'g': return v >= s.operand;
    default: return v != s.operand;
  }
}

bool word_at(StringView code, uint64_t at, StringView word) {
  StringView here;
  return code.try_substr(at, word.size(), &here) && here.equals_ignore_case(word);
}

// Does the section show a date or a time?
bool is_date_section(StringView code, bool* date, bool* time, bool* elapsed) {
  *date = *time = *elapsed = false;
  uint64_t at = 0;
  bool month = false;
  for (;;) {
    const uint64_t here = at;
    const Piece p = next_piece(code, &at);
    if (p.kind == Piece::End) break;
    char unit;
    if (p.kind == Piece::Bracket && is_elapsed(p.text, &unit)) *time = *elapsed = true;
    if (p.kind != Piece::Character) continue;
    if (word_at(code, here, "General")) return false;
    const char c = static_cast<char>(p.text[0] | 0x20);
    if ((c == 'e' && (*date || (here + 1 < code.size() && (code[here + 1] | 0x20) == 'e'))) || c == 'y' || c == 'd') *date = true;
    if (c == 'h' || c == 's') *time = true;
    month = month || c == 'm';
  }
  if (month && !*time) *date = true;
  return *date || *time;
}

bool append_padded(String* out, uint64_t value, uint32_t digits) {
  uint64_t scale = 1;
  for (uint32_t i = 1; i < digits; ++i) scale *= 10;
  for (; scale > 1 && value < scale; scale /= 10)
    if (!out->push_back('0')) [[unlikely]] return false;
  return out->append_uint(value);
}

bool append_date(String* out, StringView code, double value) {
  if (!(value >= 0) || value >= kLastSerial) return out->append("#####");
  // How fine the code shows the time decides how it is rounded: to the second, or to the digits after it.
  bool twelve = false;
  uint32_t fraction = 0;
  for (uint64_t at = 0;;) {
    const uint64_t here = at;
    const Piece p = next_piece(code, &at);
    if (p.kind == Piece::End) break;
    if (p.kind != Piece::Character) continue;
    if (word_at(code, here, "AM/PM") || word_at(code, here, "A/P")) twelve = true;
    if (p.text[0] == '.') {
      uint32_t zeros = 0;
      while (here + 1 + zeros < code.size() && code[here + 1 + zeros] == '0') ++zeros;
      fraction = zeros > 3 ? 3 : zeros;
    }
  }
  static constexpr uint32_t kUnits[4] = {1, 10, 100, 1000};
  const uint64_t units = kUnits[fraction];
  const uint64_t total = static_cast<uint64_t>(value * 86400.0 * static_cast<double>(units) + 0.5);   // in units of the smallest digit shown
  const uint64_t seconds = total / units, part = total % units;
  const uint64_t day = seconds / 86400;
  int32_t year;
  uint32_t month, date;
  civil_from_days(static_cast<int64_t>(day) + kEpochDays, &year, &month, &date);
  const uint32_t hour = static_cast<uint32_t>(seconds / 3600 % 24), minute = static_cast<uint32_t>(seconds / 60 % 60), second = static_cast<uint32_t>(seconds % 60);

  bool after_hour = false;
  for (uint64_t at = 0;;) {
    const uint64_t here = at;
    const Piece p = next_piece(code, &at);
    if (p.kind == Piece::End) return true;
    if (p.kind == Piece::Literal && !out->append(p.text)) [[unlikely]] return false;
    if (p.kind == Piece::Bracket) {
      char unit;
      if (is_elapsed(p.text, &unit)) {
        const uint64_t n = unit == 'h' ? seconds / 3600 : unit == 'm' ? seconds / 60 : seconds;
        if (!append_padded(out, n, static_cast<uint32_t>(p.text.size() > 9 ? 9 : p.text.size()))) [[unlikely]] return false;
        after_hour = unit == 'h';
      } else if (p.text.starts_with('$')) {
        const StringView currency = p.text.without_prefix(1);
        const uint64_t dash = currency.find('-');
        if (!out->append(dash == StringView::npos ? currency : currency.first(dash))) [[unlikely]] return false;
      }
      continue;
    }
    if (p.kind != Piece::Character) continue;
    const char c = static_cast<char>(p.text[0] | 0x20);
    if (word_at(code, here, "AM/PM") || word_at(code, here, "A/P")) {
      const bool longer = word_at(code, here, "AM/PM");
      if (!out->append(longer ? (hour < 12 ? "AM" : "PM") : (hour < 12 ? "A" : "P"))) [[unlikely]] return false;
      at = here + (longer ? 5 : 3);
      continue;
    }
    if (c != 'y' && c != 'm' && c != 'd' && c != 'h' && c != 's' && c != 'e') {
      if (p.text[0] == '.' && fraction && at < code.size() && code[at] == '0') {
        if (!out->push_back('.') || !append_padded(out, part, fraction)) [[unlikely]] return false;
        while (at < code.size() && code[at] == '0') ++at;
        continue;
      }
      if (p.text[0] == '@' || p.text[0] == '?' || p.text[0] == '#') continue;
      if (!out->append(p.text)) [[unlikely]] return false;
      continue;
    }
    uint64_t run = 1;
    while (at < code.size() && (code[at] | 0x20) == c) ++at, ++run;
    bool ok = true;
    if (c == 'm') {   // minutes after an hour or before seconds, months elsewhere
      uint64_t look = at;
      bool before_seconds = false;
      for (;;) {
        const Piece q = next_piece(code, &look);
        if (q.kind == Piece::End) break;
        if (q.kind == Piece::Bracket) { char unit; before_seconds = is_elapsed(q.text, &unit) && unit == 's'; break; }
        if (q.kind != Piece::Character || !is_letter(q.text[0])) continue;
        before_seconds = (q.text[0] | 0x20) == 's';
        break;
      }
      if (run <= 2 && (after_hour || before_seconds)) ok = append_padded(out, minute, static_cast<uint32_t>(run));
      else if (run <= 2) ok = append_padded(out, month, static_cast<uint32_t>(run));
      else if (run == 3) ok = out->append(StringView(kMonths[month - 1]).first(3));
      else if (run == 5) ok = out->append(StringView(kMonths[month - 1]).first(1));
      else ok = out->append(kMonths[month - 1]);
      after_hour = false;
    } else if (c == 'd') {
      const char* name = kDays[day % 7];
      ok = run <= 2 ? append_padded(out, date, static_cast<uint32_t>(run)) : out->append(run == 3 ? StringView(name).first(3) : StringView(name));
      after_hour = false;
    } else if (c == 'y' || c == 'e') {
      ok = c == 'y' && run <= 2 ? append_padded(out, static_cast<uint64_t>(year % 100), 2) : append_padded(out, static_cast<uint64_t>(year), 4);
      after_hour = false;
    } else if (c == 'h') {
      const uint32_t shown = twelve ? (hour % 12 == 0 ? 12 : hour % 12) : hour;
      ok = append_padded(out, shown, run >= 2 ? 2 : 1);
      after_hour = true;
    } else {
      ok = append_padded(out, second, run >= 2 ? 2 : 1);
      after_hour = false;
    }
    if (!ok) [[unlikely]] return false;
  }
}

bool is_place(char c) { return c == '0' || c == '#' || c == '?'; }

// "# ?/?": the nearest fraction whose denominator has no more digits than the code gives it (or is the one it names).
bool append_fraction(String* out, StringView code, double value) {
  const uint64_t slash = code.find('/');
  uint64_t from = slash;
  while (from > 0 && is_place(code[from - 1])) --from;
  uint64_t to = slash + 1, digits = 0, fixed = 0;
  while (to < code.size() && (is_place(code[to]) || is_digit(code[to]))) {
    if (is_digit(code[to]) && fixed < 100000) fixed = fixed * 10 + static_cast<uint64_t>(code[to] - '0');
    ++digits;
    ++to;
  }
  bool whole_part = false;
  for (uint64_t i = 0; i < from; ++i) whole_part = whole_part || is_place(code[i]);
  const uint64_t limit = digits >= 3 ? 999 : digits == 2 ? 99 : 9;
  if (value > 1e15) return out->append("#####");
  uint64_t whole = static_cast<uint64_t>(value);
  const double rest = value - static_cast<double>(whole);
  uint64_t best_n = 0, best_d = fixed ? fixed : 1;
  if (fixed) {
    best_n = static_cast<uint64_t>(rest * static_cast<double>(fixed) + 0.5);
  } else {
    double best = 2;
    for (uint64_t d = 1; d <= limit; ++d) {
      const uint64_t n = static_cast<uint64_t>(rest * static_cast<double>(d) + 0.5);
      const double off = rest - static_cast<double>(n) / static_cast<double>(d);
      const double distance = off < 0 ? -off : off;
      if (distance + 1e-12 < best) { best = distance; best_n = n; best_d = d; }
    }
  }
  if (best_n == best_d) { ++whole; best_n = 0; }
  if (!whole_part) { best_n += whole * best_d; whole = 0; }
  if (whole_part && (whole != 0 || best_n == 0) && !out->append_uint(whole)) [[unlikely]] return false;
  if (whole_part && best_n == 0) return true;
  if (whole_part && whole != 0 && !out->push_back(' ')) [[unlikely]] return false;
  return out->append_uint(best_n) && out->push_back('/') && out->append_uint(best_d);
}

// A number into the places of the code. `value` is not negative.
bool append_number(String* out, StringView code, double value) {
  // What the code asks for: places before and after the point, the percent signs, thousands, an exponent.
  uint32_t before = 0, after = 0, percents = 0, scale = 0, exponent_digits = 0;
  bool point = false, group = false, exponent = false, exponent_plus = false, any = false, fraction = false;
  for (uint64_t at = 0;;) {
    const Piece p = next_piece(code, &at);
    if (p.kind == Piece::End) break;
    if (p.kind != Piece::Character) continue;
    const char c = p.text[0];
    if (is_place(c)) {
      any = true;
      if (exponent) ++exponent_digits;
      else if (point) ++after;
      else ++before;
      if (scale) group = true;   // the commas before this place were between digits
      scale = 0;
    } else if (c == '.' && !point && !exponent) {
      point = true;
    } else if (c == ',' && any) {
      ++scale;
    } else if (c == '%') {
      ++percents;
    } else if ((c == 'E' || c == 'e') && any && at < code.size() && (code[at] == '+' || code[at] == '-')) {
      exponent = true;
      exponent_plus = code[at] == '+';
      ++at;
    } else if (c == '/' && any && at < code.size() && (is_place(code[at]) || is_digit(code[at]))) {
      fraction = true;
    }
  }
  for (uint32_t i = 0; i < percents; ++i) value *= 100;
  for (uint32_t i = 0; i < scale; ++i) value /= 1000;
  if (fraction && !exponent) return append_fraction(out, code, value);
  int32_t power = 0;
  if (exponent && value != 0) {
    const int32_t step = before > 1 ? static_cast<int32_t>(before) : 1;
    while (value >= 10) { value /= 10; ++power; }
    while (value < 1) { value *= 10; --power; }
    int32_t shift = ((power % step) + step) % step;
    power -= shift;
    while (shift-- > 0) value *= 10;
    const double ceiling = script::power_of_ten(step);
    String rounded(out->allocator());
    script::number_to_fixed(value, static_cast<int>(after > 30 ? 30 : after), &rounded);
    double back = 0;
    if (script::parse_decimal(rounded.view(), &back) && back >= ceiling) { value /= ceiling; power += step; }
  }
  String digits(out->allocator());
  if (value >= 1e21) return Sheet::format_number(value, &digits), out->append(digits.view());
  // (a half is rounded as it reads in decimal: 1.005 is 1.01 in "0.00", though the number is a hair below)
  const double nudged = value + value * 2e-16;
  script::number_to_fixed(nudged, static_cast<int>(after > 30 ? 30 : after), &digits);
  StringView whole = digits.view(), part;
  (void)digits.view().split_once('.', &whole, &part);
  if (whole.equals("0")) whole = StringView();

  // The places are filled from the code: digits the number has beyond the first place go in front of it.
  uint32_t place = 0, after_place = 0, exponent_place = 0;
  bool in_fraction = false, in_exponent = false;
  auto put_whole = [&](uint64_t from_right) {   // the digit that has `from_right` digits to its right
    const char digit = from_right < whole.size() ? whole[whole.size() - 1 - from_right] : '0';
    if (!out->push_back(digit)) [[unlikely]] return false;
    return !group || from_right == 0 || from_right % 3 != 0 || out->push_back(',');
  };
  // How many digits of the fraction are shown: '#' places show no trailing zeros.
  uint32_t shown = static_cast<uint32_t>(part.size());
  {
    uint32_t index = 0, needed = 0;
    bool seen_point = false;
    for (uint64_t at = 0;;) {
      const Piece p = next_piece(code, &at);
      if (p.kind == Piece::End) break;
      if (p.kind != Piece::Character) continue;
      if (p.text[0] == '.' && !seen_point) { seen_point = true; continue; }
      if ((p.text[0] | 0x20) == 'e' && seen_point) break;
      if (!seen_point || !is_place(p.text[0])) continue;
      ++index;
      if (p.text[0] != '#') needed = index;
    }
    while (shown > needed && part[shown - 1] == '0') --shown;
  }
  for (uint64_t at = 0;;) {
    const uint64_t here = at;
    const Piece p = next_piece(code, &at);
    if (p.kind == Piece::End) break;
    if (p.kind == Piece::Literal) {
      if (!out->append(p.text)) [[unlikely]] return false;
      continue;
    }
    if (p.kind == Piece::Bracket) {   // [$€-407] shows its currency sign; colours and conditions show nothing
      if (p.text.starts_with('$')) {
        const StringView currency = p.text.without_prefix(1);
        const uint64_t dash = currency.find('-');
        if (!out->append(dash == StringView::npos ? currency : currency.first(dash))) [[unlikely]] return false;
      }
      continue;
    }
    if (p.kind == Piece::Skip) continue;
    const char c = p.text[0];
    if (word_at(code, here, "General")) {
      String plain(out->allocator());
      Sheet::format_number(value, &plain);
      if (!out->append(plain.view())) [[unlikely]] return false;
      at = here + 7;
    } else if (is_place(c) && in_exponent) {
      if (exponent_place++ == 0) {
        if ((power < 0 || exponent_plus) && !out->push_back(power < 0 ? '-' : '+')) [[unlikely]] return false;
        if (!append_padded(out, static_cast<uint64_t>(power < 0 ? -power : power), exponent_digits)) [[unlikely]] return false;
      }
    } else if (is_place(c) && !in_fraction) {
      const uint32_t right = before - 1 - place;   // places to the right of this one
      if (place == 0)
        for (uint64_t k = whole.size(); k > before; --k)
          if (!put_whole(k - 1)) [[unlikely]] return false;
      ++place;
      if (right < whole.size() || c == '0') {
        if (!put_whole(right)) [[unlikely]] return false;
      } else if (c == '?' && !out->push_back(' ')) [[unlikely]] {
        return false;
      }
    } else if (is_place(c)) {
      if (after_place < shown) {
        if (!out->push_back(part[after_place])) [[unlikely]] return false;
      } else if (c == '?' && !out->push_back(' ')) [[unlikely]] {
        return false;
      }
      ++after_place;
    } else if (c == '.' && !in_fraction && !in_exponent) {
      if (before == 0)
        for (uint64_t k = whole.size(); k > 0; --k)
          if (!put_whole(k - 1)) [[unlikely]] return false;
      in_fraction = true;
      if (!out->push_back('.')) [[unlikely]] return false;
    } else if (exponent && !in_exponent && (c == 'E' || c == 'e') && at < code.size() && (code[at] == '+' || code[at] == '-')) {
      in_exponent = true;
      ++at;
      if (!out->push_back(c)) [[unlikely]] return false;
    } else if (c != ',' && c != '@') {
      if (!out->push_back(c)) [[unlikely]] return false;
    }
  }
  return true;
}

bool is_general(StringView code) { return code.empty() || code.equals_ignore_case("General"); }

// A run of decimal digits of at least one and at most `most`.
bool take_digits(StringView text, uint64_t* at, uint32_t most, uint32_t* value) {
  uint32_t n = 0, v = 0;
  while (n < most && *at < text.size() && is_digit(text[*at])) {
    v = v * 10 + static_cast<uint32_t>(text[(*at)++] - '0');
    ++n;
  }
  *value = v;
  return n > 0;
}

}  // namespace

bool append_formatted(String* out, StringView code, double value) {
  String plain(out->allocator());
  if (is_general(code) || value != value || value > 1e308 || value < -1e308) {
    Sheet::format_number(value, &plain);
    return out->append(plain.view());
  }
  Section sections[4];
  uint32_t count = split_sections(code, sections);
  // A fourth section (and a lone "@") is for text.
  if (count == 4) count = 3;
  uint32_t chosen = 0;
  bool signed_by_section = false;
  if (sections[0].op || sections[1].op) {
    while (chosen < count && sections[chosen].op && !holds(sections[chosen], value)) ++chosen;
    if (chosen >= count) return out->append("#####");
    const Section& picked = sections[chosen];   // (a section only negative numbers reach says itself how they look)
    signed_by_section = ((picked.op == '<' || picked.op == 'l') && picked.operand <= 0) || (picked.op == '=' && picked.operand < 0) ||
                        (chosen > 0 && !picked.op && (sections[0].op == '>' || sections[0].op == 'g') && sections[0].operand == 0);
  } else if (count >= 2 && value < 0) {
    chosen = 1;
    signed_by_section = true;
  } else if (count >= 3 && value == 0) {
    chosen = 2;
  }
  const StringView section = sections[chosen].code;
  bool date, time, elapsed;
  if (is_date_section(section, &date, &time, &elapsed)) {
    if (value < 0 && elapsed) return out->push_back('-') && append_date(out, section, -value);
    return append_date(out, section, value);
  }
  // A section without places is its text; "@" shows the number as it is typed.
  bool places = false, text_place = false;
  for (uint64_t at = 0;;) {
    const uint64_t here = at;
    const Piece p = next_piece(section, &at);
    if (p.kind == Piece::End) break;
    if (p.kind != Piece::Character) continue;
    places = places || is_place(p.text[0]) || word_at(section, here, "General");
    text_place = text_place || p.text[0] == '@';
  }
  if (text_place && !places) {
    Sheet::format_number(value, &plain);
    return append_formatted_text(out, section, plain.view());
  }
  const double magnitude = value < 0 ? -value : value;
  if (value < 0 && !signed_by_section) {
    // No minus sign before a number that shows as zero.
    if (!append_number(&plain, section, magnitude)) [[unlikely]] return false;
    bool nonzero = !places;
    for (const char c : plain.view()) nonzero = nonzero || (c >= '1' && c <= '9');
    if (nonzero && !out->push_back('-')) [[unlikely]] return false;
    return out->append(plain.view());
  }
  return append_number(out, section, magnitude);
}

bool append_formatted_text(String* out, StringView code, StringView text) {
  Section sections[4];
  const uint32_t count = split_sections(code, sections);
  const StringView section = sections[count - 1].code;
  if (!section.contains('@')) return out->append(text);
  for (uint64_t at = 0;;) {
    const Piece p = next_piece(section, &at);
    if (p.kind == Piece::End) return true;
    if (p.kind == Piece::Literal || (p.kind == Piece::Character && p.text[0] != '@')) {
      if (!out->append(p.text)) [[unlikely]] return false;
    } else if (p.kind == Piece::Character && !out->append(text)) [[unlikely]] {
      return false;
    }
  }
}

FormatKind format_kind(StringView code) {
  if (is_general(code)) return FormatKind::Number;
  Section sections[4];
  (void)split_sections(code, sections);
  bool date, time, elapsed;
  if (is_date_section(sections[0].code, &date, &time, &elapsed)) return elapsed ? FormatKind::Duration : date && time ? FormatKind::DateTime : date ? FormatKind::Date : FormatKind::Time;
  bool places = false, text = false, percent = false;
  for (uint64_t at = 0;;) {
    const Piece p = next_piece(sections[0].code, &at);
    if (p.kind == Piece::End) break;
    if (p.kind != Piece::Character) continue;
    places = places || is_place(p.text[0]);
    text = text || p.text[0] == '@';
    percent = percent || p.text[0] == '%';
  }
  return text && !places ? FormatKind::Text : percent ? FormatKind::Percent : FormatKind::Number;
}

StringView builtin_format(uint32_t id) { return id < 50 ? StringView(kBuiltin[id]) : StringView(); }

bool find_builtin_format(StringView code, uint32_t* id) {
  for (uint32_t i = 0; i < 50; ++i) {
    if ((i >= 5 && i <= 8) || (i >= 41 && i <= 44)) continue;   // (money: what these show depends on the country, so files spell them out)
    if (!kBuiltin[i][0] || !code.equals(kBuiltin[i])) continue;
    *id = i;
    return true;
  }
  return false;
}

double serial_of(const DateTime& w) {
  const double days = static_cast<double>(days_from_civil(w.year, w.month, w.day) - kEpochDays);
  return days + (static_cast<double>(w.hour * 3600 + w.minute * 60 + w.second) + w.millisecond / 1000.0) / 86400.0;
}

bool date_of(double serial, DateTime* out) {
  if (!(serial >= 0) || serial >= kLastSerial) return false;
  const uint64_t ms = static_cast<uint64_t>(serial * 86400000.0 + 0.5);
  civil_from_days(static_cast<int64_t>(ms / 86400000) + kEpochDays, &out->year, &out->month, &out->day);
  out->hour = static_cast<uint32_t>(ms / 3600000 % 24);
  out->minute = static_cast<uint32_t>(ms / 60000 % 60);
  out->second = static_cast<uint32_t>(ms / 1000 % 60);
  out->millisecond = static_cast<uint32_t>(ms % 1000);
  return true;
}

bool parse_iso_date(StringView text, double* serial) {
  text = text.trimmed();
  DateTime w;
  uint64_t at = 0;
  bool has_date = false;
  if (text.size() >= 10 && text[4] == '-' && text[7] == '-') {
    uint32_t year = 0;
    if (!take_digits(text, &at, 4, &year) || at != 4 || !take_digits(text, &++at, 2, &w.month) || at != 7 || !take_digits(text, &++at, 2, &w.day) || at != 10) return false;
    static constexpr uint8_t kLengths[12] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (w.month < 1 || w.month > 12 || w.day < 1 || w.day > kLengths[w.month - 1]) return false;
    w.year = static_cast<int32_t>(year);
    if (w.month == 2 && w.day == 29 && !(year % 4 == 0 && (year % 100 != 0 || year % 400 == 0))) return false;
    has_date = true;
    if (at == text.size()) {
      *serial = serial_of(w);
      return true;
    }
    if (text[at] != 'T' && text[at] != ' ') return false;
    ++at;
  }
  double fraction = 0;
  if (!take_digits(text, &at, 2, &w.hour) || w.hour > 23 || at >= text.size() || text[at] != ':') return false;
  if (!take_digits(text, &++at, 2, &w.minute) || w.minute > 59) return false;
  if (at < text.size() && text[at] == ':') {
    if (!take_digits(text, &++at, 2, &w.second) || w.second > 59) return false;
    if (at < text.size() && text[at] == '.') {
      ++at;
      double unit = 0.1;
      bool any = false;
      for (; at < text.size() && is_digit(text[at]); ++at, unit /= 10, any = true) fraction += (text[at] - '0') * unit;
      if (!any) return false;
    }
  }
  if (at < text.size() && text[at] == 'Z') ++at;
  if (at != text.size()) return false;
  const double day = has_date ? serial_of(w) : static_cast<double>(w.hour * 3600 + w.minute * 60 + w.second) / 86400.0;
  *serial = day + fraction / 86400.0;
  return true;
}

bool parse_duration(StringView text, double* days) {
  uint64_t at = 0;
  const bool negative = text.starts_with('-');
  at += negative;
  if (at >= text.size() || text[at] != 'P') return false;
  ++at;
  double total = 0;
  bool time = false, any = false;
  while (at < text.size()) {
    if (text[at] == 'T' && !time) {
      time = true;
      ++at;
      continue;
    }
    const uint64_t start = at;
    while (at < text.size() && (is_digit(text[at]) || text[at] == '.')) ++at;
    double n;
    if (at >= text.size() || !Sheet::parse_number(text.substr(start, at - start), &n)) return false;
    const char unit = text[at++];
    if (!time && unit == 'D') total += n;
    else if (time && unit == 'H') total += n / 24;
    else if (time && unit == 'M') total += n / 1440;
    else if (time && unit == 'S') total += n / 86400;
    else return false;
    any = true;
  }
  *days = negative ? -total : total;
  return any;
}

namespace {
bool append_time(String* out, const DateTime& w) {
  if (!append_padded(out, w.hour, 2) || !out->push_back(':') || !append_padded(out, w.minute, 2) || !out->push_back(':') || !append_padded(out, w.second, 2)) [[unlikely]] return false;
  return w.millisecond == 0 || (out->push_back('.') && append_padded(out, w.millisecond, 3));
}
}  // namespace

bool append_iso_date(String* out, double serial, bool always_time) {
  DateTime w;
  if (!date_of(serial, &w)) return false;
  if (!append_padded(out, static_cast<uint64_t>(w.year), 4) || !out->push_back('-') || !append_padded(out, w.month, 2) || !out->push_back('-') || !append_padded(out, w.day, 2)) [[unlikely]] return false;
  if (!always_time && w.hour == 0 && w.minute == 0 && w.second == 0 && w.millisecond == 0) return true;
  return out->push_back('T') && append_time(out, w);
}

bool append_duration(String* out, double days) {
  if (days < 0 && !out->push_back('-')) [[unlikely]] return false;
  if (days < 0) days = -days;
  if (!(days < 1e9)) return false;
  const uint64_t ms = static_cast<uint64_t>(days * 86400000.0 + 0.5);
  if (!out->append("PT") || !append_padded(out, ms / 3600000, 2) || !out->push_back('H') || !append_padded(out, ms / 60000 % 60, 2) || !out->push_back('M') || !append_padded(out, ms / 1000 % 60, 2)) [[unlikely]] return false;
  if (ms % 1000 && (!out->push_back('.') || !append_padded(out, ms % 1000, 3))) [[unlikely]] return false;
  return out->push_back('S');
}

}  // namespace spreadsheet
