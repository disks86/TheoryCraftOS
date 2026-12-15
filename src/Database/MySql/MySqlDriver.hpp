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

namespace database::mysql {

// The driver for MySQL (5.7 and later) and MariaDB servers: URLs of the form mysql://user:password@host[:3306]/database[?sslmode=require], or mariadb://.
// `random` (may be nullptr) is needed to send a password encrypted with the server's RSA key, which caching_sha2_password and sha256_password do on a
// connection without TLS; every other login works without it.
class MySqlDriver final : public IDatabaseDriver {
 public:
  static constexpr uint16_t kDefaultPort = 3306;

  explicit MySqlDriver(allocators::IAllocator& allocator, crypto::IRandom* random = nullptr) : allocator_(allocator), random_(random) {}
  void set_random(crypto::IRandom* random) { random_ = random; }

  const char* name() const override { return "mysql"; }
  const char* display_name() const override { return "MySQL / MariaDB"; }
  DbLoginFields login_fields() const override {
    DbLoginFields fields;
    fields.usual_user = "root";
    return fields;
  }
  bool handles_scheme(StringView scheme) const override { return scheme.equals("mysql") || scheme.equals("mariadb"); }
  uint16_t default_port() const override { return kDefaultPort; }
  DbStatus connect(const ConnectionOptions& options, IDatabaseTransport& transport, UniquePointer<IConnection>* connection, DbError* error) override;

 private:
  allocators::IAllocator& allocator_;
  crypto::IRandom* random_;
};

}  // namespace database::mysql
