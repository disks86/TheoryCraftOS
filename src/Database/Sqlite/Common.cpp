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

#include "Database/Sqlite/Common.hpp"

namespace database::sqlite {

const char* code_name(Code code) {
  switch (code) {
    case Code::Ok: return "SQLITE_OK";
    case Code::Error: return "SQLITE_ERROR";
    case Code::Internal: return "SQLITE_INTERNAL";
    case Code::Perm: return "SQLITE_PERM";
    case Code::Abort: return "SQLITE_ABORT";
    case Code::Busy: return "SQLITE_BUSY";
    case Code::Locked: return "SQLITE_LOCKED";
    case Code::NoMem: return "SQLITE_NOMEM";
    case Code::ReadOnly: return "SQLITE_READONLY";
    case Code::Interrupt: return "SQLITE_INTERRUPT";
    case Code::IoErr: return "SQLITE_IOERR";
    case Code::Corrupt: return "SQLITE_CORRUPT";
    case Code::NotFound: return "SQLITE_NOTFOUND";
    case Code::Full: return "SQLITE_FULL";
    case Code::CantOpen: return "SQLITE_CANTOPEN";
    case Code::Protocol: return "SQLITE_PROTOCOL";
    case Code::Schema: return "SQLITE_SCHEMA";
    case Code::TooBig: return "SQLITE_TOOBIG";
    case Code::Constraint: return "SQLITE_CONSTRAINT";
    case Code::Mismatch: return "SQLITE_MISMATCH";
    case Code::Misuse: return "SQLITE_MISUSE";
    case Code::Auth: return "SQLITE_AUTH";
    case Code::Range: return "SQLITE_RANGE";
    case Code::NotADb: return "SQLITE_NOTADB";
    case Code::BusySnapshot: return "SQLITE_BUSY_SNAPSHOT";
    case Code::ConstraintCheck: return "SQLITE_CONSTRAINT_CHECK";
    case Code::ConstraintForeignKey: return "SQLITE_CONSTRAINT_FOREIGNKEY";
    case Code::ConstraintNotNull: return "SQLITE_CONSTRAINT_NOTNULL";
    case Code::ConstraintPrimaryKey: return "SQLITE_CONSTRAINT_PRIMARYKEY";
    case Code::ConstraintTrigger: return "SQLITE_CONSTRAINT_TRIGGER";
    case Code::ConstraintUnique: return "SQLITE_CONSTRAINT_UNIQUE";
    case Code::ConstraintRowid: return "SQLITE_CONSTRAINT_ROWID";
    case Code::ConstraintDatatype: return "SQLITE_CONSTRAINT_DATATYPE";
  }
  return "SQLITE_ERROR";
}

const char* code_text(Code code) {
  switch (primary_code(code)) {
    case Code::Ok: return "not an error";
    case Code::Abort: return "query aborted";
    case Code::Busy: return "database is locked";
    case Code::Locked: return "database table is locked";
    case Code::NoMem: return "out of memory";
    case Code::ReadOnly: return "attempt to write a readonly database";
    case Code::Interrupt: return "interrupted";
    case Code::IoErr: return "disk I/O error";
    case Code::Corrupt: return "database disk image is malformed";
    case Code::Full: return "database or disk is full";
    case Code::CantOpen: return "unable to open database file";
    case Code::Protocol: return "locking protocol";
    case Code::Schema: return "database schema has changed";
    case Code::TooBig: return "string or blob too big";
    case Code::Constraint: return "constraint failed";
    case Code::Mismatch: return "datatype mismatch";
    case Code::Misuse: return "bad parameter or other API misuse";
    case Code::Range: return "column index out of range";
    case Code::NotADb: return "file is not a database";
    default: return "SQL logic error";
  }
}

}  // namespace database::sqlite
