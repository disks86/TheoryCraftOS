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

// Writes PDF 1.7 files (ISO 32000-1) into memory: the objects of the file, the cross-reference table and the trailer. An application
// builds its pages from the pieces here - Tokens for the syntax of objects and content streams, Writer for the file - and gets the same
// bytes for the same input every time: nothing depends on the clock, and the file's /ID is a hash of its content.
//
//   ByteBuffer file(allocator);
//   pdf::Writer writer(allocator, &file);
//   const uint32_t pages = writer.new_object(), page = writer.new_object(), content = writer.new_object();
//   pdf::Tokens text(...);                 // the page's drawing: "BT /F1 12 Tf 72 720 Td (Hi) Tj ET"
//   writer.stream_object(content, text_bytes, true);
//   writer.page(page, pages, 612, 792, resources, content);
//   writer.page_tree(pages, kids);
//   const uint32_t root = writer.catalog(pages), info = writer.info("Title", "Creator", "Producer");
//   if (writer.finish(root, info) != pdf::Status::Ok) ...
//
// Errors are sticky: a call that fails (memory ran out, a limit was passed, a call out of order) records its status, and later calls do
// nothing; finish() returns it. So a sequence of calls is checked once, at the end.
#pragma once
#include <stdint.h>

#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"

namespace document::pdf {

enum class Status : uint8_t {
  Ok,
  OutOfMemory,
  TooLarge,      // the file or the number of objects would pass its limit
  InvalidData,   // a call out of order (an object written twice, or reserved and never written), or input that is not what it should be
};

// A number written as a decimal fraction: numerator / denominator, rounded to Tokens::kDecimals places (half away from zero), with no
// exponent and no trailing zeros, as PDF's real numbers are written (ISO 32000-1, 7.3.3).
struct Real {
  int64_t numerator = 0;
  int64_t denominator = 1;   // > 0
};

// The tokens of PDF syntax (ISO 32000-1, 7.2 and 7.3) appended to a buffer, with a space between two tokens but none after "[" and
// before "]": "<< /MediaBox [0 0 612 792] >>". Used for the objects of a file and for content streams alike.
class Tokens {
 public:
  static constexpr uint32_t kDecimals = 4;
  static constexpr uint64_t kMaxBytes = 1ull << 30;   // of one buffer: a file, or a content stream

  explicit Tokens(ByteBuffer& out) : out_(out) {}
  Tokens(const Tokens&) = delete;
  Tokens& operator=(const Tokens&) = delete;

  Status status() const { return status_; }
  bool ok() const { return status_ == Status::Ok; }
  ByteBuffer& buffer() { return out_; }

  // A name (/Type): bytes outside the printable ASCII range and the delimiters are written as #xx.
  void name(StringView name);
  void integer(int64_t value);
  void real(Real value);
  void real(int64_t numerator, int64_t denominator) { real(Real{numerator, denominator}); }
  void boolean(bool value) { keyword(value ? "true" : "false"); }
  void null() { keyword("null"); }
  // A literal string: (...) with the backslash escapes of 7.3.4.2; bytes outside the printable ASCII range are written as octal escapes.
  void literal_string(ConstByteView bytes);
  // A hexadecimal string: <48656C6C6F>.
  void hex_string(ConstByteView bytes);
  // A text string (7.9.2.2) from UTF-8: a literal string when the text is printable ASCII, else UTF-16BE with a byte order mark, as a
  // hexadecimal string. Bytes that are not UTF-8 stand for U+FFFD.
  void text_string(StringView utf8);
  // An indirect reference: 12 0 R.
  void reference(uint32_t object);
  void begin_dictionary() { delimiter("<<", true); }
  void end_dictionary() { delimiter(">>", false); }
  void begin_array() { delimiter("[", true); }
  void end_array() { delimiter("]", false); }
  // An operator of a content stream (Tf, TJ, re, f) or another bare keyword (obj, R, stream).
  void keyword(StringView word);
  // A line end (between the operations of a content stream, to keep it readable).
  void newline();
  // Bytes as they are (the data of a stream, a comment): the caller makes them valid where they stand.
  void raw(ConstByteView bytes);
  void raw(StringView text) { raw(text.bytes()); }

