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

#include "Spreadsheet/Dbf.hpp"

#include "Script/Number.hpp"
#include "Spreadsheet/NumberFormat.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"

namespace spreadsheet {

namespace {

struct Field {
  char type = 'C';
  uint32_t offset = 0, length = 0, decimals = 0;
};

// The code page the "language driver" byte of the header stands for.
uint32_t code_page_of(uint32_t driver) {
  switch (driver) {
    case 0x01: return 437;
    case 0x02: return 850;
    case 0x03: case 0x57: case 0x58: case 0x59: return 1252;
    case 0x04: return 10000;
    case 0x26: case 0x65: return 866;
    case 0x7A: return 936;
    case 0x7B: case 0x13: return 932;
    case 0x78: case 0x4F: return 950;
    case 0x79: case 0x4E: return 949;
    case 0x7C: return 874;
    case 0xC8: return 1250;
    case 0xC9: return 1251;
    case 0xCA: return 1254;
    case 0xCB: return 1253;
    case 0xCC: return 1257;
    case 0x7D: return 1255;
    case 0x7E: return 1256;
    default: return 1252;
  }
}

uint32_t digits(ConstByteView text, uint64_t at, uint32_t count) {
  uint32_t value = 0;
  for (uint32_t i = 0; i < count; ++i) value = value * 10 + (text[at + i] - '0') % 10u;
  return value;
}

}  // namespace

bool looks_like_dbf(ConstByteView data) {
  if (data.size() < 33) return false;
  const uint8_t version = data[0];
  const bool known = version == 0x02 || version == 0x03 || version == 0x04 || version == 0x05 || version == 0x30 || version == 0x31 || version == 0x32 || version == 0x43 || version == 0x63 || version == 0x83 || version == 0x8B || version == 0xCB || version == 0xF5 || version == 0xFB;
  ByteReader in(data);
  (void)in.skip(8);
  const uint32_t header = in.le16(), record = in.le16();
  return known && data[2] <= 12 && data[3] <= 31 && header >= 33 && header <= data.size() + 1 && record > 0;
}

Status read_dbf(ConstByteView data, Workbook* book, FileReport* report) {
  allocators::IAllocator& allocator = book->allocator();
  Loader load(*book, report);
  if (!looks_like_dbf(data)) return Status::InvalidData;
  ByteReader in(data);
  (void)in.skip(4);
  const uint32_t records = in.le32(), header = in.le16(), size = in.le16();
  (void)in.skip(17);
  const uint32_t page = code_page_of(in.u8());
  Sheet* sheet = load.add_sheet("Sheet1");
  if (!sheet || !in.seek(32)) return sheet ? Status::InvalidData : load.status();
  List<Field> fields(allocator);
  String text(allocator);
  uint32_t offset = 1;   // (the first byte of a record says whether it is deleted)
  uint8_t first = 0;
  while (load.ok() && in.position() + 32 <= header && in.peek_u8(0, &first) && first != 0x0D) {
    const ConstByteView name = in.take(11);
    Field f;
    f.type = static_cast<char>(in.u8());
    (void)in.skip(4);
    f.length = in.u8();
    f.decimals = in.u8();
    (void)in.skip(14);
    if (!in.ok()) return Status::InvalidData;
    if (f.type == 'C') f.length += f.decimals << 8, f.decimals = 0;   // (FoxPro's long text)
    f.offset = offset;
    if (f.length > 65535 - offset) return Status::InvalidData;
    offset += f.length;
    uint64_t end = 0;
    while (end < name.size() && name[end] != 0) ++end;
    text.clear();
    if (!load.need(append_code_page(&text, name.first(end), page))) return load.status();
    (void)load.text(*sheet, static_cast<uint32_t>(fields.count()), 0, text.view().trimmed());
    if (f.type == 'M' || f.type == 'G' || f.type == 'P') load.extras();
    (void)load.need(fields.push_back(f));
  }
  if (load.ok() && (fields.count() == 0 || offset > size)) return Status::InvalidData;
  const uint16_t date = book->add_format("yyyy-mm-dd");
  uint32_t row = 1;
  for (uint32_t i = 0; i < records && load.ok(); ++i) {
    const uint64_t start = uint64_t{header} + uint64_t{i} * size;
    if (start > data.size() || data.size() - start < size) break;   // (cut short: what there is)
    const ConstByteView record = data.subview(start, size);
    if (record[0] == '*') continue;
    for (uint32_t c = 0; c < fields.count() && load.ok(); ++c) {
      const Field& f = fields[c];
      const ConstByteView raw = record.subview(f.offset, f.length);
      const StringView plain = StringView(raw).trimmed();
      ByteReader bits(raw);
      double value = 0;
      switch (f.type) {
        case 'C': {
          uint64_t end = raw.size();
          while (end > 0 && (raw[end - 1] == ' ' || raw[end - 1] == 0)) --end;
          text.clear();
          (void)load.need(append_code_page(&text, raw.first(end), page));
          (void)load.text(*sheet, c, row, text.view());
          break;
        }
        case 'N':
        case 'F':
          if (Sheet::parse_number(plain, &value)) (void)load.number(*sheet, c, row, value);
          break;
        case 'D': {
          bool good = plain.size() == 8;
          for (const char ch : plain) good = good && is_digit(ch);
          if (!good) break;
          DateTime when;
          when.year = static_cast<int32_t>(digits(plain.bytes(), 0, 4));
          when.month = digits(plain.bytes(), 4, 2);
          when.day = digits(plain.bytes(), 6, 2);
          if (when.month >= 1 && when.month <= 12 && when.day >= 1 && when.day <= 31) (void)load.number(*sheet, c, row, serial_of(when), date);
          break;
        }
        case 'L': {
          const char ch = plain.empty() ? '?' : upper(plain[0]);
          if (ch != 'T' && ch != 'Y' && ch != 'F' && ch != 'N') break;
          CellContent content;
          content.kind = ValueKind::Boolean;
          content.number = ch == 'T' || ch == 'Y';
          (void)load.put(*sheet, c, row, content);
          break;
        }
        case 'I':
          value = static_cast<int32_t>(bits.le32());
          if (bits.ok()) (void)load.number(*sheet, c, row, value);
          break;
        case 'B':
        case 'O':
          value = double_of(bits.le64());
          if (bits.ok()) (void)load.number(*sheet, c, row, value);
          break;
        case 'Y':
          value = static_cast<double>(static_cast<int64_t>(bits.le64())) / 10000;
          if (bits.ok()) (void)load.number(*sheet, c, row, value);
          break;
        case 'T':
        case '@': {   // a Julian day and the milliseconds
          const uint32_t day = bits.le32(), time = bits.le32();
          if (bits.ok() && day >= 2415019 && day < 5373485) (void)load.number(*sheet, c, row, day - 2415019.0 + time / 86400000.0, book->add_format("yyyy-mm-dd hh:mm:ss"));
          break;
        }
        default: break;
      }
    }
    ++row;
  }
  return load.status();
}

Status write_dbf(Sheet& sheet, const Workbook& book, ByteBuffer* out, FileReport* report) {
  allocators::IAllocator& allocator = book.allocator();
  uint32_t columns = 0, rows = 0;
  sheet.used_extent(&columns, &rows);
  String scratch(allocator), shown(allocator);
  ByteBuffer encoded(allocator);
  auto lost = [&] { if (report) ++report->dropped; };
  const uint32_t used = columns < 255 ? columns : 255;
  struct Column {
    uint32_t numbers = 0, dates = 0, booleans = 0, texts = 0;
    uint32_t length = 1, decimals = 0, whole = 1;
    char type = 'C';
  };
  List<Column> fields(allocator);
  if (!fields.resize(used ? used : 1)) [[unlikely]] return Status::OutOfMemory;
  // Are the first row's cells names?
  bool names = rows > 1;
  for (uint32_t c = 0; c < used && names; ++c) {
    CellContent cell;
    if (!cell_for_file(sheet, c, 0, &scratch, &cell)) [[unlikely]] return Status::OutOfMemory;
    names = cell.kind == ValueKind::Text;
  }
  const uint32_t top = names ? 1 : 0;
  // A cell's text as the format has it.
  auto text_of = [&](const CellContent& cell, uint32_t c, uint32_t r) {
    shown.clear();
    if (cell.kind == ValueKind::Text) return shown.assign(cell.text);
    if (cell.kind == ValueKind::Error) return true;
    return sheet.display(c, r, &shown);
  };
  auto number_text = [&](double value) {
    shown.clear();
    script::number_to_string(value, &shown);
    if (shown.size() > 19 || shown.view().contains('e')) shown.clear(), script::number_to_fixed(value, 0, &shown);
    if (shown.view().contains('.') && shown.size() > 19) shown.truncate(19);
  };
  for (uint32_t c = 0, r = top; sheet.next_cell(&c, &r); ++c) {
    CellContent cell;
    if (!cell_for_file(sheet, c, r, &scratch, &cell)) [[unlikely]] return Status::OutOfMemory;
    if (cell.kind == ValueKind::Empty) continue;
    if (c >= used) {
      lost();
      continue;
    }
    Column& f = fields[c];
    const FormatKind kind = format_kind(book.format(cell.format));
    if (cell.kind == ValueKind::Number && kind == FormatKind::Date) ++f.dates;
    else if (cell.kind == ValueKind::Number) {
      ++f.numbers;
      number_text(cell.number);
      const uint64_t point = shown.view().find('.');
      const uint32_t whole = static_cast<uint32_t>(point == StringView::npos ? shown.size() : point), decimals = static_cast<uint32_t>(point == StringView::npos ? 0 : shown.size() - point - 1);
      f.whole = whole > f.whole ? whole : f.whole;
      f.decimals = decimals > f.decimals ? decimals : f.decimals;
    } else if (cell.kind == ValueKind::Boolean) ++f.booleans;
    else if (cell.kind == ValueKind::Error) {
      lost();
      continue;
    } else ++f.texts;
    bool unknown = false;
    encoded.clear();
    if (!text_of(cell, c, r) || !append_in_code_page(&encoded, shown.view(), 1252, &unknown)) [[unlikely]] return Status::OutOfMemory;
    f.length = encoded.size() > f.length ? static_cast<uint32_t>(encoded.size()) : f.length;
  }
  uint32_t size = 1;
  for (Column& f : fields.view()) {
    if (f.texts == 0 && f.dates == 0 && f.booleans == 0 && f.numbers) {
      f.type = 'N';
      if (f.whole > 19) f.whole = 19;
      if (f.decimals > 15) f.decimals = 15;
      if (f.whole + 1 + f.decimals > 20) f.decimals = f.whole < 18 ? 19 - f.whole : 0;
      f.length = f.whole + (f.decimals ? 1 + f.decimals : 0);
    } else if (f.texts == 0 && f.numbers == 0 && f.booleans == 0 && f.dates) {
      f.type = 'D', f.length = 8, f.decimals = 0;
    } else if (f.texts == 0 && f.numbers == 0 && f.dates == 0 && f.booleans) {
      f.type = 'L', f.length = 1, f.decimals = 0;
    } else {
      f.type = 'C', f.decimals = 0, f.length = f.length < 254 ? f.length : 254;
    }
    size += f.length;
  }
  out->clear();
  BytesOut o(out);
  const uint32_t count = static_cast<uint32_t>(fields.count());
  o.u8(0x03);
  o.u8(124), o.u8(1), o.u8(1);   // (the day of the last change is not known here: 2024-01-01)
  o.u32(rows > top ? rows - top : 0);
  o.u16(32 + 32 * count + 1);
  o.u16(size);
  o.zeros(17);
  o.u8(0x03);
  o.zeros(2);
  List<String> taken(allocator);
  for (uint32_t c = 0; c < count; ++c) {
    // Ten letters, digits and '_' that no other field has.
    String name(allocator);
    if (names) {
      CellContent cell;
      if (!cell_for_file(sheet, c, 0, &scratch, &cell)) [[unlikely]] return Status::OutOfMemory;
      bool whole = cell.text.size() <= 10;
      for (const char ch : cell.text) {
        const bool plain = is_letter(ch) || is_digit(ch) || ch == '_';
        whole = whole && plain && ch == upper(ch);
        if (name.size() < 10 && (plain || name.size() > 0) && (static_cast<uint8_t>(ch) & 0xC0) != 0x80 && !name.push_back(plain ? upper(ch) : '_')) [[unlikely]] return Status::OutOfMemory;
      }
      if (!whole) lost();
    }
    if (name.empty() && (!name.assign("FIELD") || !name.append_uint(c + 1))) [[unlikely]] return Status::OutOfMemory;
    for (uint32_t n = 2;; ++n) {
      bool free = true;
      for (const String& other : taken.view()) free = free && !other.view().equals(name.view());
      if (free) break;
      String number(allocator);
      if (!number.append_uint(n)) [[unlikely]] return Status::OutOfMemory;
      name.truncate(name.size() + number.size() <= 10 ? name.size() - (n > 2 ? number.size() : 0) : 10 - number.size());
      if (!name.append(number.view())) [[unlikely]] return Status::OutOfMemory;
    }
    o.bytes(name.view().bytes());
    o.zeros(11 - name.size());
    const Column& f = fields[c];
    o.u8(static_cast<uint8_t>(f.type));
    o.zeros(4);
    o.u8(f.length);
    o.u8(f.decimals);
    o.zeros(14);
    if (!taken.push_back(util::move(name))) [[unlikely]] return Status::OutOfMemory;
  }
  o.u8(0x0D);
  for (uint32_t r = top; r < rows; ++r) {
    if (out->size() > kMaxPartBytes) return Status::TooLarge;
    o.u8(' ');
    for (uint32_t c = 0; c < count; ++c) {
      const Column& f = fields[c];
      CellContent cell;
      if (!cell_for_file(sheet, c, r, &scratch, &cell)) [[unlikely]] return Status::OutOfMemory;
      encoded.clear();
      bool unknown = false;
      if (cell.kind == ValueKind::Empty || cell.kind == ValueKind::Error) {
        shown.clear();
      } else if (f.type == 'N') {
        number_text(cell.number);
        const uint64_t point = shown.view().find('.');
        if (point != StringView::npos && shown.size() - point - 1 > f.decimals) shown.clear(), script::number_to_fixed(cell.number, f.decimals, &shown);
        if (shown.size() > f.length) shown.clear(), lost();
      } else if (f.type == 'D') {
        DateTime when;
        shown.clear();
        if (date_of(cell.number, &when)) {
          const uint32_t number = static_cast<uint32_t>(when.year) * 10000 + when.month * 100 + when.day;
          if (!shown.append_uint(number)) [[unlikely]] return Status::OutOfMemory;
        }
      } else if (f.type == 'L') {
        if (!shown.assign(cell.number != 0 ? "T" : "F")) [[unlikely]] return Status::OutOfMemory;
      } else if (!text_of(cell, c, r)) {
        return Status::OutOfMemory;
      }
      if (!append_in_code_page(&encoded, shown.view(), 1252, &unknown)) [[unlikely]] return Status::OutOfMemory;
      if (unknown || encoded.size() > f.length) lost();
      encoded.truncate(f.length);
      const uint64_t pad = f.length - encoded.size();
      for (uint64_t i = 0; f.type == 'N' && i < pad; ++i) o.u8(' ');
      o.bytes(encoded.view());
      for (uint64_t i = 0; f.type != 'N' && i < pad; ++i) o.u8(' ');
    }
  }
  o.u8(0x1A);
  return o.ok() ? Status::Ok : Status::OutOfMemory;
}

}  // namespace spreadsheet
