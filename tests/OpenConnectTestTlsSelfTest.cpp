// Self-test of the test servers in OpenConnectTestTls.hpp: the certificate against the X.509 validator, TlsServer against the real TLS client
// (network::TlsSocket) over the two-machine test network, and DtlsServer against a small hand-written client whose record protection is
// coded here independently of the server's.
#include <cstdio>
#include <functional>
#include "Network/Tls/TlsSession.hpp"
#include "Network/Tls/TlsSocket.hpp"
#include "Network/Vpn/StreamPipe.hpp"
#include "OpenConnectTestTls.hpp"
#include "VpnHarness.hpp"
#include "VpnTlsServer.hpp"

using namespace octest;
using vpntest::TestRandom;

static int g_failures = 0;
#define CHECK(c)                                                                  \
  do {                                                                            \
    if (!(c)) {                                                                   \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);       \
      ++g_failures;                                                               \
    }                                                                             \
  } while (0)

static const char* const kHost = "vpn.example.test";
static uint64_t fixed_clock(void*) { return 1765000000; }
static Bytes pattern(size_t n, uint32_t salt) {
  Bytes b(n);
  for (size_t i = 0; i < n; ++i) b[i] = static_cast<uint8_t>(i * 31 + (i >> 8) + salt);
  return b;
}
static bool same(ConstByteView a, const Bytes& b) { return a.size() == b.size() && (b.empty() || memcmp(a.data(), b.data(), b.size()) == 0); }

// ---- certificate and PRFs -------------------------------------------------------------------------------------------------------------

static void test_certificate() {
  TestAllocator alloc;
  TestRandom random(7);
  uint8_t key[32];
  const Bytes cert = make_test_certificate(random, kHost, key);
  crypto::Certificate parsed;
  CHECK(crypto::parse_certificate(cv(cert), &parsed) == crypto::CertStatus::Ok);
  CHECK(parsed.sig_alg == crypto::SignatureAlgorithm::EcdsaSha256);
  CHECK(parsed.key_type == crypto::KeyType::EcP256);
  CHECK(parsed.has_basic_constraints && !parsed.is_ca);
  CHECK(parsed.has_key_usage && parsed.key_usage == crypto::Certificate::kDigitalSignature);
  CHECK(parsed.has_ext_key_usage && parsed.server_auth);
  CHECK(parsed.not_before == crypto::unix_time(2020, 1, 1, 0, 0, 0));
  CHECK(parsed.not_after == crypto::unix_time(2049, 12, 31, 23, 59, 59));
  CHECK(parsed.self_issued());
  CHECK(crypto::certificate_matches_host(parsed, kHost));
  uint8_t point[65];
  CHECK(crypto::ec_public_key(crypto::EcCurve::P256, key, point));
  CHECK(same(parsed.ec_point, Bytes(point, point + 65)));

  crypto::TrustStore trust(alloc);
  CHECK(trust.add(cv(cert)));
  crypto::VerifyOptions options;
  options.hostname = kHost;
  options.now = 1765000000;
  const ConstByteView chain[1] = {cv(cert)};
  CHECK(crypto::verify_chain(chain, 1, trust, options) == crypto::CertStatus::Ok);
  options.hostname = "other.example.test";
  CHECK(crypto::verify_chain(chain, 1, trust, options) == crypto::CertStatus::HostnameMismatch);
  options.hostname = kHost;
  options.now = crypto::unix_time(2050, 1, 2, 0, 0, 0);
  CHECK(crypto::verify_chain(chain, 1, trust, options) == crypto::CertStatus::Expired);

  const std::string pem = pem_of(cert);
  CHECK(pem.rfind("-----BEGIN CERTIFICATE-----\n", 0) == 0);
  crypto::TrustStore from_pem(alloc);
  CHECK(from_pem.add_pem(pem.c_str(), pem.size()) == 1);
  CHECK(from_pem.count() == 1 && same(from_pem.at(0), cert));
}

static void test_prf() {
  const Bytes secret = pattern(48, 3), seed = pattern(64, 9);
  // P_hash against the project's TLS 1.2 PRF
  CHECK(p_hash(HashKind::Sha256, secret, cat(str("test label"), seed), 100) == prf12(HashKind::Sha256, secret, "test label", seed, 100));
  CHECK(p_hash(HashKind::Sha384, secret, cat(str("test label"), seed), 150) == prf12(HashKind::Sha384, secret, "test label", seed, 150));
  // The TLS 1.0 PRF test vector (secret 48 x 0xAB, label "PRF Testvector", seed 64 x 0xCD), first 16 bytes
  const Bytes v = prf10(Bytes(48, 0xAB), "PRF Testvector", Bytes(64, 0xCD), 104);
  const Bytes expected = {0xD3, 0xD4, 0xD1, 0xE3, 0x49, 0xB5, 0xD5, 0x15, 0x04, 0x46, 0x66, 0xD5, 0x1D, 0xE3, 0x2B, 0xAB};
  CHECK(Bytes(v.begin(), v.begin() + 16) == expected);
}

// ---- TLS -------------------------------------------------------------------------------------------------------------------------------

static Bytes tls_client_hello(bool offer_suite, const Bytes& random, const Bytes& session_id) {
  Bytes body;
  put16(body, 0x0303);
  append(body, random);
  put8(body, session_id.size());
  append(body, session_id);
  put16(body, offer_suite ? 4 : 2);
  put16(body, 0xC02F);
  if (offer_suite) put16(body, 0xC02B);
  append(body, Bytes{1, 0});
  Bytes ext;
  append(ext, Bytes{0x00, 0x0A, 0x00, 0x04, 0x00, 0x02, 0x00, 0x1D});   // supported_groups x25519
  append(ext, Bytes{0x00, 0x0D, 0x00, 0x04, 0x00, 0x02, 0x04, 0x03});   // signature_algorithms
  append(ext, Bytes{0x00, 0x17, 0x00, 0x00});                           // extended_master_secret
  append(ext, Bytes{0xFF, 0x01, 0x00, 0x01, 0x00});                     // renegotiation_info
  append(ext, Bytes{0x12, 0x34, 0x00, 0x02, 0xAA, 0xBB});               // unknown
  put16(body, ext.size());
  append(body, ext);
  Bytes message{1};
  put24(message, body.size());
  return cat(message, body);
}

