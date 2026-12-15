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

// Host-side test of SQL Server over the OS's own network stack, encrypted: the driver and the NetworkTransport connect to a pretend server
// (tests/FakeSqlServer.hpp) on a second stack, with a TLS 1.2 server (tests/OpenConnectTestTls.hpp) in front of it. The TLS handshake travels inside TDS
// packets (src/Database/Net/TdsHandshakeSocket.*), cut in several ways, and everything after it is TDS inside TLS.
#include <stdio.h>
#include <memory>
#include "Database/Net/NetworkTransport.hpp"
#include "Database/SqlServer/SqlServerDriver.hpp"
#include "FakeSqlServer.hpp"
#include "FakeWindowsLogin.hpp"
#include "NetworkHarness.hpp"
#include "OpenConnectTestTls.hpp"

using namespace database;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestRandom final : crypto::IRandom {
  uint64_t state;
  explicit TestRandom(uint64_t seed) : state(seed) {}
  bool fill(ByteView out) override {
    for (uint64_t i = 0; i < out.size(); ++i) {
      state = state * 6364136223846793005ull + 1442695040888963407ull;
      out[i] = static_cast<uint8_t>(state >> 33);
    }
    return true;
  }
};
static uint64_t fixed_clock(void*) { return 1765000000; }

// What stands between the wire and the pretend server.
struct Front {
  Front(Server& s, FakeSqlServer& f, TestRandom& r, const octest::Bytes& c, const uint8_t* k) : server(s), fake(f), random(r), certificate(c), key(k) {}
  Server& server;
  FakeSqlServer& fake;
  TestRandom& random;
  octest::Bytes certificate;
  const uint8_t* key;
  std::unique_ptr<octest::TlsServer> tls;
  size_t packet = 4096;        // the size of the packets that carry its side of the handshake
  uint8_t packet_type = 0x12;
  bool strict = false;         // TLS comes first (TDS 8)
  bool nonsense = false;       // answers the handshake with something else
  size_t fed = 0, taken = 0;
  std::string wire;            // still to be sent
  std::string in;              // of the handshake
  int wrapped_messages = 0;
  bool bad_framing = false;

  // For the next connection.
  void renew() {
    tls.reset();
    fed = taken = 0;
    wire.clear(), in.clear();
    wrapped_messages = 0;
    packet = 4096, packet_type = 0x12, nonsense = false;
    server.received.clear();
    server.conn = SharedPointer<ITcpSocket>();
    const uint8_t encryption = fake.encryption;
    fake = FakeSqlServer();
    fake.encryption = encryption;
  }
  void wrap(const octest::Bytes& bytes) {
    for (size_t at = 0; at < bytes.size();) {
      const size_t n = std::min(bytes.size() - at, packet - 8);
      wire += char(packet_type);
      wire += char(at + n == bytes.size());
      wire += char((n + 8) >> 8);
      wire += char(n + 8);
      wire.append(4, '\0');
      wire.append(reinterpret_cast<const char*>(bytes.data()) + at, n);
      at += n;
    }
  }
  void step() {
    if (!server.conn) return;
    const std::string fresh = server.received.substr(fed);
    fed = server.received.size();
    if (strict && !tls) tls = std::make_unique<octest::TlsServer>(random, certificate, key);
    if (strict && !fresh.empty()) {
      const bool before = tls->established();
      tls->receive(ConstByteView(reinterpret_cast<const uint8_t*>(fresh.data()), fresh.size()));
      if (!before) {
        const octest::Bytes reply = tls->take_output();
        wire.append(reinterpret_cast<const char*>(reply.data()), reply.size());
      }
    } else if (!fresh.empty() && fake.prelogins == 0) {
      fake.feed(reinterpret_cast<const uint8_t*>(fresh.data()), fresh.size());
      if (fake.prelogins && fake.encryption != 2) tls = std::make_unique<octest::TlsServer>(random, certificate, key);
    } else if (!fresh.empty() && !tls) {
      fake.feed(reinterpret_cast<const uint8_t*>(fresh.data()), fresh.size());
    } else if (!fresh.empty() && tls->established()) {
      tls->receive(ConstByteView(reinterpret_cast<const uint8_t*>(fresh.data()), fresh.size()));
    } else if (!fresh.empty()) {
      in += fresh;
      while (!tls->established() && in.size() >= 8) {
        const size_t length = size_t(uint8_t(in[2])) << 8 | uint8_t(in[3]);
        if (in[0] != 0x12 || length < 8 || length > 4096) {
          bad_framing = true;
          return;
        }
        if (in.size() < length) break;
        wrapped_messages += in[1] & 1;
        tls->receive(ConstByteView(reinterpret_cast<const uint8_t*>(in.data()) + 8, length - 8));
        in.erase(0, length);
      }
      const octest::Bytes reply = tls->take_output();
      if (nonsense && !reply.empty()) wire += "HTTP/1.1 400 Bad Request\r\n\r\n";
      else wrap(reply);
      if (tls->established() && !in.empty()) tls->receive(ConstByteView(reinterpret_cast<const uint8_t*>(in.data()), in.size())), in.clear();   // (came right behind it)
    }
    if (tls) {
      const octest::Bytes clear = tls->take_application();
      if (!clear.empty()) fake.feed(clear.data(), clear.size());
    }
    if (taken < fake.out.size()) {
      const std::string more = fake.out.substr(taken);
      taken = fake.out.size();
      if (tls && tls->established()) tls->send_application(ConstByteView(reinterpret_cast<const uint8_t*>(more.data()), more.size()));
      else wire += more;
    }
    if (tls && tls->established()) {
      const octest::Bytes sealed = tls->take_output();
      wire.append(reinterpret_cast<const char*>(sealed.data()), sealed.size());
    }
    while (!wire.empty()) {
      const uint32_t k = server.conn->send(ConstByteView(reinterpret_cast<const uint8_t*>(wire.data()), wire.size()));
      if (!k) break;
      wire.erase(0, k);
    }
  }
};

