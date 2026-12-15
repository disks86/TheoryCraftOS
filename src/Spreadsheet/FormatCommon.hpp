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

// What the readers and writers of the spreadsheet's file formats share: the status they give, putting cells in with limits on what a file may hold,
// getting cells out the way other programs can read them, and building text and binary files without a check after every step.
#pragma once
#include <stdint.h>

#include "Media/Zip.hpp"
#include "Presentation/Xml.hpp"
#include "Spreadsheet/Workbook.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace spreadsheet {

namespace xml = presentation::xml;

enum class Status : uint8_t {
  Ok,
  OutOfMemory,
  TooLarge,      // more than the model or the format holds
  InvalidData,   // damaged, or not a file of that format
  Protected,     // encrypted with a password
};

// What opening a file, or saving one in a format that holds less than a workbook, left out.
struct FileReport {
  uint64_t dropped = 0;    // cells outside the sheet's, or the format's, last column or row
  bool extras = false;     // charts, pictures, pivot tables, comments or macros
  char separator = 0;      // what stands between the cells of a text file that was read
};

// One part of a package or one stream, unpacked.
inline constexpr uint64_t kMaxPartBytes = 256ull << 20;

// Puts cells into a workbook, and says when a file holds more than it may: a small file can unpack to any number of cells.
class Loader {
 public:
  static constexpr uint64_t kMaxCells = 4u << 20;
  static constexpr uint64_t kMaxTextBytes = 256ull << 20;

  Loader(Workbook& book, FileReport* report) : book_(book), report_(report) {}
  Workbook& book() { return book_; }
  // False once the reading should stop; status() says why.
  bool put(Sheet& sheet, uint32_t column, uint32_t row, const CellContent& content);
  bool number(Sheet& sheet, uint32_t column, uint32_t row, double value, uint16_t format = 0);
  bool text(Sheet& sheet, uint32_t column, uint32_t row, StringView value, uint16_t format = 0);
  Sheet* add_sheet(StringView name);
  void extras() { if (report_) report_->extras = true; }
  bool ok() const { return status_ == Status::Ok; }
  Status status() const { return status_; }
  bool fail(Status status) {
    if (status_ == Status::Ok) status_ = status;
    return false;
  }
  // Text must be allocated: `done` is whether that went well.
  bool need(bool done) { return done ? ok() : fail(Status::OutOfMemory); }

 private:
  Workbook& book_;
  FileReport* report_;
  uint64_t cells_ = 0, text_ = 0;
  Status status_ = Status::Ok;
};

// The cell as a file can hold it: a formula other programs could not read (one with a mistake in it, or one that refers into a file that is not
// there any more) is left out, its value stands alone - or its text, if it never had one; errors only this program has become ones every program
// knows. The views are good until the next call with the same `scratch` or a change to the sheet. False if memory ran out.
[[nodiscard]] bool cell_for_file(Sheet& sheet, uint32_t column, uint32_t row, String* scratch, CellContent* out);

// Reads the cells an array formula fills ("A1:B3", "$A$1"). False (and *out stays) if it says something else.
bool read_range(StringView text, CellRange* out);

// The array formulas written so far, for the formats whose other cells of one refer to the first: that may have been left out.
class WrittenArrays {
 public:
  explicit WrittenArrays(allocators::IAllocator& allocator) : places_(allocator) {}
  void clear() { places_.clear(); }
  // In the order of the cells. False if memory ran out.
  [[nodiscard]] bool add(const CellRange& range) { return places_.push_back(place(range)); }
  bool has(const CellRange& range) const;

 private:
  static uint64_t place(const CellRange& range) { return uint64_t{range.r0} << 32 | range.c0; }
  List<uint64_t> places_;
};

// Does the formula name another sheet? (In a file of one sheet only its result can stand.)
bool names_a_sheet(StringView formula);

// The error's number in Excel's binary files, and back.
uint8_t error_code(ErrorKind error);
ErrorKind error_from_code(uint32_t code);

