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

// A connection to an SQLite database file, for programs that do not care which database they talk to. The engine in this folder does the work; here are the
// parameters, the answers as text (the way SQLite's own shell prints values) and the lists of what is in the database.
#pragma once
#include "Database/IConnection.hpp"
#include "Database/Sqlite/Engine.hpp"
#include "Database/TextResultSet.hpp"

namespace database::sqlite {

class SqliteConnection final : public IConnection, private ICancelSource {
 public:
  SqliteConnection(allocators::IAllocator& allocator, FileRegistry& registry, filesystem::IFileSystem* files, uint64_t max_result_bytes)
      : allocator_(allocator), engine_(allocator, registry, files), max_result_bytes_(max_result_bytes), error_(allocator) {
    engine_.set_cancel(this);
  }
  ~SqliteConnection() { close(); }

  // Opens the file. `create`: makes an empty one if there is none.
  DbStatus open(StringView path, bool create);

  const char* driver_name() const override { return "sqlite"; }
  bool is_open() const override { return open_; }
  // The version of SQLite whose language this is.
  StringView server_version() const override { return "3.46.1"; }
  bool encrypted() const override { return false; }
  DbStatus execute(StringView sql, ArrayView<const DbParam> params, UniquePointer<IResultSet>* result) override;
  using IConnection::execute;
  DbStatus execute_all(StringView sql, DbResultList* results) override;
  DbStatus begin() override { return execute("BEGIN"); }
  DbStatus commit() override { return execute("COMMIT"); }
  DbStatus rollback() override { return execute("ROLLBACK"); }
  bool in_transaction() const override { return open_ && engine_.in_transaction(); }
  DbStatus ping() override { return open_ ? DbStatus::Ok : closed(); }
  const DbError& last_error() const override { return error_; }
  // Rolls back what is open.
  void close() override;
  SqlDialect dialect() const override { return SqlDialect::Sqlite; }
  bool can_cancel() const override { return true; }

  // --- SqliteCatalog.cpp
  DbCatalogShape catalog_shape() const override;
  DbStatus list_objects(DbObjectKind kind, const DbScope& scope, DbObjectList* out) override;
  DbStatus object_definition(DbObjectKind kind, const DbScope& scope, String* out) override;

 private:
  bool cancel_wanted() const override { return cancel_requested(); }
  DbStatus run(StringView sql, ArrayView<const DbParam> params, UniquePointer<IResultSet>* last, DbResultList* all);
  DbStatus fail();               // turns what the engine noted into an error of the connection
  DbStatus fail(DbStatus status, StringView text) {
    error_.set(status, text);
    return status;
  }
  DbStatus closed() { return fail(DbStatus::Closed, "the connection is closed"); }
  bool find_for_catalog(StringView name, Table** out);

  allocators::IAllocator& allocator_;
  Engine engine_;
  uint64_t max_result_bytes_;
  DbError error_;
  bool open_ = false;
};

}  // namespace database::sqlite
