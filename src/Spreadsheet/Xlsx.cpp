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

#include "Spreadsheet/Xlsx.hpp"

#include "Spreadsheet/Formula.hpp"
#include "Spreadsheet/NumberFormat.hpp"
#include "Utility/Move.hpp"

namespace spreadsheet {

using media::ZipReader;
using media::ZipWriter;

namespace {

struct SharedFormula {
  explicit SharedFormula(allocators::IAllocator& allocator) : text(allocator) {}
  uint32_t id = 0, column = 0, row = 0;
  String text;
};

struct Table {
  explicit Table(allocators::IAllocator& allocator) : name(allocator), columns(allocator) {}
  String name;
  List<String> columns;
  uint32_t sheet = 0;
  Reference area;
  uint32_t header_rows = 1, total_rows = 0;
};

// Columns of tables (Sales[Total], Sales[[#Headers],[a]:[b]], [@Price]) as the cells they are.
class TableNames final : public IFormulaNames {
 public:
  TableNames(Workbook& book, const List<UniquePointer<Table>>& tables) : book_(book), tables_(tables) {}
  uint32_t sheet = 0, column = 0, row = 0;   // the cell the formula is in

  bool replace_sheet(StringView, String*, bool*) override { return false; }
  bool replace_name(StringView name, String* out, bool* failed) override {
    const uint64_t bracket = name.find('[');
    const StringView table_name = name.first(bracket == StringView::npos ? name.size() : bracket);
    const Table* table = nullptr;
    for (const UniquePointer<Table>& entry : tables_.view()) {
      const Table& t = *entry;
      const bool inside = t.sheet == sheet && column >= t.area.c0 && column <= t.area.c1 && row >= t.area.r0 && row <= t.area.r1;
      if (table_name.empty() ? inside && bracket != StringView::npos : t.name.view().equals_ignore_case(table_name)) table = &t;
    }
    if (!table) return false;
    bool all = false, data = false, headers = false, totals = false, this_row = false;
    uint32_t first = table->area.c0, last = table->area.c1;
    StringView inner = bracket == StringView::npos ? StringView() : name.substr(bracket + 1).without_suffix(1);
    if (inner.starts_with('@')) {
      this_row = true;
      inner = inner.substr(1);
    }
    bool named = false, to = false;
    uint64_t at = 0;
    while (at < inner.size()) {
      const char c = inner[at];
      if (c == ' ' || c == ',' || c == ':') {
        to = c == ':' || (to && c == ' ');
        ++at;
        continue;
      }
      uint64_t end = at + 1;
      StringView item;
      if (c == '[') {
        while (end < inner.size() && inner[end] != ']') end += inner[end] == '\'' ? 2 : 1;
        if (end > inner.size()) end = inner.size();
        item = inner.substr(at + 1, end - at - 1);
        ++end;
      } else {
        end = inner.size();
        item = inner.substr(at);
      }
      at = end;
      if (item.equals_ignore_case("#All")) all = true;
      else if (item.equals_ignore_case("#Data")) data = true;
      else if (item.equals_ignore_case("#Headers")) headers = true;
      else if (item.equals_ignore_case("#Totals")) totals = true;
      else if (item.equals_ignore_case("#This Row")) this_row = true;
      else {
        uint32_t index = 0;
        if (!column_index(*table, item, &index, failed)) return false;
        last = table->area.c0 + index;
        if (!named || !to) first = last;
        named = true;
        to = false;
      }
    }
    uint32_t top = table->area.r0 + table->header_rows, bottom = table->area.r1 >= table->total_rows ? table->area.r1 - table->total_rows : 0;
    if (all) top = table->area.r0, bottom = table->area.r1;
    else if (this_row) top = bottom = row;
    else if (headers) top = table->area.r0, bottom = data ? bottom : table->area.r0;
    else if (totals) top = data ? top : table->area.r1, bottom = table->area.r1;
    if (top > bottom || last >= kColumns) return false;
    String where(book_.allocator());
    Reference ref;
    if (table->sheet != sheet && !append_sheet_name(&where, book_.sheet_name(table->sheet))) [[unlikely]] return *failed = true;
    ref.sheet = where.view();
    ref.c0 = first < last ? first : last;
    ref.c1 = first < last ? last : first;
    ref.r0 = top;
    ref.r1 = bottom;
    ref.c0_fixed = ref.c1_fixed = true;
    ref.r0_fixed = ref.r1_fixed = !this_row;
    ref.area = ref.c0 != ref.c1 || ref.r0 != ref.r1;
    if (!append_reference(out, ref)) [[unlikely]] *failed = true;
    return true;
  }

