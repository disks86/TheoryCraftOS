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

#include "Spreadsheet/Ods.hpp"

#include "Spreadsheet/Formula.hpp"
#include "Spreadsheet/NumberFormat.hpp"
#include "Utility/Move.hpp"

namespace spreadsheet {

namespace {

constexpr StringView kMime = "application/vnd.oasis.opendocument.spreadsheet";
constexpr StringView kTemplateMime = "application/vnd.oasis.opendocument.spreadsheet-template";

// --- Reading

struct DataStyle {
  explicit DataStyle(allocators::IAllocator& allocator) : name(allocator), code(allocator) {}
  String name, code;
};
struct CellStyle {
  explicit CellStyle(allocators::IAllocator& allocator) : name(allocator), parent(allocator), data(allocator) {}
  String name, parent, data;
  int32_t format = -1;   // once looked up
};
struct ColumnStyle {
  explicit ColumnStyle(allocators::IAllocator& allocator) : name(allocator) {}
  String name;
  uint32_t width = 0;
};

// "2.258cm", "0.8925in", "64pt" in pixels of 1/96 inch.
uint32_t pixels_of(StringView length) {
  uint64_t end = 0;
  while (end < length.size() && (is_digit(length[end]) || length[end] == '.')) ++end;
  double value = 0;
  if (!Sheet::parse_number(length.first(end), &value)) return 0;
  const StringView unit = length.substr(end);
  value *= unit.equals("cm") ? 96 / 2.54 : unit.equals("mm") ? 96 / 25.4 : unit.equals("in") || unit.equals("inch") ? 96 : unit.equals("pt") ? 96.0 / 72 : unit.equals("pc") ? 16 : 1;
  return value > 0 && value < 4000 ? static_cast<uint32_t>(value + 0.5) : 0;
}

class OdsReader {
 public:
  OdsReader(Workbook* book, FileReport* report) : allocator_(book->allocator()), load_(*book, report), book_(*book), data_styles_(allocator_), cell_styles_(allocator_), column_styles_(allocator_), active_(allocator_) {}

  // styles.xml, settings.xml and content.xml of a package, in this order, or the one file of a flat document.
  void read(ConstByteView part) {
    xml::Reader in(part);
    while (load_.ok() && in.next() != xml::Event::Eof) {
      if (in.event() != xml::Event::Start) continue;
      if (in.name().starts_with("number:")) read_data_style(in);
      else if (in.is("style")) read_style(in);
      else if (in.is("config-item")) {
        StringView name;
        if (in.attribute_local("name", &name) && name.equals("ActiveTable")) {
          active_.clear();
          (void)load_.need(in.read_text(&active_));
        }
      } else if (in.is("named-range") || in.is("named-expression")) read_name(in);
      else if (in.name().equals("table:table")) read_table(in);
      else if (in.is("tracked-changes") || in.is("scripts")) in.skip_element();
      else if (in.is("spreadsheet")) found_ = true;
    }
  }

  Status finish() {
    if (load_.ok() && (!found_ || book_.sheet_count() == 0)) return Status::InvalidData;
    uint32_t index = 0;
    if (book_.find_sheet(active_.view(), &index)) book_.set_active(index);
    return load_.status();
  }
  Loader& loader() { return load_; }

 private:
  // Letters of a format's literal text, so that they are not taken for places.
  static bool append_literal(String* out, StringView text) {
    bool plain = true;
    for (const char c : text) plain = plain && (c == ' ' || c == '-' || c == '/' || c == ':' || c == '(' || c == ')' || c == '$' || c == ',' || c == '+');
    if (text.empty()) return true;
    if (plain) return out->append(text);
    if (!out->push_back('"')) [[unlikely]] return false;
    for (const char c : text)
      if (c != '"' && !out->push_back(c)) [[unlikely]] return false;
    return out->push_back('"');
  }

  static bool append_places(String* out, uint32_t whole, uint32_t decimals, bool group, uint32_t least_decimals) {
    if (whole > 30) whole = 30;
    if (decimals > 30) decimals = 30;
    const uint32_t shown = group && whole < 4 ? 4 : whole ? whole : 1;
    for (uint32_t i = shown; i > 0; --i) {
      if (!out->push_back(i <= whole ? '0' : '#')) [[unlikely]] return false;
      if (group && i > 1 && i % 3 == 1 && !out->push_back(',')) [[unlikely]] return false;
    }
    if (decimals && !out->push_back('.')) [[unlikely]] return false;
    for (uint32_t i = 0; i < decimals; ++i)
      if (!out->push_back(i < least_decimals ? '0' : '#')) [[unlikely]] return false;
    return true;
  }

