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

// Excel workbooks (.xlsx, ECMA-376 / ISO 29500 SpreadsheetML), what Excel, LibreOffice, Google Sheets and Numbers exchange, with their macro-enabled
// (.xlsm) and template (.xltx, .xltm) kinds, which differ in the content type of the main part only. A zip archive of XML parts.
//
// Both ways: every sheet with its name and column widths, numbers, text, truth values, errors, dates, number formats, formulas with their results, array
// formulas and which sheet is shown. Reading also takes shared formulas apart, puts defined names and tables' columns into the formulas as the cells they
// stand for, and counts dates from 1904 where the file does. Fonts, colours, borders, merged cells, charts, pictures, comments and macros are not in the
// model: they are passed over.
#pragma once
#include "Spreadsheet/OfficePackage.hpp"

namespace spreadsheet {

enum class XlsxKind : uint8_t { Workbook, MacroWorkbook, Template, MacroTemplate };

// True if the bytes are a zip archive with an Excel workbook of XML parts in it.
bool looks_like_xlsx(ConstByteView data);
// Fills `book` (which the caller has emptied). `book` holds whatever was read when it fails.
[[nodiscard]] Status read_xlsx(ConstByteView data, Workbook* book, FileReport* report);
[[nodiscard]] Status write_xlsx(Workbook& book, XlsxKind kind, ByteBuffer* out);


}  // namespace spreadsheet
