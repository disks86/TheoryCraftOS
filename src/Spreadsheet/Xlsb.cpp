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

#include "Spreadsheet/Xlsb.hpp"

#include "Spreadsheet/BiffFormula.hpp"
#include "Spreadsheet/NumberFormat.hpp"
#include "Spreadsheet/OfficePackage.hpp"
#include "Utility/Move.hpp"
#include "Utility/Utf16.hpp"

namespace spreadsheet {

using media::ZipReader;
using media::ZipWriter;

namespace {

// Records. What has an end record has it under the next number.
enum RecordId : uint32_t {
  kRow = 0, kBlank = 1, kRk = 2, kError = 3, kBool = 4, kReal = 5, kText = 6, kShared = 7, kFormulaText = 8, kFormulaNumber = 9, kFormulaBool = 10, kFormulaError = 11, kShortBlank = 12, kShortShared = 18,
  kStringItem = 19, kDefinedName = 39, kFont = 43, kFormat = 44, kFill = 45, kBorder = 46, kXf = 47, kCellStyle = 48, kColumn = 60, kRichText = 62, kSheet = 129, kBook = 131, kViews = 133, kBookViews = 135,
  kView = 137, kSheets = 143, kSheetData = 145, kDimension = 148, kBookProperties = 153, kSheetEntry = 156, kCalculation = 157, kBookView = 158, kStrings = 159, kStyles = 278, kTable = 343, kExternals = 353,
  kExternalSelf = 357, kExternalSame = 358, kExternalBook = 360, kExternalSheets = 362, kColumnList = 390, kArrayFormula = 426, kSharedFormula = 427, kDxfs = 505, kTableStyles = 508, kDrawing = 550, kFills = 603,
  kFonts = 611, kBorders = 613, kFormats = 615, kCellXfs = 617, kCellStyles = 619, kStyleXfs = 626, kExternalAddIn = 667,
};

struct Record {
  uint32_t id = 0;
  ConstByteView body;
};

class Records {
 public:
  explicit Records(ConstByteView part) : in_(part) {}
  bool next(Record* record) {
    if (in_.at_end()) return false;
    uint32_t size = 0;
    if (!varint(2, &record->id) || !varint(4, &size)) return false;
    record->body = in_.take(size < in_.remaining() ? size : in_.remaining());
    return in_.ok();
  }

 private:
  // A number in bytes of 7 bits, the low ones first; the top bit says that more follow.
  bool varint(uint32_t most, uint32_t* value) {
    *value = 0;
    for (uint32_t i = 0; i < most; ++i) {
      const uint32_t b = in_.u8();
      *value |= (b & 0x7F) << (7 * i);
      if ((b & 0x80) == 0) break;
    }
    return in_.ok();
  }
  ByteReader in_;
};

class XlsbReader final : public IBiffNames {
 public:
  XlsbReader(ConstByteView data, Workbook* book, FileReport* report)
      : allocator_(book->allocator()), source_(data), zip_(allocator_, source_), load_(*book, report), book_(*book), part_(allocator_), strings_(allocator_), ends_(allocator_), formats_(allocator_), sheets_(allocator_), external_(allocator_), links_(allocator_),
        names_(allocator_), tables_(allocator_), groups_(allocator_) {}

  Status read() {
    if (!zip_.open()) return Status::InvalidData;
    if (package_has_extras(zip_)) load_.extras();
    String main(allocator_);
    List<Relationship> links(allocator_);
    if (!read_relationships(allocator_, zip_, StringView(), &links)) return Status::OutOfMemory;
    for (const Relationship& r : links.view())
      if (main.empty() && r.type.view().ends_with("/officeDocument") && !main.assign(r.target.view())) [[unlikely]] return Status::OutOfMemory;
    if (main.empty() && !main.assign("xl/workbook.bin")) [[unlikely]] return Status::OutOfMemory;
    links.clear();
    if (!read_relationships(allocator_, zip_, main.view(), &links)) return Status::OutOfMemory;
    for (const Relationship& r : links.view()) {
      if (r.type.view().ends_with("/sharedStrings") && read_part(zip_, r.target.view(), &part_)) read_strings();
      if (r.type.view().ends_with("/styles") && read_part(zip_, r.target.view(), &part_)) read_styles();
      if (!load_.ok()) return load_.status();
    }
    ByteBuffer workbook(allocator_);
    if (!read_part(zip_, main.view(), &workbook)) return Status::InvalidData;
    read_workbook(workbook.view(), links);
    return load_.status();
  }

