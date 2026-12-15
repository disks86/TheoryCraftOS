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

// Takes an answer of SQL Server apart: the results it holds, the errors and messages, and what it says about the session (the database in use, the
// transaction, the size of packets, where to connect to instead).
#pragma once
#include "Database/SqlServer/TdsChannel.hpp"
#include "Database/SqlServer/TdsProtocol.hpp"
#include "Database/SqlServer/TdsTypes.hpp"
#include "Database/TextResultSet.hpp"

namespace database::sqlserver {

// What both sides know about a session. The server changes it in its answers.
struct Session {
  explicit Session(allocators::IAllocator& allocator) : database(allocator), version(allocator), route_host(allocator), sspi(allocator) {}

  bool logged_in = false;
  uint32_t protocol = 0;       // the version of TDS the server chose
  uint32_t major = 0;          // of the server: 10 is 2008, 11 is 2012, ... 16 is 2022
  bool utf8 = false;           // it may send varchar text as UTF-8
  uint64_t transaction = 0;    // the number of the open one, 0 for none
  Collation collation;         // of the database
  String database, version;
  String route_host;           // connect there instead (Azure)
  uint16_t route_port = 0;
  ByteBuffer sspi;             // the server's part of a Windows login, to be answered
};

class AnswerReader {
 public:
  static constexpr uint64_t kMaxMessages = 1u << 20;   // of text; what is said after that is dropped
  static constexpr uint64_t kResultCost = 256;         // what a result counts for besides its rows

  // `error` and `messages` are filled while reading.
  AnswerReader(allocators::IAllocator& allocator, TdsChannel& channel, Session& session, DbError& error, String& messages, uint64_t max_result_bytes)
      : allocator_(allocator), in_(channel), session_(session), error_(error), messages_(messages), limit_(max_result_bytes), columns_(allocator), alternatives_(allocator),
        raw_(allocator), nulls_(allocator), text_(allocator), name_(allocator) {}

  // Reads one whole answer. With `all` every result in it is added to the list, else the last one goes to `last` (both may be nullptr). `sql` is what
  // was run, to name what it did. The results are: every set of rows, and every count of rows changed; when there are none of either, one empty result
  // that says what was done. When a statement fails, the others' results are kept in `all` (a batch goes on after most errors), `last` gets none, and the
  // status is Server. The limit is on what one result holds, or with `all` on all of them together.
  DbStatus read(StringView sql, DbResultList* all, UniquePointer<IResultSet>* last);
  // After read(): the conversation broke (or the server ended it), and nothing more can be said on this connection.
  bool broken() const { return broken_; }
  // The number of the error that error() is about, 0 if the server did not report one.
  uint32_t error_number() const { return error_number_; }

 private:
  struct Column {
    explicit Column(allocators::IAllocator& allocator) : name(allocator) {}
    Column(Column&&) = default;
    Column& operator=(Column&&) = default;
    TdsType type;
    String name;
  };
  // What COMPUTE adds to rows (servers up to 2008 R2): its own columns, by number.
  struct Alternative {
    explicit Alternative(allocators::IAllocator& allocator) : columns(allocator) {}
    uint32_t id = 0;
    List<Column> columns;
  };

  void read_tokens();
  bool read_name(uint64_t characters, String* out);
  bool skip_name(uint32_t length_bytes) { return in_.skip(uint64_t{length_bytes == 1 ? in_.get8() : in_.get16()} * 2); }
  void read_columns();
  void read_alternative_columns();
  void read_row(const List<Column>& columns, bool with_null_bits);
  void read_alternative_row();
  void read_message(bool is_error);
  void read_done(uint8_t token);
  void read_environment();
  void read_login_acknowledgement();
  void read_features();
  void read_return_value();

  bool open_rows(const List<Column>& columns);
  void finish(uint32_t command, bool has_count, uint64_t count);
  bool name_result(TextResultSet& result, uint32_t command, bool has_count, uint64_t count);
  void keep(UniquePointer<TextResultSet> result);

  allocators::IAllocator& allocator_;
  TdsChannel& in_;
  Session& session_;
  DbError& error_;
  String& messages_;
  uint64_t limit_;

  List<Column> columns_;
  List<UniquePointer<Alternative>> alternatives_;
  UniquePointer<TextResultSet> current_;   // the rows being read
  UniquePointer<TextResultSet> last_;      // the result before them
  DbResultList* all_ = nullptr;
  StringView sql_;
  uint64_t results_ = 0, bytes_ = 0;       // kept so far
  ByteBuffer raw_, nulls_;
  String text_, name_;

  bool done_ = false;             // a statement's end was seen
  bool more_ = false;             // and another was to come after it
  bool after_alternative_ = false;   // current_ is the rest of rows that a computed row cut in two
  bool interrupted_ = false;      // the last statement ended in the middle, because of the attention
  bool acknowledged_ = false;     // the server has stopped, as the attention asked
  bool too_large_ = false, failed_ = false, fatal_ = false, broken_ = false;
  uint32_t error_number_ = 0;
};

// The SQLSTATE that Microsoft's own drivers give for an error number (the server sends none), or "".
StringView sqlstate_of(uint32_t error_number);

}  // namespace database::sqlserver
