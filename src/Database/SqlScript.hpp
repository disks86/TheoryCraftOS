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

// What a program that edits statements needs to know about the language of a database: how names are quoted, and where one statement of a script ends and
// the next begins.
#pragma once
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"

namespace database {

enum class SqlDialect : uint8_t {
  Standard,    // 'text' and "name", statements end with ';'
  Postgres,    // also E'\'' strings, $tag$ bodies, nested comments, and BEGIN ATOMIC ... END function bodies
  MySql,       // also `name`, "text", backslash escapes, # comments, BEGIN ... END bodies in CREATE statements, and the DELIMITER command of its own client
  SqlServer,   // [name]; a script is cut into batches at lines that say GO (or GO and a count), not at ';'
  Sqlite,      // `name` and [name] as well; a CREATE TRIGGER ends at "END;"
  Oracle,      // also q'[text]'; PL/SQL (BEGIN, DECLARE, CREATE FUNCTION, PACKAGE, TRIGGER, TYPE ...) goes on to a line that is only "/", with its last ';'
  Db2,         // BEGIN ... END bodies, and "--#SET TERMINATOR @" lines as IBM's own client has them
  Redis,       // one command on each line; lines that start with # are comments
  Mongo,       // JavaScript-like calls: db.name.find({...}), ended by ';' or by the end of a line where all brackets are closed
};

// A statement's place in a script: without the blanks around it and without what ends it.
struct SqlSpan {
  uint64_t begin = 0, end = 0;
  uint32_t repeat = 1;   // how often it is to be run ("GO 5")
};

// Finds the statements of a script in order (empty ones, and ones that are only comments, are left out). False only when memory ran out.
[[nodiscard]] bool split_script(StringView script, SqlDialect dialect, List<SqlSpan>* out);
// The statement the caret at `offset` is in or right behind; between two, the one before it (the first one when there is none before). False if there is none.
[[nodiscard]] bool statement_at(const List<SqlSpan>& statements, uint64_t offset, SqlSpan* out);

// Appends `name` quoted as an identifier ("a""b", `a``b`, [a]]b]).
[[nodiscard]] bool append_identifier(String* out, SqlDialect dialect, StringView name);
// Appends `text` as a string literal ('it''s'). For values a program puts in a statement it shows; statements it runs take parameters instead.
[[nodiscard]] bool append_literal(String* out, SqlDialect dialect, StringView text);

}  // namespace database
