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

#include "Database/SqlServer/SqlServerDriver.hpp"
#include "Database/SqlServer/SqlServerConnection.hpp"
#include "Database/SqlServer/TdsProtocol.hpp"

namespace database::sqlserver {

uint16_t SqlServerDriver::default_port() const { return kDefaultPort; }

DbStatus SqlServerDriver::connect(const ConnectionOptions& options, IDatabaseTransport& transport, UniquePointer<IConnection>* connection, DbError* error) {
  DbError local(allocator_);
  DbError* e = error ? error : &local;
  if (options.host.empty()) [[unlikely]] {
    e->set(DbStatus::InvalidArgument, "no host to connect to");
    return DbStatus::InvalidArgument;
  }
  if (options.user.empty()) [[unlikely]] {
    e->set(DbStatus::InvalidArgument, "SQL Server needs a user name");
    return DbStatus::InvalidArgument;
  }
  const bool windows = options.login == LoginKind::Windows || options.user.view().contains('\\');
  if (windows && !windows_.random) [[unlikely]] {
    e->set(DbStatus::NotSupported, "this system has no source of random numbers, which a Windows login needs");
    return DbStatus::NotSupported;
  }
  return SqlServerConnection::connect(allocator_, options, transport, windows ? &windows_ : nullptr, connection, e);
}

}  // namespace database::sqlserver
