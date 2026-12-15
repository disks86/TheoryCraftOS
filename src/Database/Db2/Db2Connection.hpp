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
#include "Database/Db2/DrdaChannel.hpp"
#include "Database/Db2/DrdaRows.hpp"
#include "Database/IConnection.hpp"
#include "Database/IDatabaseTransport.hpp"
#include "Database/TextResultSet.hpp"

namespace database::db2 {

// Which of the databases that talk DRDA the server is.
enum class Product : uint8_t {
  Luw,     // Db2 for Linux, UNIX and Windows
  Zos,     // Db2 for z/OS
  I,       // Db2 for i
  Derby,   // Apache Derby's network server
  Other,
};

// What is known of the server.
struct Server {
  explicit Server(allocators::IAllocator& allocator) : release(allocator), version(allocator) {}
  Product product = Product::Other;
  ServerTypes types;
  uint32_t sql_level = 7;        // of its SQL application manager: what the answers look like
  uint32_t security_level = 0;   // of its security manager: which encryption it may know
  bool utf8 = false;             // names in commands are in UTF-8 (else in EBCDIC)
  uint32_t major = 0;
  String release;                // as it says it: "SQL11058"
  String version;                // "11.5.8"
};

// A session with IBM Db2, over DRDA. Logs in with a user and a password, which are encrypted when the server can do that (DrdaSecurity.hpp).
//
// Every statement is prepared first: the server then says whether it gives rows, and what its parameters are, so that nothing has to be guessed from the text.
// A query's rows come in blocks of 32 KB, all of which are fetched. The text of an error is asked of the server (it only sends a number and some names by itself).
//
// Db2 is always in a transaction, and nothing says where one begins. Between begin() and commit() or rollback() this driver leaves it alone; otherwise it commits
// after each statement that worked and rolls back after each that did not. COMMIT and ROLLBACK as statements are the same as commit() and rollback().
//
// A statement is stopped (request_cancel(), or after the options' time limit) by telling the server on a second connection; this one stays usable then. Where
// the server has no such thing (Derby), or does not stop within five seconds, the connection is closed, which rolls back what it did.
class Db2Connection final : public IConnection, private IInterrupter {
 public:
  static constexpr uint32_t kMaxParameters = 32767;

  // Connects through `transport`, which must stay valid as long as the connection is used, and logs in.
  static DbStatus connect(allocators::IAllocator& allocator, const ConnectionOptions& options, IDatabaseTransport& transport, crypto::IRandom& random, UniquePointer<IConnection>* connection,
                          DbError* error);

  Db2Connection(allocators::IAllocator& allocator, const ConnectionOptions& options, IDatabaseTransport& transport, UniquePointer<stream::IStream> stream);
  ~Db2Connection();
  Db2Connection(const Db2Connection&) = delete;
  Db2Connection& operator=(const Db2Connection&) = delete;

  const char* driver_name() const override { return "db2"; }
  bool is_open() const override { return open_; }
  // "11.5.8"
  StringView server_version() const override { return server_.version.view(); }
  bool encrypted() const override { return encrypted_; }
  using IConnection::execute;
  // The output parameters of a procedure (all its parameters, in order) are a result of one row, before the results that it opens.
  DbStatus execute(StringView sql, ArrayView<const DbParam> params, UniquePointer<IResultSet>* result) override;
  DbStatus begin() override;
  DbStatus commit() override;
  DbStatus rollback() override;
  bool in_transaction() const override { return open_ && in_transaction_; }
  DbStatus ping() override { return execute("SELECT 1 FROM SYSIBM.SYSDUMMY1"); }
  const DbError& last_error() const override { return error_; }
  void close() override;

  // All the results of a script. It ends at the first statement that fails.
  DbStatus execute_all(StringView sql, DbResultList* results) override;
  StringView messages() const override { return messages_.view(); }
  SqlDialect dialect() const override { return SqlDialect::Db2; }
  bool can_cancel() const override { return true; }