// The server's handshake by hand: a ClientHello split across two records and fed a few bytes at a time.
static void test_tls_hand_built() {
  TestRandom random(41);
  uint8_t key[32];
  const Bytes cert = make_test_certificate(random, kHost, key);
  {
    TlsServer server(random, cert, key);
    const Bytes hello = tls_client_hello(true, pattern(32, 1), pattern(32, 2));
    Bytes stream;
    for (const Bytes& part : {Bytes(hello.begin(), hello.begin() + 30), Bytes(hello.begin() + 30, hello.end())}) {
      append(stream, Bytes{22, 3, 1});
      put16(stream, part.size());
      append(stream, part);
    }
    for (size_t i = 0; i < stream.size(); i += 3) CHECK(server.receive(ConstByteView(stream.data() + i, std::min<size_t>(3, stream.size() - i))));
    const Bytes out = server.take_output();
    // records -> handshake messages
    Bytes handshake;
    Reader r(out);
    while (r.left()) {
      CHECK(r.u8() == 22 && r.u16() == 0x0303);
      append(handshake, r.bytes(r.u16()));
    }
    CHECK(r.done());
    Reader h(handshake);
    std::vector<uint8_t> types;
    Bytes server_hello;
    while (h.left()) {
      types.push_back(static_cast<uint8_t>(h.u8()));
      const Bytes body = h.bytes(h.u24());
      if (types.back() == 2) server_hello = body;
    }
    CHECK((types == std::vector<uint8_t>{2, 11, 12, 14}));
    Reader sh(server_hello);
    CHECK(sh.u16() == 0x0303);
    sh.bytes(32);
    CHECK(sh.bytes(sh.u8()) == pattern(32, 2));
    CHECK(sh.u16() == 0xC02B && sh.u8() == 0);
    Reader ext = sh.sub(sh.u16());
    std::vector<uint32_t> seen;
    while (ext.left()) {
      seen.push_back(ext.u16());
      ext.bytes(ext.u16());
    }
    CHECK((seen == std::vector<uint32_t>{0xFF01, 0x0017, 0x000B}));   // and no supported_versions
    CHECK(sh.done() && !server.established() && !server.failure());
  }
  {
    TlsServer server(random, cert, key);
    const Bytes hello = tls_client_hello(false, pattern(32, 1), Bytes{});
    Bytes stream{22, 3, 1};
    put16(stream, hello.size());
    append(stream, hello);
    CHECK(!server.receive(cv(stream)));
    CHECK(server.failure() != nullptr);
    CHECK((server.take_output() == Bytes{21, 3, 3, 0, 2, 2, kAlertHandshakeFailure}));
  }
}

static void test_tls_with_client(bool verify, bool corrupt) {
  vpntest::VpnBed bed;
  TestAllocator& alloc = bed.lan.alloc;
  TestRandom server_random(11), client_random(12);
  uint8_t key[32];
  const Bytes cert = make_test_certificate(server_random, kHost, key);
  crypto::TrustStore trust(alloc);
  CHECK(trust.add(cv(cert)));
  TlsServer server(server_random, cert, key);
  server.corrupt_finished = corrupt;
  SharedPointer<ITcpSocket> listener = bed.lan.b.tcp_open();
  CHECK(listener && listener->listen(443));
  network::TlsConfig config;
  config.server_name = kHost;
  config.trust = verify ? &trust : nullptr;
  config.verify_certificates = verify;
  config.random = &client_random;
  config.clock = fixed_clock;
  SharedPointer<ITcpSocket> client = SharedPointer<ITcpSocket>::make_as<network::TlsSocket>(alloc, bed.lan.a, alloc, config);
  network::TlsSocket* tls = static_cast<network::TlsSocket*>(client.get());
  CHECK(client->connect_ip(IpAddress(Ipv4Address::make(10, 0, 0, 2)), 443));
  SharedPointer<ITcpSocket> conn;
  Bytes to_send;
  bed.each_step = [&] {
    if (!conn) conn = listener->accept();
    if (!conn) return;
    uint8_t buffer[4096];
    for (uint32_t n; (n = conn->receive(ByteView(buffer))) > 0;) server.receive(ConstByteView(buffer, n));
    append(to_send, server.take_output());
    while (!to_send.empty()) {
      const uint32_t k = conn->send(cv(to_send));
      if (!k) break;
      to_send.erase(to_send.begin(), to_send.begin() + k);
    }
  };
  CHECK(bed.run_until([&] { return client->is_connected() || client->failed(); }, 20000));
  if (corrupt) {
    CHECK(client->failed() && !client->is_connected());
    CHECK(server.established());   // (the server's side was fine)
    bed.each_step = nullptr;
    return;
  }
  CHECK(client->is_connected() && server.established());
  CHECK(tls->protocol_version() == 0x0303 && tls->extended_master_secret() && server.extended_master_secret());
  CHECK(strstr(tls->cipher_suite_name(), "ECDSA") != nullptr && strstr(tls->cipher_suite_name(), "128") != nullptr);

  // a few bytes each way, then 100 KB each way
  const char hello[] = "GET / HTTP/1.1\r\n";
  CHECK(client->send(ConstByteView(reinterpret_cast<const uint8_t*>(hello), sizeof hello - 1)) == sizeof hello - 1);
  Bytes got;
  CHECK(bed.run_until([&] { append(got, server.take_application()); return got.size() >= sizeof hello - 1; }, 5000));
  CHECK(got == str(hello));
  CHECK(server.send_application(cv(str("HTTP/1.1 200 OK\r\n"))));
  Bytes back;
  auto read_client = [&] {
    uint8_t buffer[4096];
    for (uint32_t n; (n = client->receive(ByteView(buffer))) > 0;) append(back, buffer, n);
  };
  CHECK(bed.run_until([&] { read_client(); return back.size() >= 17; }, 5000));
  CHECK(back == str("HTTP/1.1 200 OK\r\n"));

  const Bytes big = pattern(100 * 1024, 5);
  size_t sent = 0;
  got.clear();
  CHECK(bed.run_until([&] {
    if (sent < big.size()) sent += client->send(ConstByteView(big.data() + sent, big.size() - sent));
    (void)client->unsent_or_unacknowledged();   // (the TLS socket moves its queued records only when called)
    append(got, server.take_application());
    return got.size() >= big.size();
  }, 60000));
  CHECK(got == big);
  const Bytes big2 = pattern(100 * 1024, 77);
  CHECK(server.send_application(cv(big2)));
  back.clear();
  CHECK(bed.run_until([&] { read_client(); return back.size() >= big2.size(); }, 60000));
  CHECK(back == big2);

  // RFC 5705 exporter, by hand
  const uint8_t context[5] = {1, 2, 3, 4, 5};
  for (const bool use_context : {true, false}) {
    uint8_t ekm[40];
    CHECK(server.export_keying_material("EXPORTER-test", context, 5, use_context, ekm, sizeof ekm));
    Bytes seed(server.client_random(), server.client_random() + 32);
    append(seed, server.server_random(), 32);
    if (use_context) {
      put16(seed, 5);
      append(seed, context, 5);
    }
    Bytes expect(40);
    network::tls::tls12_prf(HashKind::Sha256, ConstByteView(server.master_secret(), 48), "EXPORTER-test", cv(seed), ConstByteView(), ByteView(expect.data(), 40));
    CHECK(memcmp(ekm, expect.data(), 40) == 0);
  }

  // close_notify both ways
  server.close();
  CHECK(bed.run_until([&] { read_client(); return client->peer_closed(); }, 5000));
  client->close();
  CHECK(bed.run_until([&] { return server.peer_closed(); }, 5000));
  CHECK(!server.failure());
  bed.each_step = nullptr;
}

// ---- DTLS: a hand-written client ----------------------------------------------------------------------------------------------------

struct Record {
  uint8_t type;
  uint16_t version, epoch;
  uint64_t seq;
  Bytes payload;
};
static std::vector<Record> parse_records(const Bytes& datagram) {
  std::vector<Record> out;
  Reader r(datagram);
  while (r.left()) {
    Record rec;
    rec.type = static_cast<uint8_t>(r.u8());
    rec.version = static_cast<uint16_t>(r.u16());
    rec.epoch = static_cast<uint16_t>(r.u16());
    rec.seq = r.u48();
    rec.payload = r.bytes(r.u16());
    if (!r.ok) break;
    out.push_back(rec);
  }
  CHECK(r.done());
  return out;
}

