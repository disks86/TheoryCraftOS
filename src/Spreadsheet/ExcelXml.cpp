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

#include "Spreadsheet/ExcelXml.hpp"

#include "Spreadsheet/Formula.hpp"
#include "Spreadsheet/NumberFormat.hpp"
#include "Utility/Move.hpp"

namespace spreadsheet {

namespace {

constexpr const char* kNamedFormats[][2] = {
    {"General Number", ""}, {"General Date", "m/d/yyyy h:mm"}, {"Long Date", "dddd, mmmm d, yyyy"}, {"Medium Date", "d-mmm-yy"}, {"Short Date", "m/d/yyyy"}, {"Long Time", "h:mm:ss AM/PM"},
    {"Medium Time", "h:mm AM/PM"}, {"Short Time", "h:mm"}, {"Currency", "$#,##0.00_);[Red]($#,##0.00)"}, {"Euro Currency", "[$€-2] #,##0.00_);[Red]([$€-2] #,##0.00)"}, {"Fixed", "0.00"},
    {"Standard", "#,##0.00"}, {"Percent", "0.00%"}, {"Scientific", "0.00E+00"}, {"Yes/No", "\"Yes\";\"Yes\";\"No\""}, {"True/False", "\"True\";\"True\";\"False\""}, {"On/Off", "\"On\";\"On\";\"Off\""}};

struct Style {
  explicit Style(allocators::IAllocator& allocator) : id(allocator) {}
  String id;
  uint16_t format = 0;
};

class ExcelXmlReader {
 public:
  ExcelXmlReader(ConstByteView data, Workbook* book, FileReport* report) : allocator_(book->allocator()), in_(data), load_(*book, report), book_(*book), styles_(allocator_) {}

  Status read() {
    bool workbook = false;
    String name(allocator_);
    while (load_.ok() && in_.next() != xml::Event::Eof) {
      if (in_.event() != xml::Event::Start) continue;
      if (in_.is("Workbook")) workbook = true;
      else if (in_.is("Date1904")) from_1904_ = true;
      else if (in_.is("ActiveSheet")) {
        String text(allocator_);
        uint64_t index = 0;
        if (load_.need(in_.read_text(&text)) && text.view().trimmed().parse_uint(&index) && index < Workbook::kMaxSheets) active_ = static_cast<uint32_t>(index);
      } else if (in_.is("Style")) read_style();
      else if (in_.is("NamedRange")) {
        String raw(allocator_), meaning(allocator_);
        (void)attribute(in_, "Name", &name);
        (void)attribute(in_, "RefersTo", &raw);
        const StringView formula = raw.view().starts_with('=') ? raw.view().substr(1) : raw.view();
        if (!name.view().starts_with("_FilterDatabase") && !name.view().starts_with("Print_"))
          (void)load_.need(append_from_r1c1(&meaning, formula, 0, 0) && book_.add_name(name.view(), meaning.view(), sheet_ ? static_cast<int32_t>(book_.sheet_count()) - 1 : -1));
      } else if (in_.is("Worksheet")) {
        (void)attribute(in_, "Name", &name);
        sheet_ = load_.add_sheet(name.view());
      } else if (in_.is("Table") && sheet_) read_table();
    }
    if (load_.ok() && (!workbook || book_.sheet_count() == 0)) return Status::InvalidData;
    book_.set_active(active_);
    return load_.status();
  }

 private:
  void read_style() {
    Style style(allocator_);
    (void)attribute(in_, "ID", &style.id);
    const uint32_t depth = in_.depth();
    while (in_.next_child(depth)) {
      String code(allocator_);
      if (!in_.is("NumberFormat") || !attribute(in_, "Format", &code)) continue;
      StringView plain = code.view();
      for (const auto& named : kNamedFormats)
        if (plain.equals(named[0])) plain = named[1];
      style.format = book_.add_format(plain);
    }
    (void)load_.need(styles_.push_back(util::move(style)));
  }

  uint16_t style_format(uint16_t otherwise) {
    String id(allocator_);
    if (!attribute(in_, "StyleID", &id)) return otherwise;
    for (const Style& s : styles_.view())
      if (s.id.view().equals(id.view())) return s.format;
    return 0;
  }