  // --- IBiffNames
  bool sheet_at(uint32_t first, uint32_t last, String* out) override {
    if (first != last || first >= sheets_.count() || sheets_[first].index < 0) return false;
    return append_sheet_name(out, book_.sheet_name(static_cast<uint32_t>(sheets_[first].index)));
  }
  bool sheet_of(uint32_t link, String* out) override {
    if (link >= links_.count() || links_[link].book >= external_.count()) return false;
    const uint32_t kind = external_[links_[link].book];
    if (kind == kExternalSame) return append_sheet_name(out, book_.sheet_name(current_));
    return kind == kExternalSelf && sheet_at(links_[link].first, links_[link].last, out);
  }
  bool name_at(uint32_t index, String* out) override { return index > 0 && index <= names_.count() && !names_[index - 1].view().empty() && out->append(names_[index - 1].view()); }
  bool extern_name(uint32_t link, uint32_t index, String* out) override {
    return link < links_.count() && links_[link].book < external_.count() && external_[links_[link].book] == kExternalSelf && name_at(index, out);
  }
  bool text_of(ConstByteView, String*) override { return false; }
  bool table_at(uint32_t id, uint32_t flags, uint32_t first, uint32_t last, uint32_t row, String* out) override {
    const Table* table = nullptr;
    for (const Table& t : tables_.view())
      if (t.id == id) table = &t;
    if (!table) return false;
    if ((flags & (kOneColumn | kColumnRange)) == 0) first = 0, last = table->c1 - table->c0;
    if ((flags & kColumnRange) == 0 && (flags & kOneColumn)) last = first;
    if (first > last || last > table->c1 - table->c0) return false;
    uint32_t top = table->r0 + table->headers, bottom = table->r1 - table->totals;
    if (flags & kAll) top = table->r0, bottom = table->r1;
    else if (flags & kThisRow) top = bottom = row;
    else if (flags & kHeaders) top = table->r0, bottom = flags & kData ? bottom : table->r0;
    else if (flags & kTotals) top = flags & kData ? top : table->r1, bottom = table->r1;
    if (top > bottom) return false;
    String sheet(allocator_);
    if (table->sheet != current_ && !append_sheet_name(&sheet, book_.sheet_name(table->sheet))) [[unlikely]] return false;
    Reference ref;
    ref.sheet = sheet.view();
    ref.c0 = table->c0 + first;
    ref.c1 = table->c0 + last;
    ref.r0 = top;
    ref.r1 = bottom;
    ref.c0_fixed = ref.c1_fixed = true;
    ref.r0_fixed = ref.r1_fixed = (flags & kThisRow) == 0;
    ref.area = ref.c0 != ref.c1 || ref.r0 != ref.r1;
    return append_reference(out, ref);
  }

 private:
  struct SheetEntry {
    int32_t index;       // in the workbook
    uint32_t link;       // its relationship
  };
  struct Link {
    uint32_t book, first, last;
  };
  struct Table {
    uint32_t id, sheet, r0, r1, c0, c1, headers, totals;
  };
  struct Group {
    uint32_t row, column;
    uint32_t r0, r1, c0, c1;
    bool array;
    ConstByteView tokens, extra;
  };

  // Characters with their number in front (4 bytes; all ones: no string).
  bool string(ByteReader& in, String* out) {
    const uint32_t length = in.le32();
    if (length == 0xFFFFFFFF) return true;
    const ConstByteView units = in.take(uint64_t{length} * 2);
    return !in.ok() || util::append_utf8_from_utf16le(out, units);
  }

  void read_strings() {
    Records records(part_.view());
    Record r;
    while (load_.ok() && records.next(&r)) {
      if (r.id != kStringItem) continue;
      ByteReader in(r.body);
      (void)in.skip(1);
      (void)load_.need(string(in, &strings_) && ends_.push_back(strings_.size()));
    }
  }

  void read_styles() {
    struct Custom {
      uint32_t id;
      uint16_t format;
    };
    List<Custom> custom(allocator_);
    String code(allocator_);
    Records records(part_.view());
    Record r;
    bool cells = false;
    while (load_.ok() && records.next(&r)) {
      ByteReader in(r.body);
      if (r.id == kCellXfs || r.id == kCellXfs + 1) cells = r.id == kCellXfs;
      if (r.id == kFormat) {
        const uint32_t id = in.le16();
        code.clear();
        if (load_.need(string(in, &code)) && in.ok()) (void)load_.need(custom.push_back({id, book_.add_format(code.view())}));
      } else if (r.id == kXf && cells) {
        (void)in.skip(2);
        const uint32_t id = in.le16();
        uint16_t format = 0;
        bool found = false;
        for (const Custom& c : custom.view())
          if (c.id == id) format = c.format, found = true;
        if (!found) format = book_.add_format(builtin_format(id));
        (void)load_.need(formats_.push_back(format));
      }
    }
  }

