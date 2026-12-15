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
// Getting a session: the listener and where it sends a client, what both sides can do, and the login.
#include "Crypto/Crypto.hpp"
#include "Crypto/Kdf.hpp"
#include "Database/Oracle/OracleConnection.hpp"
#include "Utility/ByteStream.hpp"

namespace database::oracle {

namespace {

constexpr StringView kProgram = "TheoryCraftOS";
constexpr uint32_t kDriverVersion = 1u << 24;        // 1.0.0
constexpr uint32_t kShortConnectString = 230;        // a longer one goes in a packet of its own

// What this side can do, by the places the server looks at. Left out of what Oracle's drivers say is what is not done here: changing the capabilities in the middle of
// a session, pipelined questions, boundaries of requests, transactions without a session, tokens, pools.
constexpr uint8_t kAbilities = 55, kRuntimeAbilities = 13;
enum : uint32_t { kFieldVersion = 7, kFourth = 40 };
constexpr uint8_t kMarksEnd = 0x20;
void fill_abilities(uint8_t (&caps)[kAbilities], bool ends_marked) {
  for (uint8_t& c : caps) c = 0;
  caps[0] = 6;                             // the version of SQL
  caps[4] = 0x08 | 0x02 | 0x20 | 0x40 | 0x80;   // the kinds of login, long names and passwords
  caps[kFieldVersion] = version::kNewest;
  caps[8] = 1;                             // the server converts what it sends to the types asked for
  caps[9] = 1;
  caps[15] = 0x20 | 0x01 | 0x08;           // bits for columns that repeat, the status at the end of a call, return codes
  caps[16] = 0x10 | 0x80;                  // messages about the session within answers
  caps[17] = 3;
  caps[18] = 7;
  caps[19] = 3;
  caps[21] = 1;
  caps[23] = 0x01 | 0x02 | 0x40 | 0x08 | 0x80 | 0x04;   // large objects: eight byte sizes, their encoding, contents with the row, sizes of temporary ones
  caps[26] = 0x04;
  caps[27] = 1;                            // types have numbers of two bytes
  caps[31] = 0x10;
  caps[34] = 12;                           // the highest function
  caps[35] = 0x20;
  caps[37] = 0x10 | 0x20 | 0x80 | 0x08;    // implicit results, long chunks, values for parameters in order
  caps[39] = version::k12_2;
  caps[kFourth] = static_cast<uint8_t>(0x04 | (ends_marked ? kMarksEnd : 0));   // is told when the session is to end
  caps[42] = 0x01 | 0x04;
  caps[44] = 0x08 | 0x02;                  // vectors, tokens that number the questions
  caps[52] = 0x01 | 0x02;                  // binary and sparse vectors
}
constexpr uint8_t kRuntime[kRuntimeAbilities] = {2, 0, 0, 0, 0, 0, 0x01 | 0x04};   // compatible with 8.1 and up; text of 32767 bytes

// The types of values and messages there are, in the order Oracle's drivers list them: `first` to `last` as they are, in the form that all machines share (1), or one that is
// sent as another type or in Oracle's own form (10).
struct TypeRange {
  uint16_t first, last, as;
  uint8_t form;
};
constexpr uint8_t kShared = 1, kOracles = 10;
constexpr TypeRange kTypes[] = {
    {1, 1, 1, 1}, {2, 2, 2, 10}, {8, 8, 8, 1}, {12, 12, 12, 10}, {23, 26, 0, 1}, {27, 27, 27, 10}, {28, 33, 0, 1}, {10, 11, 0, 1}, {40, 41, 0, 1}, {117, 117, 0, 1}, {120, 120, 0, 1},
    {290, 294, 0, 1}, {298, 313, 0, 1}, {315, 323, 0, 1}, {327, 329, 0, 1}, {331, 331, 0, 1}, {333, 346, 0, 1}, {348, 349, 0, 1}, {354, 355, 0, 1}, {359, 359, 0, 1}, {363, 363, 0, 1},
    {380, 391, 0, 1}, {393, 401, 0, 1}, {404, 407, 0, 1}, {413, 427, 0, 1}, {429, 433, 0, 1}, {449, 450, 0, 1}, {454, 463, 0, 1}, {466, 486, 0, 1}, {490, 496, 0, 1}, {498, 502, 0, 1},
    {509, 510, 0, 1}, {513, 514, 0, 1}, {516, 543, 0, 1}, {560, 560, 0, 1}, {565, 565, 0, 1}, {572, 576, 0, 1}, {578, 578, 0, 1}, {563, 564, 0, 1}, {579, 585, 0, 1}, {3, 3, 2, 10}, {4, 4, 2, 10},
    {5, 5, 1, 1}, {6, 6, 2, 10}, {7, 7, 2, 10}, {9, 9, 1, 1}, {15, 15, 1, 1}, {39, 39, 0, 1}, {68, 68, 2, 10}, {91, 91, 2, 10}, {94, 94, 1, 1}, {95, 95, 23, 1}, {96, 96, 0, 1}, {97, 97, 96, 1},
    {100, 102, 0, 1}, {104, 104, 11, 1}, {106, 106, 0, 1}, {108, 108, 109, 1}, {109, 109, 0, 1}, {110, 110, 111, 1}, {111, 115, 0, 1}, {116, 116, 102, 1}, {119, 119, 0, 1}, {198, 198, 0, 1},
    {146, 146, 0, 1}, {152, 152, 2, 10}, {153, 153, 2, 10}, {154, 154, 2, 10}, {155, 155, 1, 1}, {156, 156, 12, 10}, {172, 172, 2, 10}, {178, 183, 0, 1}, {184, 184, 12, 10}, {185, 190, 0, 1},
    {195, 195, 112, 1}, {196, 196, 113, 1}, {197, 197, 114, 1}, {208, 208, 0, 1}, {231, 231, 0, 1}, {232, 232, 231, 1}, {233, 233, 0, 1}, {241, 241, 109, 1}, {252, 252, 0, 1}, {590, 592, 0, 1},
    {613, 616, 0, 1}, {611, 612, 0, 1}, {593, 605, 0, 1}, {622, 632, 0, 1}, {637, 638, 0, 1}, {636, 636, 0, 1}, {639, 639, 0, 1}, {663, 663, 0, 1}, {640, 640, 0, 1}, {652, 652, 0, 1},
    {646, 647, 0, 1}, {127, 127, 0, 1}, {660, 661, 0, 1}, {665, 665, 0, 1}, {668, 670, 0, 1},
};
static_assert(kShared == 1 && kOracles == 10);

// May `text` stand in a connect string? There is no way to write the characters that mean something in it.
bool plain_word(StringView text) {
  for (const char c : text)
    if (static_cast<unsigned char>(c) <= ' ' || c == '(' || c == ')' || c == '=' || c == '\'' || c == '"' || c == '\\' || c == 0x7F) return false;
  return true;
}

// (DESCRIPTION=(ADDRESS=(PROTOCOL=tcp)(HOST=h)(PORT=1521))(CONNECT_DATA=(SERVICE_NAME=s)(CID=(PROGRAM=p)(HOST=c)(USER=u))))
bool make_connect_string(String* out, const Endpoint& endpoint, StringView database, StringView program, bool encrypted) {
  const bool by_sid = database.starts_with(':') || (database.size() > 4 && database.first(4).equals_ignore_case("sid:"));
  if (by_sid) database = database.substr(database.find(':') + 1);
  return out->append("(DESCRIPTION=(ADDRESS=(PROTOCOL=") && out->append(encrypted ? "tcps" : "tcp") && out->append(")(HOST=") && out->append(endpoint.host) && out->append(")(PORT=") &&
         out->append_uint(endpoint.port) && out->append("))(CONNECT_DATA=") &&
         (database.empty() || (out->append(by_sid ? "(SID=" : "(SERVICE_NAME=") && out->append(database) && out->push_back(')'))) && out->append("(CID=(PROGRAM=") && out->append(program) &&
         out->append(")(HOST=") && out->append(kProgram) && out->append(")(USER=user)))") && (!tls_verified(endpoint.tls) || !encrypted || out->append("(SECURITY=(SSL_SERVER_DN_MATCH=ON))")) &&
         out->push_back(')');
}

// The value behind "(KEY=" in a connect string.
StringView descriptor_value(StringView text, StringView key) {
  for (uint64_t i = 0; i < text.size(); ++i) {
    if (text[i] != '(') continue;
    StringView inner = text.substr(i + 1).trimmed();
    if (inner.size() <= key.size() || !inner.first(key.size()).equals_ignore_case(key)) continue;
    inner = inner.substr(key.size()).trimmed();
    if (!inner.starts_with('=')) continue;
    inner = inner.substr(1);
    uint64_t end = 0;
    while (end < inner.size() && inner[end] != ')' && inner[end] != '(') ++end;
    return inner.first(end).trimmed();
  }
  return StringView();
}

// --- The login

constexpr uint32_t kVerifier11Old = 0xB152, kVerifier11 = 0x1B25, kVerifier12 = 0x4815;
constexpr uint64_t kMostIterations = 10000000;   // (servers ask for 4096; one that asks for far more only wants to keep this machine busy)

// Bytes that are wiped when they are done with.
template <uint32_t N>
struct Secret {
  uint8_t bytes[N] = {};
  ~Secret() {
    volatile uint8_t* p = bytes;   // (so that the compiler does not leave it out)
    for (uint32_t i = 0; i < N; ++i) p[i] = 0;
  }
  ByteView view() { return ByteView(bytes); }
};

int hex_digit(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }
// Fills the front of `out`; `size` is how much. False when it is not hexadecimal, or too long.
bool from_hex(StringView text, ByteView out, uint32_t* size) {
  if (text.size() % 2 || text.size() / 2 > out.size()) [[unlikely]] return false;
  for (uint64_t i = 0; i < text.size(); i += 2) {
    const int high = hex_digit(text[i]), low = hex_digit(text[i + 1]);
    if (high < 0 || low < 0) [[unlikely]] return false;
    out[i / 2] = static_cast<uint8_t>(high * 16 + low);
  }
  *size = static_cast<uint32_t>(text.size() / 2);
  return true;
}
bool append_upper_hex(String* out, ConstByteView bytes) {
  constexpr char kDigits[] = "0123456789ABCDEF";
  for (const uint8_t b : bytes)
    if (!out->push_back(kDigits[b >> 4]) || !out->push_back(kDigits[b & 15])) [[unlikely]] return false;
  return true;
}
// Encrypts or decrypts in place, with an initialization vector of zeros.
bool crypt(ConstByteView key, ByteView data, bool decrypt) {
  crypto::Aes aes;
  constexpr uint8_t kZeros[16] = {};
  if (data.size() % 16 || !aes.set_key(key)) [[unlikely]] return false;
  aes.cbc(kZeros, data, decrypt);
  return true;
}

void put_pair(MessageWriter& out, StringView key, StringView value, uint32_t flags = 0) { out.counted(key).counted(value).number(flags); }

// The strings of a login are wiped as well.
struct SecretText : String {
  explicit SecretText(allocators::IAllocator& allocator) : String(allocator) {}
  ~SecretText() { wipe(); }
};

}  // namespace

// ------------------------------------------------------------------------------------------------------------------------------------------------------

OracleConnection::Account OracleConnection::account_of(StringView user) {
  struct Role {
    StringView word;
    uint32_t mode;
  };
  static constexpr Role kRoles[] = {{"sysdba", mode::kSysDba}, {"sysoper", mode::kSysOper}, {"sysasm", mode::kSysAsm}, {"sysbackup", mode::kSysBackup}, {"sysdg", mode::kSysDg}, {"syskm", mode::kSysKm}, {"sysrac", mode::kSysRac}};
  const StringView text = user.trimmed();
  for (const Role& role : kRoles) {
    if (text.size() <= role.word.size() || !text.last(role.word.size()).equals_ignore_case(role.word)) continue;
    const StringView before = text.first(text.size() - role.word.size()), as = before.trimmed();
    if (before.size() == as.size() || as.size() < 3 || !as.last(2).equals_ignore_case("as")) continue;
    const StringView name = as.first(as.size() - 2);
    if (name.trimmed().size() == name.size() || name.trimmed().empty()) continue;   // ("bas sysdba" asks for nothing)
    return Account{name.trimmed(), role.mode};
  }
  return Account{text, 0};
}

DbStatus OracleConnection::connect(allocators::IAllocator& allocator, const ConnectionOptions& options, IDatabaseTransport& transport, crypto::IRandom& random,
                                   UniquePointer<IConnection>* connection, DbError* error) {
  const auto fail = [&](DbStatus status, StringView text) {
    error->set(status, text);
    return status;
  };
  Endpoint endpoint;
  endpoint.host = options.host.view();
  endpoint.port = options.port ? options.port : kDefaultPort;
  endpoint.timeout_ms = options.connect_timeout_ms;
  endpoint.tls = options.tls;
  if (!plain_word(options.host.view()) || !plain_word(options.database.view())) [[unlikely]] return fail(DbStatus::InvalidArgument, "the name of a host or service cannot have blanks, quotes, brackets or = in it");
  bool encrypt = tls_required(options.tls);
  const StringView program = options.application_name.empty() || !plain_word(options.application_name.view()) ? kProgram : options.application_name.view();
  String connect_string(allocator), host(allocator), redirect(allocator);
  if (!make_connect_string(&connect_string, endpoint, options.database.view(), program, encrypt)) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");

  for (uint32_t hops = 0; hops <= kMaxRedirects; ++hops) {
    UniquePointer<stream::IStream> stream;
    bool encrypted = false;
    DbStatus status = transport.open(endpoint, nullptr, &stream, &encrypted, error);
    if (status != DbStatus::Ok) [[unlikely]] return status;
    if (encrypt && !encrypted) {
      status = transport.start_tls(endpoint, TlsFraming::None, &stream, error);
      if (status != DbStatus::Ok) [[unlikely]] return status;
      encrypted = true;
    }
    UniquePointer<OracleConnection> session = UniquePointer<OracleConnection>::make(allocator, allocator, options, util::move(stream));
    if (!session) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
    session->encrypted_ = encrypted;
    redirect.clear();
    status = session->greet(transport, endpoint, connect_string.view(), hops != 0, &redirect);
    if (status == DbStatus::Ok && redirect.empty()) status = session->login(options, random);
    if (status != DbStatus::Ok) [[unlikely]] {
      session->close();
      error->status = session->error_.status;
      return error->sqlstate.assign(session->error_.sqlstate.view()) && error->message.assign(session->error_.message.view()) && error->detail.assign(session->error_.detail.view())
                 ? status
                 : fail(DbStatus::OutOfMemory, "out of memory");
    }
    if (redirect.empty()) {
      *connection = UniquePointer<IConnection>(util::move(session));
      return DbStatus::Ok;
    }
    session->channel_.close();
    session->open_ = false;
    StringView address, rest;
    uint64_t port = 0;
    if (!redirect.view().split_once('\0', &address, &rest)) [[unlikely]] return fail(DbStatus::Protocol, "the listener sends the connection on, but does not say where to");
    const StringView new_host = descriptor_value(address, "HOST");
    if (new_host.empty() || !descriptor_value(address, "PORT").parse_uint(&port) || port == 0 || port > 0xFFFF) [[unlikely]]
      return fail(DbStatus::Protocol, "the listener sends the connection on, but does not say where to");
    if (!host.assign(new_host) || !connect_string.assign(rest)) [[unlikely]] return fail(DbStatus::OutOfMemory, "out of memory");
    endpoint.host = host.view();
    endpoint.port = static_cast<uint16_t>(port);
    encrypt = encrypt || descriptor_value(address, "PROTOCOL").equals_ignore_case("tcps");   // (never less than was asked for)
  }
  return fail(DbStatus::ConnectFailed, "the listener sends the connection on and on");
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The listener

DbStatus OracleConnection::greet(IDatabaseTransport& transport, const Endpoint& endpoint, StringView connect_string, bool redirected, String* redirect) {
  const uint32_t timeout_ms = endpoint.timeout_ms;
  if (connect_string.size() > 0xFFFF) [[unlikely]] return refuse(DbStatus::InvalidArgument, "the name of the service is too long");
  const bool apart = connect_string.size() > kShortConnectString;
  out_.clear();
  MessageWriter out(&out_);
  constexpr uint16_t kDoNotCare = 1, kCharacteristics = 0x4F98, kDataOffset = 74;
  constexpr uint8_t kNoNativeEncryption = 0x84;
  out.be16(kTnsWanted).be16(kTnsMinimum).be16(kDoNotCare).be16(kSduSize).be16(kSduSize).be16(kCharacteristics).be16(0).be16(1);
  out.be16(static_cast<uint32_t>(connect_string.size())).be16(kDataOffset).be32(0).u8(kNoNativeEncryption).u8(kNoNativeEncryption).zeros(24).be32(kSduSize).be32(kSduSize).zeros(8);
  if (!apart) out.raw(connect_string);
  if (!out.ok()) [[unlikely]] return no_memory();
  channel_.start_answer(timeout_ms, nullptr);
  constexpr uint32_t kMostResends = 10;
  for (uint32_t tries = 0; tries < kMostResends; ++tries) {
    if (!channel_.send_packet(packet::kConnect, redirected ? packet::kAfterRedirect : 0, out_.view(), timeout_ms) ||
        (apart && !channel_.send(connect_string.bytes(), timeout_ms))) [[unlikely]]
      return broken(channel_.status(), channel_.error_text());
    if (!channel_.read_packet()) [[unlikely]] return broken(channel_.status(), channel_.error_text());
    ByteReader in(channel_.packet_body());
    switch (channel_.packet_type()) {
      case packet::kResend:
        // The listener has given the connection to another process, which knows nothing of the TLS session and starts one of its own.
        if (encrypted_ && (channel_.packet_flags() & packet::kTlsRenegotiation)) {
          const DbStatus status = transport.restart_tls(endpoint, &channel_.stream(), &error_);
          if (status != DbStatus::Ok) [[unlikely]] {
            close();
            return status;
          }
        }
        break;
      case packet::kAccept: {
        const uint32_t version = in.be16();
        in.skip(12);
        const uint8_t flags = in.u8();
        in.skip(9);
        const uint32_t size = in.be32();
        if (version < kTnsLongLengths) [[unlikely]] return broken(DbStatus::NotSupported, "the server is too old: this driver needs Oracle Database 12.1 or newer");
        uint32_t more = 0;
        if (version >= kTnsSecondFlags) {
          in.skip(5);
          more = in.be32();
        }
        if (!in.ok() || version > kTnsWanted) [[unlikely]] return broken(DbStatus::Protocol, "the listener's answer makes no sense");
        if (flags & kNativeEncryptionRequired) [[unlikely]]
          return broken(DbStatus::NotSupported, "the server requires Oracle's native network encryption, which this driver does not have: connect with TLS, or have SQLNET.ENCRYPTION_SERVER set to ACCEPTED");
        channel_.use_long_lengths(size);
        session_.fast_login = (more & kAcceptFastAuth) != 0;
        session_.ends_marked = version >= kTnsEndOfResponse && (more & kAcceptEndOfResponse) != 0;
        return DbStatus::Ok;
      }
      case packet::kRefuse: {
        in.skip(2);
        const StringView why(in.take(in.be16()));
        const StringView code = descriptor_value(why, "ERR");
        uint64_t number = 0;
        (void)code.parse_uint(&number);
        error_.set(DbStatus::ConnectFailed, number == 12514 || number == 12516 || number == 12520 ? "the listener does not know the service, or it is not running"
                                            : number == 12505                                     ? "the listener does not know an instance with this SID"
                                            : number == 12528 || number == 12526                  ? "the listener does not let anybody in to the database just now"
                                                                                                  : "the listener refused the connection");
        if (number && (!error_.message.append(" (ORA-") || !error_.message.append_uint(number) || !error_.message.push_back(')'))) [[unlikely]] return no_memory();
        if (!error_.detail.assign(why)) [[unlikely]] return no_memory();
        close();
        return DbStatus::ConnectFailed;
      }
      case packet::kRedirect: {   // the text may come with it or in the packets behind it
        const uint32_t length = in.be16();
        ConstByteView part = in.rest();
        for (;;) {
          if (!redirect->append(StringView(part))) [[unlikely]] return no_memory();
          if (redirect->size() >= length) break;
          if (!channel_.read_packet()) [[unlikely]] return broken(channel_.status(), channel_.error_text());
          const ConstByteView body = channel_.packet_body();
          if (channel_.packet_type() != packet::kData || body.size() <= 2) [[unlikely]] return broken(DbStatus::Protocol, "the listener's answer makes no sense");
          part = body.subview(2);
        }
        redirect->truncate(length);
        return redirect->empty() ? broken(DbStatus::Protocol, "the listener sends the connection on, but does not say where to") : DbStatus::Ok;
      }
      default: return broken(DbStatus::Protocol, "what answers there is not an Oracle listener");
    }
  }
  return broken(DbStatus::ConnectFailed, "the listener wants to be asked again and again");
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// What both sides can do

bool OracleConnection::put_protocol(MessageWriter& out) {
  out.u8(message::kProtocol).u8(6).u8(0).raw(kProgram).u8(0);
  return out.ok();
}

bool OracleConnection::put_data_types(MessageWriter& out, bool ends_marked) {
  uint8_t caps[kAbilities];
  fill_abilities(caps, ends_marked);
  if (!session_.fast_login) caps[kFieldVersion] = session_.field_version;   // (the server has said what it can do)
  constexpr uint8_t kManyBytes = 1, kConvertLengths = 2;
  out.u8(message::kDataTypes).le16(charset::kUtf8).le16(charset::kUtf8).u8(kManyBytes | kConvertLengths).bytes(ConstByteView(caps)).bytes(ConstByteView(kRuntime));
  for (const TypeRange& range : kTypes)
    for (uint32_t t = range.first; t <= range.last; ++t) out.be16(t).be16(range.as ? range.as : t).be16(range.form).be16(0);
  out.be16(0);
  return out.ok();
}

bool OracleConnection::read_protocol() {
  TnsChannel& in = channel_;
  in.skip(2);   // the version of this exchange
  constexpr uint32_t kLongestBanner = 4096;
  for (uint32_t i = 0; in.ok() && in.get8() != 0; ++i)
    if (i == kLongestBanner) [[unlikely]] in.fail_protocol();
  session_.charset = in.le16();
  in.skip(1);
  in.skip(uint64_t{in.le16()} * 5);
  ByteBuffer raw(allocator_);
  if (!raw.append_unwritten(in.be16())) [[unlikely]] in.fail_memory();
  if (!in.read(raw.writable_view())) [[unlikely]] return false;
  uint8_t a = 0, b = 0, high = 0, low = 0;   // (a description of how the server lays out numbers, and far in it the national character set)
  if (raw.view().try_get(5, &a) && raw.view().try_get(6, &b) && raw.view().try_get(uint64_t{9} + a + b, &high) && raw.view().try_get(uint64_t{10} + a + b, &low))
    session_.national_charset = static_cast<uint16_t>(high << 8 | low);
  raw.clear();
  constexpr uint32_t kLongestAbilities = 4096;
  (void)in.bytes(&raw, kLongestAbilities);
  uint8_t field_version = 0;
  if (!raw.view().try_get(kFieldVersion, &field_version)) field_version = version::k12_1;
  raw.clear();
  (void)in.bytes(&raw, kLongestAbilities);
  uint8_t runtime = 0;
  (void)raw.view().try_get(6, &runtime);
  if (!in.ok()) [[unlikely]] return false;
  if (field_version < version::k12_1) [[unlikely]] {
    in.fail(DbStatus::NotSupported, "the server is too old: this driver needs Oracle Database 12.1 or newer");
    return false;
  }
  session_.field_version = field_version < version::kNewest ? field_version : version::kNewest;
  session_.max_string = runtime & 0x04 ? 32767 : 4000;
  return true;
}

bool OracleConnection::read_data_types() {
  while (channel_.ok()) {
    if (channel_.be16() == 0) break;
    if (channel_.be16() != 0) channel_.skip(4);
  }
  return channel_.ok();
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The login. The server first sends what the password was mixed with when it was stored, and a random key encrypted with what it has stored. Who knows the password can
// decrypt that, and sends another random key back in the same way. From both comes the key of the session, with which the password itself goes to the server. The server
// answers with a text encrypted in the same key, which shows that it did know the password before.

void OracleConnection::put_login_start(MessageWriter& out, const Account& account, const ConnectionOptions& options) {
  const StringView program = options.application_name.empty() ? kProgram : options.application_name.view();
  put_call(out, function::kStartSession);
  out.u8(1).number(account.name.size()).number(mode::kLogon | account.mode).u8(1).number(5).u8(1).u8(1).bytes(account.name);
  put_pair(out, "AUTH_TERMINAL", "unknown");
  put_pair(out, "AUTH_PROGRAM_NM", program);
  put_pair(out, "AUTH_MACHINE", kProgram);
  put_pair(out, "AUTH_PID", "1");
  put_pair(out, "AUTH_SID", "user");
}

DbStatus OracleConnection::login_failed(const AnswerReader& answer) {
  (void)server_error(answer, nullptr);
  switch (answer.error()) {
    case 1005: case 1017: case 1031: case 1040: case 1045: case 1918: case 28000: case 28001: case 28003: case 28009: case 28040: case 28759: case 1994: error_.status = DbStatus::AuthFailed; break;
    default: break;
  }
  const DbStatus status = error_.status;
  close();
  return status;
}

DbStatus OracleConnection::login(const ConnectionOptions& options, crypto::IRandom& random) {
  const Account account = account_of(options.user.view());
  const uint32_t usual_timeout = query_timeout_ms_;
  query_timeout_ms_ = options.connect_timeout_ms;
  const bool ends_marked = session_.ends_marked;
  const auto lost = [&] { return broken(channel_.status(), channel_.error_text()); };
  // Sends out_ and gets ready for what comes.
  const auto send = [&](bool fits) {
    if (!fits) [[unlikely]] return no_memory();
    if (!channel_.send(out_.view(), query_timeout_ms_)) [[unlikely]] return lost();
    channel_.start_answer(query_timeout_ms_, nullptr);
    return DbStatus::Ok;
  };
  AnswerReader challenge(allocator_, channel_, session_, messages_);
  challenge.expect_login();
  DbStatus status;
  if (session_.fast_login) {
    channel_.expect_end_of_response(ends_marked);
    out_.clear();
    MessageWriter out(&out_);
    out.u8(message::kFastAuth).u8(1).u8(1).u8(0);
    put_protocol(out);
    out.be16(0).u8(0).be16(0).u8(version::k19_1_1);   // (the version that the other two are written in, since the server has not said its own yet)
    session_.field_version = version::k19_1_1;
    put_data_types(out, ends_marked);
    put_login_start(out, account, options);
    session_.field_version = version::kNewest;
    status = send(out.ok());
    if (status != DbStatus::Ok) [[unlikely]] return status;
    if (channel_.peek8() == message::kProtocol) {
      channel_.get8();
      if (!read_protocol() && !channel_.interrupted()) [[unlikely]] return lost();
    }
    if (channel_.peek8() == message::kDataTypes) {
      channel_.get8();
      if (!read_data_types() && !channel_.interrupted()) [[unlikely]] return lost();
    }
    channel_.go_on();   // (if the server broke off, it now says why)
  } else {
    session_.ends_marked = false;
    for (uint32_t step = 0; step < 2; ++step) {
      const bool types = step == 1;
      out_.clear();
      MessageWriter out(&out_);
      status = send(types ? put_data_types(out, ends_marked) : put_protocol(out));
      if (status != DbStatus::Ok) [[unlikely]] return status;
      const uint8_t kind = channel_.peek8();
      if (kind != (types ? message::kDataTypes : message::kProtocol) || channel_.interrupted()) [[unlikely]] {   // an error, then
        channel_.go_on();
        if (!channel_.ok() || !challenge.read()) return lost();
        return challenge.error() ? login_failed(challenge) : broken(DbStatus::Protocol, "the server does not go on with the login");
      }
      channel_.get8();
      if (!(types ? read_data_types() : read_protocol())) [[unlikely]] return lost();
    }
    session_.ends_marked = ends_marked;
    channel_.expect_end_of_response(ends_marked);
    out_.clear();
    MessageWriter out(&out_);
    put_login_start(out, account, options);
    status = send(out.ok());
    if (status != DbStatus::Ok) [[unlikely]] return status;
  }
  if (!challenge.read()) [[unlikely]] return lost();
  if (challenge.error()) return login_failed(challenge);
  status = prove_password(account, options, random, challenge);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  query_timeout_ms_ = usual_timeout;
  prepare_session();
  return open_ ? DbStatus::Ok : error_.status;
}

DbStatus OracleConnection::prove_password(const Account& account, const ConnectionOptions& options, crypto::IRandom& random, const AnswerReader& challenge) {
  const auto nonsense = [&] { return broken(DbStatus::Protocol, "the server's part of the login makes no sense"); };
  const StringView password = options.password.view();
  if (challenge.login_value("AUTH_SESSKEY").empty()) [[unlikely]] return broken(DbStatus::NotSupported, "the server wants another kind of login than with a password");
  const uint32_t kind = challenge.login_flags("AUTH_VFR_DATA");
  const bool modern = kind == kVerifier12;
  if (!modern && kind != kVerifier11 && kind != kVerifier11Old) [[unlikely]]
    return broken(DbStatus::NotSupported, "the server has the password only in the form of Oracle 10g, which is not safe to use: the password has to be set anew");
  constexpr uint32_t kMostSalt = 64, kMostKey = 64;
  uint8_t salt[kMostSalt + 32];
  uint32_t salt_size = 0;
  if (!from_hex(challenge.login_value("AUTH_VFR_DATA"), ByteView(salt).first(kMostSalt), &salt_size)) [[unlikely]] return nonsense();
  const ConstByteView salt_view = ConstByteView(salt).first(salt_size);

  // The key that the password and the salt give: `key_size` bytes.
  const uint32_t key_size = modern ? 32 : 24;
  Secret<64> digest, stretched;
  Secret<32> password_key;
  if (modern) {
    uint64_t rounds = 0;
    if (!challenge.login_value("AUTH_PBKDF2_VGEN_COUNT").parse_uint(&rounds) || rounds == 0 || rounds > kMostIterations) [[unlikely]] return nonsense();
    constexpr StringView kPurpose = "AUTH_PBKDF2_SPEEDY_KEY";
    uint8_t purpose[kMostSalt + 32];
    ByteWriter w{ByteView(purpose)};
    w.bytes(salt_view);
    w.bytes(kPurpose.bytes());
    if (!w.ok() || !crypto::pbkdf2(crypto::HashKind::Sha512, password.bytes(), w.written(), static_cast<uint32_t>(rounds), stretched.view())) [[unlikely]] return nonsense();
    crypto::Hasher hasher(crypto::HashKind::Sha512);
    hasher.update(stretched.view());
    hasher.update(salt_view);
    hasher.finish(digest.bytes);
  } else {
    crypto::Hasher hasher(crypto::HashKind::Sha1);   // (20 bytes, and zeros behind them)
    hasher.update(password.bytes());
    hasher.update(salt_view);
    hasher.finish(digest.bytes);
  }
  password_key.view().copy_from(digest.view().first(32));
  const ConstByteView key = password_key.view().first(key_size);

  // Both halves of the session's key.
  Secret<kMostKey> theirs, ours, ours_encrypted;
  uint32_t half = 0;
  if (!from_hex(challenge.login_value("AUTH_SESSKEY"), theirs.view(), &half) || half < key_size || half % 16 || (half != 48 && half < 32)) [[unlikely]] return nonsense();
  if (!crypt(key, theirs.view().first(half), true)) [[unlikely]] return nonsense();
  if (!random.fill(ours.view().first(half))) [[unlikely]] return broken(DbStatus::NotSupported, "this system has no random numbers to give");
  ours_encrypted.view().copy_from(ours.view());
  if (!crypt(key, ours_encrypted.view().first(half), false)) [[unlikely]] return nonsense();

  Secret<32> session_key;
  if (half == 48) {   // as 11g has it
    Secret<24> mixed;
    for (uint32_t i = 0; i < 24; ++i) mixed.bytes[i] = theirs.bytes[16 + i] ^ ours.bytes[16 + i];
    Secret<32> hashes;
    crypto::hash(crypto::HashKind::Md5, mixed.view().first(16), hashes.bytes);
    crypto::hash(crypto::HashKind::Md5, mixed.view().subview(16), hashes.view().subview(16).data());
    session_key.view().copy_from(hashes.view());
  } else {
    uint64_t rounds = 0;
    uint8_t mix[kMostSalt];
    uint32_t mix_size = 0;
    if (!from_hex(challenge.login_value("AUTH_PBKDF2_CSK_SALT"), ByteView(mix), &mix_size) || !challenge.login_value("AUTH_PBKDF2_SDER_COUNT").parse_uint(&rounds) || rounds == 0 || rounds > kMostIterations) [[unlikely]]
      return nonsense();
    SecretText both(allocator_);   // (the hexadecimal digits, not the bytes)
    if (!both.reserve(key_size * 4) || !append_upper_hex(&both, ours.view().first(key_size)) || !append_upper_hex(&both, theirs.view().first(key_size))) [[unlikely]] return no_memory();
    if (!crypto::pbkdf2(crypto::HashKind::Sha512, both.view().bytes(), ConstByteView(mix).first(mix_size), static_cast<uint32_t>(rounds), session_key.view().first(key_size))) [[unlikely]] return nonsense();
  }
  const ConstByteView shared = session_key.view().first(key_size);

  // What goes back: our half, the password behind 16 random bytes, and (12c) the stretched password likewise, so that the server need not do that work again.
  SecretText half_text(allocator_), password_text(allocator_), stretched_text(allocator_);
  if (!append_upper_hex(&half_text, ours_encrypted.view().first(half == 48 ? 48 : 32))) [[unlikely]] return no_memory();
  ByteBuffer secret(allocator_);
  const uint64_t padding = 16 - password.size() % 16;
  if (password.size() > 1024) [[unlikely]] return broken(DbStatus::AuthFailed, "the password is longer than any that Oracle has");
  if (!secret.reserve_more(16 + password.size() + padding) || !secret.append_unwritten(16)) [[unlikely]] return no_memory();
  if (!random.fill(secret.writable_view())) [[unlikely]] return broken(DbStatus::NotSupported, "this system has no random numbers to give");
  bool fits = secret.append(password.bytes());
  for (uint64_t i = 0; i < padding; ++i) fits = fits && secret.put8(static_cast<uint8_t>(padding));
  fits = fits && crypt(shared, secret.writable_view(), false) && append_upper_hex(&password_text, secret.view());
  if (!fits) [[unlikely]] return no_memory();
  if (modern) {
    Secret<80> again;
    if (!random.fill(again.view().first(16))) [[unlikely]] return broken(DbStatus::NotSupported, "this system has no random numbers to give");
    again.view().subview(16).copy_from(stretched.view());
    if (!crypt(shared, again.view(), false)) [[unlikely]] return nonsense();
    if (!append_upper_hex(&stretched_text, again.view())) [[unlikely]] return no_memory();
  }

  out_.clear();
  MessageWriter out(&out_);
  put_call(out, function::kAuthenticate);
  out.u8(1).number(account.name.size()).number(mode::kLogon | mode::kWithPassword | account.mode).u8(1).number(modern ? 7 : 6).u8(1).u8(1).bytes(account.name);
  put_pair(out, "AUTH_SESSKEY", half_text.view(), 1);
  if (modern) put_pair(out, "AUTH_PBKDF2_SPEEDY_KEY", stretched_text.view());
  put_pair(out, "AUTH_PASSWORD", password_text.view());
  String number(allocator_);
  fits = number.append_uint(kDriverVersion);
  put_pair(out, "SESSION_CLIENT_CHARSET", "873");
  put_pair(out, "SESSION_CLIENT_DRIVER_NAME", kProgram);
  put_pair(out, "SESSION_CLIENT_VERSION", number.view());
  put_pair(out, "AUTH_ALTER_SESSION", StringView("ALTER SESSION SET TIME_ZONE='+00:00'\0", 37), 1);
  if (!out.ok() || !fits) [[unlikely]] return no_memory();
  AnswerReader answer(allocator_, channel_, session_, messages_);
  answer.expect_login();
  const DbStatus status = call(answer);
  if (status != DbStatus::Ok) [[unlikely]] return status;
  constexpr uint32_t kExpiresSoon = 28002;
  if (answer.error() == kExpiresSoon) {
    if (!messages_.append(answer.error_text()) || !messages_.push_back('\n')) [[unlikely]] return no_memory();
  } else if (answer.error()) {
    return login_failed(answer);
  }
  Secret<kMostKey> proof;
  uint32_t proof_size = 0;
  constexpr StringView kProof = "SERVER_TO_CLIENT";
  if (!from_hex(answer.login_value("AUTH_SVR_RESPONSE"), proof.view(), &proof_size) || proof_size < 32 || !crypt(shared, proof.view().first(proof_size), true) ||
      !crypto::equal_constant_time(proof.bytes + 16, kProof.bytes().data(), 16)) [[unlikely]]
    return broken(DbStatus::AuthFailed, "the server did not show that it knows the password: it may not be the one it says it is");
  set_version(answer.login_value("AUTH_VERSION_NO"));
  return DbStatus::Ok;
}

void OracleConnection::set_version(StringView number) {
  uint64_t v = 0;
  if (!number.parse_uint(&v)) return;
  const uint64_t old[5] = {v >> 24 & 0xFF, v >> 20 & 0xF, v >> 12 & 0xF, v >> 8 & 0xF, v & 0xF}, current[5] = {v >> 24 & 0xFF, v >> 16 & 0xFF, v >> 12 & 0xF, v >> 4 & 0xFF, v & 0xF};
  const ArrayView<const uint64_t> parts(session_.field_version >= version::k18_1_1 ? current : old);
  session_.version.clear();
  for (uint64_t i = 0; i < parts.size(); ++i)
    if ((i && !session_.version.push_back('.')) || !session_.version.append_uint(parts[i])) [[unlikely]] return;
}

// How dates and numbers are written where the server makes text of them or reads them from it, and the output of PL/SQL. A session works without these as well.
void OracleConnection::prepare_session() {
  String kept(allocator_);   // (what the login said)
  const bool fits = kept.append(messages_.view());
  const auto set_up = [&](StringView sql) {
    Request request;
    request.sql = request.script = sql;
    request.quietly = true;
    uint64_t used = 0;
    return run_statement(request, nullptr, nullptr, &used) == DbStatus::Ok;
  };
  (void)set_up("ALTER SESSION SET NLS_DATE_FORMAT='YYYY-MM-DD HH24:MI:SS' NLS_TIMESTAMP_FORMAT='YYYY-MM-DD HH24:MI:SS.FF' NLS_TIMESTAMP_TZ_FORMAT='YYYY-MM-DD HH24:MI:SS.FF TZH:TZM' "
               "NLS_NUMERIC_CHARACTERS='.,'");
  if (open_) has_output_ = set_up("BEGIN DBMS_OUTPUT.ENABLE(NULL); END;");
  if (!open_) return;
  error_.clear();
  messages_.clear();
  if (!fits || !messages_.append(kept.view())) [[unlikely]] messages_.clear();
}

}  // namespace database::oracle
