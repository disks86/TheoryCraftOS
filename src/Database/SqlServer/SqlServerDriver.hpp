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
#include "Database/IDatabaseDriver.hpp"
#include "Database/SqlServer/WindowsSignIn.hpp"

namespace database::sqlserver {

// The driver for Microsoft SQL Server (2008 R2 and newer) and Azure SQL: URLs of the form sqlserver://user:password@host[:1433]/database[?sslmode=require]
// ("mssql" will do as well). The host may be followed by the name of an instance, host\instance: its port is asked of the machine's SQL Server Browser service
// unless it is given too. With ?login=windows, or a user written DOMAIN\user (SQL Server's own users cannot have a backslash in their names), the user is
// one of Windows (WindowsSignIn.hpp). sslmode=strict is TDS 8: TLS before anything else, for SQL Server 2022 and later.
class SqlServerDriver final : public IDatabaseDriver {
 public:
  // `windows`: what logins with Windows accounts need.
  explicit SqlServerDriver(allocators::IAllocator& allocator, const WindowsServices& windows = WindowsServices()) : allocator_(allocator), windows_(windows) {}
  void set_clock(uint64_t (*filetime)(void* context), void* context) {
    windows_.filetime = filetime;
    windows_.context = context;
  }

  const char* name() const override { return "sqlserver"; }
  const char* display_name() const override { return "SQL Server"; }
  DbLoginFields login_fields() const override {
    DbLoginFields f;
    f.usual_user = "sa";
    f.tls_strict = true;
    f.windows_login = windows_.random != nullptr;
    return f;
  }
  bool handles_scheme(StringView scheme) const override { return scheme.equals("sqlserver") || scheme.equals("mssql"); }
  uint16_t default_port() const override;
  DbStatus connect(const ConnectionOptions& options, IDatabaseTransport& transport, UniquePointer<IConnection>* connection, DbError* error) override;

 private:
  allocators::IAllocator& allocator_;
  WindowsServices windows_;
};

}  // namespace database::sqlserver