  // --- The catalog (Db2Catalog.cpp). Only of Db2 for Linux, UNIX and Windows: the others keep theirs in other tables, and lists are NotSupported there.
  DbCatalogShape catalog_shape() const override;
  DbStatus current_scope(String* database, String* schema) override;
  DbStatus list_objects(DbObjectKind kind, const DbScope& scope, DbObjectList* out) override;
  // For a table: all of it put together from the catalog (columns, keys, checks, foreign keys, indexes, comments), but not where it is stored (table spaces,
  // partitions, compression). For views, materialized query tables, functions, procedures and triggers: the text they were made with. Also for sequences, types,
  // keys, foreign keys, indexes and schemas. NotSupported when there is nothing to show (a routine that is not written in SQL, or is obfuscated).
  DbStatus object_definition(DbObjectKind kind, const DbScope& scope, String* out) override;
  bool select_statement(DbObjectKind kind, const DbScope& scope, uint32_t limit, String* out) const override;

 private:
  struct Cursor;
  struct Outcome;
  class Execution;
  class Catalog;
  using ResultList = List<UniquePointer<TextResultSet>>;

  // --- Logging in (Db2Login.cpp)
  DbStatus login(const ConnectionOptions& options, crypto::IRandom& random);
  static void write_attributes(DrdaRequest& request, StringView program);
  static void read_attributes(ConstByteView body, Server* server);
  DbStatus agree_on_security(StringView user, StringView password, crypto::IRandom& random, ByteBuffer* credentials, uint16_t* mechanism);
  DbStatus open_database(ConstByteView credentials, uint16_t mechanism, crypto::IRandom& random);
  // What an answer that is not the expected one says about the failure of a login. Ok when it says nothing of the kind.
  DbStatus login_failed(const DrdaReply& reply);
  DbStatus read_database_answer(ConstByteView body);
  // Appends a name for a command, in the code that was agreed on, with blanks up to `width`.
  bool put_name(ByteBuffer* out, StringView text, uint32_t width) const;
  bool interrupt() override;

  // --- Statements (Db2Connection.cpp)
  DbStatus run(StringView sql, ArrayView<const DbParam> params, DbResultList* all, UniquePointer<IResultSet>* last);
  DbStatus run_statement(StringView sql, ArrayView<const DbParam> params, ResultList* results);
  // Sends request_ and gives the answer to `f(reply)`, which says whether it was something it knows; notes what is left in `outcome`. Anything but Ok means that
  // the connection is broken; what went wrong with the command is in `outcome`.
  template <class F>
  DbStatus converse(Outcome& outcome, F&& f);
  void note(const DrdaReply& reply, Outcome& outcome);
  // Runs one statement. Ok also when it failed: see `outcome`.
  DbStatus perform(StringView sql, ArrayView<const DbParam> params, ResultList* results, Outcome& outcome);
  DbStatus prepare(StringView sql, bool describe_input, List<SqlColumn>* columns, List<SqlColumn>* inputs, bool* unclear, Outcome& outcome);
  DbStatus bind_package(Outcome& outcome);
  DbStatus end_transaction(uint16_t command, Outcome& outcome);
  DbStatus end_transaction(uint16_t command);
  // Asks the server for the text of an SQLCODE. False when it has none to give.
  bool ask_message(const SqlCa& ca, String* text);
  DbStatus report(Outcome& outcome);       // what `outcome` means for the caller; sets error_
  void explain(Outcome& outcome);          // better texts for error_ and messages_, where the server has them
  DbStatus refuse(DbStatus status, StringView text);
  // Notes a failure of the conversation itself: the connection cannot be used any more.
  DbStatus broken(DbStatus status, StringView text);
  DbStatus no_memory() { return refuse(DbStatus::OutOfMemory, "out of memory"); }

  allocators::IAllocator& allocator_;
  DrdaChannel channel_;
  DrdaRequest request_;
  Server server_;
  ServerTypes answer_types_;     // of the answer that is being read
  SqlDaShape sqlda_shape_;
  ByteBuffer package_;           // names the package and section that statements run in
  String messages_;
  DbError error_;
  uint32_t query_timeout_ms_;
  uint64_t max_result_bytes_;
  bool in_transaction_ = false;
  bool bind_tried_ = false;
  bool has_no_texts_ = false;    // the server could not give the text of a message: do not ask again
  bool open_ = true;
  bool encrypted_ = false;

  // For the second connection that stops a statement.
  IDatabaseTransport& transport_;
  ByteBuffer interrupt_token_;
  String host_, database_, program_;
  uint16_t port_;
  TlsMode tls_;
  uint32_t connect_timeout_ms_;
};

}  // namespace database::db2
