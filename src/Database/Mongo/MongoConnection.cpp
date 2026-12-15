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
#include "Database/Mongo/MongoConnection.hpp"
#include "Database/Mongo/MongoDriver.hpp"
#include "Database/Mongo/MongoTable.hpp"
#include "Database/NumberText.hpp"
#include "Database/StreamIo.hpp"

namespace database::mongo {

namespace {
constexpr uint32_t kOpReply = 1, kOpMsg = 2013;
constexpr uint32_t kHeaderBytes = 16;
constexpr uint32_t kChecksumPresent = 1;             // a flag of OP_MSG: four more bytes at the end
constexpr uint32_t kRequiredFlags = 0xFFFF;          // a flag among these that is not known makes a message unreadable
constexpr int64_t kAuthenticationFailed = 18, kCommandNotFound = 59;

DbStatus from_stream(stream::StreamStatus s) {
  switch (s) {
    case stream::StreamStatus::Ok: return DbStatus::Ok;
    case stream::StreamStatus::TimedOut: return DbStatus::Timeout;
    case stream::StreamStatus::OutOfMemory: return DbStatus::OutOfMemory;
    case stream::StreamStatus::Cancelled: return DbStatus::Cancelled;
    default: return DbStatus::ConnectionLost;
  }
}

uint32_t load32(ConstByteView b, uint64_t at) { return uint32_t{b[at]} | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24); }

int64_t int_field(const BsonValue& document, StringView name, int64_t otherwise = 0) {
  BsonValue v;
  int64_t n;
  return bson_find(document, name, &v) && v.get_int(&n) ? n : otherwise;
}
StringView text_field(const BsonValue& document, StringView name) {
  BsonValue v;
  return bson_find(document, name, &v) ? v.string() : StringView();
}
bool flag_field(const BsonValue& document, StringView name) {
  BsonValue v;
  return bson_find(document, name, &v) && v.truth();
}
}  // namespace

MongoConnection::MongoConnection(allocators::IAllocator& allocator, const ConnectionOptions& options, UniquePointer<stream::IStream> stream, bool encrypted, crypto::IRandom* random)
    : allocator_(allocator),
      stream_(util::move(stream)),
      random_(random),
      out_(allocator),
      reply_(allocator),
      version_(allocator),
      database_(allocator),
      messages_(allocator),
      error_(allocator),
      max_result_bytes_(options.max_result_bytes),
      query_timeout_ms_(options.query_timeout_ms),
      timeout_ms_(options.connect_timeout_ms),
      encrypted_(encrypted) {}

MongoConnection::~MongoConnection() { close(); }

void MongoConnection::close() {
  if (!open_) return;
  open_ = false;
  if (stream_) stream_->close();   // (the protocol has no goodbye)
}

DbStatus MongoConnection::broken(DbStatus status, StringView text) {
  error_.set(status, text);
  open_ = false;
  if (stream_) stream_->close();
  return status;
}

DbStatus MongoConnection::start_call() {
  if (!open_) [[unlikely]] return failed(DbStatus::Closed, "the connection is closed");
  clear_cancel();
  error_.clear();
  messages_.clear();
  timeout_ms_ = query_timeout_ms_;
  return DbStatus::Ok;
}

// --- Messages

DbStatus MongoConnection::send(StringView database, ConstByteView body) {
  out_.clear();
  ++request_;
  // The header (the length is filled in at the end), no flags, and one section: the command with the database's name added to it.
  bool ok = out_.put32(0) && out_.put32(request_) && out_.put32(0) && out_.put32(kOpMsg) && out_.put32(0) && out_.put8(0);
  BsonWriter w(&out_);
  const uint64_t start = w.begin();
  w.put_elements_of(body);
  w.put_string("$db", database);
  if (secondary_) {
    const uint64_t preference = w.begin("$readPreference");
    w.put_string("mode", "primaryPreferred");
    w.end(preference);
  }
  w.end(start);
  if (!ok || !w.ok()) [[unlikely]] {
    out_.clear();
    return no_memory();
  }
  if (out_.size() > max_message_bytes_) [[unlikely]] {
    out_.clear();
    return failed(DbStatus::TooLarge, "the statement is larger than the server takes");
  }
  ok = out_.patch32(0, static_cast<uint32_t>(out_.size()));
  stream_->set_write_timeout(timeout_ms_);
  stream::StreamStatus s = ok ? stream_->write(out_.view()) : stream::StreamStatus::OutOfMemory;
  if (s == stream::StreamStatus::Ok) s = stream_->flush();
  out_.clear();
  if (s != stream::StreamStatus::Ok) [[unlikely]] return broken(from_stream(s), "the connection to the server broke while sending");
  return DbStatus::Ok;
}

