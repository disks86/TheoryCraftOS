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

// Rows: reads what their description (QRYDSC, in FD:OCA) says and the values that follow it, and writes the values as text; and the other way round for the
// parameters of a statement. The text of a value is:
//   SMALLINT, INTEGER, BIGINT     -42
//   DECIMAL, NUMERIC              0.50 (all the decimals of the type)
//   DECFLOAT                      1.50, 1.5E+10, NaN, Infinity (with the digits it was stored with)
//   REAL, DOUBLE                  the shortest number that reads back as the same value: 0.1, 1E+25
//   BOOLEAN                       true or false
//   DATE, TIME, TIMESTAMP(n)      2024-02-29, 23:59:59, 2024-02-29 23:59:59.123456 (n digits), whatever format the server has them in; with a time zone +02:00 behind it
//   CHAR, VARCHAR, CLOB, GRAPHIC, VARGRAPHIC, DBCLOB, XML, DATALINK: the text as it is (CHAR with its blanks)
//   BLOB, BINARY, VARBINARY, ROWID and everything FOR BIT DATA: \x and hexadecimal digits, the form IResultSet::get_bytes() reads
#pragma once
#include "Database/Db2/DrdaAnswer.hpp"
#include "Database/Db2/DrdaChannel.hpp"
#include "Database/Db2/DrdaNumbers.hpp"

namespace database::db2 {

// A column of a row, as it is sent.
struct RowColumn {
  uint8_t type = 0;        // a number of fd, without the bit for NULL
  bool nullable = false;
  bool wide = false;       // two bytes for each character, whatever the type says
  uint16_t length = 0;     // in bytes, or characters of GRAPHIC types; of decimals precision and scale; with the high bit: a large object's place holder
  uint32_t ccsid = 0;      // 0: what the server has for the type
};

// Reads a description. False when it makes no sense or has a type that does not exist.
[[nodiscard]] Parsed read_row_description(ConstByteView body, List<RowColumn>* columns);
DbType db_type_of(const RowColumn& column);
// The type of a column of which only the SQLDA is known.
DbType db_type_of(const SqlColumn& column);

// A value in a row.
struct RowValue {
  enum class Kind : uint8_t {
    Here,        // `bytes`
    Null,
    External,    // a large object that comes by itself (in an EXTDTA)
    Reference,   // a large object that has to be asked for, with `reference` (GETNXTCHK)
  };
  Kind kind = Kind::Here;
  ConstByteView bytes;
  uint64_t reference = 0;
};
enum class Scan : uint8_t { Ok, More, Malformed };   // More: the bytes end in the middle of it
[[nodiscard]] Scan read_value(const RowColumn& column, ServerReader& in, RowValue* out);
// Appends the text of a value that is not NULL.
[[nodiscard]] ValueText append_value(const RowColumn& column, const ServerTypes& types, ConstByteView bytes, String* out);

// What a server knows about parameters.
struct ParameterTypes {
  bool boolean = false;   // the type BOOLEAN
  bool binary = false;    // the types BINARY and VARBINARY
};
constexpr uint32_t kLongestInline = 32672;   // of a VARCHAR; what is longer goes as a large object
// Writes the parameters of a statement: an SQLDTA, and an EXTDTA for each large object. `wanted`: what the server said they are, as many as there are
// parameters or none. Text must be valid UTF-8.
void write_parameters(DrdaRequest& request, ArrayView<const DbParam> params, ArrayView<const SqlColumn> wanted, const ParameterTypes& types);

}  // namespace database::db2