// Record protection, written here from RFC 5246 6.2.3 / RFC 5288 / RFC 6347 4.1.2.1 without the server's code.
struct Keys {
  bool gcm = false;
  HashKind mac = HashKind::Sha1;
  Bytes mac_key, key, iv;
};
static Bytes mac_header(uint8_t type, uint16_t version, uint16_t epoch, uint64_t seq, size_t length) {
  Bytes h;
  put16(h, epoch);
  put48(h, seq);
  put8(h, type);
  put16(h, version);
  put16(h, length);
  return h;
}
static Bytes t_seal(const Keys& k, uint8_t type, uint16_t version, uint16_t epoch, uint64_t seq, const Bytes& plain, crypto::IRandom& random) {
  if (k.gcm) {
    crypto::AesGcm gcm;
    CHECK(gcm.set_key(cv(k.key)));
    Bytes explicit_nonce;
    put16(explicit_nonce, epoch);
    put48(explicit_nonce, seq);
    const Bytes nonce = cat(k.iv, explicit_nonce);
    Bytes data = plain;
    uint8_t tag[16];
    gcm.seal(nonce.data(), cv(mac_header(type, version, epoch, seq, plain.size())), ByteView(data.data(), data.size()), tag);
    return cat(cat(explicit_nonce, data), Bytes(tag, tag + 16));
  }
  Bytes data = cat(plain, hmac(k.mac, k.mac_key, cat(mac_header(type, version, epoch, seq, plain.size()), plain)));
  const uint8_t pad = static_cast<uint8_t>(15 - data.size() % 16);
  data.insert(data.end(), pad + 1u, pad);
  Bytes iv(16);
  random.fill(ByteView(iv.data(), 16));
  crypto::Aes aes;
  CHECK(aes.set_key(cv(k.key)));
  aes.cbc(iv.data(), ByteView(data.data(), data.size()), false);
  return cat(iv, data);
}
static bool t_open(const Keys& k, const Record& rec, Bytes* plain) {
  if (k.gcm) {
    if (rec.payload.size() < 24) return false;
    crypto::AesGcm gcm;
    CHECK(gcm.set_key(cv(k.key)));
    const Bytes nonce = cat(k.iv, Bytes(rec.payload.begin(), rec.payload.begin() + 8));
    Bytes data(rec.payload.begin() + 8, rec.payload.end() - 16);
    if (!gcm.open(nonce.data(), cv(mac_header(rec.type, rec.version, rec.epoch, rec.seq, data.size())), ByteView(data.data(), data.size()), rec.payload.data() + rec.payload.size() - 16)) return false;
    *plain = data;
    return true;
  }
  if (rec.payload.size() < 32 || rec.payload.size() % 16) return false;
  crypto::Aes aes;
  CHECK(aes.set_key(cv(k.key)));
  Bytes data(rec.payload.begin() + 16, rec.payload.end());
  aes.cbc(rec.payload.data(), ByteView(data.data(), data.size()), true);
  const size_t pad = data.back(), mac = crypto::hash_size(k.mac);
  if (pad + 1 + mac > data.size()) return false;
  for (size_t i = 0; i <= pad; ++i)
    if (data[data.size() - 1 - i] != pad) return false;
  const size_t length = data.size() - pad - 1 - mac;
  const Bytes content(data.begin(), data.begin() + length);
  if (hmac(k.mac, k.mac_key, cat(mac_header(rec.type, rec.version, rec.epoch, rec.seq, length), content)) != Bytes(data.begin() + length, data.begin() + length + mac)) return false;
  *plain = content;
  return true;
}

struct MiniClient {
  uint16_t version;
  const DtlsSuite* suite;
  Bytes master, client_random = pattern(32, 101), server_random, transcript;
  uint16_t message_seq = 0;
  uint64_t seq[2] = {0, 0};
  Keys mine, theirs;
  TestRandom random{77};

  MiniClient(uint16_t v, uint16_t suite_id) : version(v), suite(dtls_suite(suite_id)) {}
  Bytes handshake(uint8_t type, const Bytes& body) { return cat(dtls_handshake_header(type, body.size(), message_seq++), body); }
  void hash(const Bytes& full) {
    if (version == 0x0100) transcript.insert(transcript.end(), full.begin() + 12, full.end());
    else append(transcript, full);
  }
  Bytes record(uint8_t type, uint16_t epoch, const Bytes& payload, uint16_t record_version = 0) {
    const uint16_t v = record_version ? record_version : version;
    const uint64_t s = seq[epoch]++;
    const Bytes body = epoch ? t_seal(mine, type, v, epoch, s, payload, random) : payload;
    Bytes r{type};
    put16(r, v);
    put16(r, epoch);
    put48(r, s);
    put16(r, body.size());
    return cat(r, body);
  }
  Bytes prf(const Bytes& secret, const char* label, const Bytes& seed, size_t n) const {
    return version == 0x0100 ? prf10(secret, label, seed, n) : prf12(suite->prf, secret, label, seed, n);
  }
  void derive() {
    const size_t mac = suite->gcm ? 0 : crypto::hash_size(suite->mac), key = suite->key, iv = suite->gcm ? 4 : 0;
    const Bytes b = prf(master, "key expansion", cat(server_random, client_random), 2 * (mac + key + iv));
    auto slice = [&](size_t at, size_t n) { return Bytes(b.begin() + at, b.begin() + at + n); };
    for (Keys* k : {&mine, &theirs}) {
      k->gcm = suite->gcm;
      k->mac = suite->mac;
    }
    mine.mac_key = slice(0, mac);
    theirs.mac_key = slice(mac, mac);
    mine.key = slice(2 * mac, key);
    theirs.key = slice(2 * mac + key, key);
    mine.iv = slice(2 * mac + 2 * key, iv);
    theirs.iv = slice(2 * mac + 2 * key + iv, iv);
  }
  Bytes finished(const char* label) const {
    if (version == 0x0100) return prf10(master, label, cat(digest(HashKind::Md5, transcript), digest(HashKind::Sha1, transcript)), 12);
    return prf12(suite->prf, master, label, digest(suite->prf, transcript), 12);
  }
  Bytes client_hello(const Bytes& session_id, const Bytes& cookie, const std::vector<uint16_t>& suites, const Bytes& extensions) const {
    Bytes b;
    put16(b, version);
    append(b, client_random);
    put8(b, session_id.size());
    append(b, session_id);
    put8(b, cookie.size());
    append(b, cookie);
    put16(b, suites.size() * 2);
    for (uint16_t s : suites) put16(b, s);
    append(b, Bytes{1, 0});
    if (!extensions.empty()) {
      put16(b, extensions.size());
      append(b, extensions);
    }
    return b;
  }
};

// Splits a handshake message's DTLS header: type, message_seq; and checks it is unfragmented.
static Bytes message_body(const Bytes& full, uint8_t type, uint16_t message_seq) {
  Reader r(full);
  CHECK(r.u8() == type);
  const uint32_t length = r.u24();
  CHECK(r.u16() == message_seq);
  CHECK(r.u24() == 0 && r.u24() == length);
  const Bytes body = r.bytes(length);
  CHECK(r.done());
  return body;
}

