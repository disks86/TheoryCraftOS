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
#include "Database/ConnectionOptions.hpp"
#include "Database/IConnection.hpp"
#include "Database/IDatabaseTransport.hpp"
#include "Database/Redis/RedisProtocol.hpp"
#include "Database/Redis/RedisText.hpp"
#include "Database/TextResultSet.hpp"

namespace database::redis {

// A session with a Redis or Valkey server. It asks for version 3 of the protocol (HELLO 3) and stays with version 2 where the server does not know that (before
// Redis 6). A statement is one command on each line, typed as in redis-cli (see RedisText.hpp); answers come back as tables (see RedisShape.hpp). A statement
// of several lines runs them one after another, stops at the first error, and answers with the last one's table.
//
// Transactions are those of Redis: after begin() (MULTI) commands are only collected, each answering QUEUED; commit() (EXEC) runs them together. When one of them
// fails there the others still take effect, and commit() returns Server with what went wrong.
//
// SUBSCRIBE, MONITOR and the like are refused: they turn the connection into a stream of messages without an end. What the server tells by itself (client side
// caching) is skipped. The connection does not follow the redirections of a cluster (the MOVED error says where a key is).
//
// Redis cannot stop a command from the connection that waits for it: request_cancel() closes the connection (the server gives up a waiting BLPOP then, and finishes
// a command that is working).
class RedisConnection final : public IConnection {
 public:
  static constexpr uint32_t kMaxListedKeys = 10000;   // list_objects(Entry) stops there, and messages() says so

  static DbStatus connect(allocators::IAllocator& allocator, const ConnectionOptions& options, IDatabaseTransport& transport, UniquePointer<IConnection>* connection,
                          DbError* error);
  // Logs in over a stream that is already open (and TLS already started if `encrypted`).
  static DbStatus login(allocators::IAllocator& allocator, const ConnectionOptions& options, UniquePointer<stream::IStream> stream, bool encrypted,
                        UniquePointer<IConnection>* connection, DbError* error);

  RedisConnection(allocators::IAllocator& allocator, const ConnectionOptions& options, UniquePointer<stream::IStream> stream, bool encrypted);
  ~RedisConnection();
  RedisConnection(const RedisConnection&) = delete;
  RedisConnection& operator=(const RedisConnection&) = delete;

  const char* driver_name() const override { return "redis"; }
  bool is_open() const override { return open_; }
  StringView server_version() const override { return version_.view(); }
  bool encrypted() const override { return encrypted_; }
  using IConnection::execute;
  DbStatus execute(StringView text, ArrayView<const DbParam> params, UniquePointer<IResultSet>* result) override;
  DbStatus execute_all(StringView text, DbResultList* results) override;
  DbStatus begin() override;
  DbStatus commit() override;
  DbStatus rollback() override;
  bool in_transaction() const override { return open_ && in_transaction_; }
  DbStatus ping() override;
  const DbError& last_error() const override { return error_; }
  void close() override;

  StringView messages() const override { return messages_.view(); }
  SqlDialect dialect() const override { return SqlDialect::Redis; }
  bool can_cancel() const override { return true; }

  DbCatalogShape catalog_shape() const override;
  DbStatus current_scope(String* database, String* schema) override;
  DbStatus use_database(StringView name) override;
  DbStatus list_objects(DbObjectKind kind, const DbScope& scope, DbObjectList* out) override;
  bool select_statement(DbObjectKind kind, const DbScope& scope, uint32_t limit, String* out) const override;

 private:
  static constexpr uint64_t kReadBytes = 16384;   // how much is asked of the stream at once

  struct KnownKey {
    String name, type;
  };
  struct Queued {
    String command;
    int64_t database = -1;   // of a SELECT: it takes effect with EXEC
  };

  DbStatus start_session(const ConnectionOptions& options);
  DbStatus hello(const ConnectionOptions& options, bool* understood);
  DbStatus authenticate(const ConnectionOptions& options);
  DbStatus read_version();

  // Runs the commands of a text; `each` (may be nullptr) gets every answer, `last` (may be nullptr) the last one.
  DbStatus run(StringView text, ArrayView<const DbParam> params, UniquePointer<IResultSet>* last, DbResultList* each);
  DbStatus run_command(ArrayView<const StringView> words, UniquePointer<TextResultSet>* result);
  // False (with error_ set) for a command that would leave the connection unable to answer others.
  bool allowed(ArrayView<const StringView> words);
  // What a command that went well changes about the connection.
  DbStatus follow(ArrayView<const StringView> words);
  DbStatus follow_exec();

  // Sends one command and reads its answer (into parser_); an error answer is Server with error_ filled in.
  DbStatus call(ArrayView<const StringView> words);
  DbStatus send();
  DbStatus read_reply();
  DbStatus start_call();   // for the functions that a program calls: clears what the last one left
  DbStatus broken(DbStatus status, StringView text);
  DbStatus failed(DbStatus status, StringView text) {
    error_.set(status, text);
    return status;
  }
  DbStatus no_memory() { return failed(DbStatus::OutOfMemory, "out of memory"); }
  void set_server_error(StringView text);
  ReplyRef answer() const { return ReplyRef(parser_.reply()); }

  DbStatus list_databases(DbObjectList* out);
  DbStatus list_keys(DbObjectList* out);
  DbStatus scan_keys(List<String>* names, bool* more);
  DbStatus key_types(const List<String>& names, DbObjectList* out);

  allocators::IAllocator& allocator_;
  UniquePointer<stream::IStream> stream_;
  ByteBuffer out_, in_;
  uint64_t in_at_ = 0;          // how much of in_ has been used
  ReplyParser parser_;
  String version_, messages_;
  DbError error_;
  List<Queued> queued_;         // the commands waiting for EXEC
  List<KnownKey> known_keys_;   // what list_objects() saw, in the order of the names: select_statement() wants a key's type
  uint32_t query_timeout_ms_, timeout_ms_;
  int64_t database_ = 0;
  bool open_ = true;
  bool encrypted_;
  bool in_transaction_ = false;
};

}  // namespace database::redis
