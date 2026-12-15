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

// OpenDocument spreadsheets (.ods, its template .ots, and the flat .fods, which is one XML file), ISO/IEC 26300, what LibreOffice writes; the .sxc of
// OpenOffice.org 1 is close enough to be read by the same reader.
//
// Both ways: sheets, values (numbers, percentages, currencies, dates, times, truth values, text), number formats, formulas in OpenFormula with their results,
// array formulas, column widths and the sheet that is shown; reading also takes named ranges and expressions. Cell styles, merged cells, charts and
// comments are passed over.
#pragma once
#include "Spreadsheet/FormatCommon.hpp"

namespace spreadsheet {

// A package / a flat file holding an OpenDocument spreadsheet.
bool looks_like_ods(ConstByteView data);
bool looks_like_fods(ConstByteView data);
[[nodiscard]] Status read_ods(ConstByteView data, Workbook* book, FileReport* report);
[[nodiscard]] Status read_fods(ConstByteView data, Workbook* book, FileReport* report);
[[nodiscard]] Status write_ods(Workbook& book, bool is_template, ByteBuffer* out);
[[nodiscard]] Status write_fods(Workbook& book, String* out);

}  // namespace spreadsheet