  void read_table() {
    uint32_t row = 0, next_column = 0;
    const uint32_t depth = in_.depth();
    while (load_.ok() && in_.next_child(depth)) {
      uint32_t index = 0, span = 0;
      if (in_.is("Column")) {
        if (attribute_uint(in_, "Index", &index) && index > 0) next_column = index - 1;
        (void)attribute_uint(in_, "Span", &span);
        double points = 0;
        const bool sized = attribute_number(in_, "Width", &points) && points > 0 && points < 3000;
        if (next_column >= kColumns || span >= kColumns) continue;
        for (uint32_t c = next_column; sized && span <= 1024 && c <= next_column + span; ++c) (void)load_.need(sheet_->set_column_width(c, static_cast<uint32_t>(points * 96 / 72 + 0.5)));
        next_column += span + 1;
      } else if (in_.is("Row")) {
        if (attribute_uint(in_, "Index", &index) && index > 0) row = index - 1;
        (void)attribute_uint(in_, "Span", &span);
        const uint16_t format = style_format(0);
        uint32_t column = 0;
        const uint32_t row_depth = in_.depth();
        while (load_.ok() && in_.next_child(row_depth)) {
          if (!in_.is("Cell")) continue;
          if (attribute_uint(in_, "Index", &index) && index > 0) column = index - 1;
          uint32_t across = 0;
          (void)attribute_uint(in_, "MergeAcross", &across);
          read_cell(column, row, format);
          column = across < kColumns && column < kColumns ? column + across + 1 : kColumns;
        }
        row = row < kRows && span < kRows ? row + span + 1 : kRows;
      }
    }
  }

  void read_cell(uint32_t column, uint32_t row, uint16_t row_format) {
    CellContent content;
    content.format = style_format(row_format);
    String raw(allocator_), formula(allocator_), value(allocator_), type(allocator_), area(allocator_), cells(allocator_);
    if (attribute(in_, "Formula", &raw) && column < kColumns && row < kRows) {
      content.array = attribute(in_, "ArrayRange", &area);
      if (content.array && load_.need(append_from_r1c1(&cells, area.view(), column, row))) (void)read_range(cells.view(), &content.range);
      if (!load_.need(append_from_r1c1(&formula, raw.view().starts_with('=') ? raw.view().substr(1) : raw.view(), column, row))) return;
    }
    content.formula = formula.view();
    const uint32_t depth = in_.depth();
    while (in_.next_child(depth)) {
      if (in_.is("Comment")) load_.extras();
      if (!in_.is("Data")) continue;
      (void)attribute(in_, "Type", &type);
      if (!load_.need(in_.read_text(&value))) return;
      const StringView t = type.view();
      if (t.equals("Number")) content.kind = Sheet::parse_number(value.view().trimmed(), &content.number) ? ValueKind::Number : ValueKind::Empty;
      else if (t.equals("DateTime")) {
        content.kind = parse_iso_date(value.view(), &content.number) ? ValueKind::Number : ValueKind::Empty;
        if (content.format == 0) content.format = book_.add_format("yyyy-mm-dd");
      } else if (t.equals("Boolean")) {
        content.kind = ValueKind::Boolean;
        content.number = value.view().trimmed().equals("1");
      } else if (t.equals("Error")) {
        content.kind = ValueKind::Error;
        if (!error_from_text(value.view().trimmed(), &content.error)) content.error = ErrorKind::Value;
      } else if (!value.empty()) {
        content.kind = ValueKind::Text;
        content.text = value.view();
      }
    }
    if (content.kind != ValueKind::Empty || !content.formula.empty() || content.format != 0) (void)load_.put(*sheet_, column, row, content);
  }

