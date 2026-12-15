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

// The values of SQL Server: reads what a column's type is and its values out of an answer, and writes them as text. The text is what SQL Server's own
// tools show, so that it can be read by people and typed back in:
//   bit                         1 or 0
//   the integers, decimal       -42, 0.50 (all the decimals of the type)
//   money, smallmoney           1234.5600 (always four decimals)
//   float, real                 the shortest number that reads back as the same value: 0.1, 1E+25 (not cut to 15 digits)
//   date, time(n)               2024-02-29, 23:59:59.1234567 (n digits)
//   datetime, smalldatetime     2024-02-29 23:59:59.997, 2024-02-29 23:59:00
//   datetime2(n)                2024-02-29 23:59:59.1234567
//   datetimeoffset(n)           2024-02-29 23:59:59.1234567 +02:00 (the local time of the offset)
//   uniqueidentifier            6F9619FF-8B86-D011-B42D-00C04FC964FF
//   binary, varbinary, image, rowversion and CLR types (geography, hierarchyid, ...): \x and hexadecimal digits, the form IResultSet::get_bytes() reads
//   xml, char, varchar, text, nchar, nvarchar, ntext: the text as it is (char with its blanks)
//   sql_variant                 as the type that the value has; binary in it as 0x and digits
#pragma once
#include "Database/DatabaseTypes.hpp"
#include "Database/SqlServer/TdsChannel.hpp"
#include "Database/SqlServer/TdsText.hpp"

namespace database::sqlserver {

// How the length of a value is sent.
enum class ValueForm : uint8_t {
  Fixed,      // not at all
  Byte,       // in one byte, 0 for NULL
  Short,      // in two, 0xFFFF for NULL
  Long,       // in four, 0 for NULL (sql_variant)
  Pointer,    // a text pointer and a time stamp, then four bytes of length (text, ntext, image)
  Chunks,     // eight bytes of length (or "unknown"), then chunks with a length each, up to an empty one (the (max) types, xml, CLR types)
};

struct TdsType {
  uint8_t id = 0;             // a fixed type is noted as the one that can be NULL (int as intn)
  ValueForm form = ValueForm::Fixed;
  uint32_t size = 0;          // the value's, for Fixed
  uint8_t scale = 0;          // of decimal and the times
  uint32_t code_page = 1252;  // of char, varchar and text
  bool has_table_name() const { return form == ValueForm::Pointer; }
};

// Reads the description of a type (TYPE_INFO). `fallback` is the code page for text types that come without a collation. False (and the channel has the
// failure) for a type that does not exist.
[[nodiscard]] bool read_type(TdsChannel& in, uint32_t fallback, TdsType* out);
DbType db_type_of(const TdsType& type);

enum class ValueRead : uint8_t { Value, Null, TooLarge, Failed };
// Reads one value's bytes into `raw` (replaced). TooLarge: it is longer than `limit` and was read over; Failed: the channel has the failure.
[[nodiscard]] ValueRead read_value(TdsChannel& in, const TdsType& type, uint64_t limit, ByteBuffer* raw);
// Reads over one value.
[[nodiscard]] bool skip_value(TdsChannel& in, const TdsType& type);

enum class ValueText : uint8_t { Ok, Malformed, OutOfMemory };
// Appends the text of a value that is not NULL.
[[nodiscard]] ValueText append_value(const TdsType& type, ConstByteView raw, String* out);

// Appends the shortest decimal number that reads back as `value`, which is a float (or, with `single`, a real). Exact: made of whole numbers only.
[[nodiscard]] bool append_shortest(String* out, uint64_t bits, bool single);

// --- Descriptions of types for people and for CREATE TABLE
// Appends a type as it is written in SQL from what sys.types and sys.columns say: "nvarchar(40)", "decimal(10,2)", "datetime2(7)", "varbinary(max)".
[[nodiscard]] bool append_type_name(String* out, StringView name, int64_t max_length, int64_t precision, int64_t scale);

}  // namespace database::sqlserver
