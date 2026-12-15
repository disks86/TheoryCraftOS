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

#include "Database/Db2/DrdaAnswer.hpp"
#include "Utility/Move.hpp"

namespace database::db2 {

// --- ServerTypes

bool ServerTypes::set_name(ConstByteView name) {
  struct Known {
    const char* name;
    bool little_endian, hex_float;
    uint32_t ccsid;   // of text, when nothing else is said
  };
  static constexpr Known kKnown[] = {
      {"QTDSQLX86", true, false, 819}, {"QTDSQLASC", false, false, 819}, {"QTDSQLJVM", false, false, 1208}, {"QTDSQL400", false, false, 500}, {"QTDSQL370", false, true, 500},
  };
  // The name may come in EBCDIC or ASCII, and with blanks behind it.
  char text[10] = {};
  uint32_t size = 0;
  for (const uint8_t b : name) {
    const bool letter = (b >= 0xC1 && b <= 0xC9) || (b >= 0xD1 && b <= 0xD9) || (b >= 0xE2 && b <= 0xE9), digit = b >= 0xF0 && b <= 0xF9;
    const uint8_t start = b < 0xD0 ? 'A' : b < 0xE0 ? 'J' : 'R';   // (E1 is no letter: S is E2)
    const char c = letter ? static_cast<char>(start + (b & 15) - 1) : digit ? static_cast<char>('0' + (b & 15)) : b == 0x40 ? ' ' : static_cast<char>(b);
    if (c == ' ') continue;
    if (size == sizeof text) [[unlikely]] return false;
    text[size++] = c;
  }
  for (const Known& k : kKnown)
    if (StringView(text, size).equals(k.name)) {
      little_endian = k.little_endian;
      hex_float = k.hex_float;
      single = mixed = k.ccsid;
      graphic = 1200;
      return true;
    }
  return false;
}

bool ServerTypes::set_ccsids(ConstByteView parameters) {
  return for_each_parameter(parameters, [&](uint16_t code_point, ConstByteView value) {
    const uint32_t ccsid = number_of(value);
    if (ccsid == 0 || ccsid == 0xFFFF) return;   // (the server has none of these)
    if (code_point == cp::kCcsidSbc) single = ccsid;
    else if (code_point == cp::kCcsidMbc) mixed = ccsid;
    else if (code_point == cp::kCcsidDbc) graphic = ccsid;
  });
}

// --- ServerReader

ConstByteView ServerReader::pair(bool* mixed) {
  const ConstByteView first = string(), second = string();
  *mixed = !first.empty();
  return *mixed ? first : second;
}

ConstByteView ServerReader::nullable_pair(bool* mixed) {
  const ConstByteView first = present() ? string() : ConstByteView(), second = present() ? string() : ConstByteView();
  *mixed = !first.empty();
  return *mixed ? first : second;
}

// --- SQLCA

namespace {
// Letters and digits whatever code they are in: those of EBCDIC have the high bit.
char plain(uint8_t b) {
  if (b < 0x80) return b >= ' ' ? static_cast<char>(b) : ' ';
  if (b >= 0xF0) return b <= 0xF9 ? static_cast<char>('0' + (b & 15)) : ' ';
  const uint8_t low = b & 15, row = b >> 4;
  if (row < 0xC || low == 0 || low > 9) return ' ';
  return static_cast<char>((row == 0xC ? 'A' : row == 0xD ? 'J' : 'R') + low - 1);
}

// What a statement's diagnostics have besides (SQLDIAGGRP). Servers send them only when asked, and this driver does not ask; but when they come they have
// to be read over, and they can have the text of the message.
bool read_diagnostics(ServerReader& in, SqlCa* out) {
  bool fits = true;
  if (in.present()) in.skip(60);   // about the statement: numbers of rows and such
  if (in.present()) {              // the conditions
    for (uint32_t count = in.u16(); count && in.ok(); --count) {
      in.skip(4 + 5 + 4 + 4 + 8 + 47);   // SQLCODE, SQLSTATE, reason, line, row, and what is fixed
      (void)in.string();
      if (in.present())
        for (uint32_t tokens = in.u16(); tokens && in.ok(); --tokens) in.skip_nullable_pair();
      bool mixed = false;
      const ConstByteView message = in.nullable_pair(&mixed);
      if (out->message.empty() && !message.empty()) fits = in.append(&out->message, message, mixed) && fits;
      for (uint32_t i = 0; i < 3; ++i) in.skip_nullable_pair();   // names of a column, a parameter, and others
      if (in.present()) {
        static constexpr bool kPairs[] = {true, true, true, true, false, true, true, false, true, true, false, true, true};   // (a database's name is there once)
        for (const bool pair : kPairs) {
          if (pair) in.skip_nullable_pair();
          else (void)in.string();
        }
      }
    }
  }
  if (in.present())   // the connections
    for (uint32_t count = in.u16(); count && in.ok(); --count) {
      in.skip(18);
      for (uint32_t i = 0; i < 3; ++i) (void)in.string();
    }
  return fits;
}
}  // namespace

Parsed read_sqlca(ServerReader& in, uint32_t level, SqlCa* out) {
  *out = SqlCa(out->tokens.allocator());
  if (!in.present()) return in.ok() ? Parsed::Ok : Parsed::Short;
  out->present = true;
  out->code = static_cast<int32_t>(in.u32());
  const ConstByteView state = in.take(sizeof out->state);
  for (uint64_t i = 0; i < state.size(); ++i) out->state[i] = plain(state[i]);
  const ConstByteView product = in.take(sizeof out->product);
  for (uint64_t i = 0; i < product.size(); ++i) out->product[i] = plain(product[i]);
  if (in.present()) {   // SQLCAXGRP
    if (level < 7) in.skip(18);   // the database's name
    for (int32_t& e : out->errors) e = static_cast<int32_t>(in.u32());
    const ConstByteView warnings = in.take(SqlCa::kWarnings);
    for (uint64_t i = 0; i < warnings.size(); ++i) out->warnings[i] = plain(warnings[i]);
    if (level >= 7) (void)in.string();
    bool mixed = false;
    ConstByteView tokens = in.pair(&mixed);
    if (!in.ok()) [[unlikely]] return Parsed::Short;
    while (!tokens.empty()) {   // (0xFF, which is no character in any code, stands between them)
      uint64_t end = 0;
      while (end < tokens.size() && tokens[end] != 0xFF) ++end;
      if (!in.append(&out->tokens, tokens.first(end), mixed) || (end < tokens.size() && !out->tokens.push_back(SqlCa::kSeparator))) [[unlikely]] return Parsed::OutOfMemory;
      tokens = tokens.subview(end < tokens.size() ? end + 1 : end);
    }
  }
  if (level >= 7 && in.present() && !read_diagnostics(in, out)) [[unlikely]] return Parsed::OutOfMemory;
  return in.ok() ? Parsed::Ok : Parsed::Short;
}

// --- SQLDA

namespace {
bool known_type(uint16_t type) {
  using namespace sqltype;
  static constexpr uint16_t kKnown[] = {kDate,   kTime,      kTimestamp, kDataLink, kBlob,    kClob,      kDbClob, kVarChar,   kChar,        kLongVarChar, kTextToNul, kVarGraphic, kGraphic,
                                        kLongVarGraphic, kPascalText, kFloat, kDecimal, kZoned, kBigInt, kInteger, kSmallInt, kNumeric, kRowId, kVarBinary, kBinary, kBlobLocator, kClobLocator,
                                        kDbClobLocator, kXml, kDecFloat, kBoolean, kTimestampZone};
  bool known = (type & 0xFFFE) >= 2400 && (type & 0xFFFE) < 2500;   // (where the new ones are numbered)
  for (const uint16_t k : kKnown) known |= (type & 0xFFFE) == k;
  return known;
}

// Reads the columns the way `shape` says. Ok only when everything is as it should be and nothing is left over.
Parsed read_shaped(allocators::IAllocator& allocator, ServerReader in, const SqlDaShape& shape, List<SqlColumn>* columns) {
  columns->clear();
  if (in.present()) {   // SQLDHGRP: about all of them
    in.skip(12);
    if (shape.wide) {
      for (uint32_t i = 0; i < 3 && in.ok(); ++i) {
        const uint64_t high = in.be16();
        in.skip((high << 16) | in.be16());
      }
    } else {
      (void)in.string();
      in.skip_pair();
    }
    in.skip(shape.header_extra);
  }
  const uint32_t count = in.u16();
  for (uint32_t i = 0; i < count; ++i) {
    SqlColumn column(allocator);
    column.precision = in.u16();
    column.scale = in.u16();
    column.length = in.u64();
    const uint16_t type = in.u16(), ccsid = in.u16();
    if (!in.ok() || !known_type(type)) [[unlikely]] return Parsed::Short;
    column.nullable = (type & 1) != 0;
    column.type = type & 0xFFFE;
    column.bit_data = ccsid == 0 || ccsid == 0xFFFF;
    in.skip(shape.extent);
    bool mixed = false, base_mixed = false;
    ConstByteView name, base;
    if (in.present()) {   // SQLDOPTGRP
      in.skip(2);         // has the column a name of its own?
      name = in.pair(&mixed);
      ConstByteView label = in.pair(&base_mixed);
      if (name.empty()) name = label, mixed = base_mixed;
      in.skip_pair();     // comment
      if (in.present() && shape.user_type) {   // SQLUDTGRP
        if (shape.user_type == 2) {
          in.skip(4);
          (void)in.string();
        }
        in.skip_pair();
        in.skip_pair();
        if (shape.user_type == 2 && shape.module) in.skip_pair();
      }
      if (in.present()) {   // SQLDXGRP
        in.skip(shape.flags);
        (void)in.string();
        in.skip_pair();
        in.skip_pair();
        in.skip_pair();
        base = in.pair(&base_mixed);
        if (name.empty()) name = base, mixed = base_mixed;
        if (shape.module) in.skip_pair();
      }
      if (shape.trailing && in.present()) return Parsed::Short;   // (nobody has ever put something there)
    }
    if (!in.ok()) [[unlikely]] return Parsed::Short;
    if (!in.append(&column.name, name, mixed) || !columns->push_back(util::move(column))) [[unlikely]] return Parsed::OutOfMemory;
  }
  return in.at_end() ? Parsed::Ok : Parsed::Short;
}
}  // namespace

Parsed read_sqlda(allocators::IAllocator& allocator, ConstByteView body, const ServerTypes& types, uint32_t level, bool with_sqlca, SqlCa* sqlca, SqlDaShape* shape, List<SqlColumn>* columns) {
  ServerReader in(body, types);
  columns->clear();
  if (with_sqlca) {
    const Parsed p = read_sqlca(in, level, sqlca);
    if (p != Parsed::Ok) [[unlikely]] return p;
    if (in.at_end()) return Parsed::Ok;   // (after an error there may be nothing more)
  }
  const ConstByteView rest = body.subview(in.position());
  Parsed p = read_shaped(allocator, ServerReader(rest, types), *shape, columns);
  if (p != Parsed::Short) return p;

  static constexpr uint8_t kExtents[] = {10, 8, 0}, kExtras[] = {0, 6}, kFlags[] = {8, 12}, kUserTypes[] = {0, 1, 2};
  for (const uint8_t extent : kExtents)
    for (const uint8_t extra : kExtras)
      for (const uint8_t user_type : kUserTypes)
        for (const uint8_t flags : kFlags)
          for (uint32_t bits = 0; bits < 8; ++bits) {
            const SqlDaShape next = {extent, extra, user_type, flags, (bits & 1) != 0, (bits & 2) == 0, (bits & 4) != 0};
            p = read_shaped(allocator, ServerReader(rest, types), next, columns);
            if (p == Parsed::OutOfMemory) [[unlikely]] return p;
            if (p != Parsed::Ok) continue;
            if (columns->count()) *shape = next;   // (no columns fit any shape)
            return p;
          }
  // At least how many there are. (Without a header their number comes first; with one it is behind it.)
  columns->clear();
  ServerReader again(rest, types);
  if (again.present()) {
    again.skip(12);
    (void)again.string();
    again.skip_pair();
  }
  const uint32_t count = again.u16();
  if (!again.ok() || count > again.remaining() / 17) [[unlikely]] return Parsed::Short;   // (none is described in less)
  for (uint32_t i = 0; i < count; ++i)
    if (!columns->push_back(SqlColumn(allocator))) [[unlikely]] return Parsed::OutOfMemory;
  return Parsed::Short;
}

// --- Reply messages

uint32_t number_of(ConstByteView value) {
  uint32_t n = 0;
  for (const uint8_t b : value.first(value.size() < 4 ? value.size() : 4)) n = (n << 8) | b;
  return n;
}

bool find_parameter(ConstByteView body, uint16_t code_point, ConstByteView* value) {
  bool found = false;
  const bool whole = for_each_parameter(body, [&](uint16_t c, ConstByteView v) {
    if (c != code_point || found) return;
    found = true;
    *value = v;
  });
  return whole && found;
}

ReplyMessage read_reply_message(uint16_t code_point, ConstByteView body) {
  ReplyMessage m;
  m.code_point = code_point;
  m.body = body;
  (void)for_each_parameter(body, [&](uint16_t c, ConstByteView v) {   // (what can be read of it will do)
    if (c == cp::kSvrCod) m.severity = static_cast<uint16_t>(number_of(v));
    else if (c == cp::kPrcCnvCd || c == cp::kSynErrCd) m.reason = static_cast<uint16_t>(number_of(v));
    else if (c == cp::kCodPnt && v.size() >= 2) m.about = static_cast<uint16_t>(number_of(v.first(2)));
  });
  return m;
}

}  // namespace database::db2
