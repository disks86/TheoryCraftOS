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
#include "Database/MySql/MySqlAuth.hpp"
#include "Database/MySql/MySqlValue.hpp"
#include "Database/TextResultSet.hpp"

namespace database::mysql {

// A session with a MySQL or MariaDB server. The server speaks first; TLS starts after its greeting when both sides can (and must, with TlsMode::Require), then
// the password is proven in one of the ways of MySqlAuth.hpp. A statement without parameters goes to the server as text (COM_QUERY, several statements at once
// are fine); one with parameters is prepared, run with the values apart from the SQL, and closed again. The values of both come back as the same text
// (TextResultSet, see MySqlValue.hpp). LOAD DATA LOCAL is refused: a server could ask for any file. Statements are limited by the options' query timeout
// and results by their size limit; a timeout closes the connection (the server may still be working on the statement).
//
// Cancelling opens a second connection that tells the server to KILL the QUERY of this one, so the options (with the password) are kept while it is open, and
// the transport must stay valid.
//
// For a CALL, execute() gives the last rows the procedure selected (the CALL's own answer has none); execute_all() gives every answer.
class MySqlConnection final : public IConnection {
 public:
  // Connects through `transport` and logs in. `random` (may be nullptr): see MySqlDriver.
  static DbStatus connect(allocators::IAllocator& allocator, const ConnectionOptions& options, IDatabaseTransport& transport, crypto::IRandom* random,
                          UniquePointer<IConnection>* connection, DbError* error);

  MySqlConnection(allocators::IAllocator& allocator, IDatabaseTransport& transport, crypto::IRandom* random);
  ~MySqlConnection();
  MySqlConnection(const MySqlConnection&) = delete;
  MySqlConnection& operator=(const MySqlConnection&) = delete;

  const char* driver_name() const override { return "mysql"; }
  bool is_open() const override { return open_; }
  // "8.0.36", "10.11.6-MariaDB"
  StringView server_version() const override { return version_.view(); }
  bool encrypted() const override { return encrypted_; }
  using IConnection::execute;
  DbStatus execute(StringView sql, ArrayView<const DbParam> params, UniquePointer<IResultSet>* result) override;
  DbStatus execute_all(StringView sql, DbResultList* results) override;
  DbStatus begin() override { return execute("START TRANSACTION"); }
  DbStatus commit() override { return execute("COMMIT"); }
  DbStatus rollback() override { return execute("ROLLBACK"); }
  bool in_transaction() const override { return open_ && (status_flags_ & kStatusInTransaction) != 0; }
  DbStatus ping() override { return simple_command(Command::Ping, StringView()); }
  const DbError& last_error() const override { return error_; }
  // What the statement said about itself ("Records: 3  Duplicates: 0  Warnings: 1") and the warnings it gave.
  StringView messages() const override { return messages_.view(); }
  SqlDialect dialect() const override { return SqlDialect::MySql; }
  bool can_cancel() const override { return true; }
  void close() override;

  // --- The catalog (MySqlCatalog.cpp)
  DbCatalogShape catalog_shape() const override;
  DbStatus current_scope(String* database, String* schema) override;
  DbStatus use_database(StringView name) override { return simple_command(Command::InitDb, name); }
  DbStatus list_objects(DbObjectKind kind, const DbScope& scope, DbObjectList* out) override;
  DbStatus object_definition(DbObjectKind kind, const DbScope& scope, String* out) override;

 private:
  // Where the answers to a statement go: all of them, or just the last one.
  struct Answers {
    DbResultList* all = nullptr;
    UniquePointer<TextResultSet> last;
  };
  // The packet that ends an answer.
  struct Ending {
    uint64_t affected = 0;
    uint32_t warnings = 0;
  };
  class StatementNames;

  // --- The connection phase
  DbStatus open(const ConnectionOptions& options);
  DbStatus read_greeting();
  DbStatus start_tls(const Endpoint& endpoint);
  DbStatus send_login();
  DbStatus authenticate();
  DbStatus login_failed();
  // Puts the first answer of a login method in `out`.
  DbStatus answer_challenge(AuthMethod method, ByteBuffer* out);
  // Sends the password (or asks for the key to encrypt it with first, for which the plugins have their own byte).
  DbStatus send_password(uint8_t key_request);
  void set_nonce(ConstByteView nonce);

