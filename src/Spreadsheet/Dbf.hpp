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

// Database tables (.dbf) of dBASE III and later, FoxPro and the programs that share their format: one table, the names of its fields in the first row.
//
// Reading knows text, numbers, dates, truth values and FoxPro's binary numbers and times; memos are in a file of their own and stay empty. Writing makes the
// first row the fields' names when it is all text, and chooses each field's type by what its column holds.
#pragma once
#include "Spreadsheet/FormatCommon.hpp"

namespace spreadsheet {

bool looks_like_dbf(ConstByteView data);
[[nodiscard]] Status read_dbf(ConstByteView data, Workbook* book, FileReport* report);
// report->dropped: the cells that did not fit the format (more than 255 columns, more than 254 characters, characters outside Windows-1252, errors).
[[nodiscard]] Status write_dbf(Sheet& sheet, const Workbook& book, ByteBuffer* out, FileReport* report);

}  // namespace spreadsheet
