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

// Text as SQL Server has it: nvarchar as UTF-16, varchar in the code page that its collation stands for (a language, or one of the older numbered sort
// orders, or UTF-8 since SQL Server 2019), and the parameter markers of T-SQL.
#pragma once
#include "Database/DatabaseTypes.hpp"
#include "Utility/ByteBuffer.hpp"

namespace database::sqlserver {

// The five bytes that say how text is compared and which code page it is in: 20 bits of language, flags, a version, and the number of a sort order.
struct Collation {
  uint8_t bytes[5] = {0x09, 0x04, 0xD0, 0x00, 0x34};   // SQL_Latin1_General_CP1_CI_AS, what a server has by default
  uint32_t language() const { return bytes[0] | (uint32_t{bytes[1]} << 8) | (uint32_t{bytes[2] & 0x0Fu} << 16); }
  bool utf8() const { return (bytes[3] & 0x04) != 0; }
  uint8_t sort_order() const { return bytes[4]; }
};

// The Windows code page of a collation's varchar text (1252, 932, 437, ...), 65001 for UTF-8. Languages that have none (their text is only ever nvarchar)
// give 1252.
uint32_t code_page_of(const Collation& collation);

// Appends varchar text as UTF-8. Bytes that stand for nothing in the code page become U+FFFD. False when memory ran out.
[[nodiscard]] bool append_code_page_text(String* out, uint32_t code_page, ConstByteView text);

bool valid_utf8(StringView text);

// Rewrites the portable "?" markers of T-SQL into the names of parameters (@P1, @P2, ...); "??" is a literal question mark. Nothing inside 'text',
// "names", [names] or comments (-- to the end of the line, /* nested */) is touched. A marker whose value is NULL becomes the word NULL: a parameter has a
// type, and there is none that could be stored in a column of any type (nvarchar does not go into varbinary, not even when it is NULL). `count` is the
// number of markers. False only when memory ran out.
[[nodiscard]] bool translate_markers(StringView sql, ArrayView<const DbParam> params, String* out, uint32_t* count);

// The word or words a statement starts with ("CREATE TABLE", "SET"), in capitals: what to call what it did. "" if there are none.
[[nodiscard]] bool append_statement_name(String* out, StringView sql);

}  // namespace database::sqlserver