DbStatus MongoConnection::read(ByteView buffer, StringView where) {
  if (cancel_requested()) return broken(DbStatus::Cancelled, "the statement was cancelled, and the connection closed with it");
  const stream::StreamStatus s = read_exactly_polling(*stream_, buffer, timeout_ms_, [&] { return !cancel_requested(); });
  if (s == stream::StreamStatus::Ok) return DbStatus::Ok;
  if (s == stream::StreamStatus::Cancelled) return broken(DbStatus::Cancelled, "the statement was cancelled, and the connection closed with it");
  if (s == stream::StreamStatus::TimedOut) return broken(DbStatus::Timeout, "the server did not answer in time");
  return broken(from_stream(s), where);
}

DbStatus MongoConnection::receive() {
  uint8_t raw[kHeaderBytes];
  reply_.clear();
  reply_at_ = reply_size_ = 0;
  DbStatus s = read(ByteView(raw, kHeaderBytes), "the server closed the connection");
  if (s != DbStatus::Ok) return s;
  const ConstByteView header(raw, kHeaderBytes);
  const uint32_t length = load32(header, 0), operation = load32(header, 12);
  if (length < kHeaderBytes + 10 || length > 0x7FFFFFFF) [[unlikely]] return broken(DbStatus::Protocol, "the server sent a message with an impossible length");
  if (operation == kOpReply) [[unlikely]] return broken(DbStatus::NotSupported, "this MongoDB server is too old (3.6 is the first that will do)");
  if (operation != kOpMsg) [[unlikely]] return broken(DbStatus::Protocol, "the server sent a message of an unknown kind");
  if (load32(header, 8) != request_) [[unlikely]] return broken(DbStatus::Protocol, "the server answered something that was not asked");

  // One part of an answer may be as large as the whole may be. What is larger is read (to stay in step with the server) and not kept.
  const uint64_t limit = max_result_bytes_ + kMaxControlMessage;
  const bool keep = length <= limit;
  uint64_t left = length - kHeaderBytes;
  while (left) {
    constexpr uint64_t kPart = 65536;
    const uint64_t part = left < kPart ? left : kPart;
    if (!keep) reply_.clear();
    if (!reply_.append_filled(part, [&](ByteView space) {
          s = read(space, "the server stopped in the middle of a message");
          return s == DbStatus::Ok;
        })) [[unlikely]]
      return s == DbStatus::Ok ? broken(DbStatus::OutOfMemory, "out of memory") : s;
    left -= part;
  }
  if (!keep) {
    reply_.clear();
    return failed(DbStatus::TooLarge, "the answer is larger than the connection's limit");
  }

  ConstByteView message = reply_.view();
  const uint32_t flags = load32(message, 0);
  if (flags & kRequiredFlags & ~kChecksumPresent) [[unlikely]] return broken(DbStatus::Protocol, "the server sent a message with unknown flags");
  if (flags & kChecksumPresent) message = message.first(message.size() - 4);
  uint64_t at = 4;
  while (at < message.size()) {
    const uint8_t kind = message[at++];
    if (message.size() - at < 5) [[unlikely]] return broken(DbStatus::Protocol, "the server sent a message that is cut short");
    const uint32_t size = load32(message, at);
    if (kind > 1 || size < 5 || size > message.size() - at) [[unlikely]] return broken(DbStatus::Protocol, "the server sent a message that is not well formed");
    if (kind == 0) {
      if (reply_size_) [[unlikely]] return broken(DbStatus::Protocol, "the server sent two answers in one");
      reply_at_ = at;
      reply_size_ = size;
    }
    at += size;   // (a section of kind 1 is a list of documents beside the answer, which no command that is sent here asks for)
  }
  if (reply_size_ == 0 || !bson_is_valid(reply().bytes, allocator_)) [[unlikely]] {
    reply_at_ = reply_size_ = 0;
    return broken(DbStatus::Protocol, "the server sent a document that is not well formed");
  }
  return DbStatus::Ok;
}

