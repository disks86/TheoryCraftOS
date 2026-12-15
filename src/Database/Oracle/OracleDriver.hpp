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
#include "Crypto/Random.hpp"
#include "Database/IDatabaseDriver.hpp"

namespace database::oracle {

// The driver for Oracle databases (12.1 to 23ai): URLs of the form oracle://user:password@host[:1521]/service[?sslmode=require]. See OracleConnection for what can stand
// for the service and for the user. A listener for TLS ("TCPS", usually on port 2484) takes nothing but TLS, from the first byte, and the others none at all: the connection is encrypted when the
// options require it, and TlsMode::Prefer means a plain one. `random` (may be nullptr) is where the keys of a login come from; without it nobody can log in.
class OracleDriver final : public IDatabaseDriver {
 public:
  explicit OracleDriver(allocators::IAllocator& allocator, crypto::IRandom* random = nullptr) : allocator_(allocator), random_(random) {}
  void set_random(crypto::IRandom* random) { random_ = random; }

  const char* name() const override { return "oracle"; }
  const char* display_name() const override { return "Oracle"; }
  DbLoginFields login_fields() const override {
    DbLoginFields fields;
    fields.database_label = "Service";
    fields.tls_negotiated = false;
    return fields;
  }
  bool handles_scheme(StringView scheme) const override { return scheme.equals("oracle"); }
  uint16_t default_port() const override;
  DbStatus connect(const ConnectionOptions& options, IDatabaseTransport& transport, UniquePointer<IConnection>* connection, DbError* error) override;

 private:
  allocators::IAllocator& allocator_;
  crypto::IRandom* random_;
};

}  // namespace database::oracle
