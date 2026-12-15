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
#include "Database/Redis/RedisConnection.hpp"
#include "Database/NumberText.hpp"
#include "Database/Redis/RedisDriver.hpp"
#include "Database/Redis/RedisShape.hpp"
#include "Database/StreamIo.hpp"

namespace database::redis {

namespace {
DbStatus from_stream(stream::StreamStatus s) {
  switch (s) {
    case stream::StreamStatus::Ok: return DbStatus::Ok;
    case stream::StreamStatus::TimedOut: return DbStatus::Timeout;
    case stream::StreamStatus::OutOfMemory: return DbStatus::OutOfMemory;
    default: return DbStatus::ConnectionLost;
  }
}

bool is_command(ArrayView<const StringView> words, const char* command, const char* sub = nullptr) {
  return !words.empty() && words[0].equals_ignore_case(command) && (!sub || (words.size() > 1 && words[1].equals_ignore_case(sub)));
}

// The word at the front of an error, "WRONGTYPE" of "WRONGTYPE Operation against ...", or "".
StringView error_code(StringView text) {
  uint64_t n = 0;
  while (n < text.size() && (static_cast<uint32_t>(text[n] - 'A') < 26 || static_cast<uint32_t>(text[n] - '0') < 10 || text[n] == '_')) ++n;
  return n && (n == text.size() || text[n] == ' ') ? text.first(n) : StringView();
}

bool parse_database(StringView text, int64_t* number) { return parse_int64(text, number) && *number >= 0 && *number <= 0x7FFFFFFF && text[0] != '+' && text[0] != '-'; }

// Puts a list in order, in place (heap sort: no memory, and never slow).
template <class T, class Less>
void sort_list(List<T>* list, Less&& less) {
  const uint64_t n = list->count();
  auto swap = [&](uint64_t a, uint64_t b) {
    T t(util::move((*list)[a]));
    (*list)[a] = util::move((*list)[b]);
    (*list)[b] = util::move(t);
  };
  auto sink = [&](uint64_t at, uint64_t end) {
    for (;;) {
      uint64_t child = 2 * at + 1;
      if (child >= end) return;
      if (child + 1 < end && less((*list)[child], (*list)[child + 1])) ++child;
      if (!less((*list)[at], (*list)[child])) return;
      swap(at, child);
      at = child;
    }
  };
  for (uint64_t i = n / 2; i > 0; --i) sink(i - 1, n);
  for (uint64_t end = n; end > 1; --end) {
    swap(0, end - 1);
    sink(0, end - 1);
  }
}

// The number behind `name` in "keys=12,expires=3,avg_ttl=0".
bool number_after(StringView text, StringView name, int64_t* out) {
  const uint64_t at = text.find(name);
  if (at == StringView::npos) return false;
  StringView rest = text.substr(at + name.size()), digits;
  return rest.next_token(',', &digits) && parse_int64(digits.trimmed(), out);
}

constexpr DbObjectKind kObjects[] = {DbObjectKind::Entry};
}  // namespace

RedisConnection::RedisConnection(allocators::IAllocator& allocator, const ConnectionOptions& options, UniquePointer<stream::IStream> stream, bool encrypted)
    : allocator_(allocator),
      stream_(util::move(stream)),
      out_(allocator),
      in_(allocator),
      parser_(allocator, options.max_result_bytes),
      version_(allocator),
      messages_(allocator),
      error_(allocator),
      queued_(allocator),
      known_keys_(allocator),
      query_timeout_ms_(options.query_timeout_ms),
      timeout_ms_(options.connect_timeout_ms),
      encrypted_(encrypted) {}

RedisConnection::~RedisConnection() { close(); }

void RedisConnection::close() {
  if (!open_) return;
  open_ = false;
  // (there is nothing to say: Redis calls QUIT obsolete and wants clients to just close)
  if (stream_) stream_->close();
}

DbStatus RedisConnection::broken(DbStatus status, StringView text) {
  error_.set(status, text);
  open_ = false;
  if (stream_) stream_->close();
  return status;
}

// --- Talking to the server

DbStatus RedisConnection::send() {
  stream_->set_write_timeout(timeout_ms_);
  stream::StreamStatus s = stream_->write(out_.view());
  out_.clear();
  if (s == stream::StreamStatus::Ok) s = stream_->flush();
  if (s != stream::StreamStatus::Ok) [[unlikely]] return broken(from_stream(s), "the connection to the server broke while sending");
  return DbStatus::Ok;
}

DbStatus RedisConnection::read_reply() {
  parser_.start();
  uint32_t waited = 0;
  for (;;) {
    if (in_at_ < in_.size()) {
      uint64_t used = 0;
      const ReplyParser::Result r = parser_.feed(in_.view().subview(in_at_), &used);
      in_at_ += used;
      if (r == ReplyParser::Result::NoMemory) [[unlikely]] return broken(DbStatus::OutOfMemory, "out of memory");
      if (r == ReplyParser::Result::Bad) [[unlikely]] return broken(DbStatus::Protocol, parser_.problem());
      if (r == ReplyParser::Result::Done) {
        if (!parser_.too_large()) {
          if (answer().type() != ReplyType::Push) return DbStatus::Ok;
          parser_.start();   // (something the server tells by itself: the answer is still to come)
          continue;
        }
        return failed(DbStatus::TooLarge, "the answer is larger than the connection's limit");
      }
    }
    in_.clear();
    in_at_ = 0;
    if (cancel_requested()) return broken(DbStatus::Cancelled, "the command was cancelled, and the connection closed with it");
    // (like read_exactly_polling(), but an answer does not say how long it is)
    stream_->set_read_timeout(kCancelPollMs);
    uint64_t got = 0;
    stream::StreamStatus s = stream::StreamStatus::Ok;
    const bool room = in_.append_filled(kReadBytes, [&](ByteView space) {
      s = stream_->read(space, &got);
      return s == stream::StreamStatus::Ok;
    });
    if (s == stream::StreamStatus::TimedOut) {
      waited = waited < stream::kInfiniteTimeout - kCancelPollMs ? waited + kCancelPollMs : waited;
      if (timeout_ms_ != stream::kInfiniteTimeout && waited >= timeout_ms_) return broken(DbStatus::Timeout, "the server did not answer in time");
      continue;
    }
    if (s != stream::StreamStatus::Ok || (room && got == 0)) [[unlikely]] return broken(s == stream::StreamStatus::Ok ? DbStatus::ConnectionLost : from_stream(s), "the server closed the connection");
    if (!room) [[unlikely]] return broken(DbStatus::OutOfMemory, "out of memory");
    in_.truncate(got);
    waited = 0;
  }
}

void RedisConnection::set_server_error(StringView text) {
  const StringView code = error_code(text);
  error_.clear();
  error_.status = DbStatus::Server;
  if (code.size() == 5) {
    error_.sqlstate.assign(code);
    text = text.substr(5).trimmed();
  }
  if (is_readable_text(text)) error_.message.assign(text);
  else if (!append_quoted(&error_.message, text)) [[unlikely]] error_.message.clear();
  if (code == StringView("MOVED") || code == StringView("ASK")) error_.detail.assign("the key is on another node of the cluster: connect to that one");
  if (error_.message.empty()) error_.message.assign("the server reported an error");
}

DbStatus RedisConnection::call(ArrayView<const StringView> words) {
  out_.clear();
  if (!append_command(&out_, words)) [[unlikely]] {
    out_.clear();
    return no_memory();
  }
  DbStatus s = send();
  if (s == DbStatus::Ok) s = read_reply();
  if (s != DbStatus::Ok) [[unlikely]] return s;
  if (answer().type() != ReplyType::Error) return DbStatus::Ok;
  set_server_error(answer().text());
  return DbStatus::Server;
}

DbStatus RedisConnection::start_call() {
  if (!open_) [[unlikely]] return failed(DbStatus::Closed, "the connection is closed");
  clear_cancel();
  error_.clear();
  messages_.clear();
  timeout_ms_ = query_timeout_ms_;
  return DbStatus::Ok;
}

// --- Logging in

DbStatus RedisConnection::hello(const ConnectionOptions& options, bool* understood) {
  *understood = true;
  const StringView user = options.user.empty() ? StringView("default") : options.user.view();
  const StringView words[] = {"HELLO", "3", "AUTH", user, options.password.view()};
  const DbStatus s = call(ArrayView<const StringView>(words).first(options.password.empty() ? 2 : 5));
  if (s == DbStatus::Server) {
    // Servers without HELLO (or without version 3) say so with a plain ERR or NOPROTO; anything else is about who is logging in.
    const StringView text = answer().text(), code = error_code(text);
    if (code == StringView("ERR") || code == StringView("NOPROTO") || code.empty()) *understood = false;
    return s;
  }
  if (s != DbStatus::Ok) [[unlikely]] return s;
  const ReplyRef r = answer();
  if (!r.is_container() || r.count() % 2) [[unlikely]] return broken(DbStatus::Protocol, "the server's answer to HELLO is not valid");
  ReplyRef field, value;
  for (ReplyItems items(r); items.next(&field) && items.next(&value);)
    if (field.text() == StringView("version") && !version_.assign(value.text())) [[unlikely]] return no_memory();
  return DbStatus::Ok;
}

DbStatus RedisConnection::authenticate(const ConnectionOptions& options) {
  if (options.password.empty()) return DbStatus::Ok;
  if (options.user.empty()) {
    const StringView words[] = {"AUTH", options.password.view()};
    return call(words);
  }
  const StringView words[] = {"AUTH", options.user.view(), options.password.view()};
  return call(words);
}

DbStatus RedisConnection::read_version() {
  const StringView words[] = {"INFO", "server"};
  const DbStatus s = call(words);
  if (s == DbStatus::Server) return error_code(answer().text()) == StringView("NOAUTH") || error_.message.view().contains(StringView("operation not permitted")) ? s : DbStatus::Ok;
  if (s != DbStatus::Ok) [[unlikely]] return s;
  if (answer().is_container()) return DbStatus::Ok;
  StringView rest = answer().text(), line, name, value;
  while (rest.next_token('\n', &line)) {
    if (!line.trimmed().split_once(':', &name, &value)) continue;
    // (Valkey also gives the version of Redis it is compatible with, before its own)
    if ((name == StringView("redis_version") || name == StringView("valkey_version")) && !version_.assign(value)) [[unlikely]] return no_memory();
  }
  return DbStatus::Ok;
}

DbStatus RedisConnection::start_session(const ConnectionOptions& options) {
  int64_t database = 0;
  if (!options.database.empty() && !parse_database(options.database.view(), &database)) [[unlikely]]
    return failed(DbStatus::InvalidArgument, "the database of a Redis server is a number (0, 1, ...)");
  bool understood = false;
  DbStatus s = hello(options, &understood);
  if (s == DbStatus::Server && !understood) {
    String refusal(allocator_);
    if (!refusal.assign(error_.message.view())) [[unlikely]] return no_memory();
    s = authenticate(options);
    if (s == DbStatus::Ok) s = read_version();
    // "max number of clients reached" looks like a HELLO that is not known, until the server hangs up.
    if (s == DbStatus::ConnectionLost && !refusal.view().contains(StringView("unknown command"))) error_.message.assign(refusal.view());
  }
  if (s == DbStatus::Server) {
    const StringView code = error_code(answer().text());
    if (code != StringView("ERR") && code != StringView("NOAUTH") && code != StringView("WRONGPASS") && code != StringView("NOPERM")) return s;   // (DENIED, LOADING, ...)
    error_.status = DbStatus::AuthFailed;
    if (options.password.empty()) error_.detail.assign("the server wants a password");
    return DbStatus::AuthFailed;
  }
  if (s != DbStatus::Ok) [[unlikely]] return s;

  // The name this connection has in the server's CLIENT LIST, which may not hold blanks. (A server that does not take it is no worse for it.)
  String name(allocator_);
  for (const char c : options.application_name.empty() ? StringView("TheoryCraftOS") : options.application_name.view())
    if (!name.push_back(c > ' ' && c <= '~' ? c : '-')) [[unlikely]] return no_memory();
  const StringView set_name[] = {"CLIENT", "SETNAME", name.view()};
  s = call(set_name);
  if (s != DbStatus::Ok && s != DbStatus::Server) [[unlikely]] return s;

  if (database != 0) {
    const StringView select[] = {"SELECT", options.database.view()};
    s = call(select);
    if (s != DbStatus::Ok) [[unlikely]] return s;
    database_ = database;
  }
  error_.clear();
  return DbStatus::Ok;
}

DbStatus RedisConnection::login(allocators::IAllocator& allocator, const ConnectionOptions& options, UniquePointer<stream::IStream> stream, bool encrypted,
                                UniquePointer<IConnection>* connection, DbError* error) {
  UniquePointer<RedisConnection> c = UniquePointer<RedisConnection>::make(allocator, allocator, options, util::move(stream), encrypted);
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

DbStatus RedisConnection::connect(allocators::IAllocator& allocator, const ConnectionOptions& options, IDatabaseTransport& transport, UniquePointer<IConnection>* connection,
                                  DbError* error) {
  Endpoint endpoint;
  endpoint.host = options.host.view();
  endpoint.port = options.port ? options.port : RedisDriver::kDefaultPort;
  endpoint.timeout_ms = options.connect_timeout_ms;
  endpoint.tls = options.tls;
  if (options.driver.view() == StringView("rediss") && endpoint.tls != TlsMode::RequireUnverified) endpoint.tls = TlsMode::Require;
  UniquePointer<stream::IStream> stream;
  bool encrypted = false;
  DbStatus s = transport.open(endpoint, nullptr, &stream, &encrypted, error);
  if (s != DbStatus::Ok) return s;
  if (!encrypted && (endpoint.tls == TlsMode::Require || endpoint.tls == TlsMode::RequireUnverified)) {
    s = transport.start_tls(endpoint, TlsFraming::None, &stream, error);
    if (s != DbStatus::Ok) return s;
    encrypted = true;
  }
  return login(allocator, options, util::move(stream), encrypted, connection, error);
}

// --- Commands

bool RedisConnection::allowed(ArrayView<const StringView> words) {
  static constexpr const char* kEndless[] = {"SUBSCRIBE", "PSUBSCRIBE", "SSUBSCRIBE", "UNSUBSCRIBE", "PUNSUBSCRIBE", "SUNSUBSCRIBE", "MONITOR", "SYNC", "PSYNC"};
  bool refused = false;
  for (const char* command : kEndless) refused = refused || is_command(words, command);
  if (refused) {
    error_.set(DbStatus::NotSupported, words[0]);
    error_.message.append(" is not supported here: it turns the connection into a stream of messages that never ends");
    return false;
  }
  if (is_command(words, "CLIENT", "REPLY") && !(words.size() == 3 && words[2].equals_ignore_case("ON"))) {
    error_.set(DbStatus::NotSupported, "CLIENT REPLY is not supported here: the server would stop answering");
    return false;
  }
  return true;
}

DbStatus RedisConnection::follow_exec() {
  in_transaction_ = false;
  const ReplyRef r = answer();
  if (r.is_null() && !messages_.append("nothing was done: a key that WATCH looks after has changed\n")) [[unlikely]] return no_memory();
  if (!r.is_list()) return DbStatus::Ok;
  uint64_t at = 0;
  ReplyRef item;
  for (ReplyItems items(r); items.next(&item); ++at) {
    const Queued* q = queued_.get(at);
    if (item.type() == ReplyType::Error) {
      const bool ok = (!q || (append_display(&messages_, q->command.view()) && messages_.append(": "))) && append_display(&messages_, item.text()) && messages_.push_back('\n');
      if (!ok) [[unlikely]] return no_memory();
    } else if (q && q->database >= 0) {
      database_ = q->database;
      known_keys_.clear();
    }
  }
  return DbStatus::Ok;
}

DbStatus RedisConnection::follow(ArrayView<const StringView> words) {
  const ReplyRef r = answer();
  int64_t number = -1;
  if (is_command(words, "SELECT") && words.size() == 2 && !parse_database(words[1], &number)) number = -1;
  if (in_transaction_ && r.type() == ReplyType::Status && r.text() == StringView("QUEUED")) {
    Queued q{String(allocator_), number};
    if (!q.command.assign(words[0]) || !queued_.push_back(util::move(q))) [[unlikely]] return no_memory();
    return DbStatus::Ok;
  }
  if (number >= 0) {
    database_ = number;
    known_keys_.clear();
  } else if (is_command(words, "MULTI")) {
    in_transaction_ = true;
    queued_.clear();
  } else if (is_command(words, "EXEC")) {
    return follow_exec();
  } else if (is_command(words, "DISCARD")) {
    in_transaction_ = false;
  } else if (is_command(words, "RESET")) {
    in_transaction_ = false;
    database_ = 0;
    known_keys_.clear();
  }
  return DbStatus::Ok;
}

DbStatus RedisConnection::run_command(ArrayView<const StringView> words, UniquePointer<TextResultSet>* result) {
  if (!allowed(words)) return error_.status;
  DbStatus s = call(words);
  if (s == DbStatus::Server && (is_command(words, "EXEC") || error_code(answer().text()) == StringView("EXECABORT"))) in_transaction_ = false;   // (EXEC ends it either way)
  if (s != DbStatus::Ok) return s;
  s = follow(words);
  if (s != DbStatus::Ok) [[unlikely]] return s;
  List<StringView> queued(allocator_);
  if (is_command(words, "EXEC"))
    for (const Queued& q : queued_)
      if (!queued.push_back(q.command.view())) [[unlikely]] return no_memory();
  UniquePointer<TextResultSet> table = UniquePointer<TextResultSet>::make(allocator_, allocator_);
  if (!table || !shape_reply(words, parser_.reply(), queued.view(), table.get(), &messages_)) [[unlikely]] return no_memory();
  String name(allocator_);
  for (const char c : words[0])
    if (!name.push_back(static_cast<uint32_t>(c - 'a') < 26 ? static_cast<char>(c - 32) : c)) [[unlikely]] return no_memory();
  int64_t changed = 0;
  const bool counts = answer().type() == ReplyType::Integer && counts_changes(words[0]) && parse_int64(answer().text(), &changed) && changed >= 0;
  table->set_command(name.view(), counts ? static_cast<uint64_t>(changed) : table->row_count());
  if (is_command(words, "QUIT")) close();
  *result = util::move(table);
  return DbStatus::Ok;
}

DbStatus RedisConnection::run(StringView text, ArrayView<const DbParam> params, UniquePointer<IResultSet>* last, DbResultList* each) {
  if (last) last->reset();
  DbStatus s = start_call();
  if (s != DbStatus::Ok) return s;
  CommandScript script(allocator_);
  s = parse_commands(text, params, &script, &error_);
  if (s != DbStatus::Ok) return s;
  List<StringView> words(allocator_);
  UniquePointer<TextResultSet> table;
  uint64_t from = 0;
  for (const uint32_t count : script.counts) {
    words.clear();
    for (uint32_t i = 0; i < count; ++i)
      if (!words.push_back(script.words[from + i].view())) [[unlikely]] return no_memory();
    from += count;
    if (!open_) return failed(DbStatus::Closed, "the connection is closed");   // (by a QUIT in a line before)
    if (cancel_requested()) return failed(DbStatus::Cancelled, "the rest of the commands was cancelled");
    s = run_command(words.view(), &table);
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

DbStatus RedisConnection::execute(StringView text, ArrayView<const DbParam> params, UniquePointer<IResultSet>* result) { return run(text, params, result, nullptr); }
DbStatus RedisConnection::execute_all(StringView text, DbResultList* results) {
  results->clear();
  return run(text, ArrayView<const DbParam>(), nullptr, results);
}

DbStatus RedisConnection::begin() { return run("MULTI", ArrayView<const DbParam>(), nullptr, nullptr); }
DbStatus RedisConnection::rollback() { return run("DISCARD", ArrayView<const DbParam>(), nullptr, nullptr); }
DbStatus RedisConnection::commit() {
  const DbStatus s = run("EXEC", ArrayView<const DbParam>(), nullptr, nullptr);
  if (s != DbStatus::Ok || messages_.empty()) return s;
  // Either nothing was done or a command in it failed: a program that only looks at the status must not take that for done.
  return failed(DbStatus::Server, messages_.view().trimmed());
}

DbStatus RedisConnection::ping() { return run("PING", ArrayView<const DbParam>(), nullptr, nullptr); }

// --- What there is in the database

DbCatalogShape RedisConnection::catalog_shape() const {
  DbCatalogShape shape;
  shape.databases = true;
  shape.objects = ArrayView<const DbObjectKind>(kObjects);
  return shape;
}

DbStatus RedisConnection::current_scope(String* database, String* schema) {
  database->clear();
  schema->clear();
  return database->append_int(database_) ? DbStatus::Ok : DbStatus::OutOfMemory;
}

DbStatus RedisConnection::use_database(StringView name) {
  int64_t number;
  DbStatus s = start_call();
  if (s != DbStatus::Ok) return s;
  if (!parse_database(name, &number)) [[unlikely]] return failed(DbStatus::InvalidArgument, "the database of a Redis server is a number (0, 1, ...)");
  if (in_transaction_) [[unlikely]] return failed(DbStatus::NotSupported, "the database cannot be changed while a transaction is being put together");
  const StringView words[] = {"SELECT", name};
  s = call(words);
  return s == DbStatus::Ok ? follow(words) : s;
}

DbStatus RedisConnection::list_databases(DbObjectList* out) {
  // INFO knows how many keys there are in each database that has any, CONFIG GET how many databases there may be (many servers for rent do not tell).
  struct Filled {
    int64_t number, keys;
  };
  List<Filled> filled(allocator_);
  int64_t count = 0;
  const StringView info[] = {"INFO", "keyspace"};
  DbStatus s = call(info);
  if (s != DbStatus::Ok && s != DbStatus::Server) [[unlikely]] return s;
  const bool known = s == DbStatus::Ok && !answer().is_container();
  if (known) {
    StringView rest = answer().text(), line, name, value;
    while (rest.next_token('\n', &line)) {
      Filled f{0, 0};
      if (!line.trimmed().split_once(':', &name, &value) || !name.starts_with("db") || !parse_database(name.substr(2).trimmed(), &f.number) || !number_after(value, "keys=", &f.keys)) continue;
      if (!filled.push_back(f)) [[unlikely]] return no_memory();
    }
  }
  const StringView config[] = {"CONFIG", "GET", "databases"};
  s = call(config);
  if (s != DbStatus::Ok && s != DbStatus::Server) [[unlikely]] return s;
  if (s == DbStatus::Ok && answer().is_container() && answer().count() == 2) {
    ReplyItems items(answer());
    ReplyRef name, value;
    if (!items.next(&name) || !items.next(&value) || !parse_int64(value.text(), &count) || count < 0) count = 0;
  }
  error_.clear();
  constexpr int64_t kMost = 4096;   // (a server may be set up for any number)
  count = count < kMost ? count : kMost;
  List<int64_t> numbers(allocator_);
  auto add = [&](int64_t n) {
    for (const int64_t have : numbers)
      if (have == n) return true;
    return numbers.push_back(n);
  };
  for (int64_t n = 0; n < count; ++n)
    if (!numbers.push_back(n)) [[unlikely]] return no_memory();
  for (uint64_t i = 0; i < filled.count() && i < static_cast<uint64_t>(kMost); ++i)
    if (!add(filled[i].number)) [[unlikely]] return no_memory();
  if (!add(0) || !add(database_)) [[unlikely]] return no_memory();
  sort_list(&numbers, [](int64_t a, int64_t b) { return a < b; });
  for (const int64_t n : numbers) {
    DbObject o(allocator_);
    o.kind = DbObjectKind::Database;
    int64_t keys = 0;
    for (const Filled& f : filled)
      if (f.number == n) keys = f.keys;
    bool ok = o.name.append_int(n);
    if (known) ok = ok && (keys ? o.detail.append_int(keys) && o.detail.append(keys == 1 ? " key" : " keys") : o.detail.append("empty"));
    if (!ok || !out->push_back(util::move(o))) [[unlikely]] return no_memory();
  }
  return DbStatus::Ok;
}

DbStatus RedisConnection::scan_keys(List<String>* names, bool* more) {
  String cursor(allocator_);
  if (!cursor.assign("0")) [[unlikely]] return no_memory();
  *more = false;
  // (a page may be empty although there are more keys; the bound is for a server that never comes to an end)
  for (uint32_t page = 0; page < 100000; ++page) {
    if (cancel_requested()) return failed(DbStatus::Cancelled, "listing the keys was cancelled");
    const StringView words[] = {"SCAN", cursor.view(), "COUNT", "1000"};
    const DbStatus s = call(words);
    if (s != DbStatus::Ok) [[unlikely]] return s;
    ReplyRef next, keys, key;
    ReplyItems items(answer());
    if (!answer().is_list() || !items.next(&next) || !items.next(&keys) || next.is_container() || !keys.is_list()) [[unlikely]]
      return broken(DbStatus::Protocol, "the server's answer to SCAN is not valid");
    for (ReplyItems found(keys); found.next(&key);) {
      String name(allocator_);
      if (!name.assign(key.text()) || !names->push_back(util::move(name))) [[unlikely]] return no_memory();
    }
    if (!cursor.assign(next.text())) [[unlikely]] return no_memory();
    const bool end = cursor.view() == StringView("0");
    if (end || names->count() >= kMaxListedKeys) {
      *more = !end || names->count() > kMaxListedKeys;
      return DbStatus::Ok;
    }
  }
  *more = true;
  return DbStatus::Ok;
}

DbStatus RedisConnection::key_types(const List<String>& names, DbObjectList* out) {
  // Many TYPE commands go out together (a round trip for each would take minutes far away), but never so many that both sides wait for the other to read.
  uint64_t asked = 0, answered = 0;
  while (answered < names.count()) {
    out_.clear();
    while (asked < names.count() && asked - answered < 256 && out_.size() < 16384) {
      const StringView words[] = {"TYPE", names[asked].view()};
      if (!append_command(&out_, words)) [[unlikely]] {
        out_.clear();
        return no_memory();
      }
      ++asked;
    }
    DbStatus s = send();
    if (s != DbStatus::Ok) [[unlikely]] return s;
    DbStatus result = DbStatus::Ok;
    for (; answered < asked; ++answered) {
      s = read_reply();
      if (s != DbStatus::Ok) [[unlikely]] return s;
      if (answer().is_container() || answer().is_null() || answer().text() == StringView("none")) continue;   // (gone in the meantime)
      DbObject o(allocator_);
      o.kind = DbObjectKind::Entry;
      const bool refused = answer().type() == ReplyType::Error;
      if (!o.name.assign(names[answered].view()) || (!refused && !o.detail.assign(answer().text())) || !out->push_back(util::move(o))) [[unlikely]] result = no_memory();
    }
    if (result != DbStatus::Ok) [[unlikely]] return result;   // (only now: every answer has been read)
  }
  return DbStatus::Ok;
}

DbStatus RedisConnection::list_keys(DbObjectList* out) {
  List<String> found(allocator_), names(allocator_);
  bool more = false;
  DbStatus s = scan_keys(&found, &more);
  if (s != DbStatus::Ok) return s;
  sort_list(&found, [](const String& a, const String& b) { return a.view() < b.view(); });
  for (String& name : found) {   // (SCAN may give a key more than once)
    if (names.count() >= kMaxListedKeys) break;
    if (names.count() && names[names.count() - 1].view() == name.view()) continue;
    if (!names.push_back(util::move(name))) [[unlikely]] return no_memory();
  }
  s = key_types(names, out);
  if (s != DbStatus::Ok) [[unlikely]] return s;
  known_keys_.clear();
  for (const DbObject& o : *out) {
    KnownKey k{String(allocator_), String(allocator_)};
    if (!k.name.assign(o.name.view()) || !k.type.assign(o.detail.view()) || !known_keys_.push_back(util::move(k))) [[unlikely]] return no_memory();
  }
  if (more && (!messages_.append("only ") || !messages_.append_uint(out->count()) || !messages_.append(" of the keys are listed\n"))) [[unlikely]] return no_memory();
  return DbStatus::Ok;
}

DbStatus RedisConnection::list_objects(DbObjectKind kind, const DbScope& scope, DbObjectList* out) {
  out->clear();
  DbStatus s = start_call();
  if (s != DbStatus::Ok) return s;
  if (kind != DbObjectKind::Database && kind != DbObjectKind::Entry) return failed(DbStatus::NotSupported, "a Redis server has databases and keys only");
  if (in_transaction_) return failed(DbStatus::NotSupported, "the server cannot be looked into while a transaction is being put together");
  if (kind == DbObjectKind::Database) s = list_databases(out);
  else {
    int64_t number = database_;
    if (!scope.database.empty() && (!parse_database(scope.database, &number) || number != database_))
      return failed(DbStatus::NotSupported, "only the keys of the database that is in use can be listed");
    s = list_keys(out);
  }
  if (s != DbStatus::Ok) out->clear();
  return s;
}

bool RedisConnection::select_statement(DbObjectKind kind, const DbScope& scope, uint32_t limit, String* out) const {
  if (kind != DbObjectKind::Entry) return false;
  out->clear();
  StringView type;
  uint64_t low = 0, high = known_keys_.count();
  while (low < high) {
    const uint64_t middle = (low + high) / 2;
    if (known_keys_[middle].name.view() < scope.object) low = middle + 1;
    else high = middle;
  }
  if (low < known_keys_.count() && known_keys_[low].name.view() == scope.object) type = known_keys_[low].type.view();
  struct Reader {
    const char* type;
    const char* command;
    const char* after;    // what follows the key
    int32_t count;        // the limit goes behind that: less this (a last index), or not at all (-1)
    const char* end;
  };
  static constexpr Reader kReaders[] = {
      {"string", "GET ", "", -1, ""},
      {"list", "LRANGE ", " 0 ", 1, ""},
      {"hash", "HGETALL ", "", -1, ""},
      {"set", "SMEMBERS ", "", -1, ""},
      {"zset", "ZRANGE ", " 0 ", 1, " WITHSCORES"},
      {"stream", "XRANGE ", " - + COUNT ", 0, ""},
      {"ReJSON-RL", "JSON.GET ", "", -1, ""},
      {"TSDB-TYPE", "TS.RANGE ", " - + COUNT ", 0, ""},
  };
  // A key whose type is not known gets the command that tells it (which works for every key, as no command that reads does).
  Reader reader{"", "TYPE ", "", -1, ""};
  for (const Reader& r : kReaders)
    if (type == StringView(r.type)) reader = r;
  const uint32_t rows = limit ? limit : 1;   // (an index of -1 would mean all)
  return out->append(reader.command) && append_word(out, scope.object) && out->append(reader.after) &&
         (reader.count < 0 || out->append_uint(rows - static_cast<uint32_t>(reader.count))) && out->append(reader.end);
}

}  // namespace database::redis