void MongoConnection::set_server_error(const BsonValue& code, const BsonValue& name, const BsonValue& message) {
  error_code_ = 0;
  (void)code.get_int(&error_code_);
  error_.set(DbStatus::Server, message.string().empty() ? StringView("the server reported an error") : message.string());
  if (error_code_ >= 10000 && error_code_ <= 99999) error_.sqlstate.append_int(error_code_);
  if (error_code_) {
    error_.detail.append("code ");
    error_.detail.append_int(error_code_);
    if (!name.string().empty()) {
      error_.detail.append(", ");
      error_.detail.append(name.string());
    }
  }
}

DbStatus MongoConnection::check_reply() {
  const BsonValue r = reply();
  BsonValue code, name, message, v;
  if (!flag_field(r, "ok")) {
    (void)bson_find(r, "code", &code);
    (void)bson_find(r, "codeName", &name);
    if (!bson_find(r, "errmsg", &message)) (void)bson_find(r, "$err", &message);
    set_server_error(code, name, message);
    return DbStatus::Server;
  }
  // A write may fail although the command as such went well.
  const int64_t written = int_field(r, "n");
  BsonReader errors(bson_find(r, "writeErrors", &v) ? v : BsonValue());
  BsonElement first;
  if (errors.next(&first) && first.value.is_document()) {
    (void)bson_find(first.value, "code", &code);
    (void)bson_find(first.value, "errmsg", &message);
    set_server_error(code, name, message);
    const uint32_t count = bson_count(v);
    if (count > 1) {
      error_.detail.append("; ");
      error_.detail.append_uint(count - 1);
      error_.detail.append(" more of the documents failed");
    }
    if (written > 0) {
      error_.detail.append("; ");
      error_.detail.append_int(written);
      error_.detail.append(written == 1 ? " document was written" : " documents were written");
    }
    return DbStatus::Server;
  }
  if (bson_find(r, "writeConcernError", &v) && v.is_document()) {
    (void)bson_find(v, "code", &code);
    (void)bson_find(v, "codeName", &name);
    (void)bson_find(v, "errmsg", &message);
    set_server_error(code, name, message);
    error_.detail.append("; the change was made, but not confirmed by as many servers as were asked for");
    return DbStatus::Server;
  }
  return DbStatus::Ok;
}

DbStatus MongoConnection::command(StringView database, ConstByteView body) {
  error_code_ = 0;
  DbStatus s = send(database, body);
  if (s == DbStatus::Ok) s = receive();
  return s == DbStatus::Ok ? check_reply() : s;
}

// --- Logging in

DbStatus MongoConnection::hello(const ConnectionOptions& options) {
  for (;;) {
    const DbStatus s = command("admin", [&](BsonWriter& w) {
      w.put_int32(old_hello_ ? "isMaster" : "hello", 1);
      const uint64_t client = w.begin("client");
      const uint64_t application = w.begin("application");
      // (the server takes at most 128 bytes)
      w.put_string("name", options.application_name.empty() ? StringView("TheoryCraftOS") : options.application_name.size() > 128 ? options.application_name.view().first(128) : options.application_name.view());
      w.end(application);
      const uint64_t driver = w.begin("driver");
      w.put_string("name", "TheoryCraftOS");
      w.put_string("version", "1");
      w.end(driver);
      const uint64_t os = w.begin("os");
      w.put_string("type", "TheoryCraftOS");
      w.end(os);
      w.end(client);
    });
    if (s != DbStatus::Server || old_hello_ || error_code() != kCommandNotFound) {
      if (s != DbStatus::Ok) return s;
      break;
    }
    old_hello_ = true;   // (hello came with 4.4.2 and what was brought up to date then)
  }
  const BsonValue r = reply();
  if (int_field(r, "maxWireVersion") < 6) [[unlikely]] return broken(DbStatus::NotSupported, "this MongoDB server is too old (3.6 is the first that will do)");
  const int64_t largest = int_field(r, "maxMessageSizeBytes");
  if (largest >= 1024 && largest <= 0x7FFFFFFF) max_message_bytes_ = static_cast<uint64_t>(largest);
  const bool primary = flag_field(r, "isWritablePrimary") || flag_field(r, "ismaster");
  secondary_ = !primary && !text_field(r, "setName").empty();
  return DbStatus::Ok;
}

