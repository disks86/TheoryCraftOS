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

// The database connections the user has given names to: where each database is and who signs in. They are rows of the system database, so every Database
// window shows the same ones and they are there again after a restart:
//
//   database_connections (connection_id INTEGER PRIMARY KEY, name TEXT, driver TEXT, host TEXT, port INTEGER, database_name TEXT, user_name TEXT, tls INTEGER,
//                         login INTEGER)
//
// Passwords are never written: one that was typed is kept in memory until the system stops, and asked for again after that. The system database itself is
// always in the list (kSystemId) and can be neither changed nor taken out. Every change is saved when the call returns. Safe to use from any thread.
#pragma once
#include "Database/ConnectionOptions.hpp"
#include "Database/Local/LocalDatabase.hpp"
#include "Database/Local/SystemSettings.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace desktop {

struct DatabaseSource {
  explicit DatabaseSource(allocators::IAllocator& allocator) : name(allocator), driver(allocator), host(allocator), database(allocator), user(allocator) {}
  DatabaseSource(DatabaseSource&&) = default;
  DatabaseSource& operator=(DatabaseSource&&) = default;

  uint32_t id = 0;         // 0: not saved yet
  String name;             // what the user calls it
  String driver;           // IDatabaseDriver::name(): "postgres"
  String host;
  uint16_t port = 0;       // 0: the usual one
  String database;         // the database to start in ("": the server's choice), or the path of the file
  String user;
  database::TlsMode tls = database::TlsMode::Prefer;
  database::LoginKind login = database::LoginKind::Database;
  bool system = false;     // the system database

  [[nodiscard]] bool copy_from(const DatabaseSource& other);
};

class DatabaseSources {
 public:
  static constexpr uint32_t kSystemId = 0x7FFFFFFF;
  static constexpr uint64_t kMaxSources = 500, kMaxTextBytes = 1024;

  // `database` (the system database; nullptr: the list is only kept in memory) must outlive this object.
  DatabaseSources(allocators::IAllocator& allocator, database::local::LocalDatabase* database);

  // The database inside the system, by its URL ("system://localhost/system"): the first in the list from now on.
  void set_system_database(StringView url);
  // Earlier versions of the Database window kept only the address of the last server: it becomes a connection, once.
  void take_over(database::local::SystemSettings& settings);

  // Goes up with every change, so a window can tell that its list is out of date.
  uint64_t version() const { return __atomic_load_n(&version_, __ATOMIC_ACQUIRE); }
  uint32_t count() const;
  // A copy of the one at `index` / with the number `id`. False if there is none.
  [[nodiscard]] bool at(uint32_t index, DatabaseSource* out) const;
  [[nodiscard]] bool find(uint32_t id, DatabaseSource* out) const;

  // Saves a connection: a new one if its id is 0. Returns its number, or 0 if it has no name or driver, the list is full, or it could not be written.
  uint32_t save(const DatabaseSource& source);
  // Takes one out (its password too). False if there is none or it could not be written.
  bool remove(uint32_t id);

  // The password typed for a connection, until the system stops.
  void set_password(uint32_t id, StringView password);
  bool has_password(uint32_t id) const;

  // What the database manager needs to open the connection, with the password that is known. `database` (if not empty) is the one to start in.
  [[nodiscard]] bool options(uint32_t id, StringView database, database::ConnectionOptions* out) const;

 private:
  struct Entry {
    explicit Entry(allocators::IAllocator& allocator) : source(allocator), password(allocator) {}
    Entry(Entry&&) = default;
    Entry& operator=(Entry&&) = default;
    DatabaseSource source;
    String password;
    bool password_known = false;
  };

  bool run(StringView sql, ArrayView<const database::DbParam> params);
  [[nodiscard]] bool add_login_column();
  void load();
  Entry* entry(uint32_t id);
  const Entry* entry(uint32_t id) const;
  void changed() { __atomic_fetch_add(&version_, uint64_t{1}, __ATOMIC_ACQ_REL); }

  allocators::IAllocator& allocator_;
  UniquePointer<database::local::LocalConnection> connection_;
  mutable kernel::Mutex mutex_;
  List<Entry> entries_;
  uint64_t version_ = 1;   // (atomic)
  uint32_t next_id_ = 1;
};

}  // namespace desktop
