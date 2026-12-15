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
#include "Database/Mongo/MongoAuth.hpp"
#include "Database/Mongo/MongoCommands.hpp"
#include "Database/TextResultSet.hpp"

namespace database::mongo {

// A session with a MongoDB server, over OP_MSG (so 3.6 or later). Statements are calls of its shell or JSON commands (see MongoScript.hpp); several may follow each
// other, and nothing is run when one of them is not understood. Documents come back as a table (see MongoTable.hpp); all of a cursor is fetched, up to the options'
// max_result_bytes. messages() has what does not belong in the table: the _id of new documents, the names of new indexes, how many documents an update found.
//
// A user logs in with SCRAM-SHA-256, or SCRAM-SHA-1 where the server has no other for that user. The options cannot say in which database the user is kept
// (authSource): it is looked for in the options' database first, and in "admin" when that refuses.
//
// Names without a database refer to the options' database ("test" if they have none) until a "use". Transactions (which need sessions and a replica set) are not
// supported: begin() is NotSupported, and each statement takes effect by itself.
//
// request_cancel() while the server works on a command closes the connection: the server then stops reading for it (since MongoDB 4.2), but a write may still be done.
// Between two parts of a long answer the cursor is given back instead, and the connection stays.
class MongoConnection final : public IConnection {
 public:
  static DbStatus connect(allocators::IAllocator& allocator, const ConnectionOptions& options, IDatabaseTransport& transport, crypto::IRandom* random,
                          UniquePointer<IConnection>* connection, DbError* error);
  // Logs in over a stream that is already open (and TLS already started if `encrypted`).
  static DbStatus login(allocators::IAllocator& allocator, const ConnectionOptions& options, UniquePointer<stream::IStream> stream, bool encrypted,
                        crypto::IRandom* random, UniquePointer<IConnection>* connection, DbError* error);

  MongoConnection(allocators::IAllocator& allocator, const ConnectionOptions& options, UniquePointer<stream::IStream> stream, bool encrypted, crypto::IRandom* random);
  ~MongoConnection();
  MongoConnection(const MongoConnection&) = delete;
  MongoConnection& operator=(const MongoConnection&) = delete;

  const char* driver_name() const override { return "mongodb"; }
  bool is_open() const override { return open_; }
  StringView server_version() const override { return version_.view(); }
  bool encrypted() const override { return encrypted_; }
  using IConnection::execute;
  DbStatus execute(StringView text, ArrayView<const DbParam> params, UniquePointer<IResultSet>* result) override { return run(text, params, result, nullptr); }
  DbStatus execute_all(StringView text, DbResultList* results) override;
  DbStatus begin() override { return no_transactions(); }
  DbStatus commit() override { return no_transactions(); }
  DbStatus rollback() override { return no_transactions(); }
  bool in_transaction() const override { return false; }
  DbStatus ping() override;
  const DbError& last_error() const override { return error_; }
  void close() override;

  StringView messages() const override { return messages_.view(); }
  SqlDialect dialect() const override { return SqlDialect::Mongo; }
  bool can_cancel() const override { return true; }

  DbCatalogShape catalog_shape() const override;
  DbStatus current_scope(String* database, String* schema) override;
  DbStatus use_database(StringView name) override;
  DbStatus list_objects(DbObjectKind kind, const DbScope& scope, DbObjectList* out) override;
  DbStatus object_definition(DbObjectKind kind, const DbScope& scope, String* out) override;
  bool select_statement(DbObjectKind kind, const DbScope& scope, uint32_t limit, String* out) const override;

 private:
  static constexpr uint64_t kMaxControlMessage = 1u << 20;

  // --- Logging in
  DbStatus start_session(const ConnectionOptions& options);
  DbStatus hello(const ConnectionOptions& options);
  DbStatus authenticate(const ConnectionOptions& options, StringView source);
  DbStatus choose_mechanism(StringView user, StringView source, Mechanism* mechanism);

  // --- Commands. The reply of the last one is in reply() until the next.
  // Sends a command and reads its reply; a reply that says it failed is Server with error_ filled in.
  DbStatus command(StringView database, ConstByteView body);
  template <class Fill>
  DbStatus command(StringView database, Fill&& fill) {
    ByteBuffer body(allocator_);
    BsonWriter w(&body);
    const uint64_t start = w.begin();
    fill(w);
    w.end(start);
    return w.ok() ? command(database, body.view()) : no_memory();
  }
  DbStatus send(StringView database, ConstByteView body);
  DbStatus receive();
  DbStatus read(ByteView buffer, StringView where);
  DbStatus check_reply();
  BsonValue reply() const { return BsonValue{BsonType::Document, reply_.view().subview(reply_at_, reply_size_)}; }
  // Appends all documents of the cursor in the reply to `documents`, fetching what is not there yet. Not more than `limit` bytes: that is TooLarge.
  DbStatus fetch(ByteBuffer* documents, uint64_t limit);
  void give_back_cursor(StringView database, StringView collection, int64_t cursor);
  DbStatus server_time(int64_t* milliseconds);

  // --- Statements
  DbStatus run(StringView text, ArrayView<const DbParam> params, UniquePointer<IResultSet>* last, DbResultList* each);
  DbStatus check_script(StringView text, ArrayView<const DbParam> params);
  DbStatus run_statement(const MongoStatement& statement, const MongoClock& clock, TextResultSet* out);
  DbStatus show_answer(const MongoCommand& command, TextResultSet* out);
  DbStatus show_list(const BsonValue& list, TextResultSet* out, const MongoCommand& command);
  DbStatus show_write(const MongoCommand& command, TextResultSet* out);

  // --- What there is
  DbStatus list_databases(DbObjectList* out);
  DbStatus list_collections(StringView database, DbObjectKind kind, DbObjectList* out);
  DbStatus list_indexes(const DbScope& scope, DbObjectList* out);
  DbStatus list_fields(const DbScope& scope, DbObjectList* out);
  StringView database_of(const DbScope& scope) const { return scope.database.empty() ? database_.view() : scope.database; }

  DbStatus start_call();
  DbStatus broken(DbStatus status, StringView text);
  DbStatus failed(DbStatus status, StringView text) {
    error_.set(status, text);
    return status;
  }
  DbStatus no_memory() { return failed(DbStatus::OutOfMemory, "out of memory"); }
  DbStatus no_transactions() { return failed(DbStatus::NotSupported, "transactions are not supported for MongoDB"); }
  void set_server_error(const BsonValue& code, const BsonValue& name, const BsonValue& message);
  int64_t error_code() const { return error_code_; }

  allocators::IAllocator& allocator_;
  UniquePointer<stream::IStream> stream_;
  crypto::IRandom* random_;
  ByteBuffer out_, reply_;
  uint64_t reply_at_ = 0, reply_size_ = 0;   // where the document is in reply_
  String version_, database_, messages_;
  DbError error_;
  int64_t error_code_ = 0;      // MongoDB's number of the last error
  uint64_t max_result_bytes_;
  uint64_t max_message_bytes_ = 48000000;
  uint32_t query_timeout_ms_, timeout_ms_;
  uint32_t request_ = 0;
  bool open_ = true;
  bool encrypted_;
  bool old_hello_ = false;      // the server knows isMaster only
  bool secondary_ = false;      // a member of a replica set that does not take writes: it must be told that reading from it is meant
};

}  // namespace database::mongo