 private:
  bool column_index(const Table& table, StringView written, uint32_t* index, bool* failed) {
    String plain(book_.allocator());   // (an apostrophe stands before a bracket, '#', '@' or apostrophe in the name)
    for (uint64_t i = 0; i < written.size(); ++i) {
      if (written[i] == '\'' && i + 1 < written.size()) ++i;
      if (!plain.push_back(written[i])) [[unlikely]] *failed = true;
    }
    for (uint32_t i = 0; i < table.columns.count(); ++i) {
      if (!table.columns[i].view().equals_ignore_case(plain.view())) continue;
      *index = i;
      return true;
    }
    return false;
  }

  Workbook& book_;
  const List<UniquePointer<Table>>& tables_;
};

class XlsxReader {
 public:
  XlsxReader(ConstByteView data, Workbook* book, FileReport* report)
      : allocator_(book->allocator()), source_(data), zip_(allocator_, source_), load_(*book, report), book_(*book), part_(allocator_), strings_(allocator_), ends_(allocator_), formats_(allocator_), tables_(allocator_) {}

  Status read() {
    if (!zip_.open()) return Status::InvalidData;
    if (package_has_extras(zip_)) load_.extras();
    String main(allocator_), folder(allocator_);
    List<Relationship> links(allocator_);
    if (!relationships(StringView(), &links)) return load_.status();
    for (const Relationship& r : links.view())
      if (main.empty() && r.type.view().ends_with("/officeDocument") && !main.assign(r.target.view())) [[unlikely]] return Status::OutOfMemory;
    if (main.empty() && !main.assign("xl/workbook.xml")) [[unlikely]] return Status::OutOfMemory;
    links.clear();
    if (!relationships(main.view(), &links)) return load_.status();

    for (const Relationship& r : links.view()) {
      if (r.type.view().ends_with("/sharedStrings") && read_part(zip_, r.target.view(), &part_)) read_strings();
      if (r.type.view().ends_with("/styles") && read_part(zip_, r.target.view(), &part_)) read_styles();
      if (!load_.ok()) return load_.status();
    }
    ByteBuffer workbook(allocator_);
    if (!read_part(zip_, main.view(), &workbook)) return Status::InvalidData;
    read_workbook(workbook.view(), links);
    if (load_.ok()) place_tables();
    return load_.status();
  }

 private:
  bool relationships(StringView source, List<Relationship>* out) { return load_.need(read_relationships(allocator_, zip_, source, out)); }

  // Text with Excel's way of writing characters XML has no place for ("_x000D_").
  bool append_excel_text(String* out, StringView text) {
    for (uint64_t i = 0; i < text.size();) {
      if (text[i] == '_' && i + 7 <= text.size() && text[i + 1] == 'x' && text[i + 6] == '_') {
        uint32_t code = 0;
        bool hex = true;
        for (uint64_t k = i + 2; k < i + 6; ++k) {
          const char c = text[k];
          const uint32_t digit = is_digit(c) ? static_cast<uint32_t>(c - '0') : static_cast<uint8_t>((c | 0x20) - 'a') < 6 ? static_cast<uint32_t>((c | 0x20) - 'a' + 10) : 16;
          hex = hex && digit < 16;
          code = code * 16 + (digit & 15);
        }
        if (hex && code < 0x80) {
          if (code != 0 && !out->push_back(static_cast<char>(code))) [[unlikely]] return false;
          i += 7;
          continue;
        }
      }
      const uint64_t next = text.find('_', i + 1);
      const uint64_t end = next == StringView::npos ? text.size() : next;
      if (!out->append(text.substr(i, end - i))) [[unlikely]] return false;
      i = end;
    }
    return true;
  }

