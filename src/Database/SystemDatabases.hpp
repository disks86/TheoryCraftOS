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
#include "Database/DatabaseManager.hpp"
#include "Database/Db2/Db2Driver.hpp"
#include "Database/Mongo/MongoDriver.hpp"
#include "Database/MySql/MySqlDriver.hpp"
#include "Database/Net/NetworkTransport.hpp"
#include "Database/Oracle/OracleDriver.hpp"
#include "Database/Postgres/PostgresDriver.hpp"
#include "Database/Redis/RedisDriver.hpp"
#include "Database/SqlServer/SqlServerDriver.hpp"
#include "Database/Sqlite/SqliteDriver.hpp"
#include "Network/Kerberos/ServerKdcTransport.hpp"

namespace database {

// The database access this system offers: the drivers it has (PostgreSQL, MySQL and MariaDB, SQL Server, Oracle, Db2, SQLite files, MongoDB, Redis) behind one
// DatabaseManager, reaching servers over the machine's network interfaces. Programs are given the manager and ask it for connections by URL; they never see which driver answers.
//
//   database::SystemDatabases databases(allocator, network, &random);
//   databases.manager().connect("postgres://user:password@db.example.com/app", &connection, &error);
//
// `random` is where logins get their nonce (it must be initialized); `tls` (may be nullptr) lets connections be encrypted - the trust store,
// random source and clock for the handshake. SQLite databases are files: they can be opened once set_file_system() was called. Everything given must outlive this object.
class SystemDatabases {
 public:
  SystemDatabases(allocators::IAllocator& allocator, network::IServerNetwork& network, crypto::IRandom* random, const network::TlsConfig* tls = nullptr)
      : transport_(network, allocator, tls), postgres_(allocator, random), mysql_(allocator, random), kdc_(network), sql_server_(allocator, sqlserver::WindowsServices{random, &kdc_, nullptr, nullptr}), oracle_(allocator, random), db2_(allocator, random), sqlite_(allocator, nullptr),
        mongo_(allocator, random), redis_(allocator), manager_(allocator, &transport_) {
    manager_.add_driver(&postgres_);
    manager_.add_driver(&mysql_);
    manager_.add_driver(&sql_server_);
    manager_.add_driver(&oracle_);
    manager_.add_driver(&db2_);
    manager_.add_driver(&sqlite_);
    manager_.add_driver(&mongo_);
    manager_.add_driver(&redis_);
  }
  SystemDatabases(const SystemDatabases&) = delete;
  SystemDatabases& operator=(const SystemDatabases&) = delete;

  DatabaseManager& manager() { return manager_; }
  NetworkTransport& transport() { return transport_; }
  // The time as a Windows FILETIME, for logins with Windows accounts.
  void set_clock(uint64_t (*filetime)(void* context), void* context) { sql_server_.set_clock(filetime, context); }
  void set_file_system(filesystem::IFileSystem* files) { sqlite_.set_file_system(files); }

 private:
  NetworkTransport transport_;
  postgres::PostgresDriver postgres_;
  mysql::MySqlDriver mysql_;
  network::kerberos::ServerKdcTransport kdc_;   // (for logins with Windows accounts)
  sqlserver::SqlServerDriver sql_server_;
  oracle::OracleDriver oracle_;
  db2::Db2Driver db2_;
  sqlite::SqliteDriver sqlite_;
  mongo::MongoDriver mongo_;
  redis::RedisDriver redis_;
  DatabaseManager manager_;
};

}  // namespace database
