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

// How a session with Db2 starts: both sides say what they can (EXCSAT), agree on how to log in (ACCSEC), the client says who it is (SECCHK) and which database
// it wants (ACCRDB). And the second connection that stops a statement of the first.
#include "Database/Db2/Db2Connection.hpp"
#include "Database/Db2/Db2Messages.hpp"
#include "Database/Db2/DrdaSecurity.hpp"
#include "Utility/Move.hpp"

namespace database::db2 {

namespace {
constexpr const char* kProduct = "SQL11058";   // which client library we are like, for servers that look: that of Db2 11.5
constexpr uint32_t kSqlLevel = 11, kSecurityLevel = 9;
constexpr uint32_t kDesLevel = 7, kAesLevel = 9;     // of the security manager
constexpr uint32_t kNameWidth = 18;                  // of the parts of a package's name
constexpr uint64_t kLoginLimit = 1u << 20;           // no answer of a login is nearly this long
constexpr uint32_t kMaxCredential = 1000;

struct ManagerLevel {
  uint16_t manager, level;
};
constexpr ManagerLevel kLevels[] = {{cp::kAgent, 10}, {cp::kSqlAm, kSqlLevel}, {cp::kCmnTcpIp, 5}, {cp::kRdb, 12}, {cp::kSecMgr, kSecurityLevel}, {cp::kUnicodeMgr, kUnicode}};

// A way to log in, best first.
struct Way {
  uint16_t mechanism;
  Encryption encryption;
};
constexpr Way kWays[] = {{secmec::kEncryptedBoth, Encryption::Aes}, {secmec::kEncryptedBoth, Encryption::Des}, {secmec::kEncryptedPassword, Encryption::Aes},
                         {secmec::kEncryptedPassword, Encryption::Des}, {secmec::kPlain, Encryption::Des}, {secmec::kUserOnly, Encryption::Des}};
constexpr bool encrypts(uint16_t mechanism) { return mechanism == secmec::kEncryptedBoth || mechanism == secmec::kEncryptedPassword; }

void append_parameter(ByteBuffer* out, uint16_t code_point, ConstByteView value, bool* fits) {
  const uint64_t length = value.size() + 4;
  const uint8_t head[4] = {static_cast<uint8_t>(length >> 8), static_cast<uint8_t>(length), static_cast<uint8_t>(code_point >> 8), static_cast<uint8_t>(code_point)};
  *fits = *fits && length < 0x8000 && out->append(ConstByteView(head)) && out->append(value);
}

char upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; }

// "11.5.8" from "SQL11058": version, release and modification, of two, two and one digits.
bool append_version(String* out, StringView release, uint32_t* major) {
  StringView digits = release.without_prefix(3);
  uint64_t v = 0, r = 0, m = 0;
  if (digits.size() < 5 || !digits.first(2).parse_uint(&v) || !digits.substr(2, 2).parse_uint(&r) || !digits.substr(4, 1).parse_uint(&m)) return out->append(release);
  *major = static_cast<uint32_t>(v);
  return out->append_uint(v) && out->push_back('.') && out->append_uint(r) && out->push_back('.') && out->append_uint(m);
}
}  // namespace

DbStatus Db2Connection::connect(allocators::IAllocator& allocator, const ConnectionOptions& options, IDatabaseTransport& transport, crypto::IRandom& random, UniquePointer<IConnection>* connection,
                                DbError* error) {
  Endpoint endpoint;
  endpoint.host = options.host.view();
  endpoint.port = options.port ? options.port : kDefaultPort;
  endpoint.timeout_ms = options.connect_timeout_ms;
  endpoint.tls = options.tls;
  UniquePointer<stream::IStream> stream;
  bool encrypted = false;
  DbStatus status = transport.open(endpoint, nullptr, &stream, &encrypted, error);
  if (status != DbStatus::Ok) return status;
  if (!encrypted && tls_required(endpoint.tls)) {
    status = transport.start_tls(endpoint, TlsFraming::None, &stream, error);
    if (status != DbStatus::Ok) return status;
    encrypted = true;
  }
  UniquePointer<Db2Connection> c = UniquePointer<Db2Connection>::make(allocator, allocator, options, transport, util::move(stream));
  if (!c) [[unlikely]] {
    error->set(DbStatus::OutOfMemory, "out of memory");
    return DbStatus::OutOfMemory;
  }
  c->port_ = endpoint.port;
  c->encrypted_ = encrypted;
  status = c->login(options, random);
  if (status != DbStatus::Ok) {
    const DbError& why = c->error_;
    error->set(status, why.message.view());
    error->sqlstate.assign(why.sqlstate.view());
    error->detail.assign(why.detail.view());
    return status;
  }
  *connection = UniquePointer<IConnection>(util::move(c));
  return DbStatus::Ok;
}

