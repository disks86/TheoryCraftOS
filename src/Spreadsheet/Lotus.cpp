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

#include "Spreadsheet/Lotus.hpp"

#include "Spreadsheet/Formula.hpp"
#include "Spreadsheet/NumberFormat.hpp"
#include "Utility/ByteStream.hpp"

namespace spreadsheet {

namespace {

enum RecordId : uint16_t { kBof = 0x00, kEof = 0x01, kExtent = 0x06, kWidth = 0x08, kBlank = 0x0C, kInteger = 0x0D, kNumber = 0x0E, kLabel = 0x0F, kFormula = 0x10, kResultText = 0x33, kPassword = 0x4B, kWorksBof = 0xFF };
constexpr uint32_t kLotusColumns = 256, kLotusRows = 8192;

struct Function {
  uint8_t code;
  int8_t arguments;    // -1: their number follows the code
  const char* name;    // here
  bool writes;         // does the name stand for this code when a file is written?
};
// 1-2-3's averages and deviations are those of a whole population, its COUNT counts everything that is not empty, and its INT cuts the fraction off.
constexpr Function kFunctions[] = {
    {0x21, 1, "ABS", true}, {0x22, 1, "TRUNC", true}, {0x23, 1, "SQRT", true}, {0x24, 1, "LOG10", true}, {0x25, 1, "LN", true}, {0x26, 0, "PI", true}, {0x27, 1, "SIN", true}, {0x28, 1, "COS", true},
    {0x29, 1, "TAN", true}, {0x2A, 2, "ATAN2", true}, {0x2B, 1, "ATAN", true}, {0x2C, 1, "ASIN", true}, {0x2D, 1, "ACOS", true}, {0x2E, 1, "EXP", true}, {0x31, 1, "ISNA", true}, {0x32, 1, "ISERR", true},
    {0x33, 0, "FALSE", true}, {0x34, 0, "TRUE", true}, {0x35, 0, "RAND", true}, {0x36, 3, "DATE", false}, {0x37, 0, "NOW", true}, {0x3B, 3, "IF", true}, {0x3C, 1, "DAY", true}, {0x3D, 1, "MONTH", true},
    {0x3F, 2, "ROUND", true}, {0x40, 3, "TIME", true}, {0x41, 1, "HOUR", true}, {0x42, 1, "MINUTE", true}, {0x43, 1, "SECOND", true}, {0x44, 1, "ISNUMBER", true}, {0x45, 1, "ISTEXT", true}, {0x46, 1, "LEN", true},
    {0x47, 1, "VALUE", true}, {0x4A, 1, "CHAR", false}, {0x4B, 1, "CODE", false}, {0x4D, 1, "DATEVALUE", true}, {0x4E, 1, "TIMEVALUE", true}, {0x50, -1, "SUM", true}, {0x51, -1, "AVERAGE", true}, {0x52, -1, "COUNTA", true},
    {0x53, -1, "MIN", true}, {0x54, -1, "MAX", true}, {0x56, 2, "NPV", true}, {0x57, -1, "VARP", true}, {0x58, -1, "STDEVP", true}, {0x63, 1, "COLUMNS", true}, {0x64, 1, "ROWS", true}, {0x65, 2, "REPT", true},
    {0x66, 1, "UPPER", true}, {0x67, 1, "LOWER", true}, {0x68, 2, "LEFT", true}, {0x69, 2, "RIGHT", true}, {0x6B, 1, "PROPER", true}, {0x6D, 1, "TRIM", true}, {0x6E, 1, "CLEAN", true}, {0x71, 2, "EXACT", true},
    {0x77, 3, "SLN", true}, {0x78, 4, "SYD", true}, {0x79, 4, "DDB", true},
};

const char* format_code(uint32_t byte) {
  static constexpr const char* kFixed[16] = {"0", "0.0", "0.00", "0.000", "0.0000", "0.00000", "0.000000", "0.0000000", "0.00000000", "0.000000000", "0.0000000000", "0.00000000000", "0.000000000000", "0.0000000000000", "0.00000000000000", "0.000000000000000"};
  static constexpr const char* kPercent[16] = {"0%", "0.0%", "0.00%", "0.000%", "0.0000%", "0.00000%", "0.000000%", "0.0000000%", "0.00000000%", "0.000000000%", "0.0000000000%", "0.00000000000%", "0.000000000000%", "0.0000000000000%", "0.00000000000000%", "0.000000000000000%"};
  static constexpr const char* kSpecial[16] = {"", "", "dd-mmm-yy", "dd-mmm", "mmm-yy", "", "", "h:mm:ss AM/PM", "h:mm AM/PM", "mm/dd/yy", "mm/dd", "hh:mm:ss", "hh:mm", "", "", ""};
  const uint32_t places = byte & 15;
  switch ((byte >> 4) & 7) {
    case 0: return kFixed[places];
    case 1: return places == 0 ? "0E+00" : places == 1 ? "0.0E+00" : "0.00E+00";
    case 2: return places == 0 ? "$#,##0_);($#,##0)" : "$#,##0.00_);($#,##0.00)";
    case 3: return kPercent[places];
    case 4: return places == 0 ? "#,##0_);(#,##0)" : "#,##0.00_);(#,##0.00)";
    case 7: return kSpecial[places];
    default: return "";
  }
}

// The nearest format 1-2-3 has.
uint32_t format_byte(StringView code) {
  constexpr uint32_t kProtected = 0x80, kGeneral = 0x71;
  if (code.empty()) return kProtected | kGeneral;
  for (uint32_t b = 0; b < 0x80; ++b)
    if (code.equals(format_code(b))) return kProtected | b;
  const FormatKind kind = format_kind(code);
  const bool seconds = code.contains("ss") || code.contains(":s"), half = code.contains("AM/PM") || code.contains("am/pm");
  if (kind == FormatKind::Date || kind == FormatKind::DateTime) return kProtected | 0x72;
  if (kind == FormatKind::Time || kind == FormatKind::Duration) return kProtected | (half ? (seconds ? 0x77 : 0x78) : seconds ? 0x7B : 0x7C);
  if (kind == FormatKind::Text) return kProtected | kGeneral;
  const StringView positive = code.first(code.find(';') == StringView::npos ? code.size() : code.find(';'));
  const uint64_t point = positive.find('.');
  uint32_t places = 0;
  for (uint64_t i = point == StringView::npos ? positive.size() : point + 1; i < positive.size() && (positive[i] == '0' || positive[i] == '#' || positive[i] == '?'); ++i) ++places;
  places = places < 15 ? places : 15;
  if (kind == FormatKind::Percent) return kProtected | 0x30 | places;
  if (positive.contains("E+") || positive.contains("E-")) return kProtected | 0x10 | places;
  if (positive.contains('$')) return kProtected | 0x20 | places;
  if (positive.contains(',')) return kProtected | 0x40 | places;
  if (positive.contains('/') || !positive.contains('0')) return kProtected | kGeneral;
  return kProtected | places;
}

class LotusReader {
 public:
  LotusReader(ConstByteView data, Workbook* book, FileReport* report) : allocator_(book->allocator()), in_(data), load_(*book, report), book_(*book) {}