  void read_data_style(xml::Reader& in) {
    DataStyle style(allocator_);
    (void)attribute(in, "name", &style.name);
    String sections(allocator_), text(allocator_);
    String& code = style.code;
    const bool elapsed = [&] {
      StringView value;
      return in.attribute_local("truncate-on-overflow", &value) && value.equals("false");
    }();
    bool ok = true, general = false;
    const uint32_t depth = in.depth();
    while (ok && in.next_child(depth)) {
      StringView value;
      const bool is_long = in.attribute_local("style", &value) && value.equals("long");
      if (in.is("number")) {
        uint32_t whole = 0, decimals = 0, least = 0;
        const bool has_whole = attribute_uint(in, "min-integer-digits", &whole), has_decimals = attribute_uint(in, "decimal-places", &decimals);
        if (!attribute_uint(in, "min-decimal-places", &least)) least = decimals;
        if (in.attribute_local("decimal-replacement", &value) && value.empty()) least = 0;
        const bool group = in.attribute_local("grouping", &value) && value.equals("true");
        double factor = 1;
        (void)attribute_number(in, "display-factor", &factor);
        if (!has_decimals && has_whole && whole <= 1 && !group) general = true, ok = code.append("General");
        else ok = append_places(&code, whole, decimals, group, least);
        for (; ok && factor >= 1000 && factor < 1e16; factor /= 1000) ok = code.push_back(',');
      } else if (in.is("scientific-number")) {
        uint32_t whole = 1, decimals = 0, digits = 2;
        (void)attribute_uint(in, "min-integer-digits", &whole);
        (void)attribute_uint(in, "decimal-places", &decimals);
        (void)attribute_uint(in, "min-exponent-digits", &digits);
        const bool plus = !(in.attribute_local("forced-exponent-sign", &value) && value.equals("false"));
        ok = append_places(&code, whole, decimals, false, decimals) && code.append(plus ? "E+" : "E-");
        for (uint32_t i = 0; ok && i < (digits > 5 ? 5 : digits ? digits : 1); ++i) ok = code.push_back('0');
      } else if (in.is("fraction")) {
        uint32_t whole = 0, top = 1, bottom = 1, fixed = 0;
        const bool has_whole = attribute_uint(in, "min-integer-digits", &whole);
        (void)attribute_uint(in, "min-numerator-digits", &top);
        (void)attribute_uint(in, "min-denominator-digits", &bottom);
        if (has_whole) ok = code.append("# ");
        for (uint32_t i = 0; ok && i < (top > 3 ? 3 : top ? top : 1); ++i) ok = code.push_back('?');
        ok = ok && code.push_back('/');
        if (attribute_uint(in, "denominator-value", &fixed) && fixed) ok = ok && code.append_uint(fixed);
        else for (uint32_t i = 0; ok && i < (bottom > 3 ? 3 : bottom ? bottom : 1); ++i) ok = code.push_back('?');
      } else if (in.is("text") || in.is("currency-symbol") || in.is("fill-character")) {
        const bool currency = in.is("currency-symbol"), fill = in.is("fill-character");
        text.clear();
        ok = in.read_text(&text);
        if (fill) ok = ok && (text.empty() || (code.push_back('*') && code.append(text.view())));
        else if (currency && !text.view().equals("$")) ok = ok && (text.empty() || (code.append("[$") && code.append(text.view()) && code.push_back(']')));
        else if (!currency && text.view().equals("%")) ok = ok && code.push_back('%');
        else ok = ok && append_literal(&code, text.view());
      } else if (in.is("text-content")) ok = code.push_back('@');
      else if (in.is("year")) ok = code.append(is_long ? "yyyy" : "yy");
      else if (in.is("month")) {
        const bool textual = in.attribute_local("textual", &value) && value.equals("true");
        ok = code.append(textual ? (is_long ? "mmmm" : "mmm") : is_long ? "mm" : "m");
      } else if (in.is("day")) ok = code.append(is_long ? "dd" : "d");
      else if (in.is("day-of-week")) ok = code.append(is_long ? "dddd" : "ddd");
      else if (in.is("hours")) ok = code.append(elapsed ? (is_long ? "[hh]" : "[h]") : is_long ? "hh" : "h");
      else if (in.is("minutes")) ok = code.append(is_long ? "mm" : "m");
      else if (in.is("seconds")) {
        uint32_t decimals = 0;
        (void)attribute_uint(in, "decimal-places", &decimals);
        ok = code.append(is_long ? "ss" : "s") && (decimals == 0 || code.push_back('.'));
        for (uint32_t i = 0; ok && i < decimals && i < 3; ++i) ok = code.push_back('0');
      } else if (in.is("am-pm")) ok = code.append("AM/PM");
      else if (in.is("text-properties")) {
        if (in.attribute_local("color", &value) && value.equals_ignore_case("#ff0000")) ok = code.append("[Red]");
      } else if (in.is("map")) {   // another style for some numbers: "value()>=0" with its style, which came before this one
        String condition(allocator_), other(allocator_);
        (void)attribute(in, "condition", &condition);
        (void)attribute(in, "apply-style-name", &other);
        StringView test = condition.view();
        if (!test.starts_with("value()")) continue;
        test = test.substr(7);
        if (test.starts_with("!=")) continue;
        const DataStyle* target = nullptr;
        for (const DataStyle& s : data_styles_.view())
          if (s.name.view().equals(other.view())) target = &s;
        if (!target || target->code.size() > 512 || sections.size() > 2048) continue;
        ok = sections.push_back('[') && sections.append(test) && sections.push_back(']') && sections.append(target->code.view()) && sections.push_back(';');
      }
    }
    if (ok && !sections.empty()) {
      // "[>=0]a;b" is what the sections of a code mean without saying so: positive;negative (and positive;negative;zero).
      StringView all = sections.view();
      if (all.starts_with("[>=0]") && all.find(';') == all.size() - 1) all = all.substr(5);
      else if (all.starts_with("[>0]") && all.find(StringView(";[<0]")) != StringView::npos) {
        String plain(allocator_);
        const uint64_t second = all.find(StringView(";[<0]"));
        ok = plain.append(all.substr(4, second - 4)) && plain.push_back(';') && plain.append(all.substr(second + 5));
        sections = util::move(plain);
        all = sections.view();
      }
      String whole(allocator_);
      ok = ok && whole.append(all) && whole.append(code.view());
      code = util::move(whole);
    } else if (general && code.view().equals("General")) {
      code.clear();
    }
    (void)load_.need(ok && data_styles_.push_back(util::move(style)));
  }