DbStatus MongoConnection::choose_mechanism(StringView user, StringView source, Mechanism* mechanism) {
  String name(allocator_);
  if (!name.assign(source) || !name.push_back('.') || !name.append(user)) [[unlikely]] return no_memory();
  const DbStatus s = command("admin", [&](BsonWriter& w) {
    w.put_int32(old_hello_ ? "isMaster" : "hello", 1);
    w.put_string("saslSupportedMechs", name.view());
  });
  if (s != DbStatus::Ok) return s;
  // (a server that does not say which ones it has for this user gets the one every server has)
  *mechanism = Mechanism::ScramSha1;
  BsonValue list;
  BsonReader reader(bson_find(reply(), "saslSupportedMechs", &list) ? list : BsonValue());
  BsonElement e;
  while (reader.next(&e))
    if (e.value.string() == StringView(mechanism_name(Mechanism::ScramSha256))) *mechanism = Mechanism::ScramSha256;
  return DbStatus::Ok;
}

DbStatus MongoConnection::authenticate(const ConnectionOptions& options, StringView source) {
  Mechanism mechanism;
  DbStatus s = choose_mechanism(options.user.view(), source, &mechanism);
  if (s != DbStatus::Ok) return s;
  uint8_t raw[24];
  if (!random_ || !random_->fill(ByteView(raw, sizeof raw))) [[unlikely]] return failed(DbStatus::NotSupported, "logging in needs a source of random numbers, and there is none");
  String nonce(allocator_), message(allocator_);
  ScramConversation scram(allocator_);
  if (!append_base64(&nonce, ConstByteView(raw, sizeof raw))) [[unlikely]] return no_memory();
  if (!scram.start(mechanism, options.user.view(), options.password.view(), nonce.view(), &message)) [[unlikely]] return failed(DbStatus::InvalidArgument, "the password has characters that no password can have");

  s = command(source, [&](BsonWriter& w) {
    w.put_int32("saslStart", 1);
    w.put_string("mechanism", mechanism_name(mechanism));
    w.put_binary("payload", message.view().bytes());
    const uint64_t extra = w.begin("options");
    w.put_bool("skipEmptyExchange", true);
    w.end(extra);
  });
  if (s != DbStatus::Ok) return s;
  bool proven = false;
  for (uint32_t step = 0;; ++step) {
    const BsonValue r = reply();
    BsonValue payload, conversation;
    if (!bson_find(r, "payload", &payload) || !bson_find(r, "conversationId", &conversation)) [[unlikely]] return failed(DbStatus::AuthFailed, "the server's answer to the login is not valid");
    const StringView text(payload.type == BsonType::String ? payload.string().bytes() : payload.binary());
    int64_t id = 0;
    if (!conversation.get_int(&id)) [[unlikely]] return failed(DbStatus::AuthFailed, "the server's answer to the login is not valid");
    const bool done = flag_field(r, "done");
    message.clear();
    if (step == 0) {
      if (done || !scram.handle_server_first(text, &message)) [[unlikely]] return failed(DbStatus::AuthFailed, "the server's SCRAM reply is not valid");
    } else if (!proven) {
      proven = scram.verify_server_final(text);
      if (!proven) [[unlikely]] return failed(DbStatus::AuthFailed, "the server could not prove that it knows the password");
    }
    if (done) return DbStatus::Ok;
    if (step >= 3) [[unlikely]] return failed(DbStatus::AuthFailed, "the server does not bring the login to an end");
    s = command(source, [&](BsonWriter& w) {
      w.put_int32("saslContinue", 1);
      w.put_int32("conversationId", static_cast<int32_t>(id));
      w.put_binary("payload", message.view().bytes());
    });
    if (s != DbStatus::Ok) return s;
  }
}

