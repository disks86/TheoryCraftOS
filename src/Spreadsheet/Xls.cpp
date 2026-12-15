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

#include "Spreadsheet/Xls.hpp"

#include "Media/CompoundFile.hpp"
#include "Media/CompoundFileWriter.hpp"
#include "Spreadsheet/BiffFormula.hpp"
#include "Spreadsheet/NumberFormat.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"
#include "Utility/Utf16.hpp"

namespace spreadsheet {

namespace {

enum RecordId : uint16_t {
  kFormula = 0x0006, kEof = 0x000A, kExternSheet = 0x0017, kNameRecord = 0x0018, kNote = 0x001C, kDateMode = 0x0022, kExternName = 0x0023, kFilePass = 0x002F, kFont = 0x0031,
  kContinue = 0x003C, kWindow1 = 0x003D, kCodePage = 0x0042, kObject = 0x005D, kColInfo = 0x007D, kBoundSheet = 0x0085, kMulRk = 0x00BD, kMulBlank = 0x00BE, kRichString = 0x00D6,
  kObProj = 0x00D3, kXf = 0x00E0, kDrawing = 0x00EC, kSst = 0x00FC, kLabelSst = 0x00FD, kSupBook = 0x01AE, kDimensions = 0x0200, kBlank = 0x0201, kNumberCell = 0x0203, kLabel = 0x0204,
  kBoolErr = 0x0205, kStringValue = 0x0207, kArrayFormula = 0x0221, kWindow2 = 0x023E, kTable = 0x0236, kRk = 0x027E, kStyle = 0x0293, kFormat = 0x041E, kSharedFormula = 0x04BC, kBof = 0x0809,
};
constexpr uint32_t kMaxRecord = 8224;
constexpr uint32_t kXlsColumns = 256, kXlsRows = 65536;
constexpr uint32_t kCellXf = 15;   // the first 15 formats of cells are the styles'

bool stream_named(media::CompoundFile& file, const char* name, const media::CompoundEntry** out) {
  uint16_t units[32];
  uint64_t n = 0;
  for (; name[n] != 0 && n < 32; ++n) units[n] = static_cast<uint8_t>(name[n]);
  *out = file.find(ArrayView<const uint16_t>(units).first(n));
  return *out != nullptr;
}

struct Record {
  uint32_t id = 0;
  ConstByteView body;
};

// Goes through the records of a stream.
class Records {
 public:
  explicit Records(ConstByteView stream, uint64_t at = 0) : stream_(stream), at_(at) {}
  bool next(Record* record) {
    ByteReader in(stream_);
    if (!in.seek(at_) || in.remaining() < 4) return false;
    record->id = in.le16();
    const uint32_t size = in.le16();
    record->body = in.take(size < in.remaining() ? size : in.remaining());   // (a file cut short: what there is)
    at_ = in.position();
    return true;
  }
  // The next one, if it is what the last one had no room for.
  bool next_continue(Record* record) {
    const uint64_t before = at_;
    if (next(record) && record->id == kContinue) return true;
    at_ = before;
    return false;
  }
  uint64_t position() const { return at_; }

 private:
  ConstByteView stream_;
  uint64_t at_;
};

class XlsReader final : public IBiffNames {
 public:
  XlsReader(ConstByteView stream, Workbook* book, FileReport* report)
      : allocator_(book->allocator()), stream_(stream), load_(*book, report), book_(*book), sheets_(allocator_), xfs_(allocator_), strings_(allocator_), ends_(allocator_), books_(allocator_), links_(allocator_), names_(allocator_), groups_(allocator_) {}

  Status read() {
    Records records(stream_);
    Record r;
    if (!records.next(&r) || r.id != kBof) return Status::InvalidData;
    ByteReader bof(r.body);
    const uint32_t version = bof.le16(), type = bof.le16();
    if (version != 0x0500 && version != 0x0600) return Status::InvalidData;
    version_ = version == 0x0600 ? Biff::V8 : Biff::V5;
    if (type != 0x0005) {   // a sheet that stands alone
      if (type != 0x0010) return Status::InvalidData;
      if (load_.add_sheet("Sheet1")) read_sheet(0, book_.sheet(0));
      return load_.status();
    }
    globals(records);
    for (const SheetEntry& entry : sheets_.view())
      if (load_.ok() && entry.index >= 0) read_sheet(entry.offset, book_.sheet(static_cast<uint32_t>(entry.index)));
    if (load_.ok() && book_.sheet_count() == 0) return Status::InvalidData;
    if (active_ < sheets_.count() && sheets_[active_].index >= 0) book_.set_active(static_cast<uint32_t>(sheets_[active_].index));
    return load_.status();
  }