  Status read() {
    Sheet* sheet = load_.add_sheet("Sheet1");
    String text(allocator_), formula(allocator_);
    CellContent waiting;   // a formula whose text result may come in the next record
    uint32_t wait_column = 0, wait_row = 0;
    bool waits = false;
    while (sheet && load_.ok() && in_.remaining() >= 4) {
      const uint32_t id = in_.le16(), size = in_.le16();
      const ConstByteView body = in_.take(size);
      if (!in_.ok()) break;
      ByteReader in(body);
      if (waits && id != kResultText) (void)load_.put(*sheet, wait_column, wait_row, waiting), waits = false;
      if (id == kEof) break;
      if (id == kWorksBof) page_ = 1252;
      if (id == kBof && in.le16() == 0x0404) rows_ = 2048;   // release 1, whose sheets were shorter (distances wrap around)
      if (id == kPassword) return Status::Protected;
      if (id == kWidth) {
        const uint32_t column = in.le16(), width = in.u8();
        if (in.ok() && column < kLotusColumns && width > 0) (void)load_.need(sheet->set_column_width(column, width * 7 + 5));
        continue;
      }
      if (id != kBlank && id != kInteger && id != kNumber && id != kLabel && id != kFormula && id != kResultText) continue;
      const uint32_t format = in.u8(), column = in.le16(), row = in.le16();
      if (!in.ok()) continue;
      CellContent content;
      content.format = book_.add_format(format_code(format));
      if (id == kInteger) {
        content.kind = ValueKind::Number;
        content.number = static_cast<int16_t>(in.le16());
      } else if (id == kNumber) {
        content.kind = ValueKind::Number;
        content.number = double_of(in.le64());
      } else if (id == kLabel || id == kResultText) {
        ConstByteView raw = in.rest();
        uint64_t end = 0;
        while (end < raw.size() && raw[end] != 0) ++end;
        raw = raw.first(end);
        // The first character says how the text stands: ' left, " right, ^ centred, \ repeated.
        if (id == kLabel && raw.size() > 0 && (raw[0] == '\'' || raw[0] == '"' || raw[0] == '^' || raw[0] == '\\' || raw[0] == '|')) raw = raw.subview(1);
        text.clear();
        if (!load_.need(append_code_page(&text, raw, page_))) break;
        content.kind = ValueKind::Text;
        content.text = text.view();
        if (id == kResultText) {
          if (!waits || column != wait_column || row != wait_row) continue;
          waiting.kind = ValueKind::Text;
          waiting.text = text.view();
          (void)load_.put(*sheet, column, row, waiting);
          waits = false;
          continue;
        }
        if (text.empty()) content.kind = ValueKind::Empty;
      } else if (id == kFormula) {
        const uint64_t bits = in.le64();
        const uint32_t length = in.le16();
        const ConstByteView code = in.take(length);
        if (!in.ok()) continue;
        formula.clear();
        if (!read_formula(code, column, row, &formula)) formula.clear();
        if (((bits >> 52) & 0x7FF) == 0x7FF) {
          content.kind = ValueKind::Error;
          content.error = code.size() > 0 && code[0] == 0x1F ? ErrorKind::NotAvailable : ErrorKind::Value;
        } else {
          content.kind = ValueKind::Number;
          content.number = double_of(bits);
        }
        content.formula = formula.view();
        waiting = content;
        wait_column = column;
        wait_row = row;
        waits = true;
        continue;
      }
      if (!in.ok()) continue;
      if (content.kind != ValueKind::Empty || content.format != 0) (void)load_.put(*sheet, column, row, content);
    }
    if (waits) (void)load_.put(*sheet, wait_column, wait_row, waiting);
    return load_.status();
  }

