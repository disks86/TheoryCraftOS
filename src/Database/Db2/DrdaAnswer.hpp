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

// The pieces of Db2's answers: how its numbers and text are written (its "type definition"), the SQLCA (how a statement went), the SQLDA (what the columns are
// called), and the reply messages.
#pragma once
#include "Database/Db2/DrdaProtocol.hpp"
#include "Database/Db2/DrdaText.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteStream.hpp"

namespace database::db2 {

// How a server writes its values: named when a session starts (TYPDEFNAM and TYPDEFOVR), and sometimes again before an answer.
struct ServerTypes {
  bool little_endian = true;
  bool hex_float = false;        // the floating point of System/370
  uint32_t single = 1208;        // the CCSIDs of text with one byte to a character, of mixed text,
  uint32_t mixed = 1208;
  uint32_t graphic = 1200;       // and of GRAPHIC types

  // False for a name that is none, or for one this driver cannot read (a VAX).
  [[nodiscard]] bool set_name(ConstByteView name);
  // Reads a TYPDEFOVR.
  [[nodiscard]] bool set_ccsids(ConstByteView parameters);
};

// Reads numbers in the server's order and strings with a length before them. What is missing at the end is noted, as in ByteReader.
class ServerReader {
 public:
  ServerReader(ConstByteView data, const ServerTypes& types) : in_(data), types_(types) {}
  bool ok() const { return in_.ok(); }
  bool at_end() const { return in_.at_end(); }
  uint64_t position() const { return in_.position(); }
  uint64_t remaining() const { return in_.remaining(); }
  const ServerTypes& types() const { return types_; }
  uint8_t u8() { return in_.u8(); }
  uint16_t u16() { return types_.little_endian ? in_.le16() : in_.be16(); }
  uint32_t u32() { return types_.little_endian ? in_.le32() : in_.be32(); }
  uint64_t u64() {
    if (types_.little_endian) return in_.le64();
    const uint64_t high = in_.be32();
    return (high << 32) | in_.be32();
  }
  uint16_t be16() { return in_.be16(); }
  ConstByteView take(uint64_t count) { return in_.take(count); }
  void skip(uint64_t count) { in_.skip(count); }
  // Whether a group that can be missing is there. (0xFF says that it is not.)
  bool present() { return in_.u8() != 0xFF && in_.ok(); }
  // A string with two bytes of length.
  ConstByteView string() { return in_.take(in_.be16()); }
  // A string that is there twice, as mixed text and as text of single bytes: one of them is empty.
  ConstByteView pair(bool* mixed);
  void skip_pair() {
    in_.skip(in_.be16());
    in_.skip(in_.be16());
  }
  // The same when each of the two can be missing.
  ConstByteView nullable_pair(bool* mixed);
  void skip_nullable_pair() {
    bool mixed;
    (void)nullable_pair(&mixed);
  }
  [[nodiscard]] bool append(String* out, ConstByteView text, bool mixed) const { return append_text(out, mixed ? types_.mixed : types_.single, text); }

 private:
  ByteReader in_;
  const ServerTypes& types_;
};

// How a statement went.
struct SqlCa {
  static constexpr uint32_t kWarnings = 11;
  static constexpr char kSeparator = '\x1F';   // between the entries of `tokens`

  explicit SqlCa(allocators::IAllocator& allocator) : tokens(allocator), message(allocator) {}
  bool present = false;      // an empty one means that all went well
  int32_t code = 0;          // below zero: an error; above: a warning, and 100: no more rows
  char state[5] = {'0', '0', '0', '0', '0'};
  int32_t errors[6] = {};    // SQLERRD: the third is the number of rows
  char product[8] = {};      // SQLERRP: who noticed
  char warnings[kWarnings] = {};
  String tokens;             // the names and values the message is about
  String message;            // the text, from the few servers that send it

  StringView sqlstate() const { return StringView(state, sizeof state); }
  uint64_t rows() const { return errors[2] > 0 ? static_cast<uint32_t>(errors[2]) : 0; }   // (below zero when the server did not count)
};

enum class Parsed : uint8_t { Ok, Short, OutOfMemory };   // Short: the bytes end before it does

// Reads a group SQLCAGRP. `level`: the SQLAM level that was agreed on, which decides what is in it.
[[nodiscard]] Parsed read_sqlca(ServerReader& in, uint32_t level, SqlCa* out);

// A column, or a parameter, as the server describes it.
struct SqlColumn {
  explicit SqlColumn(allocators::IAllocator& allocator) : name(allocator) {}
  SqlColumn(SqlColumn&&) = default;
  SqlColumn& operator=(SqlColumn&&) = default;
  String name;
  uint16_t type = 0;       // a number of sqltype, without the bit for NULL
  bool nullable = true;
  uint64_t length = 0;
  uint16_t precision = 0, scale = 0;
  bool bit_data = false;   // FOR BIT DATA
};

// What is in an SQLDA beyond what the standard says differs from server to server and from version to version. This is one way it can be.
struct SqlDaShape {
  uint8_t extent = 0;          // bytes between a column's CCSID and the rest
  uint8_t header_extra = 0;    // at the end of the header
  uint8_t user_type = 0;       // how the group about user-defined types goes on
  uint8_t flags = 8;           // how many bytes of flags start the extended group
  bool module = false;         // names of modules are in it
  bool trailing = false;       // one more group may follow each column's
  bool wide = false;           // the header's strings have four bytes of length
};

// Reads the descriptions of columns out of an SQLDARD (`with_sqlca`: after the SQLCA, which goes to `sqlca`) or SQLCINRD. The shape that was found to fit is
// kept in `shape` and tried first the next time. Short: no shape fits; `columns` then has as many entries as there are columns, without names.
[[nodiscard]] Parsed read_sqlda(allocators::IAllocator& allocator, ConstByteView body, const ServerTypes& types, uint32_t level, bool with_sqlca, SqlCa* sqlca, SqlDaShape* shape, List<SqlColumn>* columns);

// A reply message.
struct ReplyMessage {
  uint16_t code_point = 0;
  uint16_t severity = 0;
  uint16_t reason = 0;       // the code that a syntax, conversation or description error has
  uint16_t about = 0;        // the code point that was wrong
  ConstByteView body;
};
[[nodiscard]] ReplyMessage read_reply_message(uint16_t code_point, ConstByteView body);
// Finds a parameter in an object that consists of them. False if it is not there.
[[nodiscard]] bool find_parameter(ConstByteView body, uint16_t code_point, ConstByteView* value);
// Calls `f(code_point, value)` for each parameter. False when the lengths do not add up.
template <class F>
[[nodiscard]] bool for_each_parameter(ConstByteView body, F&& f) {
  ByteReader in(body);
  while (!in.at_end()) {
    const uint32_t length = in.be16();
    const uint16_t code_point = in.be16();
    uint64_t size = length - 4;
    if (length & 0x8000) {   // the length proper comes next
      const uint32_t more = (length & 0x7FFF) - 4;
      if (more != 4 && more != 8) [[unlikely]] return false;
      size = in.be32();
      if (more == 8) size = (size << 32) | in.be32();
    } else if (length < 4) [[unlikely]] {
      return false;
    }
    const ConstByteView value = in.take(size);
    if (!in.ok()) [[unlikely]] return false;
    f(code_point, value);
  }
  return true;
}
uint32_t number_of(ConstByteView value);   // a parameter's, of up to four bytes

}  // namespace database::db2
