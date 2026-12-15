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

// Formulas as Excel's binary files keep them: tokens in postfix order, with the contents of array constants after them. Excel 5/95 (BIFF5), 97-2003
// (BIFF8) and the .xlsb of 2007 and later (BIFF12) write the same tokens with fields of different widths.
#pragma once
#include "Spreadsheet/FormatCommon.hpp"
#include "Spreadsheet/Formula.hpp"
#include "Utility/ByteStream.hpp"

namespace spreadsheet {

enum class Biff : uint8_t { V5 = 5, V8 = 8, V12 = 12 };

// What the tokens refer to by number while a formula is read.
class IBiffNames {
 public:
  // Appends the sheet (as a formula writes it, without the '!') that reference number `link` goes to. False if it is none of this file's, or several.
  virtual bool sheet_of(uint32_t link, String* out) = 0;
  // Excel 5's way: the sheets' own numbers.
  virtual bool sheet_at(uint32_t first, uint32_t last, String* out) = 0;
  // Appends the defined name (or the function of that name) with the number, counted from 1.
  virtual bool name_at(uint32_t index, String* out) = 0;
  virtual bool extern_name(uint32_t link, uint32_t index, String* out) = 0;
  // Cells of a table (.xlsb), by its id: the columns `first` to `last` (counted in the table) and the rows the flags say; `row` is the formula's.
  enum TableFlags : uint32_t { kOneColumn = 1, kColumnRange = 2, kAll = 4, kHeaders = 8, kData = 16, kTotals = 32, kThisRow = 64 };
  virtual bool table_at(uint32_t /*table*/, uint32_t /*flags*/, uint32_t /*first*/, uint32_t /*last*/, uint32_t /*row*/, String* /*out*/) { return false; }
  // Text in the file's code page (BIFF5).
  virtual bool text_of(ConstByteView bytes, String* out) = 0;

 protected:
  ~IBiffNames() = default;
};

// Appends the formula the tokens stand for, for the cell (column, row). `extra` is at what follows the tokens. False if it holds something a formula here
// cannot say (a macro's command, a reference into another file) or is damaged.
[[nodiscard]] bool read_biff_formula(Biff version, ConstByteView tokens, ConstByteView extra, uint32_t column, uint32_t row, IBiffNames& names, String* out);

// Where the sheets and names that a formula uses get their numbers while it is written.
class IBiffLinks {
 public:
  virtual bool link_sheet(StringView written, uint32_t* link) = 0;
  // A defined name, or a function that Excel knows by its name only. Counted from 1.
  virtual bool link_name(StringView name, bool function, uint32_t* index) = 0;
  // A function of the Analysis ToolPak (BIFF8 only).
  virtual bool link_add_in(StringView name, uint32_t* link, uint32_t* index) = 0;

 protected:
  ~IBiffLinks() = default;
};

// Writes a formula's tokens, and what goes after them, to the two (emptied first). False if the format cannot hold it, or memory ran out (then *failed is true).
[[nodiscard]] bool write_biff_formula(Biff version, StringView formula, bool array, IBiffLinks& links, ByteBuffer* tokens, ByteBuffer* extra, bool* failed);

// A number in Excel's 4-byte short form.
double number_of_rk(uint32_t rk);

}  // namespace spreadsheet
