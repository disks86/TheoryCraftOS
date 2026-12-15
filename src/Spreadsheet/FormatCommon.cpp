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

#include "Spreadsheet/FormatCommon.hpp"

#include "Dom/LegacyEncodings.hpp"
#include "Script/Number.hpp"
#include "Spreadsheet/Formula.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/DosCodePages.hpp"

namespace spreadsheet {

bool Loader::put(Sheet& sheet, uint32_t column, uint32_t row, const CellContent& content) {
  if (!ok()) return false;
  if (column >= kColumns || row >= kRows) {
    if (report_) ++report_->dropped;
    return true;
  }
  text_ += content.text.size() + content.formula.size();
  // (an array formula takes all its cells at once)
  const CellRange& range = content.range;
  const bool fills = content.array && !content.formula.empty() && range.begins_at(column, row) && range.c1 >= range.c0 && range.r1 >= range.r0;
  cells_ += fills ? range.count() : 1;
  if (cells_ > kMaxCells || text_ > kMaxTextBytes) [[unlikely]] return fail(Status::TooLarge);
  return need(sheet.load(column, row, content));
}

bool Loader::number(Sheet& sheet, uint32_t column, uint32_t row, double value, uint16_t format) {
  CellContent content;
  content.kind = ValueKind::Number;
  content.number = value;
  content.format = format;
  return put(sheet, column, row, content);
}

bool Loader::text(Sheet& sheet, uint32_t column, uint32_t row, StringView value, uint16_t format) {
  if (value.empty()) return ok();
  CellContent content;
  content.kind = ValueKind::Text;
  content.text = value;
  content.format = format;
  return put(sheet, column, row, content);
}

Sheet* Loader::add_sheet(StringView name) {
  if (!ok()) return nullptr;
  Sheet* sheet = book_.add_sheet(name);
  if (!sheet) (void)fail(book_.sheet_count() >= Workbook::kMaxSheets ? Status::TooLarge : Status::OutOfMemory);
  return sheet;
}

bool cell_for_file(Sheet& sheet, uint32_t column, uint32_t row, String* scratch, CellContent* out) {
  if (!sheet.content(column, row, out)) [[unlikely]] return false;
  if (!out->formula.empty() && !is_portable_formula(scratch->allocator(), out->formula)) {
    out->formula = StringView();
    out->array = false;
    if (out->kind == ValueKind::Error && out->error == ErrorKind::Syntax) {
      if (!scratch->assign(sheet.text(column, row))) [[unlikely]] return false;
      out->kind = ValueKind::Text;
      out->text = scratch->view();
    }
  }
  if (out->kind == ValueKind::Error && (out->error == ErrorKind::Cycle || out->error == ErrorKind::Syntax || out->error == ErrorKind::Pending || out->error == ErrorKind::None)) out->error = ErrorKind::Value;
  return true;
}

bool read_range(StringView text, CellRange* out) {
  uint64_t at = 0;
  Reference ref;
  if (!read_reference(text, &at, &ref) || at != text.size() || !ref.sheet.empty()) return false;
  ref.normalize();
  *out = {ref.c0, ref.r0, ref.c1, ref.r1};
  return true;
}

bool WrittenArrays::has(const CellRange& range) const {
  uint64_t low = 0, high = places_.count();
  while (low < high) {
    const uint64_t mid = (low + high) / 2;
    if (places_[mid] < place(range)) low = mid + 1;
    else high = mid;
  }
  return low < places_.count() && places_[low] == place(range);
}

bool names_a_sheet(StringView formula) {
  for (uint64_t at = 0;;) {
    const FormulaPiece piece = next_piece_of(formula, &at);
    if (piece.kind == FormulaPiece::End) return false;
    if (piece.kind == FormulaPiece::Reference && !piece.reference.sheet.empty()) return true;
  }
}

uint8_t error_code(ErrorKind error) {
  switch (error) {
    case ErrorKind::Null: return 0x00;
    case ErrorKind::DivideByZero: return 0x07;
    case ErrorKind::Reference: return 0x17;
    case ErrorKind::Name: return 0x1D;
    case ErrorKind::Number: return 0x24;
    case ErrorKind::NotAvailable: return 0x2A;
    default: return 0x0F;
  }
}

ErrorKind error_from_code(uint32_t code) {
  switch (code) {
    case 0x00: return ErrorKind::Null;
    case 0x07: return ErrorKind::DivideByZero;
    case 0x17: return ErrorKind::Reference;
    case 0x1D: return ErrorKind::Name;
    case 0x24: return ErrorKind::Number;
    case 0x2A:
    case 0x2B: return ErrorKind::NotAvailable;
    default: return ErrorKind::Value;
  }
}

TextOut& TextOut::number(double value) {
  String text(out_.allocator());
  script::number_to_string(value, &text);
  return *this << text.view();
}

bool append_code_page(String* out, ConstByteView text, uint32_t page) {
  const uint16_t* dos = page == 437 ? util::kCp437 : page == 850 || page == 858 ? util::kCp850 : nullptr;
  if (dos) {
    for (const uint8_t b : text) {
      const uint32_t cp = b < 0x80 ? b : dos[b - 0x80];
      const char bytes[3] = {static_cast<char>(cp < 0x80 ? cp : cp < 0x800 ? 0xC0 | (cp >> 6) : 0xE0 | (cp >> 12)), static_cast<char>(0x80 | (cp < 0x800 ? cp & 0x3F : (cp >> 6) & 0x3F)), static_cast<char>(0x80 | (cp & 0x3F))};
      if (!out->append(StringView(bytes, cp < 0x80 ? 1 : cp < 0x800 ? 2 : 3))) [[unlikely]] return false;
    }
    return true;
  }
  struct Page {
    uint16_t number;
    dom::Encoding encoding;
  };
  using E = dom::Encoding;
  static constexpr Page kPages[] = {{866, E::Ibm866}, {874, E::Windows874}, {932, E::ShiftJis}, {936, E::Gbk}, {949, E::EucKr}, {950, E::Big5}, {1250, E::Windows1250}, {1251, E::Windows1251}, {1252, E::Windows1252},
                                    {1253, E::Windows1253}, {1254, E::Windows1254}, {1255, E::Windows1255}, {1256, E::Windows1256}, {1257, E::Windows1257}, {1258, E::Windows1258}, {10000, E::Macintosh},
                                    {10007, E::XMacCyrillic}, {65001, E::Utf8}};
  E encoding = E::Windows1252;
  for (const Page& p : kPages)
    if (p.number == page) encoding = p.encoding;
  bool ascii = true;
  for (const uint8_t b : text) ascii = ascii && b < 0x80;
  if (ascii) return out->append(StringView(text));
  const uint64_t before = out->size();
  dom::DecoderState state;
  return dom::decode_legacy(encoding, &state, text, true, false, out) && out->size() > before;
}

bool append_in_code_page(ByteBuffer* out, StringView text, uint32_t page, bool* lost) {
  const uint16_t* dos = page == 437 ? util::kCp437 : page == 850 ? util::kCp850 : nullptr;
  ByteBuffer units(out->allocator());
  if (!append_units(&units, text)) [[unlikely]] return false;
  String encoded(out->allocator());
  ByteReader in(units.view());
  while (in.remaining() >= 2) {
    uint32_t cp = in.le16();
    if (cp >= 0xD800 && cp < 0xDC00 && in.remaining() >= 2) {   // (beyond every one of these pages)
      (void)in.skip(2);
      cp = 0x10000;
    }
    if (cp < 0x80) {
      if (!out->put8(static_cast<uint8_t>(cp))) [[unlikely]] return false;
      continue;
    }
    bool found = false;
    if (dos) {
      for (uint32_t k = 0; k < 128 && !found; ++k)
        if (dos[k] == cp) {
          found = true;
          if (!out->put8(static_cast<uint8_t>(0x80 + k))) [[unlikely]] return false;
        }
    } else if (cp < 0x10000) {
      dom::EncoderState state;
      uint32_t unencodable;
      encoded.clear();
      found = dom::encode_code_point(dom::Encoding::Windows1252, &state, cp, &encoded, &unencodable) && !encoded.empty();
      if (found && !out->append(encoded.view().bytes())) [[unlikely]] return false;
    }
    if (found) continue;
    *lost = true;
    if (!out->put8('?')) [[unlikely]] return false;
  }
  return true;
}

bool is_utf8(ConstByteView data) {
  for (uint64_t i = 0; i < data.size();) {
    const uint8_t b = data[i];
    const uint32_t extra = b < 0x80 ? 0 : (b & 0xE0) == 0xC0 && b > 0xC1 ? 1 : (b & 0xF0) == 0xE0 ? 2 : (b & 0xF8) == 0xF0 && b < 0xF5 ? 3 : 9;
    if (extra == 9 || extra >= data.size() - i) return false;
    for (uint32_t k = 1; k <= extra; ++k)
      if ((data[i + k] & 0xC0) != 0x80) return false;
    i += extra + 1;
  }
  return true;
}

bool text_of_file(ConstByteView data, String* out) {
  dom::Encoding encoding = dom::Encoding::Utf8;
  const StringView bytes(data);
  if (bytes.starts_with("\xEF\xBB\xBF")) data = data.subview(3);
  else if (bytes.starts_with("\xFF\xFE")) encoding = dom::Encoding::Utf16Le, data = data.subview(2);
  else if (bytes.starts_with("\xFE\xFF")) encoding = dom::Encoding::Utf16Be, data = data.subview(2);
  else if (!is_utf8(data)) encoding = dom::Encoding::Windows1252;
  if (encoding == dom::Encoding::Utf8 && is_utf8(data)) return out->append(StringView(data));
  dom::DecoderState state;
  return data.size() == 0 || (dom::decode_legacy(encoding, &state, data, true, false, out) && !out->empty());
}

double double_of(uint64_t bits) { return __builtin_bit_cast(double, bits); }
uint64_t bits_of(double value) { return __builtin_bit_cast(uint64_t, value); }

void BytesOut::f64(double v) {
  const uint64_t bits = bits_of(v);
  u32(static_cast<uint32_t>(bits));
  u32(static_cast<uint32_t>(bits >> 32));
}

bool append_units(ByteBuffer* out, StringView text, uint64_t limit) {
  uint64_t i = 0;
  while (i < text.size() && limit > 0) {
    const uint8_t lead = static_cast<uint8_t>(text[i]);
    uint32_t cp = lead, extra = 0;
    if (lead >= 0xF0) cp = lead & 0x07, extra = 3;
    else if (lead >= 0xE0) cp = lead & 0x0F, extra = 2;
    else if (lead >= 0xC0) cp = lead & 0x1F, extra = 1;
    else if (lead >= 0x80) cp = 0xFFFD;
    bool good = extra < text.size() - i;
    for (uint32_t k = 1; good && k <= extra; ++k) {
      const uint8_t c = static_cast<uint8_t>(text[i + k]);
      good = (c & 0xC0) == 0x80;
      cp = (cp << 6) | (c & 0x3F);
    }
    if (!good || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000)) {
      cp = 0xFFFD;
      extra = 0;
    }
    i += extra + 1;
    if (cp >= 0x10000) {
      if (limit < 2) return true;
      limit -= 2;
      if (!out->put16(0xD7C0 + (cp >> 10)) || !out->put16(0xDC00 + (cp & 0x3FF))) [[unlikely]] return false;
    } else {
      --limit;
      if (!out->put16(cp)) [[unlikely]] return false;
    }
  }
  return true;
}

bool attribute(const xml::Reader& reader, StringView name, String* out) {
  StringView raw;
  out->clear();
  return reader.attribute_local(name, &raw) && xml::append_decoded(out, raw);
}

bool attribute_uint(const xml::Reader& reader, StringView name, uint32_t* out) {
  int64_t value;
  if (!reader.attribute_int(name, &value) || value < 0 || value > 0xFFFFFFFFll) return false;
  *out = static_cast<uint32_t>(value);
  return true;
}

bool attribute_number(const xml::Reader& reader, StringView name, double* out) {
  StringView raw;
  return reader.attribute_local(name, &raw) && Sheet::parse_number(raw, out);
}

bool read_part(media::ZipReader& zip, StringView name, ByteBuffer* out) {
  out->clear();
  if (name.starts_with('/')) name = name.substr(1);
  const media::ZipEntry* found = zip.find(name);
  if (!found)
    for (const media::ZipEntry& entry : zip.entries())
      if (entry.name.view().equals_ignore_case(name)) {
        found = &entry;
        break;
      }
  return found && zip.extract(*found, kMaxPartBytes, out);
}

}  // namespace spreadsheet