  void read_workbook(ConstByteView part, const List<Relationship>& links) {
    List<Record> late(allocator_);   // names: they may refer to later ones
    uint32_t active = 0;
    Records records(part);
    Record r;
    while (load_.ok() && records.next(&r)) {
      ByteReader in(r.body);
      if (r.id == kBookProperties) from_1904_ = in.le32() & 1;
      else if (r.id == kBookView) {
        (void)in.skip(24);
        active = in.le32();
      } else if (r.id == kSheetEntry) {
        (void)in.skip(8);
        String id(allocator_), name(allocator_);
        if (!load_.need(string(in, &id) && string(in, &name)) || !in.ok()) continue;
        SheetEntry entry{-1, 0};
        for (uint32_t i = 0; i < links.count(); ++i) {
          if (!links[i].id.view().equals(id.view()) || !links[i].type.view().ends_with("/worksheet")) continue;
          if (!load_.add_sheet(name.view())) return;
          entry = {static_cast<int32_t>(book_.sheet_count()) - 1, i};
          break;
        }
        if (entry.index < 0) load_.extras();
        (void)load_.need(sheets_.push_back(entry));
      } else if (r.id == kExternalSelf || r.id == kExternalSame || r.id == kExternalAddIn || r.id == kExternalBook) {
        (void)load_.need(external_.push_back(r.id));
      } else if (r.id == kExternalSheets) {
        for (uint32_t count = in.le32(); load_.ok() && count > 0 && in.remaining() >= 12; --count) {
          const Link link{in.le32(), in.le32(), in.le32()};
          (void)load_.need(links_.push_back(link));
        }
      } else if (r.id == kDefinedName) {
        (void)load_.need(late.push_back(r));
      }
    }
    if (load_.ok() && book_.sheet_count() == 0) (void)load_.fail(Status::InvalidData);
    if (active < sheets_.count() && sheets_[active].index >= 0) book_.set_active(static_cast<uint32_t>(sheets_[active].index));
    for (const SheetEntry& entry : sheets_.view())
      if (load_.ok() && entry.index >= 0) read_tables(links[entry.link].target.view(), static_cast<uint32_t>(entry.index));
    if (load_.ok()) read_names(late);
    for (const SheetEntry& entry : sheets_.view()) {
      if (!load_.ok() || entry.index < 0) continue;
      if (!read_part(zip_, links[entry.link].target.view(), &part_)) {
        (void)load_.fail(Status::InvalidData);
        return;
      }
      current_ = static_cast<uint32_t>(entry.index);
      read_sheet(book_.sheet(current_));
    }
  }

  void read_names(const List<Record>& records) {
    struct Meaning {
      ConstByteView tokens, extra;
      uint32_t sheet;
      bool use;
    };
    List<Meaning> meanings(allocator_);
    for (const Record& r : records.view()) {
      ByteReader in(r.body);
      const uint32_t flags = in.le32();
      (void)in.skip(1);
      Meaning m;
      m.sheet = in.le32();
      String name(allocator_), plain(allocator_);
      if (!load_.need(string(in, &name) && plain.assign(without_prefix(name.view())))) return;
      m.use = formula(in, &m.tokens, &m.extra) && (flags & 0x2E) == 0;
      if (flags & 0x20) plain.clear();   // (a built-in one, such as the print area)
      if (!load_.need(names_.push_back(util::move(plain)) && meanings.push_back(m))) return;
    }
    String meaning(allocator_);
    for (uint64_t i = 0; i < meanings.count() && load_.ok(); ++i) {
      const Meaning& m = meanings[i];
      meaning.clear();
      if (!m.use || !read_biff_formula(Biff::V12, m.tokens, m.extra, 0, 0, *this, &meaning)) continue;
      int32_t own = -1;
      if (m.sheet != 0xFFFFFFFF) {
        if (m.sheet >= sheets_.count() || sheets_[m.sheet].index < 0) continue;
        own = sheets_[m.sheet].index;
      }
      (void)load_.need(book_.add_name(names_[i].view(), meaning.view(), own));
    }
  }

  void read_tables(StringView sheet_part, uint32_t index) {
    List<Relationship> links(allocator_);
    if (!load_.need(read_relationships(allocator_, zip_, sheet_part, &links))) return;
    for (const Relationship& link : links.view()) {
      if (!link.type.view().ends_with("/table") || !read_part(zip_, link.target.view(), &part_)) continue;
      Records records(part_.view());
      Record r;
      while (load_.ok() && records.next(&r)) {
        if (r.id != kTable) continue;
        ByteReader in(r.body);
        Table t;
        t.sheet = index;
        t.r0 = in.le32(), t.r1 = in.le32(), t.c0 = in.le32(), t.c1 = in.le32();
        (void)in.skip(4);
        t.id = in.le32(), t.headers = in.le32(), t.totals = in.le32();
        if (in.ok() && t.r0 <= t.r1 && t.r1 < kRows && t.c0 <= t.c1 && t.c1 < kColumns && t.headers <= 1 && t.totals <= t.r1 - t.r0) (void)load_.need(tables_.push_back(t));
        break;
      }
    }
  }