// TLS that starts once more on the same connection (NetworkTransport::restart_tls()), which Oracle's listener asks for when it hands a connection to another process.
static void restart() {
  Lan lan;
  lan.configure_static();
  TestAllocator& a = lan.alloc;
  TestRandom server_random(7), client_random(8);
  uint8_t key[32];
  const octest::Bytes certificate = octest::make_test_certificate(server_random, "db.example.test", key);
  Server server(lan, 2484);
  std::unique_ptr<octest::TlsServer> tls;
  size_t fed = 0;
  int sessions = 0;
  std::string wire, heard;
  bool nonsense = false, half = false;
  server.app = [&](Server&) {
    if (!server.conn) return;
    const std::string fresh = server.received.substr(fed);
    fed = server.received.size();
    if (!tls) tls = std::make_unique<octest::TlsServer>(server_random, certificate, key), ++sessions;
    if (!fresh.empty()) tls->receive(ConstByteView(reinterpret_cast<const uint8_t*>(fresh.data()), fresh.size()));
    const octest::Bytes clear = tls->take_application();
    const std::string said(clear.begin(), clear.end());
    heard += said;
    if (!said.empty()) tls->send_application(ConstByteView(reinterpret_cast<const uint8_t*>("yes"), 3));
    const octest::Bytes out = tls->take_output();
    if (nonsense && sessions == 2 && !out.empty()) wire += "HTTP/1.1 400 Bad Request\r\n\r\n";
    else wire.append(reinterpret_cast<const char*>(out.data()), out.size());
    if (said == "again") {   // the next process knows nothing of this session
      tls.reset();
      if (half) wire += "\x17\x03\x03";   // (the start of a record that never ends)
    }
    while (!wire.empty()) {
      const uint32_t k = server.conn->send(ConstByteView(reinterpret_cast<const uint8_t*>(wire.data()), wire.size()));
      if (!k) break;
      wire.erase(0, k);
    }
  };
  network::TlsConfig config;
  config.random = &client_random;
  config.clock = fixed_clock;
  network::SingleStackNetwork network(lan.a);
  NetworkTransport transport(network, a, &config);
  Endpoint endpoint;
  endpoint.host = "10.0.0.2", endpoint.port = 2484, endpoint.timeout_ms = 3000, endpoint.tls = TlsMode::RequireUnverified;
  const auto ask = [&](stream::IStream& stream, const char* text) {
    uint8_t answer[8];
    uint64_t got = 0;
    return stream.write(StringView(text).bytes()) == stream::StreamStatus::Ok && stream.flush() == stream::StreamStatus::Ok && stream.read(ByteView(answer, sizeof answer), &got) == stream::StreamStatus::Ok && got == 3 && !memcmp(answer, "yes", 3);
  };
  enum { Works, Nonsense, HalfRecord, Plenty };
  for (const int kind : {Works, Nonsense, HalfRecord, Plenty}) {
    tls.reset();
    fed = 0, sessions = 0;
    wire.clear(), heard.clear();
    nonsense = kind == Nonsense, half = kind == HalfRecord;
    server.received.clear();
    server.conn = SharedPointer<ITcpSocket>();
    UniquePointer<stream::IStream> stream;
    bool encrypted = false;
    DbError error(a);
    CHECK(transport.restart_tls(endpoint, &stream, &error) == DbStatus::InvalidArgument);
    CHECK(transport.open(endpoint, nullptr, &stream, &encrypted, &error) == DbStatus::Ok && !encrypted && transport.start_tls(endpoint, TlsFraming::None, &stream, &error) == DbStatus::Ok);
    if (!stream) continue;
    CHECK(ask(*stream, "hello") && ask(*stream, "again"));
    if (half) lan.step(50);
    DbStatus status = transport.restart_tls(endpoint, &stream, &error);
    if (kind == Nonsense) CHECK(status == DbStatus::TlsFailed);
    else if (kind == HalfRecord) CHECK(status == DbStatus::Protocol && stream->is_closed());
    else CHECK(status == DbStatus::Ok && sessions == 2 && ask(*stream, "new") && heard == "helloagainnew");
    for (int i = 0; kind == Plenty && i < 5; ++i) {   // as often as it is asked for
      CHECK(ask(*stream, "again"));
      status = transport.restart_tls(endpoint, &stream, &error);
      CHECK(status == DbStatus::Ok && sessions == 3 + i && ask(*stream, "more"));
    }
    if (stream) (void)stream->close();
    stream.reset();
    lan.step(50);
  }
}

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  {
    Lan lan;
    lan.configure_static();
    TestAllocator& a = lan.alloc;
    TestRandom server_random(5), client_random(6);
    uint8_t key[32];
    const octest::Bytes certificate = octest::make_test_certificate(server_random, "db.example.test", key);
    FakeSqlServer fake;
    fake.encryption = 1;
    Server server(lan, 1433);
    Front front(server, fake, server_random, certificate, key);
    server.app = [&](Server&) { front.step(); };

    crypto::TrustStore nobody(a);
    network::TlsConfig tls;
    tls.random = &client_random;
    tls.clock = fixed_clock;
    tls.trust = &nobody;
    network::SingleStackNetwork network(lan.a);
    NetworkTransport transport(network, a, &tls);
    sqlserver::SqlServerDriver driver(a);
    ConnectionOptions o(a);
    o.host.assign("10.0.0.2");
    o.user.assign("sa");
    o.password.assign("s3cr\xC3\xA9t");
    o.connect_timeout_ms = 5000;
    o.tls = TlsMode::RequireUnverified;
    UniquePointer<IConnection> db;
    UniquePointer<IResultSet> rows;
    DbError error(a);

    struct Shape { size_t packet; uint8_t type; };
    for (const Shape shape : {Shape{4096, 0x12}, Shape{4096, 0x04}, Shape{100, 0x12}, Shape{9, 0x12}}) {
      front.renew();
      front.packet = shape.packet;
      front.packet_type = shape.type;
      const DbStatus status = driver.connect(o, transport, &db, &error);
      if (status != DbStatus::Ok) printf("   packets of %zu: %s: %s\n", shape.packet, db_status_name(status), error.message.c_str());
      CHECK(status == DbStatus::Ok && db && db->encrypted() && front.tls && front.tls->established() && fake.asked_encryption == 1 && fake.logins == 1 && front.wrapped_messages == 2);
      if (!db) continue;
      // The password was not on the wire in the open, nor any SQL.
      CHECK(server.received.find(fake.password_raw) == std::string::npos);
      fake.answers["SELECT many"] = tds::table({"a"}, std::vector<std::vector<std::string>>(2000, {std::string(60, 'x')}));   // (a quarter of a megabyte)
      CHECK(db->execute("SELECT many", &rows) == DbStatus::Ok && rows->row_count() == 2000 && rows->text(1999, 0).size() == 60 && server.received.find(tds::wide("SELECT many")) == std::string::npos);
      const std::string sql(20000, 'q');
      CHECK(db->execute(StringView(sql.data(), sql.size())) == DbStatus::Ok && fake.sql_log.back() == sql);
      fake.answer = [&](const std::string&, const auto&) { db->request_cancel(); return tds::Bytes(); };
      CHECK(db->execute("WAITFOR") == DbStatus::Cancelled && fake.attentions == 1 && db->is_open());
      fake.answer = nullptr;
      CHECK(db->ping() == DbStatus::Ok && fake.complaints.empty() && !front.bad_framing);
      db.reset();
      rows.reset();
      lan.step(50);
    }
    // A certificate that nobody vouches for is refused when it is to be checked, before the login is sent.
    front.renew();
    o.tls = TlsMode::Require;
    CHECK(driver.connect(o, transport, &db, &error) == DbStatus::TlsFailed && !db && fake.logins == 0 && fake.prelogins == 1);
    lan.step(50);
    // One that is trusted has to be for this host; the host is an address here, which is checked as one.
    crypto::TrustStore trusted(a);
    CHECK(trusted.add(ConstByteView(certificate.data(), certificate.size())));
    tls.trust = &trusted;
    transport.set_tls(&tls);
    front.renew();
    CHECK(driver.connect(o, transport, &db, &error) == DbStatus::TlsFailed && !db && fake.logins == 0 && error.message.view().equals("the server's certificate is for another host"));
    lan.step(50);
    const octest::Bytes with_address = octest::make_test_certificate(server_random, "other.example.test", key, {10, 0, 0, 2});
    front.certificate = with_address;
    front.renew();
    CHECK(driver.connect(o, transport, &db, &error) == DbStatus::TlsFailed && !db && fake.logins == 0 && error.message.view().equals("the server's certificate is not signed by anyone this system trusts"));
    lan.step(50);
    CHECK(trusted.add(ConstByteView(with_address.data(), with_address.size())));
    front.renew();
    const DbStatus by_address = driver.connect(o, transport, &db, &error);
    if (by_address != DbStatus::Ok) printf("   by address: %s: %s\n", db_status_name(by_address), error.message.c_str());
    CHECK(by_address == DbStatus::Ok && db && db->encrypted() && fake.logins == 1);
    db.reset();
    lan.step(50);
    // Strict: TLS from the first byte, with a certificate that is checked.
    front.strict = true;
    o.tls = TlsMode::Strict;
    front.renew();
    fake.encryption = 0;
    fake.protocol = 0x08000000;
    const DbStatus strict = driver.connect(o, transport, &db, &error);
    if (strict != DbStatus::Ok) printf("   strict: %s: %s\n", db_status_name(strict), error.message.c_str());
    CHECK(strict == DbStatus::Ok && db && db->encrypted() && fake.logins == 1 && fake.wanted_version == 0x08000000 && uint8_t(server.received[0]) == 0x16 && db->ping() == DbStatus::Ok);
    db.reset();
    lan.step(50);
    front.certificate = certificate;   // (for another host)
    front.renew();
    CHECK(driver.connect(o, transport, &db, &error) == DbStatus::TlsFailed && !db && fake.prelogins == 0);
    lan.step(50);
    // A Windows login is bound to the connection: the server compares it with the Finished message that it got.
    front.certificate = with_address;
    for (const bool first : {true, false}) {
      front.strict = first;
      fake.encryption = 1;
      front.renew();
      if (first) fake.protocol = 0x08000000;
      FakeWindowsLogin login;
      login.service = "MSSQLSvc/10.0.0.2:1433";
      fake.windows = [&](const tds::Bytes& token, tds::Bytes* reply, bool* accepted) {
        login.tls_unique = front.tls->client_finished;
        const FakeWindowsLogin::Ends e = login.take(token, reply);
        *accepted = e == FakeWindowsLogin::Ends::Accepted;
        return e == FakeWindowsLogin::Ends::Goes;
      };
      sqlserver::SqlServerDriver windows(a, sqlserver::WindowsServices{&client_random, nullptr, nullptr, nullptr});
      o.tls = first ? TlsMode::Strict : TlsMode::Require;
      o.user.assign("CORP\\alice");
      o.password.assign("S3cret!");
      const DbStatus bound = windows.connect(o, transport, &db, &error);
      if (bound != DbStatus::Ok) printf("   bound: %s: %s (%s)\n", db_status_name(bound), error.message.c_str(), login.why.c_str());
      CHECK(bound == DbStatus::Ok && db && login.tls_unique.size() == 12 && login.tokens == 2 && fake.complaints.empty());
      db.reset();
      lan.step(50);
      fake.windows = nullptr;
    }
    front.strict = false;
    o.user.assign("sa");
    o.password.assign("s3cr\xC3\xA9t");
    // No TLS after all; and a server that answers the handshake with something else.
    front.renew();
    o.tls = TlsMode::RequireUnverified;
    front.nonsense = true;
    CHECK(driver.connect(o, transport, &db, &error) == DbStatus::TlsFailed && !db && fake.logins == 0);
    lan.step(50);
    fake.encryption = 2;
    front.renew();
    CHECK(driver.connect(o, transport, &db, &error) == DbStatus::TlsFailed && !db && fake.logins == 0);
    lan.step(50);
    // In the clear.
    front.renew();
    o.tls = TlsMode::Prefer;
    CHECK(driver.connect(o, transport, &db, &error) == DbStatus::Ok && db && !db->encrypted() && db->ping() == DbStatus::Ok && !front.tls);
    db.reset();
    lan.step(50);
  }
  restart();
  CHECK(g_live == 0);
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("SqlServerTlsTest passed\n");
  return 0;
}