  // The text of an <si> or <is>: its <t> and those of its runs, but not the reading aids (<rPh>).
  bool read_rich_text(xml::Reader& in, String* out) {
    const uint32_t depth = in.depth();
    String raw(allocator_);
    while (in.next_child(depth)) {
      if (in.is("t")) {
        raw.clear();
        if (!in.read_text(&raw) || !append_excel_text(out, raw.view())) [[unlikely]] return false;
      } else if (in.is("r")) {
        const uint32_t run = in.depth();
        while (in.next_child(run)) {
          if (!in.is("t")) continue;
          raw.clear();
          if (!in.read_text(&raw) || !append_excel_text(out, raw.view())) [[unlikely]] return false;
        }
      }
    }
    return true;
  }

  void read_strings() {
    xml::Reader in(part_.view());
    while (load_.ok() && in.next() != xml::Event::Eof)
      if (in.event() == xml::Event::Start && in.is("si")) (void)load_.need(read_rich_text(in, &strings_) && ends_.push_back(strings_.size()));
  }

  void read_styles() {
    struct Custom {
      uint32_t id;
      uint16_t format;
    };
    List<Custom> custom(allocator_);
    String code(allocator_);
    xml::Reader in(part_.view());
    while (load_.ok() && in.next() != xml::Event::Eof) {
      if (in.event() != xml::Event::Start) continue;
      if (in.is("numFmt")) {
        uint32_t id;
        if (attribute_uint(in, "numFmtId", &id) && attribute(in, "formatCode", &code)) (void)load_.need(custom.push_back({id, book_.add_format(code.view())}));
      } else if (in.is("dxfs") || in.is("cellStyleXfs")) {
        in.skip_element();
      } else if (in.is("cellXfs")) {
        const uint32_t depth = in.depth();
        while (load_.ok() && in.next_child(depth)) {
          if (!in.is("xf")) continue;
          uint32_t id = 0;
          (void)attribute_uint(in, "numFmtId", &id);
          uint16_t format = 0;
          bool found = false;
          for (const Custom& c : custom.view())
            if (c.id == id) format = c.format, found = true;
          if (!found) format = book_.add_format(builtin_format(id));
          (void)load_.need(formats_.push_back(format));
        }
      }
    }
  }