// Text that is being written; the first step that fails (for want of memory) makes every later one do nothing.
class TextOut {
 public:
  explicit TextOut(String* out) : out_(*out) {}
  bool ok() const { return ok_; }
  void fail() { ok_ = false; }
  TextOut& operator<<(StringView text) {
    ok_ = ok_ && out_.append(text);
    return *this;
  }
  TextOut& uint(uint64_t value) {
    ok_ = ok_ && out_.append_uint(value);
    return *this;
  }
  TextOut& number(double value);
  // Character data or an attribute's value, escaped.
  TextOut& escaped(StringView text, bool attribute = true) {
    ok_ = ok_ && xml::append_escaped(&out_, text, attribute);
    return *this;
  }
  TextOut& cell(uint32_t column, uint32_t row) {
    ok_ = ok_ && append_column(&out_, column) && out_.append_uint(uint64_t{row} + 1);
    return *this;
  }
  String& string() { return out_; }

 private:
  String& out_;
  bool ok_ = true;
};

// The same for bytes (all numbers little-endian).
class BytesOut {
 public:
  explicit BytesOut(ByteBuffer* out) : out_(*out) {}
  bool ok() const { return ok_; }
  void fail() { ok_ = false; }
  uint64_t size() const { return out_.size(); }
  void u8(uint32_t v) { ok_ = ok_ && out_.put8(static_cast<uint8_t>(v)); }
  void u16(uint32_t v) { ok_ = ok_ && out_.put16(v); }
  void u32(uint32_t v) { ok_ = ok_ && out_.put32(v); }
  void f64(double v);
  void bytes(ConstByteView v) { ok_ = ok_ && out_.append(v); }
  void zeros(uint64_t n) { ok_ = ok_ && out_.put_zeros(n); }
  void patch16(uint64_t at, uint32_t v) { ok_ = ok_ && out_.patch8(at, static_cast<uint8_t>(v)) && out_.patch8(at + 1, static_cast<uint8_t>(v >> 8)); }
  void patch32(uint64_t at, uint32_t v) { ok_ = ok_ && out_.patch32(at, v); }
  ByteBuffer& buffer() { return out_; }

 private:
  ByteBuffer& out_;
  bool ok_ = true;
};
// Appends text in a Windows, DOS or Macintosh code page (by its number: 1252, 437, 932 ...) as UTF-8. An unknown one reads as 1252. False if memory ran out.
[[nodiscard]] bool append_code_page(String* out, ConstByteView text, uint32_t page);
// Appends UTF-8 text in the code page (437, 850, or 1252 for any other); a character it does not have becomes '?' and sets *lost. False if memory ran out.
[[nodiscard]] bool append_in_code_page(ByteBuffer* out, StringView text, uint32_t page, bool* lost);
// The text of a plain text file as UTF-8: by its byte order mark, else UTF-8 if it is valid, else Windows-1252. False if memory ran out.
[[nodiscard]] bool text_of_file(ConstByteView data, String* out);
bool is_utf8(ConstByteView data);
double double_of(uint64_t bits);
uint64_t bits_of(double value);

// The text as UTF-16LE with whatever is not UTF-8 replaced, so that it never fails but for want of memory. `limit`: at most that many units.
[[nodiscard]] bool append_units(ByteBuffer* out, StringView text, uint64_t limit = ~uint64_t{0});

// --- XML
// The attribute, decoded, by its name without the prefix. False (and *out empty) if it is missing or memory ran out.
bool attribute(const xml::Reader& reader, StringView name, String* out);
bool attribute_uint(const xml::Reader& reader, StringView name, uint32_t* out);
bool attribute_number(const xml::Reader& reader, StringView name, double* out);
// Unpacks a part of a package by its name (a leading '/' does not count, nor does the case of letters). False if it is missing, too large or damaged.
bool read_part(media::ZipReader& zip, StringView name, ByteBuffer* out);

// The program's date (see CellContent) of a file that counts from 1904-01-01.
inline constexpr double k1904Offset = 1462;

}  // namespace spreadsheet
