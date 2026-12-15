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

#include "Spreadsheet/Dif.hpp"

#include "Spreadsheet/NumberFormat.hpp"

namespace spreadsheet {

namespace {
StringView next_line(StringView* rest) {
  const uint64_t end = rest->find('\n');
  StringView line = rest->first(end == StringView::npos ? rest->size() : end);
  *rest = end == StringView::npos ? StringView() : rest->substr(end + 1);
  if (line.ends_with('\r')) line = line.without_suffix(1);
  return line;
}
}  // namespace

bool looks_like_dif(ConstByteView data) {
  StringView text(data);
  if (text.starts_with("\xEF\xBB\xBF")) text = text.substr(3);
  return next_line(&text).trimmed().equals_ignore_case("TABLE") && next_line(&text).trimmed().starts_with("0,1");
}

Status read_dif(ConstByteView data, Workbook* book, FileReport* report) {
  Loader load(*book, report);
  String text(book->allocator()), value(book->allocator());
  if (!text_of_file(data, &text)) [[unlikely]] return Status::OutOfMemory;
  StringView rest = text.view();
  // The header: items of three lines, the last one DATA.
  bool found = false;
  while (!rest.empty() && !found) {
    found = next_line(&rest).trimmed().equals_ignore_case("DATA");
    (void)next_line(&rest);
    (void)next_line(&rest);
  }
  if (!found) return Status::InvalidData;
  Sheet* sheet = load.add_sheet("Sheet1");
  if (!sheet) return load.status();
  uint32_t column = 0, row = 0;
  bool started = false;
  while (load.ok() && !rest.empty()) {
    const StringView head = next_line(&rest).trimmed();
    StringView second = next_line(&rest);
    const uint64_t comma = head.find(',');
    if (comma == StringView::npos) continue;
    const StringView kind = head.first(comma).trimmed(), number = head.substr(comma + 1).trimmed();
    if (kind.equals("-1")) {
      if (second.trimmed().equals_ignore_case("EOD")) return load.status();
      row += started;   // BOT: the next row
      started = true;
      column = 0;
    } else if (kind.equals("0")) {
      CellContent content;
      const StringView mark = second.trimmed();
      if (mark.equals_ignore_case("TRUE") || mark.equals_ignore_case("FALSE")) {
        content.kind = ValueKind::Boolean;
        content.number = mark.equals_ignore_case("TRUE");
      } else if (mark.equals_ignore_case("NA") || mark.equals_ignore_case("ERROR")) {
        content.kind = ValueKind::Error;
        content.error = mark.equals_ignore_case("NA") ? ErrorKind::NotAvailable : ErrorKind::Value;
      } else if (Sheet::parse_number(number, &content.number)) {
        content.kind = ValueKind::Number;
      }
      if (content.kind != ValueKind::Empty) (void)load.put(*sheet, column, row, content);
      ++column;
    } else if (kind.equals("1")) {
      value.clear();
      second = second.trimmed();
      if (second.starts_with('"')) {   // in quotes, and then those inside are doubled; the text may go on in further lines
        bool closed = false;
        uint64_t i = 1;
        while (!closed) {
          for (; i < second.size(); ++i) {
            if (second[i] == '"') {
              closed = i + 1 == second.size();
              if (closed) break;
              i += second[i + 1] == '"';   // (some programs do not double them: only the last one of the line ends the text)
            }
            if (!load.need(value.push_back(second[i]))) return load.status();
          }
          if (closed || rest.empty()) break;
          if (!load.need(value.push_back('\n'))) return load.status();
          second = next_line(&rest);
          i = 0;
        }
      } else if (!load.need(value.assign(second))) {
        return load.status();
      }
      (void)load.text(*sheet, column, row, value.view());
      ++column;
    }
  }
  return load.status();
}

Status write_dif(Sheet& sheet, const Workbook& book, String* out) {
  uint32_t columns = 0, rows = 0;
  sheet.used_extent(&columns, &rows);
  if (uint64_t{columns} * rows > Loader::kMaxCells) return Status::TooLarge;   // (the format writes every cell, empty ones too)
  out->clear();
  TextOut x(out);
  String scratch(out->allocator()), shown(out->allocator());
  (x << "TABLE\r\n0,1\r\n\"EXCEL\"\r\nVECTORS\r\n0,").uint(rows) << "\r\n\"\"\r\nTUPLES\r\n0,";
  x.uint(columns) << "\r\n\"\"\r\nDATA\r\n0,0\r\n\"\"\r\n";
  auto text = [&](StringView value) {
    x << "1,0\r\n\"";
    uint64_t from = 0;
    for (uint64_t i = value.find('"'); i != StringView::npos; i = value.find('"', i + 1)) {
      x << value.substr(from, i + 1 - from) << "\"";
      from = i + 1;
    }
    x << value.substr(from) << "\"\r\n";
  };
  for (uint32_t r = 0; r < rows; ++r) {
    x << "-1,0\r\nBOT\r\n";
    for (uint32_t c = 0; c < columns; ++c) {
      CellContent cell;
      if (!cell_for_file(sheet, c, r, &scratch, &cell)) [[unlikely]] return Status::OutOfMemory;
      switch (cell.kind) {
        case ValueKind::Number:
          if (is_date_kind(format_kind(book.format(cell.format)))) {
            shown.clear();
            if (!append_formatted(&shown, book.format(cell.format), cell.number)) [[unlikely]] return Status::OutOfMemory;
            text(shown.view());
          } else {
            (x << "0,").number(cell.number) << "\r\nV\r\n";
          }
          break;
        case ValueKind::Boolean: x << (cell.number != 0 ? "0,1\r\nTRUE\r\n" : "0,0\r\nFALSE\r\n"); break;
        case ValueKind::Error: x << (cell.error == ErrorKind::NotAvailable ? "0,0\r\nNA\r\n" : "0,0\r\nERROR\r\n"); break;
        default: text(cell.kind == ValueKind::Text ? cell.text : StringView()); break;
      }
    }
  }
  x << "-1,0\r\nEOD\r\n";
  return x.ok() ? Status::Ok : Status::OutOfMemory;
}

}  // namespace spreadsheet
