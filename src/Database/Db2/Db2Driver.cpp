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

#include "Database/Db2/Db2Driver.hpp"
#include "Database/Db2/Db2Connection.hpp"

namespace database::db2 {

uint16_t Db2Driver::default_port() const { return kDefaultPort; }

DbStatus Db2Driver::connect(const ConnectionOptions& options, IDatabaseTransport& transport, UniquePointer<IConnection>* connection, DbError* error) {
  DbError local(allocator_);
  DbError* e = error ? error : &local;
  const auto refuse = [e](DbStatus status, StringView text) {
    e->set(status, text);
    return status;
  };
  if (options.host.empty()) [[unlikely]] return refuse(DbStatus::InvalidArgument, "no host to connect to");
  if (options.user.empty()) [[unlikely]] return refuse(DbStatus::InvalidArgument, "Db2 needs a user name");
  if (options.database.empty()) [[unlikely]] return refuse(DbStatus::InvalidArgument, "Db2 needs the name of a database: a connection is always to one");
  if (options.login == LoginKind::Windows) [[unlikely]] return refuse(DbStatus::NotSupported, "logins with Windows accounts (Kerberos) are not supported for Db2");
  if (!random_) [[unlikely]] return refuse(DbStatus::NotSupported, "this system has no source of random numbers, which a login to Db2 needs");
  return Db2Connection::connect(allocator_, options, transport, *random_, connection, e);
}

}  // namespace database::db2
