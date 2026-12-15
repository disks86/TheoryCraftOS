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
#include "Database/Oracle/OracleDriver.hpp"
#include "Database/Oracle/OracleConnection.hpp"

namespace database::oracle {

uint16_t OracleDriver::default_port() const { return kDefaultPort; }

DbStatus OracleDriver::connect(const ConnectionOptions& options, IDatabaseTransport& transport, UniquePointer<IConnection>* connection, DbError* error) {
  const auto refuse = [&](DbStatus status, StringView text) {
    error->set(status, text);
    return status;
  };
  if (options.login == LoginKind::Windows) [[unlikely]] return refuse(DbStatus::NotSupported, "this driver logs in to Oracle only with a user and a password of the database");
  if (options.user.view().trimmed().empty()) [[unlikely]] return refuse(DbStatus::InvalidArgument, "Oracle needs a user to log in as");
  if (!random_) [[unlikely]] return refuse(DbStatus::NotSupported, "this system has no random numbers to give");
  return OracleConnection::connect(allocator_, options, transport, *random_, connection, error);
}

}  // namespace database::oracle
