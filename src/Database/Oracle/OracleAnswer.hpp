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
// Takes an answer of an Oracle server apart: the columns and rows in it, the values that parameters got, errors and warnings, and what it says about the session.
#pragma once
#include "Database/Oracle/OracleValues.hpp"
#include "Database/Oracle/TnsChannel.hpp"
#include "ObjectContainer/List.hpp"

namespace database::oracle {

// What both sides know about a session.
struct Session {
  explicit Session(allocators::IAllocator& allocator) : version(allocator) {}

  uint8_t field_version = version::kNewest;   // what both sides can do
  uint16_t charset = charset::kUtf8;          // of the database (text comes as UTF-8 all the same, except inside of objects)
  uint16_t national_charset = charset::kUtf16;
  uint32_t max_string = 4000;                 // how long a VARCHAR2 in SQL can be; 32767 where the database was told so
  bool fast_login = false;                    // the first three questions of a login can go out at once
  bool ends_marked = false;                   // the server marks the end of its answers (23ai)
  bool transaction_open = false;              // after the last call there is something to commit
  uint8_t sequence = 0;
  String version;                             // of the server: "19.3.0.0.0"

  uint8_t next_sequence() {
    sequence = sequence == 255 ? 1 : static_cast<uint8_t>(sequence + 1);
    return sequence;
  }
};

struct Column {
  explicit Column(allocators::IAllocator& allocator) : name(allocator), type_name(allocator) {}
  Column(Column&&) = default;
  Column& operator=(Column&&) = default;

  String name;
  String type_name;         // of an object: "MDSYS.SDO_GEOMETRY"
  uint8_t type = 0;         // what it is in the database
  uint8_t sent_as = 0;      // and what its values are sent as: LONG and LONG RAW for large objects, once that was asked for
  uint8_t form = 0;         // of text: in which character set it is
  int32_t precision = 0, scale = 0;
  uint32_t size = 0, max_size = 0;
  bool xml = false;
};
DbType db_type_of(const Column& column);
// Is it of a type whose contents have to be asked for (else only locators come)?
bool is_large(uint8_t type);

// A cursor that is open on the server, with the columns of its rows.
struct Cursor {
  explicit Cursor(allocators::IAllocator& allocator) : columns(allocator) {}
  uint32_t id = 0;
  List<Column> columns;
};
using CursorList = List<UniquePointer<Cursor>>;

struct Cell {
  enum class Kind : uint8_t { Null, Text, Lob, Cursor };   // Lob: a locator, whose contents are still to be fetched. Cursor: one of `cursors()`
  Kind kind = Kind::Null;
  uint8_t type = 0, form = 0;   // of a Lob
  uint32_t length = 0;
  uint64_t offset = 0;          // in the text, or in the locators
};

class AnswerReader {
 public:
  static constexpr uint64_t kMaxMessages = 1u << 20;   // of text; what is said after that is dropped
  static constexpr uint32_t kMaxColumns = 4096;
  static constexpr uint32_t kMaxPairs = 4096;

  AnswerReader(allocators::IAllocator& allocator, TnsChannel& channel, Session& session, String& messages)
      : allocator_(allocator), in_(channel), session_(session), messages_(messages), error_text_(allocator), query_(allocator), returned_(allocator), cells_(allocator),
        text_(allocator), locators_(allocator), cursors_(allocator), implicit_(allocator), keys_(allocator), values_(allocator), flags_(allocator), raw_(allocator), scratch_(allocator) {}

  // --- What is expected (set before the question goes out)
  // Rows, behind their columns unless query() has those already.
  void expect_rows() { fetching_ = more_rows_ = true; }
  // Values for parameters: the server says which of `binds` (all of them, in order) get one; or, with `returning`, those from `first` on do.
  void expect_values(ArrayView<const Column> binds, bool returning, uint32_t first);
  void expect_login() { login_ = true; }
  // The contents of a large object, at most `limit` bytes, and its locator again (`locator_size` bytes), with what is behind that.
  enum class LobAnswer : uint8_t { Locator, Amount, NewObject };
  void expect_lob(ByteBuffer* contents, uint64_t limit, ByteBuffer* locator, uint64_t locator_size, LobAnswer kind);
  void allow(uint64_t bytes) { budget_ = bytes; }   // how much the rows that come may take