static Bytes one_datagram(DtlsServer& server) {
  std::vector<Bytes> out = server.take_datagrams();
  CHECK(out.size() == 1);
  return out.empty() ? Bytes{} : out[0];
}

// After the handshake: application data both ways, a replay, a bit flip, the sliding window.
static void exercise_records(DtlsServer& server, MiniClient& c) {
  const Bytes ping = pattern(1300, 4);
  const Bytes datagram = c.record(23, 1, ping);
  server.receive(cv(datagram), 2000);
  std::vector<Bytes> app = server.take_application();
  CHECK(app.size() == 1 && app[0] == ping);
  server.receive(cv(datagram), 2001);   // replayed
  CHECK(server.take_application().empty() && server.replays_dropped == 1);

  Bytes pong = c.record(23, 1, str("pong"));
  for (const size_t at : {pong.size() - 1, size_t(13 + 20)}) {
    Bytes flipped = pong;
    flipped[at] ^= 0x10;
    server.receive(cv(flipped), 2002);
  }
  CHECK(server.take_application().empty() && server.bad_records == 2);
  server.receive(cv(pong), 2003);   // the genuine one still goes through: failed records do not move the window
  app = server.take_application();
  CHECK(app.size() == 1 && app[0] == str("pong"));

  c.seq[1] = 200;
  server.receive(cv(c.record(23, 1, str("a"))), 2004);
  c.seq[1] = 100;   // more than 64 behind the newest
  server.receive(cv(c.record(23, 1, str("b"))), 2005);
  c.seq[1] = 199;   // inside the window, not seen yet
  server.receive(cv(c.record(23, 1, str("c"))), 2006);
  app = server.take_application();
  CHECK(app.size() == 2 && app[0] == str("a") && app[1] == str("c") && server.replays_dropped == 2);

  CHECK(server.send_application(cv(str("from the server"))));
  const std::vector<Record> recs = parse_records(one_datagram(server));
  CHECK(recs.size() == 1);
  Bytes plain;
  CHECK(!recs.empty() && recs[0].type == 23 && recs[0].epoch == 1 && recs[0].version == c.version && t_open(c.theirs, recs[0], &plain));
  CHECK(plain == str("from the server"));
  CHECK(!server.failure());
}

// Cisco legacy DTLS 0.9 with AES128-SHA, the ClientHello in two fragments.
static void test_dtls09_resume() {
  const Bytes session_id = pattern(32, 50), master = pattern(48, 60);
  TestRandom random(21);
  DtlsServer server(random);
  server.configure_resume(0x0100, 0x002F, session_id.data(), master.data());
  MiniClient c(0x0100, 0x002F);
  c.master = master;
  const Bytes body = c.client_hello(session_id, {}, {0x0035, 0x002F}, {});
  const Bytes full = c.handshake(1, body);
  c.hash(full);
  Bytes frag1 = full, frag2;
  frag1 = cat(Bytes(full.begin(), full.begin() + 6), Bytes{0, 0, 0, 0, 0, 10});   // type, length, seq | offset 0, length 10
  append(frag1, body.data(), 10);
  frag2 = Bytes(full.begin(), full.begin() + 6);
  put24(frag2, 10);
  put24(frag2, body.size() - 10);
  append(frag2, body.data() + 10, body.size() - 10);
  const Bytes hello_datagram = cat(c.record(22, 0, frag2), c.record(22, 0, frag1));   // (out of order, too)
  server.receive(cv(hello_datagram), 0);
  std::vector<Record> recs = parse_records(one_datagram(server));
  CHECK(recs.size() == 3);
  if (recs.size() != 3) return;
  for (const Record& r : recs) CHECK(r.version == 0x0100);
  // ServerHello: the session id and suite, compression 0, no extensions
  const Bytes sh = message_body(recs[0].payload, 2, 0);
  Reader r(sh);
  CHECK(recs[0].type == 22 && recs[0].epoch == 0 && r.u16() == 0x0100);
  c.server_random = r.bytes(32);
  CHECK(r.bytes(r.u8()) == session_id && r.u16() == 0x002F && r.u8() == 0 && r.done());
  c.hash(recs[0].payload);
  c.derive();
  // ChangeCipherSpec with message_seq 1, then Finished (message_seq 2) in epoch 1
  CHECK(recs[1].type == 20 && recs[1].epoch == 0 && (recs[1].payload == Bytes{1, 0, 1}));
  Bytes plain;
  CHECK(recs[2].type == 22 && recs[2].epoch == 1 && recs[2].seq == 0 && t_open(c.theirs, recs[2], &plain));
  const Bytes server_finished = c.finished("server finished");
  CHECK(message_body(plain, 20, 2) == server_finished);
  c.hash(plain);

  // the flight is retransmitted after 1 s, and when the ClientHello comes again
  server.tick(999);
  CHECK(server.take_datagrams().empty());
  server.tick(1000);
  recs = parse_records(one_datagram(server));
  CHECK(recs.size() == 3 && recs[2].seq == 1 && t_open(c.theirs, recs[2], &plain) && message_body(plain, 20, 2) == server_finished);
  server.receive(cv(c.record(22, 0, full)), 1100);
  CHECK(parse_records(one_datagram(server)).size() == 3);
  server.tick(2999);
  CHECK(server.take_datagrams().empty());   // (the timer doubled to 2 s)

  // the client's ChangeCipherSpec (message_seq 1) and Finished (2)
  Bytes ccs{1};
  put16(ccs, c.message_seq++);
  Bytes flight = c.record(20, 0, ccs);
  const Bytes fin = c.handshake(20, c.finished("client finished"));
  append(flight, c.record(22, 1, fin));
  server.receive(cv(flight), 1500);
  CHECK(server.established() && !server.failure() && server.version() == 0x0100 && server.suite() == 0x002F);
  CHECK(server.take_datagrams().empty());
  exercise_records(server, c);
}

// Cisco legacy DTLS 1.2 with AES256-GCM-SHA384 and a HelloVerifyRequest.
static void test_dtls12_resume_gcm() {
  const Bytes session_id = pattern(32, 51), master = pattern(48, 61);
  TestRandom random(22);
  DtlsServer server(random);
  server.send_hello_verify = true;
  server.configure_resume(0xFEFD, 0x009D, session_id.data(), master.data());
  MiniClient c(0xFEFD, 0x009D);
  c.master = master;
  const Bytes reneg{0xFF, 0x01, 0x00, 0x01, 0x00};
  const Bytes hello1 = c.handshake(1, c.client_hello(session_id, {}, {0xC02B, 0x009D}, reneg));
  server.receive(cv(c.record(22, 0, hello1, 0xFEFF)), 0);
  std::vector<Record> recs = parse_records(one_datagram(server));
  CHECK(recs.size() == 1);
  if (recs.size() != 1) return;
  const Bytes hv = message_body(recs[0].payload, 3, 0);
  Reader r(hv);
  CHECK(r.u16() == 0xFEFF);
  const Bytes cookie = r.bytes(r.u8());
  CHECK(cookie.size() == 16 && r.done());
  server.tick(5000);
  CHECK(server.take_datagrams().empty());   // a HelloVerifyRequest is not retransmitted

  const Bytes hello2 = c.handshake(1, c.client_hello(session_id, cookie, {0xC02B, 0x009D}, reneg));
  c.hash(hello2);   // (the first ClientHello and the HelloVerifyRequest are not in the transcript)
  server.receive(cv(c.record(22, 0, hello2)), 10);
  recs = parse_records(one_datagram(server));
  CHECK(recs.size() == 3);
  if (recs.size() != 3) return;
  const Bytes sh = message_body(recs[0].payload, 2, 1);
  Reader s(sh);
  CHECK(s.u16() == 0xFEFD);
  c.server_random = s.bytes(32);
  CHECK(s.bytes(s.u8()) == session_id && s.u16() == 0x009D && s.u8() == 0);
  CHECK(s.bytes(s.u16()) == reneg && s.done());
  c.hash(recs[0].payload);
  c.derive();
  CHECK(recs[1].type == 20 && (recs[1].payload == Bytes{1}));
  Bytes plain;
  CHECK(recs[2].epoch == 1 && t_open(c.theirs, recs[2], &plain) && message_body(plain, 20, 2) == c.finished("server finished"));
  c.hash(plain);

  Bytes flight = c.record(20, 0, Bytes{1});
  append(flight, c.record(22, 1, c.handshake(20, c.finished("client finished"))));
  server.receive(cv(flight), 20);
  CHECK(server.established() && !server.failure());
  exercise_records(server, c);
}