  void read_workbook(ConstByteView part, const List<Relationship>& links) {
    xml::Reader in(part);
    List<int32_t> indexes(allocator_);   // of the sheets the file lists (a chart on a sheet of its own is none): which the workbook has
    String name(allocator_), id(allocator_), meaning(allocator_);
    List<uint32_t> parts(allocator_);    // for each sheet of the workbook: its relationship
    uint32_t active = 0;
    while (load_.ok() && in.next() != xml::Event::Eof) {
      if (in.event() != xml::Event::Start) continue;
      if (in.is("workbookPr")) {
        StringView value;
        from_1904_ = in.attribute_local("date1904", &value) && (value.equals("1") || value.equals("true"));
      } else if (in.is("workbookView")) {
        (void)attribute_uint(in, "activeTab", &active);
      } else if (in.is("sheet")) {
        (void)attribute(in, "name", &name);
        StringView raw;
        id.clear();   // (sheetId is not it: the one with a prefix is)
        uint64_t cursor = 0;
        StringView key;
        while (in.next_attribute(&cursor, &key, &raw))
          if (key.contains(':') && xml::local_name(key).equals("id") && !xml::append_decoded(&id, raw)) [[unlikely]] (void)load_.fail(Status::OutOfMemory);
        int32_t index = -1;
        for (uint32_t i = 0; i < links.count(); ++i) {
          if (!links[i].id.view().equals(id.view()) || !links[i].type.view().ends_with("/worksheet")) continue;
          if (!load_.add_sheet(name.view())) return;
          index = static_cast<int32_t>(book_.sheet_count()) - 1;
          (void)load_.need(parts.push_back(i));
          break;
        }
        if (index < 0) load_.extras();
        (void)load_.need(indexes.push_back(index));
      } else if (in.is("definedName")) {
        uint32_t own = 0;
        const bool local = attribute_uint(in, "localSheetId", &own);
        (void)attribute(in, "name", &name);
        meaning.clear();
        String plain(allocator_);
        if (!load_.need(in.read_text(&meaning) && append_without_prefixes(&plain, meaning.view()))) return;
        if (name.view().starts_with("_xlnm.")) continue;   // (print areas, filters)
        if (local && (own >= indexes.count() || indexes[own] < 0)) continue;
        (void)load_.need(book_.add_name(name.view(), plain.view(), local ? indexes[own] : -1));
      }
    }
    if (book_.sheet_count() == 0) (void)load_.fail(Status::InvalidData);
    if (active < indexes.count() && indexes[active] >= 0) book_.set_active(static_cast<uint32_t>(indexes[active]));
    for (uint32_t i = 0; i < parts.count() && load_.ok(); ++i) {
      const StringView target = links[parts[i]].target.view();
      if (!read_part(zip_, target, &part_)) {
        (void)load_.fail(Status::InvalidData);
        return;
      }
      read_sheet(book_.sheet(i));
      read_tables(target, i);
    }
  }

  void read_sheet(Sheet& sheet) {
    xml::Reader in(part_.view());
    List<SharedFormula> shared(allocator_);
    uint32_t row = 0, column = 0;
    bool first_row = true;
    while (load_.ok() && in.next() != xml::Event::Eof) {
      if (in.event() != xml::Event::Start) continue;
      if (in.is("col")) {
        uint32_t low = 0, high = 0;
        double width = 0;
        if (!attribute_uint(in, "min", &low) || !attribute_uint(in, "max", &high) || !attribute_number(in, "width", &width) || low == 0 || !(width > 0 && width < 1000)) continue;
        if (high > kColumns || high - low > 1024) continue;   // (a width for all the columns there are: the usual one will do)
        for (uint32_t c = low - 1; c < high; ++c) (void)load_.need(sheet.set_column_width(c, static_cast<uint32_t>(width * 7 + 0.5)));
      } else if (in.is("row")) {
        uint32_t number = 0;
        if (attribute_uint(in, "r", &number) && number > 0) row = number - 1;
        else row += !first_row;
        first_row = false;
        column = 0;
      } else if (in.is("c")) {
        StringView where;
        uint32_t c, r;
        if (in.attribute_local("r", &where) && Sheet::parse_reference(where, &c, &r)) column = c, row = r;
        read_cell(in, sheet, column, row, &shared);
        ++column;
      } else if (in.is("drawing") || in.is("legacyDrawing")) {
        load_.extras();
      }
    }
  }

