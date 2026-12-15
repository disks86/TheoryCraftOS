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

// Lotus 1-2-3 worksheets of releases 1 and 2 (.wks, .wk1), which Symphony, Quattro, Microsoft Works (.wks) and others share: one sheet of 256 columns and 8192
// rows with values, formulas and their results, number formats and column widths.
//
// The functions that work the same way in 1-2-3 and here go over both ways; a formula with any other keeps its result only. (The releases from 3 on, .wk3, .wk4
// and .123, have a format of their own that is not read.)
#pragma once
#include "Spreadsheet/FormatCommon.hpp"

namespace spreadsheet {

bool looks_like_lotus(ConstByteView data);
[[nodiscard]] Status read_lotus(ConstByteView data, Workbook* book, FileReport* report);
// report->dropped: the cells outside the format's sheet, and those whose text it cannot hold whole (240 characters of code page 850).
[[nodiscard]] Status write_lotus(Sheet& sheet, const Workbook& book, ByteBuffer* out, FileReport* report);

}  // namespace spreadsheet