DbStatus MongoConnection::start_session(const ConnectionOptions& options) {
  const StringView database = options.database.empty() ? StringView("test") : options.database.view();
  if (!is_database_name(database)) [[unlikely]] return failed(DbStatus::InvalidArgument, "this cannot be the name of a MongoDB database");
  if (!database_.assign(database)) [[unlikely]] return no_memory();
  DbStatus s = hello(options);
  if (s != DbStatus::Ok) return s;
  if (!options.user.empty()) {
    const StringView source = options.database.empty() ? StringView("admin") : database;
    s = authenticate(options, source);
    const bool refused = s == DbStatus::Server && error_code() == kAuthenticationFailed;
    if (refused && source != StringView("admin")) s = authenticate(options, "admin");
    if (s == DbStatus::Server) {
      s = error_.status = DbStatus::AuthFailed;
      if (source != StringView("admin")) {
        error_.detail.append("; the user was looked for in the databases ");
        error_.detail.append(source);
        error_.detail.append(" and admin");
      }
    }
    if (s != DbStatus::Ok) return s;
  }
  s = command("admin", [](BsonWriter& w) { w.put_int32("buildInfo", 1); });
  if (s != DbStatus::Ok && s != DbStatus::Server) return s;
  if (s == DbStatus::Ok && !version_.assign(text_field(reply(), "version"))) [[unlikely]] return no_memory();
  error_.clear();
  return DbStatus::Ok;
}

DbStatus MongoConnection::login(allocators::IAllocator& allocator, const ConnectionOptions& options, UniquePointer<stream::IStream> stream, bool encrypted, crypto::IRandom* random,
                                UniquePointer<IConnection>* connection, DbError* error) {
  UniquePointer<MongoConnection> c = UniquePointer<MongoConnection>::make(allocator, allocator, options, util::move(stream), encrypted, random);
  if (!c) [[unlikely]] {
    if (error) error->set(DbStatus::OutOfMemory, "out of memory");
    return DbStatus::OutOfMemory;
  }
  const DbStatus s = c->start_session(options);
  if (s != DbStatus::Ok) [[unlikely]] {
    if (error) {
      error->set(c->error_.status, c->error_.message.view());
      error->sqlstate.assign(c->error_.sqlstate.view());
      error->detail.assign(c->error_.detail.view());
    }
    return s;
  }
  *connection = UniquePointer<IConnection>(util::move(c));
  return DbStatus::Ok;
}

DbStatus MongoConnection::connect(allocators::IAllocator& allocator, const ConnectionOptions& options, IDatabaseTransport& transport, crypto::IRandom* random,
                                  UniquePointer<IConnection>* connection, DbError* error) {
  Endpoint endpoint;
  endpoint.host = options.host.view();
  endpoint.port = options.port ? options.port : MongoDriver::kDefaultPort;
  endpoint.timeout_ms = options.connect_timeout_ms;
  endpoint.tls = options.tls;
  UniquePointer<stream::IStream> stream;
  bool encrypted = false;
  DbStatus s = transport.open(endpoint, nullptr, &stream, &encrypted, error);
  if (s != DbStatus::Ok) return s;
  if (!encrypted && (endpoint.tls == TlsMode::Require || endpoint.tls == TlsMode::RequireUnverified)) {
    s = transport.start_tls(endpoint, TlsFraming::None, &stream, error);
    if (s != DbStatus::Ok) return s;
    encrypted = true;
  }
  return login(allocator, options, util::move(stream), encrypted, random, connection, error);
}

// --- Cursors

void MongoConnection::give_back_cursor(StringView database, StringView collection, int64_t cursor) {
  clear_cancel();   // (the cursor is given back because of it: the server's answer to that is waited for)
  (void)command(database, [&](BsonWriter& w) {
    w.put_string("killCursors", collection);
    const uint64_t list = w.begin("cursors", BsonType::Array);
    w.put_int64("0", cursor);
    w.end(list);
  });
}

