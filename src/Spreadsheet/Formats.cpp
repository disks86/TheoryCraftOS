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

#include "Spreadsheet/Formats.hpp"

#include "Spreadsheet/Dbf.hpp"
#include "Spreadsheet/Delimited.hpp"
#include "Spreadsheet/Dif.hpp"
#include "Spreadsheet/ExcelXml.hpp"
#include "Spreadsheet/HtmlTable.hpp"
#include "Spreadsheet/Lotus.hpp"
#include "Spreadsheet/Ods.hpp"
#include "Spreadsheet/Sylk.hpp"
#include "Spreadsheet/Xls.hpp"
#include "Spreadsheet/Xlsb.hpp"
#include "Spreadsheet/Xlsx.hpp"

namespace spreadsheet {

namespace {

constexpr FormatInfo kFormats[static_cast<uint32_t>(FileFormat::Count)] = {
    {"Excel Workbook", "xlsx", "xlsx", true, true, true, true},
    {"Excel Macro-Enabled Workbook", "xlsm", "xlsm", true, true, true, true},
    {"Excel Template", "xltx", "xltx", true, true, true, true},
    {"Excel Macro-Enabled Template", "xltm", "xltm", true, true, true, true},
    {"Excel Binary Workbook", "xlsb", "xlsb", true, true, true, true},
    {"Excel 97-2003 Workbook", "xls", "xls;xlr", true, true, true, true},
    {"Excel 97-2003 Template", "xlt", "xlt", true, true, true, true},
    {"OpenDocument Spreadsheet", "ods", "ods", true, true, true, true},
    {"OpenDocument Spreadsheet Template", "ots", "ots", true, true, true, true},
    {"OpenOffice.org 1 Spreadsheet", "sxc", "sxc", false, true, true, true},
    {"Flat OpenDocument Spreadsheet", "fods", "fods", true, true, true, true},
    {"Excel 2003 XML Spreadsheet", "xml", "xml", true, true, true, true},
    {"Comma Separated Values", "csv", "csv", true, false, true, false},
    {"Tab Separated Values", "tsv", "tsv;tab;txt", true, false, true, false},
    {"SYLK", "slk", "slk;sylk", true, false, true, true},
    {"Data Interchange Format", "dif", "dif", true, false, false, false},
    {"Web Page", "html", "html;htm;xhtml", true, true, false, true},
    {"dBASE Table", "dbf", "dbf", true, false, false, false},
    {"Lotus 1-2-3 Worksheet", "wk1", "wk1;wks", true, false, true, true},
};

// The extension of the path's last name, without the dot ("" if it has none).
StringView extension_of(StringView path) {
  uint64_t at = path.size();
  while (at > 0 && path[at - 1] != '/' && path[at - 1] != '.') --at;
  if (at == 0 || path[at - 1] != '.') return StringView();
  return path.substr(at);
}

bool is_sun_calc(ConstByteView data) {
  const StringView bytes(data);
  return bytes.first(bytes.size() < 4096 ? bytes.size() : 4096).contains("application/vnd.sun.xml.calc");
}

Status read_as(ConstByteView data, FileFormat format, Workbook* book, FileReport* report) {
  switch (format) {
    case FileFormat::Xlsx:
    case FileFormat::Xlsm:
    case FileFormat::Xltx:
    case FileFormat::Xltm: return is_encrypted_package(book->allocator(), data) ? Status::Protected : read_xlsx(data, book, report);
    case FileFormat::Xlsb: return is_encrypted_package(book->allocator(), data) ? Status::Protected : read_xlsb(data, book, report);
    case FileFormat::Xls:
    case FileFormat::Xlt: return read_xls(data, book, report);
    case FileFormat::Ods:
    case FileFormat::Ots:
    case FileFormat::Sxc: return read_ods(data, book, report);
    case FileFormat::Fods: return read_fods(data, book, report);
    case FileFormat::ExcelXml: return read_excel_xml(data, book, report);
    case FileFormat::Tsv: return read_delimited(data, 0, book, report);
    case FileFormat::Sylk: return read_sylk(data, book, report);
    case FileFormat::Dif: return read_dif(data, book, report);
    case FileFormat::Html: return read_html(data, book, report);
    case FileFormat::Dbf: return read_dbf(data, book, report);
    case FileFormat::Lotus: return read_lotus(data, book, report);
    case FileFormat::Csv:
    case FileFormat::Count: break;
  }
  return read_delimited(data, 0, book, report);
}

}  // namespace

const FormatInfo& format_info(FileFormat format) {
  const uint32_t index = static_cast<uint32_t>(format);
  return kFormats[index < static_cast<uint32_t>(FileFormat::Count) ? index : static_cast<uint32_t>(FileFormat::Csv)];
}

bool format_for_name(StringView path, FileFormat* format) {
  const StringView extension = extension_of(path);
  if (extension.empty()) return false;
  for (uint32_t i = 0; i < static_cast<uint32_t>(FileFormat::Count); ++i) {
    StringView list = kFormats[i].extensions, one;
    while (list.next_token(';', &one))
      if (one.equals_ignore_case(extension)) {
        *format = static_cast<FileFormat>(i);
        return true;
      }
  }
  return false;
}

FileFormat detect_format(allocators::IAllocator& allocator, ConstByteView data, FileFormat named) {
  const bool office = named == FileFormat::Xlsm || named == FileFormat::Xltx || named == FileFormat::Xltm;
  if (looks_like_xlsb(data)) return FileFormat::Xlsb;
  if (looks_like_xlsx(data)) return office ? named : FileFormat::Xlsx;
  if (looks_like_ods(data)) return is_sun_calc(data) ? FileFormat::Sxc : named == FileFormat::Ots ? named : FileFormat::Ods;
  if (looks_like_xls(allocator, data)) return named == FileFormat::Xlt ? named : FileFormat::Xls;
  if (is_encrypted_package(allocator, data)) return office || named == FileFormat::Xlsb ? named : FileFormat::Xlsx;
  if (looks_like_lotus(data)) return FileFormat::Lotus;
  if (looks_like_fods(data)) return FileFormat::Fods;
  if (looks_like_excel_xml(data)) return FileFormat::ExcelXml;
  if (looks_like_sylk(data)) return FileFormat::Sylk;
  if (looks_like_dif(data)) return FileFormat::Dif;
  if (looks_like_dbf(data) && (named == FileFormat::Dbf || data[0] == 0x03 || data[0] >= 0x80)) return FileFormat::Dbf;
  // A zip archive or a compound file that is none of those is a damaged (or some other) document, which its reader refuses, rather than text to show.
  const StringView bytes(data);
  const bool zip = bytes.starts_with(StringView("PK\x03\x04", 4)), compound = bytes.starts_with("\xD0\xCF\x11\xE0");
  if (zip) return named <= FileFormat::Ots ? (named == FileFormat::Xls || named == FileFormat::Xlt ? FileFormat::Xlsx : named) : FileFormat::Xlsx;
  if (compound) return FileFormat::Xls;
  if (looks_like_html(data)) return FileFormat::Html;
  // Text, unless the name insists on a format whose reader can say what is wrong. (Excel's name on plain text is common enough to be let through.)
  if (named == FileFormat::Xls && data.size() > 0 && bytes.find('\0') == StringView::npos) return FileFormat::Tsv;
  return named;
}

Status read_workbook(ConstByteView data, FileFormat format, Workbook* book, FileReport* report) {
  book->clear();
  if (report) *report = FileReport();
  Status status = read_as(data, format, book, report);
  if (status == Status::Ok && !book->finish_loading()) [[unlikely]] status = Status::OutOfMemory;
  if (status != Status::Ok) {
    book->clear();
    (void)book->finish_loading();
  }
  return status;
}

Status write_workbook(Workbook& book, FileFormat format, ByteBuffer* out, FileReport* report, char separator) {
  out->clear();
  if (report) *report = FileReport();
  if (book.sheet_count() == 0 && !book.add_sheet(StringView())) [[unlikely]] return Status::OutOfMemory;
  Sheet& sheet = book.sheet(book.active());
  String text(book.allocator());
  Status status = Status::InvalidData;
  switch (format) {
    case FileFormat::Xlsx: status = write_xlsx(book, XlsxKind::Workbook, out); break;
    case FileFormat::Xlsm: status = write_xlsx(book, XlsxKind::MacroWorkbook, out); break;
    case FileFormat::Xltx: status = write_xlsx(book, XlsxKind::Template, out); break;
    case FileFormat::Xltm: status = write_xlsx(book, XlsxKind::MacroTemplate, out); break;
    case FileFormat::Xlsb: status = write_xlsb(book, out); break;
    case FileFormat::Xls:
    case FileFormat::Xlt: status = write_xls(book, out, report); break;
    case FileFormat::Ods: status = write_ods(book, false, out); break;
    case FileFormat::Ots: status = write_ods(book, true, out); break;
    case FileFormat::Fods: status = write_fods(book, &text); break;
    case FileFormat::ExcelXml: status = write_excel_xml(book, &text); break;
    case FileFormat::Csv: status = write_delimited(sheet, separator ? separator : ',', &text); break;
    case FileFormat::Tsv: status = write_delimited(sheet, separator ? separator : '\t', &text); break;
    case FileFormat::Sylk: status = write_sylk(sheet, book, out); break;
    case FileFormat::Dif: {   // in the old code page, which is what programs expect, unless it lacks a character
      bool lost = false;
      status = write_dif(sheet, book, &text);
      if (status != Status::Ok) break;
      if (!append_in_code_page(out, text.view(), 1252, &lost)) [[unlikely]] status = Status::OutOfMemory;
      if (lost || is_utf8(out->view())) out->clear();
      break;
    }
    case FileFormat::Html: status = write_html(book, &text); break;
    case FileFormat::Dbf: status = write_dbf(sheet, book, out, report); break;
    case FileFormat::Lotus: status = write_lotus(sheet, book, out, report); break;
    case FileFormat::Sxc:   // (read only: see FormatInfo::writable)
    case FileFormat::Count: break;
  }
  if (status == Status::Ok && out->size() == 0 && !out->append(text.view().bytes())) [[unlikely]] status = Status::OutOfMemory;
  if (status != Status::Ok) out->clear();
  return status;
}

}  // namespace spreadsheet