// ocserv PSK-NEGOTIATE.
static void test_dtls_psk() {
  const Bytes psk = pattern(32, 70), expected_sid = pattern(32, 71);
  TestRandom random(23);
  DtlsServer server(random);
  server.configure_psk(psk.data(), expected_sid);
  MiniClient c(0xFEFD, 0x00A9);
  const Bytes exts = {0x00, 0x17, 0x00, 0x00, 0xFF, 0x01, 0x00, 0x01, 0x00};
  const Bytes hello = c.handshake(1, c.client_hello(expected_sid, {}, {0xC02B, 0x00A9, 0x00A8}, exts));
  c.hash(hello);
  server.receive(cv(c.record(22, 0, hello)), 0);
  std::vector<Record> recs = parse_records(one_datagram(server));
  CHECK(recs.size() == 2);
  if (recs.size() != 2) return;
  const Bytes sh = message_body(recs[0].payload, 2, 0);
  Reader r(sh);
  CHECK(r.u16() == 0xFEFD);
  c.server_random = r.bytes(32);
  const Bytes sid = r.bytes(r.u8());
  CHECK(sid.size() == 32 && sid == server.session_id() && sid != expected_sid);
  CHECK(r.u16() == 0x00A9 && r.u8() == 0);
  Reader ext = r.sub(r.u16());
  std::vector<uint32_t> seen;
  while (ext.left()) {
    seen.push_back(ext.u16());
    ext.bytes(ext.u16());
  }
  CHECK(r.done() && (seen == std::vector<uint32_t>{0xFF01, 0x0017}));
  CHECK(message_body(recs[1].payload, 14, 1).empty());
  c.hash(recs[0].payload);
  c.hash(recs[1].payload);

  Bytes identity;
  put16(identity, 3);
  append(identity, str("psk"));
  const Bytes cke = c.handshake(16, identity);
  c.hash(cke);
  Bytes premaster;
  put16(premaster, 32);
  premaster.insert(premaster.end(), 32, 0);
  put16(premaster, 32);
  append(premaster, psk);
  c.master = prf12(HashKind::Sha384, premaster, "extended master secret", digest(HashKind::Sha384, c.transcript), 48);
  c.derive();
  Bytes flight = c.record(22, 0, cke);
  append(flight, c.record(20, 0, Bytes{1}));
  const Bytes fin = c.handshake(20, c.finished("client finished"));
  c.hash(fin);
  append(flight, c.record(22, 1, fin));
  server.receive(cv(flight), 10);
  CHECK(server.established() && !server.failure() && server.extended_master_secret());
  CHECK(memcmp(server.master_secret(), c.master.data(), 48) == 0);
  recs = parse_records(one_datagram(server));
  CHECK(recs.size() == 2);
  if (recs.size() != 2) return;
  CHECK(recs[0].type == 20 && recs[0].epoch == 0 && (recs[0].payload == Bytes{1}));
  Bytes plain;
  CHECK(recs[1].epoch == 1 && recs[1].seq == 0 && t_open(c.theirs, recs[1], &plain) && message_body(plain, 20, 2) == c.finished("server finished"));
  // the client did not get it: its final flight again (new record numbers) brings the server's again
  server.receive(cv(c.record(22, 1, fin)), 1500);
  recs = parse_records(one_datagram(server));
  CHECK(recs.size() == 2 && recs[1].seq == 1 && t_open(c.theirs, recs[1], &plain) && message_body(plain, 20, 2) == c.finished("server finished"));
  server.tick(100000);
  CHECK(server.take_datagrams().empty());
  exercise_records(server, c);
}

static void test_dtls_rejections() {
  const Bytes session_id = pattern(32, 50), master = pattern(48, 60);
  auto alert_of = [](DtlsServer& server) {
    const std::vector<Record> recs = parse_records(one_datagram(server));
    return recs.size() == 1 && recs[0].type == 21 && recs[0].epoch == 0 && recs[0].payload.size() == 2 && recs[0].payload[0] == 2 ? recs[0].payload[1] : -1;
  };
  for (int which = 0; which < 3; ++which) {   // wrong session id, the suite not offered, the wrong version
    TestRandom random(30 + which);
    DtlsServer server(random);
    server.configure_resume(0xFEFD, 0x002F, session_id.data(), master.data());
    MiniClient c(which == 2 ? 0x0100 : 0xFEFD, 0x002F);
    const Bytes hello = c.handshake(1, c.client_hello(which == 0 ? pattern(32, 99) : session_id, {}, which == 1 ? std::vector<uint16_t>{0x0035} : std::vector<uint16_t>{0x002F}, {}));
    server.receive(cv(c.record(22, 0, hello, 0xFEFD)), 0);
    CHECK(alert_of(server) == (which == 2 ? kAlertProtocolVersion : kAlertHandshakeFailure));
    CHECK(server.failure() != nullptr && !server.established());
  }
  {   // PSK: the wrong session id; then the wrong identity
    const Bytes psk = pattern(32, 70), expected_sid = pattern(32, 71);
    TestRandom random(40);
    DtlsServer server(random);
    server.configure_psk(psk.data(), expected_sid);
    MiniClient c(0xFEFD, 0x00A8);
    server.receive(cv(c.record(22, 0, c.handshake(1, c.client_hello(pattern(32, 72), {}, {0x00A8}, {})))), 0);
    CHECK(alert_of(server) == kAlertHandshakeFailure && server.failure());
  }
  {
    const Bytes psk = pattern(32, 70), expected_sid = pattern(16, 71);
    TestRandom random(41);
    DtlsServer server(random);
    server.configure_psk(psk.data(), expected_sid);
    MiniClient c(0xFEFD, 0x00A8);
    server.receive(cv(c.record(22, 0, c.handshake(1, c.client_hello(expected_sid, {}, {0x00A8}, {})))), 0);
    CHECK(parse_records(one_datagram(server)).size() == 2 && server.suite() == 0x00A8);
    Bytes identity;
    put16(identity, 3);
    append(identity, str("bob"));
    server.receive(cv(c.record(22, 0, c.handshake(16, identity))), 1);
    CHECK(alert_of(server) == kAlertUnknownPskIdentity && server.failure());
  }
}