 private:
  // A column or row: from the cell the formula is in, if the top bit is set.
  static uint32_t place(uint32_t raw, uint32_t base, uint32_t limit, bool* fixed) {
    *fixed = (raw & 0x8000) == 0;
    return (*fixed ? raw : raw + base) % limit;
  }
  void corner(ByteReader& in, uint32_t column, uint32_t row, uint32_t* c, bool* cf, uint32_t* r, bool* rf) const {
    const uint32_t raw_column = in.le16(), raw_row = in.le16();
    *c = place(raw_column, column, kLotusColumns, cf);
    *r = place(raw_row, row, rows_, rf);
  }

  bool read_formula(ConstByteView code, uint32_t column, uint32_t row, String* out) {
    ByteReader in(code);
    FormulaPrinter printer(allocator_);
    String text(allocator_);
    while (in.ok() && !in.at_end()) {
      const uint32_t op = in.u8();
      bool ok = false;
      switch (op) {
        case 0x00: ok = printer.number(double_of(in.le64())); break;
        case 0x01:
        case 0x02: {
          Reference ref;
          corner(in, column, row, &ref.c0, &ref.c0_fixed, &ref.r0, &ref.r0_fixed);
          if (op == 2) corner(in, column, row, &ref.c1, &ref.c1_fixed, &ref.r1, &ref.r1_fixed), ref.area = true;
          ok = printer.reference(ref);
          break;
        }
        case 0x03: return printer.finish(out);
        case 0x04: ok = printer.group(); break;
        case 0x05: {
          const int32_t value = static_cast<int16_t>(in.le16());
          ok = printer.number(value);
          break;
        }
        case 0x06: {
          const ConstByteView rest = in.rest();
          uint64_t end = 0;
          while (end < rest.size() && rest[end] != 0) ++end;
          text.clear();
          ok = append_code_page(&text, rest.first(end), page_) && in.skip(end + 1) && printer.text(text.view());
          break;
        }
        case 0x08: ok = printer.unary('-'); break;
        case 0x09: ok = printer.binary("+", 3); break;
        case 0x0A: ok = printer.binary("-", 3); break;
        case 0x0B: ok = printer.binary("*", 4); break;
        case 0x0C: ok = printer.binary("/", 4); break;
        case 0x0D: ok = printer.binary("^", 5); break;
        case 0x0E: ok = printer.binary("=", 1); break;
        case 0x0F: ok = printer.binary("<>", 1); break;
        case 0x10: ok = printer.binary("<=", 1); break;
        case 0x11: ok = printer.binary(">=", 1); break;
        case 0x12: ok = printer.binary("<", 1); break;
        case 0x13: ok = printer.binary(">", 1); break;
        case 0x14: ok = printer.function("AND", 2); break;
        case 0x15: ok = printer.function("OR", 2); break;
        case 0x16: ok = printer.function("NOT", 1); break;
        case 0x17: ok = true; break;
        case 0x18: ok = printer.binary("&", 2); break;
        case 0x1F: ok = printer.function("NA", 0); break;
        case 0x20: ok = printer.operand("#VALUE!"); break;
        default:
          for (const Function& f : kFunctions)
            if (f.code == op) ok = printer.function(f.name, f.arguments < 0 ? in.u8() : static_cast<uint32_t>(f.arguments));
          if (op == 0x3E) {   // the year, counted from 1900
            ok = printer.function("YEAR", 1) && printer.number(1900) && printer.binary("-", 3);
          }
          break;
      }
      if (!ok) return false;
    }
    return false;
  }