bool Db2Connection::put_name(ByteBuffer* out, StringView text, uint32_t width) const {
  const uint64_t at = out->size();
  if (!(server_.utf8 ? out->append(text.bytes()) : append_ebcdic(out, text))) [[unlikely]] return false;
  while (out->size() - at < width)
    if (!out->put8(server_.utf8 ? 0x20 : 0x40)) [[unlikely]] return false;
  return true;
}

// EXCSAT: who we are and what we can.
void Db2Connection::write_attributes(DrdaRequest& request, StringView program) {
  const auto name = [&](uint16_t code_point, StringView text) {
    const uint64_t at = request.begin_inner(code_point);
    ByteBuffer ebcdic(request.allocator());
    if (!append_ebcdic(&ebcdic, text)) [[unlikely]] request.fail();
    request.raw(ebcdic.view());
    request.end_inner(at);
  };
  constexpr uint64_t kLongestName = 255;
  request.command(cp::kExcsat);
  name(cp::kExtNam, program.empty() ? StringView("TheoryCraftOS") : program.first(program.size() < kLongestName ? program.size() : kLongestName));
  name(cp::kSrvNam, "TheoryCraftOS");
  name(cp::kSrvRlsLv, kProduct);
  const uint64_t levels = request.begin_inner(cp::kMgrLvlLs);
  for (const ManagerLevel& l : kLevels) {
    request.raw16(l.manager);
    request.raw16(l.level);
  }
  request.end_inner(levels);
  name(cp::kSrvClsNm, "TheoryCraftOS");
}

void Db2Connection::read_attributes(ConstByteView body, Server* server) {
  String kind(server->release.allocator());
  server->security_level = 0;
  (void)for_each_parameter(body, [&](uint16_t code_point, ConstByteView value) {   // (what is missing stays as it is)
    if (code_point == cp::kSrvClsNm) (void)append_protocol_text(&kind, value);
    else if (code_point == cp::kSrvRlsLv && server->release.empty()) (void)append_protocol_text(&server->release, value);
    else if (code_point == cp::kMgrLvlLs)
      for (uint64_t i = 0; i + 4 <= value.size(); i += 4) {
        const uint32_t manager = number_of(value.subview(i, 2)), level = number_of(value.subview(i + 2, 2));
        if (manager == cp::kSqlAm) server->sql_level = level;
        else if (manager == cp::kSecMgr) server->security_level = level;
        else if (manager == cp::kUnicodeMgr) server->utf8 = level == kUnicode;
      }
  });
  const StringView release = server->release.view();
  if (kind.view().contains("Derby")) server->product = Product::Derby;
  else if (release.starts_with("SQL")) server->product = Product::Luw;
  else if (release.starts_with("DSN")) server->product = Product::Zos;
  else if (release.starts_with("QSQ") || kind.view().starts_with("QAS")) server->product = Product::I;
}