// ---- session resumption: the real client (TLS 1.2 against TlsServer, TLS 1.3 against vpntest::TlsServer) over an in-memory pipe ------------

// The far end of a StreamPipe, for a server that wants an ITcpSocket of its own (vpntest::TlsServer).
class PipePeer final : public ITcpSocket {
 public:
  explicit PipePeer(network::vpn::StreamPipe& pipe) : pipe_(pipe) {}
  TcpState state() const override { return TcpState::Established; }
  bool connect(Ipv4Address, uint16_t) override { return false; }
  bool listen(uint16_t) override { return false; }
  SharedPointer<ITcpSocket> accept() override { return SharedPointer<ITcpSocket>(); }
  uint32_t send(ConstByteView data) override { return pipe_.put(data) ? static_cast<uint32_t>(data.size()) : 0; }
  uint32_t receive(ByteView buffer) override { return pipe_.take(buffer); }
  uint32_t available() const override { return pipe_.waiting(); }
  uint32_t unsent_or_unacknowledged() const override { return 0; }
  bool is_connected() const override { return !aborted_; }
  bool peer_closed() const override { return false; }
  bool failed() const override { return false; }
  void close() override { aborted_ = true; }
  void abort() override { aborted_ = true; }
  uint16_t local_port() const override { return 0; }
  Ipv4Address remote_address() const override { return kAnyAddress; }
  uint16_t remote_port() const override { return 0; }

 private:
  network::vpn::StreamPipe& pipe_;
  bool aborted_ = false;
};

static const char* const kSessionName = "eap-server.example";

struct ResumeBed {
  vpntest::VpnBed bed;
  TestAllocator& alloc = bed.lan.alloc;
  TestRandom server_random{301}, client_random{302};
  uint8_t key[32] = {};
  Bytes cert;
  crypto::TrustStore trust{alloc};
  network::TlsSessionCache cache{alloc};
  TlsServerSessions server_sessions{server_random};
  ResumeBed() {
    cert = make_test_certificate(server_random, kHost, key);
    CHECK(trust.add(cv(cert)));
  }
  // The configuration of a TLS connection inside another protocol (EAP-TLS): no SNI name, the certificate checked by the caller afterwards.
  network::TlsConfig inner_config() {
    network::TlsConfig config;
    config.server_name = nullptr;
    config.session_name = kSessionName;
    config.skip_hostname_check = true;
    config.verify_certificates = false;
    config.random = &client_random;
    config.clock = fixed_clock;
    config.sessions = &cache;
    return config;
  }
  network::TlsConfig verified_config() {
    network::TlsConfig config;
    config.server_name = kHost;
    config.trust = &trust;
    config.verify_certificates = true;
    config.random = &client_random;
    config.clock = fixed_clock;
    config.sessions = &cache;
    return config;
  }
};

struct Result12 {
  bool connected = false, resumed = false, server_resumed = false, server_established = false, ticket_issued = false, ticket_offered = false;
  network::TlsError error = network::TlsError::None;
  size_t certificate_size = 0;
  bool exporter_matches = false, data_ok = false;
  Bytes offered_session_id;
};

// One TLS 1.2 connection. `mutate` may change the server's first flight (the ServerHello and what follows it in the same output).
static Result12 run12(ResumeBed& t, const network::TlsConfig& config, const std::function<void(TlsServer&)>& setup,
                      const std::function<void(Bytes&)>& mutate = nullptr) {
  Result12 result;
  TlsServer server(t.server_random, t.cert, t.key);
  server.sessions = &t.server_sessions;
  if (setup) setup(server);
  SharedPointer<network::vpn::StreamPipe> pipe = SharedPointer<network::vpn::StreamPipe>::make(t.alloc, t.alloc);
  CHECK(pipe && pipe->initialize());
  network::TlsConfig c = config;
  c.allow_tls13 = false;
  network::TlsSocket tls(t.bed.lan.a, t.alloc, c, SharedPointer<ITcpSocket>(pipe));
  bool first = true;
  int quiet = 0;
  for (int round = 0; round < 400 && quiet < 3; ++round) {
    const bool done = tls.is_connected() || tls.failed();
    uint8_t buffer[4096];
    bool moved = false;
    for (uint32_t n; (n = pipe->take(ByteView(buffer))) > 0;) server.receive(ConstByteView(buffer, n)), moved = true;
    Bytes out = server.take_output();
    if (!out.empty()) {
      if (first && mutate) mutate(out);
      first = false;
      CHECK(pipe->put(cv(out)));
      moved = true;
    }
    quiet = done && !moved ? quiet + 1 : 0;
  }
  result.connected = tls.is_connected();
  result.resumed = tls.resumed();
  result.error = tls.error();
  result.certificate_size = tls.server_certificate().size();
  result.server_resumed = server.resumed();
  result.server_established = server.established();
  result.ticket_issued = server.ticket_issued();
  result.ticket_offered = server.ticket_offered();
  result.offered_session_id = server.offered_session_id();
  if (result.connected && result.server_established) {
    // the exporter (RFC 5705) gives both ends the same keys: on a resumed session from the cached master secret and the new randoms
    const uint8_t context[3] = {7, 8, 9};
    uint8_t a[32], b[32];
    result.exporter_matches = tls.export_keying_material("EXPORTER_EAP_TLS_Key_Material", ConstByteView(context, 3), true, ByteView(a, 32)) &&
                              server.export_keying_material("EXPORTER_EAP_TLS_Key_Material", context, 3, true, b, 32) && memcmp(a, b, 32) == 0;
    // and data goes both ways under the new keys
    const Bytes ping = str("ping"), pong = str("pong");
    CHECK(tls.send(cv(ping)) == ping.size());
    uint8_t buffer[4096];
    for (uint32_t n; (n = pipe->take(ByteView(buffer))) > 0;) server.receive(ConstByteView(buffer, n));
    const bool ping_ok = server.take_application() == ping;
    CHECK(server.send_application(cv(pong)));
    CHECK(pipe->put(cv(server.take_output())));
    uint8_t got[16];
    const uint32_t n = tls.receive(ByteView(got, sizeof got));
    result.data_ok = ping_ok && Bytes(got, got + n) == pong;
  }
  return result;
}

static void test_tls12_session_id_resumption() {
  ResumeBed t;
  auto ids = [](TlsServer& s) { s.offer_session_ids = true; };
  const Result12 first = run12(t, t.inner_config(), ids);
  CHECK(first.connected && !first.resumed && !first.server_resumed && first.certificate_size == t.cert.size());
  CHECK(t.server_sessions.session_ids_issued == 1 && t.cache.count() == 1);
  for (int again = 0; again < 2; ++again) {   // a session ID is used as often as the server takes it
    const Result12 r = run12(t, t.inner_config(), ids);
    CHECK(r.connected && r.resumed && r.server_resumed);
    CHECK(r.certificate_size == 0);   // (no Certificate in an abbreviated handshake)
    CHECK(r.exporter_matches && r.data_ok);
    CHECK(r.offered_session_id.size() == 32 && t.server_sessions.by_id.count(r.offered_session_id) == 1);
  }
  CHECK(t.server_sessions.resumptions == 2 && t.server_sessions.full_handshakes == 1 && t.cache.count() == 1);

  // refused: a full handshake; the old session is dropped and the new one kept
  const Bytes old_id = run12(t, t.inner_config(), [](TlsServer& s) { s.offer_session_ids = true; s.refuse_resumption = true; }).offered_session_id;
  CHECK(t.server_sessions.full_handshakes == 2 && t.cache.count() == 1);
  const Result12 after = run12(t, t.inner_config(), ids);
  CHECK(after.connected && after.resumed && after.offered_session_id != old_id);

  // no name to keep sessions under: nothing is kept
  ResumeBed u;
  network::TlsConfig nameless = u.inner_config();
  nameless.session_name = nullptr;
  CHECK(run12(u, nameless, ids).connected && u.cache.count() == 0);
  CHECK(!run12(u, nameless, ids).resumed && u.server_sessions.resumptions == 0);
}