  allocators::IAllocator& allocator_;
  ByteReader in_;
  Loader load_;
  Workbook& book_;
  uint32_t page_ = 850;
  uint32_t rows_ = kLotusRows;
};

// The formula in 1-2-3's code. False if it cannot say it.
bool write_code(const FormulaTree& tree, uint32_t column, uint32_t row, BytesOut& o, bool* memory) {
  static constexpr struct {
    char op;
    uint8_t code;
  } kOperators[] = {{'+', 0x09}, {'-', 0x0A}, {'*', 0x0B}, {'/', 0x0C}, {'^', 0x0D}, {'=', 0x0E}, {'n', 0x0F}, {'l', 0x10}, {'g', 0x11}, {'<', 0x12}, {'>', 0x13}, {'&', 0x18}};
  auto place = [&](uint32_t value, uint32_t base, uint32_t limit, bool fixed) { o.u16(fixed ? value % limit : 0x8000 | ((value - base) & 0x3FFF)); /* a distance is a signed number of 14 bits */ };
  // An area stands only as a function's argument.
  List<bool> areas(o.buffer().allocator());
  if (!areas.resize(tree.node_count())) [[unlikely]] return *memory = false;
  for (uint32_t i = 1; i < tree.node_count(); ++i) {
    const FormulaNode& n = tree.node(i);
    areas[i] = n.kind == NodeKind::Reference && n.reference.area;
    if (n.kind != NodeKind::Function)
      for (uint32_t child = n.child; child != 0; child = tree.node(child).next)
        if (areas[child]) return false;
    switch (n.kind) {
      case NodeKind::Number:
        if (n.number == static_cast<double>(static_cast<int32_t>(n.number >= 0 && n.number < 32768 ? n.number : -1))) o.u8(0x05), o.u16(static_cast<uint32_t>(n.number));
        else o.u8(0x00), o.f64(n.number);
        break;
      case NodeKind::Text: {
        ByteBuffer text(o.buffer().allocator());
        String plain(o.buffer().allocator());
        bool lost = false;
        for (uint64_t k = 1; k + 1 < n.text.size(); ++k) {
          if (!plain.push_back(n.text[k])) [[unlikely]] return *memory = false;
          k += n.text[k] == '"';
        }
        if (!append_in_code_page(&text, plain.view(), 850, &lost)) [[unlikely]] return *memory = false;
        if (lost || text.size() > 240 || plain.view().contains('\0')) return false;
        o.u8(0x06);
        o.bytes(text.view());
        o.u8(0);
        break;
      }
      case NodeKind::Boolean: o.u8(n.number != 0 ? 0x34 : 0x33); break;
      case NodeKind::Error: o.u8(n.error == ErrorKind::NotAvailable ? 0x1F : 0x20); break;
      case NodeKind::Reference: {
        Reference r = n.reference;
        r.normalize();
        if (!r.sheet.empty() || r.whole_columns || r.whole_rows || r.c1 >= kLotusColumns || r.r1 >= kLotusRows) return false;
        o.u8(r.area ? 0x02 : 0x01);
        place(r.c0, column, kLotusColumns, r.c0_fixed);
        place(r.r0, row, kLotusRows, r.r0_fixed);
        if (r.area) place(r.c1, column, kLotusColumns, r.c1_fixed), place(r.r1, row, kLotusRows, r.r1_fixed);
        break;
      }
      case NodeKind::Unary: o.u8(n.op == '-' ? 0x08 : 0x17); break;
      case NodeKind::Percent: o.u8(0x05), o.u16(100), o.u8(0x0C); break;
      case NodeKind::Group: o.u8(0x04); break;
      case NodeKind::Binary: {
        uint8_t code = 0;
        for (const auto& known : kOperators)
          if (known.op == n.op) code = known.code;
        if (code == 0) return false;
        o.u8(code);
        break;
      }
      case NodeKind::Function: {
        const bool both = n.text.equals_ignore_case("AND");
        if (n.text.equals_ignore_case("NA") && n.count == 0) {
          o.u8(0x1F);
          break;
        }
        if ((both || n.text.equals_ignore_case("OR")) && n.count == 2 && !areas[n.child] && !areas[tree.node(n.child).next]) {
          o.u8(both ? 0x14 : 0x15);
          break;
        }
        if (n.text.equals_ignore_case("NOT") && n.count == 1 && !areas[n.child]) {
          o.u8(0x16);
          break;
        }
        const Function* found = nullptr;
        for (const Function& f : kFunctions)
          if (f.writes && n.text.equals_ignore_case(f.name)) found = &f;
        if (!found || n.count > 14 || (found->arguments >= 0 ? n.count != static_cast<uint32_t>(found->arguments) : n.count == 0)) return false;
        o.u8(found->code);
        if (found->arguments < 0) o.u8(n.count);
        break;
      }
      default: return false;
    }
    if (o.size() > 2000) return false;
  }
  o.u8(0x03);
  return (*memory = o.ok()) && !areas[tree.node_count() - 1];
}

}  // namespace

bool looks_like_lotus(ConstByteView data) {
  ByteReader in(data);
  const uint32_t id = in.le16(), size = in.le16(), version = in.le16();
  return in.ok() && (id == kBof || id == kWorksBof) && size == 2 && version >= 0x0404 && version <= 0x0406;
}

Status read_lotus(ConstByteView data, Workbook* book, FileReport* report) { return looks_like_lotus(data) ? LotusReader(data, book, report).read() : Status::InvalidData; }

Status write_lotus(Sheet& sheet, const Workbook& book, ByteBuffer* out, FileReport* report) {
  allocators::IAllocator& allocator = book.allocator();
  ByteBuffer code(allocator), text(allocator);
  String scratch(allocator);
  out->clear();
  BytesOut o(out);
  auto lost = [&] { if (report) ++report->dropped; };
  auto head = [&](uint32_t id, uint32_t size) { o.u16(id), o.u16(size); };
  uint32_t columns = 0, rows = 0;
  sheet.used_extent(&columns, &rows);
  head(kBof, 2);
  o.u16(0x0406);
  head(kExtent, 8);
  o.u16(0);
  o.u16(0);
  o.u16(columns == 0 ? 0 : columns < kLotusColumns ? columns - 1 : kLotusColumns - 1);
  o.u16(rows == 0 ? 0 : rows < kLotusRows ? rows - 1 : kLotusRows - 1);
  for (uint32_t c = 0; c < sheet.width_count() && c < kLotusColumns; ++c) {
    const uint32_t width = sheet.column_width(c);
    if (width == 0) continue;
    const uint32_t characters = width > 12 ? (width - 5 + 3) / 7 : 1;
    head(kWidth, 3);
    o.u16(c);
    o.u8(characters < 240 ? characters : 240);
  }
  for (uint32_t c = 0, r = 0; sheet.next_cell(&c, &r); ++c) {
    if (c >= kLotusColumns || r >= kLotusRows) {
      lost();
      continue;
    }
    CellContent cell;
    if (!cell_for_file(sheet, c, r, &scratch, &cell)) [[unlikely]] return Status::OutOfMemory;
    const uint32_t format = format_byte(book.format(cell.format));
    auto place = [&] { o.u8(format), o.u16(c), o.u16(r); };
    bool unknown = false;
    text.clear();
    if (cell.kind == ValueKind::Text && !append_in_code_page(&text, cell.text, 850, &unknown)) [[unlikely]] return Status::OutOfMemory;
    if (unknown || text.size() > 239) lost();
    text.truncate(239);
    for (uint8_t& b : text.writable_view()) b = b == 0 ? ' ' : b;
    code.clear();
    BytesOut formula(&code);
    bool has_formula = !cell.formula.empty() && !cell.array, memory = true;
    if (has_formula) {
      FormulaTree tree(allocator);
      has_formula = tree.parse(cell.formula) && write_code(tree, c, r, formula, &memory);
      if (!memory) [[unlikely]] return Status::OutOfMemory;
    }
    if (!has_formula && (cell.kind == ValueKind::Error || cell.kind == ValueKind::Boolean)) {   // values only a formula gives
      has_formula = true;
      code.clear();
      formula.u8(cell.kind == ValueKind::Boolean ? (cell.number != 0 ? 0x34 : 0x33) : cell.error == ErrorKind::NotAvailable ? 0x1F : 0x20);
      formula.u8(0x03);
    }
    if (has_formula) {
      head(kFormula, 15 + static_cast<uint32_t>(code.size()));
      place();
      o.f64(cell.kind == ValueKind::Error ? double_of(0x7FF0000000000000ull) : cell.number);
      o.u16(static_cast<uint32_t>(code.size()));
      o.bytes(code.view());
      if (cell.kind == ValueKind::Text) {
        head(kResultText, 6 + static_cast<uint32_t>(text.size()));
        place();
        o.bytes(text.view());
        o.u8(0);
      }
    } else if (cell.kind == ValueKind::Number) {
      head(kNumber, 13);
      place();
      o.f64(cell.number);
    } else if (cell.kind == ValueKind::Text) {
      head(kLabel, 7 + static_cast<uint32_t>(text.size()));
      place();
      o.u8('\'');
      o.bytes(text.view());
      o.u8(0);
    } else {
      head(kBlank, 5);
      place();
    }
  }
  head(kEof, 0);
  return o.ok() ? Status::Ok : Status::OutOfMemory;
}

}  // namespace spreadsheet
