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

// Text as Db2 has it: in EBCDIC (the code of IBM's large machines, in which the protocol itself talks until both sides agree on UTF-8, and in which Db2 for z/OS
// and for i keep their tables), UTF-8, UTF-16, or the code page that its CCSID (IBM's number for a character set) says; and the parameter markers of SQL.
#pragma once
#include "Database/DatabaseTypes.hpp"
#include "Utility/ByteBuffer.hpp"

namespace database::db2 {

constexpr uint32_t kCcsidUtf8 = 1208;
constexpr uint32_t kCcsidBitData = 65535;   // not text at all: FOR BIT DATA

// Appends `text` (UTF-8) in EBCDIC, code page 500; a character that is not in it becomes 0x3F, the code for that. With `luw`, '|' is 0x6A as in the tables of
// Db2 for Linux, UNIX and Windows (a password with that character is compared byte for byte). False when memory ran out.
[[nodiscard]] bool append_ebcdic(ByteBuffer* out, StringView text, bool luw = false);
// Appends a name the server sent about itself, in EBCDIC or ASCII, without the blanks around it. (Letters and digits of EBCDIC all have the high bit, those of ASCII never.)
[[nodiscard]] bool append_protocol_text(String* out, ConstByteView text);

// Whether this driver knows the characters of a CCSID. Text in others is shown as far as it is ASCII (or EBCDIC), with U+FFFD for the rest.
bool knows_ccsid(uint32_t ccsid);
// Appends text in the given CCSID as UTF-8. `wide`: GRAPHIC types, whose characters all have two bytes. False when memory ran out.
[[nodiscard]] bool append_text(String* out, uint32_t ccsid, ConstByteView text, bool wide = false);

bool valid_utf8(StringView text);

// Copies SQL and makes "??" a question mark where it is not in quotes or comments ('text', "name", -- to the end of the line, /* nested */); a single "?" stays: it
// is Db2's own marker. `count` is the number of markers. False only when memory ran out.
[[nodiscard]] bool translate_markers(StringView sql, String* out, uint32_t* count);

// The first words of a statement in capitals, as far as they say what it does ("INSERT", "CREATE TABLE", "CREATE OR REPLACE VIEW").
[[nodiscard]] bool append_statement_name(String* out, StringView sql);

}  // namespace database::db2
