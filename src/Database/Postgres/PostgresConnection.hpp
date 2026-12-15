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
#include "Database/ConnectionOptions.hpp"
#include "Database/IConnection.hpp"
#include "Database/IDatabaseTransport.hpp"
#include "Database/TextResultSet.hpp"
#include "Utility/ByteBuffer.hpp"

namespace database::postgres {

// A session with a PostgreSQL server (protocol 3.0). Logs in with a password the server asks for in any of the ways PostgreSQL has had since
// 7.4: clear text, MD5 and SCRAM-SHA-256 (not the -PLUS variant with channel binding; Kerberos, GSSAPI, SSPI and client certificates are not
// supported). A statement without parameters goes to the server as a simple query; one with parameters uses the extended protocol with the
// values sent as text, so they never become part of the SQL. Answers come back as text (TextResultSet); `bytea` columns are read in their hex form.
// request_cancel() is served the way PostgreSQL wants it: a second connection carries the cancel request, and the statement then ends with an error.
// The objects of the database are read from its system catalogs (PostgresCatalog.cpp); other databases of the server take a connection of their own.
// COPY is not supported. Statements are limited by the options' query timeout and results by their size limit; a timeout closes the connection
// (the server may still be working on the statement).
class PostgresConnection final : public IConnection {
 public:
  // Connects through `transport` and logs in. `random` is needed for SCRAM-SHA-256 (it gives the client nonce).
  static DbStatus connect(allocators::IAllocator& allocator, const ConnectionOptions& options, IDatabaseTransport& transport, crypto::IRandom* random,
                          UniquePointer<IConnection>* connection, DbError* error);
  // Logs in over a stream that is already open (and TLS already started if `encrypted`).
  static DbStatus login(allocators::IAllocator& allocator, const ConnectionOptions& options, UniquePointer<stream::IStream> stream, bool encrypted,
                        crypto::IRandom* random, UniquePointer<IConnection>* connection, DbError* error, IDatabaseTransport* transport = nullptr);

  PostgresConnection(allocators::IAllocator& allocator, const ConnectionOptions& options, UniquePointer<stream::IStream> stream, bool encrypted);
  ~PostgresConnection();
  PostgresConnection(const PostgresConnection&) = delete;
  PostgresConnection& operator=(const PostgresConnection&) = delete;

  const char* driver_name() const override { return "postgres"; }
  bool is_open() const override { return open_; }
  StringView server_version() const override { return version_.view(); }
  bool encrypted() const override { return encrypted_; }
  using IConnection::execute;
  DbStatus execute(StringView sql, ArrayView<const DbParam> params, UniquePointer<IResultSet>* result) override;
  DbStatus begin() override { return execute("BEGIN"); }
  DbStatus commit() override { return execute("COMMIT"); }
  DbStatus rollback() override { return execute("ROLLBACK"); }
  bool in_transaction() const override { return open_ && tx_status_ != 'I'; }
  DbStatus ping() override { return execute("SELECT 1"); }
  const DbError& last_error() const override { return error_; }
  void close() override;

  DbStatus execute_all(StringView sql, DbResultList* results) override;
  StringView messages() const override { return messages_.view(); }
  SqlDialect dialect() const override { return SqlDialect::Postgres; }
  bool can_cancel() const override { return transport_ && has_key_; }
  DbCatalogShape catalog_shape() const override;
  DbStatus current_scope(String* database, String* schema) override;
  DbStatus list_objects(DbObjectKind kind, const DbScope& scope, DbObjectList* out) override;
  DbStatus object_definition(DbObjectKind kind, const DbScope& scope, String* out) override;

 private:
  DbStatus authenticate(const ConnectionOptions& options, crypto::IRandom* random);
  DbStatus startup(const ConnectionOptions& options, crypto::IRandom* random);
  // Sends a statement (see execute()).
  DbStatus send_statement(StringView sql, ArrayView<const DbParam> params);
  // Collects the server's answers up to ReadyForQuery: all of them in `results`, in order (those before an error too).
  DbStatus collect(DbResultList* results);
  // Called while nothing arrives: sends the cancel request once when one was asked for.
  bool waiting();
  void send_cancel();
  void note_key(ConstByteView body);
  DbStatus table_definition(const DbScope& scope, String* out);
  // 16 for "16.2 (Debian 16.2-1)"; 0 when the server did not say.
  uint32_t major_version() const {
    uint32_t n = 0;
    for (const char c : version_.view()) {
      const uint32_t digit = static_cast<uint32_t>(c - '0');
      if (digit > 9 || n > 1000) break;
      n = n * 10 + digit;
    }
    return n;
  }
  DbStatus send_pending();
  DbStatus read_message(char* type);
  // Notes a failure of the conversation itself: the connection cannot be used any more.
  DbStatus broken(DbStatus status, StringView text);
  void read_error_fields(ConstByteView body);
  DbStatus encode_parameter(const DbParam& param, String* text, bool* is_null);

  static constexpr uint64_t kMaxControlMessage = 1u << 20;
  static constexpr uint64_t kMaxMessages = 64u << 10;   // of notices kept for one statement

  allocators::IAllocator& allocator_;
  UniquePointer<stream::IStream> stream_;
  ByteBuffer out_, body_;
  String version_;
  DbError error_;
  uint32_t query_timeout_ms_;
  uint32_t read_timeout_ms_ = 0;   // for the answer that is waited for now
  uint64_t max_result_bytes_;
  IDatabaseTransport* transport_ = nullptr;   // for the cancel request (nullptr: it cannot be sent)
  String host_, messages_;
  uint16_t port_ = 0;
  TlsMode tls_ = TlsMode::Prefer;
  uint32_t connect_timeout_ms_ = ConnectionOptions::kDefaultConnectTimeoutMs;
  uint32_t key_process_ = 0, key_secret_ = 0;
  bool has_key_ = false, cancel_sent_ = false;
  bool open_ = true;
  bool encrypted_;
  char tx_status_ = 'I';   // 'I' idle, 'T' in a transaction, 'E' in a failed transaction
};

}  // namespace database::postgres
