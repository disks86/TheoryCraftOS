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

#include "Spreadsheet/Reference.hpp"

namespace spreadsheet {

bool is_digit(char c) { return static_cast<uint8_t>(c - '0') < 10; }
bool is_letter(char c) { return static_cast<uint8_t>((c | 0x20) - 'a') < 26; }
char upper(char c) { return static_cast<uint8_t>(c - 'a') < 26 ? static_cast<char>(c - 'a' + 'A') : c; }
bool is_name_char(char c) { return is_letter(c) || is_digit(c) || c == '_' || c == '.' || c == '\\' || c == '?' || static_cast<uint8_t>(c) >= 0x80; }

void Reference::normalize() {
  if (c1 < c0) {
    const uint32_t c = c0;
    const bool fixed = c0_fixed;
    c0 = c1;
    c0_fixed = c1_fixed;
    c1 = c;
    c1_fixed = fixed;
  }
  if (r1 < r0) {
    const uint32_t r = r0;
    const bool fixed = r0_fixed;
    r0 = r1;
    r0_fixed = r1_fixed;
    r1 = r;
    r1_fixed = fixed;
  }
}

uint64_t quoted_end(StringView text, uint64_t at) {
  const char quote = text[at];
  for (uint64_t i = at + 1; i < text.size(); ++i) {
    if (text[i] != quote) continue;
    if (i + 1 < text.size() && text[i + 1] == quote) ++i;   // a doubled quote stands for one
    else return i + 1;
  }
  return text.size();
}

namespace {

bool read_column(StringView text, uint64_t* at, uint32_t* column, bool* fixed) {
  uint64_t i = *at;
  *fixed = i < text.size() && text[i] == '$';
  i += *fixed;
  uint32_t value = 0, letters = 0;
  for (; i < text.size() && is_letter(text[i]); ++i) {
    if (++letters > 3) return false;
    value = value * 26 + static_cast<uint32_t>(upper(text[i]) - 'A' + 1);
  }
  if (letters == 0 || value > kColumns) return false;
  *column = value - 1;
  *at = i;
  return true;
}

bool read_row(StringView text, uint64_t* at, uint32_t* row, bool* fixed) {
  uint64_t i = *at;
  *fixed = i < text.size() && text[i] == '$';
  i += *fixed;
  uint32_t value = 0, digits = 0;
  for (; i < text.size() && is_digit(text[i]); ++i) {
    if (++digits > 7) return false;
    value = value * 10 + static_cast<uint32_t>(text[i] - '0');
  }
  if (value == 0 || value > kRows) return false;
  *row = value - 1;
  *at = i;
  return true;
}

// The character after a reference must not carry it on: A1B and A1( are no cells.
bool ends_here(StringView text, uint64_t at) { return at >= text.size() || !(is_name_char(text[at]) || text[at] == '(' || text[at] == '$' || text[at] == '!' || text[at] == '['); }

// What stands for the sheet, up to the '!' (which *at is moved past). False if no sheet is named here.
bool read_sheet(StringView text, uint64_t* at, StringView* sheet) {
  uint64_t i = *at;
  if (i >= text.size()) return false;
  if (text[i] == '\'') i = quoted_end(text, i);
  else while (i < text.size() && is_name_char(text[i])) ++i;
  if (i == *at || i >= text.size() || text[i] != '!') return false;
  *sheet = text.substr(*at, i - *at);
  *at = i + 1;
  return true;
}

}  // namespace

bool read_reference(StringView text, uint64_t* at, Reference* out) {
  *out = Reference();
  uint64_t i = *at;
  (void)read_sheet(text, &i, &out->sheet);
  if (out->sheet.contains('[')) return false;   // ('[Book.xls]Sheet'!A1: another file)
  uint64_t j = i;
  if (read_column(text, &j, &out->c0, &out->c0_fixed)) {
    uint64_t k = j;
    if (read_row(text, &k, &out->r0, &out->r0_fixed)) {   // A1, A1:B2
      out->c1 = out->c0;
      out->r1 = out->r0;
      out->c1_fixed = out->c0_fixed;
      out->r1_fixed = out->r0_fixed;
      if (k < text.size() && text[k] == ':') {
        uint64_t m = k + 1;
        uint32_t c = 0, r = 0;
        bool cf = false, rf = false;
        if (read_column(text, &m, &c, &cf) && read_row(text, &m, &r, &rf) && ends_here(text, m)) {
          out->c1 = c;
          out->r1 = r;
          out->c1_fixed = cf;
          out->r1_fixed = rf;
          out->area = true;
          *at = m;
          return true;
        }
      }
      if (!ends_here(text, k)) return false;
      *at = k;
      return true;
    }
    if (j < text.size() && text[j] == ':') {   // A:C
      uint64_t m = j + 1;
      if (read_column(text, &m, &out->c1, &out->c1_fixed) && ends_here(text, m)) {
        out->r0 = 0;
        out->r1 = kRows - 1;
        out->r0_fixed = out->r1_fixed = true;
        out->area = out->whole_columns = true;
        *at = m;
        return true;
      }
    }
    return false;
  }
  j = i;
  if (read_row(text, &j, &out->r0, &out->r0_fixed) && j < text.size() && text[j] == ':') {   // 2:5
    uint64_t m = j + 1;
    if (read_row(text, &m, &out->r1, &out->r1_fixed) && ends_here(text, m)) {
      out->c0 = 0;
      out->c1 = kColumns - 1;
      out->c0_fixed = out->c1_fixed = true;
      out->area = out->whole_rows = true;
      *at = m;
      return true;
    }
  }
  return false;
}

bool append_column(String* out, uint32_t column) {
  char letters[4];
  uint32_t n = 0;
  for (uint32_t c = column + 1; c > 0 && n < 4; c = (c - 1) / 26) letters[n++] = static_cast<char>('A' + (c - 1) % 26);
  while (n > 0)
    if (!out->push_back(letters[--n])) [[unlikely]] return false;
  return true;
}

bool append_reference(String* out, const Reference& ref) {
  auto column = [&](uint32_t c, bool fixed) { return (!fixed || out->push_back('$')) && append_column(out, c); };
  auto row = [&](uint32_t r, bool fixed) { return (!fixed || out->push_back('$')) && out->append_uint(uint64_t{r} + 1); };
  if (!ref.sheet.empty() && (!out->append(ref.sheet) || !out->push_back('!'))) [[unlikely]] return false;
  if (ref.whole_columns) return column(ref.c0, ref.c0_fixed) && out->push_back(':') && column(ref.c1, ref.c1_fixed);
  if (ref.whole_rows) return row(ref.r0, ref.r0_fixed) && out->push_back(':') && row(ref.r1, ref.r1_fixed);
  if (!column(ref.c0, ref.c0_fixed) || !row(ref.r0, ref.r0_fixed)) [[unlikely]] return false;
  return !ref.area || (out->push_back(':') && column(ref.c1, ref.c1_fixed) && row(ref.r1, ref.r1_fixed));
}

bool append_sheet_name(String* out, StringView name) {
  bool plain = !name.empty() && !is_digit(name[0]) && name[0] != '.' && name[0] != '?' && name[0] != '\\';
  for (const char c : name) plain = plain && is_name_char(c) && c != '?' && c != '\\';
  if (plain) {   // a name that reads as a cell (or R1C1 in the other notation) needs the quotes too
    uint64_t at = 0;
    Reference reference;
    plain = !read_reference(name, &at, &reference) && !((name[0] | 0x20) == 'r' && (name.size() == 1 || is_digit(name[1]) || (name[1] | 0x20) == 'c')) &&
            !((name[0] | 0x20) == 'c' && (name.size() == 1 || is_digit(name[1])));
  }
  if (plain) return out->append(name);
  if (!out->push_back('\'')) [[unlikely]] return false;
  for (const char c : name)
    if ((c == '\'' && !out->push_back(c)) || !out->push_back(c)) [[unlikely]] return false;
  return out->push_back('\'');
}

bool append_unquoted_sheet(String* out, StringView written) {
  if (written.size() < 2 || written[0] != '\'') return out->append(written);
  for (uint64_t i = 1; i + 1 < written.size(); ++i) {
    if (!out->push_back(written[i])) [[unlikely]] return false;
    i += written[i] == '\'';
  }
  return true;
}

}  // namespace spreadsheet
