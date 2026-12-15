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

// Cell references as formulas write them: A1, $B$2, A1:C3, A:C, 2:5, and any of them on another sheet (Data!A1, 'My sheet'!A1:B2). The evaluator, the
// code that moves formulas and the file formats all read and write references here.
#pragma once
#include <stdint.h>

#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace spreadsheet {

// The size of a sheet: that of every current spreadsheet program (A1 to XFD1048576).
inline constexpr uint32_t kColumns = 16384, kRows = 1048576;

struct Reference {
  StringView sheet;                    // as it is written, quotes included ("" : the formula's own sheet)
  uint32_t c0 = 0, r0 = 0, c1 = 0, r1 = 0;   // the corners as written, counted from 0 (a single cell: both the same)
  bool c0_fixed = false, r0_fixed = false, c1_fixed = false, r1_fixed = false;   // written with a $
  bool area = false;                   // written with a ':'
  bool whole_columns = false;          // A:C (the rows are all of them)
  bool whole_rows = false;             // 2:5

  // Puts the corners in order (top left, bottom right), each $ going with its column or row.
  void normalize();
};

bool is_digit(char c);
bool is_letter(char c);
char upper(char c);
// A character a name (of a function, a sheet without quotes, a defined name) is made of. Bytes of UTF-8 sequences count.
bool is_name_char(char c);

// Reads the reference that starts at text[*at] and moves *at past it. False (and *at stays) if there is none: a name, a function (a word followed by
// '('), a cell outside the sheet, a reference into another file.
bool read_reference(StringView text, uint64_t* at, Reference* out);

// Appends the reference as it is written in a formula. False if memory ran out.
[[nodiscard]] bool append_reference(String* out, const Reference& reference);
[[nodiscard]] bool append_column(String* out, uint32_t column);

// A sheet's name as a formula writes it (in quotes where it needs them), without the '!', and back.
[[nodiscard]] bool append_sheet_name(String* out, StringView name);
[[nodiscard]] bool append_unquoted_sheet(String* out, StringView written);

// Where the text constant, or quoted sheet name, that starts at text[at] ends (the place after its closing quote; the end if it has none).
uint64_t quoted_end(StringView text, uint64_t at);

}  // namespace spreadsheet