  // --- IBiffNames
  bool sheet_at(uint32_t first, uint32_t last, String* out) override {
    return first == last && first < sheets_.count() && sheets_[first].index >= 0 && append_sheet_name(out, book_.sheet_name(static_cast<uint32_t>(sheets_[first].index)));
  }
  bool sheet_of(uint32_t link, String* out) override {
    return link < links_.count() && links_[link].book < books_.count() && books_[links_[link].book]->kind == Book::Own && sheet_at(links_[link].first, links_[link].last, out);
  }
  bool name_at(uint32_t index, String* out) override { return index > 0 && index <= names_.count() && !names_[index - 1].view().empty() && out->append(names_[index - 1].view()); }
  bool extern_name(uint32_t link, uint32_t index, String* out) override {
    uint32_t book = link - 1;
    if (version_ == Biff::V8) {
      if (link >= links_.count()) return false;
      book = links_[link].book;
    } else if (link == 0 || link >= 0x8000) {
      return name_at(index, out);
    }
    if (book >= books_.count() || index == 0) return false;
    const Book& b = *books_[book];
    if (b.kind == Book::Own) return name_at(index, out);
    return b.kind == Book::AddIn && index <= b.names.count() && out->append(b.names[index - 1].view());
  }
  bool text_of(ConstByteView bytes, String* out) override { return append_code_page(out, bytes, code_page_); }

 private:
  struct SheetEntry {
    uint32_t offset;
    int32_t index;   // in the workbook (-1: a chart or a macro sheet)
  };
  struct CustomFormat {
    uint32_t id;
    uint16_t format;
  };
  struct Book {   // what references go to: this workbook, its add-ins, or another file
    enum Kind : uint8_t { Own, AddIn, Other } kind = Other;
    explicit Book(allocators::IAllocator& allocator) : names(allocator) {}
    List<String> names;
  };
  struct Link {
    uint32_t book, first, last;
  };
  struct Group {   // a shared or array formula
    uint32_t row, column;
    uint32_t last_row, last_column;
    uint32_t first_row, first_column;
    bool array;
    ConstByteView tokens, extra;
  };

  // `length` characters of a BIFF8 string whose flags come first.
  bool characters(ByteReader& in, uint32_t length, String* out) {
    const uint32_t flags = in.u8();
    uint32_t runs = 0, more = 0;
    if (flags & 8) runs = in.le16();
    if (flags & 4) more = in.le32();
    const ConstByteView bytes = in.take(uint64_t{length} * (flags & 1 ? 2 : 1));
    (void)in.skip(uint64_t{runs} * 4 + more);
    return append_characters(out, bytes, flags & 1);
  }
  static bool append_characters(String* out, ConstByteView bytes, bool wide) {
    if (wide) return util::append_utf8_from_utf16le(out, bytes);
    for (const uint8_t b : bytes) {
      const char two[2] = {static_cast<char>(0xC0 | (b >> 6)), static_cast<char>(0x80 | (b & 0x3F))};
      if (b < 0x80 ? !out->push_back(static_cast<char>(b)) : !out->append(StringView(two, 2))) [[unlikely]] return false;
    }
    return true;
  }
  bool text(ByteReader& in, uint32_t length, String* out) {
    if (version_ == Biff::V8) return characters(in, length, out);
    return text_of(in.take(length), out);
  }

  void globals(Records& records) {
    List<CustomFormat> custom(allocator_);
    List<Record> late(allocator_);   // defined names: their formulas may refer to names and sheets that come later
    Record r;
    uint32_t depth = 1;
    while (load_.ok() && records.next(&r)) {
      ByteReader in(r.body);
      if (r.id == kBof) ++depth;
      if (r.id == kEof && --depth == 0) break;
      if (depth != 1) continue;
      switch (r.id) {
        case kFilePass: (void)load_.fail(Status::Protected); break;
        case kCodePage: code_page_ = in.le16(); break;
        case kDateMode: from_1904_ = in.le16() == 1; break;
        case kWindow1:
          (void)in.skip(10);
          active_ = in.le16();
          break;
        case kObProj: load_.extras(); break;
        case kFormat: {
          const uint32_t id = in.le16(), length = version_ == Biff::V8 ? in.le16() : in.u8();
          String code(allocator_);
          (void)load_.need(text(in, length, &code));
          if (in.ok()) (void)load_.need(custom.push_back({id, book_.add_format(code.view())}));
          break;
        }
        case kXf: {
          (void)in.skip(2);
          const uint32_t id = in.le16();
          uint16_t format = 0;
          bool found = false;
          for (const CustomFormat& c : custom.view())
            if (c.id == id) format = c.format, found = true;
          if (!found) format = book_.add_format(builtin_format(id));
          (void)load_.need(xfs_.push_back(format));
          break;
        }
        case kBoundSheet: {
          SheetEntry entry{in.le32(), -1};
          (void)in.skip(1);
          const uint32_t type = in.u8(), length = in.u8();
          String name(allocator_);
          if (!load_.need(text(in, length, &name)) || !in.ok()) break;
          if (type == 0 && load_.add_sheet(name.view())) entry.index = static_cast<int32_t>(book_.sheet_count()) - 1;
          if (type != 0) load_.extras();
          (void)load_.need(sheets_.push_back(entry));
          break;
        }
        case kSupBook: {
          const uint32_t count = in.le16(), mark = in.le16();
          (void)count;
          add_book(mark == 0x0401 ? Book::Own : mark == 0x3A01 ? Book::AddIn : Book::Other);
          break;
        }
        case kExternSheet:
          if (version_ == Biff::V8) {
            uint32_t count = in.le16();
            for (;;) {   // (a long list goes on in the next record)
              for (; count > 0 && in.remaining() >= 6; --count) {
                const Link link{in.le16(), in.le16(), in.le16()};
                (void)load_.need(links_.push_back(link));
              }
              Record more;
              if (count == 0 || !load_.ok() || !records.next_continue(&more)) break;
              in = ByteReader(more.body);
            }
          } else {
            const uint32_t length = in.u8(), mark = in.u8();
            add_book(length == 1 && mark == 0x3A ? Book::AddIn : mark == 2 || mark == 3 ? Book::Own : Book::Other);
          }
          break;
        case kExternName: {
          if (books_.count() == 0) break;
          (void)in.skip(6);
          const uint32_t length = in.u8();
          String name(allocator_), plain(allocator_);
          (void)load_.need(text(in, length, &name) && plain.assign(without_prefix(name.view())) && books_[books_.count() - 1]->names.push_back(util::move(plain)));
          break;
        }
        case kNameRecord: (void)load_.need(late.push_back(r)); break;
        case kSst: read_strings(records, r); break;
        default: break;
      }
    }
    read_names(late);
  }

