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

#pragma once
#include "Database/Catalog.hpp"
#include "Database/IResultSet.hpp"
#include "Database/SqlScript.hpp"
#include "Utility/UniquePointer.hpp"

namespace database {

using DbResultList = List<UniquePointer<IResultSet>>;

// One session with a database server. Calls wait for the server (a connection is used by one thread at a time) and return a DbStatus; on a
// failure last_error() has the details. A connection whose conversation with the server broke (DbStatus::ConnectionLost or Protocol) is closed:
// open another. Destroying the connection (its UniquePointer) closes it.
//
//   UniquePointer<IConnection> db;
//   if (manager.connect("postgres://app:secret@db.example.com/shop", &db, &error) != DbStatus::Ok) return;
//   const DbParam args[] = {DbParam::from_int(42), DbParam::from_text("paid")};
//   UniquePointer<IResultSet> rows;
//   if (db->execute("SELECT id, total FROM orders WHERE customer = ? AND state = ?", args, &rows) == DbStatus::Ok)
//     for (uint64_t r = 0; r < rows->row_count(); ++r) use(rows->text(r, 0), rows->text(r, 1));
class IConnection {
 public:
  virtual const char* driver_name() const = 0;
  virtual bool is_open() const = 0;
  // The server's own version text ("16.2"), or "".
  virtual StringView server_version() const = 0;
  // True once the connection is encrypted with TLS.
  virtual bool encrypted() const = 0;

  // Runs one SQL statement. A "?" in the SQL stands for the next entry of `params` (the driver turns it into its own marker; write "??" for a
  // literal question mark; "?" inside quotes and comments is left alone), so the values never become part of the SQL text. `result` (may be
  // nullptr when the answer is not wanted) receives the rows, or, for a statement without rows, just what it did. Without parameters the SQL
  // may hold several statements separated by ';' (the result is the last one's).
  virtual DbStatus execute(StringView sql, ArrayView<const DbParam> params, UniquePointer<IResultSet>* result) = 0;
  DbStatus execute(StringView sql, UniquePointer<IResultSet>* result = nullptr) { return execute(sql, ArrayView<const DbParam>(), result); }

  // Transactions: statements between begin() and commit() take effect together, rollback() drops them.
  virtual DbStatus begin() = 0;
  virtual DbStatus commit() = 0;
  virtual DbStatus rollback() = 0;
  virtual bool in_transaction() const = 0;

  // Asks the server whether it is still there.
  virtual DbStatus ping() = 0;

  virtual const DbError& last_error() const = 0;
  // Ends the session politely. Safe to call twice.
  virtual void close() = 0;

  // --- For programs that let a person work with the database
  // Runs `sql` and collects every answer it gives (a batch or a stored procedure can give several), in order. When a statement in it fails, `results`
  // keeps the answers that came before.
  virtual DbStatus execute_all(StringView sql, DbResultList* results) {
    UniquePointer<IResultSet> one;
    const DbStatus status = execute(sql, &one);
    if (status == DbStatus::Ok && one && !results->push_back(util::move(one))) [[unlikely]] return DbStatus::OutOfMemory;
    return status;
  }
  // What the server said besides its answers while it ran the last statement (notices, warnings, what PRINT wrote), a line each; "" for nothing.
  virtual StringView messages() const { return StringView(); }
  virtual SqlDialect dialect() const { return SqlDialect::Standard; }

  // Asks for the statement that is running to be stopped: the one call that may come from another thread than the one that uses the connection. It
  // returns at once; execute() then returns DbStatus::Cancelled soon (or its answer, if that was faster). The connection stays usable where the
  // database allows it. Does nothing when nothing is running, or when the driver cannot (can_cancel()).
  void request_cancel() { __atomic_store_n(&cancel_requested_, true, __ATOMIC_RELEASE); }
  virtual bool can_cancel() const { return false; }

  // --- What there is in the database. Names are given and taken without quotes.
  virtual DbCatalogShape catalog_shape() const { return DbCatalogShape(); }
  // The database and schema that names without one refer to now ("" where there is no such thing).
  virtual DbStatus current_scope(String* database, String* schema) {
    database->clear();
    schema->clear();
    return DbStatus::Ok;
  }
  // Makes names without a database refer to `name` from now on. NotSupported where that takes another connection (DbCatalogShape::cross_database).
  virtual DbStatus use_database(StringView name) {
    (void)name;
    return DbStatus::NotSupported;
  }
  // The objects of one kind in one place, in the order of their names (columns in the order of the table); `out` is replaced.
  virtual DbStatus list_objects(DbObjectKind kind, const DbScope& scope, DbObjectList* out) {
    (void)kind;
    (void)scope;
    out->clear();
    return DbStatus::NotSupported;
  }
  // The statement that makes the object `scope.object` (CREATE TABLE ...), as the server has it or put together from what it says about the object.
  virtual DbStatus object_definition(DbObjectKind kind, const DbScope& scope, String* out) {
    (void)kind;
    (void)scope;
    out->clear();
    return DbStatus::NotSupported;
  }
  // A statement that reads the first `limit` rows of a table, view or collection (or the value of a key). False if the kind has no rows.
  virtual bool select_statement(DbObjectKind kind, const DbScope& scope, uint32_t limit, String* out) const {
    if (kind != DbObjectKind::Table && kind != DbObjectKind::View && kind != DbObjectKind::MaterializedView) return false;
    out->clear();
    if (!out->append("SELECT * FROM ")) [[unlikely]] return false;
    if (!scope.database.empty() && catalog_shape().cross_database && (!append_identifier(out, dialect(), scope.database) || !out->push_back('.'))) [[unlikely]] return false;
    if (!scope.schema.empty() && (!append_identifier(out, dialect(), scope.schema) || !out->push_back('.'))) [[unlikely]] return false;
    return append_identifier(out, dialect(), scope.object) && out->append(" LIMIT ") && out->append_uint(limit);
  }

  constexpr IConnection() = default;
  ~IConnection() = default;

  // For drivers: whether the running statement is to be stopped. A driver clears it when a statement starts and looks while it waits or works.
  bool cancel_requested() const { return __atomic_load_n(&cancel_requested_, __ATOMIC_ACQUIRE); }
  void clear_cancel() { __atomic_store_n(&cancel_requested_, false, __ATOMIC_RELEASE); }

 private:
  bool cancel_requested_ = false;   // (atomic)
};

}  // namespace database
