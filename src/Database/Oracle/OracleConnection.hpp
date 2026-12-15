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
#include "Database/Oracle/OracleAnswer.hpp"
#include "Database/Oracle/OracleText.hpp"
#include "Database/TextResultSet.hpp"

namespace database::oracle {

// A session with an Oracle server (12.1 to 23ai), over TNS and TTC as Oracle's own "thin" drivers speak them. Logs in with a user and password of the database (the password
// never goes out unless the server has shown that it knows it as well, and then encrypted for this session). With TLS all of it is encrypted, from the first byte. What Oracle calls native network encryption is another thing
// and is not supported, nor are logins with tokens, wallets, Kerberos or the operating system.
//
// The database to connect to is a service ("freepdb1", "orcl.example.com"), or with a colon before it the SID of an instance (":XE"). A user can ask for an administrator's
// rights as in SQL*Plus: "sys as sysdba".
//
// A statement outside of begin() and commit() is committed when it succeeds. Oracle has no statement that begins a transaction: begin() only stops that until commit() or
// rollback(), or until a statement that always commits (CREATE, DROP, ...). SQL may hold several statements, each ended by ';', or by a line "/" after PL/SQL.
// Parameters go to the server as values with types (NUMBER, BINARY_DOUBLE, VARCHAR2 or NVARCHAR2, RAW, CLOB, BLOB, and BOOLEAN in PL/SQL; elsewhere a truth value is 1 or
// 0, since only 23ai knows any other). When a PL/SQL block or a RETURNING ... INTO clause gives parameters a value, those values are the result, in columns called ":1", ":2" and so on.
// An empty text is NULL to Oracle.
//
// Dates and times with a time zone of the session's are in UTC. What PL/SQL writes with DBMS_OUTPUT is in messages(), as is what is wrong with a procedure that was made with errors
// in it (which counts as made). The text of values is described in OracleValues.hpp.
//
// An answer over the size limit is dropped. A statement that runs longer than the query timeout, or that is cancelled, is stopped on the server and the connection stays usable.
class OracleConnection final : public IConnection {
 public:
  static constexpr uint32_t kMaxRedirects = 10;      // how often a listener may send a client on
  static constexpr uint32_t kMaxParameters = 65535;
  static constexpr uint32_t kFetchRows = 250;        // asked for at a time
  static constexpr uint64_t kResultCost = 256;       // what a result counts for besides its rows

  // Connects through `transport` and logs in. `random` is where the keys of the login come from.
  static DbStatus connect(allocators::IAllocator& allocator, const ConnectionOptions& options, IDatabaseTransport& transport, crypto::IRandom& random, UniquePointer<IConnection>* connection,
                          DbError* error);

  OracleConnection(allocators::IAllocator& allocator, const ConnectionOptions& options, UniquePointer<stream::IStream> stream);
  ~OracleConnection();
  OracleConnection(const OracleConnection&) = delete;
  OracleConnection& operator=(const OracleConnection&) = delete;

  const char* driver_name() const override { return "oracle"; }
  bool is_open() const override { return open_; }
  // "19.3.0.0.0"
  StringView server_version() const override { return session_.version.view(); }
  bool encrypted() const override { return encrypted_; }
  using IConnection::execute;
  DbStatus execute(StringView sql, ArrayView<const DbParam> params, UniquePointer<IResultSet>* result) override { return run(sql, params, nullptr, result); }
  DbStatus begin() override;
  DbStatus commit() override { return end_transaction(function::kCommit); }
  DbStatus rollback() override { return end_transaction(function::kRollback); }
  bool in_transaction() const override { return open_ && explicit_; }
  DbStatus ping() override;
  const DbError& last_error() const override { return error_; }
  void close() override;

  // Every statement's result, the results that PL/SQL gives out with DBMS_SQL.RETURN_RESULT, and the cursors inside of rows.
  DbStatus execute_all(StringView sql, DbResultList* results) override { return run(sql, ArrayView<const DbParam>(), results, nullptr); }
  StringView messages() const override { return messages_.view(); }
  SqlDialect dialect() const override { return SqlDialect::Oracle; }
  bool can_cancel() const override { return true; }

  // --- The catalog (OracleCatalog.cpp)
  DbCatalogShape catalog_shape() const override;
  DbStatus current_scope(String* database, String* schema) override;
  // Packages are among the procedures. What belongs to a schema and what to the server itself is as ORACLE_MAINTAINED says.
  DbStatus list_objects(DbObjectKind kind, const DbScope& scope, DbObjectList* out) override;
  // What DBMS_METADATA says, or where that may not be used (or has nothing) a statement put together from the catalog: without storage, partitions and the like.
  DbStatus object_definition(DbObjectKind kind, const DbScope& scope, String* out) override;
  bool select_statement(DbObjectKind kind, const DbScope& scope, uint32_t limit, String* out) const override;

 private:
  // --- Logging in (OracleLogin.cpp)
  struct Account {
    StringView name;
    uint32_t mode = 0;
  };
  static Account account_of(StringView user);
  // `redirect`: where the listener sends the client, "(ADDRESS...)", a zero and the new connect string; or nothing.
  DbStatus greet(IDatabaseTransport& transport, const Endpoint& endpoint, StringView connect_string, bool redirected, String* redirect);
  DbStatus login(const ConnectionOptions& options, crypto::IRandom& random);
  bool put_protocol(MessageWriter& out);
  bool put_data_types(MessageWriter& out, bool ends_marked);
  void put_login_start(MessageWriter& out, const Account& account, const ConnectionOptions& options);
  bool read_protocol();
  bool read_data_types();
  DbStatus prove_password(const Account& account, const ConnectionOptions& options, crypto::IRandom& random, const AnswerReader& challenge);
  void set_version(StringView number);
  DbStatus login_failed(const AnswerReader& answer);
  void prepare_session();

