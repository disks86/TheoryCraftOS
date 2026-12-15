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

#include "Database/MySql/MySqlConnection.hpp"
#include "Database/MySql/MySqlText.hpp"
#include "Database/StreamIo.hpp"

namespace database::mysql {

namespace {

constexpr uint8_t kOkHeader = 0x00, kMoreDataHeader = 0x01, kLocalInfileHeader = 0xFB, kEofHeader = 0xFE, kErrorHeader = 0xFF;

DbStatus from_stream(stream::StreamStatus s) {
  switch (s) {
    case stream::StreamStatus::Ok: return DbStatus::Ok;
    case stream::StreamStatus::TimedOut: return DbStatus::Timeout;
    case stream::StreamStatus::OutOfMemory: return DbStatus::OutOfMemory;
    case stream::StreamStatus::HostNotFound: return DbStatus::ResolveFailed;
    default: return DbStatus::ConnectionLost;
  }
}

bool copy_options(const ConnectionOptions& from, ConnectionOptions* to) {
  to->port = from.port;
  to->tls = from.tls;
  to->connect_timeout_ms = from.connect_timeout_ms;
  to->query_timeout_ms = from.query_timeout_ms;
  to->max_result_bytes = from.max_result_bytes;
  return to->driver.assign(from.driver.view()) && to->host.assign(from.host.view()) && to->user.assign(from.user.view()) && to->password.assign(from.password.view()) &&
         to->database.assign(from.database.view()) && to->application_name.assign(from.application_name.view());
}

void copy_error(const DbError& from, DbError* to) {
  to->set(from.status, from.message.view());
  to->sqlstate.assign(from.sqlstate.view());
  to->detail.assign(from.detail.view());
}

// "8.0.36-log" is 80036, "10.11.6-MariaDB" 101106.
uint32_t version_number(StringView text) {
  uint32_t parts[3] = {}, part = 0;
  for (const char c : text) {
    if (static_cast<uint32_t>(c - '0') < 10) parts[part] = (parts[part] * 10 + static_cast<uint32_t>(c - '0')) % 1000;
    else if (c != '.' || ++part == 3) break;
  }
  return parts[0] * 10000 + parts[1] * 100 + parts[2];
}

// Errors after which the server ends the session: it is shutting down, or someone killed it, or it waited too long for a statement.
bool ends_session(uint32_t code) { return code == 1053 || code == 1927 || code == 3169 || code == 4031; }
// Errors that mean this user may not log in, besides those of SQLSTATE class 28: the password expired (1862), the account is locked (3118, MariaDB 4151).
bool refuses_login(uint32_t code) { return code == 1862 || code == 3118 || code == 4151; }

}  // namespace

// Which statement of a text an answer belongs to. Every statement gives one answer, except CALL: that gives one for each query in the procedure and one more.
class MySqlConnection::StatementNames {
 public:
  explicit StatementNames(allocators::IAllocator& allocator) : spans_(allocator), word_(allocator) {}

  [[nodiscard]] bool start(StringView sql) {
    sql_ = sql;
    return split_script(sql, SqlDialect::MySql, &spans_) && load();
  }
  [[nodiscard]] bool next() {
    ++index_;
    return load();
  }
  StringView word() const { return word_.view(); }
  bool is_call() const { return word_.equals("CALL"); }
  bool at_end() const { return index_ >= spans_.count(); }

