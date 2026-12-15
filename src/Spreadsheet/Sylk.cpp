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

#include "Spreadsheet/Sylk.hpp"

#include "Spreadsheet/Formula.hpp"
#include "Spreadsheet/NumberFormat.hpp"
#include "Utility/Move.hpp"

namespace spreadsheet {

namespace {

// The fields of a record: letters with a value each, ';' between them (";;" is a ';' in a value).
class Fields {
 public:
  Fields(StringView line, allocators::IAllocator& allocator) : rest_(line), value_(allocator) {}
  // False at the end, and when memory runs out (failed()).
  bool next(char* letter) {
    value_.clear();
    if (at_ >= rest_.size()) return false;
    *letter = rest_[at_++];
    while (at_ < rest_.size()) {
      const char c = rest_[at_];
      if (c == ';') {
        if (at_ + 1 >= rest_.size() || rest_[at_ + 1] != ';') {
          ++at_;
          return true;
        }
        ++at_;
      }
      if (!value_.push_back(c)) [[unlikely]] {
        failed_ = true;
        return false;
      }
      ++at_;
    }
    return true;
  }
  StringView value() const { return value_.view(); }
  bool failed() const { return failed_; }

 private:
  StringView rest_;
  uint64_t at_ = 0;
  String value_;
  bool failed_ = false;
};

// The escape sequences that write a byte (ESC, 0x20 + its high half, 0x30 + its low one) or an accented letter (ESC N and the accent, then the letter).
bool unescape(String* text) {
  const StringView t = text->view();
  if (t.find('\x1B') == StringView::npos) return true;
  String out(text->allocator());
  ByteBuffer byte(text->allocator());
  // What ESC N x stands for, in Windows-1252, for the signs that need no letter after them; the accents go with a letter.
  static constexpr char kSigns[][2] = {{'!', '\xA1'}, {'"', '\xA2'}, {'#', '\xA3'}, {'%', '\xA5'}, {'\'', '\xA7'}, {'+', '\xAB'}, {'0', '\xB0'}, {'1', '\xB1'}, {'2', '\xB2'}, {'3', '\xB3'}, {'5', '\xB5'}, {'6', '\xB6'}, {'7', '\xB7'},
                                       {';', '\xBB'}, {'<', '\xBC'}, {'=', '\xBD'}, {'>', '\xBE'}, {'?', '\xBF'}, {'S', '\xA9'}, {'R', '\xAE'}, {'a', '\xC6'}, {'i', '\xD8'}, {'q', '\xE6'}, {'y', '\xF8'}, {'{', '\xDF'}};
  static constexpr char kAccented[][3] = {
      {'A', 'A', '\xC0'}, {'A', 'E', '\xC8'}, {'A', 'I', '\xCC'}, {'A', 'O', '\xD2'}, {'A', 'U', '\xD9'}, {'A', 'a', '\xE0'}, {'A', 'e', '\xE8'}, {'A', 'i', '\xEC'}, {'A', 'o', '\xF2'}, {'A', 'u', '\xF9'},
      {'B', 'A', '\xC1'}, {'B', 'E', '\xC9'}, {'B', 'I', '\xCD'}, {'B', 'O', '\xD3'}, {'B', 'U', '\xDA'}, {'B', 'Y', '\xDD'}, {'B', 'a', '\xE1'}, {'B', 'e', '\xE9'}, {'B', 'i', '\xED'}, {'B', 'o', '\xF3'}, {'B', 'u', '\xFA'}, {'B', 'y', '\xFD'},
      {'C', 'A', '\xC2'}, {'C', 'E', '\xCA'}, {'C', 'I', '\xCE'}, {'C', 'O', '\xD4'}, {'C', 'U', '\xDB'}, {'C', 'a', '\xE2'}, {'C', 'e', '\xEA'}, {'C', 'i', '\xEE'}, {'C', 'o', '\xF4'}, {'C', 'u', '\xFB'},
      {'D', 'A', '\xC3'}, {'D', 'N', '\xD1'}, {'D', 'O', '\xD5'}, {'D', 'a', '\xE3'}, {'D', 'n', '\xF1'}, {'D', 'o', '\xF5'},
      {'H', 'A', '\xC4'}, {'H', 'E', '\xCB'}, {'H', 'I', '\xCF'}, {'H', 'O', '\xD6'}, {'H', 'U', '\xDC'}, {'H', 'a', '\xE4'}, {'H', 'e', '\xEB'}, {'H', 'i', '\xEF'}, {'H', 'o', '\xF6'}, {'H', 'u', '\xFC'}, {'H', 'y', '\xFF'},
      {'J', 'A', '\xC5'}, {'J', 'a', '\xE5'}, {'K', 'C', '\xC7'}, {'K', 'c', '\xE7'}};
  for (uint64_t i = 0; i < t.size(); ++i) {
    uint8_t code = 0;
    if (t[i] == '\x1B' && i + 2 < t.size()) {
      const char a = t[i + 1], b = t[i + 2];
      if (a == 'N') {
        for (const auto& sign : kSigns)
          if (sign[0] == b) code = static_cast<uint8_t>(sign[1]);
        if (code) i += 2;
        else if (i + 3 < t.size()) {
          for (const auto& accent : kAccented)
            if (accent[0] == b && accent[1] == t[i + 3]) code = static_cast<uint8_t>(accent[2]);
          if (code) i += 3;
        }
      } else if (a >= 0x20 && a < 0x30 && b >= 0x30 && b < 0x40) {
        code = static_cast<uint8_t>((a - 0x20) << 4 | (b - 0x30));
        i += 2;
      }
    }
    byte.clear();
    if (code == 0 ? !out.push_back(t[i]) : !byte.put8(code) || !append_code_page(&out, byte.view(), 1252)) [[unlikely]] return false;
  }
  *text = util::move(out);
  return true;
}

// The value of a K field: "text" (the quotes inside as they are), a number, TRUE, #N/A.
void value_of(StringView k, CellContent* content) {
  if (k.starts_with('"')) {
    content->kind = ValueKind::Text;
    content->text = k.size() > 1 && k.ends_with('"') ? k.substr(1, k.size() - 2) : k.substr(1);
  } else if (k.equals_ignore_case("TRUE") || k.equals_ignore_case("FALSE")) {
    content->kind = ValueKind::Boolean;
    content->number = k.equals_ignore_case("TRUE");
  } else if (error_from_text(k, &content->error)) {
    content->kind = ValueKind::Error;
  } else if (Sheet::parse_number(k, &content->number)) {
    content->kind = ValueKind::Number;
  } else if (!k.empty()) {
    content->kind = ValueKind::Text;
    content->text = k;
  }
}

bool place(StringView digits, uint32_t limit, uint32_t* out) {
  uint64_t value = 0;
  if (!digits.trimmed().parse_uint(&value) || value == 0 || value > 0xFFFFFFFF) return false;
  *out = static_cast<uint32_t>(value - 1);
  return value <= limit;
}

}  // namespace

bool looks_like_sylk(ConstByteView data) { return StringView(data).starts_with("ID;P"); }

Status read_sylk(ConstByteView data, Workbook* book, FileReport* report) {
  allocators::IAllocator& allocator = book->allocator();
  Loader load(*book, report);
  String text(allocator);
  if (!looks_like_sylk(data)) return Status::InvalidData;
  if (!text_of_file(data, &text)) [[unlikely]] return Status::OutOfMemory;
  Sheet* sheet = load.add_sheet("Sheet1");
  if (!sheet) return load.status();
  List<uint16_t> formats(allocator);
  String key(allocator), expression(allocator), formula(allocator);
  uint32_t column = 0, row = 0;
  StringView rest = text.view();
  while (load.ok() && !rest.empty()) {
    uint64_t end = 0;
    while (end < rest.size() && rest[end] != '\n' && rest[end] != '\r') ++end;
    const StringView line = rest.first(end);
    rest = end < rest.size() ? rest.substr(end + 1) : StringView();
    const uint64_t semicolon = line.find(';');
    const StringView kind = line.first(semicolon == StringView::npos ? line.size() : semicolon).trimmed();
    Fields fields(semicolon == StringView::npos ? StringView() : line.substr(semicolon + 1), allocator);
    char letter = 0;
    if (kind.equals("E")) break;
    if (kind.equals("P")) {
      while (fields.next(&letter))
        if (letter == 'P') (void)load.need(formats.push_back(book->add_format(fields.value())));
    } else if (kind.equals("O")) {
      continue;
    } else if (kind.equals("F")) {
      uint16_t format = 0;
      bool has_format = false, cell = false;
      uint32_t target = kColumns;
      while (fields.next(&letter)) {
        const StringView v = fields.value();
        if (letter == 'P') {
          uint64_t index = 0;
          if (v.parse_uint(&index) && index < formats.count()) format = formats[index], has_format = true;
        } else if (letter == 'X') {
          (void)place(v, kColumns, &column);
          cell = true;
        } else if (letter == 'Y') {
          (void)place(v, kRows, &row);
          cell = true;
        } else if (letter == 'C') {   // a whole column's format
          (void)place(v, kColumns, &target);
        } else if (letter == 'W') {   // first, last, characters
          StringView part, list = v;
          uint64_t numbers[3] = {0, 0, 0};
          uint32_t n = 0;
          while (n < 3 && list.next_token(' ', &part)) n += part.parse_uint(&numbers[n]);
          if (n == 3 && numbers[0] > 0 && numbers[0] <= numbers[1] && numbers[1] <= kColumns && numbers[1] - numbers[0] <= 1024 && numbers[2] > 0 && numbers[2] < 1000)
            for (uint64_t c = numbers[0] - 1; c < numbers[1]; ++c) (void)load.need(sheet->set_column_width(static_cast<uint32_t>(c), static_cast<uint32_t>(numbers[2] * 7 + 5)));
        }
      }
      if (has_format && cell && target == kColumns && format != 0 && column < kColumns && row < kRows) (void)load.need(sheet->set_format(column, row, format));
    } else if (kind.equals("C")) {
      CellContent content;
      bool has_key = false, has_expression = false, shared = false;
      uint32_t from_row = row, from_column = column;   // what R and C say
      bool has_row = false, has_column = false;
      while (fields.next(&letter)) {
        const StringView v = fields.value();
        if (letter == 'X') (void)place(v, kColumns, &column);
        else if (letter == 'Y') (void)place(v, kRows, &row);
        else if (letter == 'K') has_key = load.need(key.assign(v) && unescape(&key));
        else if (letter == 'E') has_expression = load.need(expression.assign(v) && unescape(&expression));
        else if (letter == 'M') has_expression = content.array = load.need(expression.assign(v) && unescape(&expression));   // an array formula, from this cell to the one R and C give (which have ;I and their value)
        else if (letter == 'S') shared = true;
        else if (letter == 'R') has_row = place(v, kRows, &from_row);
        else if (letter == 'C') has_column = place(v, kColumns, &from_column);
      }
      if (fields.failed()) (void)load.fail(Status::OutOfMemory);
      if (!load.ok()) break;
      if (has_key) value_of(key.view(), &content);
      formula.clear();
      if (has_expression) {
        if (content.array && has_row && has_column && from_column >= column && from_row >= row) content.range = {column, row, from_column, from_row};
        (void)load.need(append_from_r1c1(&formula, expression.view(), column, row));
      } else if (shared) {
        StringView other;
        bool array = false;
        if (formula_of(sheet->text(from_column, from_row), &other, &array))
          (void)load.need(Sheet::shift_references(other, static_cast<int32_t>(column) - static_cast<int32_t>(from_column), static_cast<int32_t>(row) - static_cast<int32_t>(from_row), &formula));
      }
      if (content.kind == ValueKind::Empty || !names_a_sheet(formula.view())) content.formula = formula.view();   // (the file has no other sheet)
      content.format = sheet->format(column, row);
      if (content.kind != ValueKind::Empty || !content.formula.empty()) (void)load.put(*sheet, column, row, content);
    }
    if (fields.failed()) (void)load.fail(Status::OutOfMemory);
  }
  return load.status();
}

Status write_sylk(Sheet& sheet, const Workbook& book, ByteBuffer* out) {
  allocators::IAllocator& allocator = book.allocator();
  String text(allocator), scratch(allocator), formula(allocator);
  TextOut x(&text);
  WrittenArrays arrays(allocator);
  uint32_t columns = 0, rows = 0;
  sheet.used_extent(&columns, &rows);
  auto value = [&](StringView v) {
    uint64_t from = 0;
    for (uint64_t i = 0; i < v.size(); ++i) {
      const uint8_t c = static_cast<uint8_t>(v[i]);
      if (c >= 0x20 && c != ';') continue;
      x << v.substr(from, i - from);
      if (c == ';') x << ";;";
      else {
        const char escape[3] = {'\x1B', static_cast<char>(0x20 + (c >> 4)), static_cast<char>(0x30 + (c & 15))};
        x << StringView(escape, 3);
      }
      from = i + 1;
    }
    x << v.substr(from);
  };
  x << "ID;PWXL;N;E\r\n";
  for (uint32_t i = 0; i < book.format_count(); ++i) {
    x << "P;P";
    value(i ? book.format(static_cast<uint16_t>(i)) : StringView("General"));
    x << "\r\n";
  }
  for (uint32_t c = 0; c < sheet.width_count(); ++c) {
    const uint32_t width = sheet.column_width(c);
    if (width > 5) (((x << "F;W").uint(c + 1) << " ").uint(c + 1) << " ").uint((width - 5 + 3) / 7) << "\r\n";
  }
  ((x << "B;Y").uint(rows ? rows : 1) << ";X").uint(columns ? columns : 1) << "\r\n";
  for (uint32_t c = 0, r = 0; sheet.next_cell(&c, &r); ++c) {
    CellContent cell;
    if (!cell_for_file(sheet, c, r, &scratch, &cell)) [[unlikely]] return Status::OutOfMemory;
    if (names_a_sheet(cell.formula)) cell.formula = StringView();
    if (cell.format) (((x << "F;P").uint(cell.format) << ";FG0G;Y").uint(r + 1) << ";X").uint(c + 1) << "\r\n";
    if (cell.kind == ValueKind::Empty && cell.formula.empty()) continue;
    ((x << "C;Y").uint(r + 1) << ";X").uint(c + 1) << ";K";
    if (cell.kind == ValueKind::Number) x.number(cell.number);
    else if (cell.kind == ValueKind::Boolean) x << (cell.number != 0 ? "TRUE" : "FALSE");
    else if (cell.kind == ValueKind::Error) x << Sheet::error_text(cell.error);
    else {
      x << "\"";
      value(cell.text);
      x << "\"";
    }
    if (!cell.formula.empty()) {
      if (cell.array && !arrays.add(cell.range)) [[unlikely]] return Status::OutOfMemory;
      formula.clear();
      if (!append_r1c1(&formula, cell.formula, c, r)) [[unlikely]] return Status::OutOfMemory;
      if (cell.array) ((x << ";R").uint(cell.range.r1 + 1) << ";C").uint(cell.range.c1 + 1) << ";M", value(formula.view());
      else x << ";E", value(formula.view());
    } else if (cell.array && arrays.has(cell.range)) x << ";I";   // (one of the other cells of an array formula)
    x << "\r\n";
  }
  x << "E\r\n";
  if (!x.ok()) [[unlikely]] return Status::OutOfMemory;
  out->clear();
  bool lost = false;
  if (!append_in_code_page(out, text.view(), 1252, &lost)) [[unlikely]] return Status::OutOfMemory;
  if (!lost && !is_utf8(out->view())) return Status::Ok;
  out->clear();   // (text that other code pages hold, or that would read as something else)
  return out->append(text.view().bytes()) ? Status::Ok : Status::OutOfMemory;
}

}  // namespace spreadsheet