DbStatus Db2Connection::login_failed(const DrdaReply& reply) {
  if (reply.kind == dss::kReply) {
    const ReplyMessage m = read_reply_message(reply.code_point, reply.body);
    if (m.severity < severity::kError && reply.code_point != cp::kRdbNfnRm) return DbStatus::Ok;
    set_error(&error_, m);
    if (reply.code_point == cp::kRdbNfnRm && (!error_.message.assign("the server has no database \"") || !error_.message.append(database_.view()) || !error_.message.push_back('"'))) [[unlikely]]
      return no_memory();
    return error_.status;
  }
  if (reply.code_point != cp::kSqlCard) return DbStatus::Ok;
  SqlCa ca(allocator_);
  // The server may not have said yet which order its numbers are in. No SQLCODE has more than five digits.
  for (uint32_t i = 0; i < 2; ++i) {
    ServerReader in(reply.body, answer_types_);
    const Parsed p = read_sqlca(in, server_.sql_level, &ca);
    if (p == Parsed::OutOfMemory) [[unlikely]] return no_memory();
    if (p == Parsed::Ok && ca.code > -100000 && ca.code < 100000) break;
    answer_types_.little_endian = !answer_types_.little_endian;
    ca.code = 0;
  }
  if (ca.code >= 0) return DbStatus::Ok;
  const int32_t code = ca.code;
  const bool refused = code == -30082 || code == -1060 || code == -922 || code == -20157 || code == -1639, unknown = code == -30061 || code == -1013 || code == -1031;
  String text(allocator_);
  if (!append_message(&text, ca)) [[unlikely]] return no_memory();
  error_.set(refused ? DbStatus::AuthFailed : unknown ? DbStatus::InvalidArgument : DbStatus::Server, text.view());
  if (!error_.sqlstate.assign(ca.sqlstate()) || !append_codes(&error_.detail, ca)) [[unlikely]] return no_memory();
  return error_.status;
}