  void add_book(Book::Kind kind) {
    UniquePointer<Book> book = UniquePointer<Book>::make(allocator_, allocator_);
    if (!load_.need(static_cast<bool>(book))) return;
    book->kind = kind;
    (void)load_.need(books_.push_back(util::move(book)));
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
      const uint32_t flags = in.le16();
      (void)in.skip(1);
      const uint32_t length = in.u8(), size = in.le16();
      (void)in.skip(2);
      const uint32_t sheet = in.le16();
      (void)in.skip(4);
      String name(allocator_), plain(allocator_);
      if (!load_.need(text(in, length, &name) && plain.assign(without_prefix(name.view())))) return;
      Meaning m;
      m.tokens = in.take(size);
      m.extra = in.ok() ? in.rest() : ConstByteView();
      m.sheet = sheet;
      m.use = in.ok() && (flags & 0x2E) == 0;   // (no functions, macros and built-in names like the print area)
      if ((flags & 0x20) != 0) plain.clear();
      if (!load_.need(names_.push_back(util::move(plain)) && meanings.push_back(m))) return;
    }
    String meaning(allocator_);
    for (uint64_t i = 0; i < meanings.count() && load_.ok(); ++i) {
      const Meaning& m = meanings[i];
      if (!m.use || m.tokens.size() == 0) continue;
      meaning.clear();
      if (!read_biff_formula(version_, m.tokens, m.extra, 0, 0, *this, &meaning)) continue;
      int32_t own = -1;
      if (m.sheet != 0) {
        if (m.sheet > sheets_.count() || sheets_[m.sheet - 1].index < 0) continue;
        own = sheets_[m.sheet - 1].index;
      }
      (void)load_.need(book_.add_name(names_[i].view(), meaning.view(), own));
    }
  }

  // The shared strings go on over as many records as they need: a string that is cut starts its next part with a new flags byte.
  void read_strings(Records& records, Record r) {
    ByteReader in(r.body);
    (void)in.skip(4);
    uint32_t count = in.le32();
    auto more = [&] {
      if (!records.next_continue(&r)) return false;
      in = ByteReader(r.body);
      return true;
    };
    auto skip = [&](uint64_t bytes) {
      while (bytes > 0) {
        const uint64_t now = bytes < in.remaining() ? bytes : in.remaining();
        (void)in.skip(now);
        bytes -= now;
        if (bytes > 0 && !more()) return false;
      }
      return true;
    };
    ByteBuffer units(allocator_);
    for (; count > 0 && load_.ok(); --count) {
      if (in.at_end() && !more()) return;
      if (in.remaining() < 3) return;
      uint32_t length = in.le16(), flags = in.u8(), runs = 0, extra = 0;
      if (flags & 8) runs = in.le16();
      if (flags & 4) extra = in.le32();
      if (!in.ok()) return;
      units.clear();
      while (length > 0) {
        if (in.at_end()) {
          if (!more()) break;
          flags = in.u8();
          if (in.at_end()) break;
        }
        const uint64_t width = flags & 1 ? 2 : 1, room = in.remaining() / width, now = length < room ? length : room;
        if (now == 0) return;
        const ConstByteView bytes = in.take(now * width);
        if (width == 2) (void)load_.need(units.append(bytes));
        else for (const uint8_t b : bytes) (void)load_.need(units.put16(b));
        length -= static_cast<uint32_t>(now);
      }
      if (!load_.need(util::append_utf8_from_utf16le(&strings_, units.view()) && ends_.push_back(strings_.size()))) return;
      if (strings_.size() > Loader::kMaxTextBytes) [[unlikely]] {
        (void)load_.fail(Status::TooLarge);
        return;
      }
      if (!skip(uint64_t{runs} * 4 + extra)) return;
    }
  }