 private:
  bool load() {
    word_.clear();
    return at_end() || first_word(sql_.substr(spans_[index_].begin, spans_[index_].end - spans_[index_].begin), &word_);
  }
  StringView sql_;
  List<SqlSpan> spans_;
  String word_;
  uint64_t index_ = 0;
};

MySqlConnection::MySqlConnection(allocators::IAllocator& allocator, IDatabaseTransport& transport, crypto::IRandom* random)
    : allocator_(allocator),
      transport_(transport),
      random_(random),
      options_(allocator),
      out_(allocator),
      body_(allocator),
      nonce_(allocator),
      version_(allocator),
      messages_(allocator),
      error_(allocator) {}

MySqlConnection::~MySqlConnection() { close(); }

void MySqlConnection::close() {
  options_.password.wipe();
  if (!open_) return;
  open_ = false;
  if (!stream_) return;
  stream_->set_write_timeout(1000);
  begin_command(Command::Quit);
  if (out_.patch8(0, 1)) stream_->write(out_.view());   // (best effort: the server does not answer; a payload of one byte, number 0)
  stream_->close();
}

DbStatus MySqlConnection::fail(DbStatus status, StringView text) {
  error_.set(status, text);
  return status;
}

DbStatus MySqlConnection::broken(DbStatus status, StringView text) {
  error_.set(status, text);
  open_ = false;
  options_.password.wipe();
  if (stream_) stream_->close();
  return status;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Packets

void MySqlConnection::begin_packet() {
  out_.clear();
  (void)out_.put32(0);   // room for the header: send_packet() notices when there was none
}

void MySqlConnection::begin_command(Command command) {
  sequence_ = 0;
  begin_packet();
  (void)out_.put8(static_cast<uint8_t>(command));
}

DbStatus MySqlConnection::send_packet(bool complete) {
  if (!complete || out_.size() < 4) [[unlikely]] return broken(DbStatus::OutOfMemory, "out of memory");
  // The first piece goes out with the header that was left room for; a payload of 16 MB - 1 bytes or more goes on in further packets, each with its own.
  ConstByteView rest = out_.view();
  uint64_t payload = rest.size() - 4;
  bool first = true;
  for (;;) {
    const uint32_t size = payload < kMaxPacketPayload ? static_cast<uint32_t>(payload) : kMaxPacketPayload;
    const uint32_t header = size | (uint32_t{sequence_++} << 24);
    stream::StreamStatus s;
    if (first) {
      (void)out_.patch32(0, header);
      s = stream_->write(rest.first(uint64_t{size} + 4));
      rest = rest.subview(uint64_t{size} + 4);
    } else {
      const uint8_t bytes[4] = {static_cast<uint8_t>(header), static_cast<uint8_t>(header >> 8), static_cast<uint8_t>(header >> 16), static_cast<uint8_t>(header >> 24)};
      s = stream_->write(ConstByteView(bytes));
      if (s == stream::StreamStatus::Ok && size) s = stream_->write(rest.first(size));
      rest = rest.subview(size);
    }
    if (s != stream::StreamStatus::Ok) [[unlikely]] return broken(from_stream(s), "the connection to the server broke while sending");
    first = false;
    payload -= size;
    if (size < kMaxPacketPayload) break;
  }
  out_.clear();
  const stream::StreamStatus f = stream_->flush();
  if (f != stream::StreamStatus::Ok) [[unlikely]] return broken(from_stream(f), "the connection to the server broke while sending");
  return DbStatus::Ok;
}

DbStatus MySqlConnection::read_bytes(ByteView buffer) {
  const stream::StreamStatus s = read_exactly_polling(*stream_, buffer, read_timeout_ms_, [this] {
    look_for_cancel();
    return true;
  });
  if (s == stream::StreamStatus::Ok) return DbStatus::Ok;
  if (s == stream::StreamStatus::TimedOut) return broken(DbStatus::Timeout, "the server did not answer in time");
  return broken(DbStatus::ConnectionLost, "the server closed the connection");
}

DbStatus MySqlConnection::read_packet(uint64_t keep) {
  body_.clear();
  body_size_ = 0;
  bool out_of_turn = false;
  for (;;) {
    uint8_t header[4];
    DbStatus status = read_bytes(ByteView(header));
    if (status != DbStatus::Ok) [[unlikely]] return status;
    const uint32_t length = header[0] | (uint32_t{header[1]} << 8) | (uint32_t{header[2]} << 16);
    if (header[3] != sequence_) [[unlikely]] {
      // A server that gives up on a connection says so without being asked: an error with a number that is out of turn. Anything else is nonsense.
      if (length == 0 || length > 4096 || body_size_) return broken(DbStatus::Protocol, "the server's packets are out of order");
      out_of_turn = true;
    }
    sequence_ = static_cast<uint8_t>(header[3] + 1);
    uint64_t left = length;
    while (left) {
      constexpr uint64_t kPiece = 64 * 1024;   // (so that a length alone does not make the buffer grow)
      const uint64_t room = keep - body_.size(), want = left < kPiece ? left : kPiece;
      if (room >= want) {
        const bool appended = body_.append_filled(want, [&](ByteView place) { return (status = read_bytes(place)) == DbStatus::Ok; });
        if (status != DbStatus::Ok) [[unlikely]] return status;
        if (!appended) [[unlikely]] return broken(DbStatus::OutOfMemory, "out of memory");
        left -= want;
      } else {
        uint8_t dropped[1024];
        const uint64_t part = room ? (left < room ? left : room) : left;
        const ByteView piece = ByteView(dropped).at_most(part);
        status = read_bytes(piece);
        if (status != DbStatus::Ok) [[unlikely]] return status;
        if (room && !body_.append(ConstByteView(piece))) [[unlikely]] return broken(DbStatus::OutOfMemory, "out of memory");
        left -= piece.size();
      }
    }
    body_size_ += length;
    if (length < kMaxPacketPayload) break;
  }
  if (out_of_turn) [[unlikely]] {
    if (body_.view()[0] != kErrorHeader) return broken(DbStatus::Protocol, "the server's packets are out of order");
    read_error(body_.view());
    String text(allocator_);
    (void)text.assign(error_.message.view());
    return broken(DbStatus::ConnectionLost, text.view());
  }
  return DbStatus::Ok;
}

// An OK packet, or the EOF packet that is in its place without CLIENT_DEPRECATE_EOF.
bool MySqlConnection::parse_ending(Ending* ending) {
  PayloadReader r(body_.view());
  const uint8_t kind = r.get8();
  if (kind == kEofHeader && !(capabilities_ & kClientDeprecateEof)) {
    ending->warnings = r.get16();
    const uint32_t flags = r.get16();
    if (!r.ok()) [[unlikely]] return false;
    status_flags_ = flags;
    return true;
  }
  ending->affected = r.get_lenenc();
  r.get_lenenc();   // the last AUTO_INCREMENT value
  const uint32_t flags = r.get16();
  ending->warnings = r.get16();
  if (!r.ok()) [[unlikely]] return false;
  status_flags_ = flags;
  if (ending->affected == ~uint64_t{0}) ending->affected = 0;   // (-1: it does not know)
  // What the statement says about itself. The documentation has it run to the end of the packet; servers put a length before it.
  ConstByteView info = r.rest();
  PayloadReader with_length(info);
  const uint64_t length = with_length.get_lenenc();
  if (with_length.ok() && length == with_length.remaining()) info = with_length.rest();
  return info.empty() || add_message(StringView(info));
}

// An ERR packet: the number, '#' and the five characters of the SQLSTATE (not in errors before the login), the message.
void MySqlConnection::read_error(ConstByteView body) {
  PayloadReader r(body);
  r.get8();
  const uint32_t code = r.get16();
  StringView text(r.rest());
  error_.clear();
  error_.status = code == kErrQueryInterrupted ? DbStatus::Cancelled : DbStatus::Server;
  if (text.size() >= 6 && text[0] == '#') {
    error_.sqlstate.assign(text.substr(1, 5));
    text = text.substr(6);
  }
  error_.message.assign(text.empty() ? StringView("the server reported an error") : text);
  error_.detail.assign("error ");
  error_.detail.append_uint(code);
}

DbStatus MySqlConnection::server_error() {
  PayloadReader r(body_.view());
  r.get8();
  const uint32_t code = r.get16();
  if (!r.ok()) [[unlikely]] return broken(DbStatus::Protocol, "a truncated error message from the server");
  read_error(body_.view());
  if (ends_session(code)) [[unlikely]] {
    error_.status = DbStatus::ConnectionLost;
    open_ = false;
    options_.password.wipe();
    stream_->close();
  }
  return error_.status;
}

bool MySqlConnection::add_message(StringView text) {
  if (text.size() > kMaxControlPacket - 1 || messages_.size() > kMaxControlPacket - 1 - text.size()) [[unlikely]] return true;   // enough has been said
  return (messages_.empty() || messages_.push_back('\n')) && messages_.append(text);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The connection phase

DbStatus MySqlConnection::connect(allocators::IAllocator& allocator, const ConnectionOptions& options, IDatabaseTransport& transport, crypto::IRandom* random,
                                  UniquePointer<IConnection>* connection, DbError* error) {
  UniquePointer<MySqlConnection> c = UniquePointer<MySqlConnection>::make(allocator, allocator, transport, random);
  if (!c) [[unlikely]] {
    if (error) error->set(DbStatus::OutOfMemory, "out of memory");
    return DbStatus::OutOfMemory;
  }
  const DbStatus s = c->open(options);
  if (s != DbStatus::Ok) [[unlikely]] {
    if (error) copy_error(c->error_, error);
    return s;
  }
  *connection = UniquePointer<IConnection>(util::move(c));
  return DbStatus::Ok;
}

DbStatus MySqlConnection::open(const ConnectionOptions& options) {
  if (!copy_options(options, &options_)) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
  // These travel as text that ends with a zero byte.
  if (options.user.view().contains('\0') || options.database.view().contains('\0') || options.password.view().contains('\0')) [[unlikely]]
    return fail(DbStatus::InvalidArgument, "the user, password and database cannot hold a zero byte");
  Endpoint endpoint;
  endpoint.host = options_.host.view();
  endpoint.port = options_.port ? options_.port : 3306;
  endpoint.timeout_ms = options_.connect_timeout_ms;
  endpoint.tls = options_.tls;
  bool encrypted = false;
  DbStatus s = transport_.open(endpoint, nullptr, &stream_, &encrypted, &error_);   // (the server speaks first: nothing to ask it before that)
  if (s != DbStatus::Ok) [[unlikely]] return error_.status == s ? s : fail(s, "the server could not be reached");
  if (!stream_) [[unlikely]] return fail(DbStatus::ConnectFailed, "the transport gave no stream");
  open_ = true;
  read_timeout_ms_ = options_.connect_timeout_ms;
  stream_->set_write_timeout(options_.connect_timeout_ms);
  s = read_greeting();
  if (s == DbStatus::Ok) s = start_tls(endpoint);
  if (s == DbStatus::Ok) s = send_login();
  if (s == DbStatus::Ok) s = authenticate();
  if (s != DbStatus::Ok) [[unlikely]] return s;
  read_timeout_ms_ = options_.query_timeout_ms;
  stream_->set_write_timeout(options_.query_timeout_ms);
  messages_.clear();
  if (!options_.database.empty() && !(capabilities_ & kClientConnectWithDb)) return use_database(options_.database.view());
  return DbStatus::Ok;
}

void MySqlConnection::set_nonce(ConstByteView nonce) {
  // Servers end it with a zero byte that is not part of it.
  if ((nonce.size() == kNonceSize + 1 || nonce.size() == kEd25519NonceSize + 1) && nonce.back() == 0) nonce = nonce.first(nonce.size() - 1);
  nonce_.clear();
  (void)nonce_.append(nonce);   // (its length is checked before it is used)
}

DbStatus MySqlConnection::read_greeting() {
  DbStatus s = read_packet(kMaxControlPacket);
  if (s != DbStatus::Ok) [[unlikely]] return s;
  PayloadReader r(body_.view());
  const uint8_t protocol = r.get8();
  if (protocol == kErrorHeader) [[unlikely]] return login_failed();   // ("Too many connections", "Host ... is blocked")
  if (protocol != 10) [[unlikely]] return broken(DbStatus::Protocol, "the server does not speak MySQL's protocol version 10");
  StringView version = r.get_cstring();
  connection_id_ = r.get32();
  uint8_t nonce[kEd25519NonceSize + 1];
  uint64_t nonce_size = 8;
  (void)ByteView(nonce).copy_from(r.get_bytes(8));
  r.get8();
  server_capabilities_ = r.get16();
  if (!r.ok()) [[unlikely]] return broken(DbStatus::Protocol, "a bad greeting from the server");
  StringView plugin;
  if (!r.at_end()) {
    server_charset_ = r.get8();
    status_flags_ = r.get16();
    server_capabilities_ |= r.get16() << 16;
    const uint32_t announced = r.get8();
    r.get_bytes(10);   // (MariaDB has more flags of its own in here; none that this driver uses)
    if (server_capabilities_ & kClientSecureConnection) {
      uint64_t more = announced > 8 + 13 ? announced - 8 : 13;
      more = more < r.remaining() ? more : r.remaining();
      more = more < sizeof nonce - 8 ? more : sizeof nonce - 8;
      (void)ByteView(nonce).subview(8).copy_from(r.get_bytes(more));
      nonce_size += more;
    }
    if (!r.ok()) [[unlikely]] return broken(DbStatus::Protocol, "a bad greeting from the server");
    if (server_capabilities_ & kClientPluginAuth) {   // (some old servers forget the zero byte at the end)
      plugin = StringView(r.rest());
      const uint64_t end = plugin.find('\0');
      if (end != StringView::npos) plugin = plugin.first(end);
    }
  }
  if (!(server_capabilities_ & kClientProtocol41) || !(server_capabilities_ & kClientSecureConnection)) [[unlikely]]
    return broken(DbStatus::NotSupported, "the server is too old (before MySQL 4.1)");
  set_nonce(ConstByteView(nonce).first(nonce_size));

  // MariaDB 10 and 11 call themselves "5.5.5-10.11.6-MariaDB", because old replicas cannot read a version of two digits.
  mariadb_ = version.contains("MariaDB") || !(server_capabilities_ & kClientLongPassword);
  if (mariadb_ && version.starts_with("5.5.5-")) version = version.substr(6);
  version_number_ = version_number(version);
  if (!version_.assign(version)) [[unlikely]] return broken(DbStatus::OutOfMemory, "out of memory");

  // The method the server would like, if it is one that can be answered now; otherwise any, and the server asks for the right one.
  method_ = auth_method(plugin);
  if (method_ != AuthMethod::CachingSha2 && method_ != AuthMethod::Sha256) method_ = AuthMethod::Native;

  constexpr uint32_t kWanted = kClientLongFlag | kClientProtocol41 | kClientTransactions | kClientSecureConnection | kClientMultiStatements | kClientMultiResults |
                               kClientPsMultiResults | kClientPluginAuth | kClientConnectAttributes | kClientPluginAuthLenencData | kClientDeprecateEof;
  capabilities_ = kClientLongPassword | (kWanted & server_capabilities_);
  if (!options_.database.empty()) capabilities_ |= kClientConnectWithDb & server_capabilities_;
  return DbStatus::Ok;
}

DbStatus MySqlConnection::start_tls(const Endpoint& endpoint) {
  if (endpoint.tls == TlsMode::Disable) return DbStatus::Ok;
  const bool required = endpoint.tls != TlsMode::Prefer;
  if (!(server_capabilities_ & kClientSsl)) {
    if (required) [[unlikely]] return broken(DbStatus::TlsFailed, "the server does not do TLS and it is required");
    return DbStatus::Ok;
  }
  if (!transport_.can_encrypt()) {
    if (required) [[unlikely]] return broken(DbStatus::TlsFailed, "TLS is required and this system has no TLS configuration");
    return DbStatus::Ok;
  }
  capabilities_ |= kClientSsl;
  begin_packet();   // SSLRequest: the beginning of the login, as far as the user's name
  PayloadWriter w(out_);
  w.put32(capabilities_);
  w.put32(1u << 30);
  w.put8(server_charset_ == 255 ? 255 : 45);
  w.put_zeros(23);
  DbStatus s = send_packet(w.ok());
  if (s != DbStatus::Ok) [[unlikely]] return s;
  DbError why(allocator_);
  s = transport_.start_tls(endpoint, TlsFraming::None, &stream_, &why);
  if (s != DbStatus::Ok || !stream_) [[unlikely]] {
    if (s == DbStatus::Ok) s = DbStatus::TlsFailed;
    broken(s, why.message.empty() ? StringView("the TLS handshake with the server failed") : why.message.view());
    error_.detail.assign(why.detail.view());
    return s;
  }
  stream_->set_write_timeout(options_.connect_timeout_ms);
  encrypted_ = true;
  return DbStatus::Ok;
}

DbStatus MySqlConnection::answer_challenge(AuthMethod method, ByteBuffer* out) {
  out->clear();
  const StringView password = options_.password.view();
  const ConstByteView nonce = nonce_.view();
  bool ok = true;
  switch (method) {
    case AuthMethod::Native: {
      if (nonce.size() < kNonceSize) [[unlikely]] return broken(DbStatus::Protocol, "the server's login challenge is too short");
      if (password.empty()) break;   // (an empty answer says: no password)
      uint8_t proof[20];
      native_password_proof(password, nonce.first(kNonceSize), proof);
      ok = out->append(ConstByteView(proof));
      break;
    }
    case AuthMethod::CachingSha2: {
      if (nonce.size() < kNonceSize) [[unlikely]] return broken(DbStatus::Protocol, "the server's login challenge is too short");
      if (password.empty()) {   // (here a zero byte says so)
        ok = out->put8(0);
        break;
      }
      uint8_t proof[32];
      caching_sha2_proof(password, nonce.first(kNonceSize), proof);
      ok = out->append(ConstByteView(proof));
      break;
    }
    case AuthMethod::Sha256:
      if (password.empty()) {
        ok = out->put8(0);
      } else if (encrypted_) {
        ok = out->append(password.bytes()) && out->put8(0);
      } else {
        ok = out->put8(1);   // asks for the server's public key
        waiting_for_key_ = true;
      }
      break;
    case AuthMethod::ClearText:
      if (!encrypted_) [[unlikely]] return broken(DbStatus::AuthFailed, "the server wants the password unencrypted, and this connection has no TLS: it was not sent");
      ok = out->append(password.bytes()) && out->put8(0);
      break;
    case AuthMethod::Ed25519: {
      if (nonce.size() != kEd25519NonceSize) [[unlikely]] return broken(DbStatus::Protocol, "the server's login challenge has the wrong length");
      uint8_t signature[64];
      ed25519_password_signature(password, nonce, signature);
      ok = out->append(ConstByteView(signature));
      break;
    }
    case AuthMethod::Unknown: return broken(DbStatus::NotSupported, "the server wants a way to log in that is not supported");
  }
  return ok ? DbStatus::Ok : broken(DbStatus::OutOfMemory, "out of memory");
}

DbStatus MySqlConnection::send_login() {
  ByteBuffer answer(allocator_), attributes(allocator_);
  const DbStatus s = answer_challenge(method_, &answer);
  if (s != DbStatus::Ok) [[unlikely]] return s;
  PayloadWriter a(attributes);
  auto attribute = [&a](StringView name, StringView value) {
    a.put_lenenc_bytes(name.bytes());
    a.put_lenenc_bytes(value.bytes());
  };
  attribute("_client_name", "TheoryCraftOS");
  attribute("_os", "TheoryCraftOS");
#if defined(__aarch64__)
  attribute("_platform", "aarch64");
#elif defined(__riscv)
  attribute("_platform", "riscv64");
#else
  attribute("_platform", "x86_64");
#endif
  const StringView program = options_.application_name.empty() ? StringView("TheoryCraftOS") : options_.application_name.view();
  attribute("program_name", StringView(program.bytes().at_most(1024)));

  begin_packet();
  PayloadWriter w(out_);
  w.put32(capabilities_);
  w.put32(1u << 30);   // the largest packet this side takes
  // utf8mb4: the collation of MySQL 8 when the server has it (its own default, which it names in the greeting), else the one every server since 5.5 knows.
  w.put8(server_charset_ == 255 ? 255 : 45);
  w.put_zeros(23);
  w.put_cstring(options_.user.view());
  if (capabilities_ & kClientPluginAuthLenencData) {
    w.put_lenenc_bytes(answer.view());
  } else {
    if (answer.size() > 255) [[unlikely]] return broken(DbStatus::NotSupported, "the password is too long for this server");
    w.put8(static_cast<uint32_t>(answer.size()));
    w.put_bytes(answer.view());
  }
  if (capabilities_ & kClientConnectWithDb) w.put_cstring(options_.database.view());
  if (capabilities_ & kClientPluginAuth) w.put_cstring(auth_plugin_name(method_));
  if (capabilities_ & kClientConnectAttributes) w.put_lenenc_bytes(attributes.view());
  return send_packet(w.ok() && a.ok());
}

DbStatus MySqlConnection::send_password(uint8_t key_request) {
  begin_packet();
  PayloadWriter w(out_);
  if (encrypted_) {
    w.put_cstring(options_.password.view());
  } else {
    w.put8(key_request);
    waiting_for_key_ = true;
  }
  return send_packet(w.ok());
}

DbStatus MySqlConnection::login_failed() {
  PayloadReader r(body_.view());
  r.get8();
  const uint32_t code = r.get16();
  if (!r.ok()) [[unlikely]] return broken(DbStatus::Protocol, "a truncated error message from the server");
  read_error(body_.view());
  const bool refused = error_.sqlstate.view().starts_with("28") || refuses_login(code);
  if (refused) error_.status = DbStatus::AuthFailed;
  open_ = false;
  options_.password.wipe();
  stream_->close();
  return error_.status;
}

DbStatus MySqlConnection::authenticate() {
  constexpr uint32_t kMaxRounds = 16;   // (no login takes more than a few)
  for (uint32_t round = 0; round < kMaxRounds; ++round) {
    DbStatus s = read_packet(kMaxControlPacket);
    if (s != DbStatus::Ok) [[unlikely]] return s;
    PayloadReader r(body_.view());
    const uint8_t kind = r.get8();
    if (!r.ok()) [[unlikely]] return broken(DbStatus::Protocol, "an empty message while logging in");
    if (kind == kErrorHeader) return login_failed();
    if (kind == kOkHeader) {
      Ending ending;
      return parse_ending(&ending) ? DbStatus::Ok : broken(DbStatus::Protocol, "a bad message while logging in");
    }
    if (kind == kEofHeader) {   // AuthSwitchRequest: another method, and a new nonce
      if (r.at_end()) [[unlikely]] return broken(DbStatus::NotSupported, "the server wants a password in the form from before MySQL 4.1, which is not safe");
      const StringView plugin = r.get_cstring();
      if (!r.ok()) [[unlikely]] return broken(DbStatus::Protocol, "a bad message while logging in");
      method_ = auth_method(plugin);
      if (method_ == AuthMethod::Unknown) [[unlikely]] {
        String why(allocator_);
        why.append("the server wants the login method \"");
        why.append(plugin);
        why.append("\", which is not supported");
        return broken(DbStatus::NotSupported, why.view());
      }
      set_nonce(r.rest());
      waiting_for_key_ = false;
      ByteBuffer answer(allocator_);
      s = answer_challenge(method_, &answer);
      if (s != DbStatus::Ok) [[unlikely]] return s;
      begin_packet();
      s = send_packet(out_.append(answer.view()));
    } else if (kind == kMoreDataHeader && waiting_for_key_) {
      waiting_for_key_ = false;
      if (!random_) [[unlikely]] return broken(DbStatus::NotSupported, "sending the password needs TLS or a source of random numbers");
      ByteBuffer secret(allocator_);
      s = encrypt_password(options_.password.view(), nonce_.view().at_most(kNonceSize), StringView(r.rest()), *random_, &secret);
      if (s == DbStatus::InvalidArgument) [[unlikely]] return broken(s, "the password is too long for the server's key");
      if (s == DbStatus::Protocol) [[unlikely]] return broken(s, "the server sent no valid public key");
      if (s != DbStatus::Ok) [[unlikely]] return broken(s, s == DbStatus::OutOfMemory ? "out of memory" : "the password could not be encrypted");
      begin_packet();
      s = send_packet(out_.append(secret.view()));
    } else if (kind == kMoreDataHeader && method_ == AuthMethod::CachingSha2 && r.remaining() == 1) {
      const uint8_t code = r.get8();
      if (code == 3) continue;   // the server remembered the password: OK follows
      if (code != 4) [[unlikely]] return broken(DbStatus::Protocol, "a bad message while logging in");
      s = send_password(2);      // it does not, and wants it whole
    } else [[unlikely]] {
      return broken(DbStatus::Protocol, "the server sent something unexpected while logging in");
    }
    if (s != DbStatus::Ok) [[unlikely]] return s;
  }
  return broken(DbStatus::Protocol, "the login does not come to an end");
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Cancelling

void MySqlConnection::look_for_cancel() {
  if (cancel_requested() && !kill_sent_) [[unlikely]] kill_query();
}

void MySqlConnection::kill_query() {
  kill_sent_ = true;
  DbError why(allocator_);
  DbStatus s = DbStatus::OutOfMemory;
  String sql(allocator_);
  UniquePointer<MySqlConnection> other = UniquePointer<MySqlConnection>::make(allocator_, allocator_, transport_, random_);
  ConnectionOptions options(allocator_);
  if (other && copy_options(options_, &options) && sql.append("KILL QUERY ") && sql.append_uint(connection_id_)) {
    options.database.clear();   // (it needs none)
    options.query_timeout_ms = options.connect_timeout_ms;
    s = other->open(options);
    if (s == DbStatus::Ok) s = other->execute(sql.view());
    if (s != DbStatus::Ok) copy_error(other->error_, &why);
  }
  options.password.wipe();
  if (s == DbStatus::Ok) return;
  String text(allocator_);
  if (text.append("the statement could not be stopped: ") && text.append(why.message.empty() ? StringView(db_status_name(s)) : why.message.view())) (void)add_message(text.view());
}

DbStatus MySqlConnection::settle_kill() {
  begin_command(Command::Query);
  DbStatus s = send_packet(out_.append(StringView("DO 0").bytes()));
  if (s == DbStatus::Ok) s = read_packet(kMaxControlPacket);   // (OK, or the error of the late KILL: either way it is over)
  return s;
}

// An error does not say whether the transaction is still there (a deadlock ends it, a duplicate key does not), but the answer to a ping does.
DbStatus MySqlConnection::refresh_status() {
  begin_command(Command::Ping);
  DbStatus s = send_packet(true);
  if (s == DbStatus::Ok) s = read_packet(kMaxControlPacket);
  if (s != DbStatus::Ok) [[unlikely]] return s;
  Ending ending;
  return header() == kOkHeader && parse_ending(&ending) ? DbStatus::Ok : broken(DbStatus::Protocol, "a bad answer from the server");
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Statements

DbStatus MySqlConnection::start_statement() {
  messages_.clear();
  last_warnings_ = 0;
  if (!open_) return fail(DbStatus::Closed, "the connection is closed");
  error_.clear();
  clear_cancel();
  kill_sent_ = false;
  return DbStatus::Ok;
}

DbStatus MySqlConnection::finish_statement(DbStatus status) {
  if (kill_sent_ && status != DbStatus::Cancelled && open_) {
    const DbStatus s = settle_kill();
    if (s != DbStatus::Ok && status != DbStatus::Ok) [[unlikely]] return s;
  }
  if ((status == DbStatus::Server || status == DbStatus::Cancelled) && open_) {
    const DbStatus s = refresh_status();
    if (s != DbStatus::Ok) [[unlikely]] return s;
  }
  if (status == DbStatus::Ok && last_warnings_ && open_) (void)add_warnings();   // (the statement worked, whatever becomes of these)
  if (status == DbStatus::Ok) error_.clear();
  return status;
}

DbStatus MySqlConnection::add_warnings() {
  Answers answers;
  const DbStatus s = run_text("SHOW WARNINGS", &answers);   // Level, Code, Message
  if (s != DbStatus::Ok || !answers.last) [[unlikely]] return s;
  String line(allocator_);
  for (uint64_t row = 0; row < answers.last->row_count(); ++row) {
    line.clear();
    if (!line.append(answers.last->text(row, 0)) || !line.push_back(' ') || !line.append(answers.last->text(row, 1)) || !line.append(": ") ||
        !line.append(answers.last->text(row, 2)) || !add_message(line.view())) [[unlikely]]
      return DbStatus::OutOfMemory;
  }
  return DbStatus::Ok;
}

DbStatus MySqlConnection::simple_command(Command command, StringView argument) {
  DbStatus s = start_statement();
  if (s != DbStatus::Ok) [[unlikely]] return s;
  begin_command(command);
  s = send_packet(out_.append(argument.bytes()));
  if (s != DbStatus::Ok) [[unlikely]] return s;
  s = read_packet(kMaxControlPacket);
  if (s != DbStatus::Ok) [[unlikely]] return s;
  Ending ending;
  if (header() == kErrorHeader) s = server_error();
  else if (header() != kOkHeader || !parse_ending(&ending)) [[unlikely]] return broken(DbStatus::Protocol, "a bad answer from the server");
  return finish_statement(s);
}

DbStatus MySqlConnection::run(StringView sql, ArrayView<const DbParam> params, Answers* answers) {
  String text(allocator_);
  uint32_t markers = 0;
  if (!translate_markers(sql, !(status_flags_ & kStatusNoBackslashEscapes), &text, &markers)) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
  if (markers != params.size()) [[unlikely]] {
    String why(allocator_);
    why.append("the SQL has ");
    why.append_uint(markers);
    why.append(" parameter markers (?) but ");
    why.append_uint(params.size());
    why.append(" values were given");
    return fail(DbStatus::InvalidArgument, why.view());
  }
  return params.empty() ? run_text(text.view(), answers) : run_prepared(text.view(), params, answers);
}

DbStatus MySqlConnection::run_text(StringView sql, Answers* answers) {
  begin_command(Command::Query);
  const DbStatus s = send_packet(out_.append(sql.bytes()));
  return s == DbStatus::Ok ? collect(sql, false, answers) : s;
}

DbStatus MySqlConnection::execute(StringView sql, ArrayView<const DbParam> params, UniquePointer<IResultSet>* result) {
  if (result) result->reset();
  DbStatus s = start_statement();
  if (s != DbStatus::Ok) [[unlikely]] return s;
  Answers answers;
  s = finish_statement(run(sql, params, &answers));
  if (s == DbStatus::Ok && result && answers.last) *result = util::move(answers.last);
  return s;
}

DbStatus MySqlConnection::execute_all(StringView sql, DbResultList* results) {
  const DbStatus s = start_statement();
  if (s != DbStatus::Ok) [[unlikely]] return s;
  Answers answers;
  answers.all = results;
  return finish_statement(run(sql, ArrayView<const DbParam>(), &answers));
}

// --- The answers

DbStatus MySqlConnection::read_columns(uint64_t count, TextResultSet* rows, List<ColumnFormat>* columns) {
  uint64_t total = 0;
  for (uint64_t i = 0; i < count; ++i) {
    const DbStatus s = read_packet(kMaxControlPacket);
    if (s != DbStatus::Ok) [[unlikely]] return s;
    if (header() == kErrorHeader) [[unlikely]] return server_error();
    total += body_.size();
    if (total > options_.max_result_bytes + kMaxControlPacket) [[unlikely]] return broken(DbStatus::TooLarge, "the descriptions of the columns are larger than the connection's limit");
    PayloadReader r(body_.view());
    for (int skipped = 0; skipped < 4; ++skipped) r.get_lenenc_bytes();   // catalog, database, table, the table's own name
    const StringView name(r.get_lenenc_bytes());
    r.get_lenenc_bytes();   // the column's own name
    PayloadReader fixed(r.get_lenenc_bytes());
    ColumnFormat format;
    format.charset = fixed.get16();
    format.length = fixed.get32();
    format.type = static_cast<FieldType>(fixed.get8());
    format.flags = fixed.get16();
    format.decimals = fixed.get8();
    if (!r.ok() || !fixed.ok()) [[unlikely]] return broken(DbStatus::Protocol, "a bad column description from the server");
    if (!rows->add_column(name, db_type_for(format)) || !columns->push_back(format)) [[unlikely]] return broken(DbStatus::OutOfMemory, "out of memory");
  }
  if (capabilities_ & kClientDeprecateEof) return DbStatus::Ok;
  const DbStatus s = read_packet(kMaxControlPacket);
  if (s != DbStatus::Ok) [[unlikely]] return s;
  if (header() != kEofHeader) [[unlikely]] return broken(DbStatus::Protocol, "a bad column description from the server");
  return DbStatus::Ok;
}

DbStatus MySqlConnection::add_row(const List<ColumnFormat>& columns, bool binary, TextResultSet* rows) {
  if (!rows->begin_row()) [[unlikely]] return broken(DbStatus::Protocol, "a row that does not match its description");
  PayloadReader r(body_.view());
  String scratch(allocator_);
  ConstByteView nulls;
  if (binary) {   // a zero byte, a bit for each column that is NULL (after two that mean nothing), the values
    r.get8();
    nulls = r.get_bytes((columns.count() + 7 + 2) / 8);
    if (!r.ok()) [[unlikely]] return broken(DbStatus::Protocol, "a truncated row");
  }
  for (uint64_t i = 0; i < columns.count(); ++i) {
    const bool is_null = binary ? (nulls[(i + 2) / 8] >> ((i + 2) & 7)) & 1 : r.take_null();
    bool ok;
    if (is_null) {
      ok = rows->add_null();
    } else {
      StringView text;
      ValueStatus status;
      if (binary) {
        status = binary_value(columns[i], &r, &scratch, &text);
      } else {
        const ConstByteView raw = r.get_lenenc_bytes();
        status = !r.ok() ? ValueStatus::Malformed : text_value(columns[i], raw, &scratch, &text) ? ValueStatus::Ok : ValueStatus::OutOfMemory;
      }
      if (status == ValueStatus::Malformed) [[unlikely]] return broken(DbStatus::Protocol, "a truncated row");
      ok = status == ValueStatus::Ok && rows->add_cell(text);
    }
    if (!ok) [[unlikely]] return broken(DbStatus::OutOfMemory, "out of memory");
  }
  if (!r.at_end()) [[unlikely]] return broken(DbStatus::Protocol, "a row that does not match its description");
  return DbStatus::Ok;
}

DbStatus MySqlConnection::collect(StringView sql, bool binary, Answers* answers) {
  StatementNames names(allocator_);
  if (!names.start(sql)) [[unlikely]] return broken(DbStatus::OutOfMemory, "out of memory");
  uint64_t stored = 0;   // what the answers kept so far take
  uint64_t answer_count = 0;
  bool too_large = false, file_refused = false, call_gave_rows = false;
  for (;;) {
    DbStatus s = read_packet(kMaxControlPacket);
    if (s != DbStatus::Ok) [[unlikely]] return s;
    UniquePointer<TextResultSet> rows = UniquePointer<TextResultSet>::make(allocator_, allocator_);
    if (!rows) [[unlikely]] return broken(DbStatus::OutOfMemory, "out of memory");
    Ending ending;
    const int kind = header();
    bool has_rows = false;

    if (kind == kErrorHeader) {
      PayloadReader r(body_.view());
      r.get8();
      // Nothing but blanks and comments is an error to MySQL; here it is an answer without anything in it, as with the other databases.
      if (r.get16() != kErrEmptyQuery || !names.at_end()) return server_error();
      status_flags_ &= ~kStatusMoreResults;
      if (answer_count) break;
    } else if (kind == kLocalInfileHeader) {   // LOAD DATA LOCAL: the server asks for a file. An empty packet says that there is none
      file_refused = true;
      begin_packet();
      s = send_packet(out_.size() == 4);
      if (s != DbStatus::Ok) [[unlikely]] return s;
      continue;
    } else if (kind == kOkHeader) {
      if (!parse_ending(&ending)) [[unlikely]] return broken(DbStatus::Protocol, "a bad answer from the server");
    } else {
      has_rows = true;
      PayloadReader r(body_.view());
      const uint64_t count = r.get_lenenc();
      if (!r.ok() || !r.at_end() || count == 0 || count > 0xFFFF) [[unlikely]] return broken(DbStatus::Protocol, "a bad answer from the server");
      List<ColumnFormat> columns(allocator_);
      s = read_columns(count, rows.get(), &columns);
      if (s != DbStatus::Ok) [[unlikely]] return s;
      for (;;) {
        look_for_cancel();
        s = read_packet(options_.max_result_bytes + kMaxControlPacket);
        if (s != DbStatus::Ok) [[unlikely]] return s;
        if (header() == kErrorHeader) return server_error();
        // A long row can begin like the packet that ends the rows, but that one is always short.
        const uint64_t longest_ending = capabilities_ & kClientDeprecateEof ? kMaxPacketPayload - 1 : 8;
        if (header() == kEofHeader && body_size_ <= longest_ending) break;
        if (binary && header() != 0) [[unlikely]] return broken(DbStatus::Protocol, "a bad row from the server");
        too_large |= body_size_ > body_.size();
        if (too_large) continue;   // keep reading (to stay in step with the server) and keep nothing
        s = add_row(columns, binary, rows.get());
        if (s != DbStatus::Ok) [[unlikely]] return s;
        too_large = stored + rows->bytes_used() > options_.max_result_bytes;
        if (too_large) [[unlikely]] rows = UniquePointer<TextResultSet>();
      }
      if (!parse_ending(&ending)) [[unlikely]] return broken(DbStatus::Protocol, "a bad answer from the server");
      if (rows) ending.affected = rows->row_count();
    }

    ++answer_count;
    last_warnings_ = names.word().equals("SHOW") ? 0 : ending.warnings;   // (SHOW WARNINGS counts the ones it shows)
    const bool more = (status_flags_ & kStatusMoreResults) != 0;
    const bool ends_call = names.is_call() && !has_rows;
    if (!too_large) {
      const StringView word = names.word();
      const bool counts = has_rows || word.equals("INSERT") || word.equals("UPDATE") || word.equals("DELETE") || word.equals("REPLACE") || word.equals("LOAD");
      String command(allocator_);
      if (!command.append(word) || (counts && (!command.push_back(' ') || !command.append_uint(ending.affected)))) [[unlikely]] return broken(DbStatus::OutOfMemory, "out of memory");
      rows->set_command(command.view(), ending.affected);
      if (answers->all) {
        constexpr uint64_t kAnswerOverhead = 256;   // (many small answers add up too)
        stored += rows->bytes_used() + kAnswerOverhead;
        if (stored > options_.max_result_bytes) [[unlikely]] too_large = true;
        else if (!answers->all->push_back(util::move(rows))) [[unlikely]] return broken(DbStatus::OutOfMemory, "out of memory");
      } else if (!(ends_call && call_gave_rows)) {
        answers->last = util::move(rows);
      }
    }
    call_gave_rows = names.is_call() && has_rows;
    if (!names.is_call() || ends_call) {
      if (!names.next()) [[unlikely]] return broken(DbStatus::OutOfMemory, "out of memory");
    }
    if (!more) break;
  }
  if (too_large) [[unlikely]] {
    answers->last.reset();
    return fail(DbStatus::TooLarge, "the answer is larger than the connection's limit");
  }
  if (file_refused) [[unlikely]] return fail(DbStatus::NotSupported, "LOAD DATA LOCAL is not supported: no file was sent to the server");
  return DbStatus::Ok;
}

// --- Statements with parameters

DbStatus MySqlConnection::skip_definitions(uint32_t count) {
  if (count == 0) return DbStatus::Ok;
  const uint32_t packets = count + !(capabilities_ & kClientDeprecateEof);   // (and the EOF packet behind them)
  for (uint32_t i = 0; i < packets; ++i) {
    const DbStatus s = read_packet(kMaxControlPacket);
    if (s != DbStatus::Ok) [[unlikely]] return s;
    if (header() == kErrorHeader) [[unlikely]] return server_error();
  }
  return DbStatus::Ok;
}

DbStatus MySqlConnection::prepare(StringView sql, uint32_t* statement, uint32_t* markers) {
  begin_command(Command::StmtPrepare);
  DbStatus s = send_packet(out_.append(sql.bytes()));
  if (s != DbStatus::Ok) [[unlikely]] return s;
  s = read_packet(kMaxControlPacket);
  if (s != DbStatus::Ok) [[unlikely]] return s;
  if (header() == kErrorHeader) return server_error();
  PayloadReader r(body_.view());
  const uint8_t kind = r.get8();
  *statement = r.get32();
  const uint32_t columns = r.get16();
  *markers = r.get16();
  if (!r.ok() || kind != kOkHeader) [[unlikely]] return broken(DbStatus::Protocol, "a bad answer from the server");
  s = skip_definitions(*markers);
  return s == DbStatus::Ok ? skip_definitions(columns) : s;   // (they come again with the rows)
}

DbStatus MySqlConnection::send_execute(uint32_t statement, ArrayView<const DbParam> params) {
  begin_command(Command::StmtExecute);
  PayloadWriter w(out_);
  w.put32(statement);
  w.put8(0);    // no cursor: all rows at once
  w.put32(1);   // (always)
  uint32_t bits = 0;   // a bit for every NULL
  for (uint64_t i = 0; i < params.size(); ++i) {
    bits |= uint32_t{params[i].kind == DbParam::Kind::Null} << (i & 7);
    if ((i & 7) == 7 || i + 1 == params.size()) {
      w.put8(bits);
      bits = 0;
    }
  }
  w.put8(1);   // the types follow
  for (const DbParam& p : params) {
    FieldType type = FieldType::Null;
    switch (p.kind) {
      case DbParam::Kind::Null: break;
      case DbParam::Kind::Boolean: type = FieldType::Tiny; break;
      case DbParam::Kind::Integer: type = FieldType::LongLong; break;
      case DbParam::Kind::Real: type = FieldType::Double; break;
      case DbParam::Kind::Text: type = FieldType::VarString; break;
      case DbParam::Kind::Bytes: type = FieldType::Blob; break;
    }
    w.put16(static_cast<uint32_t>(type));
  }
  for (const DbParam& p : params) {
    switch (p.kind) {
      case DbParam::Kind::Null: break;
      case DbParam::Kind::Boolean: w.put8(p.boolean); break;
      case DbParam::Kind::Integer: w.put64(static_cast<uint64_t>(p.integer)); break;
      case DbParam::Kind::Real: w.put64(__builtin_bit_cast(uint64_t, p.real)); break;
      case DbParam::Kind::Text: w.put_lenenc_bytes(p.text.bytes()); break;
      case DbParam::Kind::Bytes: w.put_lenenc_bytes(p.bytes); break;
    }
  }
  return send_packet(w.ok());
}

void MySqlConnection::close_statement(uint32_t statement) {
  if (!open_) return;
  begin_command(Command::StmtClose);
  (void)send_packet(out_.put32(statement));   // (no answer; a connection that breaks here is found closed by the next statement)
}

DbStatus MySqlConnection::run_prepared(StringView sql, ArrayView<const DbParam> params, Answers* answers) {
  if (params.size() > 0xFFFF) [[unlikely]] return fail(DbStatus::InvalidArgument, "a statement can have at most 65535 parameters");
  for (const DbParam& p : params)
    if (p.kind == DbParam::Kind::Real && p.real - p.real != 0) [[unlikely]] return fail(DbStatus::InvalidArgument, "MySQL has no infinite numbers and no NaN");
  uint32_t statement = 0, markers = 0;
  DbStatus s = prepare(sql, &statement, &markers);
  if (s != DbStatus::Ok) return s;
  if (markers != params.size()) [[unlikely]] {   // (the server reads the SQL in another way than translate_markers(): ANSI quotes, version comments)
    close_statement(statement);
    return open_ ? fail(DbStatus::InvalidArgument, "the server finds another number of parameter markers (?) in the SQL than there are values") : error_.status;
  }
  if (cancel_requested()) [[unlikely]] {
    close_statement(statement);
    if (open_ && kill_sent_) (void)settle_kill();
    return open_ ? fail(DbStatus::Cancelled, "the statement was cancelled before it ran") : error_.status;
  }
  s = send_execute(statement, params);
  if (s == DbStatus::Ok) s = collect(sql, true, answers);
  if (!open_) return s;
  // What goes wrong while closing belongs to the next statement, not to this one.
  DbError before(allocator_);
  copy_error(error_, &before);
  close_statement(statement);
  if (!open_) copy_error(before, &error_);
  return s;
}

}  // namespace database::mysql