  allocators::IAllocator& allocator_;
  xml::Reader in_;
  Loader load_;
  Workbook& book_;
  List<Style> styles_;
  Sheet* sheet_ = nullptr;
  uint32_t active_ = 0;
  bool from_1904_ = false;   // (the dates in this format are written out, so the day they count from does not matter)
};

}  // namespace

bool looks_like_excel_xml(ConstByteView data) {
  const StringView head = StringView(data).first(data.size() < 4096 ? data.size() : 4096);
  return head.contains("urn:schemas-microsoft-com:office:spreadsheet") && head.contains("<") && (head.contains("<Workbook") || head.contains(":Workbook"));
}

Status read_excel_xml(ConstByteView data, Workbook* book, FileReport* report) { return ExcelXmlReader(data, book, report).read(); }

Status write_excel_xml(Workbook& book, String* out) {
  out->clear();
  TextOut x(out);
  String scratch(book.allocator()), formula(book.allocator());
  x << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<?mso-application progid=\"Excel.Sheet\"?>\n<Workbook xmlns=\"urn:schemas-microsoft-com:office:spreadsheet\" xmlns:o=\"urn:schemas-microsoft-com:office:office\""
    << " xmlns:x=\"urn:schemas-microsoft-com:office:excel\" xmlns:ss=\"urn:schemas-microsoft-com:office:spreadsheet\">\n<ExcelWorkbook xmlns=\"urn:schemas-microsoft-com:office:excel\"><ActiveSheet>";
  x.uint(book.active()) << "</ActiveSheet></ExcelWorkbook>\n<Styles><Style ss:ID=\"Default\" ss:Name=\"Normal\"/>";
  for (uint32_t i = 1; i < book.format_count(); ++i) ((x << "<Style ss:ID=\"s").uint(i) << "\"><NumberFormat ss:Format=\"").escaped(book.format(static_cast<uint16_t>(i))) << "\"/></Style>";
  x << "</Styles>\n";
  for (uint32_t i = 0; i < book.sheet_count(); ++i) {
    Sheet& sheet = book.sheet(i);
    (x << "<Worksheet ss:Name=\"").escaped(book.sheet_name(i)) << "\"><Table>\n";
    for (uint32_t c = 0; c < sheet.width_count(); ++c)
      if (sheet.column_width(c)) ((x << "<Column ss:Index=\"").uint(c + 1) << "\" ss:AutoFitWidth=\"0\" ss:Width=\"").number(sheet.column_width(c) * 0.75) << "\"/>";
    uint32_t open_row = kRows;
    for (uint32_t c = 0, r = 0; sheet.next_cell(&c, &r); ++c) {
      CellContent cell;
      if (!cell_for_file(sheet, c, r, &scratch, &cell)) [[unlikely]] return Status::OutOfMemory;
      if (r != open_row) {
        if (open_row != kRows) x << "</Row>\n";
        (x << "<Row ss:Index=\"").uint(r + 1) << "\">";
        open_row = r;
      }
      (x << "<Cell ss:Index=\"").uint(c + 1) << "\"";
      if (cell.format) (x << " ss:StyleID=\"s").uint(cell.format) << "\"";
      if (!cell.formula.empty()) {
        formula.clear();
        if (!append_r1c1(&formula, cell.formula, c, r)) [[unlikely]] return Status::OutOfMemory;
        if (cell.array) {
          x << " ss:ArrayRange=\"RC";
          const uint32_t down = cell.range.r1 - r, across = cell.range.c1 - c;
          if (!cell.range.single()) x << ":R";
          if (down) (x << "[").uint(down) << "]";
          if (!cell.range.single()) x << "C";
          if (across) (x << "[").uint(across) << "]";
          x << "\"";
        }
        (x << " ss:Formula=\"=").escaped(formula.view()) << "\"";
      }
      const FormatKind kind = format_kind(book.format(cell.format));
      const bool date = cell.kind == ValueKind::Number && (kind == FormatKind::Date || kind == FormatKind::DateTime) && cell.number >= 61 && cell.number < 2958466;
      if (cell.kind == ValueKind::Empty) {
        x << "/>";
        continue;
      }
      x << (date ? "><Data ss:Type=\"DateTime\">" : cell.kind == ValueKind::Number ? "><Data ss:Type=\"Number\">" : cell.kind == ValueKind::Boolean ? "><Data ss:Type=\"Boolean\">" : cell.kind == ValueKind::Error ? "><Data ss:Type=\"Error\">" : "><Data ss:Type=\"String\">");
      if (date) {
        if (!append_iso_date(&x.string(), cell.number, true)) [[unlikely]] x.fail();
        if (x.string().size() >= 4 && !x.string().view().last(4).contains('.')) x << ".000";
      } else if (cell.kind == ValueKind::Number) x.number(cell.number);
      else if (cell.kind == ValueKind::Boolean) x << (cell.number != 0 ? "1" : "0");
      else if (cell.kind == ValueKind::Error) x << Sheet::error_text(cell.error);
      else x.escaped(cell.text, false);
      x << "</Data></Cell>";
    }
    if (open_row != kRows) x << "</Row>\n";
    x << "</Table></Worksheet>\n";
  }
  x << "</Workbook>\n";
  return x.ok() ? Status::Ok : Status::OutOfMemory;
}

}  // namespace spreadsheet
