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
// What the driver must know of the text of a statement: what kind it is, where its parameters are, what it makes.
#pragma once
#include "Database/DatabaseTypes.hpp"

namespace database::oracle {

enum class StatementKind : uint8_t {
  Query,      // SELECT, WITH: gives rows
  Change,     // INSERT, UPDATE, DELETE, MERGE
  Block,      // PL/SQL: BEGIN, DECLARE, CALL
  Definition, // CREATE, ALTER, DROP, GRANT and the others that end a transaction by themselves
  Other,      // COMMIT, SET ROLE, ALTER SESSION, LOCK TABLE, EXPLAIN PLAN ...
};
enum class TransactionWord : uint8_t { None, Starts, Ends };

// What CREATE or ALTER ... COMPILE is about, when that is something with PL/SQL in it.
struct CompiledObject {
  StringView type;           // as ALL_ERRORS calls it ("PACKAGE BODY"), in capitals; empty when it is nothing of the kind
  StringView schema, name;   // as they are written, with their quotes
  bool with_body = false;    // ALTER PACKAGE and ALTER TYPE: the body is compiled as well
};

struct StatementInfo {
  StatementKind kind = StatementKind::Other;
  TransactionWord transaction = TransactionWord::None;   // SET TRANSACTION; COMMIT, ROLLBACK (but not ROLLBACK TO a savepoint)
  bool returning = false;                                // a Change with RETURNING ... INTO, whose last parameters are filled by the server
  uint32_t first_returned = 0;                           // the number of the first of those, from 0
  CompiledObject compiled;
};
StatementInfo examine(StringView sql);

// Writes `sql` to `out` with its parameter markers as :1, :2, ... ("??" is a literal question mark); `count` is how many there are. Text in quotes (also q'[...]'), names in quotes
// and comments are left alone. With `offset`, a place in `out` is turned into the one in `sql` that it came from. False only when memory ran out.
[[nodiscard]] bool translate_markers(StringView sql, String* out, uint32_t* count, uint64_t* offset = nullptr);

// "CREATE TABLE", "INSERT": what a result says was done.
[[nodiscard]] bool append_statement_name(String* out, StringView sql);

// SCOTT for scott, and Scott for "Scott": a name as the server's catalog has it.
[[nodiscard]] bool append_catalog_name(String* out, StringView written);

// The SQLSTATE for an error number (the server sends none), or "".
StringView sqlstate_of(uint32_t error);

}  // namespace database::oracle
