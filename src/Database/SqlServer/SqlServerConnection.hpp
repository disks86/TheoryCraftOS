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
#include "Database/IConnection.hpp"
#include "Database/IDatabaseTransport.hpp"
#include "Database/ConnectionOptions.hpp"
#include "Database/SqlServer/TdsAnswer.hpp"
#include "Database/SqlServer/WindowsSignIn.hpp"

namespace database::sqlserver {

// A session with Microsoft SQL Server or Azure SQL, over TDS 7.4 (older servers answer with 7.3, which is the same for what is used here). Logs in with a
// user and password of SQL Server's own or of Windows (Entra logins are not supported). When the connection is to be encrypted all of it is, from before
// the login, and with TlsMode::Strict from the first byte (TDS 8); what TLS cannot be had for is as TlsMode says. Azure may send a client on to another server, which is followed.
//
// SQL without parameters goes to the server as a batch, SQL with parameters as a call of sp_executesql with the values as typed parameters (bigint, bit,
// float, nvarchar, varbinary), so they never become part of the SQL. Two things follow from the latter: a temporary table it makes is gone when it ends,
// and a NULL has no type and stands in the SQL as the word NULL. The text of values is described in TdsTypes.hpp.
//
// An answer over the size limit is read to its end and dropped. A statement that runs longer than the query timeout, or that is cancelled, is stopped on
// the server and the connection stays usable (unlike PostgreSQL's driver, which closes it after a timeout).
class SqlServerConnection final : public IConnection {
 public:
  static constexpr uint32_t kMaxRoutes = 10;        // how often a login may be sent on to another server
  static constexpr uint32_t kMaxParameters = 2098;  // 2100 with the two that sp_executesql has itself

  static constexpr uint32_t kBrowserTries = 3;      // how often the directory of instances is asked (a datagram can be lost)

  // Connects through `transport` and logs in; with `windows` (which must outlive the call) the user is one of Windows.
  static DbStatus connect(allocators::IAllocator& allocator, const ConnectionOptions& options, IDatabaseTransport& transport, const WindowsServices* windows, UniquePointer<IConnection>* connection, DbError* error);

  SqlServerConnection(allocators::IAllocator& allocator, const ConnectionOptions& options, UniquePointer<stream::IStream> stream);
  ~SqlServerConnection();
  SqlServerConnection(const SqlServerConnection&) = delete;
  SqlServerConnection& operator=(const SqlServerConnection&) = delete;

  const char* driver_name() const override { return "sqlserver"; }
  bool is_open() const override { return open_; }
  // "16.0.1000"
  StringView server_version() const override { return session_.version.view(); }
  bool encrypted() const override { return encrypted_; }
  using IConnection::execute;
  DbStatus execute(StringView sql, ArrayView<const DbParam> params, UniquePointer<IResultSet>* result) override;
  DbStatus begin() override { return execute("BEGIN TRANSACTION"); }
  DbStatus commit() override { return execute("COMMIT TRANSACTION"); }
  DbStatus rollback() override { return execute("ROLLBACK TRANSACTION"); }
  bool in_transaction() const override { return open_ && session_.transaction != 0; }
  DbStatus ping() override { return execute("SELECT 1"); }
  const DbError& last_error() const override { return error_; }
  void close() override;

  // All the results of a batch. SQL Server goes on with a batch after most errors, so there can also be results from behind the statement that failed.
  DbStatus execute_all(StringView sql, DbResultList* results) override;
  StringView messages() const override { return messages_.view(); }
  SqlDialect dialect() const override { return SqlDialect::SqlServer; }
  bool can_cancel() const override { return true; }

  // --- The catalog (SqlServerCatalog.cpp)
  DbCatalogShape catalog_shape() const override;
  DbStatus current_scope(String* database, String* schema) override;
  DbStatus use_database(StringView name) override;
  DbStatus list_objects(DbObjectKind kind, const DbScope& scope, DbObjectList* out) override;
  // For a table: all of it put together from the catalog (columns, keys, checks, foreign keys, indexes, periods of system-versioned tables), but not where
  // it is stored (file groups, partitions, compression). For views, procedures, functions and triggers: the text they were made with. Also for sequences,
  // types, keys, foreign keys and indexes (all in the schema that have the name), schemas and databases. NotSupported when there is nothing to show (an
  // encrypted procedure, one in an assembly).
  DbStatus object_definition(DbObjectKind kind, const DbScope& scope, String* out) override;
  bool select_statement(DbObjectKind kind, const DbScope& scope, uint32_t limit, String* out) const override;

 private:
  // --- Logging in (SqlServerLogin.cpp)
  // `*other_instance`: the server is not the instance that was named.
  DbStatus prelogin(const ConnectionOptions& options, StringView instance, bool can_encrypt, bool* start_tls, bool* other_instance);
  DbStatus login(const ConnectionOptions& options, const Endpoint& endpoint, const WindowsServices* windows);
  DbStatus read_login_answer(const ConnectionOptions& options);
  DbStatus start_tls(IDatabaseTransport& transport, const Endpoint& endpoint, TlsFraming framing);
  void ask_edition();

  // Runs SQL and gives the last result to `last` or all to `all`.
  DbStatus run(StringView sql, ArrayView<const DbParam> params, DbResultList* all, UniquePointer<IResultSet>* last);
  DbStatus refuse(DbStatus status, StringView text);
  // Notes a failure of the conversation itself: the connection cannot be used any more.
  DbStatus broken(DbStatus status, StringView text);
  DbStatus no_memory() { return refuse(DbStatus::OutOfMemory, "out of memory"); }
  void put_headers(bool* fits);
  bool put_type_and_value(const DbParam& param);
  bool put_text_parameter(StringView text);

  // --- The catalog
  class Catalog;
  bool modern() const { return azure_ || session_.major >= 13; }   // has what came with SQL Server 2016 (Azure calls itself 12 and has everything)

  allocators::IAllocator& allocator_;
  TdsChannel channel_;
  Session session_;
  ByteBuffer out_;
  String messages_;
  DbError error_;
  uint32_t query_timeout_ms_;
  uint64_t max_result_bytes_;
  uint32_t edition_ = 0;     // SERVERPROPERTY('EngineEdition'): 5 is Azure SQL Database
  bool azure_ = false;
  bool open_ = true;
  bool encrypted_ = false;
};

}  // namespace database::sqlserver