// Finds out how to log in, and makes the rest of the SECCHK: what says who the user is.
DbStatus Db2Connection::agree_on_security(StringView user, StringView password, crypto::IRandom& random, ByteBuffer* credentials, uint16_t* mechanism) {
  KeyExchange keys[4];             // one for each of the first four ways
  uint32_t way = server_.security_level >= kAesLevel ? 0 : 1, tried = 0;
  bool encryption_failed = false;  // the server has said that it encrypts, but it could not be agreed on how
  for (;;) {
    tried |= 1u << way;
    const Way& w = kWays[way];
    const bool aes = w.encryption == Encryption::Aes;
    ByteBuffer database(allocator_);
    request_.clear();
    request_.command(cp::kAccSec);
    request_.number16(cp::kSecMec, w.mechanism);
    if (!put_name(&database, database_.view(), kNameWidth)) [[unlikely]] return no_memory();
    request_.bytes(cp::kRdbNam, database.view());
    if (encrypts(w.mechanism)) {
      if (!keys[way].start(w.encryption, random)) [[unlikely]] return broken(DbStatus::NotSupported, "there are no random numbers for the encryption of the password");
      if (aes) request_.number16(cp::kEncAlg, kEncryptAes);
      request_.bytes(cp::kSecTkn, keys[way].public_key());
    }
    if (!request_.finish()) [[unlikely]] return no_memory();
    if (!channel_.send(request_, connect_timeout_ms_)) [[unlikely]] return broken(channel_.status(), channel_.error_text());
    channel_.start_answer(connect_timeout_ms_, kLoginLimit, nullptr, nullptr);

    uint32_t offered = 0;          // a bit for each way
    uint16_t other = 0;            // one that this driver does not have
    uint32_t refused = 0, algorithm = aes ? kEncryptAes : kEncryptDes;
    bool answered = false, no_such_parameter = false, listed = false;
    ByteBuffer token(allocator_);
    bool fits = true;
    for (DrdaReply reply; !reply.last;) {
      if (!channel_.read(&reply)) [[unlikely]] return broken(channel_.status(), channel_.error_text());
      if (reply.code_point != cp::kAccSecRd) {
        // Servers from before AES take ENCALG, or so long a number, for a mistake.
        if (aes && (reply.code_point == cp::kPrmNspRm || reply.code_point == cp::kValNspRm || reply.code_point == cp::kSyntaxRm || reply.code_point == cp::kObjNspRm)) {
          no_such_parameter = true;
          continue;
        }
        const DbStatus failure = login_failed(reply);
        if (failure != DbStatus::Ok) return failure;
        continue;
      }
      answered = true;
      const bool whole = for_each_parameter(reply.body, [&](uint16_t code_point, ConstByteView value) {
        if (code_point == cp::kSecMec) {
          for (uint64_t i = 0; i + 2 <= value.size(); i += 2) {
            const uint32_t m = number_of(value.subview(i, 2));
            bool ours = false;
            for (uint32_t k = 0; k < sizeof kWays / sizeof kWays[0]; ++k)
              if (kWays[k].mechanism == m) offered |= 1u << k, ours = true;
            if (!ours) other = static_cast<uint16_t>(m);
          }
          listed = true;
        } else if (code_point == cp::kSecTkn) {
          fits = token.append(value) && fits;
        } else if (code_point == cp::kEncAlg) {
          algorithm = number_of(value);
        } else if (code_point == cp::kSecChkCd) {
          refused = number_of(value);
        }
      });
      if (!whole) [[unlikely]] return broken(DbStatus::Protocol, "the server's answer about logging in cannot be read");
    }
    if (!fits) [[unlikely]] return no_memory();
    if (!answered && !no_such_parameter) [[unlikely]] return broken(DbStatus::Protocol, "the server did not say how to log in");

    const bool accepted = answered && refused == 0 && (!listed || (offered & (1u << way)));
    if (accepted && !encrypts(w.mechanism)) {
      *mechanism = w.mechanism;
      ByteBuffer name(allocator_), word(allocator_);
      const bool luw = server_.product == Product::Luw;
      fits = server_.utf8 ? name.append(user.bytes()) && word.append(password.bytes()) : append_ebcdic(&name, user, luw) && append_ebcdic(&word, password, luw);
      append_parameter(credentials, cp::kUsrId, name.view(), &fits);
      if (w.mechanism == secmec::kPlain) append_parameter(credentials, cp::kPassword, word.view(), &fits);
      word.writable_view().fill(0);
      if (!fits) [[unlikely]] return no_memory();
      if (w.mechanism == secmec::kPlain && !encrypted_ && !messages_.append("warning: the server does not offer to encrypt the password, and the connection is not encrypted either: it was sent as it is\n"))
        [[unlikely]] return no_memory();
      return DbStatus::Ok;
    }
    if (accepted && algorithm == (aes ? kEncryptAes : kEncryptDes) && keys[way].finish(token.view())) {
      *mechanism = w.mechanism;
      ByteBuffer name(allocator_), word(allocator_), secret(allocator_);
      const bool luw = server_.product == Product::Luw, both = w.mechanism == secmec::kEncryptedBoth;
      fits = server_.utf8 ? name.append(user.bytes()) && word.append(password.bytes()) : append_ebcdic(&name, user, luw) && append_ebcdic(&word, password, luw);
      const ConstByteView plain_name = name.view();
      if (both) {
        fits = fits && keys[way].encrypt(plain_name, nullptr, &secret);
        append_parameter(credentials, cp::kSecTkn, secret.view(), &fits);
        secret.clear();
      } else {
        append_parameter(credentials, cp::kUsrId, plain_name, &fits);
      }
      fits = fits && keys[way].encrypt(word.view(), both ? nullptr : &plain_name, &secret);
      append_parameter(credentials, cp::kSecTkn, secret.view(), &fits);
      word.writable_view().fill(0);
      return fits ? DbStatus::Ok : no_memory();
    }
    // Something else, then: the best of what the server offers that was not tried.
    if (encrypts(w.mechanism) && (accepted || refused == 0x1B || (offered & 0x0F))) encryption_failed = true;
    const bool no_aes = server_.security_level < kAesLevel, no_encryption = server_.security_level != 0 && server_.security_level < kDesLevel;
    uint32_t next = 0;
    constexpr uint32_t kWayCount = sizeof kWays / sizeof kWays[0];
    for (; next < kWayCount; ++next) {
      if (tried & (1u << next)) continue;
      if (listed && !(offered & (1u << next))) continue;
      if (!listed && next >= 4 && kWays[next].mechanism == secmec::kUserOnly) continue;
      if (no_aes && next < 4 && kWays[next].encryption == Encryption::Aes) continue;
      if (no_encryption && next < 4) continue;
      break;
    }
    if (next == kWayCount) {
      if (encryption_failed) [[unlikely]] return broken(DbStatus::AuthFailed, "the server and this driver do not agree on how to encrypt the password");
      String why(allocator_);
      if (!why.append("the server wants to log in by ") || !why.append(login_method(other)) || !why.append(", which this driver does not support")) [[unlikely]] return no_memory();
      return broken(DbStatus::NotSupported, other ? why.view() : StringView("the server does not offer any way to log in that this driver has"));
    }
    // A password does not go over an open line when the server would have encrypted it, had it only worked.
    if (kWays[next].mechanism == secmec::kPlain && encryption_failed && !encrypted_) [[unlikely]]
      return broken(DbStatus::AuthFailed, "the server offers to encrypt the password, but not in a way that works here; it is not sent as it is: connect with TLS");
    way = next;
  }
}

