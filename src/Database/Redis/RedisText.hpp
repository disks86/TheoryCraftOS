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

// Redis commands as a person types them, with the quoting rules of redis-cli: taking command lines apart, and writing keys and values so that they can be
// read (and typed back).
#pragma once
#include "Database/DatabaseTypes.hpp"
#include "ObjectContainer/List.hpp"

namespace database::redis {

// The commands of a text, one on each line, taken apart into words. Words may hold any bytes.
struct CommandScript {
  explicit CommandScript(allocators::IAllocator& allocator) : words(allocator), counts(allocator) {}
  List<String> words;        // all words of all commands, in order
  List<uint32_t> counts;     // how many of them each command has (never 0)
};

// Takes a text apart the way redis-cli does: blanks separate words; "..." may hold \n \r \t \b \a \xHH and \c for the character c itself, '...' only \'; a
// closing quote must be followed by a blank or the end of the line. Empty lines and lines that start with # are left out. When there are `params`, a word that is
// just ? (without quotes) stands for the next of them, and ?? for a question mark; without any, both are what they say (KEYS ? is a pattern). `error` says what is
// wrong, with its line: InvalidArgument for bad quoting, the wrong number of parameters, or a NULL among them (Redis has no such value).
[[nodiscard]] DbStatus parse_commands(StringView text, ArrayView<const DbParam> params, CommandScript* out, DbError* error);

// Is this well-formed UTF-8 without control characters other than tab and the line ends?
[[nodiscard]] bool is_readable_text(StringView text);
// Appends `bytes` in double quotes with redis-cli's escapes: "a\x00\"b". With `keep_utf8` characters beyond ASCII stay as they are.
[[nodiscard]] bool append_quoted(String* out, StringView bytes, bool keep_utf8 = false);
// Appends a value for showing: as it is when it is readable text, else quoted.
[[nodiscard]] bool append_display(String* out, StringView bytes);
// Appends a word for a command line: quoted only when it has to be.
[[nodiscard]] bool append_word(String* out, StringView bytes);

}  // namespace database::redis
