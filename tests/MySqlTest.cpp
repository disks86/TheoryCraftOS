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

// Host-side tests for the MySQL / MariaDB driver, which talks to a pretend server written from the protocol documentation (FakeMySql.hpp): every way to log in
// (the proofs were computed with Python's hashlib and OpenSSL, not with the code under test), TLS after the greeting, text and prepared statements with every
// type of column, several answers to one command, packets of 16 MB and more, errors, cancelling over a second connection, limits, the catalog, and a
// conversation cut off at every byte and with every bit flipped.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <charconv>
#include <random>
#include "Database/DatabaseManager.hpp"
#include "Database/MySql/MySqlAuth.hpp"
#include "Database/MySql/MySqlDriver.hpp"
#include "Database/MySql/MySqlText.hpp"
#include "Database/MySql/MySqlValue.hpp"
#include "Stream/StreamBase.hpp"
#include "FakeMySql.hpp"

using namespace database;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static std::string str(StringView v) { return std::string(v.data() ? v.data() : "", v.size()); }
static ConstByteView bytes_of(const std::string& s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }
static StringView view_of(const std::string& s) { return StringView(s.data(), s.size()); }
static std::string hex(const uint8_t* p, size_t n) {
  std::string s;
  char two[3];
  for (size_t i = 0; i < n; ++i) snprintf(two, 3, "%02x", p[i]), s += two;
  return s;
}
static Bytes unhex(const std::string& h) {
  Bytes b;
  for (size_t i = 0; i + 1 < h.size(); i += 2) b += char(std::stoi(h.substr(i, 2), nullptr, 16));
  return b;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The transport: streams to the pretend server, whose "TLS" turns every byte over, so that what goes out in the clear does not get through.

struct PairStream final : stream::StreamBase {
  PairStream(std::shared_ptr<FakeSession> s, std::function<void()>* w) : session(s), on_wait(w) {}
  bool can_read() const override { return !closed_; }
  bool can_write() const override { return !closed_; }
  bool can_timeout() const override { return true; }
  stream::StreamStatus read(ByteView buffer, uint64_t* count) override {
    *count = 0;
    if (closed_) return stream::StreamStatus::Closed;
    if (position >= session->out.size()) {
      if (session->ended) return stream::StreamStatus::Ok;   // the end of the connection
      if (*on_wait) (*on_wait)();
      return stream::StreamStatus::TimedOut;
    }
    const size_t n = std::min<size_t>(buffer.size(), session->out.size() - position);
    for (size_t i = 0; i < n; ++i) buffer[i] = static_cast<uint8_t>(session->out[position + i] ^ (secure ? 0x5A : 0));
    position += n;
    *count = n;
    return stream::StreamStatus::Ok;
  }
  stream::StreamStatus write(ConstByteView data) override {
    if (closed_) return stream::StreamStatus::Closed;
    if (secure) {
      Bytes coded(reinterpret_cast<const char*>(data.data()), data.size());
      for (char& c : coded) c ^= 0x5A;
      session->feed(reinterpret_cast<const uint8_t*>(coded.data()), coded.size());
    } else {
      session->feed(data.data(), data.size());
    }
    return stream::StreamStatus::Ok;
  }
  stream::StreamStatus set_read_timeout(uint32_t) override { return stream::StreamStatus::Ok; }
  stream::StreamStatus set_write_timeout(uint32_t) override { return stream::StreamStatus::Ok; }
  std::shared_ptr<FakeSession> session;
  std::function<void()>* on_wait;
  size_t position = 0;
  bool secure = false;
};

struct FakeTransport final : IDatabaseTransport {
  FakeMySql* server = nullptr;
  allocators::IAllocator* allocator;
  DbStatus fail = DbStatus::Ok, tls_result = DbStatus::Ok;
  bool has_tls = false;
  int opened = 0, tls_started = 0;
  int fail_after = 1000;   // opens that work
  std::string host;
  uint16_t port = 0;
  bool probed = false;
  std::function<void()> on_wait;
  PairStream* last = nullptr;
  explicit FakeTransport(allocators::IAllocator& a, FakeMySql* s) : server(s), allocator(&a) {}
  DbStatus open(const Endpoint& e, const TlsProbe* probe, UniquePointer<stream::IStream>* out, bool* encrypted, DbError* error) override {
    host = str(e.host);
    port = e.port;
    probed = probe != nullptr;
    *encrypted = false;
    if (fail != DbStatus::Ok || opened >= fail_after) {
      if (error) error->set(DbStatus::ConnectFailed, "the transport failed");
      return DbStatus::ConnectFailed;
    }
    ++opened;
    UniquePointer<PairStream> s = UniquePointer<PairStream>::make(*allocator, server->connect(), &on_wait);
    last = s.get();
    *out = UniquePointer<stream::IStream>(util::move(s));
    return DbStatus::Ok;
  }
  DbStatus start_tls(const Endpoint&, TlsFraming framing, UniquePointer<stream::IStream>* stream, DbError* error) override {
    CHECK(framing == TlsFraming::None);
    PairStream& plain = static_cast<PairStream&>(**stream);
    if (tls_result != DbStatus::Ok) {
      plain.close();
      if (error) error->set(tls_result, "the certificate is not for this host");
      return tls_result;
    }
    CHECK(plain.session->wants_tls && plain.session->in.empty() && plain.position == plain.session->out.size());
    plain.session->wants_tls = false;
    plain.session->secure = true;
    UniquePointer<PairStream> s = UniquePointer<PairStream>::make(*allocator, plain.session, &on_wait);
    s->position = plain.position;
    s->secure = true;
    last = s.get();
    *stream = UniquePointer<stream::IStream>(util::move(s));
    ++tls_started;
    return DbStatus::Ok;
  }
  bool can_encrypt() const override { return has_tls; }
};

struct FixedRandom final : crypto::IRandom {
  bool fill(ByteView out) override {
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = static_cast<uint8_t>(0x30 + i);
    return true;
  }
};

// The password is "secret", the nonce "ABCDEFGHIJKLMNOPQRST" (bytes 1 to 32 for client_ed25519).
static const char* const kNativeProof = "28441590674285e7d03cae7af237504797f70e91";
static const char* const kSha2Proof = "d721e183c1f036a196c1389201b8d53f38064a16f1d0923683ab886763152d75";
static const char* const kEdKey = "648814444520e4f56043a2ec9215e63be7992d2d270bc6dee873e36164786096";   // ZIgUREUg5PVgQ6LskhXmO+eZLS0nC8be6HPjYWR4YJY in MariaDB's manual
static const char* const kEdProof = "60a0f4f8bcb6396043e44b2a25521af16f0815ff6369cc541c281e2c4455c8232b79b21ee5bb933507725db2f2919ea09e676f6abee19c5c7b98b40a627a9707";
static const char* const kEdEmptyProof = "6d063d5d3fa5175ed8544e6cc97a5498a007c19f4cefdd6d5a094650d02f3dda74bdc995a87e2a7b3aea5bf70f318142e84ffe8b2f5d8d24124ebd21107c9c0a";
static const char* const kEdLongProof = "af228f56627ad0d8b000edf281998144bbfbe4d96bbbd0bb91b633be868247c1b2b103ecc97dc92b7af07d68b7e803982d239553fe4a3daed380e89ed8913108";
// "secret" and a zero byte, xored with the nonce, for the key below with the OAEP seed 30 31 32 ... 43 (FixedRandom).
static const char* const kRsaProof = "3dfba5931db0cfff03fdc9449242e3f203e711f23e25bb17b017ad70cbfff9c975cc2feee628c4734166ca0dad53782fffdee30db560aadc1b45c3952088850d07851f6f6a99470d64402ae18575223d45365e3f71a1fc36f754957e5d1148e99a834fb61576e07ef2787033f72eebef659d55f3e948cee9fae8a7447da5e283";
static const char* const kPublicKey = "-----BEGIN PUBLIC KEY-----\nMIGfMA0GCSqGSIb3DQEBAQUAA4GNADCBiQKBgQDUvt1uvw4rVtEQkEI55nydLDkX\nHSUoZn8buGLUm7kp79QGNUfx7eRzngDTz91K63PmY9qoy/aUsWgO9MEw21vUXUix\nycZ+5b8jArJoCj73fCuxhzgvgGzXyB7BKC+FOLeRdeWXJ0U0I8voQwb/HVvMGaS9\nYHBfHSupWiw98yNv7wIDAQAB\n-----END PUBLIC KEY-----\n";

static Bytes nonce32() {
  Bytes n;
  for (int i = 1; i <= 32; ++i) n += char(i);
  return n;
}

static void prepare(FakeMySql& s) {
  s.proofs["mysql_native_password"] = unhex(kNativeProof);
  s.proofs["caching_sha2_password"] = unhex(kSha2Proof);
  s.proofs["client_ed25519"] = unhex(kEdProof);
  s.public_key = kPublicKey;
  s.encrypted_password = unhex(kRsaProof);
}

// A server, a transport, a driver and (after connect()) a connection.
struct Bench {
  TestAllocator& a;
  FakeMySql server;
  FakeTransport transport;
  FixedRandom random;
  mysql::MySqlDriver driver;
  DbError error;
  UniquePointer<IConnection> db;
  explicit Bench(TestAllocator& al) : a(al), transport(al, &server), driver(al, &random), error(al) { prepare(server); }
  DbStatus connect(const char* url = "mysql://app:secret@db.test/shop") {
    db.reset();
    ConnectionOptions o(a);
    CHECK(parse_database_url(url, &o));
    return driver.connect(o, transport, &db, &error);
  }
  FakeSession& session() { return *server.sessions.back(); }
  std::string said() { return str(error.message.view()); }
  std::string db_said() { return str(db->last_error().message.view()); }
  ~Bench() {
    for (const std::string& c : server.complaints) {
      printf("FAILED: the server complains: %s\n", c.c_str());
      ++g_failed;
    }
  }
};

// ------------------------------------------------------------------------------------------------------------------------------------------------------

static void test_proofs() {
  TestAllocator a;
  {
    const Bytes nonce = "ABCDEFGHIJKLMNOPQRST";
    uint8_t p20[20], p32[32], p64[64];
    mysql::native_password_proof("secret", bytes_of(nonce), p20);
    CHECK(hex(p20, 20) == kNativeProof);
    mysql::caching_sha2_proof("secret", bytes_of(nonce), p32);
    CHECK(hex(p32, 32) == kSha2Proof);
    mysql::ed25519_password_key("secret", p32);
    CHECK(hex(p32, 32) == kEdKey);
    mysql::ed25519_password_signature("secret", bytes_of(nonce32()), p64);
    CHECK(hex(p64, 64) == kEdProof);
    mysql::ed25519_password_signature("", bytes_of(nonce32()), p64);
    CHECK(hex(p64, 64) == kEdEmptyProof);
    mysql::ed25519_password_signature("a password that is a good deal longer than thirty-two bytes", bytes_of(nonce32()), p64);
    CHECK(hex(p64, 64) == kEdLongProof);
    // RFC 8032, test 1: with 32 bytes it is plain Ed25519.
    const Bytes seed = unhex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60");
    mysql::ed25519_password_key(view_of(seed), p32);
    CHECK(hex(p32, 32) == "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
    mysql::ed25519_password_signature(view_of(seed), ConstByteView(), p64);
    CHECK(hex(p64, 64) == "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");

    FixedRandom random;
    ByteBuffer out(a);
    CHECK(mysql::encrypt_password("secret", bytes_of(nonce), kPublicKey, random, &out) == DbStatus::Ok && hex(out.view().data(), out.size()) == kRsaProof);
    const std::string eighty_six(86, 'x');   // one more than a 1024 bit key takes, with the zero byte
    CHECK(mysql::encrypt_password(view_of(eighty_six), bytes_of(nonce), kPublicKey, random, &out) == DbStatus::InvalidArgument);
    CHECK(mysql::encrypt_password(view_of(eighty_six).first(85), bytes_of(nonce), kPublicKey, random, &out) == DbStatus::Ok);
    // Keys that are cut off or damaged: refused or used, never more than that.
    const std::string pem = kPublicKey;
    for (size_t n = 0; n < pem.size() - 2; ++n) CHECK(mysql::encrypt_password("secret", bytes_of(nonce), view_of(pem).first(n), random, &out) == DbStatus::Protocol);
    for (size_t i = 0; i < pem.size(); ++i) {
      std::string bad = pem;
      bad[i] ^= 1;
      (void)mysql::encrypt_password("secret", bytes_of(nonce), view_of(bad), random, &out);
    }
  }
  CHECK(a.live == 0);
}

static void test_logins() {
  TestAllocator a;
  {
    // MySQL 8: caching_sha2_password, and the server remembers the password.
    Bench b(a);
    CHECK(b.connect("mysql://app:secret@db.test:3307/shop?application_name=billing") == DbStatus::Ok && b.db && b.db->is_open());
    FakeSession& s = b.session();
    CHECK(b.transport.host == "db.test" && b.transport.port == 3307 && !b.transport.probed);
    CHECK(s.user == "app" && s.database == "shop" && s.plugin == "caching_sha2_password" && s.attributes["program_name"] == "billing" && s.attributes["_client_name"] == "TheoryCraftOS");
    CHECK(s.client_charset == 255 && (s.capabilities & FakeMySql::kDeprecateEof) && !(s.capabilities & 0x80));
    CHECK(str(b.db->server_version()) == "8.0.36" && !b.db->encrypted() && str(b.db->driver_name()) == "mysql" && b.db->dialect() == SqlDialect::MySql && b.db->can_cancel());
    b.db->close();
    CHECK(!b.db->is_open() && b.server.quits == 1);
    b.db->close();
    CHECK(b.server.quits == 1 && b.db->execute("SELECT 1") == DbStatus::Closed && b.db->ping() == DbStatus::Closed);

    // It does not remember it, and there is no TLS: the password goes out encrypted with the server's key.
    b.server.cached = false;
    CHECK(b.connect() == DbStatus::Ok && b.session().clear_password_seen.empty() && b.transport.port == 3306);
    b.driver.set_random(nullptr);
    CHECK(b.connect() == DbStatus::NotSupported && !b.db && b.error.status == DbStatus::NotSupported);
    b.driver.set_random(&b.random);
    b.server.public_key = "no key";
    CHECK(b.connect() == DbStatus::Protocol);
    b.server.public_key = kPublicKey;
    // With TLS it goes as it is.
    b.server.capabilities |= FakeMySql::kSsl;
    b.transport.has_tls = true;
    CHECK(b.connect() == DbStatus::Ok && b.db->encrypted() && b.session().clear_password_seen == z("secret") && b.session().secure && b.session().user == "app");

    // sha256_password, the same two ways.
    b.server.greeting_plugin = "sha256_password";
    CHECK(b.connect() == DbStatus::Ok && b.session().clear_password_seen == z("secret") && b.session().secure);
    CHECK(b.connect("mysql://app:secret@h/shop?sslmode=disable") == DbStatus::Ok && b.session().clear_password_seen.empty() && !b.session().secure);
  }
  {
    // The server asks for another method than it announced.
    Bench b(a);
    for (const char* method : {"mysql_native_password", "client_ed25519", "caching_sha2_password", "sha256_password"}) {
      b.server.switch_to = method;
      b.server.switch_nonce = !strcmp(method, "client_ed25519") ? nonce32() : Bytes("ABCDEFGHIJKLMNOPQRST");
      CHECK(b.connect() == DbStatus::Ok);
      b.server.greeting_plugin = "mysql_native_password";
      CHECK(b.connect() == DbStatus::Ok && b.session().plugin == "mysql_native_password");
      CHECK(b.connect("mysql://app:wrong@h/") == DbStatus::AuthFailed && !b.db && b.error.status == DbStatus::AuthFailed && b.error.sqlstate.view().equals("28000"));
      CHECK(b.said().find("Access denied") == 0 && str(b.error.detail.view()) == "error 1045");
      b.server.greeting_plugin = "something_new";
      CHECK(b.connect() == DbStatus::Ok);
      b.server.greeting_plugin = "caching_sha2_password";
    }
    // The password in the clear: only inside TLS.
    b.server.switch_to = "mysql_clear_password";
    CHECK(b.connect() == DbStatus::AuthFailed && b.session().clear_password_seen.empty() && b.said().find("not sent") != std::string::npos);
    b.server.capabilities |= FakeMySql::kSsl;
    b.transport.has_tls = true;
    CHECK(b.connect() == DbStatus::Ok && b.session().clear_password_seen == z("secret"));
    b.server.switch_to = "authentication_ldap_sasl_client";
    CHECK(b.connect() == DbStatus::NotSupported && b.said().find("authentication_ldap_sasl_client") != std::string::npos);
    b.server.switch_to = "old";
    CHECK(b.connect() == DbStatus::NotSupported);
    b.server.switch_to = "mysql_native_password";
    b.server.switch_nonce = "short";
    CHECK(b.connect() == DbStatus::Protocol);
  }
  {
    // No password.
    Bench b(a);
    b.server.password = "";
    b.server.proofs["mysql_native_password"] = "";
    b.server.proofs["caching_sha2_password"] = Bytes(1, '\0');
    b.server.proofs["client_ed25519"] = unhex(kEdEmptyProof);
    CHECK(b.connect("mysql://root@h") == DbStatus::Ok && b.session().user == "root" && !(b.session().capabilities & FakeMySql::kConnectWithDb));
    for (const char* method : {"mysql_native_password", "client_ed25519", "caching_sha2_password", "sha256_password"}) {
      b.server.switch_to = method;
      b.server.switch_nonce = !strcmp(method, "client_ed25519") ? nonce32() : Bytes("ABCDEFGHIJKLMNOPQRST");
      CHECK(b.connect("mysql://root@h") == DbStatus::Ok);
    }
  }
  {
    // MariaDB, and servers that can do less.
    Bench b(a);
    b.server.version = "5.5.5-10.11.6-MariaDB-log";
    b.server.capabilities &= ~1u;
    b.server.charset = 45;
    b.server.greeting_plugin = "mysql_native_password";
    CHECK(b.connect("mariadb://app:secret@h/shop") == DbStatus::Ok && str(b.db->server_version()) == "10.11.6-MariaDB-log" && b.session().client_charset == 45);
    b.server.capabilities = 0x0000F7FF;   // no plugins, no attributes, old EOF packets
    b.server.version = "5.5.62";
    CHECK(b.connect() == DbStatus::Ok && b.db->execute("SELECT 1") == DbStatus::Ok && str(b.db->server_version()) == "5.5.62");
    b.server.capabilities &= ~FakeMySql::kConnectWithDb;
    b.session().database.clear();
    CHECK(b.connect() == DbStatus::Ok && b.session().database == "shop");
    b.server.capabilities &= ~FakeMySql::kSecure;
    CHECK(b.connect() == DbStatus::NotSupported);
  }
  {
    // Refusals.
    Bench b(a);
    b.server.login_error = 1049;
    b.server.login_sqlstate = "42000";
    CHECK(b.connect() == DbStatus::Server && b.error.sqlstate.view().equals("42000"));
    b.server.login_error = 1862;   // the password has expired
    b.server.login_sqlstate = "HY000";
    CHECK(b.connect() == DbStatus::AuthFailed);
    b.server.greeting_error = 1040;
    CHECK(b.connect() == DbStatus::Server && b.said() == "Too many connections" && b.error.sqlstate.empty());
    b.server.greeting_error = 0;
    b.server.silent = true;
    CHECK(b.connect() == DbStatus::Timeout);
    b.transport.fail = DbStatus::ConnectFailed;
    CHECK(b.connect() == DbStatus::ConnectFailed && b.said() == "the transport failed");
    CHECK(b.connect("mysql://h/db") == DbStatus::InvalidArgument && b.said().find("user") != std::string::npos);
    CHECK(b.connect("mysql://u%00x@h/db") == DbStatus::InvalidArgument);
  }
  {
    // The driver in the manager.
    Bench b(a);
    DatabaseManager databases(a, &b.transport);
    CHECK(databases.add_driver(&b.driver) && databases.find_driver("mariadb") == &b.driver && databases.find_driver("mysql") == &b.driver && b.driver.default_port() == 3306);
    CHECK(str(b.driver.display_name()) == "MySQL / MariaDB" && str(b.driver.login_fields().usual_user) == "root" && b.driver.login_fields().user_required);
    CHECK(databases.connect("mariadb://app:secret@db.test/shop", &b.db, &b.error) == DbStatus::Ok);
    b.db.reset();
  }
  CHECK(a.live == 0);
}

static void test_tls() {
  TestAllocator a;
  {
    Bench b(a);
    // The server has none.
    b.transport.has_tls = true;
    CHECK(b.connect("mysql://app:secret@h/shop?sslmode=prefer") == DbStatus::Ok && !b.db->encrypted() && b.transport.tls_started == 0);
    CHECK(b.connect("mysql://app:secret@h/shop?sslmode=require") == DbStatus::TlsFailed && b.session().user.empty());
    CHECK(b.connect("mysql://app:secret@h/shop?sslmode=no-verify") == DbStatus::TlsFailed && b.session().user.empty());
    // Both have.
    b.server.capabilities |= FakeMySql::kSsl;
    for (const char* mode : {"prefer", "require", "no-verify"}) {
      CHECK(b.connect((std::string("mysql://app:secret@h/shop?sslmode=") + mode).c_str()) == DbStatus::Ok && b.db->encrypted() && b.session().secure);
      CHECK(b.db->execute("SELECT 1") == DbStatus::Ok);
    }
    CHECK(b.connect("mysql://app:secret@h/shop?sslmode=disable") == DbStatus::Ok && !b.db->encrypted());
    // A handshake that fails is the end, also when TLS was only preferred.
    b.transport.tls_result = DbStatus::TlsFailed;
    CHECK(b.connect() == DbStatus::TlsFailed && b.said() == "the certificate is not for this host" && b.session().user.empty());
    // This system has none.
    b.transport.tls_result = DbStatus::Ok;
    b.transport.has_tls = false;
    CHECK(b.connect() == DbStatus::Ok && !b.db->encrypted());
    CHECK(b.connect("mysql://app:secret@h/shop?sslmode=require") == DbStatus::TlsFailed && b.session().user.empty());
  }
  CHECK(a.live == 0);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Values

static std::string real_text(TestAllocator& a, double v, bool single = false) {
  String s(a);
  CHECK(mysql::append_real(&s, v, single));
  return str(s.view());
}
static std::string fixed_text(TestAllocator& a, double v, uint32_t decimals) {
  String s(a);
  CHECK(mysql::append_fixed(&s, v, decimals));
  return str(s.view());
}

static void test_numbers() {
  TestAllocator a;
  {
    CHECK(real_text(a, 0) == "0" && real_text(a, -0.0) == "-0" && real_text(a, 1) == "1" && real_text(a, -1.5) == "-1.5" && real_text(a, 0.1) == "0.1" && real_text(a, 100) == "100");
    CHECK(real_text(a, 1e14) == "100000000000000" && real_text(a, 1e15) == "1e15" && real_text(a, 123456789012345.0) == "123456789012345" && real_text(a, 1.5e20) == "1.5e20");
    CHECK(real_text(a, 0.00001) == "0.00001" && real_text(a, 1e-20) == "1e-20" && real_text(a, 1.7976931348623157e308) == "1.7976931348623157e308" && real_text(a, 5e-324) == "5e-324");
    CHECK(real_text(a, 2.2250738585072014e-308) == "2.2250738585072014e-308" && real_text(a, 0.30000000000000004) == "0.30000000000000004" && real_text(a, 9007199254740993.0) == "9.007199254740992e15");
    CHECK(real_text(a, 0.1f, true) == "0.1" && real_text(a, 16777216.0f, true) == "16777200" && real_text(a, 3.14159274f, true) == "3.14159" && real_text(a, 3.40282347e38f, true) == "3.40282e38");
    CHECK(fixed_text(a, 1.5, 2) == "1.50" && fixed_text(a, -0.125, 2) == "-0.12" && fixed_text(a, 0, 3) == "0.000" && fixed_text(a, 999.999, 2) == "1000.00" && fixed_text(a, 0.004, 2) == "0.00");
    CHECK(fixed_text(a, 0.006, 2) == "0.01" && fixed_text(a, 0.5, 0) == "0" && fixed_text(a, 1.5, 0) == "2" && fixed_text(a, 0.7, 0) == "1" && fixed_text(a, 1e22, 1) == "10000000000000000000000.0");

    // Random doubles: the same digits as the C++ library's shortest form, and for a fixed number of places the same as printf's.
    std::mt19937_64 random(7);
    for (int i = 0; i < 20000; ++i) {
      uint64_t bits = random();
      if (i % 4 == 0) bits &= 0x800FFFFFFFFFFFFFull | (uint64_t(random() % 3) << 52);   // denormals and their neighbours
      if (i % 4 == 1) bits &= ~0xFFFFFFFFFFFFFull;                                       // powers of two
      double v;
      memcpy(&v, &bits, 8);
      if (v - v != 0 || v == 0) continue;
      const std::string mine = real_text(a, v);
      char text[64];
      const std::string shortest(text, std::to_chars(text, text + sizeof text, v, std::chars_format::scientific).ptr);
      auto digits = [](const std::string& t) {
        std::string d;
        for (const char c : t.substr(0, t.find('e'))) if (c >= '0' && c <= '9') d += c;
        d.erase(0, d.find_first_not_of('0'));
        d.erase(d.find_last_not_of('0') + 1);
        return d;
      };
      if (strtod(mine.c_str(), nullptr) != v || digits(mine).size() != digits(shortest).size() || (i % 4 != 1 && digits(mine) != digits(shortest))) {
        printf("FAILED: %s instead of %s\n", mine.c_str(), shortest.c_str());
        ++g_failed;
      }
      const double m = double(int64_t(random() >> 24)) / double(1 << (random() % 20));
      const uint32_t places = random() % 5;
      snprintf(text, sizeof text, "%.*f", int(places), m);
      if (m < 1e11 && fixed_text(a, m, places) != text) {
        printf("FAILED: %s instead of %s\n", fixed_text(a, m, places).c_str(), text);
        ++g_failed;
      }
      const float f = float(m) * 1e-5f;
      snprintf(text, sizeof text, "%.5e", double(f));
      CHECK(digits(real_text(a, double(f), true)) == digits(text));
    }
  }
  CHECK(a.live == 0);
}

static void test_text() {
  TestAllocator a;
  {
    String out(a);
    uint32_t n = 0;
    auto check = [&](const char* sql, uint32_t count, const char* expected, bool escapes = true) {
      if (mysql::translate_markers(sql, escapes, &out, &n) && n == count && out.view().equals(expected ? expected : sql)) return;
      printf("FAILED: %s gives %u and %s\n", sql, n, out.c_str());
      ++g_failed;
    };
    check("SELECT ? + ?", 2, nullptr);
    check("SELECT '?', \"?\", `a?b`, ?", 1, nullptr);
    check("SELECT 'it\\'s ?', ?", 1, nullptr);
    check("SELECT 'it\\', ?", 1, nullptr, false);
    check("SELECT 'it''s ?', `a``?`, ?", 1, nullptr);
    check("SELECT `a\\`, ?", 1, nullptr);
    check("SELECT 1 -- really?\n, ? # and this?\n, 2 /* ? /* ? */ , ?", 2, nullptr);
    check("SELECT 5--?", 1, nullptr);
    check("SELECT a ?? b, ?", 1, "SELECT a ? b, ?");
    check("??", 0, "?");
    check("CREATE FUNCTION f() RETURNS INT LANGUAGE JAVASCRIPT AS $js$ return a ? 1 : 2 $js$", 0, nullptr);
    check("SELECT a$b$c, ? , d$b$e", 1, nullptr);
    check("SELECT 'open ?", 0, nullptr);
    check("SELECT 'open\\", 0, nullptr);
    check("/* open ?", 0, nullptr);
    check("", 0, nullptr);
    CHECK(mysql::first_word("  -- hi\n /* there */ (select 1)", &out) && out.view().equals("SELECT") && mysql::first_word("", &out) && out.empty() && mysql::first_word("--", &out) && out.empty());
  }
  CHECK(a.live == 0);
}

static Bytes f64(double v) { return Bytes(reinterpret_cast<const char*>(&v), 8); }
static Bytes f32(float v) { return Bytes(reinterpret_cast<const char*>(&v), 4); }

struct TypeCase {
  FakeColumn column;
  DbType type;
  const char* expected;
  FakeCell cell;
};

static std::vector<TypeCase> type_cases() {
  const int kUnsigned = 32, kZerofill = 64 | 32, kBin = 63;
  return {
      {{"tiny", 1, kBin, 4, 0}, DbType::Integer, "-5", {"-5", le(uint64_t(-5), 1)}},
      {{"tiny1", 1, kBin, 1, 0}, DbType::Integer, "2", {"2", le(2, 1)}},
      {{"utiny", 1, kBin, 3, kUnsigned}, DbType::Integer, "250", {"250", le(250, 1)}},
      {{"small", 2, kBin, 6, 0}, DbType::Integer, "-30000", {"-30000", le(uint64_t(-30000), 2)}},
      {{"usmall", 2, kBin, 5, kUnsigned}, DbType::Integer, "65535", {"65535", le(65535, 2)}},
      {{"medium", 9, kBin, 9, 0}, DbType::Integer, "-8388608", {"-8388608", le(uint64_t(-8388608), 4)}},
      {{"int", 3, kBin, 11, 0}, DbType::Integer, "-2147483648", {"-2147483648", le(uint64_t(-2147483648ll), 4)}},
      {{"uint", 3, kBin, 10, kUnsigned}, DbType::Integer, "4294967295", {"4294967295", le(4294967295u, 4)}},
      {{"zint", 3, kBin, 6, kZerofill}, DbType::Integer, "000042", {"000042", le(42, 4)}},
      {{"big", 8, kBin, 20, 0}, DbType::Integer, "-9223372036854775808", {"-9223372036854775808", le(1ull << 63, 8)}},
      {{"ubig", 8, kBin, 20, kUnsigned}, DbType::Integer, "18446744073709551615", {"18446744073709551615", le(~0ull, 8)}},
      {{"year", 13, kBin, 4, kZerofill}, DbType::Integer, "2026", {"2026", le(2026, 2)}},
      {{"year0", 13, kBin, 4, kZerofill}, DbType::Integer, "0000", {"0000", le(0, 2)}},
      {{"float", 4, kBin, 12, 0, 31}, DbType::Real, "3.14159", {"3.14159", f32(3.14159274f)}},
      {{"float2", 4, kBin, 7, 0, 2}, DbType::Real, "2.50", {"2.50", f32(2.5f)}},
      {{"double", 5, kBin, 22, 0, 31}, DbType::Real, "-1.25e-20", {"-1.25e-20", f64(-1.25e-20)}},
      {{"double2", 5, kBin, 10, 0, 3}, DbType::Real, "0.100", {"0.100", f64(0.1)}},
      {{"zdouble", 5, kBin, 8, kZerofill, 2}, DbType::Real, "00001.50", {"00001.50", f64(1.5)}},
      {{"decimal", 246, kBin, 12, 0, 2}, DbType::Decimal, "-1234567.89", {"-1234567.89"}},
      {{"date", 10, kBin, 10, 128}, DbType::Date, "2026-02-03", {"2026-02-03", "\x04" + le(2026, 2) + "\x02\x03"}},
      {{"date0", 10, kBin, 10, 128}, DbType::Date, "0000-00-00", {"0000-00-00", Bytes(1, '\0')}},
      {{"datetime", 12, kBin, 19, 128}, DbType::Timestamp, "2026-02-03 04:05:06", {"2026-02-03 04:05:06", "\x07" + le(2026, 2) + "\x02\x03\x04\x05\x06"}},
      {{"datetime0", 12, kBin, 19, 128}, DbType::Timestamp, "2026-02-03 00:00:00", {"2026-02-03 00:00:00", "\x04" + le(2026, 2) + "\x02\x03"}},
      {{"datetime6", 12, kBin, 26, 128, 6}, DbType::Timestamp, "2026-02-03 04:05:06.000789", {"2026-02-03 04:05:06.000789", "\x0B" + le(2026, 2) + "\x02\x03\x04\x05\x06" + le(789, 4)}},
      {{"timestamp3", 7, kBin, 23, 128, 3}, DbType::Timestamp, "2026-12-31 23:59:59.120", {"2026-12-31 23:59:59.120", "\x0B" + le(2026, 2) + "\x0C\x1F\x17\x3B\x3B" + le(120000, 4)}},
      {{"timestamp30", 7, kBin, 23, 128, 3}, DbType::Timestamp, "0000-00-00 00:00:00.000", {"0000-00-00 00:00:00.000", Bytes(1, '\0')}},
      {{"time", 11, kBin, 10, 128}, DbType::Time, "-838:59:59", {"-838:59:59", "\x08\x01" + le(34, 4) + "\x16\x3B\x3B"}},
      {{"time0", 11, kBin, 10, 128}, DbType::Time, "00:00:00", {"00:00:00", Bytes(1, '\0')}},
      {{"time2", 11, kBin, 13, 128, 2}, DbType::Time, "01:02:03.45", {"01:02:03.45", "\x0C" + Bytes(1, '\0') + le(0, 4) + "\x01\x02\x03" + le(450000, 4)}},
      {{"char", 254, 45, 40, 0}, DbType::Text, "gr\xC3\xBC\xC3\x9F", {"gr\xC3\xBC\xC3\x9F"}},
      {{"varchar", 253, 255, 40, 0}, DbType::Text, "", {""}},
      {{"text", 252, 45, 65535, 16}, DbType::Text, "a\\x00", {"a\\x00"}},
      {{"enum", 254, 45, 10, 256}, DbType::Text, "red", {"red"}},
      {{"set", 248, 45, 10, 2048}, DbType::Text, "a,b", {"a,b"}},
      {{"json", 245, kBin, 0xFFFFFFFF, 144}, DbType::Json, "{\"a\": 1}", {"{\"a\": 1}"}},
      {{"binary", 254, kBin, 3, 128}, DbType::Bytes, "\\x0001ff", {Bytes("\x00\x01\xFF", 3)}},
      {{"varbinary", 253, kBin, 3, 128}, DbType::Bytes, "\\x", {""}},
      {{"blob", 252, kBin, 65535, 144}, DbType::Bytes, "\\x5c78", {"\\x"}},
      {{"geometry", 255, kBin, 0xFFFFFFFF, 144}, DbType::Bytes, "\\x00000000", {Bytes(4, '\0')}},
      {{"vector", 242, kBin, 8, 128}, DbType::Bytes, "\\x0000803f", {f32(1.0f)}},
      {{"bit1", 16, kBin, 1, 32}, DbType::Boolean, "1", {"\x01"}},
      {{"bit10", 16, kBin, 10, 32}, DbType::Integer, "515", {"\x02\x03"}},
      {{"bit64", 16, kBin, 64, 32}, DbType::Integer, "18446744073709551615", {Bytes(8, '\xFF')}},
      {{"null", 6, kBin, 0, 128}, DbType::Unknown, nullptr, {}},
      {{"null2", 3, kBin, 11, 0}, DbType::Integer, nullptr, {}},
  };
}

static FakeResult types_result() {
  FakeResult r;
  r.rows.resize(1);
  for (const TypeCase& t : type_cases()) {
    r.columns.push_back(t.column);
    r.rows[0].push_back(t.cell);
  }
  r.rows.push_back(std::vector<FakeCell>(r.columns.size()));   // and a row of nothing but NULL
  return r;
}

static void check_types(const IResultSet& rows) {
  const std::vector<TypeCase> cases = type_cases();
  CHECK(rows.column_count() == cases.size() && rows.row_count() == 2);
  for (uint32_t i = 0; i < cases.size(); ++i) {
    const TypeCase& t = cases[i];
    const bool ok = str(rows.column_name(i)) == t.column.name && rows.column_type(i) == t.type && rows.is_null(0, i) == !t.expected && (!t.expected || str(rows.text(0, i)) == t.expected) && rows.is_null(1, i);
    if (ok) continue;
    printf("FAILED: column %s is %s %s\n", t.column.name.c_str(), db_type_name(rows.column_type(i)), str(rows.text(0, i)).c_str());
    ++g_failed;
  }
}

static void test_statements() {
  TestAllocator a;
  for (const bool old_eof : {false, true}) {
    Bench b(a);
    if (old_eof) b.server.capabilities &= ~FakeMySql::kDeprecateEof;
    CHECK(b.connect() == DbStatus::Ok);
    UniquePointer<IResultSet> rows;
    int64_t i = 0;
    CHECK(b.db->execute("SELECT 1", &rows) == DbStatus::Ok && rows->row_count() == 1 && rows->get_int(0, 0, &i) && i == 1 && str(rows->command()) == "SELECT 1" && rows->rows_affected() == 1);

    // Every type, as text and as parameters make it come (binary).
    b.server.answers["SELECT types"] = {types_result()};
    b.server.answers["SELECT types WHERE ?"] = {types_result()};
    CHECK(b.db->execute("SELECT types", &rows) == DbStatus::Ok && rows);
    check_types(*rows);
    ByteBuffer raw(a);
    CHECK(rows->get_bytes(0, static_cast<uint32_t>(rows->find_column("binary")), &raw) && hex(raw.view().data(), raw.size()) == "0001ff");
    CHECK(rows->get_bytes(0, static_cast<uint32_t>(rows->find_column("blob")), &raw) && StringView(raw.view()).equals("\\x"));
    bool bit = false;
    CHECK(rows->get_bool(0, static_cast<uint32_t>(rows->find_column("bit1")), &bit) && bit);
    const DbParam one[] = {DbParam::from_int(1)};
    CHECK(b.db->execute("SELECT types WHERE ?", one, &rows) == DbStatus::Ok && rows);
    check_types(*rows);
    CHECK(b.server.prepared_statements == 1 && b.server.closed_statements == 1);

    // The NULL bits of a binary row, for every number of columns around a byte.
    for (int columns = 1; columns <= 20; ++columns) {
      FakeResult r;
      r.rows.resize(1);
      for (int c = 0; c < columns; ++c) {
        r.columns.push_back({"c", 253});
        r.rows[0].push_back(c % 3 == 1 ? FakeCell() : FakeCell(std::to_string(c)));
      }
      b.server.answers["SELECT types WHERE ?"] = {r};
      CHECK(b.db->execute("SELECT types WHERE ?", one, &rows) == DbStatus::Ok && rows->column_count() == uint32_t(columns));
      for (int c = 0; c < columns; ++c) CHECK(rows->is_null(0, uint32_t(c)) == (c % 3 == 1) && (c % 3 == 1 || str(rows->text(0, uint32_t(c))) == std::to_string(c)));
    }

    // Parameters of every kind, also more than eight (two bytes of NULL bits).
    const uint8_t blob[] = {0, 1, 255};
    b.server.answers["INSERT INTO t VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, '?')"] = {ok(1)};
    const DbParam all[] = {DbParam::null(), DbParam::from_bool(true), DbParam::from_int(-42), DbParam::from_real(1.5), DbParam::from_text("it's; DROP ?"), DbParam::from_bytes(ConstByteView(blob, 3)),
                           DbParam::from_text(""), DbParam::from_bool(false), DbParam::null()};
    CHECK(b.db->execute("INSERT INTO t VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, '?')", all, &rows) == DbStatus::Ok && rows->rows_affected() == 1 && rows->column_count() == 0 && str(rows->command()) == "INSERT 1");
    CHECK(b.server.last_params == std::vector<std::string>{"null", "tiny 1", "int -42", "double 1.500000", "text it's; DROP ?", "blob " + Bytes("\x00\x01\xFF", 3), "text ", "tiny 0", "null"});
    CHECK(b.db->execute("SELECT ?", ArrayView<const DbParam>(), &rows) == DbStatus::InvalidArgument && !rows && b.db->is_open());
    CHECK(b.db->execute("SELECT 1", one, &rows) == DbStatus::InvalidArgument);
    const DbParam nan[] = {DbParam::from_real(__builtin_nan(""))};
    CHECK(b.db->execute("SELECT types WHERE ?", nan, &rows) == DbStatus::InvalidArgument);
    // Errors, in both protocols; the connection goes on.
    CHECK(b.db->execute("SELEC 1", &rows) == DbStatus::Server && !rows && b.db->last_error().sqlstate.view().equals("42000") && b.db_said().find("SQL syntax") != std::string::npos);
    CHECK(str(b.db->last_error().detail.view()) == "error 1064" && b.db->is_open());
    CHECK(b.db->execute("SELEC ?", one, &rows) == DbStatus::Server && b.db->is_open());
    b.server.answers["DELETE FROM t WHERE a = ?"] = {error(1451, "23000", "Cannot delete or update a parent row")};
    const int closed = b.server.closed_statements;
    CHECK(b.db->execute("DELETE FROM t WHERE a = ?", one, &rows) == DbStatus::Server && b.db->last_error().sqlstate.view().equals("23000") && b.server.closed_statements == closed + 1);

    // Several statements at once.
    b.server.answers["INSERT INTO t VALUES (1); SELECT 1; SELECT 2"] = {ok(3, "Records: 3  Duplicates: 0  Warnings: 0"), table({"a"}, {{"1"}}), table({"b"}, {{"2"}, {"3"}})};
    CHECK(b.db->execute("INSERT INTO t VALUES (1); SELECT 1; SELECT 2", &rows) == DbStatus::Ok && str(rows->column_name(0)) == "b" && rows->row_count() == 2);
    CHECK(str(b.db->messages()) == "Records: 3  Duplicates: 0  Warnings: 0");
    DbResultList all_rows(a);
    CHECK(b.db->execute_all("INSERT INTO t VALUES (1); SELECT 1; SELECT 2", &all_rows) == DbStatus::Ok && all_rows.count() == 3);
    CHECK(str(all_rows[0]->command()) == "INSERT 3" && str(all_rows[1]->text(0, 0)) == "1" && str(all_rows[2]->command()) == "SELECT 2");
    b.server.answers["SELECT 1; SELEC; SELECT 2"] = {table({"a"}, {{"1"}}), error(1064, "42000", "bad")};
    all_rows.clear();
    CHECK(b.db->execute_all("SELECT 1; SELEC; SELECT 2", &all_rows) == DbStatus::Server && all_rows.count() == 1 && b.db->is_open());
    // Nothing but a comment at the end, or at all, is not an error; a hole in the middle is.
    b.server.answers["SELECT 1; -- done"] = {table({"a"}, {{"1"}}), error(1065, "42000", "Query was empty")};
    all_rows.clear();
    CHECK(b.db->execute_all("SELECT 1; -- done", &all_rows) == DbStatus::Ok && all_rows.count() == 1);
    b.server.answers[""] = {error(1065, "42000", "Query was empty")};
    CHECK(b.db->execute("", &rows) == DbStatus::Ok && rows && rows->column_count() == 0);
    b.server.answers["SELECT 1; ; SELECT 2"] = {table({"a"}, {{"1"}}), error(1065, "42000", "Query was empty")};
    CHECK(b.db->execute("SELECT 1; ; SELECT 2", &rows) == DbStatus::Server);

    // A procedure: its rows, then its own answer.
    b.server.answers["CALL p(); DELETE FROM t"] = {table({"a"}, {{"1"}}), table({"b"}, {{"2"}}), ok(), ok(7)};
    b.server.answers["CALL p()"] = {table({"a"}, {{"1"}}), table({"b"}, {{"2"}}), ok()};
    b.server.answers["CALL p(?)"] = {table({"a"}, {{"1"}}), ok()};
    CHECK(b.db->execute("CALL p()", &rows) == DbStatus::Ok && rows->column_count() == 1 && str(rows->text(0, 0)) == "2");
    CHECK(b.db->execute("CALL p(?)", one, &rows) == DbStatus::Ok && rows->column_count() == 1 && str(rows->text(0, 0)) == "1");
    CHECK(b.db->execute("CALL p(); DELETE FROM t", &rows) == DbStatus::Ok && rows->rows_affected() == 7 && str(rows->command()) == "DELETE 7");
    all_rows.clear();
    CHECK(b.db->execute_all("CALL p(); DELETE FROM t", &all_rows) == DbStatus::Ok && all_rows.count() == 4 && str(all_rows[2]->command()) == "CALL");

    // Warnings.
    b.server.answers["UPDATE t SET a = 'long'"] = {ok(1, "Rows matched: 1  Changed: 1  Warnings: 1", 1)};
    b.server.answers["SHOW WARNINGS"] = {table({"Level", "Code", "Message"}, {{"Warning", "1265", "Data truncated for column 'a' at row 1"}})};
    CHECK(b.db->execute("UPDATE t SET a = 'long'", &rows) == DbStatus::Ok && str(rows->command()) == "UPDATE 1");
    CHECK(str(b.db->messages()) == "Rows matched: 1  Changed: 1  Warnings: 1\nWarning 1265: Data truncated for column 'a' at row 1" && b.db->last_error().status == DbStatus::Ok);
    CHECK(b.db->execute("SELECT 1", &rows) == DbStatus::Ok && b.db->messages().empty());

    // A server that asks for a file gets none.
    FakeResult wants = ok();
    wants.local_infile = "/etc/passwd";
    b.server.answers["LOAD DATA LOCAL INFILE 'x' INTO TABLE t"] = {wants};
    CHECK(b.db->execute("LOAD DATA LOCAL INFILE 'x' INTO TABLE t", &rows) == DbStatus::NotSupported && !rows && b.db->is_open() && b.db->execute("SELECT 1") == DbStatus::Ok);

    // Transactions: the server says whether there is one.
    CHECK(!b.db->in_transaction() && b.db->begin() == DbStatus::Ok && b.db->in_transaction() && b.db->commit() == DbStatus::Ok && !b.db->in_transaction());
    CHECK(b.db->begin() == DbStatus::Ok && b.db->execute("SELEC") == DbStatus::Server && b.db->in_transaction() && b.db->rollback() == DbStatus::Ok && !b.db->in_transaction());
    b.server.answers["UPDATE locked"] = {error(1213, "40001", "Deadlock found when trying to get lock; try restarting transaction")};
    CHECK(b.db->begin() == DbStatus::Ok && b.db->execute("UPDATE locked") == DbStatus::Server && !b.db->in_transaction() && b.db_said().find("Deadlock") == 0);

    CHECK(b.db->ping() == DbStatus::Ok && b.db->use_database("other") == DbStatus::Ok && b.session().database == "other");
    CHECK(b.db->use_database("nowhere") == DbStatus::Server && b.db->last_error().sqlstate.view().equals("42000") && b.db->is_open());

    // Backslashes mean nothing when the server says so.
    b.session().status |= 0x200;
    b.server.answers["SELECT '\\', ?"] = {table({"a"}, {{"1"}})};
    CHECK(b.db->ping() == DbStatus::Ok && b.db->execute("SELECT '\\', ?", one, &rows) == DbStatus::Ok);
  }
  CHECK(a.live == 0);
}

static void test_big_packets() {
  TestAllocator a;
  for (const bool old_eof : {false, true}) {
    Bench b(a);
    if (old_eof) b.server.capabilities &= ~FakeMySql::kDeprecateEof;
    CHECK(b.connect("mysql://app:secret@h/shop?max_result_bytes=100000000") == DbStatus::Ok);
    std::string echoed;
    b.server.answer_hook = [&](const std::string& sql, const std::vector<std::string>& params, std::vector<FakeResult>* out) {
      if (sql != "SELECT ?") return false;
      *out = {table({"v"}, {{params.empty() ? FakeCell("") : FakeCell(params[0].substr(5))}})};
      return true;
    };
    UniquePointer<IResultSet> rows;
    // Payloads of exactly 16 MB - 1 bytes (which an empty packet must follow), one less and one more, and one of two full pieces.
    const size_t query = 0xFFFFFF - 1;
    for (const size_t size : {query - 1, query, query + 1, query + 0xFFFFFF}) {
      const std::string sql(size, 'x');
      b.server.answers[sql] = {ok(5)};
      CHECK(b.db->execute(view_of(sql), &rows) == DbStatus::Ok && rows->rows_affected() == 5);
      b.server.answers.clear();
    }
    const size_t cell = 0xFFFFFF - 4;   // a text row with one value of this size: 4 bytes of length (and a binary one with 2 more before it)
    for (const size_t size : {cell - 3, cell - 2, cell - 1, cell, cell + 1, size_t(0xFFFFFF) + 5}) {
      const std::string value(size, 'v');
      const DbParam p[] = {DbParam::from_text(view_of(value))};
      CHECK(b.db->execute("SELECT ?", p, &rows) == DbStatus::Ok && rows->row_count() == 1 && rows->text(0, 0).equals(view_of(value)));
      b.server.answers["SELECT big"] = {table({"v"}, {{FakeCell(value)}, {"next"}})};
      CHECK(b.db->execute("SELECT big", &rows) == DbStatus::Ok && rows->row_count() == 2 && rows->text(0, 0).equals(view_of(value)) && str(rows->text(1, 0)) == "next");
    }
    CHECK(b.db->execute("SELECT 1", &rows) == DbStatus::Ok);
  }
  CHECK(a.live == 0);
}

static void test_limits() {
  TestAllocator a;
  {
    Bench b(a);
    CHECK(b.connect("mysql://app:secret@h/shop?max_result_bytes=65536") == DbStatus::Ok);
    UniquePointer<IResultSet> rows;
    std::vector<std::vector<FakeCell>> many(2000, {FakeCell(std::string(100, 'x'))});
    b.server.answers["SELECT many"] = {table({"s"}, many)};
    b.server.answers["SELECT many WHERE ?"] = {table({"s"}, many)};
    CHECK(b.db->execute("SELECT many", &rows) == DbStatus::TooLarge && !rows && b.db->is_open() && b.db->last_error().status == DbStatus::TooLarge);
    const DbParam one[] = {DbParam::from_int(1)};
    CHECK(b.db->execute("SELECT many WHERE ?", one, &rows) == DbStatus::TooLarge && b.db->is_open());
    CHECK(b.db->execute("SELECT 1", &rows) == DbStatus::Ok && rows->row_count() == 1);
    // One row far over the limit.
    b.server.answers["SELECT huge"] = {table({"s"}, {{FakeCell(std::string(3000000, 'x'))}, {"y"}})};
    CHECK(b.db->execute("SELECT huge", &rows) == DbStatus::TooLarge && b.db->is_open() && b.db->execute("SELECT 1", &rows) == DbStatus::Ok);
    // What came before a too large answer is kept, and nothing after it.
    b.server.answers["SELECT 1; SELECT many; SELECT 2"] = {table({"a"}, {{"1"}}), table({"s"}, many), table({"b"}, {{"2"}})};
    DbResultList all(a);
    CHECK(b.db->execute_all("SELECT 1; SELECT many; SELECT 2", &all) == DbStatus::TooLarge && all.count() == 1 && b.db->execute("SELECT 1") == DbStatus::Ok);
  }
  {
    // Silence, and sessions that the server ends.
    Bench b(a);
    CHECK(b.connect() == DbStatus::Ok);
    FakeResult hangs = ok();
    hangs.hangs = true;
    b.server.answers["SELECT wait"] = {hangs};
    CHECK(b.db->execute("SELECT wait") == DbStatus::Timeout && !b.db->is_open() && b.db->execute("SELECT 1") == DbStatus::Closed);
    CHECK(b.connect() == DbStatus::Ok);
    b.session().ended = true;
    CHECK(b.db->execute("SELECT 1") == DbStatus::ConnectionLost && !b.db->is_open());
    CHECK(b.connect() == DbStatus::Ok);
    b.server.answers["SELECT killed"] = {error(1927, "70100", "Connection was killed")};
    CHECK(b.db->execute("SELECT killed") == DbStatus::ConnectionLost && !b.db->is_open() && b.db_said() == "Connection was killed");
    // MySQL 8 says goodbye to a connection that was idle for too long without being asked.
    CHECK(b.connect() == DbStatus::Ok);
    b.session().sequence = 0;
    b.session().send_error(4031, "HY000", "The client was disconnected by the server because of inactivity.");
    b.session().ended = true;
    CHECK(b.db->execute("SELECT 1") == DbStatus::ConnectionLost && !b.db->is_open() && b.db_said().find("inactivity") != std::string::npos);
  }
  CHECK(a.live == 0);
}

static void test_cancel() {
  TestAllocator a;
  for (const bool tls : {false, true}) {
    Bench b(a);
    if (tls) {
      b.server.capabilities |= FakeMySql::kSsl;
      b.transport.has_tls = true;
    }
    CHECK(b.connect() == DbStatus::Ok);
    FakeResult hangs = table({"a"}, {{"1"}});
    hangs.hangs = true;
    b.server.answers["SELECT wait"] = b.server.answers["SELECT wait, ?"] = {hangs};
    IConnection* db = b.db.get();
    int waits = 0;
    b.transport.on_wait = [&] { if (++waits == 3) db->request_cancel(); };
    UniquePointer<IResultSet> rows;
    CHECK(b.db->execute("SELECT wait", &rows) == DbStatus::Cancelled && !rows && b.db->is_open() && b.db->last_error().status == DbStatus::Cancelled);
    CHECK(b.server.quiet_log == std::vector<std::string>{"KILL QUERY 40"} && b.server.sessions.size() == 2 && b.session().database.empty() && b.session().user == "app" && b.session().secure == tls);
    CHECK(b.server.quits == 1 && b.db->execute("SELECT 1", &rows) == DbStatus::Ok);   // (the second connection is gone, the first goes on)
    waits = 0;
    const DbParam one[] = {DbParam::from_int(1)};
    CHECK(b.db->execute("SELECT wait, ?", one, &rows) == DbStatus::Cancelled && b.db->is_open() && b.server.closed_statements == 1);

    // Asked for while nothing runs: forgotten when the next statement starts.
    b.db->request_cancel();
    CHECK(b.db->execute("SELECT 1", &rows) == DbStatus::Ok && rows->row_count() == 1);

    // Asked for between the preparation of a statement and its run: it does not run.
    const size_t ran = b.server.sql_log.size();
    b.server.answer_hook = [&](const std::string& sql, const std::vector<std::string>&, std::vector<FakeResult>*) {
      if (sql == "SELECT soon, ?") db->request_cancel();
      return false;
    };
    b.server.answers["SELECT soon, ?"] = {table({"a"}, {{"1"}})};
    CHECK(b.db->execute("SELECT soon, ?", one, &rows) == DbStatus::Cancelled && b.server.sql_log.size() == ran && b.db->is_open() && b.server.closed_statements == 2);
    b.server.answer_hook = nullptr;

    // The KILL comes too late: the answer counts, and the next statement is not hit.
    b.server.late_kill = true;
    b.server.quiet_log.clear();
    waits = 0;
    CHECK(b.db->execute("SELECT wait", &rows) == DbStatus::Ok && rows->row_count() == 1);
    CHECK(b.server.quiet_log.size() == 2 && b.server.quiet_log[1] == "hit: DO 0" && b.db->execute("SELECT 1", &rows) == DbStatus::Ok);
    b.server.late_kill = false;

    // It is interrupted in the middle of its rows.
    FakeResult partly = table({"a"}, {{"1"}, {"2"}});
    partly.error_after_rows = 1317;
    b.server.answers["SELECT partly"] = {partly};
    CHECK(b.db->execute("SELECT partly", &rows) == DbStatus::Cancelled && !rows && b.db->execute("SELECT 1") == DbStatus::Ok);

    // No second connection to be had: the statement runs into its timeout, and messages() says why it was not stopped.
    b.transport.fail_after = b.transport.opened;
    waits = 0;
    CHECK(b.db->execute("SELECT wait", &rows) == DbStatus::Timeout && str(b.db->messages()).find("could not be stopped: the transport failed") != std::string::npos);
  }
  CHECK(a.live == 0);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The catalog

static std::string listing(const DbObjectList& list) {
  std::string s;
  for (const DbObject& o : list)
    s += str(o.name.view()) + "|" + str(o.detail.view()) + "|" + str(o.comment.view()) + (o.primary_key ? "|PK" : "") + (o.nullable ? "" : "|NN") + (o.system ? "|SYS" : "") + "\n";
  return s;
}

static void test_catalog() {
  TestAllocator a;
  for (const bool mariadb : {false, true}) {
    Bench b(a);
    if (mariadb) b.server.version = "5.5.5-10.11.6-MariaDB";
    CHECK(b.connect() == DbStatus::Ok);
    const DbCatalogShape shape = b.db->catalog_shape();
    CHECK(shape.databases && !shape.schemas && shape.cross_database && shape.objects.size() == (mariadb ? 7u : 6u) && shape.table_parts.size() == 5);

    std::string last_sql;
    std::vector<std::string> last;
    std::map<std::string, FakeResult> by_table;   // by a piece of the SQL
    b.server.answer_hook = [&](const std::string& sql, const std::vector<std::string>& params, std::vector<FakeResult>* out) {
      for (const auto& [piece, result] : by_table) {
        if (sql.find(piece) == std::string::npos) continue;
        last_sql = sql;
        last = params;
        *out = {result};
        return true;
      }
      return false;
    };
    DbObjectList list(a);
    auto show = [&](DbObjectKind kind, DbScope scope) {
      const DbStatus s = b.db->list_objects(kind, scope, &list);
      if (s != DbStatus::Ok) printf("%s: %s\n", db_object_kind_name(kind), b.db_said().c_str());
      for (const DbObject& o : list) CHECK(o.kind == kind);
      return s == DbStatus::Ok ? listing(list) : std::string("failed");
    };
    const std::string odd = "o'dd`\"db", odd_table = "t?`b";
    DbScope in_db;
    in_db.database = view_of(odd);
    DbScope in_table = in_db;
    in_table.object = view_of(odd_table);

    by_table["SCHEMATA"] = table({"a", "b", "c"}, {{"information_schema", "utf8mb3_general_ci", ""}, {"mysql", "utf8mb4_0900_ai_ci", ""}, {"shop", "utf8mb4_0900_ai_ci", "the shop"}});
    CHECK(show(DbObjectKind::Database, DbScope()) == "information_schema|utf8mb3_general_ci||SYS\nmysql|utf8mb4_0900_ai_ci||SYS\nshop|utf8mb4_0900_ai_ci|the shop\n");
    CHECK((last_sql.find("SCHEMA_COMMENT") != std::string::npos) == mariadb);

    // (one column in the form of a binary one, as some servers have it)
    by_table["information_schema.TABLES"] = table({"a", "b", "c"}, {{"orders", "InnoDB", "what was sold"}, {"t?`b", {}, ""}});
    by_table["information_schema.TABLES"].columns[0].charset = 63;
    CHECK(show(DbObjectKind::Table, in_db) == "orders|InnoDB|what was sold\nt?`b||\n" && last == std::vector<std::string>{"text " + odd} && last_sql.find(odd) == std::string::npos);
    CHECK(show(DbObjectKind::View, in_db) != "failed" && last_sql.find("IN ('VIEW', 'SYSTEM VIEW')") != std::string::npos);
    CHECK(show(DbObjectKind::Sequence, in_db) != "failed" && last_sql.find("= 'SEQUENCE'") != std::string::npos);
    DbScope sys;
    sys.database = "SYS";
    CHECK(show(DbObjectKind::Table, sys).find("|SYS") != std::string::npos);

    by_table["ROUTINES"] = table({"a", "b", "c"}, {{"add", "int", "adds"}, {"nothing", "varchar(10)", ""}, {"zip", "text", ""}});
    by_table["PARAMETERS"] = table({"a", "b", "c", "d"}, {{"add", "IN", "x", "int"}, {"add", "OUT", "y", "decimal(5,2)"}, {"zip", "INOUT", "z", "text"}});
    CHECK(show(DbObjectKind::Function, in_db) == "add|(x int, OUT y decimal(5,2)) returns int|adds\nnothing|() returns varchar(10)|\nzip|(INOUT z text) returns text|\n");
    CHECK(last == std::vector<std::string>({"text " + odd, "text FUNCTION"}));
    CHECK(show(DbObjectKind::Procedure, in_db).find("add|(x int, OUT y decimal(5,2))|adds\n") == 0 && last[1] == "text PROCEDURE");

    by_table["TRIGGERS"] = table({"a", "b", "c", "d"}, {{"stamp", "BEFORE", "INSERT", "orders"}});
    CHECK(show(DbObjectKind::Trigger, in_db) == "stamp|BEFORE INSERT ON orders|\n" && last.size() == 1);
    CHECK(show(DbObjectKind::Trigger, in_table) == "stamp|BEFORE INSERT ON orders|\n" && last == std::vector<std::string>({"text " + odd, "text " + odd_table}));

    by_table["EVENTS"] = table({"a", "b", "c", "d", "e", "f"}, {{"nightly", {}, "1", "DAY", "ENABLED", "cleans up"}, {"once", "2030-01-01 00:00:00", {}, {}, "DISABLED", ""}});
    CHECK(show(DbObjectKind::Event, in_db) == "nightly|every 1 DAY|cleans up\nonce|at 2030-01-01 00:00:00, disabled|\n");

    by_table["information_schema.COLUMNS"] = table({"a", "b", "c", "d", "e"}, {{"id", "int unsigned", "the key", "NO", "PRI"}, {"name", "varchar(40)", "", "YES", ""}});
    CHECK(show(DbObjectKind::Column, in_table) == "id|int unsigned|the key|PK|NN\nname|varchar(40)|\n" && last == std::vector<std::string>({"text " + odd, "text " + odd_table}));

    by_table["TABLE_CONSTRAINTS"] = table({"a", "b", "c"}, {{"PRIMARY", "PRIMARY KEY", "a"}, {"PRIMARY", "PRIMARY KEY", "b"}, {"positive", "CHECK", {}}, {"u", "UNIQUE", "name"}});
    by_table["CHECK_CONSTRAINTS"] = table({"a", "b"}, {{"other", "(1)"}, {"positive", mariadb ? "`a` > 0" : "(`a` > 0)"}});
    CHECK(show(DbObjectKind::Key, in_table) == "PRIMARY|PRIMARY KEY (a, b)||PK\npositive|CHECK (`a` > 0)|\nu|UNIQUE (name)|\n" && last.size() == (mariadb ? 2u : 1u));
    by_table["CHECK_CONSTRAINTS"] = error(1109, "42S02", "Unknown table 'check_constraints' in information_schema");
    CHECK(show(DbObjectKind::Key, in_table).find("positive|CHECK|\n") != std::string::npos);

    by_table["REFERENCED_TABLE_NAME IS NOT NULL"] = table({"a", "b", "c", "d", "e"}, {{"fk1", "c", "O'DD`\"DB", "customers", "id"}, {"fk1", "d", "O'DD`\"DB", "customers", "branch"}, {"fk2", "e", "crm", "people", "id"}});
    by_table.erase("TABLE_CONSTRAINTS");
    CHECK(show(DbObjectKind::ForeignKey, in_table) == "fk1|(c, d) references customers (id, branch)|\nfk2|(e) references crm.people (id)|\n");

    by_table["STATISTICS"] = table({"a", "b", "c", "d", "e", "f"}, {{"PRIMARY", "0", "id", {}, "BTREE", ""}, {"by_name", "0", "name", {}, "BTREE", "quick"}, {"by_name", "0", "notes", "20", "BTREE", "quick"}, {"words", "1", "notes", {}, "FULLTEXT", ""}});
    if (!mariadb) {   // MySQL has indexes over expressions
      by_table["STATISTICS"].columns.push_back({"g", 253});
      for (auto& row : by_table["STATISTICS"].rows) row.push_back({});
      by_table["STATISTICS"].rows.push_back({"z", "1", {}, {}, "BTREE", "", "lower(`name`)"});
    }
    CHECK(show(DbObjectKind::Index, in_table) == "PRIMARY|unique (id)||PK\nby_name|unique (name, notes(20))|quick\nwords|(notes) FULLTEXT|\n" + std::string(mariadb ? "" : "z|(lower(`name`))|\n"));
    CHECK((last_sql.find("EXPRESSION") != std::string::npos) == !mariadb);
    CHECK(b.db->list_objects(DbObjectKind::Type, in_db, &list) == DbStatus::NotSupported && list.count() == 0);

    // Without a database: the one that is chosen.
    by_table["SELECT DATABASE()"] = table({"DATABASE()"}, {{"shop"}});
    String database(a), schema(a);
    CHECK(b.db->current_scope(&database, &schema) == DbStatus::Ok && database.view().equals("shop") && schema.empty());
    CHECK(show(DbObjectKind::Event, DbScope()) != "failed" && last == std::vector<std::string>{"text shop"});
    by_table["SELECT DATABASE()"] = table({"DATABASE()"}, {{FakeCell()}});
    CHECK(b.db->current_scope(&database, &schema) == DbStatus::Ok && database.empty() && b.db->list_objects(DbObjectKind::Table, DbScope(), &list) == DbStatus::InvalidArgument);

    // Definitions and the statement for the first rows.
    String text(a);
    by_table.clear();
    by_table["SHOW CREATE"] = table({"a", "b", "c", "d"}, {{"0", "1", "2", "3"}});
    const std::string quoted = "`o'dd``\"db`.`t?``b`";
    struct { DbObjectKind kind; const char* what; const char* column; } definitions[] = {{DbObjectKind::Table, "TABLE", "1"}, {DbObjectKind::View, "VIEW", "1"}, {DbObjectKind::Procedure, "PROCEDURE", "2"},
        {DbObjectKind::Function, "FUNCTION", "2"}, {DbObjectKind::Trigger, "TRIGGER", "2"}, {DbObjectKind::Event, "EVENT", "3"}, {DbObjectKind::Sequence, "SEQUENCE", "1"}};
    for (const auto& d : definitions)
      CHECK(b.db->object_definition(d.kind, in_table, &text) == DbStatus::Ok && text.view().equals(d.column) && last_sql == std::string("SHOW CREATE ") + d.what + " " + quoted);
    CHECK(b.db->object_definition(DbObjectKind::Database, in_db, &text) == DbStatus::Ok && last_sql == "SHOW CREATE DATABASE `o'dd``\"db`" && text.view().equals("1"));
    CHECK(b.db->object_definition(DbObjectKind::Index, in_table, &text) == DbStatus::NotSupported && b.db->object_definition(DbObjectKind::Table, in_db, &text) == DbStatus::InvalidArgument);
    by_table["SHOW CREATE"] = table({"a", "b", "c"}, {{"f", "", {}}});   // no right to see it
    CHECK(b.db->object_definition(DbObjectKind::Function, in_table, &text) == DbStatus::Server && !b.db_said().empty() && text.empty());
    by_table.clear();
    by_table["SHOW CREATE VIEW"] = error(1347, "HY000", "'information_schema.TABLES' is not VIEW");
    by_table["SHOW CREATE TABLE"] = table({"a", "b"}, {{"TABLES", "CREATE TEMPORARY TABLE"}});
    DbScope own;
    own.database = "information_schema";
    own.object = "TABLES";
    CHECK(b.db->object_definition(DbObjectKind::View, own, &text) == DbStatus::Ok && text.view().equals("CREATE TEMPORARY TABLE"));
    CHECK(b.db->object_definition(DbObjectKind::View, in_table, &text) == DbStatus::Server);
    CHECK(b.db->select_statement(DbObjectKind::Table, in_table, 100, &text) && str(text.view()) == "SELECT * FROM " + quoted + " LIMIT 100");
  }
  CHECK(a.live == 0);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Servers that send nonsense: a recorded conversation, cut off and damaged.

struct ReplayStream final : stream::StreamBase {
  explicit ReplayStream(const Bytes* d) : data(d) {}
  bool can_read() const override { return !closed_; }
  bool can_write() const override { return !closed_; }
  stream::StreamStatus read(ByteView buffer, uint64_t* count) override {
    *count = 0;
    if (closed_) return stream::StreamStatus::Closed;
    const size_t n = std::min<size_t>(buffer.size(), data->size() - position);
    if (n) memcpy(buffer.data(), data->data() + position, n);
    position += n;
    *count = n;
    return stream::StreamStatus::Ok;
  }
  stream::StreamStatus write(ConstByteView) override { return closed_ ? stream::StreamStatus::Closed : stream::StreamStatus::Ok; }
  const Bytes* data;
  size_t position = 0;
};
struct ReplayTransport final : IDatabaseTransport {
  const Bytes* data;
  allocators::IAllocator& allocator;
  ReplayTransport(allocators::IAllocator& a, const Bytes* d) : data(d), allocator(a) {}
  DbStatus open(const Endpoint&, const TlsProbe*, UniquePointer<stream::IStream>* out, bool* encrypted, DbError*) override {
    *encrypted = false;
    *out = UniquePointer<stream::IStream>::make_as<ReplayStream>(allocator, data);
    return DbStatus::Ok;
  }
};

// Logs in and runs a bit of everything. True if all of it went as it should.
static bool conversation(TestAllocator& a, IDatabaseTransport& transport) {
  FixedRandom random;
  mysql::MySqlDriver driver(a, &random);
  ConnectionOptions o(a);
  parse_database_url("mysql://app:secret@db.test/shop?max_result_bytes=65536", &o);
  UniquePointer<IConnection> db;
  DbError error(a);
  if (driver.connect(o, transport, &db, &error) != DbStatus::Ok) return false;
  bool ok = true;
  UniquePointer<IResultSet> rows;
  const DbParam one[] = {DbParam::from_int(1)};
  ok = db->execute("SELECT types", &rows) == DbStatus::Ok && ok;
  ok = db->execute("SELECT types WHERE ?", one, &rows) == DbStatus::Ok && ok;
  DbResultList all(a);
  ok = db->execute_all("UPDATE a; SELECT b", &all) == DbStatus::Ok && all.count() == 2 && ok;
  ok = db->execute("SELEC") == DbStatus::Server && ok;
  DbObjectList list(a);
  DbScope scope;
  scope.database = "shop";
  scope.object = "t";
  ok = db->list_objects(DbObjectKind::Index, scope, &list) == DbStatus::Ok && list.count() == 2 && ok;
  return ok && db->ping() == DbStatus::Ok;
}

static void test_damage() {
  TestAllocator a;
  for (const bool old_eof : {false, true}) {
    Bytes recorded;
    {
      Bench b(a);
      if (old_eof) b.server.capabilities &= ~FakeMySql::kDeprecateEof;
      b.server.cached = !old_eof;   // (once without the RSA key, once with it)
      b.server.answers["SELECT types"] = b.server.answers["SELECT types WHERE ?"] = {types_result()};
      b.server.answers["UPDATE a; SELECT b"] = {ok(1, "Rows matched: 1", 1), table({"b"}, {{"2"}, {FakeCell()}})};
      b.server.answers["UPDATE a; SELECT b"][1].warnings = 1;
      b.server.answers["SHOW WARNINGS"] = {table({"Level", "Code", "Message"}, {{"Warning", "1265", "cut"}})};
      b.server.answer_hook = [](const std::string& sql, const std::vector<std::string>&, std::vector<FakeResult>* out) {
        if (sql.find("STATISTICS") == std::string::npos) return false;
        *out = {table({"a", "b", "c", "d", "e", "f"}, {{"PRIMARY", "0", "id", {}, "BTREE", ""}, {"i", "1", "n", "20", "HASH", "x"}})};
        return true;
      };
      CHECK(conversation(a, b.transport));
      recorded = b.session().out;
    }
    CHECK(a.live == 0 && recorded.size() > 5000);
    {
      ReplayTransport whole(a, &recorded);
      CHECK(conversation(a, whole));
    }
    for (size_t n = 0; n < recorded.size(); ++n) {
      const Bytes cut = recorded.substr(0, n);
      ReplayTransport transport(a, &cut);
      if (conversation(a, transport)) {
        printf("FAILED: a conversation cut off after %zu of %zu bytes went well\n", n, recorded.size());
        ++g_failed;
      }
      CHECK(a.live == 0);
    }
    for (size_t i = 0; i < recorded.size(); ++i) {
      for (int bit = old_eof ? static_cast<int>(i % 8) : 0; bit < 8; bit += old_eof ? 8 : 1) {   // (the second time only one bit of each byte)
        Bytes bad = recorded;
        bad[i] ^= char(1 << bit);
        ReplayTransport transport(a, &bad);
        (void)conversation(a, transport);
        CHECK(a.live == 0);
      }
    }
  }
}

int main() {
  test_proofs();
  test_numbers();
  test_text();
  test_logins();
  test_tls();
  test_statements();
  test_big_packets();
  test_limits();
  test_cancel();
  test_catalog();
  test_damage();
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("MySQL tests passed\n");
  return 0;
}