DbStatus MongoConnection::fetch(ByteBuffer* documents, uint64_t limit) {
  String database(allocator_), collection(allocator_);
  for (bool first = true;; first = false) {
    BsonValue cursor, batch, ns;
    if (!bson_find(reply(), "cursor", &cursor) || !bson_find(cursor, first ? "firstBatch" : "nextBatch", &batch) || !batch.is_array()) [[unlikely]]
      return broken(DbStatus::Protocol, "the server's answer has no documents in it");
    const int64_t id = int_field(cursor, "id");
    if (first && id) {
      StringView before, after;
      if (!bson_find(cursor, "ns", &ns) || !ns.string().split_once('.', &before, &after)) [[unlikely]] return broken(DbStatus::Protocol, "the server's answer does not say where it comes from");
      if (!database.assign(before) || !collection.assign(after)) [[unlikely]] return no_memory();
    }
    BsonReader reader(batch);
    BsonElement e;
    bool room = true;
    while (room && reader.next(&e)) {
      if (!e.value.is_document()) [[unlikely]] return broken(DbStatus::Protocol, "the server's answer has something in it that is no document");
      room = documents->size() + e.value.bytes.size() <= limit;
      if (room && !documents->append(e.value.bytes)) [[unlikely]] {
        if (id) give_back_cursor(database.view(), collection.view(), id);
        return open_ ? no_memory() : error_.status;
      }
    }
    if (!room || (id && cancel_requested())) {
      if (id) give_back_cursor(database.view(), collection.view(), id);
      if (!open_) return error_.status;
      return room ? failed(DbStatus::Cancelled, "the statement was cancelled") : failed(DbStatus::TooLarge, "the answer is larger than the connection's limit (a limit(...) makes it smaller)");
    }
    if (id == 0) return DbStatus::Ok;
    const DbStatus s = command(database.view(), [&](BsonWriter& w) {
      w.put_int64("getMore", id);
      w.put_string("collection", collection.view());
    });
    if (s != DbStatus::Ok) {
      if (s == DbStatus::TooLarge) {
        give_back_cursor(database.view(), collection.view(), id);
        return open_ ? failed(DbStatus::TooLarge, "the answer is larger than the connection's limit (a limit(...) makes it smaller)") : error_.status;
      }
      return s;
    }
  }
}

DbStatus MongoConnection::server_time(int64_t* milliseconds) {
  const DbStatus s = command("admin", [&](BsonWriter& w) { w.put_int32(old_hello_ ? "isMaster" : "hello", 1); });
  if (s != DbStatus::Ok) return s;
  BsonValue time;
  if (!bson_find(reply(), "localTime", &time) || !time.get_int(milliseconds)) [[unlikely]] return failed(DbStatus::NotSupported, "the server does not say what time it is: write the date out");
  return DbStatus::Ok;
}

// --- Statements

DbStatus MongoConnection::check_script(StringView text, ArrayView<const DbParam> params) {
  MongoParser parser(allocator_, text, params);
  MongoStatement statement(allocator_);
  MongoClock clock;   // (any time will do for a look at the text)
  clock.known = true;
  clock.random = random_;
  for (;;) {
    const MongoParser::Result r = parser.next(clock, &statement);
    if (r == MongoParser::Result::End) break;
    if (r == MongoParser::Result::NoMemory) [[unlikely]] return no_memory();
    if (r != MongoParser::Result::Statement) return failed(DbStatus::InvalidArgument, parser.error());
    if (statement.kind == MongoStatement::Kind::Use) {
      if (!is_database_name(statement.name.view())) return failed(DbStatus::InvalidArgument, "this cannot be the name of a MongoDB database");
      continue;
    }
    if (!statement.database.empty() && !is_database_name(statement.database.view())) return failed(DbStatus::InvalidArgument, "this cannot be the name of a MongoDB database");
    MongoCommand command(allocator_);
    const DbStatus s = build_command(statement, database_.view(), clock, &command, &error_);
    if (s != DbStatus::Ok) return s;
  }
  if (parser.params_used() != params.size()) return failed(DbStatus::InvalidArgument, "there are more values than parameter markers (?)");
  return DbStatus::Ok;
}

DbStatus MongoConnection::run(StringView text, ArrayView<const DbParam> params, UniquePointer<IResultSet>* last, DbResultList* each) {
  if (last) last->reset();
  DbStatus s = start_call();
  if (s != DbStatus::Ok) return s;
  s = check_script(text, params);
  if (s != DbStatus::Ok) return s;
  MongoParser parser(allocator_, text, params);
  MongoStatement statement(allocator_);
  UniquePointer<TextResultSet> table;
  for (;;) {
    MongoClock clock;
    clock.random = random_;
    MongoParser::Result r = parser.next(clock, &statement);
    if (r == MongoParser::Result::WantsTime) {
      s = server_time(&clock.now);
      if (s != DbStatus::Ok) return s;
      clock.known = true;
      r = parser.next(clock, &statement);
    }
    if (r == MongoParser::Result::End) break;
    if (r == MongoParser::Result::NoMemory) [[unlikely]] return no_memory();
    if (r != MongoParser::Result::Statement) [[unlikely]] return failed(DbStatus::InvalidArgument, parser.error());
    if (cancel_requested()) return failed(DbStatus::Cancelled, "the rest of the statements was cancelled");
    table = UniquePointer<TextResultSet>::make(allocator_, allocator_);
    if (!table) [[unlikely]] return no_memory();
    s = run_statement(statement, clock, table.get());
    if (s != DbStatus::Ok) return s;
    if (each && !each->push_back(UniquePointer<IResultSet>(util::move(table)))) [[unlikely]] return no_memory();
  }
  if (!last) return DbStatus::Ok;
  if (!table) {   // nothing but comments
    table = UniquePointer<TextResultSet>::make(allocator_, allocator_);
    if (!table) [[unlikely]] return no_memory();
  }
  *last = UniquePointer<IResultSet>(util::move(table));
  return DbStatus::Ok;
}

