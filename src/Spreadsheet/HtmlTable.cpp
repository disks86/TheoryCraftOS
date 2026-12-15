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

#include "Spreadsheet/HtmlTable.hpp"

#include "Dom/HtmlBuilder.hpp"
#include "Dom/LegacyEncodings.hpp"
#include "Spreadsheet/Formula.hpp"
#include "Spreadsheet/NumberFormat.hpp"

namespace spreadsheet {

namespace {

constexpr uint64_t kMaxPageBytes = 64ull << 20;

const dom::Node* outermost_table(const dom::Node* node, const dom::Node* root) {
  const dom::Node* found = nullptr;
  for (const dom::Node* n = node; n && n != root; n = n->parent)
    if (n->is_tag("table")) found = n;
  return found;
}

// The text of a cell the way it reads: blanks run together, a line for each <br> and block.
bool append_cell_text(const dom::Node* cell, String* out) {
  bool blank = true, line_due = false;
  for (const dom::Node* n = cell->first_child; n; n = dom::next_in_tree(n, cell)) {
    if (n->is_tag("br") || n->is_tag("p") || n->is_tag("div") || n->is_tag("li") || n->is_tag("tr") || n->is_tag("table")) {
      if (n->is_tag("br") ? true : !out->empty()) line_due = true;
      if (n->is_tag("br") && !out->empty()) {
        if (!out->push_back('\n')) [[unlikely]] return false;
        line_due = false;
      }
      blank = true;
      continue;
    }
    if (!n->is_text() || (n->parent && (n->parent->is_tag("style") || n->parent->is_tag("script")))) continue;
    for (const char c : n->data.view()) {
      const bool space = c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f';
      if (space && blank) continue;
      if (!space && line_due && !out->empty() && !out->push_back('\n')) [[unlikely]] return false;
      if (!space) line_due = false;
      blank = space;
      if (!out->push_back(space ? ' ' : c)) [[unlikely]] return false;
    }
  }
  while (out->view().ends_with(' ') || out->view().ends_with('\n')) out->truncate(out->size() - 1);
  return true;
}

// "1,234.50", "12.5%", "(3)": a number people wrote for people. *code: the format that shows it that way.
bool decorated_number(StringView text, double* value, const char** code, String* plain) {
  text = text.trimmed();
  const bool percent = text.ends_with('%');
  if (percent) text = text.without_suffix(1).trimmed();
  const bool sign = text.starts_with("\xE2\x88\x92");   // the typographic minus
  const bool negative = sign || text.starts_with('-');
  StringView digits = negative ? text.substr(sign ? 3 : 1) : text;
  const uint64_t point = digits.find('.');
  const StringView whole = digits.first(point == StringView::npos ? digits.size() : point);
  bool grouped = false;
  plain->clear();
  for (uint64_t i = 0; i < whole.size(); ++i) {
    if (whole[i] == ',') {
      if (i == 0 || (whole.size() - i) % 4 != 0) return false;
      grouped = true;
    } else if (!is_digit(whole[i]) || !plain->push_back(whole[i])) {
      return false;
    }
  }
  if (grouped && whole.find(',') > 3) return false;
  if ((!grouped && !percent && !sign) || whole.empty()) return false;
  const uint64_t decimals = point == StringView::npos ? 0 : digits.size() - point - 1;
  for (uint64_t i = 0; i < decimals; ++i)
    if (!is_digit(digits[point + 1 + i])) return false;
  if (decimals && !plain->append(digits.substr(point))) [[unlikely]] return false;
  if (!Sheet::parse_number(plain->view(), value)) return false;
  if (negative) *value = -*value;
  if (percent) *value /= 100;
  *code = !percent && !grouped ? "" : percent ? (decimals ? "0.00%" : "0%") : decimals ? "#,##0.00" : "#,##0";
  return true;
}

class HtmlReader {
 public:
  HtmlReader(Workbook* book, FileReport* report) : allocator_(book->allocator()), load_(*book, report), book_(*book), text_(allocator_), plain_(allocator_) {}

  Status read(const dom::Document& doc) {
    const dom::Node* root = doc.root();
    for (const dom::Node* n = root->first_child; n && load_.ok(); n = dom::next_in_tree(n, root)) {
      if (n->is_tag("img") || n->is_tag("svg")) load_.extras();
      if (!n->is_tag("table") || outermost_table(n, root) != n) continue;
      if (book_.sheet_count() >= 256) break;   // (a page of layout, not of data)
      read_table(n);
    }
    if (load_.ok() && book_.sheet_count() == 0) return Status::InvalidData;
    return load_.status();
  }

 private:
  static const dom::Node* own_table(const dom::Node* node) {
    const dom::Node* n = node->parent;
    while (n && !n->is_tag("table")) n = n->parent;
    return n;
  }
  static uint32_t span(const dom::Node* cell, const char* name, uint32_t most) {
    StringView raw;
    uint64_t value = 1;
    if (!dom::get_attribute(cell, name, &raw) || !raw.trimmed().parse_uint(&value) || value == 0) return 1;
    return value < most ? static_cast<uint32_t>(value) : most;
  }