  // The shared and array formulas of the sheet, ahead of the cells that refer to them.
  void collect_groups(uint64_t offset) {
    groups_.clear();
    Records records(stream_, offset);
    Record r;
    uint32_t depth = 0, row = 0, column = 0;
    while (load_.ok() && records.next(&r)) {
      if (r.id == kBof) ++depth;
      if (r.id == kEof && (depth == 0 || --depth == 0)) return;
      if (depth != 1) continue;
      ByteReader in(r.body);
      if ((r.id & 0xF0FF) == kFormula) row = in.le16(), column = in.le16();
      if (r.id != kSharedFormula && r.id != kArrayFormula) continue;
      Group g;
      g.row = row;
      g.column = column;
      g.first_row = in.le16(), g.last_row = in.le16(), g.first_column = in.u8(), g.last_column = in.u8();
      g.array = r.id == kArrayFormula;
      if (g.array) g.row = g.first_row, g.column = g.first_column;
      (void)in.skip(g.array ? 6 : 2);
      const uint32_t size = in.le16();
      g.tokens = in.take(size);
      if (!in.ok()) continue;
      g.extra = in.rest();
      // Kept in the order of their cells, which is nearly always the one they come in.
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

  uint16_t format_of(uint32_t xf) const { return xf < xfs_.count() ? xfs_[xf] : uint16_t{0}; }

  bool number(Sheet& sheet, uint32_t column, uint32_t row, uint32_t xf, double value) {
    const uint16_t format = format_of(xf);
    return load_.number(sheet, column, row, dated(value, format), format);
  }
  double dated(double value, uint16_t format) const {
    if (!from_1904_) return value;
    const FormatKind kind = format_kind(book_.format(format));
    return kind == FormatKind::Date || kind == FormatKind::DateTime ? value + k1904Offset : value;
  }

  void read_sheet(uint64_t offset, Sheet& sheet) {
    collect_groups(offset);
    Records records(stream_, offset);
    Record r;
    uint32_t depth = 0;
    String value(allocator_), formula(allocator_), waiting_formula(allocator_);
    CellContent waiting;   // a formula whose text result comes in the next record
    uint32_t waiting_column = 0, waiting_row = 0;
    bool waits = false;
    auto flush = [&] {
      if (waits) (void)load_.put(sheet, waiting_column, waiting_row, waiting);
      waits = false;
    };
    if (!records.next(&r) || r.id != kBof) return;
    depth = 1;
    while (load_.ok() && records.next(&r)) {
      if (r.id == kBof) {
        ++depth;
        load_.extras();   // a chart
      }
      if (r.id == kEof && --depth == 0) break;
      if (depth != 1) continue;
      ByteReader in(r.body);
      const bool cell = r.id == kBlank || r.id == kNumberCell || r.id == kLabel || r.id == kRichString || r.id == kBoolErr || r.id == kRk || r.id == kMulRk || r.id == kMulBlank || r.id == kLabelSst || (r.id & 0xF0FF) == kFormula;
      uint32_t row = 0, column = 0, xf = 0;
      if (cell) {
        flush();
        row = in.le16();
        column = in.le16();
        if (r.id != kMulRk && r.id != kMulBlank) xf = in.le16();
        if (!in.ok()) continue;
      }
      switch (r.id) {
        case kObject:
        case kDrawing:
        case kNote: load_.extras(); break;
        case kFilePass: (void)load_.fail(Status::Protected); break;
        case kColInfo: {
          const uint32_t first = in.le16(), last = in.le16(), width = in.le16();
          if (!in.ok() || width == 0 || last < first || last - first > 200) break;
          for (uint32_t c = first; c <= last && c < kXlsColumns; ++c) (void)load_.need(sheet.set_column_width(c, (width * 7 + 128) / 256));
          break;
        }
        case kBlank: put_blank(sheet, column, row, xf); break;
        case kMulBlank:
          while (in.remaining() >= 4) put_blank(sheet, column++, row, in.le16());
          break;
        case kNumberCell: {
          const double v = double_of(in.le64());
          if (in.ok()) (void)number(sheet, column, row, xf, v);
          break;
        }
        case kRk: {
          const uint32_t rk = in.le32();
          if (in.ok()) (void)number(sheet, column, row, xf, number_of_rk(rk));
          break;
        }
        case kMulRk:
          while (load_.ok() && in.remaining() >= 8) {
            xf = in.le16();
            (void)number(sheet, column++, row, xf, number_of_rk(in.le32()));
          }
          break;
        case kBoolErr: {
          CellContent content;
          content.format = format_of(xf);
          const uint32_t v = in.u8();
          if (in.u8()) content.kind = ValueKind::Error, content.error = error_from_code(v);
          else content.kind = ValueKind::Boolean, content.number = v != 0;
          if (in.ok()) (void)load_.put(sheet, column, row, content);
          break;
        }
        case kLabel:
        case kRichString: {
          const uint32_t length = in.le16();
          value.clear();
          (void)load_.need(text(in, length, &value));
          (void)load_.text(sheet, column, row, value.view(), format_of(xf));
          break;
        }
        case kLabelSst: {
          const uint32_t index = in.le32();
          if (!in.ok() || index >= ends_.count()) break;
          const uint64_t start = index ? ends_[index - 1] : 0;
          (void)load_.text(sheet, column, row, strings_.view().substr(start, ends_[index] - start), format_of(xf));
          break;
        }
        case kStringValue:
          if (waits) {
            const uint32_t length = in.le16();
            value.clear();
            (void)load_.need(version_ == Biff::V8 ? long_string(records, in, length, &value) : text(in, length, &value));
            waiting.kind = ValueKind::Text;
            waiting.text = value.view();
            flush();
          }
          break;
        case kWindow2: break;
        default: {
          if ((r.id & 0xF0FF) != kFormula) break;
          const ConstByteView result = in.take(8);
          (void)in.skip(6);
          const uint32_t size = in.le16();
          const ConstByteView tokens = in.take(size);
          if (!in.ok()) break;
          CellContent content;
          content.format = format_of(xf);
          bool text_follows = false;
          if (result[6] == 0xFF && result[7] == 0xFF) {
            const uint32_t v = result[2];
            if (result[0] == 1) content.kind = ValueKind::Boolean, content.number = v != 0;
            else if (result[0] == 2) content.kind = ValueKind::Error, content.error = error_from_code(v);
            else content.kind = ValueKind::Text, text_follows = result[0] == 0;
          } else {
            ByteReader bits(result);
            content.kind = ValueKind::Number;
            content.number = dated(double_of(bits.le64()), content.format);
          }
          formula.clear();
          (void)cell_formula(tokens, in.rest(), column, row, &formula, &content);
          content.formula = formula.view();
          if (!text_follows) {
            (void)load_.put(sheet, column, row, content);
            break;
          }
          if (!load_.need(waiting_formula.assign(formula.view()))) break;
          waiting = content;
          waiting.formula = waiting_formula.view();
          waiting_column = column;
          waiting_row = row;
          waits = true;
          break;
        }
      }
    }
    flush();
  }

  // The text of a formula's result, which may go on in further records.
  bool long_string(Records& records, ByteReader in, uint32_t length, String* out) {
    uint32_t flags = in.u8();
    ByteBuffer units(allocator_);
    Record r;
    while (length > 0) {
      const uint64_t width = flags & 1 ? 2 : 1, room = in.remaining() / width, now = length < room ? length : room;
      const ConstByteView bytes = in.take(now * width);
      if (width == 2) {
        if (!units.append(bytes)) [[unlikely]] return false;
      } else {
        for (const uint8_t b : bytes)
          if (!units.put16(b)) [[unlikely]] return false;
      }
      length -= static_cast<uint32_t>(now);
      if (length == 0 || !records.next_continue(&r)) break;
      in = ByteReader(r.body);
      flags = in.u8();
    }
    return util::append_utf8_from_utf16le(out, units.view());
  }

  bool cell_formula(ConstByteView tokens, ConstByteView extra, uint32_t column, uint32_t row, String* out, CellContent* content) {
    if (tokens.size() == 5 && tokens[0] == 0x01) {   // the formula of a group
      ByteReader in(tokens.subview(1));
      const uint32_t r = in.le16(), c = in.le16();
      const Group* g = group_at(r, c);
      if (!g || row < g->first_row || row > g->last_row || column < g->first_column || column > g->last_column) return false;
      if (g->array && (row != g->first_row || column != g->first_column)) return false;   // (the array's other cells have their values)
      const bool done = read_biff_formula(version_, g->tokens, g->extra, column, row, *this, out);
      content->array = done && g->array;
      content->range = {g->first_column, g->first_row, g->last_column, g->last_row};
      if (!done) out->clear();
      return done;
    }
    if (read_biff_formula(version_, tokens, extra, column, row, *this, out)) return true;
    out->clear();
    return false;
  }

  void put_blank(Sheet& sheet, uint32_t column, uint32_t row, uint32_t xf) {
    CellContent content;
    content.format = format_of(xf);
    if (content.format != 0) (void)load_.put(sheet, column, row, content);
  }

  allocators::IAllocator& allocator_;
  ConstByteView stream_;
  Loader load_;
  Workbook& book_;
  Biff version_ = Biff::V8;
  uint32_t code_page_ = 1252;
  uint32_t active_ = 0;
  bool from_1904_ = false;
  List<SheetEntry> sheets_;
  List<uint16_t> xfs_;
  String strings_;
  List<uint64_t> ends_;
  List<UniquePointer<Book>> books_;
  List<Link> links_;
  List<String> names_;
  List<Group> groups_;
};

// --- Writing

// Builds records; one that is longer than a record may be goes on in CONTINUE records (the caller says where text may be cut).
class RecordWriter {
 public:
  explicit RecordWriter(ByteBuffer* out) : out_(out) {}
  BytesOut& begin(uint32_t id) {
    out_.u16(id);
    out_.u16(0);
    start_ = out_.size();
    return out_;
  }
  void end() { out_.patch16(start_ - 2, static_cast<uint32_t>(out_.size() - start_)); }
  uint64_t room() const { return kMaxRecord - (out_.size() - start_); }
  void go_on() {
    end();
    (void)begin(kContinue);
  }
  // Characters (UTF-16) that may go on in the next record, each part with its flags.
  void characters(ConstByteView units) {
    bool wide = false;
    for (uint64_t i = 1; i < units.size(); i += 2) wide = wide || units[i] != 0;
    out_.u8(wide);
    uint64_t at = 0;
    while (at < units.size()) {
      const uint64_t width = wide ? 2 : 1;
      uint64_t now = room() / width, left = (units.size() - at) / 2;
      if (now == 0) {
        go_on();
        out_.u8(wide);
        continue;
      }
      now = now < left ? now : left;
      if (wide) out_.bytes(units.subview(at, now * 2));
      else for (uint64_t i = 0; i < now; ++i) out_.u8(units[at + 2 * i]);
      at += now * 2;
    }
  }
  // A short string: its length (in one byte or two), flags and characters.
  void string(StringView text, uint32_t limit, bool short_length) {
    ByteBuffer units(out_.buffer().allocator());
    if (!append_units(&units, text, limit)) [[unlikely]] out_.fail();
    if (short_length) out_.u8(static_cast<uint32_t>(units.size() / 2));
    else out_.u16(static_cast<uint32_t>(units.size() / 2));
    characters(units.view());
  }
  BytesOut& out() { return out_; }

 private:
  BytesOut out_;
  uint64_t start_ = 0;
};

class Links final : public IBiffLinks {
 public:
  explicit Links(Workbook& book) : book_(book), add_ins(book.allocator()), names(book.allocator()) {}
  struct Name {
    explicit Name(allocators::IAllocator& allocator) : text(allocator) {}
    String text;
    bool function = false;
  };

  bool link_sheet(StringView written, uint32_t* link) override {
    String plain(book_.allocator());
    if (!append_unquoted_sheet(&plain, written)) [[unlikely]] return fail();
    uses_links = true;
    return book_.find_sheet(plain.view(), link) != nullptr;   // (each sheet's link has the sheet's number)
  }
  bool link_name(StringView name, bool function, uint32_t* index) override { return number_of(names, name, function, index); }
  bool link_add_in(StringView name, uint32_t* link, uint32_t* index) override {
    uses_links = true;
    *link = book_.sheet_count();
    return number_of(add_ins, name, true, index);
  }
  bool ok() const { return ok_; }

 private:
  bool number_of(List<Name>& list, StringView name, bool function, uint32_t* index) {
    for (uint64_t i = 0; i < list.count(); ++i)
      if (list[i].function == function && list[i].text.view().equals_ignore_case(name)) {
        *index = static_cast<uint32_t>(i + 1);
        return true;
      }
    if (list.count() >= 4096 || name.size() > 200) return false;
    Name fresh(book_.allocator());
    fresh.function = function;
    if (!fresh.text.assign(name) || !list.push_back(util::move(fresh))) [[unlikely]] return fail();
    *index = static_cast<uint32_t>(list.count());
    return true;
  }
  bool fail() { return ok_ = false; }
  Workbook& book_;
  bool ok_ = true;

 public:
  List<Name> add_ins, names;
  bool uses_links = false;
};

void write_bof(RecordWriter& w, uint32_t type) {
  BytesOut& o = w.begin(kBof);
  o.u16(0x0600);
  o.u16(type);
  o.u16(0x0DBB);
  o.u16(0x07CC);
  o.u32(0);
  o.u32(0x0600);
  w.end();
}

}  // namespace

bool looks_like_xls(allocators::IAllocator& allocator, ConstByteView data) {
  const StringView bytes(data);
  if (bytes.starts_with(StringView("\x09\x08", 2)) && data.size() > 8 && data[4] == 0 && (data[5] == 5 || data[5] == 6)) return true;
  if (!bytes.starts_with("\xD0\xCF\x11\xE0")) return false;
  media::MemoryZipSource source(data);
  media::CompoundFile file(allocator, source);
  const media::CompoundEntry* entry;
  return file.open() && (stream_named(file, "Workbook", &entry) || stream_named(file, "Book", &entry));
}

bool is_encrypted_package(allocators::IAllocator& allocator, ConstByteView data) {
  media::MemoryZipSource source(data);
  media::CompoundFile file(allocator, source);
  const media::CompoundEntry* entry;
  return StringView(data).starts_with("\xD0\xCF\x11\xE0") && file.open() && stream_named(file, "EncryptedPackage", &entry);
}

Status read_xls(ConstByteView data, Workbook* book, FileReport* report) {
  if (!StringView(data).starts_with("\xD0\xCF\x11\xE0")) return XlsReader(data, book, report).read();
  media::MemoryZipSource source(data);
  media::CompoundFile file(book->allocator(), source);
  if (!file.open()) return Status::InvalidData;
  const media::CompoundEntry* entry;
  ByteBuffer stream(book->allocator());
  if (!stream_named(file, "Workbook", &entry) && !stream_named(file, "Book", &entry)) return Status::InvalidData;
  if (!file.read_stream(*entry, kMaxPartBytes, &stream)) return Status::InvalidData;
  return XlsReader(stream.view(), book, report).read();
}

Status write_xls(Workbook& book, ByteBuffer* out, FileReport* report) {
  allocators::IAllocator& allocator = book.allocator();
  ByteBuffer sheets(allocator), globals(allocator), tokens(allocator), extra(allocator), units(allocator);
  List<uint64_t> offsets(allocator);
  // The sheets first: they say which names and strings the workbook's own part lists.
  Links links(book);
  ByteBuffer strings(allocator);
  List<uint64_t> string_ends(allocator);
  String scratch(allocator);
  WrittenArrays arrays(allocator);
  RecordWriter w(&sheets);
  bool memory = true;
  for (uint32_t i = 0; i < book.sheet_count(); ++i) {
    Sheet& sheet = book.sheet(i);
    if (!offsets.push_back(sheets.size())) [[unlikely]] return Status::OutOfMemory;
    write_bof(w, 0x0010);
    arrays.clear();
    for (uint32_t c = 0; c < sheet.width_count() && c < kXlsColumns; ++c) {
      const uint32_t width = sheet.column_width(c);
      if (width == 0) continue;
      BytesOut& o = w.begin(kColInfo);
      o.u16(c);
      o.u16(c);
      o.u16(width * 256 / 7 < 65280 ? (width * 256 + 3) / 7 : 65280);
      o.u16(kCellXf);
      o.u16(2);
      o.u16(0);
      w.end();
    }
    uint32_t columns = 0, rows = 0;
    sheet.used_extent(&columns, &rows);
    BytesOut& d = w.begin(kDimensions);
    d.u32(0);
    d.u32(rows < kXlsRows ? rows : kXlsRows);
    d.u16(0);
    d.u16(columns < kXlsColumns ? columns : kXlsColumns);
    d.u16(0);
    w.end();
    for (uint32_t c = 0, r = 0; sheet.next_cell(&c, &r); ++c) {
      if (c >= kXlsColumns || r >= kXlsRows) {
        if (report) ++report->dropped;
        continue;
      }
      CellContent cell;
      if (!cell_for_file(sheet, c, r, &scratch, &cell)) [[unlikely]] return Status::OutOfMemory;
      bool failed = false;
      const bool formula = !cell.formula.empty() && write_biff_formula(Biff::V8, cell.formula, cell.array, links, &tokens, &extra, &failed);
      if (failed || !links.ok() || (formula && cell.array && !arrays.add(cell.range))) [[unlikely]] return Status::OutOfMemory;
      const bool part = cell.array && cell.formula.empty() && arrays.has(cell.range);   // of an array formula that begins in another cell
      auto head = [&](uint32_t id) -> BytesOut& {
        BytesOut& o = w.begin(id);
        o.u16(r);
        o.u16(c);
        o.u16(cell.format < 4000 ? kCellXf + cell.format : kCellXf);
        return o;
      };
      if (formula || part) {
        BytesOut& o = head(kFormula);
        if (cell.kind == ValueKind::Number) o.f64(cell.number);
        else {
          o.u16(cell.kind == ValueKind::Text ? (cell.text.empty() ? 3 : 0) : cell.kind == ValueKind::Boolean ? 1 : cell.kind == ValueKind::Error ? 2 : 3);
          o.u16(cell.kind == ValueKind::Boolean ? cell.number != 0 : cell.kind == ValueKind::Error ? error_code(cell.error) : 0);
          o.u16(0);
          o.u16(0xFFFF);
        }
        o.u16(0);
        o.u32(0);
        if (cell.array) {   // where the formula is; it follows the first of its cells (what lies outside the format's cells is left out)
          o.u16(5);
          o.u8(0x01);
          o.u16(cell.range.r0);
          o.u16(cell.range.c0);
        }
        if (cell.array && formula) {
          w.end();
          (void)w.begin(kArrayFormula);
          o.u16(cell.range.r0);
          o.u16(cell.range.r1 < kXlsRows ? cell.range.r1 : kXlsRows - 1);
          o.u8(cell.range.c0);
          o.u8(cell.range.c1 < kXlsColumns ? cell.range.c1 : kXlsColumns - 1);
          o.u16(0);
          o.u32(0);
        }
        if (formula) {
          o.u16(static_cast<uint32_t>(tokens.size()));
          o.bytes(tokens.view());
        }
        ConstByteView rest = formula ? extra.view() : ConstByteView();
        while (rest.size() > w.room()) {
          const uint64_t now = w.room();
          o.bytes(rest.first(now));
          rest = rest.subview(now);
          w.go_on();
        }
        o.bytes(rest);
        w.end();
        if (cell.kind == ValueKind::Text && !cell.text.empty()) {
          (void)w.begin(kStringValue);
          w.string(cell.text, 32767, false);
          w.end();
        }
        continue;
      }
      switch (cell.kind) {
        case ValueKind::Number: head(kNumberCell).f64(cell.number); break;
        case ValueKind::Boolean:
        case ValueKind::Error: {
          BytesOut& o = head(kBoolErr);
          o.u8(cell.kind == ValueKind::Error ? error_code(cell.error) : cell.number != 0);
          o.u8(cell.kind == ValueKind::Error);
          break;
        }
        case ValueKind::Text:
          memory = memory && append_units(&strings, cell.text, 32767) && string_ends.push_back(strings.size());
          head(kLabelSst).u32(static_cast<uint32_t>(string_ends.count() - 1));
          break;
        default: (void)head(kBlank); break;
      }
      w.end();
    }
    BytesOut& v = w.begin(kWindow2);
    v.u16(i == book.active() ? 0x06B6 : 0x00B6);
    v.u16(0);
    v.u16(0);
    v.u32(0x40);
    v.u16(0);
    v.u16(0);
    v.u32(0);
    w.end();
    (void)w.begin(kEof);
    w.end();
  }
  if (!w.out().ok() || !memory) [[unlikely]] return Status::OutOfMemory;

  RecordWriter g(&globals);
  BytesOut& o = g.out();
  write_bof(g, 0x0005);
  (void)g.begin(kCodePage);
  o.u16(1200);
  g.end();
  (void)g.begin(kWindow1);
  const uint32_t window[] = {0x0168, 0x010E, 0x5C3A, 0x3A98, 0x0038, book.active(), 0, 1, 600};
  for (const uint32_t v : window) o.u16(v);
  g.end();
  (void)g.begin(kDateMode);
  o.u16(0);
  g.end();
  for (uint32_t i = 0; i < 4; ++i) {
    (void)g.begin(kFont);
    o.u16(200);
    o.u16(0);
    o.u16(0x7FFF);
    o.u16(400);
    o.u16(0);
    o.u32(0);
    g.string("Arial", 255, true);
    g.end();
  }
  uint32_t id = 0;
  for (uint32_t i = 1; i < book.format_count(); ++i) {
    const StringView code = book.format(static_cast<uint16_t>(i));
    if (find_builtin_format(code, &id)) continue;
    (void)g.begin(kFormat);
    o.u16(163 + i);
    g.string(code, 255, false);
    g.end();
  }
  for (uint32_t i = 0; i < kCellXf + book.format_count() && i < kCellXf + 4000; ++i) {
    const uint32_t format = i > kCellXf ? i - kCellXf : 0;
    if (!find_builtin_format(book.format(static_cast<uint16_t>(format)), &id)) id = format ? 163 + format : 0;
    (void)g.begin(kXf);
    o.u16(0);
    o.u16(id);
    o.u16(i < kCellXf ? 0xFFF5 : 0x0001);
    o.u8(0x20);
    o.u8(0);
    o.u8(0);
    o.u8(format ? 0x04 : 0);
    o.u32(0);
    o.u32(0);
    o.u16(0x20C0);
    g.end();
  }
  (void)g.begin(kStyle);
  o.u16(0x8000);
  o.u8(0);
  o.u8(0xFF);
  g.end();
  List<uint64_t> places(allocator);   // where each sheet's offset goes
  for (uint32_t i = 0; i < book.sheet_count(); ++i) {
    (void)g.begin(kBoundSheet);
    memory = memory && places.push_back(o.size());
    o.u32(0);
    o.u16(0);
    g.string(book.sheet_name(i), 31, true);
    g.end();
  }
  if (links.uses_links) {
    (void)g.begin(kSupBook);
    o.u16(book.sheet_count());
    o.u16(0x0401);
    g.end();
    if (links.add_ins.count()) {
      (void)g.begin(kSupBook);
      o.u16(1);
      o.u16(0x3A01);
      g.end();
      for (const Links::Name& name : links.add_ins.view()) {
        (void)g.begin(kExternName);
        o.u16(0);
        o.u32(0);
        g.string(name.text.view(), 255, true);
        o.u16(2);
        o.u8(0x1C);
        o.u8(0x17);
        g.end();
      }
    }
    (void)g.begin(kExternSheet);
    o.u16(book.sheet_count() + (links.add_ins.count() != 0));
    for (uint32_t i = 0; i < book.sheet_count(); ++i) o.u16(0), o.u16(i), o.u16(i);
    if (links.add_ins.count()) o.u16(1), o.u16(0xFFFE), o.u16(0xFFFE);
    g.end();
  }
  String prefixed(allocator);
  for (const Links::Name& name : links.names.view()) {
    // What the name stands for is not known here: for a function only its name counts.
    bool worksheet = false;
    prefixed.clear();
    const FunctionInfo* known = find_function(name.text.view());
    const bool future = name.function && (is_future_function(name.text.view(), &worksheet) || (known && known->id >= 380));
    memory = memory && (!future || prefixed.append(worksheet ? "_xlfn._xlws." : "_xlfn.")) && prefixed.append(name.text.view());
    units.clear();
    memory = memory && append_units(&units, prefixed.view(), 255);
    (void)g.begin(kNameRecord);
    o.u16(name.function ? 0x000B : 0);
    o.u8(0);
    o.u8(static_cast<uint32_t>(units.size() / 2));
    o.u16(2);
    o.u16(0);
    o.u16(0);
    o.u32(0);
    g.characters(units.view());
    o.u8(0x1C);
    o.u8(0x1D);
    g.end();
  }
  (void)g.begin(kSst);
  o.u32(static_cast<uint32_t>(string_ends.count()));
  o.u32(static_cast<uint32_t>(string_ends.count()));
  for (uint64_t i = 0; i < string_ends.count(); ++i) {
    const uint64_t start = i ? string_ends[i - 1] : 0;
    const ConstByteView text = strings.view().subview(start, string_ends[i] - start);
    if (g.room() < 5) g.go_on();   // (the length, the flags and the first character stay together)
    o.u16(static_cast<uint32_t>(text.size() / 2));
    g.characters(text);
  }
  g.end();
  (void)g.begin(kEof);
  g.end();
  for (uint32_t i = 0; i < places.count(); ++i) o.patch32(places[i], static_cast<uint32_t>(globals.size() + offsets[i]));
  if (!o.ok() || !memory || !globals.append(sheets.view())) [[unlikely]] return Status::OutOfMemory;
  if (globals.size() < 4096) (void)globals.put_zeros(4096 - globals.size());   // (Excel keeps the stream out of the part for small ones)
  media::CompoundFileWriter file(allocator);
  static constexpr uint8_t kClass[16] = {0x20, 0x08, 0x02, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46};
  file.set_root_class_id(kClass);
  media::CompoundWriteStatus status = file.add_stream("Workbook", globals.view());
  if (status == media::CompoundWriteStatus::Ok) status = file.finish(out);
  return status == media::CompoundWriteStatus::Ok ? Status::Ok : status == media::CompoundWriteStatus::TooLarge ? Status::TooLarge : Status::OutOfMemory;
}

}  // namespace spreadsheet