// Reads the ACCRDBRM: how the server writes its values, and who it is.
DbStatus Db2Connection::read_database_answer(ConstByteView body) {
  ConstByteView value;
  String product(allocator_);
  if (find_parameter(body, cp::kPrdId, &value) && !append_protocol_text(&product, value)) [[unlikely]] return no_memory();
  if (!product.empty() && !server_.release.assign(product.view())) [[unlikely]] return no_memory();
  const StringView release = server_.release.view();
  if (release.starts_with("SQL")) server_.product = Product::Luw;
  else if (release.starts_with("DSN")) server_.product = Product::Zos;
  else if (release.starts_with("QSQ")) server_.product = Product::I;
  else if (release.starts_with("CSS")) server_.product = Product::Derby;
  server_.version.clear();
  if (!append_version(&server_.version, release, &server_.major)) [[unlikely]] return no_memory();
  if (!find_parameter(body, cp::kTypDefNam, &value) || !server_.types.set_name(value)) [[unlikely]] return broken(DbStatus::NotSupported, "the server writes its numbers in a way that this driver cannot read");
  if (find_parameter(body, cp::kTypDefOvr, &value) && !server_.types.set_ccsids(value)) [[unlikely]] return broken(DbStatus::Protocol, "the server's answer about the database cannot be read");
  interrupt_token_.clear();
  if (find_parameter(body, cp::kRdbIntTkn, &value) && !interrupt_token_.append(value)) [[unlikely]] return no_memory();
  return DbStatus::Ok;
}

