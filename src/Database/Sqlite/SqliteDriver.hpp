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

// The driver for SQLite 3 database files: the engine is part of the driver, so there is no server, and the options' `database` is the path of the file.
//
//   SqliteDriver driver(allocator, &files);
//   manager.add_driver(&driver);
//   driver.create_database("/Desktop/Documents/notes.db", &error);   // (only for a new one)
//   manager.connect("sqlite:///Desktop/Documents/notes.db", &connection, &error);
//
// Connections to the same file share it: each sees what the others have committed, and only one changes it at a time (another waits for a second, then fails with
// SQLITE_BUSY, "database is locked"). What it knows about open files stays inside this system: a disk that another machine uses at the same time is not locked for it.
#pragma once
#include "Database/IDatabaseDriver.hpp"
#include "Database/Sqlite/SharedFile.hpp"

namespace database::sqlite {

class SqliteDriver final : public IDatabaseDriver {
 public:
  explicit SqliteDriver(allocators::IAllocator& allocator, filesystem::IFileSystem* files = nullptr) : allocator_(allocator), files_(files), registry_(allocator) {}
  SqliteDriver(const SqliteDriver&) = delete;
  SqliteDriver& operator=(const SqliteDriver&) = delete;

  // Where the files are. It has to outlive the connections, like the driver.
  void set_file_system(filesystem::IFileSystem* files) { files_ = files; }

  const char* name() const override { return "sqlite"; }
  const char* display_name() const override { return "SQLite"; }
  DbLoginFields login_fields() const override {
    DbLoginFields fields;
    fields.file = true;
    fields.host = fields.database = fields.login = fields.user_required = fields.tls = fields.tls_negotiated = false;
    return fields;
  }
  bool handles_scheme(StringView scheme) const override { return scheme.equals_ignore_case("sqlite") || scheme.equals_ignore_case("sqlite3"); }
  uint16_t default_port() const override { return 0; }
  bool needs_transport() const override { return false; }
  // The file must exist (":memory:" is a database in memory, which only this connection has).
  DbStatus connect(const ConnectionOptions& options, IDatabaseTransport& transport, UniquePointer<IConnection>* connection, DbError* error) override;
  // Makes a new, empty database file. Fails if there is something at `path` already.
  DbStatus create_database(StringView path, DbError* error) override;

 private:
  allocators::IAllocator& allocator_;
  filesystem::IFileSystem* files_;
  FileRegistry registry_;
};

}  // namespace database::sqlite