  void read_cell(xml::Reader& in, Sheet& sheet, uint32_t column, uint32_t row, List<SharedFormula>* shared) {
    StringView type;
    (void)in.attribute_local("t", &type);
    CellContent content;
    uint32_t style = 0;
    if (attribute_uint(in, "s", &style) && style < formats_.count()) content.format = formats_[style];
    String formula(allocator_), raw(allocator_), value(allocator_), text(allocator_);
    bool has_value = false;
    const uint32_t depth = in.depth();
    while (in.next_child(depth)) {
      if (in.is("f")) {
        StringView kind;
        (void)in.attribute_local("t", &kind);
        content.array = kind.equals("array");
        StringView cells;
        if (content.array && in.attribute_local("ref", &cells)) (void)read_range(cells, &content.range);
        uint32_t id = 0;
        const bool is_shared = kind.equals("shared") && attribute_uint(in, "si", &id);
        if (kind.equals("dataTable")) continue;   // (its value stays)
        if (!load_.need(in.read_text(&raw) && append_without_prefixes(&formula, raw.view().trimmed()))) return;
        if (!is_shared) continue;
        SharedFormula* master = nullptr;
        for (uint64_t i = shared->count(); i > 0 && !master; --i)
          if ((*shared)[i - 1].id == id) master = &(*shared)[i - 1];
        if (!formula.empty()) {
          SharedFormula fresh(allocator_);
          fresh.id = id;
          fresh.column = column;
          fresh.row = row;
          if (shared->count() < 65536 && !load_.need(fresh.text.assign(formula.view()) && shared->push_back(util::move(fresh)))) return;
        } else if (master && !load_.need(Sheet::shift_references(master->text.view(), static_cast<int32_t>(column) - static_cast<int32_t>(master->column),
                                                                 static_cast<int32_t>(row) - static_cast<int32_t>(master->row), &formula))) {
          return;
        }
      } else if (in.is("v")) {
        if (!load_.need(in.read_text(&value))) return;
        has_value = true;
      } else if (in.is("is")) {
        if (!load_.need(read_rich_text(in, &text))) return;
        has_value = true;
      }
    }
    content.formula = formula.view();
    if (has_value) {
      if (type.equals("s")) {
        uint64_t index = 0;
        if (value.view().trimmed().parse_uint(&index) && index < ends_.count()) {
          const uint64_t start = index ? ends_[index - 1] : 0;
          content.kind = ValueKind::Text;
          content.text = strings_.view().substr(start, ends_[index] - start);
        }
      } else if (type.equals("inlineStr")) {
        content.kind = ValueKind::Text;
        content.text = text.view();
      } else if (type.equals("str")) {
        if (!load_.need(append_excel_text(&text, value.view()))) return;
        content.kind = ValueKind::Text;
        content.text = text.view();
      } else if (type.equals("b")) {
        content.kind = ValueKind::Boolean;
        content.number = value.view().trimmed().equals("1") || value.view().trimmed().equals("true");
      } else if (type.equals("e")) {
        content.kind = ValueKind::Error;
        if (!error_from_text(value.view().trimmed(), &content.error)) content.error = ErrorKind::Value;
      } else if (type.equals("d")) {
        if (parse_iso_date(value.view(), &content.number)) content.kind = ValueKind::Number;
        if (content.format == 0) content.format = book_.add_format("yyyy-mm-dd");
      } else if (Sheet::parse_number(value.view().trimmed(), &content.number)) {
        content.kind = ValueKind::Number;
        if (from_1904_ && is_date_kind(format_kind(book_.format(content.format))) && format_kind(book_.format(content.format)) != FormatKind::Time) content.number += k1904Offset;
      }
    }
    if (content.kind == ValueKind::Text && content.text.empty() && content.formula.empty()) content.kind = ValueKind::Empty;
    if (content.kind != ValueKind::Empty || !content.formula.empty() || content.format != 0) (void)load_.put(sheet, column, row, content);
  }

  void read_tables(StringView sheet_part, uint32_t index) {
    List<Relationship> links(allocator_);
    if (!relationships(sheet_part, &links)) return;
    for (const Relationship& link : links.view()) {
      if (!link.type.view().ends_with("/table") || !read_part(zip_, link.target.view(), &part_)) continue;
      xml::Reader in(part_.view());
      UniquePointer<Table> made = UniquePointer<Table>::make(allocator_, allocator_);
      if (!load_.need(static_cast<bool>(made))) return;
      Table& table = *made;
      table.sheet = index;
      String area(allocator_);
      while (load_.ok() && in.next() != xml::Event::Eof) {
        if (in.event() != xml::Event::Start) continue;
        if (in.is("table")) {
          if (!attribute(in, "displayName", &table.name)) (void)attribute(in, "name", &table.name);
          (void)attribute(in, "ref", &area);
          (void)attribute_uint(in, "headerRowCount", &table.header_rows);
          (void)attribute_uint(in, "totalsRowCount", &table.total_rows);
        } else if (in.is("tableColumn")) {
          String raw(allocator_), name(allocator_);
          (void)attribute(in, "name", &raw);
          (void)load_.need(append_excel_text(&name, raw.view()) && table.columns.push_back(util::move(name)));
        }
      }
      uint64_t at = 0;
      if (read_reference(area.view(), &at, &table.area) && !table.name.empty()) (void)load_.need(tables_.push_back(util::move(made)));
    }
  }