// SECCHK and ACCRDB in one go: when the first is refused, the server does not look at the second.
DbStatus Db2Connection::open_database(ConstByteView credentials, uint16_t mechanism, crypto::IRandom& random) {
  ByteBuffer database(allocator_), name(allocator_);
  // The number this unit of work is known by, in lists of what runs on the server: a "network" and an "address" in EBCDIC, and a time, which is a random number here.
  uint8_t token[19] = {0xD5, 0xC6, 0xF0, 0xF0, 0xF0, 0xF0, 0xF0, 0xF1, 0x2E, 0xC3, 0xF0, 0xC1, 0xF5};
  if (!random.fill(ByteView(token).subview(13))) [[unlikely]] return broken(DbStatus::NotSupported, "there are no random numbers");
  if (!put_name(&database, database_.view(), kNameWidth)) [[unlikely]] return no_memory();
  request_.clear();
  request_.command(cp::kSecChk);
  request_.number16(cp::kSecMec, mechanism);
  if (server_.product != Product::Zos) request_.bytes(cp::kRdbNam, database.view());   // (that one wants it only in the other two commands)
  request_.raw(credentials);
  request_.command(cp::kAccRdb);
  request_.bytes(cp::kRdbNam, database.view());
  request_.number16(cp::kRdbAccCl, cp::kSqlAm);
  if (!put_name(&name, kProduct, 0)) [[unlikely]] return no_memory();
  request_.bytes(cp::kPrdId, name.view());
  name.clear();
  if (!put_name(&name, "QTDSQLX86", 0)) [[unlikely]] return no_memory();
  request_.bytes(cp::kTypDefNam, name.view());                                          // our numbers are little endian,
  request_.bytes(cp::kCrrTkn, ConstByteView(token));
  const uint64_t ccsids = request_.begin_inner(cp::kTypDefOvr);                        // and our text UTF-8
  request_.number16(cp::kCcsidSbc, 1208);
  request_.number16(cp::kCcsidDbc, 1200);
  request_.number16(cp::kCcsidMbc, 1208);
  request_.end_inner(ccsids);
  const bool fits = request_.finish();
  const bool sent = fits && channel_.send(request_, connect_timeout_ms_);
  request_.wipe();
  if (!fits) [[unlikely]] return no_memory();
  if (!sent) [[unlikely]] return broken(channel_.status(), channel_.error_text());

  channel_.start_answer(connect_timeout_ms_, kLoginLimit, nullptr, nullptr);
  bool opened = false, checked = false;
  for (DrdaReply reply; !reply.last || (!opened && checked && reply.number < 2);) {
    if (!channel_.read(&reply)) [[unlikely]] return broken(channel_.status(), channel_.error_text());
    if (reply.code_point == cp::kSecChkRm) {
      ConstByteView value;
      const uint32_t code = find_parameter(reply.body, cp::kSecChkCd, &value) ? number_of(value) : 0;
      const ReplyMessage m = read_reply_message(reply.code_point, reply.body);
      if (code != 0 || m.severity >= severity::kError) {
        set_error(&error_, m);
        if (code && (!error_.message.assign(login_failure(code)) || !error_.detail.append(", SECCHKCD ") || !error_.detail.append_uint(code))) [[unlikely]] return no_memory();
        close();
        return DbStatus::AuthFailed;
      }
      checked = true;
    } else if (reply.code_point == cp::kAccRdbRm) {
      const DbStatus status = read_database_answer(reply.body);
      if (status != DbStatus::Ok) return status;
      answer_types_ = server_.types;
      opened = true;
    } else if (reply.code_point == cp::kTypDefNam && reply.kind == dss::kObject) {
      if (!answer_types_.set_name(reply.body)) [[unlikely]] return broken(DbStatus::NotSupported, "the server writes its numbers in a way that this driver cannot read");
    } else if (reply.code_point == cp::kTypDefOvr && reply.kind == dss::kObject) {
      if (!answer_types_.set_ccsids(reply.body)) [[unlikely]] return broken(DbStatus::Protocol, "the server's answer about the database cannot be read");
    } else {
      const DbStatus failure = login_failed(reply);
      if (failure != DbStatus::Ok) {
        close();
        return failure;
      }
    }
  }
  if (!opened) [[unlikely]] return broken(DbStatus::Protocol, "the server did not open the database");
  return DbStatus::Ok;
}