  // The size of the tokens, they, the size of what follows them, and that.
  static bool formula(ByteReader& in, ConstByteView* tokens, ConstByteView* extra) {
    *tokens = in.take(in.le32());
    if (!in.ok()) return false;
    *extra = in.remaining() >= 4 ? in.take(in.le32()) : ConstByteView();
    return in.ok();
  }

  void collect_groups() {
    groups_.clear();
    Records records(part_.view());
    Record r;
    uint32_t row = 0, column = 0;
    while (load_.ok() && records.next(&r)) {
      ByteReader in(r.body);
      if (r.id == kRow) row = in.le32();
      else if (r.id >= kFormulaText && r.id <= kFormulaError) column = in.le32();
      if (r.id != kSharedFormula && r.id != kArrayFormula) continue;
      Group g;
      g.row = row, g.column = column;
      g.r0 = in.le32(), g.r1 = in.le32(), g.c0 = in.le32(), g.c1 = in.le32();
      g.array = r.id == kArrayFormula;
      if (g.array) g.row = g.r0, g.column = g.c0, (void)in.skip(1);
      if (!formula(in, &g.tokens, &g.extra)) continue;
      uint64_t at = groups_.count();
      while (at > 0 && (groups_[at - 1].row > g.row || (groups_[at - 1].row == g.row && groups_[at - 1].column > g.column)) && groups_.count() - at < 4096) --at;
      (void)load_.need(groups_.insert(at, g));
    }
  }
  const Group* group_at(uint32_t row, uint32_t column) const {
    uint64_t low = 0, high = groups_.count();
    while (low < high) {
      const uint64_t mid = (low + high) / 2;
      const Group& g = groups_[mid];
      if (g.row < row || (g.row == row && g.column < column)) low = mid + 1;
      else high = mid;
    }
    return low < groups_.count() && groups_[low].row == row && groups_[low].column == column ? &groups_[low] : nullptr;
  }

  void read_sheet(Sheet& sheet) {
    collect_groups();
    Records records(part_.view());
    Record r;
    uint32_t row = 0, column = 0;
    bool after = false;   // is `column` that of a cell that was there (the short records stand for the next one)?
    String text(allocator_), written(allocator_);
    while (load_.ok() && records.next(&r)) {
      ByteReader in(r.body);
      if (r.id == kRow) {
        row = in.le32();
        after = false;
        continue;
      }
      if (r.id == kColumn) {
        const uint32_t first = in.le32(), last = in.le32(), width = in.le32();
        if (!in.ok() || width == 0 || width > 256000 || last < first || last >= kColumns || last - first > 1024) continue;
        for (uint32_t c = first; c <= last; ++c) (void)load_.need(sheet.set_column_width(c, (width * 7 + 128) / 256));
        continue;
      }
      if (r.id == kDrawing) load_.extras();
      uint32_t id = r.id;
      const bool brief = id >= kShortBlank && id <= kShortShared;
      if (!(id >= kBlank && id <= kShortShared) && id != kRichText) continue;
      if (brief) id -= kShortBlank - kBlank, column += after;
      else column = in.le32();
      after = true;
      const uint32_t style = in.le32() & 0xFFFFFF;
      CellContent content;
      if (style < formats_.count()) content.format = formats_[style];
      text.clear();
      switch (id) {
        case kRk: content.kind = ValueKind::Number, content.number = number_of_rk(in.le32()); break;
        case kError:
        case kFormulaError: content.kind = ValueKind::Error, content.error = error_from_code(in.u8()); break;
        case kBool:
        case kFormulaBool: content.kind = ValueKind::Boolean, content.number = in.u8() != 0; break;
        case kReal:
        case kFormulaNumber: content.kind = ValueKind::Number, content.number = double_of(in.le64()); break;
        case kRichText: (void)in.skip(1); [[fallthrough]];
        case kText:
        case kFormulaText:
          (void)load_.need(string(in, &text));
          content.kind = ValueKind::Text;
          content.text = text.view();
          break;
        case kShared: {
          const uint32_t index = in.le32();
          if (index >= ends_.count()) break;
          const uint64_t start = index ? ends_[index - 1] : 0;
          content.kind = ValueKind::Text;
          content.text = strings_.view().substr(start, ends_[index] - start);
          break;
        }
        default: break;
      }
      if (!in.ok()) continue;
      if (content.kind == ValueKind::Number && from_1904_) {
        const FormatKind kind = format_kind(book_.format(content.format));
        if (kind == FormatKind::Date || kind == FormatKind::DateTime) content.number += k1904Offset;
      }
      if (id >= kFormulaText && id <= kFormulaError) {
        (void)in.skip(2);
        ConstByteView tokens, extra;
        written.clear();
        if (formula(in, &tokens, &extra) && cell_formula(tokens, extra, column, row, &written, &content)) content.formula = written.view();
      }
      if (content.kind == ValueKind::Text && content.text.empty() && content.formula.empty()) content.kind = ValueKind::Empty;
      if (content.kind != ValueKind::Empty || !content.formula.empty() || content.format != 0) (void)load_.put(sheet, column, row, content);
    }
  }

