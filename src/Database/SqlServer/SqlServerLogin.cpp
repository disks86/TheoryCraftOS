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

// How a session with SQL Server begins: the PRELOGIN messages that settle encryption, TLS, the LOGIN7 message, and going to another server when told to.
#include "Database/SqlServer/SqlServerConnection.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Utf16.hpp"

namespace database::sqlserver {

namespace {

// What PRELOGIN asks and answers about encryption.
enum : uint8_t { kEncryptOff = 0, kEncryptOn = 1, kEncryptNotSupported = 2, kEncryptRequired = 3 };
// What is in a PRELOGIN message.
enum : uint8_t { kOptionVersion = 0, kOptionEncryption = 1, kOptionInstance = 2, kOptionThread = 3, kOptionMars = 4, kOptionEnd = 0xFF };

constexpr uint32_t kMaxNameCharacters = 128;   // of everything in LOGIN7
constexpr const char* kProgram = "TheoryCraftOS";

bool is_required(TlsMode mode) { return mode == TlsMode::Require || mode == TlsMode::RequireUnverified; }

bool is_login_error(uint32_t number) {
  return number == 18456 || number == 18452 || number == 18470 || number == 18486 || number == 18487 || number == 18488;   // wrong, not trusted, disabled, locked, expired, to be changed
}

void copy_error(DbError* to, const DbError& from) {
  to->clear();
  to->status = from.status;
  to->sqlstate.assign(from.sqlstate.view());
  to->message.assign(from.message.view());
  to->detail.assign(from.detail.view());
}

}  // namespace

DbStatus SqlServerConnection::prelogin(const ConnectionOptions& options, StringView instance, bool can_encrypt, bool* start_tls) {
  *start_tls = false;
  const uint8_t wanted = options.tls != TlsMode::Disable && can_encrypt ? kEncryptOn : kEncryptNotSupported;
  // A table of options (number, offset, length, big endian), then what they point at.
  constexpr uint32_t kTable = 5 * 5 + 1;
  const uint32_t instance_size = static_cast<uint32_t>(instance.size()) + 1;
  const auto put_option = [&](uint8_t option, uint32_t offset, uint32_t size) {
    const uint8_t entry[5] = {option, static_cast<uint8_t>(offset >> 8), static_cast<uint8_t>(offset), static_cast<uint8_t>(size >> 8), static_cast<uint8_t>(size)};
    return out_.append(ConstByteView(entry));
  };
  out_.clear();
  const bool fits = put_option(kOptionVersion, kTable, 6) && put_option(kOptionEncryption, kTable + 6, 1) && put_option(kOptionInstance, kTable + 7, instance_size) &&
                    put_option(kOptionThread, kTable + 7 + instance_size, 4) && put_option(kOptionMars, kTable + 11 + instance_size, 1) && out_.put8(kOptionEnd) && out_.put32(1) &&
                    out_.put16(0) && out_.put8(wanted) && out_.append(instance.bytes()) && out_.put8(0) && out_.put32(0) && out_.put8(0);
  if (!fits) [[unlikely]] return broken(DbStatus::OutOfMemory, "out of memory");
  if (!channel_.send(packet::kPrelogin, out_.view(), options.connect_timeout_ms)) [[unlikely]] return broken(channel_.status(), channel_.error_text());

  channel_.start_answer(options.connect_timeout_ms, nullptr);
  ByteBuffer answer(allocator_);
  while (!channel_.at_end() && answer.size() < kMaxPacketSize)
    if (!answer.put8(channel_.get8())) [[unlikely]] return broken(DbStatus::OutOfMemory, "out of memory");
  if (!channel_.ok()) [[unlikely]] return broken(channel_.status(), channel_.error_text());
  ByteReader table(answer.view());
  uint8_t encryption = kEncryptNotSupported;
  bool found = false;
  for (;;) {
    const uint8_t option = table.u8();
    if (option == kOptionEnd || !table.ok()) break;
    const uint16_t offset = table.be16(), size = table.be16();
    ConstByteView value;
    if (!table.ok() || !answer.view().try_subview(offset, size, &value)) [[unlikely]] return broken(DbStatus::Protocol, "the server's greeting cannot be read");
    if (option != kOptionEncryption || size == 0) continue;
    encryption = value[0];
    found = true;
  }
  if (!table.ok() || !found || encryption > kEncryptRequired) [[unlikely]] return broken(DbStatus::Protocol, "the server's greeting cannot be read");

  if (encryption == kEncryptOn || encryption == kEncryptRequired) {
    if (wanted == kEncryptNotSupported) [[unlikely]]
      return broken(DbStatus::TlsFailed, options.tls == TlsMode::Disable ? "the server only takes encrypted connections, and this one is not to be encrypted"
                                                                         : "the server only takes encrypted connections, and this system has no TLS configuration");
    *start_tls = true;
  } else if (is_required(options.tls)) [[unlikely]] {
    return broken(DbStatus::TlsFailed, "the server does not do TLS and it is required");
  }
  return DbStatus::Ok;
}

DbStatus SqlServerConnection::start_tls(IDatabaseTransport& transport, const Endpoint& endpoint) {
  const DbStatus status = transport.start_tls(endpoint, TlsFraming::TdsPrelogin, &channel_.stream(), &error_);
  if (status != DbStatus::Ok) [[unlikely]] {
    close();
    return status;
  }
  encrypted_ = true;
  return DbStatus::Ok;
}

DbStatus SqlServerConnection::login(const ConnectionOptions& options, StringView host) {
  constexpr uint32_t kFixedPart = 94;
  const StringView program = options.application_name.empty() ? StringView(kProgram) : options.application_name.view();
  // The texts, in the order of their entries in the fixed part.
  const StringView texts[] = {kProgram, options.user.view(), options.password.view(), program, host, StringView(), kProgram, StringView(), options.database.view()};
  constexpr uint32_t kPassword = 2, kExtension = 5, kTexts = sizeof texts / sizeof texts[0];
  ByteBuffer data(allocator_);   // what follows the fixed part
  uint32_t offsets[kTexts] = {}, lengths[kTexts] = {};
  out_.clear();
  bool fits = data.reserve_more(4096) && out_.reserve_more(8192);   // (more than enough, so that the password is in these two buffers only)
  for (uint32_t i = 0; i < kTexts; ++i) {
    offsets[i] = kFixedPart + static_cast<uint32_t>(data.size());
    if (i == kExtension) {   // four bytes that say where the extensions are: at the very end
      lengths[i] = 4;
      fits = fits && data.put32(0);
      continue;
    }
    if (!valid_utf8(texts[i])) [[unlikely]] return broken(DbStatus::InvalidArgument, "the user, password, database or program is not valid UTF-8");
    fits = fits && util::append_utf16le(&data, texts[i]);
    lengths[i] = (kFixedPart + static_cast<uint32_t>(data.size()) - offsets[i]) / 2;
    if (lengths[i] > kMaxNameCharacters) [[unlikely]] return broken(DbStatus::InvalidArgument, "SQL Server takes no user, password, database or host of more than 128 characters");
    if (i == kPassword)   // hidden from a glance, no more: the halves of each byte swapped, and 0xA5
      for (uint64_t k = offsets[i] - kFixedPart; k < data.size(); ++k) {
        uint8_t& b = data.writable_view()[k];
        b = static_cast<uint8_t>((b << 4) | (b >> 4)) ^ 0xA5;
      }
  }
  const uint32_t extensions = kFixedPart + static_cast<uint32_t>(data.size());
  fits = fits && data.patch32(offsets[kExtension] - kFixedPart, extensions) && data.put8(0x0A) && data.put32(0) /* varchar text may come as UTF-8 */ && data.put8(0xFF);

  fits = fits && out_.put32(kFixedPart + static_cast<uint32_t>(data.size())) && out_.put32(kTds74) && out_.put32(kWantedPacketSize) && out_.put32(1) /* our version */ && out_.put32(0) &&
         out_.put32(0) &&
         out_.put8(0xE0) &&     // fail if the database cannot be used; say when database and language change
         out_.put8(0x03) &&     // fail if the language cannot be used; the ANSI settings of ODBC (quoted names, NULL comparisons, text of any length)
         out_.put8(0x00) &&     // T-SQL, not only for reading
         out_.put8(0x18) &&     // there are extensions; any collation is understood
         out_.put32(0) && out_.put32(0x0409);
  for (uint32_t i = 0; i < kTexts; ++i) fits = fits && out_.put16(offsets[i]) && out_.put16(lengths[i]);
  fits = fits && out_.put_zeros(6);                                                   // the address of the network card
  for (uint32_t i = 0; i < 3; ++i) fits = fits && out_.put16(extensions) && out_.put16(0);   // a Windows login, a database file, a new password
  fits = fits && out_.put32(0) && out_.append(data.view());
  const bool sent = fits && channel_.send(packet::kLogin, out_.view(), options.connect_timeout_ms);
  for (uint8_t& b : out_.writable_view()) b = 0;   // (the password was in them)
  for (uint8_t& b : data.writable_view()) b = 0;
  out_.clear();
  if (!fits) [[unlikely]] return broken(DbStatus::OutOfMemory, "out of memory");
  if (!sent) [[unlikely]] return broken(channel_.status(), channel_.error_text());

  channel_.start_answer(options.connect_timeout_ms, nullptr);
  AnswerReader answer(allocator_, channel_, session_, error_, messages_, max_result_bytes_);
  DbStatus status = answer.read(StringView(), nullptr, nullptr);
  messages_.clear();
  if (status == DbStatus::Server && is_login_error(answer.error_number())) status = error_.status = DbStatus::AuthFailed;
  if (status != DbStatus::Ok) [[unlikely]] {
    close();
    return status;
  }
  if (!session_.route_host.empty()) return DbStatus::Ok;
  if (!session_.logged_in) [[unlikely]] return broken(DbStatus::Protocol, "the server did not say whether the login worked");
  if (session_.protocol < kTds72) [[unlikely]] return broken(DbStatus::NotSupported, "this server is older than SQL Server 2005");
  return DbStatus::Ok;
}

// Azure SQL Database looks like any other server, but its databases are strangers to each other.
void SqlServerConnection::ask_edition() {
  UniquePointer<IResultSet> row;
  int64_t edition = 0;
  if (execute("SELECT CAST(SERVERPROPERTY('EngineEdition') AS int)", &row) == DbStatus::Ok && row && row->get_int(0, 0, &edition) && edition > 0 && edition < 1000) edition_ = static_cast<uint32_t>(edition);
  azure_ = edition_ == 5 || edition_ == 12;   // (12: the same in Microsoft Fabric)
  error_.clear();
  messages_.clear();
}

DbStatus SqlServerConnection::connect(allocators::IAllocator& allocator, const ConnectionOptions& options, IDatabaseTransport& transport, UniquePointer<IConnection>* connection, DbError* error) {
  const auto fail = [&](DbStatus status, StringView text) {
    if (error) error->set(status, text);
    return status;
  };
  if (is_required(options.tls) && !transport.can_encrypt()) [[unlikely]] return fail(DbStatus::TlsFailed, "TLS is required and this system has no TLS configuration");
  StringView where = options.host.view(), instance;
  if (options.host.view().split_once('\\', &where, &instance) && options.port == 0) [[unlikely]]
    return fail(DbStatus::InvalidArgument, "for a named instance the port is needed as well");
  if (instance.size() > 255) [[unlikely]] return fail(DbStatus::InvalidArgument, "the name of the instance is too long");
  String host(allocator);
  if (!host.assign(where)) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
  uint16_t port = options.port ? options.port : kDefaultPort;

  for (uint32_t hop = 0; hop <= kMaxRoutes; ++hop) {
    Endpoint endpoint;
    endpoint.host = host.view();
    endpoint.port = port;
    endpoint.timeout_ms = options.connect_timeout_ms;
    endpoint.tls = options.tls;
    UniquePointer<stream::IStream> stream;
    bool encrypted = false;
    DbStatus status = transport.open(endpoint, nullptr, &stream, &encrypted, error);
    if (status != DbStatus::Ok) [[unlikely]] return status;
    UniquePointer<SqlServerConnection> c = UniquePointer<SqlServerConnection>::make(allocator, allocator, options, util::move(stream));
    if (!c) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
    bool tls = false;
    status = c->prelogin(options, instance, transport.can_encrypt(), &tls);
    if (status == DbStatus::Ok && tls) status = c->start_tls(transport, endpoint);
    if (status == DbStatus::Ok) status = c->login(options, host.view());
    if (status != DbStatus::Ok) [[unlikely]] {
      if (error) copy_error(error, c->error_);
      return status;
    }
    if (c->session_.route_host.empty()) {
      c->ask_edition();
      if (!c->open_) [[unlikely]] return fail(DbStatus::ConnectionLost, "the server closed the connection right after the login");
      *connection = UniquePointer<IConnection>(util::move(c));
      return DbStatus::Ok;
    }
    StringView routed = c->session_.route_host.view(), routed_instance;
    (void)c->session_.route_host.view().split_once('\\', &routed, &routed_instance);   // (the port says which instance)
    port = c->session_.route_port;
    if (!host.assign(routed)) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
    instance = StringView();
  }
  return fail(DbStatus::ConnectFailed, "the servers keep sending us on to another");
}

}  // namespace database::sqlserver
