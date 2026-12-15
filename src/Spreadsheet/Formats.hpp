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

// Every file format of the spreadsheet in one place: which formats there are, what a file's name says it is, what its content says it is, and reading and
// writing any of them. The application goes through here; each format has its own header (Xlsx.hpp, Xls.hpp, Ods.hpp ...). docs/Spreadsheet.md says what each
// of them keeps.
#pragma once
#include <stdint.h>

#include "Spreadsheet/FormatCommon.hpp"

namespace spreadsheet {

enum class FileFormat : uint8_t {
  Xlsx,       // Excel workbook (.xlsx)
  Xlsm,       // Excel macro-enabled workbook (.xlsm)
  Xltx,       // Excel template (.xltx)
  Xltm,       // Excel macro-enabled template (.xltm)
  Xlsb,       // Excel binary workbook (.xlsb)
  Xls,        // Excel 97-2003 workbook (.xls; Microsoft Works 6 and later, .xlr)
  Xlt,        // Excel 97-2003 template (.xlt)
  Ods,        // OpenDocument spreadsheet (.ods)
  Ots,        // OpenDocument spreadsheet template (.ots)
  Sxc,        // OpenOffice.org 1 spreadsheet (.sxc): read only
  Fods,       // Flat OpenDocument spreadsheet (.fods)
  ExcelXml,   // Excel 2003 XML spreadsheet (.xml)
  Csv,        // Comma separated values (.csv, and any text this table does not know)
  Tsv,        // Tab separated values (.tsv, .tab, .txt)
  Sylk,       // SYLK (.slk)
  Dif,        // Data Interchange Format (.dif)
  Html,       // Web page (.html, .htm)
  Dbf,        // dBASE table (.dbf)
  Lotus,      // Lotus 1-2-3 worksheet (.wk1, .wks)
  Count,
};

struct FormatInfo {
  StringView name;          // for people: "Excel Workbook"
  StringView extension;     // the one a saved file gets, without the dot: "xlsx"
  StringView extensions;    // every extension that names it, ';' between them: "html;htm" (the form of FileDialog::Filter)
  bool writable;
  bool many_sheets;         // false: only the sheet that is shown is written
  bool keeps_formulas;      // false: only their results are
  bool keeps_formats;       // number formats and the columns' widths
};

const FormatInfo& format_info(FileFormat format);

// The format the name's extension stands for (the case of its letters does not matter). False if the name has no extension this table knows; then *format is
// left alone.
bool format_for_name(StringView path, FileFormat* format);

// What the bytes are, whatever the file is called; what has no mark of its own (text with separators) is what `named` says. A web page or text that is
// called ".xls", as many programs make them, is what it is.
FileFormat detect_format(allocators::IAllocator& allocator, ConstByteView data, FileFormat named);

// Replaces what `book` holds with the file's content read as `format`. On failure `book` has one empty sheet.
[[nodiscard]] Status read_workbook(ConstByteView data, FileFormat format, Workbook* book, FileReport* report = nullptr);

// Replaces *out with the workbook (or its active sheet) written as `format`. On failure *out is empty. `separator` stands
// between the cells of a text file (0: the format's own). (The workbook's cells are worked out for it.)
[[nodiscard]] Status write_workbook(Workbook& book, FileFormat format, ByteBuffer* out, FileReport* report = nullptr, char separator = 0);

}  // namespace spreadsheet