  void place_tables() {
    if (tables_.count() == 0) return;
    TableNames names(book_, tables_);
    for (uint32_t i = 0; i < book_.sheet_count(); ++i) {
      Sheet& sheet = book_.sheet(i);
      names.sheet = i;
      for (uint32_t c = 0, r = 0; sheet.next_cell(&c, &r); ++c) {
        StringView formula;
        bool array = false, changed = false;
        CellRange range;
        if (sheet.array_at(c, r, &range) && !range.begins_at(c, r)) continue;
        if (!formula_of(sheet.text(c, r), &formula, &array) || formula.find('[') == StringView::npos) continue;
        names.column = c;
        names.row = r;
        String next(allocator_);
        if (!load_.need(append_renamed(&next, formula, names, &changed)) || (changed && !load_.need(sheet.replace_formula(c, r, next.view())))) return;
      }
    }
  }

  allocators::IAllocator& allocator_;
  media::MemoryZipSource source_;
  ZipReader zip_;
  Loader load_;
  Workbook& book_;
  ByteBuffer part_;
  String strings_;             // the shared strings, one after the other
  List<uint64_t> ends_;        // where each of them ends
  List<uint16_t> formats_;     // the number format of each cell style
  List<UniquePointer<Table>> tables_;
  bool from_1904_ = false;
};

constexpr const char* kHead = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
constexpr const char* kMainNamespace = "http://schemas.openxmlformats.org/spreadsheetml/2006/main";
constexpr const char* kLinks = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";

}  // namespace

bool looks_like_xlsx(ConstByteView data) {
  const StringView bytes(data);
  if (!bytes.starts_with(StringView("PK\x03\x04", 4))) return false;
  // The names of the members stand as they are in the archive.
  return bytes.find("xl/workbook.xml") != StringView::npos || (bytes.find("xl/worksheets/") != StringView::npos && bytes.find("xl/workbook.bin") == StringView::npos);
}

Status read_xlsx(ConstByteView data, Workbook* book, FileReport* report) { return XlsxReader(data, book, report).read(); }

Status write_xlsx(Workbook& book, XlsxKind kind, ByteBuffer* out) {
  allocators::IAllocator& allocator = book.allocator();
  ZipWriter zip(allocator, out);
  String text(allocator), strings(allocator), scratch(allocator), formula(allocator);
  bool zipped = true;
  auto add = [&](StringView name) {
    zipped = zipped && zip.add(name, text.view().bytes());
    text.clear();
  };
  TextOut x(&text), shared(&strings);
  const uint32_t sheets = book.sheet_count();

  static constexpr const char* kTypes[4] = {"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml", "application/vnd.ms-excel.sheet.macroEnabled.main+xml",
                                            "application/vnd.openxmlformats-officedocument.spreadsheetml.template.main+xml", "application/vnd.ms-excel.template.macroEnabled.main+xml"};
  x << kHead << "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
    << "<Default Extension=\"xml\" ContentType=\"application/xml\"/><Override PartName=\"/xl/workbook.xml\" ContentType=\"" << kTypes[static_cast<uint32_t>(kind)] << "\"/>";
  for (uint32_t i = 0; i < sheets; ++i)
    (x << "<Override PartName=\"/xl/worksheets/sheet").uint(i + 1) << ".xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>";
  x << "<Override PartName=\"/xl/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml\"/>"
    << "<Override PartName=\"/xl/sharedStrings.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sharedStrings+xml\"/></Types>";
  add("[Content_Types].xml");
  x << kHead << "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"><Relationship Id=\"rId1\" Type=\"" << kLinks
    << "/officeDocument\" Target=\"xl/workbook.xml\"/></Relationships>";
  add("_rels/.rels");

  x << kHead << "<workbook xmlns=\"" << kMainNamespace << "\" xmlns:r=\"" << kLinks << "\"><workbookPr/><bookViews><workbookView activeTab=\"";
  x.uint(book.active()) << "\"/></bookViews><sheets>";
  for (uint32_t i = 0; i < sheets; ++i) (((x << "<sheet name=\"").escaped(book.sheet_name(i)) << "\" sheetId=\"").uint(i + 1) << "\" r:id=\"rId").uint(i + 1) << "\"/>";
  x << "</sheets><calcPr calcId=\"0\" fullCalcOnLoad=\"1\"/></workbook>";
  add("xl/workbook.xml");
  x << kHead << "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
  for (uint32_t i = 0; i < sheets; ++i)
    ((x << "<Relationship Id=\"rId").uint(i + 1) << "\" Type=\"" << kLinks << "/worksheet\" Target=\"worksheets/sheet").uint(i + 1) << ".xml\"/>";
  (x << "<Relationship Id=\"rId").uint(sheets + 1) << "\" Type=\"" << kLinks << "/styles\" Target=\"styles.xml\"/>";
  (x << "<Relationship Id=\"rId").uint(sheets + 2) << "\" Type=\"" << kLinks << "/sharedStrings\" Target=\"sharedStrings.xml\"/></Relationships>";
  add("xl/_rels/workbook.xml.rels");

  // One cell style for each number format, in their order.
  x << kHead << "<styleSheet xmlns=\"" << kMainNamespace << "\">";
  uint32_t custom = 0, id = 0;
  for (uint32_t i = 1; i < book.format_count(); ++i) custom += !find_builtin_format(book.format(static_cast<uint16_t>(i)), &id);
  if (custom) {
    (x << "<numFmts count=\"").uint(custom) << "\">";
    for (uint32_t i = 1; i < book.format_count(); ++i) {
      const StringView code = book.format(static_cast<uint16_t>(i));
      if (!find_builtin_format(code, &id)) ((x << "<numFmt numFmtId=\"").uint(163 + i) << "\" formatCode=\"").escaped(code) << "\"/>";
    }
    x << "</numFmts>";
  }
  x << "<fonts count=\"1\"><font><sz val=\"11\"/><name val=\"Calibri\"/><family val=\"2\"/></font></fonts><fills count=\"2\"><fill><patternFill patternType=\"none\"/></fill><fill><patternFill patternType=\"gray125\"/></fill></fills>"
    << "<borders count=\"1\"><border><left/><right/><top/><bottom/><diagonal/></border></borders><cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs><cellXfs count=\"";
  x.uint(book.format_count()) << "\">";
  for (uint32_t i = 0; i < book.format_count(); ++i) {
    if (!find_builtin_format(book.format(static_cast<uint16_t>(i)), &id)) id = i ? 163 + i : 0;
    (x << "<xf numFmtId=\"").uint(id) << "\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\"" << (i ? " applyNumberFormat=\"1\"/>" : "/>");
  }
  x << "</cellXfs><cellStyles count=\"1\"><cellStyle name=\"Normal\" xfId=\"0\" builtinId=\"0\"/></cellStyles></styleSheet>";
  add("xl/styles.xml");

  uint64_t string_count = 0;
  for (uint32_t i = 0; i < sheets; ++i) {
    Sheet& sheet = book.sheet(i);
    x << kHead << "<worksheet xmlns=\"" << kMainNamespace << "\"><sheetViews><sheetView " << (i == book.active() ? "tabSelected=\"1\" " : "") << "workbookViewId=\"0\"/></sheetViews>";
    bool columns = false;
    for (uint32_t c = 0; c < sheet.width_count(); ++c) {
      const uint32_t width = sheet.column_width(c);
      if (width == 0) continue;
      if (!columns) x << "<cols>";
      columns = true;
      (((x << "<col min=\"").uint(c + 1) << "\" max=\"").uint(c + 1) << "\" width=\"").number(width / 7.0) << "\" customWidth=\"1\"/>";
    }
    if (columns) x << "</cols>";
    x << "<sheetData>";
    uint32_t open_row = kRows;
    for (uint32_t c = 0, r = 0; sheet.next_cell(&c, &r); ++c) {
      CellContent cell;
      if (!cell_for_file(sheet, c, r, &scratch, &cell)) [[unlikely]] return Status::OutOfMemory;
      if (r != open_row) {
        if (open_row != kRows) x << "</row>";
        (x << "<row r=\"").uint(r + 1) << "\">";
        open_row = r;
      }
      (x << "<c r=\"").cell(c, r) << "\"";
      if (cell.format) (x << " s=\"").uint(cell.format) << "\"";
      const bool has_formula = !cell.formula.empty();
      // An error that may only mean that the formula is not understood here is left out, so that the next program works the cell out.
      const bool worked_out = has_formula || cell.array;   // (array: one of the other cells that an array formula fills, which have their value only)
      if (worked_out && cell.unknown) cell.kind = ValueKind::Empty;
      const char* type = cell.kind == ValueKind::Boolean ? " t=\"b\">" : cell.kind == ValueKind::Error ? " t=\"e\">" : cell.kind == ValueKind::Text ? (worked_out ? " t=\"str\">" : " t=\"s\">") : ">";
      x << type;
      if (has_formula) {
        formula.clear();
        if (!append_with_prefixes(&formula, cell.formula)) [[unlikely]] return Status::OutOfMemory;
        if (cell.array) {
          (x << "<f t=\"array\" ref=\"").cell(c, r);
          if (!cell.range.single()) (x << ":").cell(cell.range.c1, cell.range.r1);
          x << "\">";
        }
        else x << "<f>";
        x.escaped(formula.view(), false) << "</f>";
      }
      if (cell.kind == ValueKind::Number) (x << "<v>").number(cell.number) << "</v>";
      else if (cell.kind == ValueKind::Boolean) x << (cell.number != 0 ? "<v>1</v>" : "<v>0</v>");
      else if (cell.kind == ValueKind::Error) x << "<v>" << Sheet::error_text(cell.error) << "</v>";
      else if (cell.kind == ValueKind::Text && worked_out) (x << "<v>").escaped(cell.text, false) << "</v>";
      else if (cell.kind == ValueKind::Text) {
        (x << "<v>").uint(string_count++) << "</v>";
        (shared << "<si><t xml:space=\"preserve\">").escaped(cell.text, false) << "</t></si>";
      }
      x << "</c>";
    }
    if (open_row != kRows) x << "</row>";
    x << "</sheetData></worksheet>";
    if (!x.ok()) [[unlikely]] return Status::OutOfMemory;
    String name(allocator);
    if (!name.append("xl/worksheets/sheet") || !name.append_uint(i + 1) || !name.append(".xml")) [[unlikely]] return Status::OutOfMemory;
    add(name.view());
  }
  ((x << kHead << "<sst xmlns=\"" << kMainNamespace << "\" count=\"").uint(string_count) << "\" uniqueCount=\"").uint(string_count) << "\">" << strings.view() << "</sst>";
  add("xl/sharedStrings.xml");
  if (!x.ok() || !shared.ok() || !zipped || !zip.finish()) [[unlikely]] return Status::OutOfMemory;
  return Status::Ok;
}

}  // namespace spreadsheet