  // Reads one answer to its end. False when the conversation broke: the channel says why.
  bool read();

  // --- What came
  uint32_t error() const { return error_; }
  StringView error_text() const { return error_text_.view(); }
  int64_t error_position() const { return error_position_; }
  uint64_t rows_changed() const { return rows_changed_; }
  bool compiled_with_errors() const { return compiled_with_errors_; }
  bool too_large() const { return too_large_; }

  Cursor& query() { return query_; }
  bool more_rows() const { return more_rows_; }
  uint64_t row_count() const { return query_.columns.count() ? cells_.count() / query_.columns.count() : 0; }
  ArrayView<const Cell> cells() const { return cells_.view(); }
  StringView text_of(const Cell& cell) const { return text_.view().substr(cell.offset, cell.length); }
  ConstByteView locator_of(const Cell& cell) const { return locators_.view().subview(cell.offset, cell.length); }
  CursorList& cursors() { return cursors_; }           // the ones in cells
  CursorList& implicit_results() { return implicit_; }
  // Drops the rows, but for the last one, which the next rows may refer to: it is then one of kept_rows(), which are before the new ones. False when memory ran out.
  [[nodiscard]] bool forget_rows();
  uint64_t kept_rows() const { return kept_rows_; }

  // The values parameters got: in cells(), all of one parameter together.
  struct Returned {
    uint32_t bind = 0;      // its number, from 0
    uint32_t count = 0;     // of values
  };
  ArrayView<const Returned> returned() const { return returned_.view(); }

  // The answer to a login step. Empty for what was not said.
  StringView login_value(StringView key) const;
  uint32_t login_flags(StringView key) const;
  uint64_t lob_amount() const { return lob_amount_; }

 private:
  void read_message(uint8_t type);
  void read_error();
  void read_warning();
  void read_parameters();
  void read_columns(Cursor* out);
  bool take_columns(Cursor* from);
  bool read_column(Column* out);
  void read_row_header();
  void read_row();
  void read_returned();
  void read_io_vector();
  void read_implicit_results();
  void read_server_piggyback();
  void read_key_value();
  void read_value(const Column& column, bool fetched, Cell* out);
  void read_lob(const Column& column, Cell* out);
  void read_object(const Column& column, Cell* out);
  bool keep_text(uint64_t from, Cell* out);
  void decode(Decoded result);
  void skip_array(uint32_t entries);

  allocators::IAllocator& allocator_;
  TnsChannel& in_;
  Session& session_;
  String& messages_;

  bool done_ = false, login_ = false, fetching_ = false, more_rows_ = false, too_large_ = false, compiled_with_errors_ = false, returning_ = false;
  uint32_t error_ = 0;
  String error_text_;
  int64_t error_position_ = 0;
  uint64_t rows_changed_ = 0, budget_ = 0, kept_rows_ = 0;

  Cursor query_;
  ArrayView<const Column> binds_;
  List<Returned> returned_;
  List<Cell> cells_;
  String text_;
  ByteBuffer locators_;
  CursorList cursors_, implicit_;
  List<String> keys_, values_;
  List<uint32_t> flags_;
  ByteBuffer raw_;
  ByteBuffer scratch_;          // the bits that say which columns of the next row were sent
  bool has_bits_ = false;

  ByteBuffer* lob_contents_ = nullptr;
  ByteBuffer* lob_locator_ = nullptr;
  uint64_t lob_limit_ = 0, lob_locator_size_ = 0, lob_amount_ = 0;
  LobAnswer lob_answer_ = LobAnswer::Locator;
};

}  // namespace database::oracle