  // --- Calls
  struct Bind;
  // One statement, whose first byte is at `offset` in what the program gave. `quietly`: it is the driver's own.
  struct Request {
    StringView sql;
    ArrayView<const DbParam> params;
    StringView script;
    uint64_t offset = 0;
    bool quietly = false;
  };
  DbStatus run(StringView sql, ArrayView<const DbParam> params, DbResultList* all, UniquePointer<IResultSet>* last);
  DbStatus run_statement(const Request& request, DbResultList* all, UniquePointer<IResultSet>* last, uint64_t* used);
  DbStatus finish_statement(const Request& request, const StatementInfo& info, AnswerReader& answer, ArrayView<const Column> binds, DbResultList* all,
                            UniquePointer<IResultSet>* last, uint64_t* used);
  DbStatus ask(StringView sql, ArrayView<const DbParam> params, UniquePointer<IResultSet>* rows);   // the driver's own question
  // Puts what goes before a call (cursors to close, large objects to free) and the call's own header into out_.
  void put_call(MessageWriter& out, uint8_t code);
  // Sends out_ and reads the answer. The server's own errors are in the answer, not in the status.
  DbStatus call(AnswerReader& answer);
  DbStatus simple_call(uint8_t code);
  DbStatus settle();
  void undo_quietly();
  DbStatus end_transaction(uint8_t code);
  void put_column(MessageWriter& out, const Column& column);
  void put_execute(MessageWriter& out, StringView sql, const StatementInfo& info, ArrayView<const Column> columns, ArrayView<const Bind> binds, ConstByteView values, bool commit);
  void put_define(MessageWriter& out, Cursor& cursor);
  DbStatus make_binds(const Request& request, const StatementInfo& info, List<Column>* columns, List<Bind>* binds, ByteBuffer* values);
  // Reads all the rows of the answer's query. The cursors in them go to `nested` as results, or are closed when that is nullptr. `asked`: the columns have been defined.
  DbStatus collect(AnswerReader& answer, const Request& request, bool asked, UniquePointer<TextResultSet>* out, DbResultList* nested, uint64_t* used, uint32_t depth);
  DbStatus add_value(AnswerReader& answer, const Cell& cell, TextResultSet* out, uint64_t limit);
  DbStatus collect_cursor(Cursor& cursor, const Request& request, DbResultList* all, UniquePointer<IResultSet>* last, uint64_t* used, uint32_t depth);
  DbStatus collect_returned(AnswerReader& answer, ArrayView<const Column> binds, UniquePointer<TextResultSet>* out);
  DbStatus keep(UniquePointer<TextResultSet> result, DbResultList* all, UniquePointer<IResultSet>* last, uint64_t* used);
  void close_cursor(uint32_t id);
  void read_output();
  void read_compile_errors(const CompiledObject& object);

  // --- Large objects (OracleLob.cpp)
  struct LobCall {
    uint32_t operation = 0;
    uint64_t offset = 0;
    uint64_t amount = 0;
    bool has_amount = false;
    ConstByteView data;
  };
  DbStatus lob_call(const LobCall& what, ByteBuffer* locator, ByteBuffer* contents, uint64_t limit, uint64_t* amount);
  DbStatus create_temporary(uint8_t type, uint8_t form, ByteBuffer* locator);
  DbStatus store_temporary(uint8_t type, uint8_t form, ConstByteView contents, ByteBuffer* locator);
  // Appends the contents as a cell has them: text, \x..., JSON. *too_large: they are over `limit`.
  DbStatus fetch_lob(uint8_t type, uint8_t form, ConstByteView locator, uint64_t limit, String* out, bool* too_large);
  void free_if_temporary(ConstByteView locator);

  DbStatus refuse(DbStatus status, StringView text);
  DbStatus broken(DbStatus status, StringView text);   // nothing more can be said on this connection
  DbStatus no_memory() { return refuse(DbStatus::OutOfMemory, "out of memory"); }
  // The answer holds an error: makes it the connection's.
  DbStatus server_error(const AnswerReader& answer, const Request* request);

  class Catalog;

  allocators::IAllocator& allocator_;
  TnsChannel channel_;
  Session session_;
  ByteBuffer out_;
  String messages_;
  DbError error_;
  List<uint32_t> closing_;        // cursors the server can forget, which it is told with the next call
  ByteBuffer freeing_;            // and the locators of its temporary large objects
  uint32_t query_timeout_ms_;
  uint64_t max_result_bytes_;
  bool open_ = true;
  bool encrypted_ = false;
  bool explicit_ = false;         // between begin() and commit()
  bool has_output_ = false;       // DBMS_OUTPUT is there and switched on
  bool stopped_ = false;          // the last call was broken off: cancelled, or
  bool out_of_time_ = false;      //   because it took too long
  bool asked_ = false;            // a call of this statement was to be broken off, whether it was or not
};

}  // namespace database::oracle
