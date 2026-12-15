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

namespace database::redis {

// The driver for Redis and Valkey servers (and others that speak their protocol): URLs of the form redis://[[user]:password@]host[:6379][/0][?sslmode=require],
// where the database is a number. Redis cannot ask a server whether it does TLS: the connection is encrypted from its first byte or not at all. So TLS is used
// when the options require it (or the scheme is rediss://), and TlsMode::Prefer means a plain connection.
class RedisDriver final : public IDatabaseDriver {
 public:
  static constexpr uint16_t kDefaultPort = 6379;

  explicit RedisDriver(allocators::IAllocator& allocator) : allocator_(allocator) {}

  const char* name() const override { return "redis"; }
  const char* display_name() const override { return "Redis / Valkey"; }
  DbLoginFields login_fields() const override {
    DbLoginFields fields;
    fields.user_required = false;
    fields.tls_negotiated = false;   // (a server for TLS takes nothing else, and one without it just hangs up)
    return fields;
  }
  bool handles_scheme(StringView scheme) const override { return scheme.equals("redis") || scheme.equals("valkey") || scheme.equals("rediss"); }
  uint16_t default_port() const override { return kDefaultPort; }
  DbStatus connect(const ConnectionOptions& options, IDatabaseTransport& transport, UniquePointer<IConnection>* connection, DbError* error) override;

 private:
  allocators::IAllocator& allocator_;
};

}  // namespace database::redis