  bool cell_formula(ConstByteView tokens, ConstByteView extra, uint32_t column, uint32_t row, String* out, CellContent* content) {
    if (tokens.size() != 5 || tokens[0] != 0x01) return read_biff_formula(Biff::V12, tokens, extra, column, row, *this, out);
    ByteReader where(tokens.subview(1)), more(extra);
    const Group* g = group_at(where.le32(), more.le32());
    if (!g || row < g->r0 || row > g->r1 || column < g->c0 || column > g->c1) return false;
    if (g->array && (row != g->r0 || column != g->c0)) return false;   // (the array's other cells have their values)
    content->array = g->array;
    content->range = {g->c0, g->r0, g->c1, g->r1};
    return read_biff_formula(Biff::V12, g->tokens, g->extra, column, row, *this, out);
  }

  allocators::IAllocator& allocator_;
  media::MemoryZipSource source_;
  ZipReader zip_;
  Loader load_;
  Workbook& book_;
  ByteBuffer part_;
  String strings_;
  List<uint64_t> ends_;
  List<uint16_t> formats_;
  List<SheetEntry> sheets_;
  List<uint32_t> external_;
  List<Link> links_;
  List<String> names_;
  List<Table> tables_;
  List<Group> groups_;
  uint32_t current_ = 0;
  bool from_1904_ = false;
};

// --- Writing

class PartWriter {
 public:
  explicit PartWriter(allocators::IAllocator& allocator) : part_(allocator), body_(allocator), out_(&part_), record_(&body_), units_(allocator) {}
  // The body of a record is built on its own, since its size goes in front; end() puts both into the part.
  BytesOut& begin(uint32_t id) {
    id_ = id;
    body_.clear();
    return record_;
  }
  void end() {
    varint(id_);
    varint(static_cast<uint32_t>(body_.size()));
    out_.bytes(body_.view());
  }
  void mark(uint32_t id) {
    (void)begin(id);
    end();
  }
  void counted(uint32_t id, uint32_t count) {
    begin(id).u32(count);
    end();
  }
  void string(StringView text, uint64_t limit = 32767) {
    units_.clear();
    if (!append_units(&units_, text, limit)) [[unlikely]] record_.fail();
    record_.u32(static_cast<uint32_t>(units_.size() / 2));
    record_.bytes(units_.view());
  }
  ByteBuffer& part() { return part_; }
  bool ok() const { return out_.ok() && record_.ok(); }

 private:
  void varint(uint32_t v) {
    for (; v >= 0x80; v >>= 7) out_.u8((v & 0x7F) | 0x80);
    out_.u8(v);
  }
  ByteBuffer part_, body_;
  BytesOut out_, record_;
  ByteBuffer units_;
  uint32_t id_ = 0;
};

class Links final : public IBiffLinks {
 public:
  struct Name {
    explicit Name(allocators::IAllocator& allocator) : text(allocator) {}
    String text;
    bool function = false;
  };
  explicit Links(Workbook& book) : names(book.allocator()), book_(book) {}
  bool link_sheet(StringView written, uint32_t* link) override {
    String plain(book_.allocator());
    if (!append_unquoted_sheet(&plain, written)) [[unlikely]] return ok = false;
    uses_links = true;
    return book_.find_sheet(plain.view(), link) != nullptr;
  }
  bool link_name(StringView name, bool function, uint32_t* index) override {
    for (uint64_t i = 0; i < names.count(); ++i)
      if (names[i].function == function && names[i].text.view().equals_ignore_case(name)) {
        *index = static_cast<uint32_t>(i + 1);
        return true;
      }
    if (names.count() >= 4096 || name.size() > 200) return false;
    Name fresh(book_.allocator());
    fresh.function = function;
    if (!fresh.text.assign(name) || !names.push_back(util::move(fresh))) [[unlikely]] return ok = false;
    *index = static_cast<uint32_t>(names.count());
    return true;
  }
  bool link_add_in(StringView, uint32_t*, uint32_t*) override { return false; }

  List<Name> names;
  bool uses_links = false, ok = true;