  void read_style(xml::Reader& in) {
    StringView family;
    (void)in.attribute_local("family", &family);
    if (family.equals("table-cell")) {
      CellStyle style(allocator_);
      (void)attribute(in, "name", &style.name);
      (void)attribute(in, "parent-style-name", &style.parent);
      (void)attribute(in, "data-style-name", &style.data);
      (void)load_.need(cell_styles_.push_back(util::move(style)));
    } else if (family.equals("table-column")) {
      ColumnStyle style(allocator_);
      (void)attribute(in, "name", &style.name);
      const uint32_t depth = in.depth();
      while (in.next_child(depth)) {
        StringView width;
        if (in.is("table-column-properties") || in.is("properties"))
          if (in.attribute_local("column-width", &width)) style.width = pixels_of(width);
      }
      (void)load_.need(column_styles_.push_back(util::move(style)));
    }
  }

  uint16_t format_of(StringView name) {
    for (uint32_t step = 0; step < 16 && !name.empty(); ++step) {
      CellStyle* style = nullptr;
      for (uint64_t i = cell_styles_.count(); i > 0 && !style; --i)
        if (cell_styles_[i - 1].name.view().equals(name)) style = &cell_styles_[i - 1];
      if (!style) return 0;
      if (style->format >= 0) return static_cast<uint16_t>(style->format);
      if (!style->data.empty()) {
        for (const DataStyle& d : data_styles_.view())
          if (d.name.view().equals(style->data.view())) style->format = book_.add_format(d.code.view());
        return style->format > 0 ? static_cast<uint16_t>(style->format) : 0;
      }
      name = style->parent.view();
    }
    return 0;
  }

  void read_name(xml::Reader& in) {
    String name(allocator_), raw(allocator_), meaning(allocator_);
    (void)attribute(in, "name", &name);
    if (in.is("named-range")) {
      String bracketed(allocator_);
      (void)attribute(in, "cell-range-address", &raw);
      if (raw.empty() || !load_.need(bracketed.push_back('[') && bracketed.append(raw.view()) && bracketed.push_back(']') && append_from_open_formula(&meaning, bracketed.view()))) return;
    } else {
      (void)attribute(in, "expression", &raw);
      if (!load_.need(append_from_open_formula(&meaning, raw.view()))) return;
    }
    (void)load_.need(book_.add_name(name.view(), meaning.view(), in_table_ ? static_cast<int32_t>(book_.sheet_count()) - 1 : -1));
  }

  struct ColumnRun {
    uint32_t end;       // the first column after it
    uint16_t format;
  };

  void read_table(xml::Reader& in) {
    String name(allocator_), style(allocator_);
    (void)attribute(in, "name", &name);
    Sheet* sheet = load_.add_sheet(name.view());
    if (!sheet) return;
    in_table_ = true;
    List<ColumnRun> runs(allocator_);
    uint32_t columns = 0, row = 0;
    const uint32_t depth = in.depth();
    while (load_.ok() && in.next() != xml::Event::Eof) {   // (rows and columns may stand in groups: whatever is in the table counts)
      if (in.event() == xml::Event::End && in.depth() == depth) break;
      if (in.event() != xml::Event::Start) continue;
      if (in.is("table-column")) {
        uint32_t repeat = 1;
        (void)attribute_uint(in, "number-columns-repeated", &repeat);
        if (repeat > kColumns - columns) repeat = kColumns - columns;
        (void)attribute(in, "style-name", &style);
        uint32_t width = 0;
        for (const ColumnStyle& s : column_styles_.view())
          if (s.name.view().equals(style.view())) width = s.width;
        for (uint32_t c = columns; width && repeat <= 256 && c < columns + repeat; ++c) (void)load_.need(sheet->set_column_width(c, width));
        (void)attribute(in, "default-cell-style-name", &style);
        columns += repeat;
        (void)load_.need(runs.push_back({columns, format_of(style.view())}));
      } else if (in.is("table-row")) {
        uint32_t repeat = 1;
        (void)attribute_uint(in, "number-rows-repeated", &repeat);
        if (repeat == 0) repeat = 1;
        read_row(in, *sheet, row, repeat, runs);
        row = repeat < kRows - row ? row + repeat : kRows;
      } else if (in.is("shapes") || in.is("forms")) {   // (the second one stands in every file of some programs, mostly empty)
        if (in.is("shapes")) load_.extras();
        in.skip_element();
      } else if (in.is("named-range") || in.is("named-expression")) read_name(in);
    }
    in_table_ = false;
  }