static void test_tls12_ticket_resumption() {
  ResumeBed t;
  auto tickets = [](TlsServer& s) { s.issue_tickets = true; };
  const Result12 first = run12(t, t.inner_config(), tickets);
  CHECK(first.connected && !first.resumed && first.ticket_issued && !first.ticket_offered && t.cache.count() == 1);
  for (int again = 0; again < 3; ++again) {   // each resumption renews the ticket, which is used once
    const Result12 r = run12(t, t.inner_config(), tickets);
    CHECK(r.connected && r.resumed && r.server_resumed && r.ticket_offered && r.ticket_issued);
    CHECK(r.certificate_size == 0 && r.exporter_matches && r.data_ok);
    CHECK(r.offered_session_id.size() == 32);   // (a random session ID goes with the ticket: RFC 5077 3.4)
    CHECK(t.cache.count() == 1);
  }
  CHECK(t.server_sessions.resumptions == 3 && t.server_sessions.full_handshakes == 1);

  // the server refuses the ticket: a full handshake with a new ticket
  const Result12 refused = run12(t, t.inner_config(), [](TlsServer& s) { s.issue_tickets = true; s.refuse_resumption = true; });
  CHECK(refused.connected && !refused.resumed && refused.ticket_offered && refused.ticket_issued && refused.certificate_size == t.cert.size());
  CHECK(t.cache.count() == 1);

  // a ticket damaged in the cache does not open at the server: a full handshake
  {
    network::TlsTicket kept;
    CHECK(t.cache.take_tls12(kSessionName, t.bed.lan.a.now_ms(), &kept) && kept.ticket_length > 20);
    kept.ticket[20] ^= 0x40;
    CHECK(t.cache.store(kept));
    const int refused_before = t.server_sessions.tickets_refused;
    const Result12 r = run12(t, t.inner_config(), tickets);
    CHECK(r.connected && !r.resumed && t.server_sessions.tickets_refused == refused_before + 1);
  }

  // what the caller does when the server refuses the resumed session at a layer above TLS: forget it
  CHECK(run12(t, t.inner_config(), tickets).resumed);
  t.cache.forget(kSessionName);
  CHECK(t.cache.count() == 0);
  CHECK(!run12(t, t.inner_config(), tickets).resumed);
}

static void test_tls12_resumption_rules() {
  // RFC 7627 5.3: the server drops the extended master secret on resumption: the client aborts
  {
    ResumeBed t;
    CHECK(run12(t, t.inner_config(), [](TlsServer& s) { s.offer_session_ids = true; }).connected);
    const Result12 r = run12(t, t.inner_config(), [](TlsServer& s) { s.offer_session_ids = true; s.drop_ems_on_resumption = true; });
    CHECK(!r.connected && !r.resumed && r.server_resumed && !r.server_established);
  }
  // a session without an extended master secret is not kept (and so never offered: RFC 7627 5.3)
  {
    ResumeBed t;
    const Result12 r = run12(t, t.inner_config(), [](TlsServer& s) { s.offer_session_ids = true; s.issue_tickets = true; s.offer_ems = false; });
    CHECK(r.connected && r.ticket_issued && t.cache.count() == 0);
    network::TlsConfig strict = t.inner_config();
    strict.require_extended_master_secret = true;
    CHECK(!run12(t, strict, [](TlsServer& s) { s.offer_ems = false; }).connected);   // (and refused outright when it is required)
  }
  // the server resumes with another cipher suite, or another version: refused
  for (int which = 0; which < 2; ++which) {
    ResumeBed t;
    CHECK(run12(t, t.inner_config(), [](TlsServer& s) { s.issue_tickets = true; }).connected);
    const Result12 r = run12(t, t.inner_config(), [&](TlsServer& s) {
      s.issue_tickets = true;
      if (which == 0) s.resumption_suite = 0xC02F;
      else s.resumption_version = 0x0302;
    });
    CHECK(!r.connected && !r.resumed && r.server_resumed);
  }
  // a damaged NewSessionTicket fails the handshake (it is covered by the Finished messages, and decoded strictly)
  {
    ResumeBed t;
    const Result12 r = run12(t, t.inner_config(), [](TlsServer& s) { s.issue_tickets = true; s.truncate_new_session_ticket = true; });
    CHECK(!r.connected && r.error == network::TlsError::Protocol && t.cache.count() == 0);
  }
  // a session made without checking the certificate is not resumed by a connection that checks it; one that checked it is
  {
    ResumeBed t;
    network::TlsConfig unchecked = t.verified_config();
    unchecked.verify_certificates = false;
    CHECK(run12(t, unchecked, [](TlsServer& s) { s.offer_session_ids = true; }).connected && t.cache.count() == 1);
    const Result12 checked = run12(t, t.verified_config(), [](TlsServer& s) { s.offer_session_ids = true; });
    CHECK(checked.connected && !checked.resumed && checked.certificate_size == t.cert.size());
    const Result12 again = run12(t, t.verified_config(), [](TlsServer& s) { s.offer_session_ids = true; });
    CHECK(again.connected && again.resumed && again.certificate_size == 0 && again.exporter_matches);
  }
  // a TLS 1.2 session is not offered when TLS 1.2 is not allowed (the 1.3 server would have nothing to do with it anyway)
  {
    ResumeBed t;
    CHECK(run12(t, t.inner_config(), [](TlsServer& s) { s.offer_session_ids = true; }).connected);
    network::TlsTicket kept;
    CHECK(t.cache.take_tls12(kSessionName, t.bed.lan.a.now_ms(), &kept) && kept.version == 0x0303 && kept.extended_master_secret && kept.psk_length == 48);
    network::TlsTicket out;
    CHECK(!t.cache.take(kSessionName, false, t.bed.lan.a.now_ms(), &out));   // (TLS 1.3 tickets and TLS 1.2 sessions are kept apart)
  }
}

