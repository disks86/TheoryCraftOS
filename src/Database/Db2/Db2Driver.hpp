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

namespace database::db2 {

// The driver for IBM Db2: URLs of the form db2://user:password@host[:50000]/database[?sslmode=require] ("ibmdb2" will do as well). Made for Db2 for Linux, UNIX
// and Windows; Db2 for z/OS and for i and Apache Derby's network server talk the same protocol and can be worked with, but for the lists of what is in them.
// Db2 does TLS on a port of its own, from the first byte: there is nothing to ask, so a connection is only encrypted when that is required.
class Db2Driver final : public IDatabaseDriver {
 public:
  // `random`: for the secret that the password is encrypted with. Without one there are no connections.
  Db2Driver(allocators::IAllocator& allocator, crypto::IRandom* random) : allocator_(allocator), random_(random) {}

  const char* name() const override { return "db2"; }
  const char* display_name() const override { return "IBM Db2"; }
  DbLoginFields login_fields() const override {
    DbLoginFields f;
    f.usual_user = "db2inst1";
    f.tls_negotiated = false;
    return f;
  }
  bool handles_scheme(StringView scheme) const override { return scheme.equals("db2") || scheme.equals("ibmdb2"); }
  uint16_t default_port() const override;
  DbStatus connect(const ConnectionOptions& options, IDatabaseTransport& transport, UniquePointer<IConnection>* connection, DbError* error) override;

 private:
  allocators::IAllocator& allocator_;
  crypto::IRandom* random_;
};

}  // namespace database::db2