  void read_row(xml::Reader& in, Sheet& sheet, uint32_t row, uint32_t rows, const List<ColumnRun>& runs) {
    String row_style(allocator_), style(allocator_), value(allocator_), text(allocator_), formula(allocator_), raw(allocator_);
    (void)attribute(in, "default-cell-style-name", &row_style);
    uint32_t column = 0;
    uint64_t run = 0;
    const uint32_t depth = in.depth();
    while (load_.ok() && in.next_child(depth)) {
      if (!in.is("table-cell") && !in.is("covered-table-cell")) continue;
      uint32_t repeat = 1;
      (void)attribute_uint(in, "number-columns-repeated", &repeat);
      if (repeat == 0) repeat = 1;
      CellContent content;
      while (run < runs.count() && runs[run].end <= column) ++run;
      if (attribute(in, "style-name", &style)) content.format = format_of(style.view());
      else if (!row_style.empty()) content.format = format_of(row_style.view());
      else if (run < runs.count()) content.format = runs[run].format;

      formula.clear();
      uint32_t across = 1, down = 1;
      if (attribute(in, "formula", &raw) && !load_.need(append_from_open_formula(&formula, raw.view()))) return;
      content.array = attribute_uint(in, "number-matrix-columns-spanned", &across) | attribute_uint(in, "number-matrix-rows-spanned", &down);
      if (content.array && across > 0 && down > 0 && column < kColumns && row < kRows && across <= kColumns - column && down <= kRows - row) content.range = {column, row, column + across - 1, row + down - 1};
      content.formula = formula.view();

      StringView type;
      if (!in.attribute_local("value-type", &type)) type = StringView();
      StringView calc;   // (LibreOffice marks errors with a type of its own)
      const bool error = in.attribute("calcext:value-type", &calc) && calc.equals("error");
      bool has_text = false;
      if (type.equals("float") || type.equals("percentage") || type.equals("currency")) {
        if (attribute_number(in, "value", &content.number)) content.kind = ValueKind::Number;
      } else if (type.equals("date")) {
        if (attribute(in, "date-value", &value) && parse_iso_date(value.view(), &content.number)) content.kind = ValueKind::Number;
        if (content.format == 0) content.format = book_.add_format("yyyy-mm-dd");
      } else if (type.equals("time")) {
        if (attribute(in, "time-value", &value) && parse_duration(value.view(), &content.number)) content.kind = ValueKind::Number;
        if (content.format == 0) content.format = book_.add_format("h:mm:ss");
      } else if (type.equals("boolean")) {
        StringView truth;
        content.kind = ValueKind::Boolean;
        content.number = in.attribute_local("boolean-value", &truth) && truth.equals("true");
      } else if (type.equals("string")) {
        text.clear();
        has_text = attribute(in, "string-value", &text);
        content.kind = ValueKind::Text;
      }
      // The paragraphs: the text of a text cell that says it nowhere else.
      if (content.kind == ValueKind::Text && !has_text) {
        text.clear();
        if (!read_paragraphs(in, &text)) return;
      } else {
        in.skip_element();
      }
      if (content.kind == ValueKind::Text) {
        content.text = text.view();
        ErrorKind e;
        if ((error || !content.formula.empty()) && error_from_text(text.view(), &e)) {
          content.kind = ValueKind::Error;
          content.error = e;
        } else if (error) {   // "Err:508"
          content.kind = ValueKind::Error;
          content.error = ErrorKind::Value;
        } else if (text.empty() && content.formula.empty()) {
          content.kind = ValueKind::Empty;
        }
      }
      if (error_from_text(content.formula, &content.error)) {   // how an error that is typed in is written
        content.kind = ValueKind::Error;
        content.formula = StringView();
      }
      if (content.kind == ValueKind::Empty && content.formula.empty()) {
        // An empty cell keeps its format where it was given one; the long runs that fill up a row or a sheet do not count.
        if (content.format != 0 && repeat <= 64 && rows <= 64)
          for (uint32_t r = 0; r < rows; ++r)
            for (uint32_t c = 0; c < repeat; ++c) (void)load_.put(sheet, column + c, row + r, content);
      } else {
        for (uint32_t r = 0; load_.ok() && r < rows && (r == 0 || row + r < kRows); ++r)
          for (uint32_t c = 0; load_.ok() && c < repeat && (c == 0 || column + c < kColumns); ++c) {
            if (!content.formula.empty() && (r || c)) {
              if (!load_.need(append_moved(formula, c, r, &raw))) return;
              CellContent moved = content;
              moved.formula = raw.view();
              (void)load_.put(sheet, column + c, row + r, moved);
            } else {
              (void)load_.put(sheet, column + c, row + r, content);
            }
          }
      }
      column = repeat < kColumns - column ? column + repeat : kColumns;
    }
  }
  static bool append_moved(const String& formula, uint32_t columns, uint32_t rows, String* out) {
    return Sheet::shift_references(formula.view(), static_cast<int32_t>(columns), static_cast<int32_t>(rows), out);
  }

  // The text of the cell's paragraphs, a line each, up to the cell's end.
  bool read_paragraphs(xml::Reader& in, String* out) {
    const uint32_t depth = in.depth();
    bool first = true, blank = true;   // (blanks run together, and those at a paragraph's start do not count)
    uint32_t paragraph = 0;
    while (in.next() != xml::Event::Eof) {
      if (in.event() == xml::Event::End) {
        if (in.depth() == depth) return true;
        if (in.depth() == paragraph) paragraph = 0;
        continue;
      }
      if (in.event() == xml::Event::Start) {
        bool ok = true;
        if (in.is("annotation") || in.is("frame")) {
          load_.extras();
          in.skip_element();
        } else if (paragraph == 0 && in.is("p")) {
          if (!first) ok = out->push_back('\n');
          first = false;
          blank = true;
          paragraph = in.depth();
        } else if (in.is("s")) {
          uint32_t count = 1;
          (void)attribute_uint(in, "c", &count);
          for (uint32_t i = 0; ok && i < count && i < 32768; ++i) ok = out->push_back(' ');
          blank = false;
        } else if (in.is("tab")) ok = out->push_back('\t');
        else if (in.is("line-break")) ok = out->push_back('\n');
        if (!load_.need(ok)) return false;
        continue;
      }
      if (paragraph == 0) continue;
      String raw(allocator_);
      if (!load_.need(in.append_text(&raw))) return false;
      for (const char c : raw.view()) {
        const bool space = c == ' ' || c == '\n' || c == '\r' || c == '\t';
        if (space && blank) continue;
        blank = space;
        if (!load_.need(out->push_back(space ? ' ' : c))) return false;
      }
    }
    return true;
  }