// The server's resumed ServerHello cut short at every length, and bit flips over its first flight: the client never connects, never crashes.
static void test_tls12_damaged_server_hello() {
  ResumeBed t;
  auto tickets = [](TlsServer& s) { s.issue_tickets = true; s.offer_session_ids = true; };
  CHECK(run12(t, t.inner_config(), tickets).connected);
  size_t hello_length = 0;
  {   // (how long the resumed ServerHello is)
    const Result12 r = run12(t, t.inner_config(), tickets, [&](Bytes& out) {
      if (out.size() > 9 && out[0] == 22 && out[5] == 2) hello_length = static_cast<size_t>(out[6]) << 16 | out[7] << 8 | out[8];
    });
    CHECK(r.resumed && hello_length > 40);
  }
  int refused = 0, tried = 0;
  for (size_t cut = 0; cut < hello_length; cut += 3) {
    const Result12 r = run12(t, t.inner_config(), tickets, [&](Bytes& out) {
      // the first record holds the ServerHello first: shorten that message (and the record) to `cut` bytes of body
      const size_t record = static_cast<size_t>(out[3]) << 8 | out[4];
      Bytes rebuilt{22, 3, 3};
      Bytes body{2};
      put24(body, cut);
      append(body, out.data() + 9, cut);
      append(body, out.data() + 9 + hello_length, record - 4 - hello_length);   // (whatever else the record carried)
      put16(rebuilt, body.size());
      append(rebuilt, body);
      append(rebuilt, out.data() + 5 + record, out.size() - 5 - record);
      out = rebuilt;
    });
    ++tried;
    refused += !r.connected;
    if (r.connected) fprintf(stderr, "ServerHello cut to %zu bytes was accepted\n", cut);
    if (t.cache.count() == 0) CHECK(run12(t, t.inner_config(), tickets).connected);   // (a session for the next try)
  }
  CHECK(refused == tried);
  refused = tried = 0;
  for (size_t at = 5; at < 9 + hello_length + 40; at += 2) {
    const Result12 r = run12(t, t.inner_config(), tickets, [&](Bytes& out) {
      if (at < out.size()) out[at] ^= static_cast<uint8_t>(1u << (at % 8));
    });
    ++tried;
    refused += !r.connected;
    if (r.connected) fprintf(stderr, "a bit flip at %zu was accepted\n", at);
    if (t.cache.count() == 0) CHECK(run12(t, t.inner_config(), tickets).connected);
  }
  CHECK(refused == tried);
}

// ---- TLS 1.3 PSK resumption against vpntest::TlsServer

struct Result13 {
  bool connected = false, resumed = false, server_resumed = false, exporter_matches = false;
  size_t certificate_size = 0;
};

static Result13 run13(ResumeBed& t, const vpntest::TestPki& pki, vpntest::Tls13Tickets& tickets, const network::TlsConfig& config,
                      const std::function<void(vpntest::TlsServer&)>& setup) {
  Result13 result;
  SharedPointer<network::vpn::StreamPipe> pipe = SharedPointer<network::vpn::StreamPipe>::make(t.alloc, t.alloc);
  CHECK(pipe && pipe->initialize());
  vpntest::TlsServer server;
  server.tcp = SharedPointer<ITcpSocket>::make_as<PipePeer>(t.alloc, *pipe);
  server.pki = &pki;
  server.random = &t.server_random;
  server.send_ticket = true;
  server.tickets = &tickets;
  if (setup) setup(server);
  network::TlsConfig c = config;
  c.allow_tls12 = false;
  network::TlsSocket tls(t.bed.lan.a, t.alloc, c, SharedPointer<ITcpSocket>(pipe));
  for (int round = 0; round < 200; ++round) {
    (void)tls.is_connected();
    server.poll();
    (void)tls.available();   // (the NewSessionTicket after the handshake)
  }
  result.connected = tls.is_connected();
  result.resumed = tls.resumed();
  result.server_resumed = server.resumed;
  result.certificate_size = tls.server_certificate().size();
  if (result.connected && server.state == vpntest::TlsServer::State::Open) {
    const std::vector<uint8_t> context = {1, 2, 3};
    uint8_t ours[32];
    result.exporter_matches = tls.export_keying_material("EXPORTER_EAP_TLS", ConstByteView(context.data(), 3), true, ByteView(ours, 32)) &&
                              server.export_keying_material("EXPORTER_EAP_TLS", context, 32) == std::vector<uint8_t>(ours, ours + 32);
  }
  return result;
}

static void test_tls13_psk_resumption() {
  ResumeBed t;
  vpntest::TestPki pki;
  pki.make(kHost, t.server_random);
  vpntest::Tls13Tickets tickets;
  // the inner-socket configuration: no SNI, kept under session_name
  const Result13 first = run13(t, pki, tickets, t.inner_config(), nullptr);
  CHECK(first.connected && !first.resumed && first.certificate_size == pki.server_der.size() && tickets.issued == 1 && t.cache.count() == 1);
  for (int again = 0; again < 2; ++again) {
    const Result13 r = run13(t, pki, tickets, t.inner_config(), nullptr);
    CHECK(r.connected && r.resumed && r.server_resumed && r.certificate_size == 0 && r.exporter_matches);
  }
  CHECK(tickets.resumptions == 2 && t.cache.count() == 1);
  // refused: a full handshake (with the certificate), and a new ticket
  const Result13 refused = run13(t, pki, tickets, t.inner_config(), [](vpntest::TlsServer& s) { s.refuse_resumption = true; });
  CHECK(refused.connected && !refused.resumed && refused.certificate_size == pki.server_der.size() && t.cache.count() == 1);
  // a damaged PSK makes a wrong binder: the server refuses the handshake, nothing crashes
  {
    network::TlsTicket kept;
    CHECK(t.cache.take(kSessionName, false, t.bed.lan.a.now_ms(), &kept));
    kept.psk[0] ^= 1;
    CHECK(t.cache.store(kept));
    const Result13 r = run13(t, pki, tickets, t.inner_config(), nullptr);
    CHECK(!r.connected && !r.resumed);
  }
  // with the certificate checked (SNI name and a trust store): the first connection checks it, the resumed one is accepted without it
  {
    crypto::TrustStore trust(t.alloc);
    CHECK(trust.add(ConstByteView(pki.ca_der.data(), pki.ca_der.size())));
    network::TlsConfig checked = t.verified_config();
    checked.trust = &trust;
    const Result13 a = run13(t, pki, tickets, checked, nullptr);
    CHECK(a.connected && !a.resumed && a.certificate_size == pki.server_der.size());
    const Result13 b = run13(t, pki, tickets, checked, nullptr);
    CHECK(b.connected && b.resumed && b.certificate_size == 0 && b.exporter_matches);
    // a ticket from a connection that did not check the certificate is not used by one that does
    network::TlsConfig unchecked = checked;
    unchecked.verify_certificates = false;
    CHECK(run13(t, pki, tickets, unchecked, nullptr).connected);
    t.cache.forget_tls12(kHost);   // (no effect on TLS 1.3 tickets)
    const Result13 c = run13(t, pki, tickets, checked, nullptr);
    CHECK(c.connected && !c.resumed && c.certificate_size == pki.server_der.size());
  }
}

int main() {
  test_certificate();
  test_prf();
  test_tls_hand_built();
  test_tls_with_client(true, false);
  test_tls_with_client(false, false);
  test_tls_with_client(true, true);
  test_dtls09_resume();
  test_dtls12_resume_gcm();
  test_dtls_psk();
  test_dtls_rejections();
  test_tls12_session_id_resumption();
  test_tls12_ticket_resumption();
  test_tls12_resumption_rules();
  test_tls12_damaged_server_hello();
  test_tls13_psk_resumption();
  if (g_failures) {
    fprintf(stderr, "OpenConnectTestTlsSelfTest: %d failure(s)\n", g_failures);
    return 1;
  }
  printf("OpenConnectTestTlsSelfTest: all passed\n");
  return 0;
}