  void read_table(const dom::Node* table) {
    text_.clear();
    for (const dom::Node* child = table->first_child; child; child = child->next)
      if (child->is_tag("caption") && !load_.need(append_cell_text(child, &text_))) return;
    Sheet* sheet = load_.add_sheet(text_.view());
    if (!sheet) return;
    List<uint32_t> busy(allocator_);   // for each column: the first row a cell from above does not reach into
    uint32_t row = 0, sized = 0;
    bool first = true;
    for (const dom::Node* n = table->first_child; n && load_.ok(); n = dom::next_in_tree(n, table)) {
      if (n->is_tag("col") && own_table(n) == table) {
        const uint32_t wide = span(n, "span", kColumns);
        const uint32_t pixels = dom::has_attribute(n, "width") ? span(n, "width", 2000) : 0;
        for (uint32_t i = 0; i < wide && sized < kColumns; ++i, ++sized)
          if (pixels > 4 && pixels != Sheet::kDefaultWidth && !load_.need(sheet->set_column_width(sized, pixels))) return;
        continue;
      }
      if (!n->is_tag("tr") || own_table(n) != table) continue;
      row += !first;
      first = false;
      uint32_t column = 0;
      for (const dom::Node* cell = n->first_child; cell && load_.ok(); cell = cell->next) {
        if (!cell->is_tag("td") && !cell->is_tag("th")) continue;
        while (column < busy.count() && busy[column] > row) ++column;
        const uint32_t wide = span(cell, "colspan", 1000), high = span(cell, "rowspan", 65534);
        read_cell(cell, *sheet, column, row);
        if (high > 1 && column < kColumns) {
          const uint32_t end = wide < kColumns - column ? column + wide : kColumns;
          if (busy.count() < end && !load_.need(busy.resize(end))) return;
          for (uint32_t c = column; c < end; ++c) busy[c] = row + high;
        }
        column = wide < kColumns - column ? column + wide : kColumns;
      }
    }
  }

  void read_cell(const dom::Node* cell, Sheet& sheet, uint32_t column, uint32_t row) {
    text_.clear();
    if (!load_.need(append_cell_text(cell, &text_))) return;
    CellContent content;
    StringView value, formula, code;
    // LibreOffice: sdval="1.5" sdnum="1033;1033;0.00"; Excel: x:num="1.5" x:fmla="=A1*2" x:str.
    if (dom::get_attribute(cell, "sdnum", &code)) {
      for (uint32_t i = 0; i < 2; ++i) {
        const uint64_t semicolon = code.find(';');
        code = semicolon == StringView::npos ? StringView() : code.substr(semicolon + 1);
      }
      if (!code.empty()) content.format = book_.add_format(code);
    }
    const bool is_text = dom::has_attribute(cell, "x:str") || (dom::get_attribute(cell, "style", &value) && value.contains("mso-number-format") && value.contains("\\@"));
    const bool has_value = dom::get_attribute(cell, "sdval", &value) || (dom::get_attribute(cell, "x:num", &value) && !value.empty());
    const StringView shown = text_.view();
    const char* guessed = "";
    if (has_value && Sheet::parse_number(value, &content.number)) content.kind = ValueKind::Number;
    else if (shown.empty()) content.kind = ValueKind::Empty;
    else if (is_text) content.kind = ValueKind::Text;
    else if (shown.equals_ignore_case("TRUE") || shown.equals_ignore_case("FALSE")) content.kind = ValueKind::Boolean, content.number = shown.equals_ignore_case("TRUE");
    else if (error_from_text(shown, &content.error)) content.kind = ValueKind::Error;
    else if (Sheet::parse_number(shown, &content.number)) content.kind = ValueKind::Number;
    else if (decorated_number(shown, &content.number, &guessed, &plain_)) {
      content.kind = ValueKind::Number;
      if (content.format == 0 && guessed[0] != '\0') content.format = book_.add_format(guessed);
    } else content.kind = ValueKind::Text;
    if (content.kind == ValueKind::Text) content.text = shown;
    bool array;
    if (dom::get_attribute(cell, "x:fmla", &value) && formula_of(value, &formula, &array)) {
      content.formula = formula, content.array = array;
      if (array && dom::get_attribute(cell, "x:arrayrange", &value)) (void)read_range(value, &content.range);
    }
    if (content.kind != ValueKind::Empty || !content.formula.empty()) (void)load_.put(sheet, column, row, content);
  }