DbStatus MongoConnection::execute_all(StringView text, DbResultList* results) {
  results->clear();
  return run(text, ArrayView<const DbParam>(), nullptr, results);
}

DbStatus MongoConnection::ping() {
  const DbStatus s = start_call();
  return s == DbStatus::Ok ? command("admin", [](BsonWriter& w) { w.put_int32("ping", 1); }) : s;
}

DbStatus MongoConnection::run_statement(const MongoStatement& statement, const MongoClock& clock, TextResultSet* out) {
  if (statement.kind == MongoStatement::Kind::Use) {
    if (!database_.assign(statement.name.view()) || !messages_.append("using the database ") || !messages_.append(database_.view()) || !messages_.push_back('\n')) [[unlikely]] return no_memory();
    out->set_command("use", 0);
    return DbStatus::Ok;
  }
  MongoClock now = clock;
  DbStatus s = DbStatus::Ok;
  // An insert needs the time too: a document without an _id gets one here, and an ObjectId begins with the time it was made.
  if (!now.known && random_ && statement.calls.count() && statement.calls[0].name.view().starts_with("insert")) {
    s = server_time(&now.now);
    if (s != DbStatus::Ok) return s;
    now.known = true;
  }
  MongoCommand command(allocator_);
  s = build_command(statement, database_.view(), now, &command, &error_);
  if (s != DbStatus::Ok) return s;
  if (command.answer == Answer::Text) {
    out->set_command(command.label.view(), 1);
    return out->add_column("database", DbType::Text) && out->begin_row() && out->add_cell(command.text.view()) ? DbStatus::Ok : no_memory();
  }
  s = this->command(command.database.view(), command.body.view());
  if (s != DbStatus::Ok) return s;
  if (!messages_.append(command.notes.view())) [[unlikely]] return no_memory();
  return show_answer(command, out);
}

DbStatus MongoConnection::show_write(const MongoCommand& command, TextResultSet* out) {
  const BsonValue r = reply();
  const int64_t found = int_field(r, "n");
  BsonValue upserted, modified;
  int64_t changed = found;
  if (bson_find(r, "nModified", &modified) && modified.get_int(&changed)) {
    const uint32_t added = bson_find(r, "upserted", &upserted) ? bson_count(upserted) : 0;
    bool ok = messages_.append("found ") && messages_.append_int(found - added) && messages_.append(", changed ") && messages_.append_int(changed) && messages_.push_back('\n');
    BsonReader reader(upserted);
    BsonElement e;
    while (ok && reader.next(&e)) {
      BsonValue id;
      ok = bson_find(e.value, "_id", &id) && messages_.append("inserted _id: ") && append_json(&messages_, id) && messages_.push_back('\n');
    }
    if (!ok) [[unlikely]] return no_memory();
    changed += added;
  }
  String label(allocator_);
  if (!label.assign(command.label.view()) || !label.push_back(' ') || !label.append_int(changed)) [[unlikely]] return no_memory();
  out->set_command(label.view(), changed > 0 ? static_cast<uint64_t>(changed) : 0);
  return DbStatus::Ok;
}

