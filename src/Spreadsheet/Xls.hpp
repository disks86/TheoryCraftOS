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

// Excel's binary workbooks (.xls, .xlt; [MS-XLS]): those of Excel 5 and 95 (BIFF5) are read, those of Excel 97 to 2003 (BIFF8) read and written.
//
// Both ways: sheets, values, formulas with their results (shared and array formulas, references to other sheets, the functions of the Analysis ToolPak and
// those that came after Excel 2003), number formats, column widths, the sheet that is shown; reading also takes defined names. A sheet of the format has
// 256 columns and 65536 rows. Cell styles, charts, pictures, comments and macros are passed over.
#pragma once
#include "Spreadsheet/FormatCommon.hpp"

namespace spreadsheet {

// A compound file (or a bare stream of records, as some programs write) holding a workbook.
bool looks_like_xls(allocators::IAllocator& allocator, ConstByteView data);
// Is the compound file an Office document of 2007 or later that is encrypted with a password?
bool is_encrypted_package(allocators::IAllocator& allocator, ConstByteView data);
[[nodiscard]] Status read_xls(ConstByteView data, Workbook* book, FileReport* report);
// report->dropped: the cells outside the format's 256 columns and 65536 rows.
[[nodiscard]] Status write_xls(Workbook& book, ByteBuffer* out, FileReport* report);

}  // namespace spreadsheet