  allocators::IAllocator& allocator_;
  Loader load_;
  Workbook& book_;
  String text_, plain_;
};

}  // namespace

bool looks_like_html(ConstByteView data) {
  StringView text(data);
  if (text.starts_with("\xEF\xBB\xBF")) text = text.substr(3);
  for (;;) {   // past blanks, an XML declaration and comments
    while (!text.empty() && (text[0] == ' ' || text[0] == '\n' || text[0] == '\r' || text[0] == '\t')) text = text.substr(1);
    const char* end = text.starts_with("<!--") ? "-->" : text.starts_with("<?") ? "?>" : nullptr;
    const uint64_t at = end ? text.find(StringView(end)) : StringView::npos;
    if (at == StringView::npos) break;
    text = text.substr(at + StringView(end).size());
  }
  static constexpr const char* kStarts[] = {"<!doctype html", "<html", "<head", "<body", "<table", "<meta", "<style", "<div"};
  for (const char* start : kStarts) {
    const StringView s(start);
    if (text.size() >= s.size() && text.first(s.size()).equals_ignore_case(s)) return true;
  }
  return false;
}

Status read_html(ConstByteView data, Workbook* book, FileReport* report) {
  if (data.size() > kMaxPageBytes) return Status::TooLarge;
  allocators::IAllocator& allocator = book->allocator();
  String text(allocator);
  dom::Encoding used;
  dom::decode_document(data, "text/html", &text, &used);
  if (data.size() != 0 && text.empty()) [[unlikely]] return Status::OutOfMemory;
  dom::Document doc(allocator);
  if (!dom::build_document(doc, text.view(), nullptr)) [[unlikely]] return Status::OutOfMemory;
  return HtmlReader(book, report).read(doc);
}

Status write_html(Workbook& book, String* out) {
  allocators::IAllocator& allocator = book.allocator();
  String scratch(allocator), shown(allocator);
  out->clear();
  TextOut x(out);
  x << "<!DOCTYPE html>\n<html>\n<head>\n<meta charset=\"utf-8\">\n<title>";
  x.escaped(book.sheet_name(book.active()), false) << "</title>\n<style>\ntable { border-collapse: collapse; margin-bottom: 2em; }\ncaption { font-weight: bold; text-align: left; }\n"
                                                   << "td { border: 1px solid #c0c0c0; padding: 2px 6px; white-space: pre-wrap; }\n.n { text-align: right; }\n.b { text-align: center; }\n</style>\n</head>\n<body>\n";
  for (uint32_t i = 0; i < book.sheet_count(); ++i) {
    Sheet& sheet = book.sheet(i);
    (x << "<table>\n<caption>").escaped(book.sheet_name(i), false) << "</caption>\n";
    uint32_t columns = 0, rows = 0;
    sheet.used_extent(&columns, &rows);
    if (uint64_t{columns} * rows > Loader::kMaxCells) return Status::TooLarge;   // (a page has a place for every cell, empty ones too)
    const uint32_t sized = sheet.width_count() < columns ? sheet.width_count() : columns;
    for (uint32_t column = 0; column < sized; ++column) (x << "<col width=\"").uint(sheet.column_width(column) ? sheet.column_width(column) : Sheet::kDefaultWidth) << "\">";
    if (sized) x << "\n";
    uint32_t c = 0, r = 0;
    bool more = sheet.next_cell(&c, &r);
    for (uint32_t row = 0; row < rows; ++row) {
      x << "<tr>";
      for (uint32_t column = 0; column < columns; ++column) {
        if (!more || c != column || r != row) {
          x << "<td></td>";
          continue;
        }
        CellContent cell;
        bool right = false;
        shown.clear();
        if (!cell_for_file(sheet, c, r, &scratch, &cell) || !sheet.display(c, r, &shown, &right)) [[unlikely]] return Status::OutOfMemory;
        const StringView code = book.format(cell.format);
        if (cell.kind == ValueKind::Number) {
          ((x << "<td class=\"n\" sdval=\"").number(cell.number) << "\" sdnum=\"1033;1033;").escaped(code) << "\">";
          x.escaped(shown.view(), false);
        } else if (cell.kind == ValueKind::Text) {
          // Text that would read as something else says so, in Excel's way.
          double number;
          ErrorKind error;
          const bool mark = Sheet::parse_number(cell.text, &number) || error_from_text(cell.text, &error) || cell.text.equals_ignore_case("TRUE") || cell.text.equals_ignore_case("FALSE") || cell.text.contains('%') || cell.text.contains(',');
          x << (mark ? "<td x:str>" : "<td>");
          StringView rest = cell.text;
          for (uint64_t line = rest.find('\n'); line != StringView::npos; line = rest.find('\n')) {
            x.escaped(rest.first(line), false) << "<br>";
            rest = rest.substr(line + 1);
          }
          x.escaped(rest, false);
        } else {
          (x << (cell.kind == ValueKind::Empty ? "<td>" : "<td class=\"b\">")).escaped(cell.kind == ValueKind::Empty ? StringView() : cell.kind == ValueKind::Boolean ? StringView(cell.number != 0 ? "TRUE" : "FALSE") : StringView(Sheet::error_text(cell.error)), false);
        }
        x << "</td>";
        ++c;
        more = sheet.next_cell(&c, &r);
      }
      x << "</tr>\n";
    }
    x << "</table>\n";
  }
  x << "</body>\n</html>\n";
  return x.ok() ? Status::Ok : Status::OutOfMemory;
}

}  // namespace spreadsheet
