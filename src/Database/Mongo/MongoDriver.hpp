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

namespace database::mongo {

// The driver for MongoDB servers (3.6 and later): URLs of the form mongodb://[user:password@]host[:27017][/database][?sslmode=require]. It talks to the one server the
// URL names (no lists of hosts, no mongodb+srv). A MongoDB server cannot be asked whether it does TLS: the connection is encrypted from its first byte or not at all, so
// TLS is used when the options require it, and TlsMode::Prefer means a plain connection. `random` (may be nullptr) is where the client nonce of a login and the _id of new
// documents come from; without it nobody can log in with a password, and the server makes the _id.
class MongoDriver final : public IDatabaseDriver {
 public:
  static constexpr uint16_t kDefaultPort = 27017;

  explicit MongoDriver(allocators::IAllocator& allocator, crypto::IRandom* random = nullptr) : allocator_(allocator), random_(random) {}
  void set_random(crypto::IRandom* random) { random_ = random; }

  const char* name() const override { return "mongodb"; }
  const char* display_name() const override { return "MongoDB"; }
  DbLoginFields login_fields() const override {
    DbLoginFields fields;
    fields.user_required = false;
    fields.tls_negotiated = false;   // (a server for TLS takes nothing else, and one without it just hangs up)
    return fields;
  }
  bool handles_scheme(StringView scheme) const override { return scheme.equals("mongodb") || scheme.equals("mongo"); }
  uint16_t default_port() const override { return kDefaultPort; }
  DbStatus connect(const ConnectionOptions& options, IDatabaseTransport& transport, UniquePointer<IConnection>* connection, DbError* error) override;

 private:
  allocators::IAllocator& allocator_;
  crypto::IRandom* random_;
};

}  // namespace database::mongo
