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
#include "Database/ConnectionOptions.hpp"
#include "Database/IConnection.hpp"
#include "Database/IDatabaseTransport.hpp"

namespace database {

// What a person is asked for to connect to a kind of database.
struct DbLoginFields {
  bool file = false;       // the database is a file: its path is the options' `database`, and nothing else is asked
  bool host = true;        // and the port
  bool database = true;    // the name of the database to start in (may be left empty)
  bool login = true;       // a user and a password
  bool user_required = true;
  bool tls = true;
  bool tls_negotiated = true;   // the server says whether it does TLS; if not, TlsMode::Prefer means a plain connection
  bool tls_strict = false;      // TlsMode::Strict is something else than Require here
  bool windows_login = false;   // the user can be one of Windows (LoginKind::Windows)
  const char* database_label = "Database";   // what the name is the name of ("Service" for Oracle)
  const char* usual_user = "";   // what the user's name commonly is ("postgres", "root", "sa")
};

// What it takes to talk to one kind of database. A driver is registered with the DatabaseManager and chosen by the scheme of the URL.
class IDatabaseDriver {
 public:
  // "postgres"
  virtual const char* name() const = 0;
  // What people call this kind of database: "PostgreSQL".
  virtual const char* display_name() const { return name(); }
  virtual DbLoginFields login_fields() const { return DbLoginFields(); }
  // Does a URL scheme ("postgres", "postgresql") belong to this driver?
  virtual bool handles_scheme(StringView scheme) const = 0;
  // The port used when the options have none.
  virtual uint16_t default_port() const = 0;
  // False for a driver that does not use the network (the database lives in the machine): it can connect when the manager has no transport.
  virtual bool needs_transport() const { return true; }
  // Connects, logs in and returns the open connection. The transport must stay valid for as long as the connection is used.
  virtual DbStatus connect(const ConnectionOptions& options, IDatabaseTransport& transport, UniquePointer<IConnection>* connection, DbError* error) = 0;
  // For a kind of database that is a file (login_fields().file): makes a new, empty one at `path`, where there must be none.
  virtual DbStatus create_database(StringView path, DbError* error) {
    (void)path;
    if (error) error->set(DbStatus::NotSupported, "this kind of database is not a file");
    return DbStatus::NotSupported;
  }

 protected:
  constexpr IDatabaseDriver() = default;
  ~IDatabaseDriver() = default;
};

}  // namespace database
