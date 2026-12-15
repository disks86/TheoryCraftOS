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

// Plain text with a character between the cells: comma separated values (.csv), tab separated values (.tsv, .tab) and text files of that shape (.txt). One
// sheet, and what was typed into its cells: formulas as formulas. Read in UTF-8, UTF-16 or Windows-1252, written in UTF-8.
#pragma once
#include "Spreadsheet/FormatCommon.hpp"

namespace spreadsheet {

// `separator` 0: whichever of tab, comma, semicolon and '|' the text uses (a "sep=;" line, as Excel writes, says it).
[[nodiscard]] Status read_delimited(ConstByteView data, char separator, Workbook* book, FileReport* report);
[[nodiscard]] Status write_delimited(Sheet& sheet, char separator, String* out);
// The separator the text seems to use.
char guess_separator(StringView text);

}  // namespace spreadsheet