  // Records a failure (the first one sticks).
  void fail(Status status) {
    if (status_ == Status::Ok) status_ = status;
  }

 private:
  // A space before the next token, unless the buffer is empty or ends in white space or an opening delimiter.
  void separate();
  void delimiter(StringView text, bool opening);
  void put(ConstByteView bytes);
  void put(StringView text) { put(text.bytes()); }
  void put_char(char c) { put(StringView(&c, 1)); }

  ByteBuffer& out_;
  Status status_ = Status::Ok;
  bool after_opening_ = false;   // the last thing written was "["
};

// A PDF file. Objects are numbered by new_object() and written in any order with begin_object()/end_object() (or the helpers); finish()
// writes the cross-reference table and the trailer.
class Writer {
 public:
  static constexpr uint32_t kMaxObjects = 1u << 22;
  static constexpr uint64_t kMaxFileBytes = Tokens::kMaxBytes;
  static constexpr uint32_t kMaxPages = 1u << 16;
  static constexpr uint32_t kDeflateLevel = 6;

  // Starts the file in `out` (cleared first): the header line and a comment of bytes above 127, which tells programs it is binary.
  Writer(allocators::IAllocator& allocator, ByteBuffer* out);
  Writer(const Writer&) = delete;
  Writer& operator=(const Writer&) = delete;

  Status status() const { return tokens_.status(); }
  allocators::IAllocator& allocator() const { return allocator_; }
  // The tokens of the file, for writing the body of an object between begin_object() and end_object().
  Tokens& tokens() { return tokens_; }

  // A number for an object to be written later (0 if the limit was passed or memory ran out; the error sticks).
  uint32_t new_object();
  // "12 0 obj": the object's body follows, written with tokens(). An object is written once.
  void begin_object(uint32_t object);
  void end_object();
  // Ends a stream object whose dictionary is open (its other entries written): adds /Length (and /Filter /FlateDecode with `compress`),
  // closes the dictionary and writes the data. Then end_object().
  void stream_data(ConstByteView data, bool compress);
  // A whole stream object with no other dictionary entries than those of stream_data().
  void stream_object(uint32_t object, ConstByteView data, bool compress);

  // --- The document's structure (ISO 32000-1, 7.7)
  // The catalog, with the root of the page tree; returns its number.
  uint32_t catalog(uint32_t page_tree);
  // The root of the page tree: a single node holding every page.
  void page_tree(uint32_t object, ArrayView<const uint32_t> pages);
  // A page of `width` x `height` points (its /MediaBox), drawn by the content stream `content` with the resources dictionary `resources`.
  void page(uint32_t object, uint32_t parent, Real width, Real height, uint32_t resources, uint32_t content);
  // The document information dictionary (14.3.3): its title (any text), the program that made the document and the one that wrote the
  // PDF. Returns its number.
  uint32_t info(StringView title, StringView creator, StringView producer);

  // Writes the cross-reference table and the trailer (with /Root, /Info and an /ID hashed from the file's content). Every object
  // numbered must have been written. Returns the first failure of all the calls made, or Ok. Nothing may be written afterwards.
  [[nodiscard]] Status finish(uint32_t root, uint32_t info);

 private:
  allocators::IAllocator& allocator_;
  ByteBuffer& out_;
  Tokens tokens_;
  List<uint64_t> offsets_;   // per object number (from 1): where it starts; kUnwritten until it is written
  uint32_t open_ = 0;        // the object being written (0: none)
  bool finished_ = false;
};

// Hashes bytes into 16 (the /ID of a file, a subset font's tag): two 64-bit FNV-1a lanes with different seeds, each mixed at the end.
void content_hash(ConstByteView data, uint8_t out[16]);

}  // namespace document::pdf