DbStatus Db2Connection::login(const ConnectionOptions& options, crypto::IRandom& random) {
  if (options.user.size() > kMaxCredential || options.password.size() > kMaxCredential || options.database.size() > 255 || !valid_utf8(options.user.view()) || !valid_utf8(options.password.view()) ||
      !valid_utf8(options.database.view())) [[unlikely]]
    return refuse(DbStatus::InvalidArgument, "the user, the password or the name of the database is too long, or not valid UTF-8");
  if (!host_.assign(options.host.view()) || !program_.assign(options.application_name.view())) [[unlikely]] return no_memory();
  request_.clear();
  write_attributes(request_, program_.view());
  if (!request_.finish()) [[unlikely]] return no_memory();
  if (!channel_.send(request_, connect_timeout_ms_)) [[unlikely]] return broken(channel_.status(), channel_.error_text());
  channel_.start_answer(connect_timeout_ms_, kLoginLimit, nullptr, nullptr);
  bool greeted = false;
  for (DrdaReply reply; !reply.last;) {
    if (!channel_.read(&reply)) [[unlikely]] {
      if (channel_.status() == DbStatus::Protocol && !encrypted_) return broken(DbStatus::Protocol, "this is not a Db2 server, or it is one that wants TLS on this port");
      return broken(channel_.status(), channel_.error_text());
    }
    if (reply.code_point == cp::kExcsatRd) {
      read_attributes(reply.body, &server_);
      greeted = true;
      continue;
    }
    const DbStatus failure = login_failed(reply);
    if (failure != DbStatus::Ok) return failure;
  }
  if (!greeted) [[unlikely]] return broken(DbStatus::Protocol, "the server did not say who it is");

  // Db2 keeps names of databases in capitals; with Derby they are names of folders.
  for (const char c : options.database.view())
    if (!database_.push_back(server_.product == Product::Derby ? c : upper(c))) [[unlikely]] return no_memory();
  ByteBuffer credentials(allocator_);
  uint16_t mechanism = 0;
  DbStatus status = agree_on_security(options.user.view(), options.password.view(), random, &credentials, &mechanism);
  if (status == DbStatus::Ok) status = open_database(credentials.view(), mechanism, random);
  credentials.writable_view().fill(0);
  if (status != DbStatus::Ok) return status;

  // The package that dynamic SQL runs in, which every Db2 has for its own clients: small (64 statements), its cursors survive a COMMIT, cursor stability. We only
  // ever have one statement, in its first section.
  package_.clear();
  StringView name = database_.view(), options_behind;
  (void)name.split_once(';', &name, &options_behind);   // (Derby takes options behind the name)
  ByteBuffer part(allocator_);
  const auto put_part = [&](StringView text, bool with_length) {
    part.clear();
    if (!put_name(&part, text, kNameWidth)) [[unlikely]] return false;
    const uint8_t length[2] = {static_cast<uint8_t>(part.size() >> 8), static_cast<uint8_t>(part.size())};
    return (!with_length || package_.append(ConstByteView(length))) && package_.append(part.view());
  };
  if (!put_name(&part, name, 0)) [[unlikely]] return no_memory();
  const bool with_length = part.size() > kNameWidth;   // names that are too long for the plain form: each part then says how long it is
  constexpr uint8_t kSection[2] = {0, 1};
  if (!put_part(name, with_length) || !put_part("NULLID", with_length) || !put_part("SYSSH200", with_length) || !package_.append(StringView("SYSLVL01").bytes()) || !package_.append(ConstByteView(kSection)))
    [[unlikely]] return no_memory();
  return DbStatus::Ok;
}

// Has the server stop what it does for this connection: over another one, which needs no login because the token that it gave us says enough.
bool Db2Connection::interrupt() {
  constexpr uint32_t kTimeoutMs = 5000;
  if (interrupt_token_.size() == 0) return false;
  Endpoint endpoint;
  endpoint.host = host_.view();
  endpoint.port = port_;
  endpoint.timeout_ms = connect_timeout_ms_ < kTimeoutMs ? connect_timeout_ms_ : kTimeoutMs;
  endpoint.tls = tls_;
  DbError error(allocator_);
  UniquePointer<stream::IStream> stream;
  bool encrypted = false;
  if (transport_.open(endpoint, nullptr, &stream, &encrypted, &error) != DbStatus::Ok) return false;
  if (!encrypted && tls_required(tls_) && transport_.start_tls(endpoint, TlsFraming::None, &stream, &error) != DbStatus::Ok) return false;
  DrdaChannel channel(allocator_, util::move(stream));
  DrdaRequest request(allocator_);
  // Sends the one command in `request`. True when the server answers without an error.
  const auto ask = [&] {
    if (!request.finish() || !channel.send(request, endpoint.timeout_ms)) [[unlikely]] return false;
    channel.start_answer(endpoint.timeout_ms, kLoginLimit, nullptr, nullptr);
    bool worked = true;
    for (DrdaReply reply; !reply.last;) {
      if (!channel.read(&reply)) [[unlikely]] return false;
      worked &= reply.kind != dss::kReply || reply.code_point == cp::kExcsatRd || read_reply_message(reply.code_point, reply.body).severity < severity::kError;
    }
    return worked;
  };
  request.clear();
  write_attributes(request, program_.view());
  bool told = ask();
  if (told) {
    request.clear(2);
    request.command(cp::kIntRdbRqs);
    request.bytes(cp::kRdbIntTkn, interrupt_token_.view());
    told = ask();
  }
  channel.close();
  return told;
}

}  // namespace database::db2