  // --- Packets
  void begin_packet();
  void begin_command(Command command);
  DbStatus send_packet(bool complete);
  // Reads one payload into body_, of which at most `keep` bytes are kept; body_size_ is how long it was.
  DbStatus read_packet(uint64_t keep);
  DbStatus read_bytes(ByteView buffer);
  // The first byte of body_, which says what kind of packet it is; -1 for an empty one.
  int header() const { return body_.size() ? body_.view()[0] : -1; }
  bool parse_ending(Ending* ending);
  void read_error(ConstByteView body);
  // The status for the ERR packet in body_; the connection is closed when the error says the server has ended the session.
  DbStatus server_error();
  // Notes a failure of the conversation itself: the connection cannot be used any more.
  DbStatus broken(DbStatus status, StringView text);
  DbStatus fail(DbStatus status, StringView text);

  // --- Statements
  DbStatus start_statement();
  DbStatus finish_statement(DbStatus status);
  DbStatus run(StringView sql, ArrayView<const DbParam> params, Answers* answers);
  DbStatus run_text(StringView sql, Answers* answers);
  DbStatus run_prepared(StringView sql, ArrayView<const DbParam> params, Answers* answers);
  DbStatus prepare(StringView sql, uint32_t* statement, uint32_t* markers);
  DbStatus send_execute(uint32_t statement, ArrayView<const DbParam> params);
  void close_statement(uint32_t statement);
  DbStatus simple_command(Command command, StringView argument);
  // Collects the answers of the server to one command.
  DbStatus collect(StringView sql, bool binary, Answers* answers);
  DbStatus read_columns(uint64_t count, TextResultSet* rows, List<ColumnFormat>* columns);
  DbStatus skip_definitions(uint32_t count);
  DbStatus add_row(const List<ColumnFormat>& columns, bool binary, TextResultSet* rows);
  DbStatus add_warnings();
  bool add_message(StringView text);

  // --- Cancelling
  void look_for_cancel();
  void kill_query();
  // Makes sure a KILL that came too late for its statement does not hit the next one.
  DbStatus settle_kill();
  DbStatus refresh_status();

  // --- The catalog
  // Runs a query of the catalog's own; `*rows` is never null after Ok.
  DbStatus query(StringView sql, ArrayView<const DbParam> params, UniquePointer<TextResultSet>* rows);
  DbStatus list_databases(DbObjectList* out);
  DbStatus list_tables(DbObjectKind kind, const DbScope& scope, DbObjectList* out);
  DbStatus list_routines(DbObjectKind kind, const DbScope& scope, DbObjectList* out);
  DbStatus list_triggers(const DbScope& scope, DbObjectList* out);
  DbStatus list_events(const DbScope& scope, DbObjectList* out);
  DbStatus list_columns(const DbScope& scope, DbObjectList* out);
  DbStatus list_keys(const DbScope& scope, DbObjectList* out);
  DbStatus add_check_clauses(const DbScope& scope, DbObjectList* out);
  DbStatus list_foreign_keys(const DbScope& scope, DbObjectList* out);
  DbStatus list_indexes(const DbScope& scope, DbObjectList* out);

  static constexpr uint64_t kMaxControlPacket = 1u << 20;

  allocators::IAllocator& allocator_;
  IDatabaseTransport& transport_;
  crypto::IRandom* random_;
  UniquePointer<stream::IStream> stream_;
  ConnectionOptions options_;   // (its own copy)
  ByteBuffer out_, body_, nonce_;
  uint64_t body_size_ = 0;
  String version_, messages_;
  DbError error_;
  uint32_t version_number_ = 0;   // 80036 for 8.0.36
  uint32_t connection_id_ = 0;
  uint32_t server_capabilities_ = 0, capabilities_ = 0;
  uint32_t status_flags_ = 0;
  uint32_t last_warnings_ = 0;    // of the statement that ran last
  uint32_t read_timeout_ms_ = 0;
  uint8_t sequence_ = 0;
  uint8_t server_charset_ = 0;
  AuthMethod method_ = AuthMethod::Native;
  bool waiting_for_key_ = false;
  bool mariadb_ = false;
  bool open_ = false;
  bool encrypted_ = false;
  bool kill_sent_ = false;
};

}  // namespace database::mysql