 private:
  Workbook& book_;
};

constexpr const char* kPackageHead = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
constexpr const char* kRelations = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";

void write_formula(BytesOut& o, ConstByteView tokens, ConstByteView extra) {
  o.u32(static_cast<uint32_t>(tokens.size()));
  o.bytes(tokens);
  o.u32(static_cast<uint32_t>(extra.size()));
  o.bytes(extra);
}

// The cells of a sheet, its shared strings going to `strings`.
[[nodiscard]] bool write_sheet(PartWriter& w, PartWriter& strings, uint32_t* string_count, Workbook& book, uint32_t index, Links& links) {
  allocators::IAllocator& allocator = book.allocator();
  ByteBuffer tokens(allocator), extra(allocator);
  String scratch(allocator);
  Sheet& sheet = book.sheet(index);
  uint32_t columns = 0, rows = 0;
  sheet.used_extent(&columns, &rows);
  w.mark(kSheet);
  BytesOut& o = w.begin(kDimension);
  o.u32(0);
  o.u32(rows ? rows - 1 : 0);
  o.u32(0);
  o.u32(columns ? columns - 1 : 0);
  w.end();
  w.mark(kViews);
  (void)w.begin(kView);
  o.u16(0x039C | (index == book.active() ? 0x40 : 0));
  o.zeros(3 * 4 + 1 + 1 + 2);
  o.u16(100);
  o.zeros(3 * 2 + 4);
  w.end();
  w.mark(kView + 1);
  w.mark(kViews + 1);
  bool widths = false;
  for (uint32_t c = 0; c < sheet.width_count(); ++c) {
    const uint32_t width = sheet.column_width(c);
    if (width == 0) continue;
    if (!widths) w.mark(kColumnList);
    widths = true;
    (void)w.begin(kColumn);
    o.u32(c);
    o.u32(c);
    o.u32((width * 256 + 3) / 7);
    o.u32(0);
    o.u16(2);
    w.end();
  }
  if (widths) w.mark(kColumnList + 1);
  w.mark(kSheetData);
  uint32_t open_row = kRows;
  WrittenArrays arrays(scratch.allocator());
  for (uint32_t c = 0, r = 0; sheet.next_cell(&c, &r); ++c) {
    if (r != open_row) {
      open_row = r;
      (void)w.begin(kRow);
      o.u32(r);
      o.u32(0);
      o.u16(300);
      o.u16(0);
      o.u8(0);
      // Which columns of each 1024 have cells.
      const uint64_t count_at = o.size();
      uint32_t spans = 0, first = 0, last = 0;
      o.u32(0);
      for (uint32_t x = c, y = r; sheet.next_cell(&x, &y) && y == r; ++x) {
        if (spans == 0 || x / 1024 != last / 1024) {
          if (spans) o.u32(first), o.u32(last);
          ++spans;
          first = x;
        }
        last = x;
      }
      if (spans) o.u32(first), o.u32(last);
      o.patch32(count_at, spans);
      w.end();
    }
    CellContent cell;
    if (!cell_for_file(sheet, c, r, &scratch, &cell)) [[unlikely]] return false;
    bool failed = false;
    const bool formula = !cell.formula.empty() && write_biff_formula(Biff::V12, cell.formula, cell.array, links, &tokens, &extra, &failed);
    if (failed || !links.ok) [[unlikely]] return false;
    if (formula && cell.array && !arrays.add(cell.range)) [[unlikely]] return false;
    const bool part = cell.array && cell.formula.empty() && arrays.has(cell.range);   // of an array formula that begins in another cell
    const ValueKind kind = cell.kind;
    (void)w.begin(formula || part ? (kind == ValueKind::Number ? kFormulaNumber : kind == ValueKind::Boolean ? kFormulaBool : kind == ValueKind::Error ? kFormulaError : kFormulaText)
                          : kind == ValueKind::Number ? kReal : kind == ValueKind::Boolean ? kBool : kind == ValueKind::Error ? kError : kind == ValueKind::Text ? kShared : kBlank);
    o.u32(c);
    o.u32(cell.format);
    if (kind == ValueKind::Number) o.f64(cell.number);
    else if (kind == ValueKind::Boolean) o.u8(cell.number != 0);
    else if (kind == ValueKind::Error) o.u8(error_code(cell.error));
    else if (formula || part) w.string(cell.text);
    else if (kind == ValueKind::Text) {
      strings.begin(kStringItem).u8(0);
      strings.string(cell.text);
      strings.end();
      o.u32((*string_count)++);
    }
    if (formula || part) o.u16(0);
    if (cell.array && (formula || part)) {   // where the formula is
      o.u32(5);
      o.u8(0x01);
      o.u32(cell.range.r0);
      o.u32(4);
      o.u32(cell.range.c0);
    }
    if (formula) {
      if (cell.array) {
        w.end();
        (void)w.begin(kArrayFormula);
        o.u32(cell.range.r0);
        o.u32(cell.range.r1);
        o.u32(cell.range.c0);
        o.u32(cell.range.c1);
        o.u8(0);
      }
      write_formula(o, tokens.view(), extra.view());
    }
    w.end();
  }
  w.mark(kSheetData + 1);
  w.mark(kSheet + 1);
  return w.ok() && strings.ok();
}

void write_styles(PartWriter& w, Workbook& book) {
  BytesOut& o = w.begin(kStyles);
  w.end();
  uint32_t custom = 0, id = 0;
  for (uint32_t i = 1; i < book.format_count(); ++i) custom += !find_builtin_format(book.format(static_cast<uint16_t>(i)), &id);
  if (custom) {
    w.counted(kFormats, custom);
    for (uint32_t i = 1; i < book.format_count(); ++i) {
      const StringView code = book.format(static_cast<uint16_t>(i));
      if (find_builtin_format(code, &id)) continue;
      w.begin(kFormat).u16(163 + i);
      w.string(code, 255);
      w.end();
    }
    w.mark(kFormats + 1);
  }
  w.counted(kFonts, 1);
  (void)w.begin(kFont);
  o.u16(220);
  o.u16(0);
  o.u16(400);
  o.u16(0);
  o.u8(0);
  o.u8(2);
  o.u8(0);
  o.u8(0);
  o.zeros(8);
  o.u8(0);
  w.string("Calibri");
  w.end();
  w.mark(kFonts + 1);
  w.counted(kFills, 2);
  for (uint32_t i = 0; i < 2; ++i) {   // none, and the grey that Excel expects second
    w.begin(kFill).u32(i ? 17 : 0);
    o.zeros(64);
    w.end();
  }
  w.mark(kFills + 1);
  w.counted(kBorders, 1);
  w.begin(kBorder).zeros(51);
  w.end();
  w.mark(kBorders + 1);
  auto xf = [&](uint32_t parent, uint32_t format) {
    (void)w.begin(kXf);
    o.u16(parent);
    o.u16(format);
    o.zeros(6);
    o.u8(0);
    o.u8(0);
    o.u16(0x1010);
    o.u8(format != 0);
    o.u8(0);
    w.end();
  };
  w.counted(kStyleXfs, 1);
  xf(0xFFFF, 0);
  w.mark(kStyleXfs + 1);
  w.counted(kCellXfs, book.format_count());
  for (uint32_t i = 0; i < book.format_count(); ++i) xf(0, find_builtin_format(book.format(static_cast<uint16_t>(i)), &id) ? id : i ? 163 + i : 0);
  w.mark(kCellXfs + 1);
  w.counted(kCellStyles, 1);
  (void)w.begin(kCellStyle);
  o.u32(0);
  o.u16(1);
  o.u8(0);
  o.u8(0xFF);
  w.string("Normal");
  w.end();
  w.mark(kCellStyles + 1);
  w.counted(kDxfs, 0);
  w.mark(kDxfs + 1);
  w.begin(kTableStyles).u32(0);
  w.string("TableStyleMedium9");
  w.string("PivotStyleLight16");
  w.end();
  w.mark(kTableStyles + 1);
  w.mark(kStyles + 1);
}

}  // namespace

bool looks_like_xlsb(ConstByteView data) {
  const StringView bytes(data);
  return bytes.starts_with(StringView("PK\x03\x04", 4)) && bytes.find("xl/workbook.bin") != StringView::npos;
}

Status read_xlsb(ConstByteView data, Workbook* book, FileReport* report) { return XlsbReader(data, book, report).read(); }

Status write_xlsb(Workbook& book, ByteBuffer* out) {
  allocators::IAllocator& allocator = book.allocator();
  ZipWriter zip(allocator, out);
  String text(allocator), name(allocator);
  TextOut x(&text);
  const uint32_t sheets = book.sheet_count();
  x << kPackageHead << "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Default Extension=\"bin\" ContentType=\"application/vnd.ms-excel.sheet.binary.macroEnabled.main\"/>"
    << "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/><Default Extension=\"xml\" ContentType=\"application/xml\"/>";
  for (uint32_t i = 0; i < sheets; ++i) (x << "<Override PartName=\"/xl/worksheets/sheet").uint(i + 1) << ".bin\" ContentType=\"application/vnd.ms-excel.worksheet\"/>";
  x << "<Override PartName=\"/xl/styles.bin\" ContentType=\"application/vnd.ms-excel.styles\"/><Override PartName=\"/xl/sharedStrings.bin\" ContentType=\"application/vnd.ms-excel.sharedStrings\"/></Types>";
  if (!x.ok() || !zip.add("[Content_Types].xml", text.view().bytes())) [[unlikely]] return Status::OutOfMemory;
  text.clear();
  x << kPackageHead << "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"><Relationship Id=\"rId1\" Type=\"" << kRelations << "/officeDocument\" Target=\"xl/workbook.bin\"/></Relationships>";
  if (!x.ok() || !zip.add("_rels/.rels", text.view().bytes())) [[unlikely]] return Status::OutOfMemory;
  text.clear();
  x << kPackageHead << "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
  for (uint32_t i = 0; i < sheets; ++i) ((x << "<Relationship Id=\"rId").uint(i + 1) << "\" Type=\"" << kRelations << "/worksheet\" Target=\"worksheets/sheet").uint(i + 1) << ".bin\"/>";
  (x << "<Relationship Id=\"rId").uint(sheets + 1) << "\" Type=\"" << kRelations << "/styles\" Target=\"styles.bin\"/>";
  (x << "<Relationship Id=\"rId").uint(sheets + 2) << "\" Type=\"" << kRelations << "/sharedStrings\" Target=\"sharedStrings.bin\"/></Relationships>";
  if (!x.ok() || !zip.add("xl/_rels/workbook.bin.rels", text.view().bytes())) [[unlikely]] return Status::OutOfMemory;

  // The sheets first: they say which names the workbook has to list.
  Links links(book);
  PartWriter strings(allocator);
  uint32_t string_count = 0;
  for (uint32_t i = 0; i < sheets; ++i) {
    PartWriter part(allocator);
    name.clear();
    if (!write_sheet(part, strings, &string_count, book, i, links) || !name.append("xl/worksheets/sheet") || !name.append_uint(i + 1) || !name.append(".bin") || !zip.add(name.view(), part.part().view())) [[unlikely]]
      return Status::OutOfMemory;
  }
  PartWriter w(allocator);
  BytesOut& o = w.begin(kBook);
  w.end();
  (void)w.begin(kBookProperties);
  o.u32(0);
  o.u32(0);
  o.u32(0);
  w.end();
  w.mark(kBookViews);
  (void)w.begin(kBookView);
  const uint32_t window[] = {0, 0, 28800, 17000, 600, 0, book.active()};
  for (const uint32_t v : window) o.u32(v);
  o.u8(0x78);
  w.end();
  w.mark(kBookViews + 1);
  w.mark(kSheets);
  for (uint32_t i = 0; i < sheets; ++i) {
    (void)w.begin(kSheetEntry);
    o.u32(0);
    o.u32(i + 1);
    text.clear();
    x << "rId";
    x.uint(i + 1);
    w.string(text.view());
    w.string(book.sheet_name(i));
    w.end();
  }
  w.mark(kSheets + 1);
  if (links.uses_links) {
    w.mark(kExternals);
    w.mark(kExternalSelf);
    w.begin(kExternalSheets).u32(sheets);
    for (uint32_t i = 0; i < sheets; ++i) o.u32(0), o.u32(i), o.u32(i);
    w.end();
    w.mark(kExternals + 1);
  }
  for (const Links::Name& n : links.names.view()) {
    bool worksheet = false;
    const bool future = n.function && is_future_function(n.text.view(), &worksheet);
    text.clear();
    if (future) x << (worksheet ? "_xlfn._xlws." : "_xlfn.");
    x << n.text.view();
    w.begin(kDefinedName).u32(n.function ? (future ? 0x2000B : 0x0B) : 0);
    o.u8(0);
    o.u32(0xFFFFFFFF);
    w.string(text.view());
    static constexpr uint8_t kNoName[2] = {0x1C, 0x1D};   // (what it stands for is not known here: for a function only its name counts)
    write_formula(o, ConstByteView(kNoName), ConstByteView());
    for (uint32_t i = 0; i < (n.function ? 5u : 1u); ++i) o.u32(0xFFFFFFFF);
    w.end();
  }
  (void)w.begin(kCalculation);
  o.u32(0);
  o.u32(1);
  o.u32(100);
  o.f64(0.001);
  o.u32(1);
  o.u16(0x6B);   // (worked out again in full when it is opened)
  w.end();
  w.mark(kBook + 1);
  if (!w.ok() || !x.ok() || !zip.add("xl/workbook.bin", w.part().view())) [[unlikely]] return Status::OutOfMemory;
  PartWriter styles(allocator), table(allocator);
  write_styles(styles, book);
  if (!styles.ok() || !zip.add("xl/styles.bin", styles.part().view())) [[unlikely]] return Status::OutOfMemory;
  BytesOut& counts = table.begin(kStrings);
  counts.u32(string_count);   // how many there are, and how many different ones
  counts.u32(string_count);
  table.end();
  strings.mark(kStrings + 1);
  if (!table.ok() || !strings.ok() || !table.part().append(strings.part().view()) || !zip.add("xl/sharedStrings.bin", table.part().view()) || !zip.finish()) [[unlikely]] return Status::OutOfMemory;
  return Status::Ok;
}

}  // namespace spreadsheet