DbStatus MongoConnection::show_list(const BsonValue& list, TextResultSet* out, const MongoCommand& command) {
  ByteBuffer documents(allocator_);
  BsonReader reader(list);
  BsonElement e;
  bool all = true;
  while (reader.next(&e)) all = all && e.value.is_document();
  reader = BsonReader(list);
  while (reader.next(&e)) {
    if (all) {
      if (!documents.append(e.value.bytes)) [[unlikely]] return no_memory();
      continue;
    }
    BsonWriter w(&documents);
    const uint64_t start = w.begin();
    w.put("value", e.value);
    w.end(start);
    if (!w.ok()) [[unlikely]] return no_memory();
  }
  const bool empty = documents.size() == 0 && command.field.view() == StringView("values");   // (distinct always has its column)
  const DbStatus s = documents_to_table(allocator_, documents.view(), empty ? StringView("value") : command.columns.view(), max_result_bytes_, out);
  if (s != DbStatus::Ok) return failed(s, s == DbStatus::TooLarge ? "the answer is larger than the connection's limit" : "out of memory");
  return DbStatus::Ok;
}

DbStatus MongoConnection::show_answer(const MongoCommand& command, TextResultSet* out) {
  const BsonValue r = reply();
  ByteBuffer documents(allocator_);
  BsonValue v, batch;
  Answer answer = command.answer;
  if (answer == Answer::Whole && bson_find(r, "cursor", &v) && bson_find(v, "firstBatch", &batch)) answer = Answer::Cursor;
  DbStatus s = DbStatus::Ok;
  auto one_value = [&](const BsonValue& value, StringView column) {
    BsonWriter w(&documents);
    const uint64_t start = w.begin();
    w.put(column, value);
    w.end(start);
    return w.ok();
  };
  switch (answer) {
    case Answer::Done: {
      const StringView note = text_field(r, "note");
      if (!note.empty() && (!messages_.append(note) || !messages_.push_back('\n'))) [[unlikely]] return no_memory();
      out->set_command(command.label.view(), 0);
      return DbStatus::Ok;
    }
    case Answer::Write: return show_write(command, out);
    case Answer::Cursor:
      s = fetch(&documents, max_result_bytes_);
      if (s != DbStatus::Ok) return s;
      break;
    case Answer::List:
      if (!bson_find(r, command.field.view(), &v) || !v.is_array()) [[unlikely]] return failed(DbStatus::Protocol, "the server's answer is not what was asked for");
      s = show_list(v, out, command);
      out->set_command(command.label.view(), out->row_count());
      return s;
    case Answer::Value: {
      if (!bson_find(r, command.field.view(), &v)) [[unlikely]] return failed(DbStatus::Protocol, "the server's answer is not what was asked for");
      if (!one_value(v, command.field.view() == StringView("n") ? StringView("count") : command.field.view())) [[unlikely]] return no_memory();
      break;
    }
    case Answer::Counted: {
      ByteBuffer found(allocator_);
      s = fetch(&found, kMaxControlMessage);
      if (s != DbStatus::Ok) return s;
      static constexpr uint8_t kZero[4] = {};
      if (found.size() == 0 || !bson_find(found.view(), "n", &v)) v = BsonValue{BsonType::Int32, ConstByteView(kZero, 4)};   // (nothing to count: no document at all)
      if (!one_value(v, "count")) [[unlikely]] return no_memory();
      break;
    }
    case Answer::Document:
      if (bson_find(r, command.field.view(), &v) && v.is_document() && !documents.append(v.bytes)) [[unlikely]] return no_memory();
      break;
    case Answer::Whole: {
      // Without what every reply of a server has about itself.
      static constexpr const char* kOwn[] = {"ok", "operationTime", "lastCommittedOpTime"};
      BsonWriter w(&documents);
      const uint64_t start = w.begin();
      BsonReader reader(r);
      BsonElement e;
      bool any = false;
      while (reader.next(&e)) {
        bool own = e.name.starts_with('$');
        for (const char* name : kOwn) own = own || e.name == StringView(name);
        if (own) continue;
        any = true;
        w.put(e.name, e.value);
      }
      if (!any && bson_find(r, "ok", &v)) w.put("ok", v);
      w.end(start);
      if (!w.ok()) [[unlikely]] return no_memory();
      break;
    }
    case Answer::Text: break;
  }
  s = documents_to_table(allocator_, documents.view(), command.columns.view(), max_result_bytes_, out);
  if (s != DbStatus::Ok) return failed(s, s == DbStatus::TooLarge ? "the answer is larger than the connection's limit (a limit(...) makes it smaller)" : "out of memory");
  out->set_command(command.label.view(), out->row_count());
  return DbStatus::Ok;
}

}  // namespace database::mongo