  allocators::IAllocator& allocator_;
  Loader load_;
  Workbook& book_;
  List<DataStyle> data_styles_;
  List<CellStyle> cell_styles_;
  List<ColumnStyle> column_styles_;
  String active_;
  bool found_ = false, in_table_ = false;
};

// --- Writing

constexpr const char* kNamespaces =
    " xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\" xmlns:style=\"urn:oasis:names:tc:opendocument:xmlns:style:1.0\" xmlns:text=\"urn:oasis:names:tc:opendocument:xmlns:text:1.0\""
    " xmlns:table=\"urn:oasis:names:tc:opendocument:xmlns:table:1.0\" xmlns:fo=\"urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0\""
    " xmlns:number=\"urn:oasis:names:tc:opendocument:xmlns:datastyle:1.0\" xmlns:of=\"urn:oasis:names:tc:opendocument:xmlns:of:1.2\" xmlns:config=\"urn:oasis:names:tc:opendocument:xmlns:config:1.0\""
    " xmlns:calcext=\"urn:org:documentfoundation:names:experimental:calc:xmlns:calcext:1.0\" office:version=\"1.2\"";

// One section of a number format as a data style's children. `kind` is what the whole format is for.
void write_section(TextOut& x, StringView code, FormatKind kind, String* literal) {
  literal->clear();
  auto flush = [&] {
    if (!literal->empty()) (x << "<number:text>").escaped(literal->view(), false) << "</number:text>";
    literal->clear();
  };
  auto keep = [&](StringView text) {
    if (!literal->append(text)) [[unlikely]] x.fail();
  };
  const bool dates = is_date_kind(kind);
  bool after_hour = false, number_done = false;
  uint64_t at = 0;
  while (at < code.size()) {
    const char c = code[at];
    const char low = static_cast<char>(c | 0x20);
    if (c == '"') {
      const uint64_t close = code.find('"', at + 1);
      const uint64_t end = close == StringView::npos ? code.size() : close;
      keep(code.substr(at + 1, end - at - 1));
      at = end < code.size() ? end + 1 : end;
    } else if (c == '\\' || c == '_' || c == '*') {
      uint64_t end = at + 1 < code.size() ? at + 2 : at + 1;
      while (end < code.size() && (static_cast<uint8_t>(code[end]) & 0xC0) == 0x80) ++end;
      if (c == '\\') keep(code.substr(at + 1, end - at - 1));
      else if (c == '_') keep(" ");
      at = end;
    } else if (c == '[') {
      const uint64_t close = code.find(']', at);
      const StringView inside = close == StringView::npos ? StringView() : code.substr(at + 1, close - at - 1);
      at = close == StringView::npos ? code.size() : close + 1;
      if (inside.starts_with('$')) {
        const uint64_t dash = inside.find('-');
        const StringView sign = inside.substr(1, (dash == StringView::npos ? inside.size() : dash) - 1);
        if (sign.empty()) continue;
        if (dates) keep(sign);
        else {
          flush();
          (x << "<number:currency-symbol>").escaped(sign, false) << "</number:currency-symbol>";
        }
      } else if (!inside.empty() && dates) {
        const char unit = static_cast<char>(inside[0] | 0x20);
        const StringView style = inside.size() > 1 ? " number:style=\"long\"/>" : "/>";
        if (unit != 'h' && unit != 'm' && unit != 's') continue;
        flush();
        x << (unit == 'h' ? "<number:hours" : unit == 'm' ? "<number:minutes" : "<number:seconds") << style;
        after_hour = unit == 'h';
      }
    } else if (dates && (low == 'y' || low == 'm' || low == 'd' || low == 'h' || low == 's' || low == 'e')) {
      uint64_t run = 1;
      while (at + run < code.size() && (code[at + run] | 0x20) == low) ++run;
      flush();
      const char* longer = run >= 2 ? " number:style=\"long\"/>" : "/>";
      uint64_t next = at + run;
      if (low == 'y' || low == 'e') x << (run > 2 || low == 'e' ? "<number:year number:style=\"long\"/>" : "<number:year/>");
      else if (low == 'd') x << (run > 2 ? "<number:day-of-week" : "<number:day") << (run > 2 ? (run > 3 ? longer : "/>") : longer);
      else if (low == 'h') x << "<number:hours" << longer;
      else if (low == 's') {
        uint32_t decimals = 0;
        if (next < code.size() && code[next] == '.')
          while (next + 1 + decimals < code.size() && code[next + 1 + decimals] == '0') ++decimals;
        if (decimals) next += 1 + decimals, (x << "<number:seconds number:decimal-places=\"").uint(decimals) << "\"" << longer;
        else x << "<number:seconds" << longer;
      } else {
        uint64_t look = next;
        while (look < code.size() && !is_letter(code[look]) && code[look] != ';') ++look;
        const bool minutes = run <= 2 && (after_hour || (look < code.size() && (code[look] | 0x20) == 's'));
        if (minutes) x << "<number:minutes" << longer;
        else x << "<number:month" << (run > 2 ? " number:textual=\"true\"" : "") << (run > 2 ? (run > 3 ? longer : "/>") : longer);
      }
      after_hour = low == 'h';
      at = next;
    } else if (dates && (code.substr(at).starts_with("AM/PM") || code.substr(at).starts_with("am/pm") || code.substr(at).starts_with("A/P"))) {
      flush();
      x << "<number:am-pm/>";
      at += code[at + 1] == '/' ? 3 : 5;
    } else if (!dates && code.substr(at).size() >= 7 && code.substr(at, 7).equals_ignore_case("General")) {
      flush();
      x << "<number:number number:min-integer-digits=\"1\"/>";
      at += 7;
    } else if (c == '@') {
      flush();
      x << "<number:text-content/>";
      ++at;
    } else if (!dates && !number_done && (c == '0' || c == '#' || c == '?' || (c == '.' && at + 1 < code.size() && (code[at + 1] == '0' || code[at + 1] == '#')))) {
      // The places: up to where they end, with what is inside them (commas, the point, an exponent or a fraction).
      uint32_t whole = 0, decimals = 0, least = 0, exponent = 0, bottom = 0, fixed = 0, top = 0, scale = 0;
      bool group = false, point = false, fraction = false, plus = true, had_whole = false;
      while (at < code.size()) {
        const char d = code[at];
        const bool place = d == '0' || d == '#' || d == '?';
        if (place && fraction) ++bottom;
        else if (place) {
          if (scale) group = true, scale = 0;
          if (point) ++decimals, least = d == '0' ? decimals : least;
          else whole += d == '0', ++top;
        } else if (fraction && is_digit(d)) fixed = fixed < 100000 ? fixed * 10 + static_cast<uint32_t>(d - '0') : fixed;
        else if (d == ',' && !point) ++scale;
        else if (d == ',') ++scale;
        else if (d == '.' && !point) point = true;
        else if (d == '/' && !point && at + 1 < code.size() && (code[at + 1] == '?' || code[at + 1] == '#' || is_digit(code[at + 1]))) fraction = true;
        else if (d == ' ' && !point && code.find('/', at) != StringView::npos && at + 1 < code.size() && (code[at + 1] == '?' || code[at + 1] == '#')) had_whole = true, top = 0;
        else if ((d == 'E' || d == 'e') && at + 1 < code.size() && (code[at + 1] == '+' || code[at + 1] == '-')) {
          plus = code[at + 1] == '+';
          at += 2;
          while (at < code.size() && (code[at] == '0' || code[at] == '#')) ++exponent, ++at;
          break;
        } else break;
        ++at;
      }
      flush();
      number_done = true;
      if (fraction) {
        x << "<number:fraction";
        if (had_whole) x << " number:min-integer-digits=\"0\"";
        (x << " number:min-numerator-digits=\"").uint(top ? top : 1) << "\"";
        if (fixed) (x << " number:denominator-value=\"").uint(fixed) << "\"/>";
        else (x << " number:min-denominator-digits=\"").uint(bottom ? bottom : 1) << "\"/>";
      } else {
        ((x << (exponent ? "<number:scientific-number" : "<number:number") << " number:decimal-places=\"").uint(decimals) << "\" number:min-integer-digits=\"").uint(whole) << "\"";
        if (least != decimals) (x << " number:min-decimal-places=\"").uint(least) << "\"" << (least == 0 ? " number:decimal-replacement=\"\"" : "");
        if (group) x << " number:grouping=\"true\"";
        if (exponent) (x << " number:min-exponent-digits=\"").uint(exponent) << (plus ? "\"" : "\" number:forced-exponent-sign=\"false\"");
        if (scale && !exponent) {
          x << " number:display-factor=\"1";
          for (; scale > 0; --scale) x << "000";
          x << "\"";
        }
        x << "/>";
      }
    } else {
      keep(code.substr(at, 1));
      ++at;
    }
  }
  flush();
}

// The sections of a format as data styles: the last one carries the name cells use, and maps to the others.
void write_format(TextOut& x, uint32_t index, StringView code, String* scratch) {
  const FormatKind kind = format_kind(code);
  const bool currency = kind == FormatKind::Number && (code.contains("[$") || code.contains('$'));
  const char* element = kind == FormatKind::Percent ? "percentage-style" : kind == FormatKind::Date || kind == FormatKind::DateTime ? "date-style" : is_date_kind(kind) ? "time-style" : kind == FormatKind::Text ? "text-style" : currency && code.contains("[$") ? "currency-style" : "number-style";
  StringView sections[4];
  uint32_t count = 0;
  uint64_t start = 0;
  bool quoted = false;
  for (uint64_t i = 0; i <= code.size() && count < 4; ++i) {
    if (i < code.size() && code[i] == '"') quoted = !quoted;
    else if (i < code.size() && code[i] == '\\') ++i;
    if (i < code.size() && (quoted || code[i] != ';')) continue;
    sections[count++] = code.substr(start, (i < code.size() ? i : code.size()) - start);
    start = i + 1;
  }
  if (count > 3) count = 3;   // (the text section: text shows as it is)
  String conditions[3] = {String(x.string().allocator()), String(x.string().allocator()), String(x.string().allocator())};
  bool own = false;
  for (uint32_t i = 0; i < count; ++i) {
    for (uint64_t open = sections[i].find('['); open != StringView::npos; open = sections[i].find('[', open + 1)) {
      const uint64_t close = sections[i].find(']', open);
      if (close == StringView::npos || open + 1 >= close) break;
      const char first = sections[i][open + 1];
      if (first != '<' && first != '>' && first != '=') continue;
      if (!conditions[i].assign(sections[i].substr(open + 1, close - open - 1))) [[unlikely]] x.fail();
      own = true;
    }
  }
  if (!own && count == 2) (void)conditions[0].assign(">=0");
  if (!own && count == 3) (void)conditions[0].assign(">0"), (void)conditions[1].assign("<0");
  for (uint32_t i = 0; i < count; ++i) {
    const bool last = i + 1 == count;
    ((x << "<number:" << element << " style:name=\"N").uint(index));
    if (!last) (x << "P").uint(i) << "\" style:volatile=\"true\"";
    else x << "\"";
    if (kind == FormatKind::Duration) x << " number:truncate-on-overflow=\"false\"";
    x << ">";
    if (sections[i].contains("[Red]") || sections[i].contains("[RED]") || sections[i].contains("[red]")) x << "<style:text-properties fo:color=\"#ff0000\"/>";
    // A section that only negative numbers reach says itself how they look; one that takes them along with others needs the minus sign, which
    // consumers put there.
    write_section(x, sections[i], kind, scratch);
    for (uint32_t k = 0; last && k + 1 < count; ++k)
      if (!conditions[k].empty()) (((x << "<style:map style:condition=\"value()").escaped(conditions[k].view()) << "\" style:apply-style-name=\"N").uint(index) << "P").uint(k) << "\"/>";
    x << "</number:" << element << ">";
  }
}

void write_automatic_styles(TextOut& x, Workbook& book, String* scratch) {
  x << "<office:automatic-styles>";
  for (uint32_t i = 1; i < book.format_count(); ++i) {
    write_format(x, i, book.format(static_cast<uint16_t>(i)), scratch);
    ((x << "<style:style style:name=\"ce").uint(i) << "\" style:family=\"table-cell\" style:parent-style-name=\"Default\" style:data-style-name=\"N").uint(i) << "\"/>";
  }
  bool written[4001] = {};
  for (uint32_t s = 0; s < book.sheet_count(); ++s)
    for (uint32_t c = 0; c < book.sheet(s).width_count(); ++c) {
      const uint32_t width = book.sheet(s).column_width(c);
      if (width == 0 || width > 4000 || written[width]) continue;
      written[width] = true;
      ((x << "<style:style style:name=\"co").uint(width) << "\" style:family=\"table-column\"><style:table-column-properties style:column-width=\"").number(width / 96.0) << "in\"/></style:style>";
    }
  x << "</office:automatic-styles>";
}

void write_text(TextOut& x, StringView text) {
  // A paragraph for each line; blanks that would run together and tabs are elements of their own.
  x << "<text:p>";
  uint64_t from = 0;
  bool blank = true;
  for (uint64_t i = 0; i <= text.size(); ++i) {
    const char c = i < text.size() ? text[i] : '\0';
    const bool extra = i == text.size() || c == '\n' || c == '\t' || c == '\r' || (c == ' ' && (blank || i + 1 == text.size() || text[i + 1] == '\n'));
    blank = c == ' ' || c == '\n';
    if (!extra) continue;
    x.escaped(text.substr(from, i - from), false);
    from = i + 1;
    if (i < text.size() && c != '\r') x << (c == '\n' ? "</text:p><text:p>" : c == '\t' ? "<text:tab/>" : "<text:s/>");
  }
  x << "</text:p>";
}

[[nodiscard]] bool write_body(TextOut& x, Workbook& book, String* scratch) {
  allocators::IAllocator& allocator = scratch->allocator();
  String formula(allocator), shown(allocator);
  WrittenArrays arrays(allocator);
  x << "<office:body><office:spreadsheet>";
  for (uint32_t i = 0; i < book.sheet_count(); ++i) {
    Sheet& sheet = book.sheet(i);
    arrays.clear();
    (x << "<table:table table:name=\"").escaped(book.sheet_name(i)) << "\">";
    uint32_t columns = 0, rows = 0;
    sheet.used_extent(&columns, &rows);
    const uint32_t listed = sheet.width_count() > columns ? sheet.width_count() : columns ? columns : 1;
    for (uint32_t c = 0; c < listed;) {
      uint32_t end = c + 1;
      while (end < listed && sheet.column_width(end) == sheet.column_width(c)) ++end;
      x << "<table:table-column";
      if (sheet.column_width(c)) (x << " table:style-name=\"co").uint(sheet.column_width(c)) << "\"";
      if (end - c > 1) (x << " table:number-columns-repeated=\"").uint(end - c) << "\"";
      x << "/>";
      c = end;
    }
    uint32_t next_row = 0, next_column = 0;
    bool open = false;
    for (uint32_t c = 0, r = 0; sheet.next_cell(&c, &r); ++c) {
      if (r >= next_row) {   // (next_row: the one after the row that is open)
        if (open) x << "</table:table-row>";
        if (r > next_row) (x << "<table:table-row table:number-rows-repeated=\"").uint(r - next_row) << "\"><table:table-cell/></table:table-row>";
        x << "<table:table-row>";
        open = true;
        next_row = r + 1;
        next_column = 0;
      }
      if (c > next_column) (x << "<table:table-cell table:number-columns-repeated=\"").uint(c - next_column) << "\"/>";
      next_column = c + 1;
      CellContent cell;
      if (!cell_for_file(sheet, c, r, scratch, &cell)) [[unlikely]] return false;
      x << "<table:table-cell";
      if (cell.format) (x << " table:style-name=\"ce").uint(cell.format) << "\"";
      if (!cell.formula.empty()) {
        formula.clear();
        if (cell.array && !arrays.add(cell.range)) [[unlikely]] return false;
        if (!append_open_formula(&formula, cell.formula)) [[unlikely]] return false;
        (x << " table:formula=\"of:=").escaped(formula.view()) << "\"";
        if (cell.array) ((x << " table:number-matrix-columns-spanned=\"").uint(cell.range.c1 - c + 1) << "\" table:number-matrix-rows-spanned=\"").uint(cell.range.r1 - r + 1) << "\"";
      }
      const FormatKind kind = format_kind(book.format(cell.format));
      shown.clear();
      if (cell.kind == ValueKind::Number) {
        if (!append_formatted(&shown, book.format(cell.format), cell.number)) [[unlikely]] return false;
        String when(allocator);
        if ((kind == FormatKind::Date || kind == FormatKind::DateTime) && append_iso_date(&when, cell.number)) {
          x << " office:value-type=\"date\" office:date-value=\"" << when.view() << "\">";
        } else if ((kind == FormatKind::Time || kind == FormatKind::Duration) && (when.clear(), append_duration(&when, cell.number))) {
          x << " office:value-type=\"time\" office:time-value=\"" << when.view() << "\">";
        } else {
          (x << (kind == FormatKind::Percent ? " office:value-type=\"percentage\" office:value=\"" : " office:value-type=\"float\" office:value=\"")).number(cell.number) << "\">";
        }
      } else if (cell.kind == ValueKind::Boolean) {
        x << " office:value-type=\"boolean\" office:boolean-value=\"" << (cell.number != 0 ? "true\">" : "false\">");
        if (!shown.assign(cell.number != 0 ? "TRUE" : "FALSE")) [[unlikely]] return false;
      } else if (cell.kind == ValueKind::Error) {
        // (an error that is no formula's result is written as the formula that gives it)
        if (cell.formula.empty() && !(cell.array && arrays.has(cell.range))) x << " table:formula=\"of:=" << Sheet::error_text(cell.error) << "\"";
        x << " office:value-type=\"string\" office:string-value=\"\" calcext:value-type=\"error\">";
        if (!shown.assign(Sheet::error_text(cell.error))) [[unlikely]] return false;
      } else {
        x << " office:value-type=\"string\">";
      }
      write_text(x, cell.kind == ValueKind::Text ? cell.text : shown.view());
      x << "</table:table-cell>";
    }
    if (open) x << "</table:table-row>";
    else x << "<table:table-row><table:table-cell/></table:table-row>";
    x << "</table:table>";
  }
  x << "</office:spreadsheet></office:body>";
  return true;
}

void write_settings(TextOut& x, Workbook& book) {
  x << "<office:settings><config:config-item-set config:name=\"ooo:view-settings\"><config:config-item-map-indexed config:name=\"Views\"><config:config-item-map-entry>"
    << "<config:config-item config:name=\"ActiveTable\" config:type=\"string\">";
  x.escaped(book.sheet_name(book.active()), false) << "</config:config-item></config:config-item-map-entry></config:config-item-map-indexed></config:config-item-set></office:settings>";
}

constexpr const char* kXmlHead = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
constexpr const char* kDefaultStyle = "<office:styles><style:style style:name=\"Default\" style:family=\"table-cell\"/></office:styles>";

}  // namespace

bool looks_like_ods(ConstByteView data) {
  const StringView bytes(data);
  if (!bytes.starts_with(StringView("PK\x03\x04", 4))) return false;
  const StringView head = bytes.first(bytes.size() < 4096 ? bytes.size() : 4096);
  return head.contains(kMime) || head.contains("application/vnd.sun.xml.calc");
}

bool looks_like_fods(ConstByteView data) {
  const StringView head = StringView(data).first(data.size() < 8192 ? data.size() : 8192);
  return head.contains("<office:document") && head.contains("opendocument.spreadsheet");
}

Status read_ods(ConstByteView data, Workbook* book, FileReport* report) {
  allocators::IAllocator& allocator = book->allocator();
  media::MemoryZipSource source(data);
  media::ZipReader zip(allocator, source);
  if (!zip.open()) return Status::InvalidData;
  ByteBuffer part(allocator);
  // An encrypted document says so in its manifest; its parts are noise.
  if (read_part(zip, "META-INF/manifest.xml", &part) && StringView(part.view()).contains("encryption-data")) return Status::Protected;
  OdsReader reader(book, report);
  for (const media::ZipEntry& entry : zip.entries())
    if (entry.name.view().starts_with("Object ") || entry.name.view().starts_with("Pictures/") || entry.name.view().starts_with("Basic/")) reader.loader().extras();
  if (read_part(zip, "styles.xml", &part)) reader.read(part.view());
  if (read_part(zip, "settings.xml", &part)) reader.read(part.view());
  if (!read_part(zip, "content.xml", &part)) return Status::InvalidData;
  reader.read(part.view());
  return reader.finish();
}

Status read_fods(ConstByteView data, Workbook* book, FileReport* report) {
  OdsReader reader(book, report);
  reader.read(data);
  return reader.finish();
}

Status write_ods(Workbook& book, bool is_template, ByteBuffer* out) {
  allocators::IAllocator& allocator = book.allocator();
  media::ZipWriter zip(allocator, out);
  String text(allocator), scratch(allocator);
  const StringView mime = is_template ? kTemplateMime : kMime;
  TextOut x(&text);
  if (!zip.add("mimetype", mime.bytes(), true)) [[unlikely]] return Status::OutOfMemory;
  x << kXmlHead << "<office:document-content" << kNamespaces << ">";
  write_automatic_styles(x, book, &scratch);
  if (!write_body(x, book, &scratch)) [[unlikely]] return Status::OutOfMemory;
  x << "</office:document-content>";
  if (!x.ok() || !zip.add("content.xml", text.view().bytes())) [[unlikely]] return Status::OutOfMemory;
  text.clear();
  x << kXmlHead << "<office:document-styles" << kNamespaces << ">" << kDefaultStyle << "</office:document-styles>";
  if (!x.ok() || !zip.add("styles.xml", text.view().bytes())) [[unlikely]] return Status::OutOfMemory;
  text.clear();
  x << kXmlHead << "<office:document-settings" << kNamespaces << ">";
  write_settings(x, book);
  x << "</office:document-settings>";
  if (!x.ok() || !zip.add("settings.xml", text.view().bytes())) [[unlikely]] return Status::OutOfMemory;
  text.clear();
  x << kXmlHead << "<manifest:manifest xmlns:manifest=\"urn:oasis:names:tc:opendocument:xmlns:manifest:1.0\" manifest:version=\"1.2\"><manifest:file-entry manifest:full-path=\"/\" manifest:version=\"1.2\" manifest:media-type=\"" << mime
    << "\"/><manifest:file-entry manifest:full-path=\"content.xml\" manifest:media-type=\"text/xml\"/><manifest:file-entry manifest:full-path=\"styles.xml\" manifest:media-type=\"text/xml\"/>"
    << "<manifest:file-entry manifest:full-path=\"settings.xml\" manifest:media-type=\"text/xml\"/></manifest:manifest>";
  if (!x.ok() || !zip.add("META-INF/manifest.xml", text.view().bytes()) || !zip.finish()) [[unlikely]] return Status::OutOfMemory;
  return Status::Ok;
}

Status write_fods(Workbook& book, String* out) {
  out->clear();
  String scratch(book.allocator());
  TextOut x(out);
  x << kXmlHead << "<office:document" << kNamespaces << " office:mimetype=\"" << kMime << "\">";
  write_settings(x, book);
  x << kDefaultStyle;
  write_automatic_styles(x, book, &scratch);
  if (!write_body(x, book, &scratch)) [[unlikely]] return Status::OutOfMemory;
  x << "</office:document>\n";
  return x.ok() ? Status::Ok : Status::OutOfMemory;
}

}  // namespace spreadsheet
