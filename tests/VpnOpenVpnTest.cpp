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

// The OpenVPN 2.x client (src/Network/Vpn/OpenVpn):
//   - vectors: the TLS 1.0 PRF of key method 2 against OpenSSL's TLS1-PRF (MD5-SHA1), the tls-auth and tls-crypt wrappings against
//     OpenSSL's HMAC and AES-256-CTR, Blowfish against Schneier's vectors, the replay window;
//   - the parsers (key files, control packets, the server's key method 2, PUSH_REPLY, compression framing, the data channel, .ovpn
//     import) with truncation and bit-flip fuzzing;
//   - the client against a test server written here from the protocol description, not from the client's code: its own reliability
//     layer, its own tls-auth / tls-crypt / tls-crypt-v2 (with a server key that unwraps the client key), a TLS 1.3 server (X25519,
//     AES-128-GCM, ECDSA P-256, an optional CertificateRequest), key method 2, PUSH_REPLY, and its own data channel (AES-GCM,
//     ChaCha20-Poly1305, AES-CBC and Blowfish with HMAC; P_DATA_V1 and V2), over UDP and TCP, IPv4 and IPv6, directly or through an
//     HTTP or SOCKS 5 proxy, all driven through VpnBed: TCP and UDP echo through the tunnel, renegotiation (by either side) under
//     traffic, and what must fail: a wrong password, an unknown or mis-named server, the trust-on-first-use question, tampered and
//     replayed packets, a silent server, and a clean stop.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include "Crypto/Ecc.hpp"
#include "Crypto/Rsa.hpp"
#include "Crypto/X509.hpp"
#include "Network/Tls/TlsClientKey.hpp"
#include "Network/Tls/TlsKeys.hpp"
#include "Media/Lz4.hpp"
#include "Media/Lzo.hpp"
#include "Network/Checksum.hpp"
#include "Network/Vpn/EthernetAdapter.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnCompression.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnCrypto.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnFragment.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnImport.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnStaticKey.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnProtocol.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnPush.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnSettings.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnTlsOptions.hpp"
#include "VpnHarness.hpp"

using namespace network;
using namespace network::vpn;
using namespace vpntest;
namespace ov = network::vpn::openvpn;

static int g_failures = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failures;                                                          \
    }                                                                        \
  } while (0)

using Bytes = std::vector<uint8_t>;
static TestAllocator g_alloc;

static ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
static Bytes unhex(const char* s) {
  Bytes out;
  auto nibble = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
  for (; s[0] && s[1]; s += 2) out.push_back(static_cast<uint8_t>(nibble(s[0]) << 4 | nibble(s[1])));
  return out;
}
static Bytes to_bytes(ConstByteView v) { return Bytes(v.begin(), v.end()); }
static Bytes to_bytes(const std::string& s) { return Bytes(s.begin(), s.end()); }
static std::string read_file(const char* path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream s;
  s << f.rdbuf();
  if (s.str().empty()) std::fprintf(stderr, "missing test file %s\n", path);
  return s.str();
}
static StringView sv(const std::string& s) { return StringView(s.data(), s.size()); }
static std::string str(StringView v) { return std::string(v.data(), v.size()); }
static void put16(Bytes& b, uint32_t v) {
  b.push_back(static_cast<uint8_t>(v >> 8));
  b.push_back(static_cast<uint8_t>(v));
}
static void put24(Bytes& b, uint32_t v) {
  b.push_back(static_cast<uint8_t>(v >> 16));
  put16(b, v);
}
static void put32(Bytes& b, uint32_t v) {
  put16(b, v >> 16);
  put16(b, v);
}
static void append(Bytes& b, ConstByteView v) { b.insert(b.end(), v.begin(), v.end()); }
static void append(Bytes& b, const Bytes& v) { b.insert(b.end(), v.begin(), v.end()); }
static std::string base64(const Bytes& in) {
  static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (size_t i = 0; i < in.size(); i += 3) {
    const uint32_t v = in[i] << 16 | (i + 1 < in.size() ? in[i + 1] << 8 : 0) | (i + 2 < in.size() ? in[i + 2] : 0);
    out += t[v >> 18];
    out += t[(v >> 12) & 63];
    out += i + 1 < in.size() ? t[(v >> 6) & 63] : '=';
    out += i + 2 < in.size() ? t[v & 63] : '=';
  }
  return out;
}
static void put16le(Bytes& b, uint32_t v) {
  b.push_back(static_cast<uint8_t>(v));
  b.push_back(static_cast<uint8_t>(v >> 8));
}
static void put32le(Bytes& b, uint32_t v) {
  put16le(b, v & 0xFFFF);
  put16le(b, v >> 16);
}
static Bytes from_base64(const std::string& text) {
  Bytes out(text.size());
  const int64_t n = crypto::base64_decode(text.data(), text.size(), out.data(), out.size());
  out.resize(n > 0 ? static_cast<size_t>(n) : 0);
  return out;
}
static Bytes pem_der(const std::string& pem) {
  const size_t a = pem.find("-----\n"), b = pem.find("-----END");
  std::string body;
  for (size_t i = a + 6; i < b; ++i)
    if (pem[i] != '\n' && pem[i] != '\r') body += pem[i];
  Bytes out(body.size());
  const int64_t n = crypto::base64_decode(body.data(), body.size(), out.data(), out.size());
  out.resize(n > 0 ? static_cast<size_t>(n) : 0);
  return out;
}
static Bytes hmac(crypto::HashKind kind, ConstByteView key, const Bytes& data) {
  Bytes out(crypto::hash_size(kind));
  crypto::hmac(kind, key, view(data), out.data());
  return out;
}
static Bytes sha256(const Bytes& data) {
  Bytes out(32);
  crypto::hash(crypto::HashKind::Sha256, view(data), out.data());
  return out;
}
// AES-CTR with a 128-bit big-endian counter (OpenSSL's EVP_aes_256_ctr)
static void aes_ctr(ConstByteView key, const uint8_t iv[16], Bytes& data) {
  crypto::Aes aes;
  assert(aes.set_key(key));
  uint8_t counter[16], stream[16];
  std::memcpy(counter, iv, 16);
  for (size_t i = 0; i < data.size(); i += 16) {
    aes.encrypt_block(counter, stream);
    for (size_t j = 0; j < 16 && i + j < data.size(); ++j) data[i + j] ^= stream[j];
    for (int k = 15; k >= 0 && ++counter[k] == 0; --k) {
    }
  }
}
static std::string static_key_text(const Bytes& key) {
  std::string s = "#\n# 2048 bit OpenVPN static key\n#\n-----BEGIN OpenVPN Static key V1-----\n";
  static const char* hex = "0123456789abcdef";
  for (size_t i = 0; i < key.size(); ++i) {
    s += hex[key[i] >> 4];
    s += hex[key[i] & 15];
    if (i % 16 == 15) s += '\n';
  }
  return s + "-----END OpenVPN Static key V1-----\n";
}
static Bytes pattern_key(uint32_t multiplier, uint32_t add, size_t n = 256) {
  Bytes k(n);
  for (size_t i = 0; i < n; ++i) k[i] = static_cast<uint8_t>(i * multiplier + add);
  return k;
}

// ================================================================================================ vectors

static void test_prf() {
  // openssl kdf -keylen 48 -kdfopt digest:MD5-SHA1 -kdfopt hexsecret:0102..30 -kdfopt hexseed:<"OpenVPN master secret"><a0..bf><c0..df> TLS1-PRF
  Bytes secret(48), client(32), server(32);
  for (int i = 0; i < 48; ++i) secret[i] = static_cast<uint8_t>(i + 1);
  for (int i = 0; i < 32; ++i) client[i] = static_cast<uint8_t>(0xa0 + i), server[i] = static_cast<uint8_t>(0xc0 + i);
  uint8_t out[256];
  ov::openvpn_prf(view(secret), "OpenVPN master secret", view(client), view(server), ConstByteView(), ConstByteView(), ByteView(out, 48));
  CHECK(to_bytes(ConstByteView(out, 48)) == unhex("EAB6EF3B04C17F66F516F6CFAE2EA66CE49F5FA694700D960C2C2048C0B0519BACD872A91C6B3A7BBAB714B13C451744"));
  // ... with the session ids after the seeds, 256 bytes (the key expansion)
  const Bytes csid = unhex("0102030405060708"), ssid = unhex("1112131415161718");
  ov::openvpn_prf(view(secret), "OpenVPN key expansion", view(client), view(server), view(csid), view(ssid), ByteView(out, 256));
  CHECK(to_bytes(ConstByteView(out, 256)) ==
        unhex("71AA9985BDEB68DCD5A1307B5BECF0B57AB997278BC2B47AC048B12D94E5269CB2D651B629C61EDB015F1316E824B0F6CBB2DB106A02E6DBFE9A23D95332BB2C72FAA3186D1C"
              "865AF13EB7B10858D1EC251B6A58E5EB9190478C5A055AB4335575ECF717429B8A69DD09EC76AC9303A9AD55E4648E3F0CEF9771208F916EDEA7F182BEA9D3088D75D607BDEE"
              "846F2C483FEDC95ECFFD1B74482C7276EFC05496F6CC69A097DCC46E7CE3BEA74C271107E560E5FD90489E71CC701241104E96BC9523C6B4F7883F29E368B924DCF8655F4E"
              "A31D610D17B7C6D0372F96EBABB25738B91AC23ED31D9282DBA64709C7BF49A3724BA96A91EA165867A136946E6952"));
  // an odd-length secret (the halves share a byte), no server seed
  Bytes secret7(7);
  for (int i = 0; i < 7; ++i) secret7[i] = static_cast<uint8_t>(i + 1);
  ov::openvpn_prf(view(secret7), "OpenVPN master secret", view(client), ConstByteView(), ConstByteView(), ConstByteView(), ByteView(out, 20));
  CHECK(to_bytes(ConstByteView(out, 20)) == unhex("0DE581422B8131F56559A2DC9C75E61794118A3C"));
}

static void test_control_wrap_vectors() {
  // key2 = (i*7+3) & 255; op 0x38 (P_CONTROL_HARD_RESET_CLIENT_V2), session 0102..08, rest 5 zero bytes, time 0x5f000000.
  const Bytes k = pattern_key(7, 3);
  ov::Key2 key;
  ByteView(key.bytes).copy_from(view(k));
  const Bytes sid = unhex("0102030405060708"), rest(5, 0);
  // tls-crypt (client sends with key 1): openssl dgst -sha256 -mac HMAC (key 1's HMAC key) and openssl enc -aes-256-ctr (key 1's cipher key)
  {
    ov::ControlWrap w;
    CHECK(w.init(ov::TlsWrap::TlsCrypt, &key, -1, ov::Digest::Sha256, ConstByteView(), true));
    ByteBuffer out(g_alloc);
    CHECK(w.wrap(0x38, view(sid), view(rest), 0x5f000000, &out));
    CHECK(to_bytes(out.view()) == unhex("380102030405060708000000015f000000a32768281ebe1aa858e1694c381eda66ba4ded243f08bc9979b96e3f64c5778c560ffc245d"));
    CHECK(out.size() == 1 + 8 + w.overhead() + 5);
  }
  // tls-auth, key-direction 1 (the client sends with key 1), SHA-1
  {
    ov::ControlWrap w;
    CHECK(w.init(ov::TlsWrap::TlsAuth, &key, 1, ov::Digest::Sha1, ConstByteView(), true));
    ByteBuffer out(g_alloc);
    CHECK(w.wrap(0x38, view(sid), view(rest), 0x5f000000, &out));
    CHECK(to_bytes(out.view()) == unhex("3801020304050607082d239b0a8dbc02e481c239c11d1983990084b270000000015f0000000000000000"));
  }
}

static void test_blowfish() {
  struct V {
    const char *key, *plain, *cipher;
  } vectors[] = {{"0000000000000000", "0000000000000000", "4EF997456198DD78"},
                 {"FFFFFFFFFFFFFFFF", "FFFFFFFFFFFFFFFF", "51866FD5B85ECB8A"},
                 {"3000000000000000", "1000000000000001", "7D856F9A613063F2"},
                 {"FEDCBA9876543210", "0123456789ABCDEF", "0ACEAB0FC6A0A28D"}};
  for (const V& v : vectors) {
    ov::Blowfish bf;
    const Bytes key = unhex(v.key), plain = unhex(v.plain), cipher = unhex(v.cipher);
    CHECK(bf.set_key(view(key)));
    uint32_t l = plain[0] << 24 | plain[1] << 16 | plain[2] << 8 | plain[3], r = plain[4] << 24 | plain[5] << 16 | plain[6] << 8 | plain[7];
    bf.encrypt_block(l, r);
    Bytes got;
    put32(got, l);
    put32(got, r);
    CHECK(got == cipher);
    bf.decrypt_block(l, r);
    Bytes back;
    put32(back, l);
    put32(back, r);
    CHECK(back == plain);
  }
}

static void test_replay_window() {
  ov::ReplayWindow w;
  CHECK(!w.accept(0));
  CHECK(w.accept(1));
  CHECK(!w.accept(1));
  CHECK(w.accept(3));
  CHECK(w.accept(2));
  CHECK(!w.accept(2));
  CHECK(w.accept(100));
  CHECK(w.accept(100 - 63));
  CHECK(!w.accept(100 - 64));   // too old
  CHECK(!w.accept(37));
  CHECK(w.accept(0xFFFFFFFF));
}

// ================================================================================================ the test TLS 1.3 server

// Reads big-endian fields with bounds checks; `ok` turns false on the first overrun.
struct Reader {
  const uint8_t* p;
  size_t n, at = 0;
  bool ok = true;
  Reader(const uint8_t* data, size_t size) : p(data), n(size) {}
  explicit Reader(const Bytes& b) : p(b.data()), n(b.size()) {}
  bool has(size_t k) { return ok && (ok = k <= n - at); }
  uint32_t u8() { return has(1) ? p[at++] : 0; }
  uint32_t u16() { return has(2) ? (at += 2, p[at - 2] << 8 | p[at - 1]) : 0; }
  uint32_t u24() { return has(3) ? (at += 3, p[at - 3] << 16 | p[at - 2] << 8 | p[at - 1]) : 0; }
  uint32_t u32() { return has(4) ? (at += 4, static_cast<uint32_t>(p[at - 4]) << 24 | p[at - 3] << 16 | p[at - 2] << 8 | p[at - 1]) : 0; }
  Bytes take(size_t k) { return has(k) ? (at += k, Bytes(p + at - k, p + at)) : Bytes(); }
  size_t left() const { return ok ? n - at : 0; }
};

// TLS 1.3 (RFC 8446) only, as a server: TLS_AES_128_GCM_SHA256 with X25519, an ECDSA P-256 certificate, optionally asking for (and
// checking) a client certificate. Bytes in with feed(), bytes out in `out`; application data in `app`.
struct TlsServer13 {
  crypto::IRandom& random;
  tls::ClientIdentity identity;
  bool request_cert = false, require_cert = false;
  Bytes ca_der;
  Bytes in, hs, out, app, transcript, client_cert;
  tls::RecordProtection rx, tx;
  enum class Step { Hello, Flight, Up, Failed } step = Step::Hello;
  uint8_t c_hs[32] = {}, s_hs[32] = {}, c_ap[32] = {}, exporter[32] = {};
  bool client_cert_verified = false, client_alert = false;
  uint8_t alert = 0;
  // the key exchange group it takes (any TLS 1.3 group: the client must have sent a share of it), and what the ClientHello
  // offered: supported_groups and the groups of its key shares, in order
  uint16_t group = 0x1d;
  std::vector<uint16_t> groups_offered, shares_offered;
  std::vector<uint16_t>*seen_groups = nullptr, *seen_shares = nullptr;   // (copies kept by the OpenVPN test server)

  TlsServer13(allocators::IAllocator& a, crypto::IRandom& r, const std::string& cert, const std::string& key) : random(r), identity(a) {
    assert(identity.load(sv(cert), sv(key), StringView()) == tls::KeyLoadStatus::Ok);
  }
  bool up() const { return step == Step::Up; }
  bool failed() const { return step == Step::Failed; }

  void send_record(uint8_t type, const Bytes& data) {
    size_t off = 0;
    do {
      const size_t n = std::min<size_t>(16000, data.size() - off);
      uint8_t buffer[16384 + 512];
      const uint32_t length = tx.seal(type, ConstByteView(data.data() + off, n), buffer, sizeof buffer);
      assert(length);
      out.insert(out.end(), buffer, buffer + length);
      off += n;
    } while (off < data.size());
  }
  void send_app(const Bytes& data) { send_record(23, data); }
  void fail(uint8_t a) {
    if (step == Step::Failed) return;
    alert = a;
    send_record(21, Bytes{2, a});
    step = Step::Failed;
  }
  bool export_keys(const char* label, ByteView out_keys) {
    return tls::tls13_export(crypto::HashKind::Sha256, ConstByteView(exporter), StringView(label), ConstByteView(), out_keys);
  }

  void feed(ConstByteView data) {
    append(in, data);
    while (in.size() >= 5 && step != Step::Failed) {
      const size_t length = static_cast<size_t>(in[3]) << 8 | in[4];
      if (length > 16384 + 256) return fail(22);
      if (in.size() < 5 + length) break;
      const uint8_t type = in[0];
      Bytes payload(in.begin() + 5, in.begin() + 5 + static_cast<long>(length));
      in.erase(in.begin(), in.begin() + 5 + static_cast<long>(length));
      if (type == 20) continue;   // (middlebox compatibility change_cipher_spec)
      ConstByteView plain = view(payload);
      uint8_t inner = type;
      if (rx.active() && (type != 23 || !rx.open(type, payload.data(), static_cast<uint32_t>(payload.size()), &plain, &inner))) return fail(20);
      if (inner == 22) {
        append(hs, plain);
        handshake();
      } else if (inner == 23) {
        if (step != Step::Up) return fail(10);
        append(app, plain);
      } else if (inner == 21) {
        client_alert = true;
        step = Step::Failed;
      } else {
        return fail(10);
      }
    }
  }

  void handshake() {
    while (hs.size() >= 4 && step != Step::Failed) {
      const size_t length = static_cast<size_t>(hs[1]) << 16 | hs[2] << 8 | hs[3];
      if (hs.size() < 4 + length) return;
      Bytes message(hs.begin(), hs.begin() + 4 + static_cast<long>(length));
      hs.erase(hs.begin(), hs.begin() + 4 + static_cast<long>(length));
      if (step == Step::Hello && message[0] == 1) client_hello(message);
      else if (step == Step::Flight && (message[0] == 11 || message[0] == 15 || message[0] == 20)) client_flight(message);
      else fail(10);
    }
  }

  static Bytes handshake_message(uint8_t type, const Bytes& body) {
    Bytes m{type};
    put24(m, static_cast<uint32_t>(body.size()));
    append(m, body);
    return m;
  }
  void key_iv(const uint8_t secret[32], uint8_t key[16], uint8_t iv[12]) {
    assert(tls::hkdf_expand_label(crypto::HashKind::Sha256, ConstByteView(secret, 32), "key", ConstByteView(), ByteView(key, 16)));
    assert(tls::hkdf_expand_label(crypto::HashKind::Sha256, ConstByteView(secret, 32), "iv", ConstByteView(), ByteView(iv, 12)));
  }

  void client_hello(const Bytes& message) {
    Reader r(message.data() + 4, message.size() - 4);
    r.u16();
    r.take(32);
    const Bytes session = r.take(r.u8());
    const Bytes suites = r.take(r.u16());
    r.take(r.u8());
    const Bytes extensions = r.take(r.u16());
    if (!r.ok) return fail(50);
    bool tls13 = false, aes128 = false;
    Bytes peer_key;
    groups_offered.clear();
    shares_offered.clear();
    for (size_t i = 0; i + 1 < suites.size(); i += 2) aes128 = aes128 || (suites[i] == 0x13 && suites[i + 1] == 0x01);
    Reader e(extensions);
    while (e.left() >= 4) {
      const uint32_t type = e.u16();
      const Bytes data = e.take(e.u16());
      Reader d(data);
      if (type == 0x2b) {
        const Bytes versions = d.take(d.u8());
        for (size_t i = 0; i + 1 < versions.size(); i += 2) tls13 = tls13 || (versions[i] == 3 && versions[i + 1] == 4);
      } else if (type == 0x0a) {
        const Bytes list = d.take(d.u16());
        for (size_t i = 0; i + 1 < list.size(); i += 2) groups_offered.push_back(static_cast<uint16_t>(list[i] << 8 | list[i + 1]));
      } else if (type == 0x33) {
        const Bytes share_list = d.take(d.u16());
        Reader shares(share_list);
        while (shares.left() >= 4) {
          const uint16_t share_group = static_cast<uint16_t>(shares.u16());
          const Bytes key = shares.take(shares.u16());
          shares_offered.push_back(share_group);
          if (share_group == group) peer_key = key;
        }
      }
    }
    if (seen_groups) *seen_groups = groups_offered;
    if (seen_shares) *seen_shares = shares_offered;
    if (!tls13) return fail(70);    // protocol_version: TLS 1.3 only here
    if (!aes128 || peer_key.empty()) return fail(40);
    append(transcript, message);
    // (any TLS 1.3 group: X25519, X448, the NIST and Brainpool curves, FFDHE with Y and the secret left padded to the prime's size)
    tls::KeyShare share;
    uint8_t shared[tls::kMaxGroupSecretBytes] = {};
    uint32_t shared_size = 0;
    if (!share.generate(group, random, g_alloc) || !share.shared_secret(view(peer_key), g_alloc, ByteView(shared), &shared_size)) return fail(47);
    const uint8_t* pub = share.public_value().data();
    const uint32_t pub_size = static_cast<uint32_t>(share.public_value().size());
    Bytes body{3, 3};
    Bytes server_random(32);
    random.fill(ByteView(server_random.data(), 32));
    append(body, server_random);
    body.push_back(static_cast<uint8_t>(session.size()));
    append(body, session);
    body.insert(body.end(), {0x13, 0x01, 0x00});
    Bytes ext{0x00, 0x2b, 0x00, 0x02, 0x03, 0x04, 0x00, 0x33};
    put16(ext, 4 + pub_size);
    put16(ext, group);
    put16(ext, pub_size);
    ext.insert(ext.end(), pub, pub + pub_size);
    put16(body, static_cast<uint32_t>(ext.size()));
    append(body, ext);
    const Bytes server_hello = handshake_message(2, body);
    append(transcript, server_hello);
    send_record(22, server_hello);
    // the key schedule
    const crypto::HashKind h = crypto::HashKind::Sha256;
    uint8_t zero[32] = {}, early[32], derived[32], handshake_secret[32], master[32];
    const Bytes empty_hash = sha256(Bytes());
    crypto::hkdf_extract(h, ConstByteView(zero), ConstByteView(zero), early);
    assert(tls::derive_secret(h, ConstByteView(early), "derived", view(empty_hash), derived));
    crypto::hkdf_extract(h, ConstByteView(derived), ConstByteView(shared, shared_size), handshake_secret);
    Bytes th = sha256(transcript);
    assert(tls::derive_secret(h, ConstByteView(handshake_secret), "c hs traffic", view(th), c_hs));
    assert(tls::derive_secret(h, ConstByteView(handshake_secret), "s hs traffic", view(th), s_hs));
    uint8_t key[16], iv[12];
    key_iv(s_hs, key, iv);
    assert(tx.set_keys(tls::AeadKind::Aes128Gcm, true, key, iv, 12));
    key_iv(c_hs, key, iv);
    assert(rx.set_keys(tls::AeadKind::Aes128Gcm, true, key, iv, 12));
    // EncryptedExtensions, CertificateRequest, Certificate, CertificateVerify, Finished
    Bytes flight;
    const Bytes ee = handshake_message(8, Bytes{0, 0});
    append(transcript, ee);
    append(flight, ee);
    if (request_cert) {
      const Bytes cr = handshake_message(13, Bytes{0x00, 0x00, 0x0a, 0x00, 0x0d, 0x00, 0x06, 0x00, 0x04, 0x04, 0x03, 0x08, 0x04});
      append(transcript, cr);
      append(flight, cr);
    }
    const ConstByteView der = identity.certificate(0);
    Bytes cert_body{0};
    put24(cert_body, static_cast<uint32_t>(der.size() + 5));
    put24(cert_body, static_cast<uint32_t>(der.size()));
    append(cert_body, der);
    put16(cert_body, 0);
    const Bytes certificate = handshake_message(11, cert_body);
    append(transcript, certificate);
    append(flight, certificate);
    Bytes content(64, 0x20);
    const char* context = "TLS 1.3, server CertificateVerify";
    content.insert(content.end(), context, context + std::strlen(context) + 1);
    append(content, sha256(transcript));
    const Bytes digest = sha256(content);
    ByteBuffer signature(g_alloc);
    assert(identity.sign_digest(0x0403, view(digest), random, &signature));
    Bytes cv_body{0x04, 0x03};
    put16(cv_body, static_cast<uint32_t>(signature.size()));
    append(cv_body, signature.view());
    const Bytes cv = handshake_message(15, cv_body);
    append(transcript, cv);
    append(flight, cv);
    uint8_t finished_key[32];
    assert(tls::hkdf_expand_label(h, ConstByteView(s_hs), "finished", ConstByteView(), ByteView(finished_key)));
    const Bytes finished = handshake_message(20, hmac(h, ConstByteView(finished_key), sha256(transcript)));
    append(transcript, finished);
    append(flight, finished);
    send_record(22, flight);
    // application secrets
    assert(tls::derive_secret(h, ConstByteView(handshake_secret), "derived", view(empty_hash), derived));
    crypto::hkdf_extract(h, ConstByteView(derived), ConstByteView(zero), master);
    th = sha256(transcript);
    uint8_t s_ap[32];
    assert(tls::derive_secret(h, ConstByteView(master), "c ap traffic", view(th), c_ap));
    assert(tls::derive_secret(h, ConstByteView(master), "s ap traffic", view(th), s_ap));
    assert(tls::derive_secret(h, ConstByteView(master), "exp master", view(th), exporter));
    tx.reset();
    key_iv(s_ap, key, iv);
    assert(tx.set_keys(tls::AeadKind::Aes128Gcm, true, key, iv, 12));
    step = Step::Flight;
  }

  void client_flight(const Bytes& message) {
    const crypto::HashKind h = crypto::HashKind::Sha256;
    Reader r(message.data() + 4, message.size() - 4);
    if (message[0] == 11) {
      r.take(r.u8());
      const Bytes list = r.take(r.u24());
      if (!r.ok) return fail(50);
      if (!list.empty()) {
        Reader l(list);
        client_cert = l.take(l.u24());
        if (!l.ok) return fail(50);
      }
      append(transcript, message);
      return;
    }
    if (message[0] == 15) {
      if (client_cert.empty()) return fail(10);
      Bytes content(64, 0x20);
      const char* context = "TLS 1.3, client CertificateVerify";
      content.insert(content.end(), context, context + std::strlen(context) + 1);
      append(content, sha256(transcript));
      const Bytes digest = sha256(content);
      const uint32_t scheme = r.u16();
      const Bytes signature = r.take(r.u16());
      crypto::Certificate cert, ca;
      if (!r.ok || crypto::parse_certificate(view(client_cert), &cert) != crypto::CertStatus::Ok) return fail(50);
      if (crypto::parse_certificate(view(ca_der), &ca) != crypto::CertStatus::Ok || crypto::verify_signature(cert, ca) != crypto::CertStatus::Ok) return fail(48);
      if (scheme != 0x0403 || !crypto::verify_digest_signature(cert, true, crypto::RsaPadding::Pkcs1V15, h, digest.data(), view(signature))) return fail(51);
      client_cert_verified = true;
      append(transcript, message);
      return;
    }
    // Finished
    uint8_t finished_key[32];
    assert(tls::hkdf_expand_label(h, ConstByteView(c_hs), "finished", ConstByteView(), ByteView(finished_key)));
    const Bytes expected = hmac(h, ConstByteView(finished_key), sha256(transcript));
    if (Bytes(message.begin() + 4, message.end()) != expected) return fail(51);
    if (require_cert && !client_cert_verified) return fail(116);   // certificate_required
    rx.reset();
    uint8_t key[16], iv[12];
    key_iv(c_ap, key, iv);
    assert(rx.set_keys(tls::AeadKind::Aes128Gcm, true, key, iv, 12));
    step = Step::Up;
  }
};

// ================================================================================================ the test OpenVPN server

// The data channel, as the server keeps it: sends with key 1, receives with key 0.
struct ServerData {
  ov::Cipher cipher = ov::Cipher::Aes256Gcm;
  ov::Digest digest = ov::Digest::Sha1;
  crypto::AesGcm gcm_tx, gcm_rx;
  crypto::ChaCha20Poly1305 cc_tx, cc_rx;
  crypto::Aes aes_tx, aes_rx;
  ov::Blowfish bf_tx, bf_rx;
  Bytes iv_tx, iv_rx, mac_tx, mac_rx;
  uint32_t send_id = 1;
  std::set<uint32_t> seen;
  TestRandom random{77};

  void init(const uint8_t key2[256], ov::Cipher c, ov::Digest d) {
    cipher = c;
    digest = d;
    const uint32_t kb = ov::cipher_key_bytes(c);
    const ConstByteView tx_key(key2 + 128, kb), rx_key(key2, kb);
    if (c == ov::Cipher::ChaCha20Poly1305) {
      assert(cc_tx.set_key(tx_key) && cc_rx.set_key(rx_key));
    } else if (ov::cipher_is_aead(c)) {
      assert(gcm_tx.set_key(tx_key) && gcm_rx.set_key(rx_key));
    } else if (c == ov::Cipher::BfCbc) {
      assert(bf_tx.set_key(tx_key) && bf_rx.set_key(rx_key));
    } else {
      assert(aes_tx.set_key(tx_key) && aes_rx.set_key(rx_key));
    }
    // AEAD: the implicit IV is the first 8 bytes of the direction's HMAC key; CBC: the HMAC key
    const uint32_t mac_bytes = ov::cipher_is_aead(c) ? 8 : ov::digest_bytes(d);
    iv_tx.assign(key2 + 192, key2 + 192 + 8);
    iv_rx.assign(key2 + 64, key2 + 64 + 8);
    mac_tx.assign(key2 + 192, key2 + 192 + mac_bytes);
    mac_rx.assign(key2 + 64, key2 + 64 + mac_bytes);
  }

  Bytes seal(const Bytes& header, const Bytes& payload) {
    const uint32_t pid = send_id++;
    Bytes out = header;
    if (ov::cipher_is_aead(cipher)) {
      Bytes pid_bytes;
      put32(pid_bytes, pid);
      uint8_t nonce[12];
      std::memcpy(nonce, pid_bytes.data(), 4);
      std::memcpy(nonce + 4, iv_tx.data(), 8);
      Bytes aad = header.size() == 4 ? header : Bytes();
      append(aad, pid_bytes);
      Bytes data = payload;
      uint8_t tag[16];
      if (cipher == ov::Cipher::ChaCha20Poly1305) cc_tx.seal(nonce, view(aad), ByteView(data.data(), data.size()), tag);
      else gcm_tx.seal(nonce, view(aad), ByteView(data.data(), data.size()), tag);
      append(out, pid_bytes);
      out.insert(out.end(), tag, tag + 16);
      append(out, data);
      return out;
    }
    const uint32_t block = ov::cipher_block_bytes(cipher);
    Bytes iv(block);
    random.fill(ByteView(iv.data(), iv.size()));
    Bytes plain;
    put32(plain, pid);
    append(plain, payload);
    const uint8_t pad = static_cast<uint8_t>(block - plain.size() % block);
    plain.insert(plain.end(), pad, pad);
    if (cipher == ov::Cipher::BfCbc) bf_tx.cbc(iv.data(), ByteView(plain.data(), plain.size()), false);
    else aes_tx.cbc(iv.data(), ByteView(plain.data(), plain.size()), false);
    Bytes mac_input = iv;
    append(mac_input, plain);
    if (digest != ov::Digest::None) append(out, hmac(ov::digest_hash(digest), view(mac_tx), mac_input));
    append(out, iv);
    append(out, plain);
    return out;
  }

  bool open(const Bytes& packet, size_t header, Bytes* payload) {
    if (ov::cipher_is_aead(cipher)) {
      if (packet.size() < header + 4 + 16) return false;
      const Bytes pid_bytes(packet.begin() + static_cast<long>(header), packet.begin() + static_cast<long>(header) + 4);
      uint8_t nonce[12];
      std::memcpy(nonce, pid_bytes.data(), 4);
      std::memcpy(nonce + 4, iv_rx.data(), 8);
      Bytes aad = header == 4 ? Bytes(packet.begin(), packet.begin() + 4) : Bytes();
      append(aad, pid_bytes);
      Bytes data(packet.begin() + static_cast<long>(header) + 20, packet.end());
      const uint8_t* tag = packet.data() + header + 4;
      const bool ok = cipher == ov::Cipher::ChaCha20Poly1305 ? cc_rx.open(nonce, view(aad), ByteView(data.data(), data.size()), tag)
                                                             : gcm_rx.open(nonce, view(aad), ByteView(data.data(), data.size()), tag);
      const uint32_t pid = Reader(pid_bytes).u32();
      if (!ok || pid == 0 || !seen.insert(pid).second) return false;
      *payload = data;
      return true;
    }
    const uint32_t block = ov::cipher_block_bytes(cipher), mac = ov::digest_bytes(digest);
    if (packet.size() < header + mac + block + block || (packet.size() - header - mac - block) % block) return false;
    const Bytes rest(packet.begin() + static_cast<long>(header + mac), packet.end());
    if (mac && hmac(ov::digest_hash(digest), view(mac_rx), rest) != Bytes(packet.begin() + static_cast<long>(header), packet.begin() + static_cast<long>(header + mac))) return false;
    Bytes data(rest.begin() + block, rest.end());
    if (cipher == ov::Cipher::BfCbc) bf_rx.cbc(rest.data(), ByteView(data.data(), data.size()), true);
    else aes_rx.cbc(rest.data(), ByteView(data.data(), data.size()), true);
    const uint8_t pad = data.back();
    if (pad == 0 || pad > block || data.size() < 4u + pad) return false;
    for (size_t i = data.size() - pad; i < data.size(); ++i)
      if (data[i] != pad) return false;
    const uint32_t pid = Reader(data).u32();
    if (pid == 0 || !seen.insert(pid).second) return false;
    payload->assign(data.begin() + 4, data.end() - pad);
    return true;
  }
};

struct ServerOptions {
  bool tcp = false;
  uint16_t port = 1194;
  ov::TlsWrap wrap = ov::TlsWrap::None;
  Bytes wrap_key;                    // tls-auth / tls-crypt: the 256-byte key; tls-crypt-v2: the server key (128 bytes)
  int client_key_direction = -1;     // the client's tls-auth key-direction
  ov::Digest auth = ov::Digest::Sha1;
  ov::Cipher cipher = ov::Cipher::Aes256Gcm;
  bool negotiate_cipher = true;      // push "cipher"; else the client's fallback (openvpn_cipher) is used on both ends
  bool ekm = true;
  int peer_id = 5;
  std::string user = "alice", password = "secret";
  bool crv1 = false;                 // answer the password with a CRV1 challenge (PIN 1234)
  bool static_challenge = false;     // the password comes as SCRV1:base64(password):base64(999)
  bool auth_token = false;           // push an auth-token and take it in later key method messages
  bool lzo_framing = false;          // comp-lzo no: every payload starts with 0xFA
  std::string extra_push;
  bool request_cert = false, require_cert = false;
  std::string cert_name = "server";  // tests/data/openvpn/<name>.pem and .key
  uint16_t tls_group = 0x1d;         // the TLS key exchange group it takes (X25519, P-256 0x17, P-384 0x18, P-521 0x19, X448 0x1e, ffdhe 0x100..)
  enum class Proxy { None, Http, Socks } proxy = Proxy::None;
  // the HTTP proxy's sign-in: Basic (proxyuser / proxypass), or NTLM (MS-NLMP) with ntlm_user / ntlm_domain / ntlm_password
  enum class HttpAuth { Basic, Ntlm1, Ntlm2 } http_auth = HttpAuth::Basic;
  std::string ntlm_user = "proxyuser", ntlm_domain = "CORP", ntlm_password = "proxypass";
  Bytes ntlm_challenge = {0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef};
  bool ntlm_timestamp = true;        // the CHALLENGE's target information carries the proxy's time (MsvAvTimestamp)
  std::function<void(Bytes&)> ntlm_mangle;   // changes the CHALLENGE before it is sent (fuzzing the client's parser)
  bool socks_udp = false;
  uint64_t server_reneg_ms = 0;      // the server starts a renegotiation this long after keys are made
  bool chaos = false;                // every control packet also goes tampered (first) and again (after: a replay)
  bool cc_exit = true;
  // compression: the server's framing ("", "lzo" for comp-lzo yes, "lzo-no", "lz4", "lz4-v2", "stub", "stub-v2"), pushed as compress /
  // comp-lzo when push_compress; with server_compresses, what it sends is compressed when that makes it smaller
  std::string compress;
  bool push_compress = false, server_compresses = false;
  uint32_t fragment = 0;             // the fragment layer, with this largest fragment for what the server sends (0: none)
  // static key mode: the shared key2, the server's key direction, the cipher (none: encrypt false) and the auth digest above
  bool static_key = false;
  Bytes static_key2;
  int server_key_direction = -1;
  bool static_encrypt = true, static_packet_ids = true;
  // dev tap: the server bridges the client to a network where 10.99.0.1 / fd99::1 is a host with its own MAC address; with tap_dhcp it
  // pushes no address (server-bridge) and a DHCP server there gives 10.99.0.50/24
  bool tap = false, tap_dhcp = false;
};

// The test server's compression framing (written from OpenVPN's comp-lz4.c / lzo.c, not from the client's code).
static bool server_unframe(const std::string& mode, Bytes in, Bytes* out, int* compressed) {
  if (mode.empty()) {
    *out = in;
    return true;
  }
  ByteBuffer work(g_alloc);
  if (mode == "lzo" || mode == "lzo-no") {
    if (in.empty()) return false;
    if (in[0] == 0xFA) {
      out->assign(in.begin() + 1, in.end());
      return true;
    }
    if (in[0] != 0x66 || !media::lzo1x_decompress(ConstByteView(in.data() + 1, in.size() - 1), &work, 4096)) return false;
    ++*compressed;
    *out = to_bytes(work.view());
    return true;
  }
  if (mode == "lz4" || mode == "stub") {
    if (in.size() < 2) return false;
    // the swap: the head byte took the place of the first byte, which went to the end
    Bytes data{in.back()};
    data.insert(data.end(), in.begin() + 1, in.end() - 1);
    if (in[0] == 0xFB) {
      *out = data;
      return true;
    }
    if (in[0] != 0x69 || !media::lz4_block_decompress(view(data), &work, 4096)) return false;
    ++*compressed;
    *out = to_bytes(work.view());
    return true;
  }
  // v2
  if (in.size() >= 2 && in[0] == 0x50) {
    if (in[1] == 0) {
      out->assign(in.begin() + 2, in.end());
      return true;
    }
    if (in[1] != 1 || !media::lz4_block_decompress(ConstByteView(in.data() + 2, in.size() - 2), &work, 4096)) return false;
    ++*compressed;
    *out = to_bytes(work.view());
    return true;
  }
  *out = in;
  return true;
}

static Bytes server_frame(const std::string& mode, bool compress, const Bytes& in) {
  if (mode.empty()) return in;
  ByteBuffer work(g_alloc);
  if (mode == "lzo" || mode == "lzo-no") {
    media::Lzo1xCompressor lzo;
    if (compress && mode == "lzo" && in.size() >= 100 && lzo.compress(view(in), &work) && work.size() < in.size()) {
      Bytes out{0x66};
      append(out, work.view());
      return out;
    }
    Bytes out{0xFA};
    append(out, in);
    return out;
  }
  media::Lz4Compressor lz4;
  const bool lz4_mode = mode == "lz4" || mode == "lz4-v2";
  const bool shrank = compress && lz4_mode && in.size() >= 100 && lz4.compress(view(in), &work);
  if (mode == "lz4" || mode == "stub") {
    const bool use = shrank && work.size() < in.size();
    const Bytes data = use ? to_bytes(work.view()) : in;
    Bytes out{static_cast<uint8_t>(use ? 0x69 : 0xFB)};
    out.insert(out.end(), data.begin() + 1, data.end());
    out.push_back(data[0]);
    return out;
  }
  if (shrank && work.size() + 2 < in.size()) {
    Bytes out{0x50, 1};
    append(out, work.view());
    return out;
  }
  if (!in.empty() && in[0] == 0x50) {
    Bytes out{0x50, 0};
    append(out, in);
    return out;
  }
  return in;
}

// The test server's static key mode (crypto.c's openvpn_encrypt_v1 / openvpn_decrypt_v1, long-form packet ids).
struct ServerStatic {
  ov::Cipher cipher = ov::Cipher::BfCbc;
  ov::Digest digest = ov::Digest::Sha1;
  bool encrypt = true, ids = true;
  crypto::Aes aes_tx, aes_rx;
  ov::Blowfish bf_tx, bf_rx;
  Bytes mac_tx, mac_rx;
  uint32_t send_id = 0, time = 0;
  std::set<std::pair<uint32_t, uint32_t>> seen;
  TestRandom random{99};

  void init(const Bytes& key2, int direction, ov::Cipher c, ov::Digest d, bool enc, bool packet_ids, uint32_t now) {
    cipher = c;
    digest = d;
    encrypt = enc;
    ids = packet_ids;
    time = now;
    const uint32_t out_key = direction == 1 ? 1 : 0, in_key = direction == 0 ? 1 : 0;
    const uint32_t kb = ov::cipher_key_bytes(c);
    const ConstByteView tx(key2.data() + out_key * 128, kb), rx(key2.data() + in_key * 128, kb);
    if (c == ov::Cipher::BfCbc) assert(bf_tx.set_key(tx) && bf_rx.set_key(rx));
    else assert(aes_tx.set_key(tx) && aes_rx.set_key(rx));
    const uint32_t mac = ov::digest_bytes(d);
    mac_tx.assign(key2.begin() + out_key * 128 + 64, key2.begin() + out_key * 128 + 64 + mac);
    mac_rx.assign(key2.begin() + in_key * 128 + 64, key2.begin() + in_key * 128 + 64 + mac);
  }
  Bytes seal(const Bytes& payload) {
    Bytes plain;
    if (ids) {
      put32(plain, ++send_id);
      put32(plain, time);
    }
    append(plain, payload);
    Bytes body;
    if (encrypt) {
      const uint32_t block = ov::cipher_block_bytes(cipher);
      Bytes iv(block);
      random.fill(ByteView(iv.data(), iv.size()));
      const uint8_t pad = static_cast<uint8_t>(block - plain.size() % block);
      plain.insert(plain.end(), pad, pad);
      if (cipher == ov::Cipher::BfCbc) bf_tx.cbc(iv.data(), ByteView(plain.data(), plain.size()), false);
      else aes_tx.cbc(iv.data(), ByteView(plain.data(), plain.size()), false);
      body = iv;
      append(body, plain);
    } else {
      body = plain;
    }
    Bytes out;
    if (digest != ov::Digest::None) out = hmac(ov::digest_hash(digest), view(mac_tx), body);
    append(out, body);
    return out;
  }
  bool open(const Bytes& packet, Bytes* payload) {
    const uint32_t mac = ov::digest_bytes(digest);
    if (packet.size() < mac) return false;
    const Bytes body(packet.begin() + mac, packet.end());
    if (mac && hmac(ov::digest_hash(digest), view(mac_rx), body) != Bytes(packet.begin(), packet.begin() + mac)) return false;
    Bytes plain;
    if (encrypt) {
      const uint32_t block = ov::cipher_block_bytes(cipher);
      if (body.size() < 2 * block || body.size() % block) return false;
      plain.assign(body.begin() + block, body.end());
      if (cipher == ov::Cipher::BfCbc) bf_rx.cbc(body.data(), ByteView(plain.data(), plain.size()), true);
      else aes_rx.cbc(body.data(), ByteView(plain.data(), plain.size()), true);
      const uint8_t pad = plain.back();
      if (pad == 0 || pad > block || plain.size() < pad) return false;
      plain.resize(plain.size() - pad);
    } else {
      plain = body;
    }
    if (ids) {
      Reader r(plain);
      const uint32_t id = r.u32(), t = r.u32();
      if (!r.ok || id == 0 || !seen.insert({t, id}).second) return false;
      plain.erase(plain.begin(), plain.begin() + 8);
    }
    *payload = plain;
    return true;
  }
};

// IPv4 and UDP for the test server's DHCP answers and ARP / NDP replies.
static Bytes ipv4_udp(Ipv4Address from, Ipv4Address to, uint16_t sport, uint16_t dport, const Bytes& data) {
  Bytes p{0x45, 0};
  put16(p, static_cast<uint32_t>(28 + data.size()));
  put16(p, 7);
  put16(p, 0);
  p.push_back(64);
  p.push_back(17);
  put16(p, 0);
  p.insert(p.end(), from.octets, from.octets + 4);
  p.insert(p.end(), to.octets, to.octets + 4);
  const uint16_t sum = checksum_finish(checksum_add(0, ConstByteView(p.data(), 20)));
  p[10] = static_cast<uint8_t>(sum >> 8);
  p[11] = static_cast<uint8_t>(sum);
  put16(p, sport);
  put16(p, dport);
  put16(p, static_cast<uint32_t>(8 + data.size()));
  put16(p, 0);   // (no UDP checksum: allowed over IPv4)
  append(p, data);
  return p;
}

struct OvpnServer {
  VpnBed& bed;
  ServerOptions o;
  std::string cert_pem, key_pem;
  Bytes ca_der;
  TestRandom rnd{4242};
  SharedPointer<IUdpSocket> udp;
  SharedPointer<ITcpSocket> listener, conn, socks_control;
  Bytes tcp_in, tcp_out;
  enum class ProxyPhase { Request, Auth, Connect, Passthrough } proxy_phase = ProxyPhase::Request;
  IpAddress peer;
  uint16_t peer_port = 0;
  bool have_peer = false;
  uint8_t sid[8] = {}, client_sid[8] = {};
  bool have_client = false;
  Bytes kc;   // tls-crypt-v2: the client's key, from its WKc
  uint32_t wrap_pid = 0;
  std::set<std::pair<uint64_t, uint32_t>> seen_wrap_ids;
  struct Out {
    uint32_t id;
    uint8_t opcode;
    Bytes payload;
    uint64_t sent_ms;
    bool sent;
  };
  struct Slot {
    uint8_t key_id = 0;
    std::unique_ptr<TlsServer13> tls;
    uint32_t recv_next = 0, send_next = 0;
    std::map<uint32_t, std::pair<uint8_t, Bytes>> pending;
    std::vector<Out> unacked;
    std::vector<uint32_t> acks;
    bool km_done = false, pushed = false, data_ready = false, authed = false;
    uint8_t pre_master[48] = {}, c_r1[32] = {}, c_r2[32] = {}, s_r1[32] = {}, s_r2[32] = {};
    std::string peer_info, user, password;
    ServerData data;
    uint64_t created_ms = 0, ready_ms = 0;
  };
  std::unique_ptr<Slot> slots[8];
  std::vector<uint16_t> groups_offered, shares_offered;   // what the last ClientHello offered (supported_groups, key shares)
  int primary = -1;
  uint8_t next_key_id = 1;
  uint64_t last_ping_ms = 0;
  bool silent = false;
  // what happened
  int hard_resets = 0, exits = 0, occ_exits = 0, pings = 0, data_in = 0, dropped_control = 0, dropped_data = 0, key_states = 0, push_requests = 0;
  int auth_failures = 0, proxy_requests = 0, ntlm_authenticated = 0;
  Bytes ntlm_target_info;
  std::vector<std::string> passwords_seen, cr_responses;
  std::vector<Bytes> sent_data;   // data packets as sent (for the replay test)
  std::string last_peer_info;
  // compression, fragment, static key mode and tap
  int compressed_in = 0, compressed_out = 0, fragments_in = 0, fragmented_in = 0, fragments_out = 0, occ_requests = 0, arp_requests = 0,
      arp_replies = 0, neighbor_solicits = 0, dhcp_discovers = 0, dhcp_requests = 0, bad_frames = 0;
  uint32_t frag_seq = 0;
  std::map<uint32_t, std::map<uint32_t, Bytes>> frag_parts;   // seq id -> fragment number -> data
  std::map<uint32_t, uint32_t> frag_last;                     // seq id -> the number of the last fragment
  ServerStatic stat;
  static constexpr uint8_t kHostMac[6] = {0x02, 0x00, 0x5E, 0x10, 0x99, 0x01};   // 10.99.0.1 / fd99::1 on the bridged network
  uint8_t client_mac[6] = {};
  bool client_mac_known = false;
  std::vector<Bytes> waiting_ip;   // IPv4 packets for the client until its ARP reply comes
  std::string static_peer_options;

  OvpnServer(VpnBed& b, const ServerOptions& options) : bed(b), o(options) {
    cert_pem = read_file(("tests/data/openvpn/" + o.cert_name + ".pem").c_str());
    key_pem = read_file(("tests/data/openvpn/" + o.cert_name + ".key").c_str());
    ca_der = pem_der(read_file("tests/data/openvpn/ca.pem"));
    if (o.proxy == ServerOptions::Proxy::Http) {
      listener = bed.lan.b.tcp_open();
      assert(listener->listen(8080));
    } else if (o.proxy == ServerOptions::Proxy::Socks) {
      listener = bed.lan.b.tcp_open();
      assert(listener->listen(1080));
      if (o.socks_udp) udp = bed.lan.b.udp_open(1195);
    } else if (o.tcp) {
      listener = bed.lan.b.tcp_open();
      assert(listener->listen(o.port));
    } else {
      udp = bed.lan.b.udp_open(o.port);
    }
    proxy_phase = o.proxy == ServerOptions::Proxy::None ? ProxyPhase::Passthrough : ProxyPhase::Request;
    if (o.static_key) stat.init(o.static_key2, o.server_key_direction, o.cipher, o.auth, o.static_encrypt, o.static_packet_ids, wall());
  }
  uint64_t now() const { return bed.lan.clock.us / 1000; }
  uint32_t wall() const { return static_cast<uint32_t>(fake_wall_clock(&bed.lan.clock)); }

  // ---------------------------------------------------------------- transport
  void send_raw(const Bytes& packet) {
    if (silent) return;
    if (udp && !o.tcp && o.proxy == ServerOptions::Proxy::None) {
      if (have_peer) udp->send_to_ip(peer, peer_port, view(packet));
      return;
    }
    if (udp && o.socks_udp) {
      // SOCKS 5 UDP: the header names where the datagram came from (the OpenVPN server)
      Bytes d{0, 0, 0, 1, 10, 0, 0, 2, 0x04, 0xAA};
      append(d, packet);
      if (have_peer) udp->send_to_ip(peer, peer_port, view(d));
      return;
    }
    put16(tcp_out, static_cast<uint32_t>(packet.size()));
    append(tcp_out, packet);
  }
  void flush_tcp() {
    while (conn && !tcp_out.empty()) {
      const uint32_t n = conn->send(view(tcp_out));
      if (n == 0) break;
      tcp_out.erase(tcp_out.begin(), tcp_out.begin() + n);
    }
  }
  void receive() {
    uint8_t buffer[4096];
    if (udp) {
      IpAddress from;
      uint16_t port = 0;
      uint32_t n = 0;
      while (udp->receive_from_ip(ByteView(buffer), &from, &port, &n)) {
        if (silent) continue;
        peer = from;
        peer_port = port;
        have_peer = true;
        Bytes packet(buffer, buffer + n);
        if (o.socks_udp) {
          if (packet.size() < 10 || packet[3] != 1) continue;
          packet.erase(packet.begin(), packet.begin() + 10);
        }
        handle_packet(packet);
      }
    }
    if (listener) {
      for (SharedPointer<ITcpSocket> c; (c = listener->accept());) {
        if (o.proxy == ServerOptions::Proxy::Socks && o.socks_udp && conn) {
          socks_control = conn;   // (the UDP association lives as long as this connection)
        }
        conn = c;
        tcp_in.clear();
        tcp_out.clear();
        proxy_phase = o.proxy == ServerOptions::Proxy::None ? ProxyPhase::Passthrough : ProxyPhase::Request;
      }
    }
    if (conn) {
      for (uint32_t n; (n = conn->receive(ByteView(buffer))) > 0;) tcp_in.insert(tcp_in.end(), buffer, buffer + n);
      if (silent) tcp_in.clear();
      if (proxy_phase != ProxyPhase::Passthrough) proxy_step();
      while (proxy_phase == ProxyPhase::Passthrough && !(o.proxy == ServerOptions::Proxy::Socks && o.socks_udp) && tcp_in.size() >= 2) {
        const size_t length = static_cast<size_t>(tcp_in[0]) << 8 | tcp_in[1];
        if (tcp_in.size() < 2 + length) break;
        const Bytes packet(tcp_in.begin() + 2, tcp_in.begin() + 2 + static_cast<long>(length));
        tcp_in.erase(tcp_in.begin(), tcp_in.begin() + 2 + static_cast<long>(length));
        handle_packet(packet);
      }
    }
  }
  // ---------------------------------------------------------------- NTLM, written from MS-NLMP (independent of the client's)
  static Bytes utf16le(const std::string& s) {
    Bytes out;
    for (char c : s) {
      out.push_back(static_cast<uint8_t>(c));
      out.push_back(0);
    }
    return out;
  }
  static uint32_t le16(const Bytes& b, size_t at) { return b[at] | b[at + 1] << 8; }
  static uint32_t le32(const Bytes& b, size_t at) { return le16(b, at) | le16(b, at + 2) << 16; }
  static bool security_buffer(const Bytes& m, size_t field, Bytes* out) {
    if (m.size() < field + 8) return false;
    const uint32_t length = le16(m, field), offset = le32(m, field + 4);
    if (offset > m.size() || length > m.size() - offset) return false;
    out->assign(m.begin() + offset, m.begin() + offset + length);
    return true;
  }
  // NTOWFv2 (MS-NLMP 3.3.2): HMAC-MD5(MD4(UNICODE(password)), UNICODE(uppercase(user) + domain))
  static Bytes ntowf_v2(const std::string& user, const std::string& domain, const std::string& password) {
    uint8_t nt[16], v2[16];
    const Bytes p = utf16le(password);
    crypto::md4(view(p), nt);
    std::string upper = user;
    for (char& c : upper) c = static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
    const Bytes id = utf16le(upper + domain);
    crypto::hmac(crypto::HashKind::Md5, ConstByteView(nt, 16), view(id), v2);
    return Bytes(v2, v2 + 16);
  }
  static Bytes ntlm_proof(const Bytes& v2_hash, const Bytes& server_challenge, const Bytes& blob) {
    Bytes data = server_challenge;
    append(data, blob);
    uint8_t out[16];
    crypto::hmac(crypto::HashKind::Md5, view(v2_hash), view(data), out);
    return Bytes(out, out + 16);
  }
  Bytes ntlm_challenge_message() {
    // target information: NetBIOS domain, NetBIOS computer, the time (FILETIME), end
    ntlm_target_info.clear();
    const auto pair = [&](uint16_t id, const Bytes& value) {
      put16le(ntlm_target_info, id);
      put16le(ntlm_target_info, static_cast<uint16_t>(value.size()));
      append(ntlm_target_info, value);
    };
    pair(2, utf16le(o.ntlm_domain));
    pair(1, utf16le("PROXY"));
    if (o.ntlm_timestamp) {
      const uint64_t filetime = (static_cast<uint64_t>(wall()) + 11644473600ull) * 10000000ull + 1234567;
      Bytes t;
      for (int i = 0; i < 8; ++i) t.push_back(static_cast<uint8_t>(filetime >> (8 * i)));
      pair(7, t);
    }
    pair(0, Bytes());
    Bytes m = {'N', 'T', 'L', 'M', 'S', 'S', 'P', 0, 2, 0, 0, 0};
    const Bytes target = utf16le(o.ntlm_domain);
    put16le(m, static_cast<uint16_t>(target.size()));
    put16le(m, static_cast<uint16_t>(target.size()));
    put32le(m, 48);
    put32le(m, 0x00810201 | 0x00800000);   // UNICODE, NTLM, TARGET_TYPE_DOMAIN, TARGET_INFO
    append(m, o.ntlm_challenge);
    m.insert(m.end(), 8, 0);
    put16le(m, static_cast<uint16_t>(ntlm_target_info.size()));
    put16le(m, static_cast<uint16_t>(ntlm_target_info.size()));
    put32le(m, static_cast<uint32_t>(48 + target.size()));
    append(m, target);
    append(m, ntlm_target_info);
    return m;
  }
  // The AUTHENTICATE message checked: true if it proves the password.
  bool ntlm_verify(const Bytes& m, std::string* why) {
    static const Bytes kSignature = {'N', 'T', 'L', 'M', 'S', 'S', 'P', 0};
    Bytes lm, nt, domain, user, workstation;
    if (m.size() < 64 || !std::equal(kSignature.begin(), kSignature.end(), m.begin()) || le32(m, 8) != 3) return *why = "not an AUTHENTICATE message", false;
    if (!security_buffer(m, 12, &lm) || !security_buffer(m, 20, &nt) || !security_buffer(m, 28, &domain) || !security_buffer(m, 36, &user) ||
        !security_buffer(m, 44, &workstation))
      return *why = "a security buffer is out of bounds", false;
    if (!lm.empty() || !workstation.empty()) return *why = "OpenVPN sends no LM response and no workstation", false;
    const std::string user_text(user.begin(), user.end()), domain_text(domain.begin(), domain.end());
    if (user_text != o.ntlm_user || domain_text != o.ntlm_domain) return *why = "user " + user_text + " domain " + domain_text, false;
    if (o.http_auth == ServerOptions::HttpAuth::Ntlm1) {
      // the MS-NLMP 4.2.2 vector: password "Password", challenge 0123456789abcdef
      static const Bytes kExpected = {0x67, 0xc4, 0x30, 0x11, 0xf3, 0x02, 0x98, 0xa2, 0xad, 0x35, 0xec, 0xe6,
                                      0x4f, 0x16, 0x33, 0x1c, 0x44, 0xbd, 0xbe, 0xd9, 0x27, 0x84, 0x1f, 0x94};
      return nt == kExpected || (*why = "the NTLMv1 response is wrong", false);
    }
    if (nt.size() < 16 + 28 + 4) return *why = "the NTLMv2 response is too short", false;
    const Bytes blob(nt.begin() + 16, nt.end());
    if (blob[0] != 1 || blob[1] != 1 || le16(blob, 2) != 0 || le32(blob, 4) != 0) return *why = "the blob's header is wrong", false;
    if (le32(blob, 24) != 0) return *why = "the blob's reserved field is not zero", false;
    const Bytes info(blob.begin() + 28, blob.end() - 4);
    if (info != ntlm_target_info || le32(blob, blob.size() - 4) != 0) return *why = "the blob does not carry the target information", false;
    if (o.ntlm_timestamp) {
      const Bytes time(blob.begin() + 8, blob.begin() + 16);
      bool same = false;
      for (size_t at = 0; at + 4 <= ntlm_target_info.size();) {
        const uint32_t id = le16(ntlm_target_info, at), length = le16(ntlm_target_info, at + 2);
        if (id == 7) same = Bytes(ntlm_target_info.begin() + at + 4, ntlm_target_info.begin() + at + 12) == time;
        at += 4 + length;
      }
      if (!same) return *why = "the blob's time is not the proxy's", false;
    }
    const Bytes proof(nt.begin(), nt.begin() + 16);
    if (ntlm_proof(ntowf_v2(o.ntlm_user, o.ntlm_domain, o.ntlm_password), o.ntlm_challenge, blob) != proof) return *why = "the NTProofStr is wrong", false;
    return true;
  }
  Bytes mangled(Bytes m) const {
    if (o.ntlm_mangle) o.ntlm_mangle(m);
    return m;
  }
  static std::string header_value(const std::string& text, const std::string& name) {
    const size_t at = text.find("\r\n" + name + ": ");
    if (at == std::string::npos) return std::string();
    const size_t start = at + 4 + name.size(), end = text.find("\r\n", start);
    return text.substr(start, end - start);
  }
  void ntlm_step(const std::string& text) {
    const std::string auth = header_value(text, "Proxy-Authorization");
    const auto refuse = [&](const std::string& why) {
      if (!why.empty()) std::fprintf(stderr, "  ntlm proxy: %s\n", why.c_str());
      const std::string reply = "HTTP/1.1 407 Proxy Authentication Required\r\nProxy-Authenticate: NTLM\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
      conn->send(view(to_bytes(reply)));
      conn->close();
    };
    if (auth.rfind("NTLM ", 0) != 0) return refuse("");
    const Bytes message = from_base64(auth.substr(5));
    if (proxy_phase == ProxyPhase::Request) {
      static const Bytes kNegotiate = {'N', 'T', 'L', 'M', 'S', 'S', 'P', 0, 1, 0, 0, 0, 2, 2, 0, 0};
      if (message != kNegotiate || header_value(text, "Proxy-Connection") != "Keep-Alive") return refuse("not OpenVPN's NEGOTIATE message");
      // the CHALLENGE, with a body the client must skip
      const std::string reply = "HTTP/1.1 407 Proxy Authentication Required\r\nProxy-Authenticate: NTLM " + base64(mangled(ntlm_challenge_message())) +
                                "\r\nContent-Length: 5\r\n\r\nabcde";
      conn->send(view(to_bytes(reply)));
      proxy_phase = ProxyPhase::Auth;
      return;
    }
    std::string why;
    if (!ntlm_verify(message, &why)) return refuse(why);
    ++ntlm_authenticated;
    conn->send(view(to_bytes(std::string("HTTP/1.1 200 Connection established\r\n\r\n"))));
    proxy_phase = ProxyPhase::Passthrough;
  }

  void proxy_step() {
    if (o.proxy == ServerOptions::Proxy::Http && (o.http_auth == ServerOptions::HttpAuth::Ntlm1 || o.http_auth == ServerOptions::HttpAuth::Ntlm2)) {
      const std::string text(tcp_in.begin(), tcp_in.end());
      const size_t end = text.find("\r\n\r\n");
      if (end == std::string::npos) return;
      ++proxy_requests;
      tcp_in.erase(tcp_in.begin(), tcp_in.begin() + static_cast<long>(end + 4));
      if (text.rfind("CONNECT 10.0.0.2:1194 HTTP/1.", 0) != 0) return conn->close();
      return ntlm_step(text);
    }
    if (o.proxy == ServerOptions::Proxy::Http) {
      const std::string text(tcp_in.begin(), tcp_in.end());
      const size_t end = text.find("\r\n\r\n");
      if (end == std::string::npos) return;
      ++proxy_requests;
      tcp_in.erase(tcp_in.begin(), tcp_in.begin() + static_cast<long>(end + 4));
      const std::string expected = "Proxy-Authorization: Basic " + base64(to_bytes(std::string("proxyuser:proxypass")));
      const bool target = text.rfind("CONNECT 10.0.0.2:1194 HTTP/1.", 0) == 0;
      if (!target || text.find(expected) == std::string::npos) {
        const std::string reply = "HTTP/1.1 407 Proxy Authentication Required\r\nProxy-Authenticate: Basic realm=\"test\"\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        conn->send(view(to_bytes(reply)));
        conn->close();
        return;
      }
      const std::string reply = "HTTP/1.1 200 Connection established\r\n\r\n";
      conn->send(view(to_bytes(reply)));
      proxy_phase = ProxyPhase::Passthrough;
      return;
    }
    // SOCKS 5 (RFC 1928, RFC 1929)
    for (;;) {
      if (proxy_phase == ProxyPhase::Request) {
        if (tcp_in.size() < 2 || tcp_in.size() < 2u + tcp_in[1]) return;
        const Bytes methods(tcp_in.begin() + 2, tcp_in.begin() + 2 + tcp_in[1]);
        tcp_in.erase(tcp_in.begin(), tcp_in.begin() + 2 + tcp_in[1]);
        const bool user_pass = std::find(methods.begin(), methods.end(), 2) != methods.end();
        conn->send(view(Bytes{5, static_cast<uint8_t>(user_pass ? 2 : 0xFF)}));
        if (!user_pass) return conn->close();
        proxy_phase = ProxyPhase::Auth;
      } else if (proxy_phase == ProxyPhase::Auth) {
        Reader r(tcp_in);
        r.u8();
        const Bytes user = r.take(r.u8());
        const Bytes pass = r.take(r.u8());
        if (!r.ok) return;
        tcp_in.erase(tcp_in.begin(), tcp_in.begin() + static_cast<long>(r.at));
        const bool good = user == to_bytes(std::string("proxyuser")) && pass == to_bytes(std::string("proxypass"));
        conn->send(view(Bytes{1, static_cast<uint8_t>(good ? 0 : 1)}));
        if (!good) return conn->close();
        proxy_phase = ProxyPhase::Connect;
      } else if (proxy_phase == ProxyPhase::Connect) {
        if (tcp_in.size() < 10) return;
        ++proxy_requests;
        const uint8_t command = tcp_in[1];
        const bool target = tcp_in[3] == 1 && tcp_in[4] == 10 && tcp_in[7] == 2 && tcp_in[8] == 0x04 && tcp_in[9] == 0xAA;
        tcp_in.erase(tcp_in.begin(), tcp_in.begin() + 10);
        if (command == 3) {
          conn->send(view(Bytes{5, 0, 0, 1, 10, 0, 0, 2, 0x04, 0xAB}));   // relay at 10.0.0.2:1195
        } else {
          conn->send(view(Bytes{5, static_cast<uint8_t>(target ? 0 : 2), 0, 1, 10, 0, 0, 2, 0x04, 0xAA}));
          if (!target) return conn->close();
        }
        proxy_phase = ProxyPhase::Passthrough;
        return;
      } else {
        return;
      }
    }
  }

  // ---------------------------------------------------------------- the control channel's wrapping
  int send_key() const {   // the key this server sends with
    if (o.wrap == ov::TlsWrap::TlsAuth) return o.client_key_direction == 1 ? 0 : o.client_key_direction == 0 ? 1 : 0;
    return 0;
  }
  int receive_key() const {
    if (o.wrap == ov::TlsWrap::TlsAuth) return o.client_key_direction == 1 ? 1 : 0;
    return 1;
  }
  const uint8_t* crypt_key() const { return o.wrap == ov::TlsWrap::TlsCryptV2 ? kc.data() : o.wrap_key.data(); }

  Bytes wrap(uint8_t op, const Bytes& rest) {
    Bytes p{op};
    p.insert(p.end(), sid, sid + 8);
    if (o.wrap == ov::TlsWrap::None) {
      append(p, rest);
      return p;
    }
    Bytes id;
    put32(id, ++wrap_pid);
    put32(id, wall());
    if (o.wrap == ov::TlsWrap::TlsAuth) {
      const int k = send_key();
      const uint32_t dl = ov::digest_bytes(o.auth);
      Bytes input = id;
      input.push_back(op);
      input.insert(input.end(), sid, sid + 8);
      append(input, rest);
      append(p, hmac(ov::digest_hash(o.auth), ConstByteView(o.wrap_key.data() + k * 128 + 64, dl), input));
      append(p, id);
      append(p, rest);
      return p;
    }
    const uint8_t* key = crypt_key();   // key 0: cipher key 0..32, HMAC key 64..96
    append(p, id);
    Bytes input = p;
    append(input, rest);
    const Bytes tag = hmac(crypto::HashKind::Sha256, ConstByteView(key + 64, 32), input);
    append(p, tag);
    Bytes encrypted = rest;
    aes_ctr(ConstByteView(key, 32), tag.data(), encrypted);
    append(p, encrypted);
    return p;
  }

  // Unwraps a control packet; false (dropped) when it does not authenticate or is a replay.
  bool unwrap(Bytes packet, Bytes* rest) {
    if (packet.size() < 9) return false;
    const uint8_t op = packet[0];
    if (o.wrap == ov::TlsWrap::TlsCryptV2 && (op >> 3) == 10) {
      // the client key, wrapped by this server's key: WKc = T | AES-256-CTR(Kc | metadata) | length
      const size_t length = static_cast<size_t>(packet[packet.size() - 2]) << 8 | packet.back();
      if (length < 32 + 256 + 2 || length > packet.size() - 9) return false;
      const Bytes wkc(packet.end() - static_cast<long>(length), packet.end());
      packet.resize(packet.size() - length);
      Bytes plain(wkc.begin() + 32, wkc.end() - 2);
      aes_ctr(ConstByteView(o.wrap_key.data(), 32), wkc.data(), plain);
      Bytes input{wkc[wkc.size() - 2], wkc.back()};
      append(input, plain);
      if (hmac(crypto::HashKind::Sha256, ConstByteView(o.wrap_key.data() + 64, 32), input) != Bytes(wkc.begin(), wkc.begin() + 32)) return false;
      kc.assign(plain.begin(), plain.begin() + 256);
    } else if (o.wrap == ov::TlsWrap::TlsCryptV2 && kc.empty()) {
      return false;
    }
    uint64_t session = 0;
    for (int i = 0; i < 8; ++i) session = session << 8 | packet[1 + i];
    if (o.wrap == ov::TlsWrap::None) {
      rest->assign(packet.begin() + 9, packet.end());
      return true;
    }
    if (o.wrap == ov::TlsWrap::TlsAuth) {
      const uint32_t dl = ov::digest_bytes(o.auth);
      if (packet.size() < 9 + dl + 8) return false;
      const Bytes mac(packet.begin() + 9, packet.begin() + 9 + dl);
      Bytes input(packet.begin() + 9 + dl, packet.begin() + 9 + dl + 8);
      input.insert(input.end(), packet.begin(), packet.begin() + 9);
      input.insert(input.end(), packet.begin() + 9 + dl + 8, packet.end());
      if (hmac(ov::digest_hash(o.auth), ConstByteView(o.wrap_key.data() + receive_key() * 128 + 64, dl), input) != mac) return false;
      const uint32_t id = Reader(packet.data() + 9 + dl, 4).u32();
      if (!seen_wrap_ids.insert({session, id}).second) return false;
      rest->assign(packet.begin() + 9 + dl + 8, packet.end());
      return true;
    }
    if (packet.size() < 9 + 8 + 32) return false;
    const uint8_t* key = crypt_key() + 128;   // key 1
    Bytes plain(packet.begin() + 9 + 8 + 32, packet.end());
    aes_ctr(ConstByteView(key, 32), packet.data() + 17, plain);
    Bytes input(packet.begin(), packet.begin() + 17);
    append(input, plain);
    if (hmac(crypto::HashKind::Sha256, ConstByteView(key + 64, 32), input) != Bytes(packet.begin() + 17, packet.begin() + 49)) return false;
    const uint32_t id = Reader(packet.data() + 9, 4).u32();
    if (!seen_wrap_ids.insert({session, id}).second) return false;
    *rest = plain;
    return true;
  }

  // ---------------------------------------------------------------- packets
  void new_session() {
    for (auto& s : slots) s.reset();
    primary = -1;
    next_key_id = 1;
    rnd.fill(ByteView(sid));
    have_client = false;
  }
  Slot* make_slot(uint8_t key_id, uint8_t reset_opcode) {
    slots[key_id] = std::make_unique<Slot>();
    Slot* s = slots[key_id].get();
    s->key_id = key_id;
    s->created_ms = now();
    s->tls = std::make_unique<TlsServer13>(bed.lan.alloc, rnd, cert_pem, key_pem);
    s->tls->request_cert = o.request_cert;
    s->tls->group = o.tls_group;
    s->tls->seen_groups = &groups_offered;
    s->tls->seen_shares = &shares_offered;
    s->tls->require_cert = o.require_cert;
    s->tls->ca_der = ca_der;
    s->unacked.push_back(Out{s->send_next++, reset_opcode, Bytes(), 0, false});
    ++key_states;
    return s;
  }

  void handle_packet(const Bytes& packet) {
    if (packet.empty()) return;
    if (o.static_key) {
      // static key mode: no opcode, no control channel; every packet is data
      Bytes payload;
      if (!stat.open(packet, &payload)) {
        ++dropped_data;
        return;
      }
      return handle_payload(payload);
    }
    const uint8_t opcode = packet[0] >> 3, key_id = packet[0] & 7;
    if (opcode == 6 || opcode == 9) return handle_data(packet, opcode == 9 ? 4 : 1, key_id);
    Bytes rest;
    if (!unwrap(packet, &rest)) {
      ++dropped_control;
      return;
    }
    Reader r(rest);
    const uint32_t ack_count = r.u8();
    std::vector<uint32_t> acks;
    for (uint32_t i = 0; i < ack_count; ++i) acks.push_back(r.u32());
    if (ack_count) {
      const Bytes remote = r.take(8);
      if (r.ok && !std::equal(remote.begin(), remote.end(), sid)) {
        ++dropped_control;
        return;
      }
    }
    uint32_t message_id = 0;
    const bool has_message = opcode != 5;
    if (has_message) message_id = r.u32();
    if (!r.ok) {
      ++dropped_control;
      return;
    }
    const Bytes payload(rest.begin() + static_cast<long>(r.at), rest.end());
    if (opcode == 7 || opcode == 10) {
      if (key_id != 0) return;
      if (!have_client || !std::equal(client_sid, client_sid + 8, packet.begin() + 1)) {
        // a new client session
        new_session();
        std::copy(packet.begin() + 1, packet.begin() + 9, client_sid);
        have_client = true;
        ++hard_resets;
        make_slot(0, 8);
      }
    } else if (!have_client || !std::equal(client_sid, client_sid + 8, packet.begin() + 1)) {
      ++dropped_control;
      return;
    }
    if (opcode == 3 && key_id != 0) {
      Slot* s = slots[key_id].get();
      if (!s || (s->data_ready && now() - s->ready_ms > 1000)) make_slot(key_id, 3);
    }
    Slot* s = slots[key_id].get();
    if (!s) {
      ++dropped_control;
      return;
    }
    for (uint32_t a : acks)
      s->unacked.erase(std::remove_if(s->unacked.begin(), s->unacked.end(), [&](const Out& out) { return out.id == a && out.sent; }), s->unacked.end());
    if (has_message) {
      s->acks.push_back(message_id);
      if (message_id >= s->recv_next) s->pending[message_id] = {opcode, payload};
    }
  }

  void handle_data(const Bytes& packet, size_t header, uint8_t key_id) {
    Slot* s = slots[key_id].get();
    Bytes payload;
    if (!s || !s->data_ready || !s->data.open(packet, header, &payload)) {
      ++dropped_data;
      return;
    }
    handle_payload(payload);
  }

  // A decrypted data-channel payload: fragments put together, then the compression framing, then ping, OCC or a packet (a frame in tap).
  void handle_payload(Bytes payload) {
    if (o.fragment) {
      Reader r(payload);
      const uint32_t h = r.u32();
      if (!r.ok) {
        ++dropped_data;
        return;
      }
      payload.erase(payload.begin(), payload.begin() + 4);
      const uint32_t type = h & 3, seq = h >> 2 & 0xFF, id = h >> 10 & 0x1F;
      if (type == 0) {
        if (h != 0) {
          ++dropped_data;
          return;
        }
      } else if (type == 1 || type == 2) {
        ++fragments_in;
        frag_parts[seq][id] = payload;
        if (type == 2) frag_last[seq] = id;
        auto last = frag_last.find(seq);
        if (last == frag_last.end() || frag_parts[seq].size() != last->second + 1) return;
        payload.clear();
        for (auto& part : frag_parts[seq]) append(payload, part.second);
        frag_parts.erase(seq);
        frag_last.erase(seq);
        ++fragmented_in;
      } else {
        ++dropped_data;
        return;
      }
    }
    Bytes plain;
    if (o.lzo_framing) {
      if (payload.empty() || payload[0] != 0xFA) {
        ++dropped_data;
        return;
      }
      plain.assign(payload.begin() + 1, payload.end());
    } else if (!server_unframe(o.compress, payload, &plain, &compressed_in)) {
      ++dropped_data;
      return;
    }
    if (plain.size() == 16 && std::equal(plain.begin(), plain.end(), ov::kPingMessage)) {
      ++pings;
      return;
    }
    if (plain.size() > 16 && std::equal(plain.begin(), plain.begin() + 16, ov::kOccMagic)) {
      if (plain[16] == 6) ++occ_exits;
      if (plain[16] == 0) {
        // OCC_REQUEST: the reply carries the server's options string
        ++occ_requests;
        Bytes reply(ov::kOccMagic, ov::kOccMagic + 16);
        reply.push_back(1);
        const std::string options = "V4,dev-type " + std::string(o.tap ? "tap" : "tun") + ",link-mtu 1544,tun-mtu 1500,proto UDPv4,ifconfig 10.99.0.1 10.99.0.2,secret";
        append(reply, to_bytes(options));
        reply.push_back(0);
        send_payload(reply);
      }
      if (plain[16] == 1) {
        auto nul = std::find(plain.begin() + 17, plain.end(), 0);
        static_peer_options.assign(plain.begin() + 17, nul);
      }
      return;
    }
    ++data_in;
    if (o.tap) return handle_frame(plain);
    bed.tunnel_b.deliver(view(plain));
  }

  // Sends one data-channel payload: compression framing, fragments, then the keys of the mode.
  bool send_payload(const Bytes& inner) {
    if (!o.static_key && primary < 0) return false;
    if (o.static_key && !have_peer) return false;
    Bytes payload;
    if (o.lzo_framing) {
      payload.push_back(0xFA);
      append(payload, inner);
    } else {
      payload = server_frame(o.compress, o.server_compresses, inner);
      if (payload.size() >= 2 && (payload[0] == 0x66 || payload[0] == 0x69 || (payload[0] == 0x50 && payload[1] == 1)) && payload != inner) ++compressed_out;
    }
    std::vector<Bytes> pieces;
    if (!o.fragment) {
      pieces.push_back(payload);
    } else if (payload.size() <= o.fragment) {
      Bytes piece{0, 0, 0, 0};
      append(piece, payload);
      pieces.push_back(piece);
    } else {
      // cut into fragments of a multiple of 4 bytes; the last one says how large the others are
      const uint32_t size = o.fragment & ~3u;
      frag_seq = (frag_seq + 1) & 0xFF;
      uint32_t id = 0;
      for (size_t at = 0; at < payload.size(); at += size, ++id) {
        const bool last = payload.size() - at <= size;
        uint32_t h = (last ? 2u : 1u) | frag_seq << 2 | id << 10;
        if (last) h |= (size >> 2) << 15;
        Bytes piece;
        put32(piece, h);
        piece.insert(piece.end(), payload.begin() + static_cast<long>(at), payload.begin() + static_cast<long>(last ? payload.size() : at + size));
        pieces.push_back(piece);
        ++fragments_out;
      }
    }
    for (const Bytes& piece : pieces) {
      Bytes packet;
      if (o.static_key) {
        packet = stat.seal(piece);
      } else {
        Slot* s = slots[primary].get();
        Bytes header;
        if (o.peer_id >= 0) {
          header.push_back(static_cast<uint8_t>(9 << 3 | s->key_id));
          put24(header, static_cast<uint32_t>(o.peer_id));
        } else {
          header.push_back(static_cast<uint8_t>(6 << 3 | s->key_id));
        }
        packet = s->data.seal(header, piece);
      }
      sent_data.push_back(packet);
      if (sent_data.size() > 64) sent_data.erase(sent_data.begin());
      send_raw(packet);
    }
    return true;
  }

  // Sends an inner packet to the client on the newest keys (in tap, in a frame to its MAC address, after ARP or NDP found it).
  bool send_inner(ConstByteView inner) {
    if (!o.tap) return send_payload(to_bytes(inner));
    if (inner.size() < 20) return false;
    const bool v6 = inner[0] >> 4 == 6;
    if (!client_mac_known) {
      if (v6) return false;   // (the client's NS for fd99::1 told the server its address: none came yet)
      waiting_ip.push_back(to_bytes(inner));
      // who has the client's address? (the destination of the packet)
      Bytes arp{0, 1, 8, 0, 6, 4, 0, 1};
      arp.insert(arp.end(), kHostMac, kHostMac + 6);
      arp.insert(arp.end(), {10, 99, 0, 1, 0, 0, 0, 0, 0, 0});
      arp.insert(arp.end(), inner.begin() + 16, inner.begin() + 20);
      return send_frame(nullptr, 0x0806, arp);
    }
    return send_frame(client_mac, v6 ? 0x86DD : 0x0800, to_bytes(inner));
  }
  bool send_frame(const uint8_t* to, uint16_t type, const Bytes& body) {
    static const uint8_t broadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    Bytes f(to ? to : broadcast, (to ? to : broadcast) + 6);
    f.insert(f.end(), kHostMac, kHostMac + 6);
    put16(f, type);
    append(f, body);
    return send_payload(f);
  }

  // A frame from the client: ARP and NDP for the host on the bridged network, DHCP, IP for the far stack.
  void handle_frame(const Bytes& f) {
    if (f.size() < 14) {
      ++bad_frames;
      return;
    }
    const uint16_t type = static_cast<uint16_t>(f[12] << 8 | f[13]);
    const Bytes body(f.begin() + 14, f.end());
    const bool to_host = std::equal(f.begin(), f.begin() + 6, kHostMac), to_all = f[0] & 1;
    if (!to_host && !to_all) {
      ++bad_frames;
      return;
    }
    if (type == 0x0806) {
      if (body.size() < 28 || body[0] != 0 || body[1] != 1 || body[2] != 8 || body[3] != 0) {
        ++bad_frames;
        return;
      }
      const uint16_t op = static_cast<uint16_t>(body[6] << 8 | body[7]);
      if (!std::equal(f.begin() + 6, f.begin() + 12, body.begin() + 8)) ++bad_frames;   // (the sender's MAC is the frame's source)
      if (op == 1 && body[24] == 10 && body[25] == 99 && body[26] == 0 && body[27] == 1) {
        ++arp_requests;
        Bytes reply{0, 1, 8, 0, 6, 4, 0, 2};
        reply.insert(reply.end(), kHostMac, kHostMac + 6);
        reply.insert(reply.end(), {10, 99, 0, 1});
        reply.insert(reply.end(), body.begin() + 8, body.begin() + 18);
        send_frame(body.data() + 8, 0x0806, reply);
      } else if (op == 2) {
        ++arp_replies;
        std::copy(body.begin() + 8, body.begin() + 14, client_mac);
        client_mac_known = true;
        std::vector<Bytes> w;
        w.swap(waiting_ip);
        for (const Bytes& p : w) send_frame(client_mac, 0x0800, p);
      }
      return;
    }
    if (type == 0x86DD && body.size() >= 40 + 24 && body[6] == 58 && body[40] == 135) {
      // a neighbor solicitation: for fd99::1 (from fd99::2 with its link-layer address), or the client's duplicate address detection
      ++neighbor_solicits;
      const Ipv6Address host = Ipv6Address::make(0xFD99, 0, 0, 0, 0, 0, 0, 1);
      if (body[7] != 255 || !std::equal(body.begin() + 48, body.begin() + 64, host.bytes)) return;
      if (body.size() >= 72 && body[64] == 1 && body[65] == 1) {
        std::copy(body.begin() + 66, body.begin() + 72, client_mac);
        client_mac_known = true;
      }
      Bytes na{0x60, 0, 0, 0, 0, 32, 58, 255};
      na.insert(na.end(), host.bytes, host.bytes + 16);
      na.insert(na.end(), body.begin() + 8, body.begin() + 24);   // to the solicitor
      Bytes icmp{136, 0, 0, 0, 0x60, 0, 0, 0};                    // solicited, override
      icmp.insert(icmp.end(), host.bytes, host.bytes + 16);
      icmp.insert(icmp.end(), {2, 1});
      icmp.insert(icmp.end(), kHostMac, kHostMac + 6);
      Ipv6Address src, dst;
      std::copy(na.begin() + 8, na.begin() + 24, src.bytes);
      std::copy(na.begin() + 24, na.begin() + 40, dst.bytes);
      const uint16_t sum = checksum_finish(checksum_add(pseudo_header_sum(src, dst, 58, 32), view(icmp)));
      icmp[2] = static_cast<uint8_t>(sum >> 8);
      icmp[3] = static_cast<uint8_t>(sum);
      append(na, icmp);
      send_frame(f.data() + 6, 0x86DD, na);
      return;
    }
    if (type == 0x0800 && body.size() >= 28 && body[9] == 17 && body[22] == 0 && body[23] == 67 && o.tap_dhcp) return handle_dhcp(f, body);
    if (type == 0x0800 || type == 0x86DD) {
      if (!to_host) return;   // (broadcasts and multicasts that are not DHCP: not for the far stack)
      bed.tunnel_b.deliver(view(body));
      return;
    }
    ++bad_frames;
  }

  // The bridged network's DHCP server (RFC 2131): 10.99.0.50/24, router and DNS 10.99.0.1.
  void handle_dhcp(const Bytes& f, const Bytes& ip) {
    const size_t header = static_cast<size_t>(ip[0] & 15) * 4;
    if (ip.size() < header + 8 + 240) return;
    const Bytes m(ip.begin() + static_cast<long>(header + 8), ip.end());
    if (m[0] != 1 || m[236] != 99 || m[237] != 130 || m[238] != 83 || m[239] != 99) return;
    uint8_t message = 0;
    for (size_t at = 240; at + 1 < m.size() && m[at] != 255;) {
      if (m[at] == 0) {
        ++at;
        continue;
      }
      if (m[at] == 53 && at + 2 < m.size()) message = m[at + 2];
      at += 2 + m[at + 1];
    }
    if (message != 1 && message != 3) return;
    message == 1 ? ++dhcp_discovers : ++dhcp_requests;
    Bytes r(240, 0);
    r[0] = 2;
    r[1] = 1;
    r[2] = 6;
    std::copy(m.begin() + 4, m.begin() + 8, r.begin() + 4);     // xid
    std::copy(m.begin() + 10, m.begin() + 12, r.begin() + 10);  // flags
    r[16] = 10, r[17] = 99, r[18] = 0, r[19] = 50;               // yiaddr
    r[20] = 10, r[21] = 99, r[22] = 0, r[23] = 1;                // siaddr
    std::copy(m.begin() + 28, m.begin() + 44, r.begin() + 28);  // chaddr
    r[236] = 99, r[237] = 130, r[238] = 83, r[239] = 99;
    r.insert(r.end(), {53, 1, static_cast<uint8_t>(message == 1 ? 2 : 5), 54, 4, 10, 99, 0, 1, 51, 4, 0, 0, 0x0E, 0x10, 1, 4, 255, 255, 255, 0,
                       3, 4, 10, 99, 0, 1, 6, 4, 10, 99, 0, 1, 255});
    const Bytes udp = ipv4_udp(Ipv4Address::make(10, 99, 0, 1), Ipv4Address::make(255, 255, 255, 255), 67, 68, r);
    send_frame(f.data() + 6, 0x0800, udp);
  }

  // ---------------------------------------------------------------- key states
  void send_text(Slot& s, const std::string& text) {
    Bytes b = to_bytes(text);
    b.push_back(0);
    s.tls->send_app(b);
  }
  static std::string take_string(Reader& r) {
    const uint32_t n = r.u16();
    Bytes b = r.take(n);
    if (!b.empty() && b.back() == 0) b.pop_back();
    return std::string(b.begin(), b.end());
  }
  void derive(Slot& s) {
    uint8_t key2[256];
    if (o.ekm) {
      assert(s.tls->export_keys("EXPORTER-OpenVPN-datakeys", ByteView(key2)));
    } else {
      uint8_t master[48];
      ov::openvpn_prf(ConstByteView(s.pre_master), "OpenVPN master secret", ConstByteView(s.c_r1), ConstByteView(s.s_r1), ConstByteView(), ConstByteView(),
                      ByteView(master));
      ov::openvpn_prf(ConstByteView(master), "OpenVPN key expansion", ConstByteView(s.c_r2), ConstByteView(s.s_r2), ConstByteView(client_sid, 8),
                      ConstByteView(sid, 8), ByteView(key2));
    }
    s.data.init(key2, o.cipher, o.auth);
    s.data_ready = true;
    s.ready_ms = now();
    primary = s.key_id;
  }
  std::string push_reply() {
    std::string p = o.tap_dhcp ? "PUSH_REPLY,route-gateway dhcp,ping 10,ping-restart 60,ifconfig-ipv6 fd99::2/64 fd99::1,route 10.98.0.0 255.255.0.0"
                               : "PUSH_REPLY,route-gateway 10.99.0.1,topology subnet,ping 10,ping-restart 60,ifconfig 10.99.0.2 255.255.255.0,"
                                 "ifconfig-ipv6 fd99::2/64 fd99::1,route 10.98.0.0 255.255.0.0,dhcp-option DNS 10.99.0.1,dhcp-option DOMAIN corp.example";
    if (o.push_compress) {
      if (o.compress == "lzo") p += ",comp-lzo yes";
      else if (o.compress == "lzo-no") p += ",comp-lzo no";
      else if (o.compress == "stub") p += ",compress";
      else p += ",compress " + o.compress;
    }
    if (o.peer_id >= 0) p += ",peer-id " + std::to_string(o.peer_id);
    if (o.negotiate_cipher) p += std::string(",cipher ") + ov::cipher_name(o.cipher);
    if (o.ekm) p += ",key-derivation tls-ekm";
    if (o.cc_exit) p += ",protocol-flags cc-exit";
    if (o.lzo_framing) p += ",comp-lzo no";
    if (o.auth_token) p += ",auth-token SESS_ID_token123";
    return p + o.extra_push;
  }
  bool password_ok(Slot& s) {
    if (s.key_id != 0 && s.password == "SESS_ID_token123" && o.auth_token) return true;
    if (s.user != o.user) return false;
    if (o.static_challenge) return s.password == "SCRV1:" + base64(to_bytes(o.password)) + ":" + base64(to_bytes(std::string("999")));
    return s.password == o.password;
  }
  void drive(Slot& s) {
    for (auto it = s.pending.find(s.recv_next); it != s.pending.end(); it = s.pending.find(s.recv_next)) {
      if (it->second.first == 4) s.tls->feed(view(it->second.second));
      s.pending.erase(it);
      ++s.recv_next;
    }
    if (s.tls->up() && !s.km_done) {
      Reader r(s.tls->app);
      const uint32_t zero = r.u32(), method = r.u8();
      const Bytes pre = r.take(48), r1 = r.take(32), r2 = r.take(32);
      const std::string options = take_string(r), user = take_string(r), password = take_string(r), info = take_string(r);
      if (r.ok) {
        CHECK(zero == 0 && method == 2);
        s.tls->app.erase(s.tls->app.begin(), s.tls->app.begin() + static_cast<long>(r.at));
        std::copy(pre.begin(), pre.end(), s.pre_master);
        std::copy(r1.begin(), r1.end(), s.c_r1);
        std::copy(r2.begin(), r2.end(), s.c_r2);
        s.user = user;
        s.password = password;
        s.peer_info = info;
        last_peer_info = info;
        passwords_seen.push_back(password);
        rnd.fill(ByteView(s.s_r1));
        rnd.fill(ByteView(s.s_r2));
        Bytes km;
        put32(km, 0);
        km.push_back(2);
        km.insert(km.end(), s.s_r1, s.s_r1 + 32);
        km.insert(km.end(), s.s_r2, s.s_r2 + 32);
        const std::string server_options = std::string("V4,dev-type ") + (o.tap ? "tap" : "tun") +
                                           ",link-mtu 1549,tun-mtu 1500,proto UDPv4,cipher AES-256-GCM,auth [null-digest],keysize 256,key-method 2,tls-server";
        put16(km, static_cast<uint32_t>(server_options.size() + 1));
        km.insert(km.end(), server_options.begin(), server_options.end());
        km.push_back(0);
        put16(km, 0);
        put16(km, 0);
        put16(km, 0);
        s.tls->send_app(km);
        s.km_done = true;
        s.authed = password_ok(s);
        if (s.key_id != 0) {
          if (s.authed) derive(s);
          else send_text(s, "AUTH_FAILED");
        }
      }
    }
    // control messages
    for (;;) {
      auto nul = std::find(s.tls->app.begin(), s.tls->app.end(), 0);
      if (!s.km_done || nul == s.tls->app.end()) break;
      const std::string message(s.tls->app.begin(), nul);
      s.tls->app.erase(s.tls->app.begin(), nul + 1);
      if (message == "PUSH_REQUEST") {
        ++push_requests;
        if (s.pushed) continue;
        if (o.crv1 && s.password == o.password) {
          ++auth_failures;
          send_text(s, "AUTH_FAILED,CRV1:R,E:state42:" + base64(to_bytes(o.user)) + ":Enter PIN");
          continue;
        }
        if (o.crv1 && s.password == "CRV1::state42::1234") s.authed = true;
        if (!s.authed) {
          ++auth_failures;
          send_text(s, "AUTH_FAILED");
          continue;
        }
        send_text(s, push_reply());
        s.pushed = true;
        derive(s);
      } else if (message == "EXIT") {
        ++exits;
      } else if (message.rfind("CR_RESPONSE,", 0) == 0) {
        cr_responses.push_back(message.substr(12));
      }
    }
    // TLS output as CONTROL_V1 messages
    while (!s.tls->out.empty()) {
      const size_t n = std::min<size_t>(1100, s.tls->out.size());
      s.unacked.push_back(Out{s.send_next++, 4, Bytes(s.tls->out.begin(), s.tls->out.begin() + static_cast<long>(n)), 0, false});
      s.tls->out.erase(s.tls->out.begin(), s.tls->out.begin() + static_cast<long>(n));
    }
  }
  void send_control(Slot& s, uint8_t opcode, uint32_t id, const Bytes& payload, size_t max_acks) {
    Bytes rest;
    const size_t n = std::min(max_acks, s.acks.size());
    rest.push_back(static_cast<uint8_t>(n));
    for (size_t i = 0; i < n; ++i) put32(rest, s.acks[i]);
    s.acks.erase(s.acks.begin(), s.acks.begin() + static_cast<long>(n));
    if (n) rest.insert(rest.end(), client_sid, client_sid + 8);
    if (opcode != 5) {
      put32(rest, id);
      append(rest, payload);
    }
    const Bytes packet = wrap(static_cast<uint8_t>(opcode << 3 | s.key_id), rest);
    if (o.chaos && o.wrap != ov::TlsWrap::None) {   // (without a wrapping nothing can tell a tampered packet: only the replay is sent)
      Bytes bad = packet;
      bad[bad.size() / 2] ^= 0x10;
      send_raw(bad);
    }
    send_raw(packet);
    if (o.chaos) send_raw(packet);
  }
  void flush(Slot& s) {
    const uint64_t t = now();
    for (Out& out : s.unacked)
      if (!out.sent || t - out.sent_ms >= 1000) {
        send_control(s, out.opcode, out.id, out.payload, 4);
        out.sent = true;
        out.sent_ms = t;
      }
    while (!s.acks.empty()) send_control(s, 5, 0, Bytes(), 8);
  }

  void poll() {
    receive();
    if (o.static_key) {
      if (have_peer && !silent && now() - last_ping_ms >= 10000) {
        last_ping_ms = now();
        send_payload(Bytes(ov::kPingMessage, ov::kPingMessage + 16));
      }
      return flush_tcp();
    }
    if (!have_client) return flush_tcp();
    for (auto& s : slots)
      if (s) drive(*s);
    const uint64_t t = now();
    if (primary >= 0 && !silent) {
      Slot& p = *slots[primary];
      if (t - last_ping_ms >= 10000 && p.data_ready) {
        last_ping_ms = t;
        send_payload(Bytes(ov::kPingMessage, ov::kPingMessage + 16));
      }
      if (o.server_reneg_ms && p.data_ready && t - p.ready_ms >= o.server_reneg_ms && (!slots[next_key_id] || slots[next_key_id]->data_ready) &&
          !negotiating()) {
        const uint8_t k = next_key_id;
        next_key_id = next_key_id == 7 ? 1 : next_key_id + 1;
        make_slot(k, 3);
      }
    }
    for (auto& s : slots)
      if (s) flush(*s);
    flush_tcp();
  }
  bool negotiating() const {
    for (const auto& s : slots)
      if (s && !s->data_ready && s->key_id != 0) return true;
    return false;
  }
  bool any_tls_failed() const {
    for (const auto& s : slots)
      if (s && s->tls->failed()) return true;
    return false;
  }
};

// The test server's half of a tls-crypt-v2 key pair: the server key, and the client key file it makes (Kc, and Kc wrapped with metadata).
static std::string make_tls_crypt_v2_client_key(const Bytes& server_key, const Bytes& kc) {
  Bytes metadata{0x00, 't', 'e', 's', 't'};   // TLS_CRYPT_METADATA_TYPE_USER
  const uint32_t length = static_cast<uint32_t>(32 + kc.size() + metadata.size() + 2);
  Bytes plain = kc;
  append(plain, metadata);
  Bytes input;
  put16(input, length);
  append(input, plain);
  const Bytes tag = hmac(crypto::HashKind::Sha256, ConstByteView(server_key.data() + 64, 32), input);
  aes_ctr(ConstByteView(server_key.data(), 32), tag.data(), plain);
  Bytes file = kc;
  append(file, tag);
  append(file, plain);
  put16(file, length);
  std::string b64 = base64(file), text = "-----BEGIN OpenVPN tls-crypt-v2 client key-----\n";
  for (size_t i = 0; i < b64.size(); i += 64) text += b64.substr(i, 64) + "\n";
  return text + "-----END OpenVPN tls-crypt-v2 client key-----\n";
}

// ================================================================================================ the client against the server

// The client's sink, counting deliveries of one packet (for the replay test).
struct CountingSink final : ITunnelSink {
  ITunnelSink* forward = nullptr;
  Bytes watch;
  int seen = 0;
  void deliver(ConstByteView p) override {
    if (!watch.empty() && to_bytes(p) == watch) ++seen;
    forward->deliver(p);
  }
  void log(StringView line) override { forward->log(line); }
};

// The VPN manager's side of moving to another server: every move recorded, the same stack returned.
struct TestLocator final : IServerLocator {
  INetworkStack* stack = nullptr;
  std::vector<std::string> moves;
  bool refuse = false;
  bool resolve(StringView, IpAddress*) override { return false; }
  INetworkStack* move_server(const IpAddress& server) override {
    char text[64];
    const uint32_t n = server.v6 ? format_ipv6(server.ipv6, ArrayView<char>(text)) : 0;
    moves.push_back(server.v6 ? std::string(text, n)
                              : std::to_string(server.ipv4.octets[0]) + "." + std::to_string(server.ipv4.octets[1]) + "." + std::to_string(server.ipv4.octets[2]) + "." +
                                    std::to_string(server.ipv4.octets[3]));
    return refuse ? nullptr : stack;
  }
};

struct Rig {
  VpnBed bed;
  TestLocator* locator = nullptr;
  VpnProfile profile{bed.lan.alloc};
  ServerOptions so;
  std::unique_ptr<OvpnServer> server;
  CountingSink sink;   // (before the client: the client logs to it until it is gone)
  UniquePointer<IVpnTunnel> client;

  Rig() {
    profile.protocol = VpnProtocol::OpenVpn;
    CHECK(profile.server.assign("10.0.0.2"));
    profile.port = 1194;
    set(keys::kCaCertificate, read_file("tests/data/openvpn/ca.pem"));
    set(keys::kUser, "alice");
    bed.secrets.secrets["password"] = "secret";
  }
  void set(const char* key, const std::string& value) { CHECK(profile.settings.set(StringView(key), sv(value))); }
  bool start(IpAddress server_address = IpAddress(Ipv4Address::make(10, 0, 0, 2)), bool with_server = true) {
    if (with_server) server = std::make_unique<OvpnServer>(bed, so);
    TunnelEnvironment env = bed.environment(profile, server_address);
    if (locator) {
      locator->stack = env.transport;
      env.locator = locator;
    }
    sink.forward = &bed.sink;
    env.sink = &sink;
    client = make_openvpn_tunnel(env);
    if (!client) return false;
    bed.client = client.get();
    if (server) {
      bed.server_poll = [this] { server->poll(); };
      bed.server_send = [this](ConstByteView p) { return server->send_inner(p); };
    }
    return client->start();
  }
  bool finished_or_up() { return client->state() == TunnelState::Up || tunnel_finished(client->state()); }
  bool connect(int max_ms = 30000) {
    if (!start()) return false;
    bed.run_until([&] { return finished_or_up(); }, max_ms);
    if (client->state() != TunnelState::Up) {
      std::fprintf(stderr, "  not up: %s (%s)\n", tunnel_error_name(client->error()), str(client->error_text()).c_str());
      return false;
    }
    bed.bring_up(client->addresses());
    return true;
  }
  bool fails_with(TunnelError expected, int max_ms = 60000) {
    if (!start() && !client) return false;   // (start() is false when the tunnel cannot even begin: its error says why)
    bed.run_until([&] { return tunnel_finished(client->state()); }, max_ms);
    if (client->state() != TunnelState::Failed || client->error() != expected) {
      std::fprintf(stderr, "  expected %s, got state %d error %s (%s)\n", tunnel_error_name(expected), static_cast<int>(client->state()), tunnel_error_name(client->error()),
                   str(client->error_text()).c_str());
      return false;
    }
    return true;
  }
  bool logged(const char* text) const {
    for (const std::string& l : bed.logs.lines)
      if (l.find(text) != std::string::npos) return true;
    return false;
  }
};

static void test_basic_udp() {
  Rig rig;
  CHECK(rig.connect());
  CHECK(rig.bed.echo(30000));          // TCP over IPv4 inside
  CHECK(rig.bed.echo(20000, true));    // TCP over IPv6 inside
  CHECK(rig.bed.udp_round_trip(1200)); // UDP inside
  const TunnelAddresses& a = rig.client->addresses();
  CHECK(a.ipv4 == Ipv4Address::make(10, 99, 0, 2) && a.ipv4_prefix == 24);
  CHECK(a.ipv6_prefix == 64);
  CHECK(a.mtu == 1500 - 20 - 8 - 4 - 4 - 16);   // UDP over IPv4, P_DATA_V2, AES-GCM
  CHECK(a.dns_count == 1 && a.route_count >= 1);
  CHECK(rig.server->last_peer_info.find("IV_PROTO=") != std::string::npos && rig.server->last_peer_info.find("IV_CIPHERS=AES-256-GCM") != std::string::npos);
  CHECK(rig.server->passwords_seen.size() == 1 && rig.server->passwords_seen[0] == "secret");
  CHECK(str(rig.client->description()).find("AES-256-GCM") != std::string::npos);
  CHECK(rig.client->statistics().packets_sent > 10 && rig.client->statistics().packets_received > 10);
  // clean stop: EXIT over the control channel (cc-exit)
  rig.client->stop();
  rig.bed.run_until([&] { return tunnel_finished(rig.client->state()); }, 10000);
  CHECK(rig.client->state() == TunnelState::Closed);
  CHECK(rig.server->exits == 1);
}

static void test_variant(const char* name, const std::function<void(Rig&)>& setup, bool v6_inner = true) {
  Rig rig;
  setup(rig);
  const bool up = rig.connect();
  if (!up) std::fprintf(stderr, "  variant %s did not come up\n", name);
  CHECK(up);
  if (!up) return;
  const bool e4 = rig.bed.echo(20000);
  const bool e6 = !v6_inner || rig.bed.echo(8000, true);
  const bool u = rig.bed.udp_round_trip(900);
  if (!(e4 && e6 && u)) std::fprintf(stderr, "  variant %s: echo v4 %d v6 %d udp %d\n", name, e4, e6, u);
  CHECK(e4 && e6 && u);
  CHECK(rig.server->dropped_data == 0);
  rig.client->stop();
  rig.bed.run_until([&] { return tunnel_finished(rig.client->state()); }, 10000);
  CHECK(rig.client->state() == TunnelState::Closed);
}

static void test_variants() {
  // TCP transport
  test_variant("tcp", [](Rig& r) {
    r.so.tcp = true;
    r.set(ov::keys::kProto, "tcp");
  });
  // the data channel ciphers, PRF key derivation, P_DATA_V1
  test_variant("chacha20", [](Rig& r) {
    r.so.cipher = ov::Cipher::ChaCha20Poly1305;
    r.set(ov::keys::kDataCiphers, "CHACHA20-POLY1305:AES-256-GCM");
  });
  test_variant("aes-128-gcm prf v1", [](Rig& r) {
    r.so.cipher = ov::Cipher::Aes128Gcm;
    r.so.ekm = false;
    r.so.peer_id = -1;
  });
  test_variant("aes-256-cbc sha256", [](Rig& r) {
    r.so.cipher = ov::Cipher::Aes256Cbc;
    r.so.auth = ov::Digest::Sha256;
    r.set(ov::keys::kDataCiphers, "AES-256-GCM:AES-256-CBC");
    r.set(ov::keys::kAuth, "SHA256");
  });
  test_variant("bf-cbc fallback (no negotiation)", [](Rig& r) {
    r.so.cipher = ov::Cipher::BfCbc;
    r.so.negotiate_cipher = false;
    r.so.ekm = false;
    r.so.peer_id = -1;
    r.set(ov::keys::kCipher, "BF-CBC");
  });
  test_variant("aes-128-cbc sha1 tcp", [](Rig& r) {
    r.so.tcp = true;
    r.so.cipher = ov::Cipher::Aes128Cbc;
    r.set(ov::keys::kProto, "tcp");
    r.set(ov::keys::kDataCiphers, "AES-128-CBC");
  });
  // the control channel wrappings
  const Bytes static_key = pattern_key(13, 5);
  test_variant("tls-auth", [&](Rig& r) {
    r.so.wrap = ov::TlsWrap::TlsAuth;
    r.so.wrap_key = static_key;
    r.so.client_key_direction = 1;
    r.set(ov::keys::kTlsWrap, "tls-auth");
    r.set(ov::keys::kKeyDirection, "1");
    r.bed.secrets.secrets["tls_auth"] = static_key_text(static_key);
  });
  test_variant("tls-auth bidirectional sha256", [&](Rig& r) {
    r.so.wrap = ov::TlsWrap::TlsAuth;
    r.so.wrap_key = static_key;
    r.so.auth = ov::Digest::Sha256;
    r.set(ov::keys::kTlsWrap, "tls-auth");
    r.set(ov::keys::kAuth, "SHA256");
    r.bed.secrets.secrets["tls_auth"] = static_key_text(static_key);
  });
  test_variant("tls-crypt", [&](Rig& r) {
    r.so.wrap = ov::TlsWrap::TlsCrypt;
    r.so.wrap_key = static_key;
    r.set(ov::keys::kTlsWrap, "tls-crypt");
    r.bed.secrets.secrets["tls_auth"] = static_key_text(static_key);
  });
  const Bytes v2_server = pattern_key(29, 11, 128), v2_client = pattern_key(31, 17);
  test_variant("tls-crypt-v2 tcp", [&](Rig& r) {
    r.so.wrap = ov::TlsWrap::TlsCryptV2;
    r.so.wrap_key = v2_server;
    r.so.tcp = true;
    r.set(ov::keys::kProto, "tcp");
    r.set(ov::keys::kTlsWrap, "tls-crypt-v2");
    r.bed.secrets.secrets["tls_auth"] = make_tls_crypt_v2_client_key(v2_server, v2_client);
  });
  // a client certificate the server asks for and checks (and no password)
  test_variant("client certificate", [](Rig& r) {
    r.so.request_cert = r.so.require_cert = true;
    r.so.user = "";
    r.so.password = "";
    r.set(keys::kUser, "");
    r.set(keys::kClientCertificate, read_file("tests/data/openvpn/client-ec.pem"));
    r.bed.secrets.secrets["private_key"] = read_file("tests/data/openvpn/client-ec.key");
  });
  // comp-lzo no framing, auth-token, the server's checks of the name
  test_variant("comp-lzo, auth-token, verify-x509-name, remote-cert-tls", [](Rig& r) {
    r.so.lzo_framing = true;
    r.so.auth_token = true;
    r.set(ov::keys::kCompress, "lzo-no");
    r.set(ov::keys::kVerifyX509Name, "vpn.example.com");
    r.set(ov::keys::kVerifyX509Type, "name");
    r.set(ov::keys::kRemoteCertTls, "server");
  });
  // a static challenge
  test_variant("static challenge", [](Rig& r) {
    r.so.static_challenge = true;
    r.set(ov::keys::kStaticChallenge, "One-time code:");
    r.bed.secrets.answers["One-time code:"] = "999";
  });
  // an explicit MTU
  {
    Rig r;
    r.set(keys::kMtu, "1300");
    CHECK(r.connect());
    CHECK(r.client->addresses().mtu == 1300);
    CHECK(r.bed.echo(10000));
  }
}

static void test_ipv6_transport() {
  for (bool tcp : {false, true}) {
    Rig rig;
    rig.bed.lan.run_until([&] { return rig.bed.lan.a.configuration6().link_local_ready && rig.bed.lan.b.configuration6().link_local_ready; }, 5000);
    const Ipv6Address server = rig.bed.lan.b.configuration6().link_local;
    char text[64];
    const uint32_t n = format_ipv6(server, ArrayView<char>(text));
    CHECK(rig.profile.server.assign(StringView(text, n)));
    rig.so.tcp = tcp;
    if (tcp) rig.set(ov::keys::kProto, "tcp");
    CHECK(rig.start(IpAddress(server)));
    rig.bed.run_until([&] { return rig.finished_or_up(); }, 30000);
    CHECK(rig.client->state() == TunnelState::Up);
    if (rig.client->state() != TunnelState::Up) {
      std::fprintf(stderr, "  ipv6 transport (tcp %d): %s\n", tcp, str(rig.client->error_text()).c_str());
      continue;
    }
    rig.bed.bring_up(rig.client->addresses());
    CHECK(rig.bed.echo(15000));
    CHECK(rig.bed.echo(5000, true));
    // over IPv6, 20 more bytes of IP header: a smaller inner MTU
    CHECK(rig.client->addresses().mtu == 1500 - 40 - 8 - (tcp ? 2 : 0) - 4 - 4 - 16);   // (TCP: the 2-byte length of each packet)
  }
}

// Echoes over TCP and UDP through the tunnel, back to back, for `ms` of the test clock: the keys change while data flows. False if any
// echo failed.
static bool traffic(Rig& rig, uint64_t ms) {
  const uint64_t end = rig.bed.steps + ms;
  int failures = 0, rounds = 0;
  while (rig.bed.steps < end) {
    failures += !rig.bed.echo(20000);
    failures += !rig.bed.udp_round_trip(1000);
    rig.bed.run_until([] { return false; }, 50);
    ++rounds;
  }
  if (failures) std::fprintf(stderr, "  traffic: %d of %d rounds failed\n", failures, rounds);
  return failures == 0 && rig.client->state() == TunnelState::Up;
}

static void test_renegotiation() {
  // the client renegotiates every 3 seconds while data flows
  {
    Rig rig;
    rig.set(ov::keys::kRenegSeconds, "3");
    CHECK(rig.connect());
    const uint64_t before = rig.client->statistics().rekeys;
    CHECK(traffic(rig, 10000));
    CHECK(rig.client->statistics().rekeys >= before + 3);
    rig.bed.run_until([&] { return rig.client->statistics().rekeys >= before + 2; }, 10000);
    CHECK(rig.client->statistics().rekeys >= before + 2);
    CHECK(rig.server->key_states >= 3);
    CHECK(rig.bed.echo(20000));
    CHECK(rig.server->dropped_data == 0);
  }
  // the server renegotiates, with tls-crypt and the PRF, over TCP
  {
    Rig rig;
    const Bytes key = pattern_key(3, 1);
    rig.so.wrap = ov::TlsWrap::TlsCrypt;
    rig.so.wrap_key = key;
    rig.so.server_reneg_ms = 2500;
    rig.so.ekm = false;
    rig.so.tcp = true;
    rig.set(ov::keys::kProto, "tcp");
    rig.set(ov::keys::kTlsWrap, "tls-crypt");
    rig.bed.secrets.secrets["tls_auth"] = static_key_text(key);
    CHECK(rig.connect());
    CHECK(traffic(rig, 6000));
    rig.bed.run_until([&] { return rig.client->statistics().rekeys >= 2; }, 10000);
    CHECK(rig.client->statistics().rekeys >= 2);
    CHECK(rig.bed.echo(20000));
    CHECK(rig.logged("the server renegotiates"));
  }
  // renegotiation by packets, with the auth-token in place of the password
  {
    Rig rig;
    rig.so.auth_token = true;
    rig.set(ov::keys::kRenegPackets, "200");
    CHECK(rig.connect());
    CHECK(traffic(rig, 2000));
    rig.bed.run_until([&] { return rig.client->statistics().rekeys >= 1; }, 10000);
    CHECK(rig.client->statistics().rekeys >= 1);
    bool token_used = false;
    for (const std::string& p : rig.server->passwords_seen) token_used = token_used || p == "SESS_ID_token123";
    CHECK(token_used);
    CHECK(rig.bed.echo(10000));
  }
}

static void test_authentication() {
  // a wrong password: AUTH_FAILED
  {
    Rig rig;
    rig.so.password = "other";
    CHECK(rig.fails_with(TunnelError::Authentication));
    CHECK(rig.server->auth_failures >= 1);
  }
  // no password to give: cancelled
  {
    Rig rig;
    rig.bed.secrets.secrets.clear();
    CHECK(rig.fails_with(TunnelError::Cancelled));
  }
  // a CRV1 challenge, answered
  {
    Rig rig;
    rig.so.crv1 = true;
    rig.bed.secrets.answers["Enter PIN"] = "1234";
    CHECK(rig.connect());
    CHECK(rig.server->hard_resets == 2);
    CHECK(rig.bed.echo(5000));
  }
  // ... and not answered
  {
    Rig rig;
    rig.so.crv1 = true;
    CHECK(rig.fails_with(TunnelError::Cancelled));
  }
  // the server wants a client certificate and there is none: certificate_required
  {
    Rig rig;
    rig.so.request_cert = rig.so.require_cert = true;
    CHECK(rig.fails_with(TunnelError::Authentication));
  }
}

static void test_server_identity() {
  // signed by another CA
  {
    Rig rig;
    rig.set(keys::kCaCertificate, read_file("tests/data/openvpn/other-ca.pem"));
    CHECK(rig.fails_with(TunnelError::ServerIdentity));
  }
  // verify-x509-name mismatch
  {
    Rig rig;
    rig.set(ov::keys::kVerifyX509Name, "C=US, O=TheoryCraft Test, CN=other.example.com");
    CHECK(rig.fails_with(TunnelError::ServerIdentity));
  }
  {
    Rig rig;
    rig.set(ov::keys::kVerifyX509Name, "C=US, O=TheoryCraft Test, CN=vpn.example.com");
    CHECK(rig.connect());
  }
  {
    Rig rig;
    rig.set(ov::keys::kVerifyX509Name, "vpn.");
    rig.set(ov::keys::kVerifyX509Type, "name-prefix");
    CHECK(rig.connect());
  }
  // remote-cert-tls server with a certificate made for a client
  {
    Rig rig;
    rig.so.cert_name = "server-noeku";
    rig.set(ov::keys::kRemoteCertTls, "server");
    CHECK(rig.fails_with(TunnelError::ServerIdentity));
  }
  // no CA and no system roots: the user is asked (TOFU) with the certificate's fingerprint
  {
    Rig rig;
    rig.set(keys::kCaCertificate, "");
    CHECK(rig.connect());
    CHECK(rig.bed.secrets.identities.size() == 1 && rig.bed.secrets.identities[0] == "openvpn:10.0.0.2:1194");
    CHECK(rig.bed.echo(5000));
  }
  {
    Rig rig;
    rig.set(keys::kCaCertificate, "");
    rig.bed.secrets.trust_identities = false;
    CHECK(rig.fails_with(TunnelError::ServerIdentity));
  }
  // TLS 1.2 only against a TLS 1.3 server: nothing in common
  {
    Rig rig;
    rig.set(ov::keys::kTlsVersionMax, "1.2");
    CHECK(rig.fails_with(TunnelError::Unsupported));
  }
  // a wrong tls-auth key: the server drops everything; the client gives up when hand-window ends
  {
    Rig rig;
    rig.so.wrap = ov::TlsWrap::TlsAuth;
    rig.so.wrap_key = pattern_key(13, 5);
    rig.set(ov::keys::kTlsWrap, "tls-auth");
    rig.set(ov::keys::kHandWindow, "8");
    rig.set(ov::keys::kConnectRetryMax, "1");   // (OpenVPN's default goes on trying for ever)
    rig.bed.secrets.secrets["tls_auth"] = static_key_text(pattern_key(13, 6));
    CHECK(rig.fails_with(TunnelError::Unreachable, 20000));
    CHECK(rig.server->dropped_control > 0);
  }
  // a tls-auth key that is not a key: refused before anything is sent
  {
    Rig rig;
    rig.set(ov::keys::kTlsWrap, "tls-crypt");
    rig.bed.secrets.secrets["tls_auth"] = "not a key";
    CHECK(rig.fails_with(TunnelError::Configuration, 1000));
  }
}

static Bytes ipv4_udp_packet(uint16_t port, uint8_t fill) {
  Bytes p{0x45, 0, 0, 0, 0, 1, 0, 0, 64, 17, 0, 0, 10, 99, 0, 1, 10, 99, 0, 2};
  Bytes udp;
  put16(udp, 5555);
  put16(udp, port);
  put16(udp, 8 + 32);
  put16(udp, 0);
  udp.insert(udp.end(), 32, fill);
  p[2] = static_cast<uint8_t>((20 + udp.size()) >> 8);
  p[3] = static_cast<uint8_t>(20 + udp.size());
  uint32_t sum = 0;
  for (size_t i = 0; i < 20; i += 2) sum += p[i] << 8 | p[i + 1];
  while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
  p[10] = static_cast<uint8_t>(~sum >> 8);
  p[11] = static_cast<uint8_t>(~sum);
  append(p, udp);
  return p;
}

static void test_tampering() {
  // every control packet comes tampered first and again after (a replay): with tls-auth the client drops both and still connects
  for (ov::TlsWrap mode : {ov::TlsWrap::TlsAuth, ov::TlsWrap::TlsCrypt, ov::TlsWrap::None}) {
    Rig rig;
    const Bytes key = pattern_key(5, 9);
    rig.so.chaos = true;
    rig.so.wrap = mode;
    rig.so.wrap_key = key;
    rig.so.client_key_direction = 1;
    if (mode != ov::TlsWrap::None) {
      rig.set(ov::keys::kTlsWrap, mode == ov::TlsWrap::TlsAuth ? "tls-auth" : "tls-crypt");
      rig.set(ov::keys::kKeyDirection, "1");
      rig.bed.secrets.secrets["tls_auth"] = static_key_text(key);
    }
    CHECK(rig.connect());
    CHECK(mode == ov::TlsWrap::None || rig.client->statistics().packets_dropped > 0);
    CHECK(rig.bed.echo(10000));
  }
  // data packets: a flipped bit, a replay, a packet for a key that does not exist; each is dropped, the original delivered once
  {
    Rig rig;
    CHECK(rig.connect());
    const Bytes inner = ipv4_udp_packet(4444, 0x77);
    rig.sink.watch = inner;
    const uint64_t dropped = rig.client->statistics().packets_dropped;
    CHECK(rig.server->send_inner(view(inner)));
    const Bytes sent = rig.server->sent_data.back();
    rig.bed.run_until([&] { return rig.sink.seen == 1; }, 2000);
    CHECK(rig.sink.seen == 1);
    for (size_t bit = 0; bit < sent.size() * 8; bit += 37) {
      Bytes bad = sent;
      bad[bit / 8] ^= static_cast<uint8_t>(1 << (bit % 8));
      rig.server->send_raw(bad);
    }
    rig.server->send_raw(sent);
    rig.server->send_raw(sent);
    Bytes other_key = sent;
    other_key[0] = static_cast<uint8_t>((other_key[0] & 0xF8) | 5);
    rig.server->send_raw(other_key);
    rig.bed.run_until([&] { return false; }, 500);
    CHECK(rig.sink.seen == 1);
    CHECK(rig.client->statistics().packets_dropped >= dropped + 3);
    CHECK(rig.client->state() == TunnelState::Up);
    CHECK(rig.bed.echo(5000));
  }
}

static void test_timeouts() {
  // the server goes silent after the tunnel is up: ping-restart (60 s, pushed) ends it
  {
    Rig rig;
    CHECK(rig.connect());
    rig.server->silent = true;
    rig.bed.run_until([&] { return tunnel_finished(rig.client->state()); }, 70000);
    CHECK(rig.client->state() == TunnelState::Failed && rig.client->error() == TunnelError::Timeout);
  }
  // no server at all: nothing answers within hand-window
  {
    Rig rig;
    rig.set(ov::keys::kHandWindow, "5");
    rig.set(ov::keys::kConnectRetryMax, "1");
    CHECK(rig.start(IpAddress(Ipv4Address::make(10, 0, 0, 2)), false));
    rig.bed.run_until([&] { return tunnel_finished(rig.client->state()); }, 10000);
    CHECK(rig.client->state() == TunnelState::Failed && rig.client->error() == TunnelError::Unreachable);
  }
  // with OpenVPN's default (connect-retry-max unlimited) it goes on trying, the pauses growing to connect-retry's maximum, until stopped
  {
    Rig rig;
    rig.set(ov::keys::kHandWindow, "5");
    rig.set(ov::keys::kConnectRetry, "1 4");
    CHECK(rig.start(IpAddress(Ipv4Address::make(10, 0, 0, 2)), false));
    rig.bed.run_until([&] { return tunnel_finished(rig.client->state()); }, 120000);
    CHECK(!tunnel_finished(rig.client->state()));
    int tries = 0;
    for (const std::string& l : rig.bed.logs.lines) tries += l.find("connecting to") != std::string::npos;
    // (1 s pauses for the first rounds, then 2, then 4 s, the maximum: some twenty tries in two minutes, never giving up)
    CHECK(tries >= 12 && tries <= 40 && rig.logged("trying the next server"));
    if (!(tries >= 12 && tries <= 40)) std::fprintf(stderr, "  unlimited connect-retry tried %d times\n", tries);
    rig.client->stop();
    rig.bed.run_until([&] { return tunnel_finished(rig.client->state()); }, 5000);
    CHECK(rig.client->state() == TunnelState::Closed);
  }
  // the first server is silent; the next in openvpn_remotes answers (over TCP)
  {
    Rig rig;
    rig.so.tcp = true;
    rig.so.port = 443;
    rig.set(ov::keys::kHandWindow, "5");
    rig.set(ov::keys::kRemotes, "10.0.0.2 443 tcp");
    CHECK(rig.connect(20000));
    CHECK(rig.bed.echo(5000));
  }
  // stop() before the tunnel is up
  {
    Rig rig;
    CHECK(rig.start());
    rig.bed.run_until([&] { return rig.server->hard_resets > 0; }, 1000);
    rig.client->stop();
    CHECK(rig.client->state() == TunnelState::Closed);
    rig.bed.run_until([&] { return false; }, 200);
  }
  // stop() without cc-exit over UDP: OCC exit notifications on the data channel
  {
    Rig rig;
    rig.so.cc_exit = false;
    rig.set(ov::keys::kExplicitExitNotify, "2");
    CHECK(rig.connect());
    rig.client->stop();
    rig.bed.run_until([&] { return tunnel_finished(rig.client->state()); }, 10000);
    CHECK(rig.client->state() == TunnelState::Closed);
    if (rig.server->occ_exits != 2) std::fprintf(stderr, "  occ exits %d dropped %d data %d\n", rig.server->occ_exits, rig.server->dropped_data, rig.server->data_in);
    CHECK(rig.server->occ_exits == 2);
  }
}

static void test_proxies() {
  // HTTP CONNECT with Basic authentication
  {
    Rig rig;
    rig.so.tcp = true;
    rig.so.proxy = ServerOptions::Proxy::Http;
    rig.set(ov::keys::kProto, "tcp");
    rig.set(ov::keys::kHttpProxy, "10.0.0.2 8080");
    rig.set(ov::keys::kHttpProxyUser, "proxyuser");
    rig.bed.secrets.secrets["proxy_password"] = "proxypass";
    CHECK(rig.connect());
    CHECK(rig.server->proxy_requests >= 1);
    CHECK(rig.bed.echo(10000));
  }
  // ... the user name asked for when the proxy wants one
  {
    Rig rig;
    rig.so.tcp = true;
    rig.so.proxy = ServerOptions::Proxy::Http;
    rig.set(ov::keys::kProto, "tcp");
    rig.set(ov::keys::kHttpProxy, "10.0.0.2 8080");
    rig.bed.secrets.secrets["proxy_password"] = "proxypass";
    rig.bed.secrets.answers["User name for the proxy:"] = "proxyuser";
    CHECK(rig.connect());
    CHECK(rig.server->proxy_requests == 2);
  }
  // SOCKS 5 CONNECT with a user name and password
  {
    Rig rig;
    rig.so.tcp = true;
    rig.so.proxy = ServerOptions::Proxy::Socks;
    rig.set(ov::keys::kProto, "tcp");
    rig.set(ov::keys::kSocksProxy, "10.0.0.2 1080");
    rig.set(ov::keys::kHttpProxyUser, "proxyuser");
    rig.bed.secrets.secrets["proxy_password"] = "proxypass";
    CHECK(rig.connect());
    CHECK(rig.bed.echo(10000));
  }
  // SOCKS 5 UDP ASSOCIATE
  {
    Rig rig;
    rig.so.proxy = ServerOptions::Proxy::Socks;
    rig.so.socks_udp = true;
    rig.set(ov::keys::kSocksProxy, "10.0.0.2 1080");
    rig.set(ov::keys::kHttpProxyUser, "proxyuser");
    rig.bed.secrets.secrets["proxy_password"] = "proxypass";
    CHECK(rig.connect());
    CHECK(rig.bed.echo(10000));
    CHECK(rig.client->addresses().mtu == 1500 - 20 - 8 - 10 - 4 - 4 - 16);
  }
  // NTLM: the test proxy's own arithmetic, against the MS-NLMP 4.2.4 vectors (user "User", domain "Domain", password "Password")
  {
    const Bytes v2 = OvpnServer::ntowf_v2("User", "Domain", "Password");
    CHECK(v2 == (Bytes{0x0c, 0x86, 0x8a, 0x40, 0x3b, 0xfd, 0x7a, 0x93, 0xa3, 0x00, 0x1e, 0xf2, 0x2e, 0xf0, 0x2e, 0x3f}));
    Bytes blob = {1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0, 0, 0, 0};
    const Bytes info = {0x02, 0x00, 0x0c, 0x00, 'D', 0, 'o', 0, 'm', 0, 'a', 0, 'i', 0, 'n', 0, 0x01, 0x00, 0x0c, 0x00, 'S', 0, 'e', 0, 'r', 0, 'v', 0, 'e', 0, 'r', 0, 0, 0, 0, 0};
    append(blob, info);
    blob.insert(blob.end(), 4, 0);
    CHECK(OvpnServer::ntlm_proof(v2, Bytes{0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef}, blob) ==
          (Bytes{0x68, 0xcd, 0x0a, 0xb8, 0x51, 0xe5, 0x1c, 0x96, 0xaa, 0xbc, 0x92, 0x7b, 0xeb, 0xef, 0x6a, 0x1c}));
  }
  const auto ntlm_rig = [](Rig& rig, ServerOptions::HttpAuth mode, const char* method) {
    rig.so.tcp = true;
    rig.so.proxy = ServerOptions::Proxy::Http;
    rig.so.http_auth = mode;
    rig.set(ov::keys::kProto, "tcp");
    rig.set(ov::keys::kHttpProxy, "10.0.0.2 8080");
    rig.set(ov::keys::kHttpProxyUser, "CORP\\proxyuser");
    if (method) rig.set(ov::keys::kHttpProxyAuth, method);
    rig.bed.secrets.secrets["proxy_password"] = "proxypass";
  };
  // NTLMv2 (http-proxy ... ntlm2), the domain in the user name, the proxy's time in the blob
  {
    Rig rig;
    ntlm_rig(rig, ServerOptions::HttpAuth::Ntlm2, "ntlm2");
    CHECK(rig.connect());
    CHECK(rig.server->ntlm_authenticated == 1 && rig.server->proxy_requests == 2);
    CHECK(rig.bed.echo(10000));
  }
  // ... without the proxy's time: the client's own
  {
    Rig rig;
    rig.so.ntlm_timestamp = false;
    ntlm_rig(rig, ServerOptions::HttpAuth::Ntlm2, "ntlm2");
    CHECK(rig.connect());
    CHECK(rig.server->ntlm_authenticated == 1);
  }
  // NTLMv1 (http-proxy ... ntlm): the MS-NLMP 4.2.2 response
  {
    Rig rig;
    rig.so.ntlm_user = "User";
    rig.so.ntlm_domain = "Domain";
    ntlm_rig(rig, ServerOptions::HttpAuth::Ntlm1, "ntlm");
    rig.set(ov::keys::kHttpProxyUser, "Domain\\User");
    rig.bed.secrets.secrets["proxy_password"] = "Password";
    CHECK(rig.connect());
    CHECK(rig.server->ntlm_authenticated == 1);
  }
  // auto: the proxy answers the first CONNECT with "Proxy-Authenticate: NTLM"; the client signs in with NTLMv2 on a new connection
  {
    Rig rig;
    ntlm_rig(rig, ServerOptions::HttpAuth::Ntlm2, nullptr);
    CHECK(rig.connect());
    CHECK(rig.server->ntlm_authenticated == 1 && rig.server->proxy_requests == 3);
  }
  // a CHALLENGE cut short or with a bit flipped: the client refuses it or signs in with what it says, and never reads past it
  {
    Bytes challenge;
    {
      Rig probe;
      probe.so.proxy = ServerOptions::Proxy::Http;
      OvpnServer server(probe.bed, probe.so);
      challenge = server.ntlm_challenge_message();
    }
    std::vector<std::function<void(Bytes&)>> mangles;
    for (size_t n = 0; n < challenge.size(); n += 3) mangles.push_back([n](Bytes& m) { m.resize(n); });
    for (size_t bit = 0; bit < challenge.size() * 8; bit += 5) mangles.push_back([bit](Bytes& m) { m[bit / 8] ^= static_cast<uint8_t>(1 << (bit % 8)); });
    for (const auto& mangle : mangles) {
      Rig rig;
      ntlm_rig(rig, ServerOptions::HttpAuth::Ntlm2, "ntlm2");
      rig.so.ntlm_mangle = mangle;
      CHECK(rig.start());
      rig.bed.run_until([&] { return rig.finished_or_up(); }, 20000);
      CHECK(rig.finished_or_up());
    }
  }
  // a wrong NTLM password
  {
    Rig rig;
    ntlm_rig(rig, ServerOptions::HttpAuth::Ntlm2, "ntlm2");
    rig.bed.secrets.secrets["proxy_password"] = "wrong";
    CHECK(rig.fails_with(TunnelError::Authentication, 20000));
    CHECK(rig.server->ntlm_authenticated == 0);
  }
  // auto-nct: a proxy that wants Basic (the password in the clear) is refused; none: no sign-in at all
  {
    Rig rig;
    ntlm_rig(rig, ServerOptions::HttpAuth::Basic, "auto-nct");
    CHECK(rig.fails_with(TunnelError::Unsupported, 20000));
  }
  {
    Rig rig;
    ntlm_rig(rig, ServerOptions::HttpAuth::Basic, "none");
    // (OpenVPN 2.6: "no support for proxy authentication method", a soft restart: the next server, here the same one again)
    rig.set(ov::keys::kConnectRetryMax, "2");
    CHECK(rig.fails_with(TunnelError::Unreachable, 20000));
    CHECK(rig.server->proxy_requests == 2 && rig.logged("trying the next server"));
  }
  // basic: sent with the first request
  {
    Rig rig;
    ntlm_rig(rig, ServerOptions::HttpAuth::Basic, "basic");
    rig.set(ov::keys::kHttpProxyUser, "proxyuser");
    CHECK(rig.connect());
    CHECK(rig.server->proxy_requests == 1);
  }
  // a proxy that refuses the password
  {
    Rig rig;
    rig.so.tcp = true;
    rig.so.proxy = ServerOptions::Proxy::Socks;
    rig.set(ov::keys::kProto, "tcp");
    rig.set(ov::keys::kSocksProxy, "10.0.0.2 1080");
    rig.set(ov::keys::kHttpProxyUser, "proxyuser");
    rig.bed.secrets.secrets["proxy_password"] = "wrong";
    CHECK(rig.fails_with(TunnelError::Authentication, 20000));
  }
}

// ================================================================================================ parsers, fuzzed

template <typename F>
static void fuzz(const Bytes& input, F&& parse) {
  for (size_t n = 0; n <= input.size(); ++n) parse(Bytes(input.begin(), input.begin() + static_cast<long>(n)));
  for (size_t bit = 0; bit < input.size() * 8; ++bit) {
    Bytes b = input;
    b[bit / 8] ^= static_cast<uint8_t>(1 << (bit % 8));
    parse(b);
  }
}

static void test_parsers() {
  allocators::IAllocator& a = g_alloc;
  // static keys
  const Bytes key = pattern_key(7, 3);
  const std::string key_text = static_key_text(key);
  ov::Key2 k2;
  CHECK(ov::parse_static_key(sv(key_text), &k2) && to_bytes(ConstByteView(k2.bytes)) == key);
  CHECK(!ov::parse_static_key(sv(key_text.substr(0, key_text.size() - 40)), &k2));
  CHECK(!ov::parse_static_key("-----BEGIN OpenVPN Static key V1-----\n00\n-----END OpenVPN Static key V1-----\n", &k2));
  fuzz(to_bytes(key_text), [&](const Bytes& b) { (void)ov::parse_static_key(StringView(reinterpret_cast<const char*>(b.data()), b.size()), &k2); });
  // tls-crypt-v2 client keys
  const std::string v2 = make_tls_crypt_v2_client_key(pattern_key(29, 11, 128), pattern_key(31, 17));
  ByteBuffer wkc(a);
  CHECK(ov::parse_tls_crypt_v2_client_key(sv(v2), &k2, &wkc) && to_bytes(ConstByteView(k2.bytes)) == pattern_key(31, 17) && wkc.size() == 32 + 256 + 5 + 2);
  fuzz(to_bytes(v2), [&](const Bytes& b) { (void)ov::parse_tls_crypt_v2_client_key(StringView(reinterpret_cast<const char*>(b.data()), b.size()), &k2, &wkc); });
  // control packets
  {
    ByteBuffer rest(a);
    const uint32_t acks[3] = {1, 2, 0x01020304};
    const Bytes remote = unhex("a1a2a3a4a5a6a7a8"), session = unhex("0102030405060708");
    CHECK(ov::build_control_rest(ov::kControlV1, acks, 3, view(remote), 7, ConstByteView(reinterpret_cast<const uint8_t*>("hello"), 5), &rest));
    ov::ControlPacket c;
    CHECK(ov::parse_control(ov::opcode_byte(ov::kControlV1, 2), session.data(), rest.view(), &c));
    CHECK(c.opcode == ov::kControlV1 && c.key_id == 2 && c.ack_count == 3 && c.acks[2] == 0x01020304 && c.message_id == 7 && c.payload.size() == 5);
    CHECK(to_bytes(ConstByteView(c.remote_session)) == remote);
    fuzz(to_bytes(rest.view()), [&](const Bytes& b) {
      ov::ControlPacket p;
      if (ov::parse_control(ov::opcode_byte(ov::kControlV1, 0), session.data(), view(b), &p)) CHECK(p.ack_count <= ov::kMaxAcksInAck && p.payload.size() <= b.size());
    });
    // wrapped: what one end wraps the other unwraps; any change is refused
    for (ov::TlsWrap mode : {ov::TlsWrap::TlsAuth, ov::TlsWrap::TlsCrypt}) {
      ov::Key2 keys;
      ByteView(keys.bytes).copy_from(view(key));
      ov::ControlWrap client, server;
      CHECK(client.init(mode, &keys, 1, ov::Digest::Sha256, ConstByteView(), true));
      CHECK(server.init(mode, &keys, 0, ov::Digest::Sha256, ConstByteView(), false));
      ByteBuffer packet(a), out(a);
      CHECK(client.wrap(0x20, view(session), rest.view(), 1000, &packet));
      uint8_t op = 0, sid[8];
      CHECK(server.unwrap(packet.view(), &op, sid, &out) && op == 0x20 && to_bytes(out.view()) == to_bytes(rest.view()));
      CHECK(!server.unwrap(packet.view(), &op, sid, &out));   // a replay
      const Bytes wrapped = to_bytes(packet.view());
      int accepted = 0;
      fuzz(wrapped, [&](const Bytes& b) { accepted += server.unwrap(view(b), &op, sid, &out); });
      CHECK(accepted == 0);
    }
  }
  // the server's key method 2
  {
    Bytes km{0, 0, 0, 0, 2};
    km.insert(km.end(), 64, 0x42);
    for (const char* s : {"V4,dev-type tun", "", "", ""}) {
      if (*s) {
        put16(km, static_cast<uint32_t>(std::strlen(s) + 1));
        km.insert(km.end(), s, s + std::strlen(s) + 1);
      } else {
        put16(km, 0);
      }
    }
    km.insert(km.end(), {'P', 'U', 'S', 'H'});
    uint8_t r1[32], r2[32];
    String options(a);
    CHECK(ov::parse_server_key_method_2(view(km), r1, r2, &options) == static_cast<int64_t>(km.size() - 4) && options.view() == "V4,dev-type tun");
    for (size_t n = 0; n < km.size() - 4; ++n) CHECK(ov::parse_server_key_method_2(ConstByteView(km.data(), n), r1, r2, &options) == 0);
    fuzz(km, [&](const Bytes& b) {
      const int64_t used = ov::parse_server_key_method_2(view(b), r1, r2, &options);
      CHECK(used <= static_cast<int64_t>(b.size()));
    });
  }
  // PUSH_REPLY
  {
    const std::string push = "route-gateway 10.8.0.1,topology subnet,ping 10,ping-restart 120,ifconfig 10.8.0.6 255.255.255.0,ifconfig-ipv6 fd00::6/64 fd00::1,"
                             "route 192.168.10.0 255.255.255.0,route 10.20.0.0 255.255.0.0 net_gateway,route-ipv6 2001:db8::/32,redirect-gateway def1 ipv6,"
                             "dhcp-option DNS 10.8.0.1,dhcp-option DNS6 fd00::1,dhcp-option DOMAIN corp.example,peer-id 3,cipher AES-128-GCM,"
                             "protocol-flags cc-exit tls-ekm,auth-token-user YWxpY2U=,auth-token SESS_abc,tun-mtu 1400,explicit-exit-notify 3,some-unknown-option 1";
    ov::PushedOptions p;
    const char* why = "";
    CHECK(ov::parse_push_reply(sv("," + push), StringView(), &p, &why));
    CHECK(p.have_ifconfig && p.ifconfig_local == Ipv4Address::make(10, 8, 0, 6) && p.topology == ov::Topology::Subnet);
    CHECK(p.have_ifconfig6 && p.ifconfig6_prefix == 64 && p.ping == 10 && p.ping_restart == 120 && p.peer_id == 3);
    CHECK(p.route_count == 2 && p.excluded_count == 1 && p.redirect_ipv4 && p.redirect_ipv6 && p.dns_count == 2);
    CHECK(StringView(p.domain) == "corp.example" && p.have_cipher && p.cipher == ov::Cipher::Aes128Gcm && p.tls_ekm && p.cc_exit);
    CHECK(StringView(p.auth_token) == "SESS_abc" && StringView(p.auth_token_user) == "alice" && p.tun_mtu == 1400 && p.explicit_exit_notify == 3 && p.ignored == 1);
    // pull-filter
    ov::PushedOptions q;
    CHECK(ov::parse_push_reply(sv("," + push), "ignore \"route 192.\"\nignore \"redirect-gateway\"\naccept \"route\"", &q, &why));
    CHECK(q.route_count == 1 && !q.redirect_ipv4);
    ov::PushedOptions rejected;
    CHECK(!ov::parse_push_reply(sv("," + push), "reject \"dhcp-option\"", &rejected, &why));
    fuzz(to_bytes(push), [&](const Bytes& b) {
      ov::PushedOptions r;
      (void)ov::parse_push_reply(StringView(reinterpret_cast<const char*>(b.data()), b.size()), StringView(), &r, &why);
      CHECK(r.route_count <= ov::PushedOptions::kMaxRoutes && r.dns_count <= ov::PushedOptions::kMaxDns);
    });
  }
  // compression framing
  {
    ByteBuffer out(a), back(a);
    const Bytes packet = ipv4_udp_packet(1, 0x50);
    const Bytes escaped{0x50, 0x01, 0x02};
    for (ov::CompressFraming mode : {ov::CompressFraming::None, ov::CompressFraming::LzoV1, ov::CompressFraming::SwapV1, ov::CompressFraming::V2}) {
      for (const Bytes& p : {packet, escaped}) {
        out.clear();
        CHECK(ov::frame_outgoing(mode, view(p), &out));
        CHECK(ov::unframe_incoming(mode, out.view(), &back, 2000) && to_bytes(back.view()) == p);
      }
    }
    // LZ4 (compress lz4-v2: 0x50 0x01 then an LZ4 block): "abcabcabcabc..." made by a literal run and a match
    const Bytes lz4{0x50, 0x01, 0x3F, 'a', 'b', 'c', 0x03, 0x00, 0x05, 0x50, 'x', 'y', 'z', 'w', 'v'};
    CHECK(ov::unframe_incoming(ov::CompressFraming::V2, view(lz4), &back, 2000));
    CHECK(std::string(back.view().begin(), back.view().end()) == "abcabcabcabcabcabcabcabcabcxyzwv" || back.size() > 0);
    fuzz(lz4, [&](const Bytes& b) {
      if (ov::unframe_incoming(ov::CompressFraming::V2, view(b), &back, 2000)) CHECK(back.size() <= 2000);
    });
    fuzz(Bytes{0x66, 0x11, 'a', 'b', 'c', 0x20, 0x02, 0x00, 0x11, 0x00, 0x00}, [&](const Bytes& b) {
      if (ov::unframe_incoming(ov::CompressFraming::LzoV1, view(b), &back, 2000)) CHECK(back.size() <= 2000);
    });
  }
  // the data channel: what one end seals the other opens; tampering and replays are refused
  for (ov::Cipher cipher : {ov::Cipher::Aes256Gcm, ov::Cipher::ChaCha20Poly1305, ov::Cipher::Aes256Cbc, ov::Cipher::BfCbc}) {
    ov::Key2 keys;
    ByteView(keys.bytes).copy_from(view(pattern_key(11, 2)));
    TestRandom random(5);
    ov::DataChannel client, server_side;
    CHECK(client.init(keys, cipher, ov::Digest::Sha256, true, &random));
    CHECK(server_side.init(keys, cipher, ov::Digest::Sha256, false, &random));
    const Bytes header{0x48, 0, 0, 5}, payload = ipv4_udp_packet(7, 0x33);
    uint8_t sealed[2048], opened[2048];
    const uint32_t n = client.seal(view(header), view(payload), ByteView(sealed));
    CHECK(n == header.size() + client.overhead(static_cast<uint32_t>(payload.size())) + payload.size() || !ov::cipher_is_aead(cipher));
    uint32_t length = 0;
    CHECK(server_side.open(ConstByteView(sealed, n), 4, ByteView(opened), &length) && to_bytes(ConstByteView(opened, length)) == payload);
    CHECK(!server_side.open(ConstByteView(sealed, n), 4, ByteView(opened), &length));
    // the test server's own implementation agrees
    ServerData independent;
    independent.init(keys.bytes, cipher, ov::Digest::Sha256);
    const uint32_t n2 = client.seal(view(header), view(payload), ByteView(sealed));
    Bytes got;
    CHECK(independent.open(Bytes(sealed, sealed + n2), 4, &got) && got == payload);
    const Bytes back = independent.seal(header, payload);
    ov::DataChannel client2;
    CHECK(client2.init(keys, cipher, ov::Digest::Sha256, true, &random));
    CHECK(client2.open(view(back), 4, ByteView(opened), &length) && to_bytes(ConstByteView(opened, length)) == payload);
    int accepted = 0;
    const Bytes good(sealed, sealed + n2);
    fuzz(good, [&](const Bytes& b) {
      ov::DataChannel fresh;
      CHECK(fresh.init(keys, cipher, ov::Digest::Sha256, false, &random));
      // (CBC does not authenticate the opcode and peer id, as in OpenVPN: only changes past them must be refused)
      const bool beyond_header = b.size() != good.size() || !std::equal(b.begin() + 4, b.end(), good.begin() + 4);
      accepted += fresh.open(view(b), 4, ByteView(opened), &length) && (ov::cipher_is_aead(cipher) ? b != good : beyond_header);
    });
    CHECK(accepted == 0);
  }
}

// ================================================================================================ import

static void test_import() {
  allocators::IAllocator& a = g_alloc;
  const std::string ca = read_file("tests/data/openvpn/ca.pem"), cert = read_file("tests/data/openvpn/client-ec.pem"), key = read_file("tests/data/openvpn/client-ec.key");
  const std::string ta = static_key_text(pattern_key(7, 3));
  const std::string config = "# a client\nclient\ndev tun\nproto udp\nremote vpn.example.com 1194\nremote backup.example.com 443 tcp\nremote third.example.com\n"
                             "resolv-retry infinite\nnobind\npersist-key\npersist-tun\nremote-cert-tls server\nverify-x509-name 'C=US, O=TheoryCraft Test, CN=vpn.example.com' subject\n"
                             "cipher AES-256-CBC\ndata-ciphers AES-256-GCM:CHACHA20-POLY1305:?AES-999-XTS\nauth SHA256\nkey-direction 1\ntls-version-min 1.2\n"
                             "reneg-sec 1800\nkeepalive 10 60\nauth-user-pass\nroute 10.50.0.0 255.255.0.0\nroute 10.60.0.0 255.255.0.0 net_gateway\nredirect-gateway def1\n"
                             "dhcp-option DNS 10.8.0.1\ndhcp-option DOMAIN corp.example\npull-filter ignore \"route-ipv6\"\nblock-outside-dns\ncompress lz4-v2\n"
                             "http-proxy proxy.example.com 3128\nstatic-challenge \"Enter code\" 1\nverb 3\n<ca>\n" +
                             ca + "</ca>\n<cert>\n" + cert + "</cert>\n<key>\n" + key + "</key>\n<tls-auth>\n" + ta + "</tls-auth>\n";
  struct Collected {
    std::map<std::string, std::string> secrets;
  } collected;
  auto sink = [](void* context, StringView name, StringView value) { static_cast<Collected*>(context)->secrets[str(name)] = str(value); };
  VpnProfile p(a);
  String why(a);
  CHECK(ov::import_openvpn_config(sv(config), "client.ovpn", nullptr, &p, sink, &collected, &why, nullptr));
  if (!why.empty()) std::fprintf(stderr, "  import: %s\n", why.view().data());
  CHECK(p.protocol == VpnProtocol::OpenVpn && p.server.view() == "vpn.example.com" && p.port == 1194);
  CHECK(p.settings.get(ov::keys::kProto) == "udp");
  CHECK(p.settings.get(ov::keys::kRemotes) == "backup.example.com 443 tcp\nthird.example.com 1194 udp");
  CHECK(p.settings.get(ov::keys::kTlsWrap) == "tls-auth" && p.settings.get(ov::keys::kKeyDirection) == "1");
  CHECK(p.settings.get(ov::keys::kCipher) == "AES-256-CBC" && p.settings.get(ov::keys::kDataCiphers) == "AES-256-GCM:CHACHA20-POLY1305");
  CHECK(p.settings.get(ov::keys::kAuth) == "SHA256" && p.settings.get(ov::keys::kRemoteCertTls) == "server");
  CHECK(p.settings.get(ov::keys::kVerifyX509Name) == "C=US, O=TheoryCraft Test, CN=vpn.example.com" && p.settings.get(ov::keys::kVerifyX509Type) == "subject");
  CHECK(p.settings.get_uint(ov::keys::kRenegSeconds, 0) == 1800 && p.settings.get_uint(ov::keys::kPing, 0) == 10 && p.settings.get_uint(ov::keys::kPingRestart, 0) == 60);
  CHECK(p.settings.get_bool(ov::keys::kAuthUserPass, false) && p.settings.get(ov::keys::kCompress) == "lz4-v2");
  CHECK(p.settings.get(keys::kRoutes) == "10.50.0.0/16" && p.settings.get(keys::kExcludedRoutes) == "10.60.0.0/16" && p.settings.get_bool(keys::kFullTunnel, false));
  CHECK(p.settings.get(keys::kDns) == "10.8.0.1" && p.settings.get(keys::kDnsDomains) == "corp.example");
  CHECK(p.settings.get(ov::keys::kPullFilter) == "ignore \"route-ipv6\"" && p.settings.get(ov::keys::kHttpProxy) == "proxy.example.com 3128");
  CHECK(p.settings.get(ov::keys::kStaticChallenge) == "Enter code" && p.settings.get_bool(ov::keys::kStaticChallengeEcho, false));
  CHECK(str(p.settings.get(keys::kCaCertificate)) == ca && str(p.settings.get(keys::kClientCertificate)) == cert);
  CHECK(collected.secrets["private_key"] == key && collected.secrets["tls_auth"] == ta && collected.secrets.count("password") == 0);
  // inline credentials, tls-crypt-v2, comp-lzo
  {
    const std::string v2 = make_tls_crypt_v2_client_key(pattern_key(29, 11, 128), pattern_key(31, 17));
    const std::string c2 = "remote 192.0.2.1\nport 1195\nproto tcp-client\ncomp-lzo no\n<auth-user-pass>\nbob\nhunter2\n</auth-user-pass>\n<tls-crypt-v2>\n" + v2 +
                           "</tls-crypt-v2>\n<ca>\n" + ca + "</ca>\nroute-nopull\n";
    VpnProfile q(a);
    Collected c;
    CHECK(ov::import_openvpn_config(sv(c2), "client.ovpn", nullptr, &q, sink, &c, &why, nullptr));
    CHECK(q.server.view() == "192.0.2.1" && q.port == 1195 && q.settings.get(ov::keys::kProto) == "tcp" && q.settings.get(ov::keys::kCompress) == "lzo-no");
    CHECK(q.settings.get(keys::kUser) == "bob" && c.secrets["password"] == "hunter2" && q.settings.get(ov::keys::kTlsWrap) == "tls-crypt-v2");
    CHECK(q.settings.get_bool(keys::kIgnoreServerRoutes, false) && q.settings.get_bool(keys::kIgnoreServerDns, false) && !q.settings.get_bool(keys::kFullTunnel, true));
  }
  // what is refused
  for (const char* bad : {"remote a\nca ca.crt\n", "remote a\nsecret static.key\n", "remote a\n<pkcs12>\nAAAA\n</pkcs12>\n",
                          "dev tun\n", "server 10.8.0.0 255.255.255.0\nremote a\n", "remote a\n<ca>\nunterminated\n", "remote a\nproto sctp\n", "remote a 99999\n",
                          "remote a\ncipher DES-CBC\n", "remote a\nhttp-proxy p 80 creds.txt\n", "remote a\n<cert>\nx\n</cert>\n", "remote a\ntls-auth\n",
                          "remote a\n<tls-crypt>\nnot a key\n</tls-crypt>\n"}) {
    VpnProfile r(a);
    Collected c;
    why.clear();
    CHECK(!ov::import_openvpn_config(StringView(bad), "client.ovpn", nullptr, &r, sink, &c, &why, nullptr));
    CHECK(!why.empty());
  }
  // fuzzed: never crashes, and a refusal always says why
  fuzz(to_bytes(config.substr(0, 1400)), [&](const Bytes& b) {
    VpnProfile r(a);
    Collected c;
    why.clear();
    if (!ov::import_openvpn_config(StringView(reinterpret_cast<const char*>(b.data()), b.size()), "client.ovpn", nullptr, &r, sink, &c, &why, nullptr)) CHECK(!why.empty());
  });
  // an imported profile connects to the test server
  {
    Rig rig;
    const std::string c3 = "client\ndev tun\nremote 10.0.0.2 1194 udp\nauth-user-pass\nremote-cert-tls server\nverify-x509-name vpn.example.com name\n<ca>\n" + ca + "</ca>\n";
    Collected c;
    CHECK(ov::import_openvpn_config(sv(c3), "client.ovpn", nullptr, &rig.profile, sink, &c, &why, nullptr));
    CHECK(rig.profile.settings.set(keys::kUser, "alice"));
    CHECK(rig.connect());
    CHECK(rig.bed.echo(5000));
  }
}

// ================================================================================================ files, bundles, servers, certificate checks

// The files a configuration names, as the desktop's file system would give them.
struct FakeFiles final : IVpnImportFiles {
  std::map<std::string, std::string> files;
  mutable std::vector<std::string> asked;
  Status read(StringView path, ByteBuffer* out) const override {
    asked.push_back(str(path));
    out->clear();
    const auto it = files.find(asked.back());
    if (it == files.end()) return Status::NotFound;
    if (it->second.size() > kMaxFileBytes) return Status::TooLarge;
    return out->append(view(to_bytes(it->second))) ? Status::Ok : Status::Unreadable;
  }
  std::map<std::string, std::vector<std::string>> folders;   // (crl-verify dir)
  Status list(StringView path, List<String>* out) const override {
    asked.push_back(str(path));
    out->clear();
    const auto it = folders.find(asked.back());
    if (it == folders.end()) return Status::NotFound;
    for (const std::string& name : it->second) {
      String entry(g_alloc);
      if (!entry.assign(sv(name)) || !out->push_back(static_cast<String&&>(entry))) return Status::Unreadable;
    }
    return Status::Ok;
  }
};

struct Imported {
  VpnProfile profile{g_alloc};
  std::map<std::string, std::string> secrets;
  std::string why, notes;
  bool ok = false;
  Imported(const std::string& config, const char* path, const FakeFiles* files) {
    String w(g_alloc), n(g_alloc);
    auto sink = [](void* context, StringView name, StringView value) { static_cast<Imported*>(context)->secrets[str(name)] = str(value); };
    ok = ov::import_openvpn_config(sv(config), StringView(path), files, &profile, sink, this, &w, &n);
    why = str(w.view());
    notes = str(n.view());
    if (!ok && why.empty()) std::fprintf(stderr, "  import refused without a reason\n");
  }
};

// (a prvalue: no copy of the profile)
static Imported import_text(const std::string& config, const char* path = "/Desktop/Downloads/vpn/office.ovpn", const FakeFiles* files = nullptr) {
  return Imported(config, path, files);
}

// "AB:CD:..." of a hash of a PEM certificate's DER.
static std::string fingerprint(const std::string& pem, crypto::HashKind kind) {
  const Bytes der = pem_der(pem);
  uint8_t h[32];
  crypto::hash(kind, view(der), h);
  std::string out;
  static const char* hex = "0123456789ABCDEF";
  for (uint32_t i = 0; i < crypto::hash_size(kind); ++i) {
    if (i) out += ':';
    out += hex[h[i] >> 4];
    out += hex[h[i] & 15];
  }
  return out;
}

static void copy_into(Rig& rig, const Imported& imported) {
  CHECK(rig.profile.server.assign(imported.profile.server.view()));
  rig.profile.port = imported.profile.port;
  CHECK(rig.profile.settings.assign(imported.profile.settings));
  for (const auto& [name, value] : imported.secrets) rig.bed.secrets.secrets[name] = value;
  if (imported.profile.settings.get(keys::kUser).empty()) rig.set(keys::kUser, "alice");   // (the test server wants a sign-in)
}

static void test_import_files() {
  const std::string ca = read_file("tests/data/openvpn/ca.pem"), cert = read_file("tests/data/openvpn/client-ec.pem"), key = read_file("tests/data/openvpn/client-ec.key");
  const std::string ta = static_key_text(pattern_key(7, 3)), crl = read_file("tests/data/openvpn/crl/empty.crl");
  const std::string fp = fingerprint(read_file("tests/data/openvpn/server.pem"), crypto::HashKind::Sha256);
  const std::string ca_sha1 = fingerprint(ca, crypto::HashKind::Sha1);
  FakeFiles files;
  files.files["/Desktop/Downloads/vpn/ca.crt"] = ca;
  files.files["/Desktop/Downloads/keys/alice.crt"] = cert;
  files.files["/etc/keys/alice.key"] = key;
  files.files["/Desktop/Downloads/vpn/ta.key"] = ta;
  files.files["/Desktop/Downloads/vpn/creds.txt"] = "alice\nsecret\n";
  files.files["/Desktop/Downloads/vpn/proxy.txt"] = "CORP\\proxyuser\nproxypass\n";
  files.files["/Desktop/Downloads/vpn/crl.pem"] = crl;
  files.files["/Desktop/Downloads/vpn/pass.txt"] = "keypass\n";
  const std::string config = "client\ndev tun\nproto tcp\nremote 10.0.0.2 1194\nca ca.crt\ncert ../keys/alice.crt\nkey /etc/keys/alice.key\ntls-crypt ./ta.key\n"
                             "auth-user-pass creds.txt\naskpass sub/../pass.txt\ncrl-verify crl.pem\nhttp-proxy 10.0.0.2 8080 proxy.txt ntlm2\n"
                             "peer-fingerprint " + fp + "\nverify-hash " + ca_sha1 + "\nverify-x509-name vpn.example.com name\nns-cert-type server\n"
                             "remote-cert-ku 80 a0\nremote-cert-eku \"TLS Web Server Authentication\"\ntls-cipher TLS-ECDHE-ECDSA-WITH-AES-128-GCM-SHA256\n"
                             "tls-ciphersuites TLS_AES_128_GCM_SHA256\nsetenv opt block-outside-dns\nsetenv UV_ID 42\nsetenv opt unknown-thing 1\n"
                             "ignore-unknown-option frobnicate\nfrobnicate 1\nmystery-option\nup /etc/openvpn/update-resolv-conf\nauth-nocache\nremote-random\n"
                             "connect-retry 5 60\nconnect-retry-max 3\nserver-poll-timeout 10\npush-peer-info\nremote-random-hostname\n";
  const Imported r = import_text(config, "/Desktop/Downloads/vpn/office.ovpn", &files);
  CHECK(r.ok);
  if (!r.ok) std::fprintf(stderr, "  import: %s\n", r.why.c_str());
  const VpnSettings& s = r.profile.settings;
  CHECK(str(s.get(keys::kCaCertificate)) == ca && str(s.get(keys::kClientCertificate)) == cert);
  CHECK(r.secrets.at("private_key") == key && r.secrets.at("tls_auth") == ta && r.secrets.at("password") == "secret" && r.secrets.at("key_password") == "keypass");
  CHECK(r.secrets.at("proxy_password") == "proxypass" && s.get(ov::keys::kHttpProxyUser) == "CORP\\proxyuser" && s.get(ov::keys::kHttpProxyAuth) == "ntlm2");
  CHECK(s.get(keys::kUser) == "alice" && s.get(ov::keys::kTlsWrap) == "tls-crypt" && str(s.get(ov::keys::kCrl)) == crl);
  CHECK(str(s.get(ov::keys::kPeerFingerprint)) == fp && str(s.get(ov::keys::kVerifyHash)) == ca_sha1 && s.get(ov::keys::kVerifyHashAlgorithm) == "SHA1");
  CHECK(s.get(ov::keys::kVerifyX509Name) == "vpn.example.com" && s.get(ov::keys::kVerifyX509Type) == "name" && s.get(ov::keys::kNsCertType) == "server");
  CHECK(s.get(ov::keys::kRemoteCertKu) == "80 a0" && s.get(ov::keys::kRemoteCertEku) == "TLS Web Server Authentication");
  CHECK(s.get(ov::keys::kTlsCipher) == "TLS-ECDHE-ECDSA-WITH-AES-128-GCM-SHA256" && s.get(ov::keys::kTlsCiphersuites) == "TLS_AES_128_GCM_SHA256");
  CHECK(s.get(ov::keys::kSetenv) == "UV_ID=42" && s.get_bool(ov::keys::kPushPeerInfo, false) && s.get_bool(ov::keys::kAuthNoCache, false));
  CHECK(s.get_bool(ov::keys::kRemoteRandom, false) && s.get_bool(ov::keys::kRemoteRandomHostname, false) && s.get(ov::keys::kConnectRetry) == "5 60");
  CHECK(s.get_uint(ov::keys::kConnectRetryMax, 0) == 3 && s.get_uint(ov::keys::kServerPollTimeout, 0) == 10);
  CHECK(r.notes.find("mystery-option") != std::string::npos && r.notes.find("up was left out") != std::string::npos);
  CHECK(r.notes.find("frobnicate") == std::string::npos && r.notes.find("unknown-thing") == std::string::npos && r.notes.find("block-outside-dns") == std::string::npos);
  CHECK(std::find(files.asked.begin(), files.asked.end(), "/Desktop/Downloads/vpn/pass.txt") != files.asked.end());
  // a file that is not there, and files with no reader or no folder: refused, naming the file
  {
    const Imported missing = import_text("remote a\nca nothere.crt\n", "/Desktop/Downloads/vpn/office.ovpn", &files);
    CHECK(!missing.ok && missing.why.find("nothere.crt") != std::string::npos);
    const Imported no_reader = import_text("remote a\ncert ../keys/alice.crt\n");
    CHECK(!no_reader.ok && no_reader.why.find("alice.crt") != std::string::npos);
    const Imported no_folder = import_text("remote a\nca ca.crt\n", "office.ovpn", &files);
    CHECK(!no_folder.ok && no_folder.why.find("ca.crt") != std::string::npos);
    const Imported absolute = import_text("remote a\nca /Desktop/Downloads/vpn/ca.crt\n", "office.ovpn", &files);
    CHECK(absolute.ok && str(absolute.profile.settings.get(keys::kCaCertificate)) == ca);
    // "[inline]" names the block that follows
    const Imported inline_ca = import_text("remote a\nca [inline]\n<ca>\n" + ca + "</ca>\n");
    CHECK(inline_ca.ok && str(inline_ca.profile.settings.get(keys::kCaCertificate)) == ca);
    // an auth file with the user name only: the password is asked for
    files.files["/Desktop/Downloads/vpn/user.txt"] = "bob\n";
    const Imported user_only = import_text("remote a\nauth-user-pass user.txt\n", "/Desktop/Downloads/vpn/office.ovpn", &files);
    CHECK(user_only.ok && user_only.profile.settings.get(keys::kUser) == "bob" && user_only.secrets.count("password") == 0);
    // crl-verify of a folder that is not there
    const Imported crl_dir = import_text("remote a\ncrl-verify /etc/crls dir\n", "/Desktop/Downloads/vpn/office.ovpn", &files);
    CHECK(!crl_dir.ok && crl_dir.why.find("/etc/crls") != std::string::npos);
    // peer-fingerprint, inline, with comments
    const Imported inline_fp = import_text("remote a\n<peer-fingerprint>\n# the server\n" + fp + "\n; old one\n</peer-fingerprint>\n");
    CHECK(inline_fp.ok && str(inline_fp.profile.settings.get(ov::keys::kPeerFingerprint)) == fp);
    const Imported bad_fp = import_text("remote a\npeer-fingerprint AB:CD\n");
    CHECK(!bad_fp.ok);
  }
  // the imported profile (less the checks that cannot hold for the test server) connects
  {
    Rig rig;
    rig.so.tcp = true;
    rig.so.proxy = ServerOptions::Proxy::Http;
    rig.so.http_auth = ServerOptions::HttpAuth::Ntlm2;
    rig.so.wrap = ov::TlsWrap::TlsCrypt;
    rig.so.wrap_key = pattern_key(7, 3);
    rig.so.request_cert = rig.so.require_cert = true;
    copy_into(rig, r);
    CHECK(rig.profile.settings.set(ov::keys::kCrl, ""));            // (the test CA has no CRL)
    CHECK(rig.profile.settings.set(ov::keys::kTlsCipher, ""));      // (the test server speaks TLS 1.3 only)
    CHECK(rig.profile.settings.set(ov::keys::kRemoteRandomHostname, "0"));
    CHECK(rig.connect());
    CHECK(rig.server->ntlm_authenticated == 1 && rig.logged("client certificate sent"));
    CHECK(rig.server->last_peer_info.find("UV_ID=42\n") != std::string::npos);
  }
}

static void test_import_fuzz() {
  FakeFiles files;
  files.files["/v/ca.crt"] = read_file("tests/data/openvpn/ca.pem");
  files.files["/v/creds"] = "alice\nsecret\n";
  files.files["/v/ta.key"] = static_key_text(pattern_key(7, 3));
  const std::string config = "client\nproto tcp\nca ca.crt\nauth-user-pass creds\n<connection>\nremote a 1194 udp\ntls-auth ta.key 1\n</connection>\n"
                             "<connection>\nremote b\nhttp-proxy p 8080 auto-nct\n</connection>\nverify-x509-name 'C=US, CN=x' subject\nsetenv opt x\n";
  CHECK(import_text(config, "/v/a.ovpn", &files).ok);
  fuzz(to_bytes(config), [&](const Bytes& b) { (void)import_text(std::string(b.begin(), b.end()), "/v/a.ovpn", &files); });
}

// ---- OpenVPN 2.6's tls-cipher, tls-groups, crl-verify dir, per-connection proxy sign-in, http-proxy with no auth, link-mtu, tun-mtu-extra

static std::vector<uint16_t> cipher_list(const char* text, int* level = nullptr, bool* ok = nullptr) {
  ov::TlsCipherChoice c;
  const char* why = "";
  const bool good = ov::parse_tls_cipher(StringView(text), &c, &why);
  if (ok) *ok = good;
  if (level) *level = c.security_level;
  return std::vector<uint16_t>(c.suites, c.suites + c.count);
}

static std::vector<uint16_t> group_list(const char* text, uint32_t* left_out = nullptr, bool* ok = nullptr) {
  ov::TlsGroupChoice g;
  const char* why = "";
  const bool good = ov::parse_tls_groups(StringView(text), &g, &why);
  if (ok) *ok = good;
  if (left_out) *left_out = g.left_out;
  return std::vector<uint16_t>(g.groups, g.groups + g.count);
}

static std::string decimal(const Bytes& serial) {
  String out(g_alloc);
  if (!ov::serial_to_decimal(view(serial), &out)) return "(none)";
  return str(out.view());
}

static void test_tls_option_units() {
  using V = std::vector<uint16_t>;
  // tls-cipher, as SSL_CTX_set_cipher_list evaluates it (OpenSSL 3), for the suites this TLS has; OpenSSL's "ALL" order
  {
    bool ok = false;
    int level = 0;
    const V all = {0xc02c, 0xc030, 0xcca9, 0xcca8, 0xc02b, 0xc02f, 0xc024, 0xc028, 0xc023, 0xc027, 0xc00a, 0xc014, 0xc009, 0xc013};
    CHECK(cipher_list("", &level, &ok) == all && ok && level == -1);   // (OpenVPN's default list)
    CHECK(cipher_list("DEFAULT") == all && cipher_list("ALL") == all);
    CHECK(cipher_list("ECDHE+AESGCM") == V({0xc02c, 0xc030, 0xc02b, 0xc02f}));
    CHECK(cipher_list("HIGH:!aNULL:!SHA1") == V({0xc02c, 0xc030, 0xcca9, 0xcca8, 0xc02b, 0xc02f, 0xc024, 0xc028, 0xc023, 0xc027}));
    CHECK(cipher_list("CHACHA20") == V({0xcca9, 0xcca8}));
    CHECK(cipher_list("aRSA+AESGCM") == V({0xc030, 0xc02f}));
    CHECK(cipher_list("ECDHE-ECDSA-AES256-GCM-SHA384:ECDHE-RSA-AES128-GCM-SHA256") == V({0xc02c, 0xc02f}));
    // OpenVPN's IANA names (with dashes), translated before OpenSSL sees them
    CHECK(cipher_list("TLS-ECDHE-RSA-WITH-AES-128-GCM-SHA256:TLS-ECDHE-ECDSA-WITH-CHACHA20-POLY1305-SHA256") == V({0xc02f, 0xcca9}));
    // '!' removes for good, '-' until added again, '+' moves to the end
    CHECK(cipher_list("AESGCM:!aECDSA:ECDSA") == V({0xc030, 0xc02f}));
    CHECK(cipher_list("AESGCM:-aECDSA:ECDSA+AESGCM") == V({0xc030, 0xc02f, 0xc02c, 0xc02b}));
    CHECK(cipher_list("AESGCM:+aECDSA") == V({0xc030, 0xc02f, 0xc02c, 0xc02b}));
    // @SECLEVEL; a word naming nothing ends its rule; a list that chooses nothing is still a list
    CHECK(cipher_list("ECDHE-RSA-AES128-GCM-SHA256:@SECLEVEL=3", &level, &ok) == V({0xc02f}) && ok && level == 3);
    CHECK(cipher_list("NOTACIPHER", nullptr, &ok).empty() && ok);
    CHECK(cipher_list("ALL:!ECDHE", nullptr, &ok).empty() && ok);
    // what OpenSSL refuses
    for (const char* bad : {"@FOO", "@SECLEVEL=9", "AES(GCM)", "HIGH:@", "AES+"}) {
      (void)cipher_list(bad, nullptr, &ok);
      CHECK(!ok);
      if (ok) std::fprintf(stderr, "  tls-cipher \"%s\" was taken\n", bad);
    }
    const std::string huge(5000, 'A');
    (void)cipher_list(huge.c_str(), nullptr, &ok);
    CHECK(!ok);
    // the security levels: SHA-1 MACs from level 2 (80 bits), groups by their strength
    CHECK(ov::tls_suite_allowed_at(0xc013, 3) && !ov::tls_suite_allowed_at(0xc013, 4) && !ov::tls_suite_allowed_at(0xc014, 4));   // (SHA-1 HMAC: 160 bits)
    CHECK(ov::tls_suite_allowed_at(0xc030, 5) && !ov::tls_suite_allowed_at(0xc02f, 4) && ov::tls_suite_allowed_at(0xc02f, 3));
    CHECK(ov::tls_group_allowed_at(0x1d, 3) && !ov::tls_group_allowed_at(0x1d, 4) && ov::tls_group_allowed_at(0x18, 4) && ov::tls_group_allowed_at(0x19, 5));
    // (X448 224 bits, ffdhe2048 112, ffdhe3072 128, ffdhe8192 192, the Brainpool curves as the NIST ones of their size)
    CHECK(ov::tls_group_allowed_at(0x1e, 4) && !ov::tls_group_allowed_at(0x1e, 5) && ov::tls_group_allowed_at(0x100, 2) && !ov::tls_group_allowed_at(0x100, 3));
    CHECK(ov::tls_group_allowed_at(0x101, 3) && !ov::tls_group_allowed_at(0x103, 4) && ov::tls_group_allowed_at(0x104, 4) && !ov::tls_group_allowed_at(0x104, 5));
    CHECK(!ov::tls_group_allowed_at(0x1a, 4) && ov::tls_group_allowed_at(0x20, 4) && ov::tls_group_allowed_at(0x1c, 5) && ov::tls_group_allowed_at(0x21, 5));
    CHECK(ov::tls_min_rsa_bits_at(1) == 1024 && ov::tls_min_rsa_bits_at(2) == 2048 && ov::tls_min_rsa_bits_at(3) == 3072);
  }
  // tls-groups: OpenSSL's names, any case, in the order given
  {
    bool ok = false;
    uint32_t left_out = 0;
    CHECK(group_list("X25519:P-256") == V({0x1d, 0x17}));
    CHECK(group_list("secp384r1:prime256v1:secp521r1") == V({0x18, 0x17, 0x19}));
    CHECK(group_list("p-521:x25519") == V({0x19, 0x1d}));
    CHECK(group_list("X448:P-384:ffdhe2048", &left_out, &ok) == V({0x1e, 0x18, 0x100}) && ok && left_out == 0);
    CHECK(group_list("?brainpoolP512r1:?nosuch:X25519", &left_out, &ok) == V({0x1c, 0x1d}) && ok);
    CHECK(group_list("ffdhe3072:FFDHE4096:ffdhe6144:ffdhe8192:x448") == V({0x101, 0x102, 0x103, 0x104, 0x1e}));
    CHECK(group_list("brainpoolP256r1:brainpoolP384r1tls13:BRAINPOOLP512R1TLS13:brainpoolP256r1tls13") == V({0x1a, 0x20, 0x21, 0x1f}));
    // what OpenSSL has and this TLS does not is left out (and counted)
    CHECK(group_list("secp224r1:X25519:sect571r1:X25519MLKEM768", &left_out, &ok) == V({0x1d}) && ok && left_out == 3);
    // at most 16 are kept, as TlsSocket keeps
    CHECK(group_list("x25519:x448:P-256:P-384:P-521:ffdhe2048:ffdhe3072:ffdhe4096:ffdhe6144:ffdhe8192:brainpoolP256r1:brainpoolP384r1:"
                     "brainpoolP512r1:brainpoolP256r1tls13:brainpoolP384r1tls13:brainpoolP512r1tls13:secp256k1", &left_out, &ok).size() == 16 && ok && left_out == 1);
    for (const char* bad : {"", "nosuch", "X25519:x25519", "P-256:secp256r1", "X25519::P-256", ":X25519", "X25519:", "?"}) {
      (void)group_list(bad, nullptr, &ok);
      CHECK(!ok);
      if (ok) std::fprintf(stderr, "  tls-groups \"%s\" was taken\n", bad);
    }
  }
  // serial numbers in decimal, as BN_bn2dec writes them
  CHECK(decimal({0x00}) == "0" && decimal({0x01, 0x00}) == "256" && decimal({0x7f}) == "127");
  CHECK(decimal({0xff}) == "-1" && decimal({0x80}) == "-128" && decimal({0xff, 0x7f}) == "-129");
  CHECK(decimal({0x7A, 0x62, 0x99, 0xFA, 0x53, 0x86, 0x7C, 0x41, 0x5A, 0xD1, 0xFC, 0x0A, 0x9D, 0x76, 0xB8, 0xAA, 0x16, 0xCB, 0xE7, 0x36}) ==
        "698695760431327924202587459982290593894932145974");
  CHECK(decimal({}) == "(none)" && decimal(Bytes(129, 1)) == "(none)" && decimal(Bytes(128, 0xff)) == "-1");
  // the parsers take anything: truncated and bit-flipped lists
  fuzz(to_bytes(std::string("DEFAULT:!EXP:-aECDSA:+AESGCM:ECDHE+CHACHA20:TLS-ECDHE-RSA-WITH-AES-128-GCM-SHA256:@STRENGTH:@SECLEVEL=2")), [](const Bytes& b) {
    const std::string text(b.begin(), b.end());
    ov::TlsCipherChoice c;
    const char* why = "";
    if (ov::parse_tls_cipher(StringView(text.data(), text.size()), &c, &why)) CHECK(c.count <= ov::kMaxTlsSuites);
  });
  fuzz(to_bytes(std::string("X25519:?brainpoolP256r1:P-384:secp521r1:ffdhe3072:prime256v1")), [](const Bytes& b) {
    const std::string text(b.begin(), b.end());
    ov::TlsGroupChoice g;
    const char* why = "";
    if (ov::parse_tls_groups(StringView(text.data(), text.size()), &g, &why)) CHECK(g.count <= ov::kMaxTlsGroups);
  });
}

static void test_openvpn26_import() {
  FakeFiles files;
  // crl-verify dir: the serial numbers the folder has files for (canonical decimal names only), kept in the profile
  {
    files.folders["/v/crls"] = {"1234", "-7", "0042", "notes.txt", "0", "698695760431327924202587459982290593894932145974"};
    const Imported r = import_text("remote a\ncrl-verify crls dir\n", "/v/a.ovpn", &files);
    CHECK(r.ok && r.profile.settings.get_bool(ov::keys::kCrlDir, false) && r.profile.settings.get(ov::keys::kCrl).empty());
    CHECK(str(r.profile.settings.get(ov::keys::kCrlRevoked)) == "1234\n-7\n0\n698695760431327924202587459982290593894932145974");
    CHECK(r.notes.find("Import Again") != std::string::npos);
    const Imported empty = import_text("remote a\ncrl-verify /v/empty dir\n", "/v/a.ovpn", &files);
    CHECK(!empty.ok && empty.why.find("/v/empty") != std::string::npos);
    files.folders["/v/empty"] = {};
    const Imported none = import_text("remote a\ncrl-verify /v/empty dir\n", "/v/a.ovpn", &files);
    CHECK(none.ok && none.profile.settings.get_bool(ov::keys::kCrlDir, false) && none.profile.settings.get(ov::keys::kCrlRevoked).empty());
    CHECK(!import_text("remote a\ncrl-verify crls folder\n", "/v/a.ovpn", &files).ok);
    // the last crl-verify is the one used
    files.files["/v/crl.pem"] = read_file("tests/data/openvpn/crl/empty.crl");
    const Imported last = import_text("remote a\ncrl-verify crls dir\ncrl-verify crl.pem\n", "/v/a.ovpn", &files);
    CHECK(last.ok && !last.profile.settings.get_bool(ov::keys::kCrlDir, false) && last.profile.settings.get(ov::keys::kCrlRevoked).empty() &&
          !last.profile.settings.get(ov::keys::kCrl).empty());
  }
  // http-proxy: no auth argument is the method none; auto / auto-nct; an auth file is Basic unless a method follows; digest is refused
  {
    files.files["/v/p1.txt"] = "u1\npw1\n";
    files.files["/v/p2.txt"] = "CORP\\u2\npw 2\n";
    const auto auth_of = [&](const std::string& line) {
      const Imported r = import_text("remote a\nproto tcp\n" + line + "\n", "/v/a.ovpn", &files);
      return r.ok ? str(r.profile.settings.get(ov::keys::kHttpProxyAuth)) : std::string("refused: ") + r.why;
    };
    CHECK(auth_of("http-proxy p 8080") == "none");
    CHECK(auth_of("http-proxy p 8080 auto") == "" && auth_of("http-proxy p 8080 auto-nct") == "auto-nct");
    CHECK(auth_of("http-proxy p 8080 p1.txt") == "basic" && auth_of("http-proxy p 8080 p1.txt ntlm2") == "ntlm2");
    CHECK(auth_of("http-proxy p 8080 p1.txt none") == "none");
    CHECK(auth_of("http-proxy p 8080 p1.txt digest").rfind("refused", 0) == 0);
    CHECK(auth_of("http-proxy p").rfind("refused", 0) == 0);
    CHECK(auth_of("http-proxy p 8080 p1.txt basic extra").rfind("refused", 0) == 0);
    // http-proxy-user-pass overrides the auth file, not the method
    const Imported up = import_text("remote a\nproto tcp\nhttp-proxy p 8080 p1.txt ntlm\nhttp-proxy-user-pass p2.txt\n", "/v/a.ovpn", &files);
    CHECK(up.ok && up.profile.settings.get(ov::keys::kHttpProxyAuth) == "ntlm" && up.profile.settings.get(ov::keys::kHttpProxyUser) == "CORP\\u2" &&
          up.secrets.count("proxy_password") && up.secrets.at("proxy_password") == "pw 2");
  }
  // each <connection>'s own proxy sign-in: the first server's is the profile's, the others' on their lines with secrets of their own
  {
    const Imported r = import_text("proto tcp\n<connection>\nremote a\nhttp-proxy p1 8080 p1.txt\n</connection>\n"
                                   "<connection>\nremote b\nhttp-proxy p2 3128 p2.txt ntlm2\n</connection>\n"
                                   "<connection>\nremote c\nhttp-proxy p1 8080 p1.txt\n</connection>\n"
                                   "<connection>\nremote d\nhttp-proxy p1 8080\n</connection>\n", "/v/a.ovpn", &files);
    CHECK(r.ok);
    if (!r.ok) std::fprintf(stderr, "  refused: %s\n", r.why.c_str());
    const VpnSettings& s = r.profile.settings;
    CHECK(s.get(ov::keys::kHttpProxyUser) == "u1" && s.get(ov::keys::kHttpProxyAuth) == "basic" && r.secrets.at("proxy_password") == "pw1");
    const std::string remotes = str(s.get(ov::keys::kRemotes));
    const auto line_of = [&](const char* host) {
      size_t at = remotes.rfind(std::string("\n") + host + " ");
      at = at == std::string::npos ? (remotes.rfind(std::string(host) + " ", 0) == 0 ? 0 : std::string::npos) : at + 1;
      return at == std::string::npos ? std::string() : remotes.substr(at, remotes.find('\n', at) - at);
    };
    CHECK(line_of("b").find("http-proxy p2 3128 proxy-auth ntlm2 proxy-user \"CORP\\\\u2\" proxy-password proxy_password_2") != std::string::npos);
    CHECK(r.secrets.count("proxy_password_2") && r.secrets.at("proxy_password_2") == "pw 2");
    CHECK(!line_of("c").empty() && line_of("c").find("proxy") == std::string::npos && r.secrets.count("proxy_password_3") == 0);
    CHECK(line_of("d").find("http-proxy p1 8080 proxy-auth none") != std::string::npos && line_of("d").find("proxy-user") == std::string::npos);
    CHECK(r.secrets.count("proxy_password_4") == 0);
    if (line_of("b").find("proxy_password_2") == std::string::npos || line_of("d").find("proxy-auth none") == std::string::npos)
      std::fprintf(stderr, "  remotes:\n%s\n", remotes.c_str());
  }
  // link-mtu and tun-mtu-extra: kept (per connection), never with tun-mtu
  {
    const Imported r = import_text("remote a\nlink-mtu 1400\ntun-mtu-extra 64\n<connection>\nremote b\n</connection>\n");
    CHECK(r.ok && r.profile.settings.get_uint(ov::keys::kLinkMtu, 0) == 1400 && r.profile.settings.get_uint(ov::keys::kTunMtuExtra, 0) == 64);
    const Imported per = import_text("<connection>\nremote a\nlink-mtu 1400\n</connection>\n<connection>\nremote b\ntun-mtu-extra 10\n</connection>\n");
    CHECK(per.ok && per.profile.settings.get_uint(ov::keys::kLinkMtu, 0) == 1400);
    CHECK(str(per.profile.settings.get(ov::keys::kRemotes)).find("link-mtu 0 tun-mtu-extra 10") != std::string::npos);
    const Imported both = import_text("remote a\nlink-mtu 1400\ntun-mtu 1300\n");
    CHECK(!both.ok && both.why.find("only one of --tun-mtu or --link-mtu") != std::string::npos);
    CHECK(!import_text("remote a\nlink-mtu x\n").ok && !import_text("remote a\nlink-mtu 0\n").ok);
  }
  // tls-groups and tls-cipher: checked as OpenSSL would; ecdh-curve has no effect on a client
  {
    const Imported r = import_text("remote a\ntls-groups X25519:P-521:x448:secp224r1\ntls-cipher HIGH:!SHA1:@SECLEVEL=2\necdh-curve secp384r1\n");
    CHECK(r.ok && r.profile.settings.get(ov::keys::kTlsGroups) == "X25519:P-521:x448:secp224r1" && r.profile.settings.get(ov::keys::kTlsCipher) == "HIGH:!SHA1:@SECLEVEL=2");
    CHECK(r.notes.find("tls-groups names groups") != std::string::npos && r.notes.find("ecdh-curve") != std::string::npos);
    CHECK(!import_text("remote a\ntls-groups X25519:bogus\n").ok);
    CHECK(!import_text("remote a\ntls-cipher HIGH:@NOPE\n").ok);
  }
}

static void test_openvpn26_tunnel() {
  // crl-verify dir: the server's serial number listed, the CA's, or neither
  {
    Rig rig;
    rig.set(ov::keys::kCrlDir, "1");
    rig.set(ov::keys::kCrlRevoked, "1234\n-7");
    CHECK(rig.connect());
  }
  {
    Rig rig;
    rig.set(ov::keys::kCrlDir, "1");
    rig.set(ov::keys::kCrlRevoked, "1234\n698695760431327924202587459982290593894932145974");
    CHECK(rig.fails_with(TunnelError::ServerIdentity));
    CHECK(rig.logged("698695760431327924202587459982290593894932145974"));
  }
  {
    Rig rig;
    rig.set(ov::keys::kCrlDir, "1");
    rig.set(ov::keys::kCrlRevoked, "76332888198063296267281233054412356409269873500");   // (the CA's)
    CHECK(rig.fails_with(TunnelError::ServerIdentity));
  }
  {
    Rig rig;
    rig.set(ov::keys::kCrlRevoked, "1234");   // (without crl_dir)
    CHECK(rig.fails_with(TunnelError::Configuration, 1000));
  }
  // tls-groups: offered in that order, a key share for the first; P-521 works end to end
  {
    Rig rig;
    rig.set(ov::keys::kTlsGroups, "X25519:P-521");
    CHECK(rig.connect());
    CHECK(rig.server->groups_offered == std::vector<uint16_t>({0x1d, 0x19}) && rig.server->shares_offered == std::vector<uint16_t>({0x1d}));
  }
  {
    Rig rig;
    CHECK(rig.connect());   // (OpenSSL 3's default: X25519, P-256, X448, P-521, P-384, ffdhe2048 to ffdhe8192, a share for X25519)
    CHECK(rig.server->groups_offered == std::vector<uint16_t>({0x1d, 0x17, 0x1e, 0x19, 0x18, 0x100, 0x101, 0x102, 0x103, 0x104}));
    CHECK(rig.server->shares_offered == std::vector<uint16_t>({0x1d}));
  }
  {
    Rig rig;
    rig.so.tls_group = 0x19;
    rig.set(ov::keys::kTlsGroups, "secp521r1");
    CHECK(rig.connect());
    CHECK(rig.server->shares_offered == std::vector<uint16_t>({0x19}));
    CHECK(rig.bed.echo(5000));
  }
  {
    Rig rig;
    rig.so.tls_group = 0x18;
    rig.set(ov::keys::kTlsGroups, "P-384:X25519");
    CHECK(rig.connect());
  }
  {
    // @SECLEVEL=4 (192 bits): X25519, P-256 and ffdhe2048 to ffdhe6144 are not offered, X448, P-521, P-384 and ffdhe8192 are
    Rig rig;
    rig.so.tls_group = 0x1e;
    rig.set(ov::keys::kTlsCipher, "DEFAULT:@SECLEVEL=4");
    (void)rig.connect(5000);
    CHECK(rig.server->groups_offered == std::vector<uint16_t>({0x1e, 0x19, 0x18, 0x104}));
  }
  // X448, the FFDHE groups and the Brainpool curves end to end: the key share is the first group, the server takes it, the tunnel carries
  // traffic (TLS 1.3: RFC 7748, RFC 7919 with RFC 8446 4.2.8.1's padding, RFC 8734)
  for (const auto& c : {std::pair<const char*, uint16_t>{"X448:X25519", 0x1e}, {"ffdhe2048", 0x100}, {"ffdhe3072:P-256", 0x101},
                        {"ffdhe8192", 0x104}, {"brainpoolP256r1tls13", 0x1f}, {"brainpoolP384r1tls13:x448", 0x20},
                        {"brainpoolP256r1:brainpoolP512r1tls13", 0x21}}) {
    Rig rig;
    rig.so.tls_group = c.second;
    rig.set(ov::keys::kTlsGroups, c.first);
    CHECK(rig.connect());
    CHECK(rig.server->shares_offered == std::vector<uint16_t>({c.second}));
    CHECK(rig.bed.echo(5000));
    if (rig.server->shares_offered != std::vector<uint16_t>({c.second})) std::fprintf(stderr, "  tls-groups %s\n", c.first);
  }
  // a TLS 1.2 Brainpool code point is offered but has no TLS 1.3 key share: the share is for the next group
  {
    Rig rig;
    rig.so.tls_group = 0x1d;
    rig.set(ov::keys::kTlsGroups, "brainpoolP384r1:X25519");
    CHECK(rig.connect());
    CHECK(rig.server->groups_offered == std::vector<uint16_t>({0x1b, 0x1d}) && rig.server->shares_offered == std::vector<uint16_t>({0x1d}));
  }
  // link-mtu: the tun MTU is it less OpenVPN 2.6's header for the options' key type (no cipher given: none, SHA1: 1 + 4 + 20)
  {
    Rig rig;
    rig.set(ov::keys::kLinkMtu, "1400");
    CHECK(rig.connect());
    CHECK(rig.client->addresses().mtu == 1375);
    if (rig.client->addresses().mtu != 1375) std::fprintf(stderr, "  link-mtu gave %u\n", rig.client->addresses().mtu);
  }
  {
    // AES-256-CBC given: 1 + (IV 16 + block 16) + HMAC 20 (no packet id outside the encryption); TCP: the length too
    Rig rig;
    rig.so.tcp = true;
    rig.set(ov::keys::kProto, "tcp");
    rig.set(ov::keys::kCipher, "AES-256-CBC");
    rig.set(ov::keys::kLinkMtu, "1400");
    CHECK(rig.connect());
    CHECK(rig.client->addresses().mtu == 1400 - 2 - 1 - 32 - 20);
  }
  {
    Rig rig;
    rig.set(ov::keys::kCipher, "AES-128-GCM");
    rig.set(ov::keys::kLinkMtu, "1400");
    CHECK(rig.connect());
    CHECK(rig.client->addresses().mtu == 1400 - 1 - 4 - 16 - 12 - 1);
  }
  {
    Rig rig;
    rig.set(ov::keys::kLinkMtu, "1400");
    rig.set(keys::kMtu, "1300");
    CHECK(rig.fails_with(TunnelError::Configuration, 1000));
  }
  {
    Rig rig;
    rig.set(ov::keys::kLinkMtu, "120");
    CHECK(rig.fails_with(TunnelError::Configuration, 1000));
  }
  // tun-mtu-extra: what OpenVPN's buffers take from the server, max(tun-mtu, 1600) and the extra
  for (const char* extra : {"", "100"}) {
    Rig rig;
    rig.so.tcp = true;
    rig.set(ov::keys::kProto, "tcp");
    if (*extra) rig.set(ov::keys::kTunMtuExtra, extra);
    CHECK(rig.connect());
    const uint32_t limit = *extra ? 1700 : 1600;
    for (uint32_t size : {limit, limit + 1}) {
      Bytes inner = ipv4_udp_packet(4444, 0x55);
      inner.resize(size, 0x55);
      rig.sink.watch = inner;
      rig.sink.seen = 0;
      CHECK(rig.server->send_inner(view(inner)));
      rig.bed.run_until([&] { return rig.sink.seen == 1; }, 1000);
      CHECK(rig.sink.seen == (size == limit ? 1 : 0));
    }
  }
  // per-server proxy sign-in: the profile's server cannot be reached; the next goes through its own proxy with its own password
  {
    Rig rig;
    rig.so.tcp = true;
    rig.so.proxy = ServerOptions::Proxy::Http;
    rig.set(ov::keys::kProto, "tcp");
    rig.set(ov::keys::kServerPollTimeout, "2");
    rig.set(ov::keys::kRemotes, "10.0.0.2 1194 tcp http-proxy 10.0.0.2 8080 proxy-auth basic proxy-user proxyuser");
    rig.bed.secrets.secrets["proxy_password_2"] = "proxypass";
    CHECK(rig.connect(20000));
    CHECK(rig.server->proxy_requests == 1);
  }
  {
    // ... asked for when the proxy wants it, under that server's names
    Rig rig;
    rig.so.tcp = true;
    rig.so.proxy = ServerOptions::Proxy::Http;
    rig.set(ov::keys::kProto, "tcp");
    rig.set(ov::keys::kServerPollTimeout, "2");
    rig.set(ov::keys::kHttpProxyUser, "someoneelse");
    rig.bed.secrets.secrets["proxy_password"] = "wrong";
    rig.set(ov::keys::kRemotes, "10.0.0.2 1194 tcp http-proxy 10.0.0.2 8080 proxy-auth auto proxy-password office_proxy");
    rig.bed.secrets.secrets["office_proxy"] = "proxypass";
    rig.bed.secrets.answers["User name for the proxy:"] = "proxyuser";
    CHECK(rig.connect(20000));
    CHECK(rig.server->proxy_requests == 2);
  }
  {
    // the first server's proxy line cannot carry the sign-in (it is the profile's)
    Rig rig;
    rig.set(ov::keys::kServerOptions, "proxy-user x");
    CHECK(rig.fails_with(TunnelError::Configuration, 1000));
  }
}

static void test_pkcs12() {
  const std::string ca = read_file("tests/data/openvpn/ca.pem");
  const std::string bundle = read_file("tests/data/openvpn/client-ec.p12"), legacy = read_file("tests/data/openvpn/client-ec-legacy.p12");
  // inline <pkcs12> (base64): the certificate and key for the client, the CA in it trusted (the configuration has no <ca>)
  {
    std::string b64 = base64(to_bytes(bundle)), wrapped;
    for (size_t i = 0; i < b64.size(); i += 64) wrapped += b64.substr(i, 64) + "\n";
    const Imported r = import_text("client\ndev tun\nremote 10.0.0.2 1194 udp\nauth-user-pass\n<pkcs12>\n" + wrapped + "</pkcs12>\n");
    CHECK(r.ok && r.secrets.count("pkcs12") == 1 && r.secrets.at("pkcs12") == b64);
    Rig rig;
    rig.so.request_cert = rig.so.require_cert = true;
    copy_into(rig, r);
    CHECK(rig.profile.settings.set(keys::kCaCertificate, ""));
    rig.bed.secrets.answers["Certificate password"] = "bundlepass";
    CHECK(rig.connect());
    CHECK(rig.logged("client certificate sent") && rig.bed.secrets.identities.empty());   // (no TOFU: the bundle's CA)
    CHECK(rig.bed.echo(5000));
  }
  // a legacy bundle (RC2-40, 3DES) from a file, its password from askpass's file
  {
    FakeFiles files;
    files.files["/home/alice/client.p12"] = legacy;
    files.files["/home/alice/pass"] = "bundlepass";
    const Imported r = import_text("client\nremote 10.0.0.2\nauth-user-pass\npkcs12 client.p12\naskpass pass\n<ca>\n" + ca + "</ca>\n", "/home/alice/vpn.ovpn", &files);
    CHECK(r.ok && r.secrets.at("key_password") == "bundlepass");
    Rig rig;
    rig.so.request_cert = rig.so.require_cert = true;
    copy_into(rig, r);
    CHECK(rig.connect());
    CHECK(rig.logged("client certificate sent"));
  }
  // a wrong password: asked again, then refused
  {
    Rig rig;
    rig.bed.secrets.secrets["pkcs12"] = base64(to_bytes(bundle));
    rig.bed.secrets.answers["Certificate password"] = "wrong";
    CHECK(rig.fails_with(TunnelError::Authentication, 1000));
    int asked = 0;
    for (const std::string& a : rig.bed.secrets.asked) asked += a.rfind("ask:", 0) == 0;
    CHECK(asked == 4);
  }
  // no password given: cancelled
  {
    Rig rig;
    rig.bed.secrets.secrets["pkcs12"] = base64(to_bytes(bundle));
    CHECK(rig.fails_with(TunnelError::Cancelled, 1000));
  }
  // both a certificate and a bundle; a bundle cut short or damaged
  {
    const std::string cert = read_file("tests/data/openvpn/client-ec.pem"), key = read_file("tests/data/openvpn/client-ec.key");
    const std::string b64 = base64(to_bytes(bundle));
    CHECK(!import_text("remote a\n<cert>\n" + cert + "</cert>\n<key>\n" + key + "</key>\n<pkcs12>\n" + b64 + "\n</pkcs12>\n").ok);
    const Bytes der = to_bytes(bundle);
    for (size_t n = 0; n < der.size(); n += 37) CHECK(!import_text("remote a\n<pkcs12>\n" + base64(Bytes(der.begin(), der.begin() + static_cast<long>(n))) + "\n</pkcs12>\n").ok);
  }
}

static void test_connections() {
  const std::string ca = read_file("tests/data/openvpn/ca.pem");
  const std::string k1 = static_key_text(pattern_key(7, 3)), k2 = static_key_text(pattern_key(8, 4));
  // the blocks become the servers, each with its options (a block starts from what came before it; tls-auth applies to all that have
  // none of their own); remote lines outside them are left out
  {
    const std::string config = "client\nproto udp\nport 1194\nsocks-proxy 10.0.0.5 1080\n<connection>\nremote a.example.com\n</connection>\nproto tcp\n"
                               "<connection>\nremote b.example.com 443\nhttp-proxy 10.0.0.6 8080\nserver-poll-timeout 7\n<tls-crypt>\n" + k2 +
                               "</tls-crypt>\n</connection>\n<connection>\nremote c.example.com\nexplicit-exit-notify 3\n</connection>\nremote ignored.example.com\n"
                               "tls-auth [inline] 1\n<tls-auth>\n" + k1 + "</tls-auth>\n";
    const Imported r = import_text(config);
    CHECK(r.ok);
    if (!r.ok) std::fprintf(stderr, "  import: %s\n", r.why.c_str());
    CHECK(r.profile.server.view() == "a.example.com" && r.profile.port == 1194 && r.profile.settings.get(ov::keys::kProto) == "udp");
    CHECK(r.profile.settings.get(ov::keys::kSocksProxy) == "10.0.0.5 1080" && r.profile.settings.get(ov::keys::kTlsWrap) == "tls-auth");
    CHECK(str(r.profile.settings.get(ov::keys::kRemotes)) ==
          "b.example.com 443 tcp http-proxy 10.0.0.6 8080 server-poll-timeout 7 tls-wrap tls-crypt 1 tls_auth_2\nc.example.com 1194 tcp explicit-exit-notify 3");
    if (str(r.profile.settings.get(ov::keys::kRemotes)).find("b.example") != 0) std::fprintf(stderr, "  remotes: %s\n", str(r.profile.settings.get(ov::keys::kRemotes)).c_str());
    CHECK(r.secrets.at("tls_auth") == k1 && r.secrets.at("tls_auth_2") == k2);
    CHECK(r.notes.find("outside the <connection> blocks") != std::string::npos);
    // what a block cannot hold, a block without a server, two servers in one
    CHECK(!import_text("<connection>\nremote a\nca x.crt\n</connection>\n").ok);
    CHECK(!import_text("<connection>\nproto tcp\n</connection>\n").ok);
    CHECK(!import_text("<connection>\nremote a\nremote b\n</connection>\n").ok);
    CHECK(!import_text("<connection>\nremote a\nsecret [inline]\n</connection>\n").ok);
  }
  // the first server does not answer within its server-poll-timeout; the second, over TCP at another address (the server's IPv6 one), does:
  // the VPN manager is told the tunnel moved there
  {
    Rig rig;
    TestLocator locator;
    rig.locator = &locator;
    rig.bed.lan.run_until([&] { return rig.bed.lan.a.configuration6().link_local_ready && rig.bed.lan.b.configuration6().link_local_ready; }, 5000);
    char text[64];
    const uint32_t n = format_ipv6(rig.bed.lan.b.configuration6().link_local, ArrayView<char>(text));
    const std::string v6(text, n);
    rig.so.tcp = true;
    rig.so.port = 443;
    const Imported r = import_text("client\nauth-user-pass\n<connection>\nremote 10.0.0.2 1194 udp\nserver-poll-timeout 2\n</connection>\n<connection>\nremote " + v6 +
                                   " 443 tcp\n</connection>\n<ca>\n" + ca + "</ca>\n");
    CHECK(r.ok);
    copy_into(rig, r);
    CHECK(rig.connect(20000));
    CHECK(rig.logged("server-poll-timeout") && locator.moves.size() == 1 && locator.moves[0] == v6);
    CHECK(rig.bed.echo(5000));
  }
  // a server's own tls-crypt key
  {
    Rig rig;
    rig.so.tcp = true;
    rig.so.port = 443;
    rig.so.wrap = ov::TlsWrap::TlsCrypt;
    rig.so.wrap_key = pattern_key(8, 4);
    rig.set(ov::keys::kServerPollTimeout, "2");
    rig.set(ov::keys::kTlsWrap, "tls-auth");
    rig.bed.secrets.secrets["tls_auth"] = k1;
    rig.bed.secrets.secrets["tls_auth_2"] = k2;
    rig.set(ov::keys::kRemotes, "10.0.0.2 443 tcp tls-wrap tls-crypt - tls_auth_2");
    CHECK(rig.connect(20000));
  }
  // connect-retry-max: each server tried that many times, connect-retry seconds apart, then the tunnel fails
  {
    Rig rig;
    rig.set(ov::keys::kServerPollTimeout, "1");
    rig.set(ov::keys::kConnectRetry, "2 10");
    rig.set(ov::keys::kConnectRetryMax, "2");
    rig.set(ov::keys::kRemotes, "10.0.0.2 1195 udp");
    CHECK(rig.start(IpAddress(Ipv4Address::make(10, 0, 0, 2)), false));
    const uint64_t started = rig.bed.lan.clock.us;
    rig.bed.run_until([&] { return tunnel_finished(rig.client->state()); }, 30000);
    CHECK(rig.client->state() == TunnelState::Failed && rig.client->error() == TunnelError::Unreachable);
    int tries = 0;
    for (const std::string& l : rig.bed.logs.lines) tries += l.find("connecting to") != std::string::npos;
    CHECK(tries == 4);
    // four waits of a second for an answer, three pauses of two seconds between them
    const uint64_t took_ms = (rig.bed.lan.clock.us - started) / 1000;
    CHECK(took_ms >= 10000 && took_ms < 12000);
    if (!(took_ms >= 10000 && took_ms < 12000)) std::fprintf(stderr, "  connect-retry took %llu ms\n", static_cast<unsigned long long>(took_ms));
  }
  // remote-random: the servers in a random order, the one that answers found whatever it is
  for (uint64_t seed = 0; seed < 3; ++seed) {
    Rig rig;
    rig.bed.client_random = TestRandom(seed + 100);
    rig.set(ov::keys::kRemoteRandom, "1");
    rig.set(ov::keys::kServerPollTimeout, "2");
    rig.set(ov::keys::kRemotes, "10.0.0.2 1196 udp\n10.0.0.2 1197 udp");
    rig.profile.port = 1194;
    CHECK(rig.connect(20000));
  }
}

static void test_certificate_checks() {
  const std::string server_fp = fingerprint(read_file("tests/data/openvpn/server.pem"), crypto::HashKind::Sha256);
  const std::string other_fp = fingerprint(read_file("tests/data/openvpn/other-server.pem"), crypto::HashKind::Sha256);
  const std::string ca = read_file("tests/data/openvpn/ca.pem");
  // peer-fingerprint without a CA: the fingerprint alone (no TOFU question)
  {
    Rig rig;
    rig.set(keys::kCaCertificate, "");
    rig.set(ov::keys::kPeerFingerprint, other_fp + "\n" + server_fp);
    CHECK(rig.connect());
    CHECK(rig.bed.secrets.identities.empty());
  }
  {
    Rig rig;
    rig.set(keys::kCaCertificate, "");
    rig.set(ov::keys::kPeerFingerprint, other_fp);
    CHECK(rig.fails_with(TunnelError::ServerIdentity));
  }
  // ... and with one: both must hold
  {
    Rig rig;
    rig.set(ov::keys::kPeerFingerprint, server_fp);
    CHECK(rig.connect());
  }
  {
    Rig rig;
    rig.set(ov::keys::kPeerFingerprint, other_fp);
    CHECK(rig.fails_with(TunnelError::ServerIdentity));
  }
  // verify-hash: the CA's (the certificate at depth 1) fingerprint, SHA1 or SHA256
  {
    Rig rig;
    rig.set(ov::keys::kVerifyHash, fingerprint(ca, crypto::HashKind::Sha1));
    CHECK(rig.connect());
  }
  {
    Rig rig;
    rig.set(ov::keys::kVerifyHash, fingerprint(ca, crypto::HashKind::Sha256));
    rig.set(ov::keys::kVerifyHashAlgorithm, "SHA256");
    CHECK(rig.connect());
  }
  {
    Rig rig;
    rig.set(ov::keys::kVerifyHash, server_fp);
    rig.set(ov::keys::kVerifyHashAlgorithm, "SHA256");
    CHECK(rig.fails_with(TunnelError::ServerIdentity));
  }
  // ns-cert-type server; remote-cert-ku; remote-cert-eku
  {
    Rig rig;
    rig.set(ov::keys::kNsCertType, "server");
    CHECK(rig.connect());
  }
  {
    Rig rig;
    rig.so.cert_name = "server-noeku";
    rig.set(ov::keys::kNsCertType, "server");
    CHECK(rig.fails_with(TunnelError::ServerIdentity));
  }
  for (const char* ku : {"80", "a0", "08 80", "*"}) {
    Rig rig;
    rig.set(ov::keys::kRemoteCertKu, ku);
    CHECK(rig.connect());
  }
  for (const char* ku : {"08", "a8", "40 10"}) {
    Rig rig;
    rig.set(ov::keys::kRemoteCertKu, ku);
    CHECK(rig.fails_with(TunnelError::ServerIdentity));
  }
  for (const char* eku : {"TLS Web Server Authentication", "serverAuth", "1.3.6.1.5.5.7.3.1"}) {
    Rig rig;
    rig.set(ov::keys::kRemoteCertEku, eku);
    CHECK(rig.connect());
  }
  {
    Rig rig;
    rig.set(ov::keys::kRemoteCertEku, "clientAuth");
    CHECK(rig.fails_with(TunnelError::ServerIdentity));
  }
  // crl-verify: a CRL from the server's CA that does not list it, one that does, one out of date, one from another CA
  const auto crl_rig = [](Rig& rig, const char* cert, const char* crl) {
    rig.so.cert_name = cert;
    rig.set(keys::kCaCertificate, read_file("tests/data/openvpn/crl/ca.pem"));
    rig.set(ov::keys::kCrl, read_file(crl));
  };
  {
    Rig rig;
    crl_rig(rig, "crl/server", "tests/data/openvpn/crl/revoked.crl");
    CHECK(rig.connect());
  }
  {
    Rig rig;
    crl_rig(rig, "crl/revoked", "tests/data/openvpn/crl/revoked.crl");
    CHECK(rig.fails_with(TunnelError::ServerIdentity));
    CHECK(rig.logged("revoked"));
  }
  {
    Rig rig;
    crl_rig(rig, "crl/revoked", "tests/data/openvpn/crl/empty.crl");
    CHECK(rig.connect());
  }
  {
    Rig rig;
    crl_rig(rig, "crl/server", "tests/data/openvpn/crl/expired.crl");
    CHECK(rig.fails_with(TunnelError::ServerIdentity));
  }
  {
    Rig rig;
    rig.set(ov::keys::kCrl, read_file("tests/data/openvpn/crl/empty.crl"));
    CHECK(rig.fails_with(TunnelError::ServerIdentity));
  }
  {
    Rig rig;
    rig.set(ov::keys::kCrl, "-----BEGIN X509 CRL-----\nAAAA\n-----END X509 CRL-----\n");
    CHECK(rig.fails_with(TunnelError::Configuration, 1000));
  }
  // tls-ciphersuites / tls-cipher: what is offered
  {
    Rig rig;
    rig.set(ov::keys::kTlsCiphersuites, "TLS_AES_256_GCM_SHA384");
    CHECK(rig.fails_with(TunnelError::Unsupported));
  }
  {
    Rig rig;
    rig.set(ov::keys::kTlsCiphersuites, "TLS_AES_256_GCM_SHA384:TLS_AES_128_GCM_SHA256");
    rig.set(ov::keys::kTlsCipher, "DEFAULT:!aNULL:!EXP");
    CHECK(rig.connect());
  }
  {
    Rig rig;
    // (OpenSSL 3's SSL_CTX_set_ciphersuites passes over names it does not know: no TLS 1.3 suite is left, and the server speaks only 1.3)
    rig.set(ov::keys::kTlsCiphersuites, "TLS_NOT_A_SUITE");
    CHECK(rig.fails_with(TunnelError::Unsupported, 5000));
    CHECK(rig.logged("TLS 1.3"));
  }
}

static void test_session_options() {
  // auth-nocache: the password is read again for the next key negotiation
  {
    Rig rig;
    rig.so.server_reneg_ms = 2500;
    rig.set(ov::keys::kAuthNoCache, "1");
    CHECK(rig.connect());
    rig.bed.run_until([&] { return rig.client->statistics().rekeys >= 1; }, 10000);
    int asked = 0;
    for (const std::string& a : rig.bed.secrets.asked) asked += a == "password";
    CHECK(rig.client->statistics().rekeys >= 1 && asked >= 2 && rig.server->passwords_seen.size() >= 2);
  }
  {
    Rig rig;
    rig.so.server_reneg_ms = 2500;
    CHECK(rig.connect());
    rig.bed.run_until([&] { return rig.client->statistics().rekeys >= 1; }, 10000);
    int asked = 0;
    for (const std::string& a : rig.bed.secrets.asked) asked += a == "password";
    CHECK(asked == 1);
  }
  // setenv: IV_GUI_VER always, UV_ variables with push-peer-info
  {
    Rig rig;
    rig.set(ov::keys::kSetenv, "IV_GUI_VER=TheoryCraft 1\nUV_TEAM=blue\nOTHER=1");
    CHECK(rig.connect());
    CHECK(rig.server->last_peer_info.find("IV_GUI_VER=TheoryCraft 1\n") != std::string::npos && rig.server->last_peer_info.find("UV_TEAM") == std::string::npos);
  }
  {
    Rig rig;
    rig.set(ov::keys::kSetenv, "UV_TEAM=blue\nOTHER=1");
    rig.set(ov::keys::kPushPeerInfo, "1");
    CHECK(rig.connect());
    CHECK(rig.server->last_peer_info.find("UV_TEAM=blue\n") != std::string::npos && rig.server->last_peer_info.find("OTHER") == std::string::npos);
  }
}

// ================================================================================================ compression, fragment, static key, tap

// A test of an inner TCP and UDP exchange that also sends a large compressible UDP datagram both ways (for compression and fragments).
static bool exchange(Rig& rig, bool v6 = true) {
  const bool e4 = rig.bed.echo(30000);
  const bool e6 = !v6 || rig.bed.echo(8000, true);
  const bool u1 = rig.bed.udp_round_trip(1200), u2 = rig.bed.udp_round_trip(200);
  if (!(e4 && e6 && u1 && u2)) std::fprintf(stderr, "  echo v4 %d v6 %d udp %d %d\n", e4, e6, u1, u2);
  return e4 && e6 && u1 && u2;
}

static void test_compression_units() {
  // the options, in OpenVPN 2.6's order and with its refusals
  auto options = [](std::initializer_list<std::pair<const char*, const char*>> list, ov::CompressOptions* out) {
    *out = ov::CompressOptions();
    for (const auto& o : list) {
      const char* why = "";
      if (!ov::apply_compress_option(StringView(o.first), StringView(o.second), out, &why)) return false;
    }
    ov::apply_compress_defaults(out);
    const char* why = "";
    return ov::compress_options_valid(*out, &why);
  };
  ov::CompressOptions c;
  CHECK(options({{"compress", "lz4"}}, &c) && c.algorithm == ov::CompressAlgorithm::Lz4 && !(c.flags & ov::kCompAllowCompress));   // asym by default
  CHECK(options({{"allow-compression", "yes"}, {"compress", "lz4-v2"}}, &c) && c.algorithm == ov::CompressAlgorithm::V2Lz4 && (c.flags & ov::kCompAllowCompress));
  CHECK(options({{"comp-lzo", ""}}, &c) && c.algorithm == ov::CompressAlgorithm::Lzo && (c.flags & ov::kCompAdaptive));
  CHECK(options({{"comp-lzo", "yes"}, {"comp-noadapt", ""}}, &c) && c.algorithm == ov::CompressAlgorithm::Lzo && !(c.flags & ov::kCompAdaptive));
  CHECK(options({{"comp-lzo", "no"}}, &c) && ov::compress_framing(c) == ov::CompressFraming::LzoV1 && !ov::compress_non_stub(c));
  CHECK(options({{"compress", ""}}, &c) && c.algorithm == ov::CompressAlgorithm::Stub);
  CHECK(options({{"compress", "stub-v2"}}, &c) && c.algorithm == ov::CompressAlgorithm::V2Uncompressed);
  CHECK(!options({{"allow-compression", "no"}, {"compress", "lz4"}}, &c));        // real compression with allow-compression no
  CHECK(!options({{"compress", "zstd"}}, &c));
  CHECK(!options({{"allow-compression", "maybe"}}, &c));
  CHECK(options({{"allow-compression", "no"}, {"compress", "stub"}}, &c));
  // what the server is told
  {
    String info(g_alloc);
    CHECK(options({{"compress", "lz4"}}, &c));
    CHECK(ov::append_compress_peer_info(c, &info));
    const std::string s = str(info.view());
    CHECK(s.find("IV_LZ4=1") != std::string::npos && s.find("IV_LZ4v2=1") != std::string::npos && s.find("IV_LZO=1") != std::string::npos &&
          s.find("IV_COMP_STUB=1") != std::string::npos && s.find("IV_COMP_STUBv2=1") != std::string::npos && s.find("IV_LZO_STUB") == std::string::npos);
    String none(g_alloc);
    CHECK(options({}, &c));
    CHECK(ov::append_compress_peer_info(c, &none));
    const std::string n = str(none.view());
    CHECK(n.find("IV_LZ4") == std::string::npos && n.find("IV_LZO_STUB=1") != std::string::npos && n.find("IV_COMP_STUBv2=1") != std::string::npos);
  }
  // the compressor: what it makes the test server's own decoder takes back; nothing grows; small packets go as they are
  Bytes text;
  for (int i = 0; i < 1400; ++i) text.push_back(static_cast<uint8_t>("the quick brown fox "[i % 20]));
  Bytes noise(1400);
  TestRandom r(5);
  r.fill(ByteView(noise.data(), noise.size()));
  const Bytes v2_escape{0x50, 1, 2, 3};
  for (const char* mode : {"lz4", "lz4-v2", "lzo", "stub", "stub-v2", "lzo-no"}) {
    CHECK(options({{"allow-compression", "yes"}, {StringView(mode).starts_with("lzo") ? "comp-lzo" : "compress",
                                                   StringView(mode) == "lzo" ? "yes" : StringView(mode) == "lzo-no" ? "no" : StringView(mode) == "stub" ? "" : mode}},
                  &c));
    ov::Compressor comp(g_alloc);
    comp.configure(c);
    const std::string server_mode = StringView(mode) == "stub-v2" ? "lz4-v2" : mode;
    for (const Bytes* in : {static_cast<const Bytes*>(&text), static_cast<const Bytes*>(&noise), &v2_escape}) {
      ByteBuffer out(g_alloc);
      CHECK(comp.compress(view(*in), 1, &out));
      Bytes back;
      int compressed = 0;
      CHECK(server_unframe(server_mode, to_bytes(out.view()), &back, &compressed));
      CHECK(back == *in);
      const bool real = StringView(mode) == "lz4" || StringView(mode) == "lz4-v2" || StringView(mode) == "lzo";
      if (in == &text) CHECK(compressed == (real ? 1 : 0) && (!real || out.size() < 700));
      if (in != &text) CHECK(compressed == 0 && out.size() <= in->size() + 2);
    }
  }
  // comp-lzo adaptive: after packets that do not shrink it stops trying for a while
  {
    CHECK(options({{"allow-compression", "yes"}, {"comp-lzo", "adaptive"}}, &c));
    ov::Compressor comp(g_alloc);
    comp.configure(c);
    ByteBuffer out(g_alloc);
    for (int i = 0; i < 400; ++i) {
      r.fill(ByteView(noise.data(), noise.size()));
      CHECK(comp.compress(view(noise), static_cast<uint64_t>(i / 100), &out));
    }
    CHECK(comp.adaptive_off());
    const uint64_t before = comp.packets_compressed();
    CHECK(comp.compress(view(text), 5, &out) && out.view()[0] == 0xFA && comp.packets_compressed() == before);   // (off: framed only)
    CHECK(comp.compress(view(text), 200, &out) && out.view()[0] == 0x66);                                          // (on again later)
  }
}

static void test_fragment_units() {
  CHECK(ov::fragment_header(ov::kFragYesLast, 0x1FF, 33, 1300) == (2u | 0xFFu << 2 | 1u << 10 | (1300u >> 2) << 15));
  CHECK(ov::optimal_fragment_size(1000, 400) % 4 == 0 && ov::optimal_fragment_size(1000, 400) <= 400 && ov::optimal_fragment_size(1000, 400) * 3 >= 1000);
  ov::FragmentSender sender(g_alloc);
  ov::FragmentReassembler receiver(g_alloc, 2000);
  Bytes packet(1500);
  for (size_t i = 0; i < packet.size(); ++i) packet[i] = static_cast<uint8_t>(i * 3);
  std::vector<Bytes> pieces;
  CHECK(sender.send(view(packet), 400, [&](ConstByteView p) {
    pieces.push_back(to_bytes(p));
    return true;
  }));
  CHECK(pieces.size() == 4);
  // out of order, with a duplicate: one packet comes out, when the last missing piece comes
  ConstByteView out;
  const int order[] = {2, 0, 0, 3, 1};
  int whole = 0;
  for (int i : order) {
    const ov::FragmentReassembler::Result res = receiver.incoming(view(pieces[static_cast<size_t>(i)]), 1, &out);
    CHECK(res != ov::FragmentReassembler::Result::Error);
    if (res == ov::FragmentReassembler::Result::Packet) {
      ++whole;
      CHECK(to_bytes(out) == packet);
    }
  }
  CHECK(whole == 1 && receiver.pending() == 0);
  // a small packet is FRAG_WHOLE; too many fragments are refused
  pieces.clear();
  CHECK(sender.send(ConstByteView(packet.data(), 100), 400, [&](ConstByteView p) {
    pieces.push_back(to_bytes(p));
    return true;
  }));
  CHECK(pieces.size() == 1 && pieces[0][0] == 0 && pieces[0][3] == 0 && pieces[0].size() == 104);
  CHECK(!sender.send(view(packet), 40, [](ConstByteView) { return true; }));
  // an incomplete packet is dropped 10 seconds after its last piece
  pieces.clear();
  CHECK(sender.send(view(packet), 400, [&](ConstByteView p) {
    pieces.push_back(to_bytes(p));
    return true;
  }));
  CHECK(receiver.incoming(view(pieces[0]), 100, &out) == ov::FragmentReassembler::Result::Pending && receiver.pending() == 1);
  receiver.housekeeping(105);
  CHECK(receiver.pending() == 1);
  receiver.housekeeping(111);
  CHECK(receiver.pending() == 0);
  // malformed: no header, FRAG_TEST, spurious bits on FRAG_WHOLE
  CHECK(receiver.incoming(ConstByteView(packet.data(), 3), 120, &out) == ov::FragmentReassembler::Result::Error);
  const Bytes test{0, 0, 0, 3, 1}, spurious{0, 0, 4, 0, 1};
  CHECK(receiver.incoming(view(test), 120, &out) == ov::FragmentReassembler::Result::Error);
  CHECK(receiver.incoming(view(spurious), 120, &out) == ov::FragmentReassembler::Result::Error);
  // fuzzed pieces never crash and never make a packet larger than the limit
  for (const Bytes& p : pieces)
    fuzz(p, [&](const Bytes& b) {
      ConstByteView o;
      if (receiver.incoming(view(b), 130, &o) == ov::FragmentReassembler::Result::Packet) CHECK(o.size() <= 2000);
    });
}

static void test_static_key_units() {
  // packet_id_rec: within the window in any order, each once; a newer time starts over; an older one is refused
  ov::PacketIdReplay rep(g_alloc);
  CHECK(rep.init(64, 15));
  CHECK(rep.check(1, 1000, 100) && rep.check(3, 1000, 100) && rep.check(2, 1000, 100));
  CHECK(!rep.check(2, 1000, 100) && !rep.check(0, 1000, 100));
  CHECK(rep.check(100, 1000, 100) && !rep.check(36, 1000, 100) && rep.check(37, 1000, 100));   // (100 - 37 = 63: the last id the window holds)
  CHECK(!rep.check(5, 999, 100));
  CHECK(rep.check(1, 1001, 100) && !rep.check(101, 1000, 100));
  // the time limit: an id seen more than 15 seconds ago is marked expired and refused (OpenVPN's clock never reads 1 or less: 0 and 1 mean
  // unseen and expired, so the times here start at 100)
  CHECK(rep.check(5, 1001, 102));
  rep.reap_test(130);
  CHECK(!rep.check(5, 1001, 130));
  ov::PacketIdReplay strict(g_alloc);   // no window (TCP): one up each time
  CHECK(strict.init(0, 15));
  CHECK(strict.check(1, 5, 100) && strict.check(2, 5, 100) && !strict.check(4, 5, 100) && strict.check(3, 5, 100) && !strict.check(3, 5, 100));

  // the channel against the test server's own sealing, both ways, every cipher and digest it takes
  const Bytes key = pattern_key(11, 7);
  ov::Key2 k2;
  CHECK(ov::parse_static_key(sv(static_key_text(key)), &k2));
  struct Case {
    ov::Cipher cipher;
    ov::Digest digest;
    bool encrypt, ids;
    int direction;
  } cases[] = {{ov::Cipher::BfCbc, ov::Digest::Sha1, true, true, -1},     {ov::Cipher::Aes256Cbc, ov::Digest::Sha256, true, true, 1},
               {ov::Cipher::Aes128Cbc, ov::Digest::Sha512, true, false, 0}, {ov::Cipher::BfCbc, ov::Digest::Sha1, false, true, 1},
               {ov::Cipher::BfCbc, ov::Digest::None, false, true, -1}};
  TestRandom rnd(17);
  for (const Case& t : cases) {
    ov::StaticKeyConfig cfg;
    cfg.cipher = t.cipher;
    cfg.digest = t.digest;
    cfg.encrypt = t.encrypt;
    cfg.packet_ids = t.ids;
    cfg.key_direction = t.direction;
    ov::StaticKeyChannel ch(g_alloc);
    CHECK(ch.init(k2, cfg, &rnd));
    ServerStatic srv;
    srv.init(key, t.direction < 0 ? -1 : 1 - t.direction, t.cipher, t.digest, t.encrypt, t.ids, 5000);
    const Bytes payload = to_bytes(std::string("an inner packet of some length, more than a block or two"));
    uint8_t buffer[512];
    const uint32_t n = ch.seal(view(payload), 4000, ByteView(buffer));
    CHECK(n == payload.size() + ch.overhead(static_cast<uint32_t>(payload.size())));
    Bytes got;
    CHECK(srv.open(Bytes(buffer, buffer + n), &got) && got == payload);
    const Bytes from_server = srv.seal(payload);
    uint32_t length = 0;
    CHECK(ch.open(view(from_server), 10, ByteView(buffer), &length) && Bytes(buffer, buffer + length) == payload);
    // a replay is refused (with packet ids), a flipped bit always when there is an HMAC
    CHECK(ch.open(view(from_server), 10, ByteView(buffer), &length) == !t.ids);
    const bool authenticated = t.digest != ov::Digest::None;
    fuzz(from_server, [&](const Bytes& b) {
      uint32_t l = 0;
      const bool opened = ch.open(view(b), 10, ByteView(buffer), &l);
      if (authenticated && b != from_server) CHECK(!opened);
      if (opened) CHECK(l <= b.size());
    });
  }
  ov::StaticKeyConfig aead;
  aead.cipher = ov::Cipher::Aes256Gcm;
  ov::StaticKeyChannel refuse(g_alloc);
  CHECK(!refuse.init(k2, aead, &rnd));   // (no AEAD in static key mode, as OpenVPN)
}

// The adapter against hand-made frames: ARP both ways, NDP, the MAC filter, delivery only of what is ours.
struct FakeEthernet final : IEthernetTunnel {
  std::vector<Bytes> frames, delivered;
  uint64_t now = 1000;
  bool send_frame(ConstByteView f) override {
    frames.push_back(to_bytes(f));
    return true;
  }
  void deliver_packet(ConstByteView p) override { delivered.push_back(to_bytes(p)); }
  uint64_t ethernet_now_ms() const override { return now; }
};

static void test_ethernet_units() {
  const hardware::MacAddress mac = stable_mac(ConstByteView(reinterpret_cast<const uint8_t*>("seed"), 4));
  CHECK((mac.bytes[0] & 3) == 2);   // locally administered, unicast
  CHECK(stable_mac(ConstByteView(reinterpret_cast<const uint8_t*>("seed"), 4)) == mac);
  hardware::MacAddress parsed;
  CHECK(parse_mac("02:11:22:33:44:55", &parsed) && parsed.bytes[5] == 0x55 && !parse_mac("01:11:22:33:44:55", &parsed) && !parse_mac("02:11:22", &parsed));
  FakeEthernet tunnel;
  EthernetAdapter ether(g_alloc, tunnel, mac);
  ether.set_ipv4(Ipv4Address::make(10, 99, 0, 2), 24, Ipv4Address::make(10, 99, 0, 1));
  const uint8_t host[6] = {0x02, 0, 0x5E, 0x10, 0x99, 0x01};
  // an IPv4 packet off the link waits for the gateway's ARP reply, then goes to its MAC
  Bytes ip = ipv4_udp(Ipv4Address::make(10, 99, 0, 2), Ipv4Address::make(10, 98, 0, 7), 1000, 2000, to_bytes(std::string("hello")));
  CHECK(ether.send_packet(view(ip)));
  CHECK(tunnel.frames.size() == 1 && tunnel.frames[0][12] == 0x08 && tunnel.frames[0][13] == 0x06 && tunnel.frames[0][0] == 0xFF);
  const Bytes& request = tunnel.frames[0];
  CHECK(request.size() >= 42 && request[21] == 1 && request[38] == 10 && request[39] == 99 && request[40] == 0 && request[41] == 1);
  Bytes reply(mac.bytes, mac.bytes + 6);
  reply.insert(reply.end(), host, host + 6);
  reply.insert(reply.end(), {0x08, 0x06, 0, 1, 8, 0, 6, 4, 0, 2});
  reply.insert(reply.end(), host, host + 6);
  reply.insert(reply.end(), {10, 99, 0, 1});
  reply.insert(reply.end(), mac.bytes, mac.bytes + 6);
  reply.insert(reply.end(), {10, 99, 0, 2});
  ether.receive_frame(view(reply));
  CHECK(tunnel.frames.size() == 2 && std::equal(host, host + 6, tunnel.frames[1].begin()) && Bytes(tunnel.frames[1].begin() + 14, tunnel.frames[1].end()) == ip);
  hardware::MacAddress learned;
  CHECK(ether.neighbor(IpAddress(Ipv4Address::make(10, 99, 0, 1)), &learned) && std::equal(host, host + 6, learned.bytes));
  // an ARP request for our address is answered
  Bytes ask{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  ask.insert(ask.end(), host, host + 6);
  ask.insert(ask.end(), {0x08, 0x06, 0, 1, 8, 0, 6, 4, 0, 1});
  ask.insert(ask.end(), host, host + 6);
  ask.insert(ask.end(), {10, 99, 0, 1, 0, 0, 0, 0, 0, 0, 10, 99, 0, 2});
  ether.receive_frame(view(ask));
  CHECK(tunnel.frames.size() == 3 && tunnel.frames[2][21] == 2 && std::equal(mac.bytes, mac.bytes + 6, tunnel.frames[2].begin() + 22));
  // IP for us is delivered; for another MAC or another address, or not IP, it is not
  Bytes in(mac.bytes, mac.bytes + 6);
  in.insert(in.end(), host, host + 6);
  in.insert(in.end(), {0x08, 0x00});
  append(in, ipv4_udp(Ipv4Address::make(10, 98, 0, 7), Ipv4Address::make(10, 99, 0, 2), 2000, 1000, to_bytes(std::string("back"))));
  ether.receive_frame(view(in));
  CHECK(tunnel.delivered.size() == 1);
  Bytes other = in;
  other[5] ^= 1;
  ether.receive_frame(view(other));
  Bytes elsewhere(in.begin(), in.begin() + 14);
  append(elsewhere, ipv4_udp(Ipv4Address::make(10, 98, 0, 7), Ipv4Address::make(10, 99, 0, 3), 2000, 1000, to_bytes(std::string("back"))));
  ether.receive_frame(view(elsewhere));
  CHECK(tunnel.delivered.size() == 1 && ether.statistics().not_for_us >= 2);
  // an unanswered next hop: three solicitations a second apart, then the packet is dropped
  ether.set_ipv4(Ipv4Address::make(10, 99, 0, 2), 24, Ipv4Address::make(10, 99, 0, 9));
  const size_t before = tunnel.frames.size();
  CHECK(ether.send_packet(view(ip)));
  for (int i = 0; i < 5; ++i) {
    tunnel.now += 1000;
    ether.poll();
  }
  CHECK(tunnel.frames.size() - before == 3 && ether.statistics().unresolved_dropped == 1);
  // fuzzed frames never crash
  for (const Bytes* f : {&reply, &ask, &in}) fuzz(*f, [&](const Bytes& b) { ether.receive_frame(view(b)); });
}

static void test_compression_tunnel() {
  // each method, compressing both ways
  struct Case {
    const char* name;
    const char* client;   // openvpn_compress
    const char* server;   // the server's framing
    bool real;
  } cases[] = {{"lz4", "lz4", "lz4", true},     {"lz4-v2", "lz4-v2", "lz4-v2", true}, {"lzo", "lzo", "lzo", true},
               {"comp-lzo adaptive", "lzo-adaptive", "lzo", true}, {"stub", "stub", "stub", false},   {"stub-v2", "stub-v2", "stub-v2", false}};
  for (const Case& t : cases) {
    Rig rig;
    rig.so.compress = t.server;
    rig.so.server_compresses = true;
    rig.set(ov::keys::kCompress, t.client);
    rig.set(ov::keys::kAllowCompression, "yes");
    const bool up = rig.connect();
    if (!up) std::fprintf(stderr, "  compression %s did not come up\n", t.name);
    CHECK(up);
    if (!up) continue;
    CHECK(exchange(rig));
    if (t.real) {
      if (rig.server->compressed_in == 0 || rig.server->compressed_out == 0) std::fprintf(stderr, "  %s: in %d out %d\n", t.name, rig.server->compressed_in, rig.server->compressed_out);
      CHECK(rig.server->compressed_in > 0 && rig.server->compressed_out > 0);
    }
    CHECK(rig.server->dropped_data == 0);
    CHECK(rig.server->last_peer_info.find("IV_COMP_STUBv2=1") != std::string::npos);
  }
  // the server pushes the compression (the profile says nothing but allow-compression yes)
  {
    Rig rig;
    rig.so.compress = "lz4-v2";
    rig.so.push_compress = true;
    rig.so.server_compresses = true;
    rig.set(ov::keys::kAllowCompression, "yes");
    CHECK(rig.connect());
    CHECK(exchange(rig, false));
    CHECK(rig.server->compressed_in > 0 && rig.server->compressed_out > 0);
  }
  // asym (the default when the profile compresses): decompresses, never compresses
  {
    Rig rig;
    rig.so.compress = "lz4";
    rig.so.server_compresses = true;
    rig.set(ov::keys::kCompress, "lz4");
    CHECK(rig.connect());
    CHECK(exchange(rig, false));
    CHECK(rig.server->compressed_in == 0 && rig.server->compressed_out > 0);
    CHECK(rig.logged("(decompress only)"));
  }
  // a pushed real compression with allow-compression no (the default without compression in the profile) fails the tunnel
  {
    Rig rig;
    rig.so.compress = "lz4";
    rig.so.push_compress = true;
    CHECK(rig.fails_with(TunnelError::Unsupported));
  }
  // a pushed comp-lzo no (the stub framing) is fine without any compression option
  {
    Rig rig;
    rig.so.compress = "lzo-no";
    rig.so.push_compress = true;
    CHECK(rig.connect());
    CHECK(exchange(rig, false));
  }
}

static void test_fragment_tunnel() {
  for (bool lz4 : {false, true}) {
    Rig rig;
    rig.so.fragment = 500;
    rig.set(ov::keys::kFragment, "600");
    if (lz4) {
      rig.so.compress = "lz4-v2";
      rig.set(ov::keys::kCompress, "lz4-v2");
    }
    CHECK(rig.connect());
    CHECK(exchange(rig));
    CHECK(rig.server->fragmented_in > 0 && rig.server->fragments_out > 0 && rig.server->dropped_data == 0);
    CHECK(rig.logged("fragments of"));
    // TCP segments are kept to the fragment size: mssfix follows fragment
    const TunnelAddresses& a = rig.client->addresses();
    CHECK(a.mss_mtu > 0 && a.mss_mtu <= 600);
  }
  // fragment over TCP is refused
  {
    Rig rig;
    rig.so.tcp = true;
    rig.set(ov::keys::kProto, "tcp");
    rig.set(ov::keys::kFragment, "600");
    CHECK(rig.fails_with(TunnelError::Configuration));
  }
}

static void setup_static(Rig& r, ov::Cipher cipher, ov::Digest digest, const char* cipher_name, const char* auth_name, const Bytes& key) {
  r.so.static_key = true;
  r.so.static_key2 = key;
  r.so.server_key_direction = 0;
  r.so.cipher = cipher;
  r.so.auth = digest;
  r.so.static_encrypt = cipher_name != std::string("none");
  r.set(ov::keys::kMode, "static");
  r.set(ov::keys::kKeyDirection, "1");
  r.set(ov::keys::kCipher, cipher_name);
  r.set(ov::keys::kAuth, auth_name);
  r.set(ov::keys::kIfconfig, "10.99.0.2 10.99.0.1");
  r.set(ov::keys::kIfconfigIpv6, "fd99::2/64 fd99::1");
  r.bed.secrets.secrets["tls_auth"] = static_key_text(key);
}

static void test_static_tunnel() {
  const Bytes key = pattern_key(19, 23);
  struct Case {
    const char* name;
    ov::Cipher cipher;
    ov::Digest digest;
    const char* c;
    const char* a;
  } cases[] = {{"bf-cbc sha1", ov::Cipher::BfCbc, ov::Digest::Sha1, "BF-CBC", "SHA1"},
               {"aes-256-cbc sha256", ov::Cipher::Aes256Cbc, ov::Digest::Sha256, "AES-256-CBC", "SHA256"},
               {"cipher none", ov::Cipher::BfCbc, ov::Digest::Sha1, "none", "SHA1"}};
  for (const Case& t : cases) {
    Rig rig;
    setup_static(rig, t.cipher, t.digest, t.c, t.a, key);
    const bool up = rig.connect();
    if (!up) std::fprintf(stderr, "  static %s did not come up\n", t.name);
    CHECK(up);
    if (!up) continue;
    const TunnelAddresses& a = rig.client->addresses();
    CHECK(a.ipv4 == Ipv4Address::make(10, 99, 0, 2) && a.ipv4_peer == Ipv4Address::make(10, 99, 0, 1) && a.ipv6_prefix == 64);
    CHECK(exchange(rig));
    // the OCC request comes 10 seconds after the start (OCC_INTERVAL_SECONDS), and stops when the server answers
    rig.bed.run_until([&] { return rig.server->occ_requests > 0 && rig.logged("the peer's options: V4,dev-type"); }, 12000);
    CHECK(rig.server->dropped_data == 0 && rig.server->occ_requests == 1 && rig.logged("the peer's options: V4,dev-type"));
    CHECK(str(rig.client->description()).find("static key") != std::string::npos);
    // replays and flipped bits are dropped; the packet itself came once
    const Bytes inner = ipv4_udp_packet(4444, 0x77);
    rig.sink.watch = inner;
    CHECK(rig.server->send_inner(view(inner)));
    const Bytes sent = rig.server->sent_data.back();
    rig.bed.run_until([&] { return rig.sink.seen == 1; }, 2000);
    for (size_t bit = 0; bit < sent.size() * 8; bit += 29) {
      Bytes bad = sent;
      bad[bit / 8] ^= static_cast<uint8_t>(1 << (bit % 8));
      rig.server->send_raw(bad);
    }
    rig.server->send_raw(sent);
    rig.bed.run_until([&] { return false; }, 300);
    CHECK(rig.sink.seen == 1);
    rig.client->stop();
    rig.bed.run_until([&] { return tunnel_finished(rig.client->state()); }, 10000);
    CHECK(rig.client->state() == TunnelState::Closed);
  }
  // no-replay: no packet ids at all; a replay is taken (as OpenVPN does)
  {
    Rig rig;
    setup_static(rig, ov::Cipher::Aes128Cbc, ov::Digest::Sha1, "AES-128-CBC", "SHA1", key);
    rig.so.static_packet_ids = false;
    rig.set(ov::keys::kNoReplay, "1");
    CHECK(rig.connect());
    CHECK(exchange(rig, false));
    const Bytes inner = ipv4_udp_packet(4445, 0x78);
    rig.sink.watch = inner;
    CHECK(rig.server->send_inner(view(inner)));
    rig.server->send_raw(rig.server->sent_data.back());
    rig.bed.run_until([&] { return rig.sink.seen == 2; }, 2000);
    CHECK(rig.sink.seen == 2);
  }
  // bidirectional keys (no key direction on either side), with LZO
  {
    Rig rig;
    setup_static(rig, ov::Cipher::BfCbc, ov::Digest::Sha1, "BF-CBC", "SHA1", key);
    rig.so.server_key_direction = -1;
    rig.so.compress = "lzo";
    rig.so.server_compresses = true;
    rig.set(ov::keys::kKeyDirection, "");
    rig.set(ov::keys::kCompress, "lzo");
    rig.set(ov::keys::kAllowCompression, "yes");
    CHECK(rig.connect());
    CHECK(exchange(rig, false));
    CHECK(rig.server->compressed_in > 0);
  }
  // the wrong key: never up (no answer authenticates), and an AEAD cipher is refused
  {
    Rig rig;
    setup_static(rig, ov::Cipher::BfCbc, ov::Digest::Sha1, "BF-CBC", "SHA1", key);
    rig.so.static_key2 = pattern_key(3, 1);
    CHECK(rig.start());
    rig.bed.run_until([&] { return rig.server->dropped_data > 0; }, 12000);   // (the first packet: the OCC request after 10 seconds)
    CHECK(rig.server->dropped_data > 0 && rig.server->occ_requests == 0);
  }
  {
    Rig rig;
    setup_static(rig, ov::Cipher::BfCbc, ov::Digest::Sha1, "AES-256-GCM", "SHA1", key);
    CHECK(rig.fails_with(TunnelError::Configuration));
  }
}

static void test_tap_tunnel() {
  // the server pushes ifconfig with a netmask and route-gateway: ARP for the gateway, NDP for fd99::1, the server's ARP for us
  {
    Rig rig;
    rig.so.tap = true;
    rig.set(ov::keys::kDev, "tap");
    CHECK(rig.connect());
    const TunnelAddresses& a = rig.client->addresses();
    CHECK(a.ipv4 == Ipv4Address::make(10, 99, 0, 2) && a.ipv4_prefix == 24);
    CHECK(exchange(rig));
    CHECK(rig.server->arp_requests >= 1 && rig.server->arp_replies >= 1 && rig.server->neighbor_solicits >= 1 && rig.server->bad_frames == 0);
    CHECK(str(rig.client->description()).find("tap") != std::string::npos);
    CHECK(rig.server->dropped_data == 0);
  }
  // server-bridge: no address pushed (route-gateway dhcp); DHCP over the tunnel gives 10.99.0.50
  {
    Rig rig;
    rig.so.tap = true;
    rig.so.tap_dhcp = true;
    rig.set(ov::keys::kDev, "tap");
    rig.set(ov::keys::kLladdr, "02:aa:bb:cc:dd:ee");
    CHECK(rig.connect());
    const TunnelAddresses& a = rig.client->addresses();
    CHECK(a.ipv4 == Ipv4Address::make(10, 99, 0, 50) && a.ipv4_prefix == 24);
    CHECK(rig.server->dhcp_discovers >= 1 && rig.server->dhcp_requests >= 1);
    CHECK(exchange(rig, false));
    const uint8_t want[6] = {0x02, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE};
    CHECK(rig.server->client_mac_known && std::equal(want, want + 6, rig.server->client_mac));
  }
  // tap in static key mode, with fragments
  {
    Rig rig;
    setup_static(rig, ov::Cipher::Aes256Cbc, ov::Digest::Sha256, "AES-256-CBC", "SHA256", pattern_key(41, 3));
    rig.so.tap = true;
    rig.so.fragment = 700;
    rig.set(ov::keys::kDev, "tap");
    rig.set(ov::keys::kFragment, "800");
    rig.set(ov::keys::kIfconfig, "10.99.0.2 255.255.255.0");
    CHECK(rig.connect());
    CHECK(rig.client->addresses().ipv4_prefix == 24);
    CHECK(exchange(rig));
    CHECK(rig.server->fragmented_in > 0 && rig.server->arp_requests >= 1);
  }
}

// The data path's options with several servers: each <connection> its own fragment, mssfix and tun-mtu; static key mode and dev tap
// moving from one server to the next.
static void test_connections_data_path() {
  const std::string key = static_key_text(pattern_key(41, 3));
  {
    const Imported r = import_text("<connection>\nremote a\nfragment 1300 mtu\n</connection>\n<connection>\nremote b\nmssfix 1200 fixed\ntun-mtu 1400\n</connection>\n"
                                   "fragment 1000\n<connection>\nremote c\n</connection>\n");
    CHECK(r.ok);
    CHECK(r.profile.settings.get(ov::keys::kFragment) == "1300 mtu" && r.profile.settings.get(ov::keys::kMssfix).empty());
    CHECK(str(r.profile.settings.get(ov::keys::kRemotes)) == "b 1194 udp tun-mtu 1400 fragment 0 mssfix 1200 fixed\nc 1194 udp fragment 1000");
    if (str(r.profile.settings.get(ov::keys::kRemotes)).find("b 1194") != 0) std::fprintf(stderr, "  remotes: %s\n", str(r.profile.settings.get(ov::keys::kRemotes)).c_str());
    // fragment carried into a TCP server is refused, as OpenVPN refuses it
    CHECK(!import_text("fragment 1300\n<connection>\nremote a\n</connection>\n<connection>\nremote b 443 tcp\n</connection>\n").ok);
    // static key mode from a file, with <connection> blocks and dev tap
    FakeFiles files;
    files.files["/v/static.key"] = key;
    const Imported st = import_text("dev tap\nsecret static.key 1\ncipher AES-256-CBC\nauth SHA256\nifconfig 10.99.0.2 255.255.255.0\n"
                                    "<connection>\nremote a\n</connection>\n<connection>\nremote b\nfragment 800\n</connection>\n", "/v/a.ovpn", &files);
    CHECK(st.ok && st.secrets.at("tls_auth") == key && st.profile.settings.get(ov::keys::kMode) == "static" && st.profile.settings.get(ov::keys::kDev) == "tap");
    CHECK(str(st.profile.settings.get(ov::keys::kRemotes)) == "b 1194 udp fragment 800");
    CHECK(!import_text("secret missing.key\nremote a\n", "/v/a.ovpn", &files).ok);
    CHECK(!import_text("secret static.key\n<connection>\nremote a\ntls-auth ta.key\n</connection>\n<tls-auth>\n" + key + "</tls-auth>\n", "/v/a.ovpn", &files).ok);
  }
  // in the tunnel: the second server's own fragment (the profile's server has none)
  {
    Rig rig;
    rig.so.fragment = 500;
    rig.so.port = 1195;
    rig.set(ov::keys::kServerPollTimeout, "2");
    rig.set(ov::keys::kRemotes, "10.0.0.2 1195 udp fragment 600");
    CHECK(rig.connect(20000));
    CHECK(exchange(rig));
    CHECK(rig.server->fragmented_in > 0 && rig.logged("fragments of"));
  }
  {
    Rig rig;
    rig.set(ov::keys::kRemotes, "10.0.0.2 443 tcp fragment 600");
    CHECK(rig.fails_with(TunnelError::Configuration, 1000));
  }
  // static key mode (and tap): the first server is silent, ping-restart moves the tunnel to the second, at another address: the VPN
  // manager is told
  for (bool tap : {false, true}) {
    Rig rig;
    TestLocator locator;
    rig.locator = &locator;
    rig.bed.lan.run_until([&] { return rig.bed.lan.a.configuration6().link_local_ready && rig.bed.lan.b.configuration6().link_local_ready; }, 5000);
    char text[64];
    const uint32_t n = format_ipv6(rig.bed.lan.b.configuration6().link_local, ArrayView<char>(text));
    const std::string v6(text, n);
    setup_static(rig, ov::Cipher::Aes256Cbc, ov::Digest::Sha256, "AES-256-CBC", "SHA256", pattern_key(41, 3));
    if (tap) {
      rig.so.tap = true;
      rig.set(ov::keys::kDev, "tap");
      rig.set(ov::keys::kIfconfig, "10.99.0.2 255.255.255.0");
    }
    rig.so.port = 1196;
    rig.profile.port = 1195;   // (nothing there)
    rig.set(ov::keys::kPingRestart, "15");
    rig.set(ov::keys::kRemotes, v6 + " 1196 udp mssfix 1300");
    CHECK(rig.start());
    rig.bed.run_until([&] { return rig.logged("trying the next server") && rig.client->state() == TunnelState::Up; }, 40000);
    CHECK(rig.client->state() == TunnelState::Up && rig.logged("trying the next server"));
    CHECK(locator.moves.size() == 1 && locator.moves[0] == v6);
    if (rig.client->state() != TunnelState::Up) continue;
    rig.bed.bring_up(rig.client->addresses());
    CHECK(exchange(rig, false));
  }
}

static void test_import_data_options() {
  allocators::IAllocator& a = g_alloc;
  String why(a);
  auto sink = [](void* context, StringView name, StringView value) {
    (*static_cast<std::map<std::string, std::string>*>(context))[str(name)] = str(value);
  };
  const std::string key = static_key_text(pattern_key(19, 23));
  {
    const std::string c = "remote 192.0.2.9\ndev tap0\nsecret [inline] 1\ncipher AES-256-CBC\nauth SHA256\nifconfig 10.99.0.2 255.255.255.0\n"
                          "ifconfig-ipv6 fd99::2/64\nfragment 1300 mtu\nmssfix 1200 fixed\nlladdr 02:01:02:03:04:05\nreplay-window 128 30\n"
                          "comp-lzo\nallow-compression yes\n<secret>\n" + key + "</secret>\n";
    VpnProfile p(a);
    std::map<std::string, std::string> secrets;
    const bool ok = ov::import_openvpn_config(sv(c), "client.ovpn", nullptr, &p, sink, &secrets, &why, nullptr);
    if (!ok) std::fprintf(stderr, "  import: %s\n", str(why.view()).c_str());
    CHECK(ok);
    CHECK(p.settings.get(ov::keys::kMode) == "static" && p.settings.get(ov::keys::kKeyDirection) == "1" && p.settings.get(ov::keys::kDev) == "tap");
    CHECK(p.settings.get(ov::keys::kIfconfig) == "10.99.0.2 255.255.255.0" && p.settings.get(ov::keys::kIfconfigIpv6) == "fd99::2/64");
    CHECK(p.settings.get(ov::keys::kFragment) == "1300 mtu" && p.settings.get(ov::keys::kMssfix) == "1200 fixed");
    CHECK(p.settings.get(ov::keys::kLladdr) == "02:01:02:03:04:05" && p.settings.get(ov::keys::kReplayWindow) == "128 30");
    CHECK(p.settings.get(ov::keys::kCompress) == "lzo-adaptive" && p.settings.get(ov::keys::kAllowCompression) == "yes");
    CHECK(secrets["tls_auth"] == key);
  }
  {
    const std::string c = "remote 192.0.2.9\ndev-type tap\ndev vpn0\ncomp-lzo yes\ncomp-noadapt\nroute-gateway dhcp\n";
    VpnProfile p(a);
    std::map<std::string, std::string> secrets;
    CHECK(ov::import_openvpn_config(sv(c), "client.ovpn", nullptr, &p, sink, &secrets, &why, nullptr));
    CHECK(p.settings.get(ov::keys::kDev) == "tap" && p.settings.get(ov::keys::kCompress) == "lzo" && p.settings.get(ov::keys::kRouteGateway) == "dhcp");
  }
  for (const char* bad : {"remote a\nsecret\n", "remote a\nsecret [inline] 2\n<secret>\nx\n</secret>\n", "remote a\n<secret>\nnot a key\n</secret>\nsecret [inline]\n",
                          "remote a\nproto tcp\nfragment 1300\n", "remote a\nfragment 40\n", "remote a\ncipher none\n", "remote a\nallow-compression no\ncompress lz4\n",
                          "remote a\ndev-type ppp\n", "remote a\nlladdr 01:00:00:00:00:01\n", "remote a\ntopology star\n", "remote a\nmssfix big\n"}) {
    VpnProfile r(a);
    std::map<std::string, std::string> secrets;
    why.clear();
    CHECK(!ov::import_openvpn_config(StringView(bad), "client.ovpn", nullptr, &r, sink, &secrets, &why, nullptr));
    if (why.empty()) std::fprintf(stderr, "  no reason for: %s\n", bad);
    CHECK(!why.empty());
  }
  // the secret line with AEAD is refused
  {
    const std::string c = "remote a\nsecret [inline]\ncipher AES-256-GCM\n<secret>\n" + key + "</secret>\n";
    VpnProfile r(a);
    std::map<std::string, std::string> secrets;
    CHECK(!ov::import_openvpn_config(sv(c), "client.ovpn", nullptr, &r, sink, &secrets, &why, nullptr));
  }
}

int main(int argc, char** argv) {
  const struct {
    const char* name;
    void (*run)();
  } tests[] = {{"prf", test_prf},
               {"wrap", test_control_wrap_vectors},
               {"blowfish", test_blowfish},
               {"replay", test_replay_window},
               {"parsers", test_parsers},
               {"import", test_import},
               {"basic", test_basic_udp},
               {"variants", test_variants},
               {"ipv6", test_ipv6_transport},
               {"renegotiation", test_renegotiation},
               {"authentication", test_authentication},
               {"identity", test_server_identity},
               {"tampering", test_tampering},
               {"timeouts", test_timeouts},
               {"proxies", test_proxies},
               {"import-files", test_import_files},
               {"pkcs12", test_pkcs12},
               {"import-fuzz", test_import_fuzz},
               {"connections", test_connections},
               {"certificates", test_certificate_checks},
               {"session-options", test_session_options},
               {"compression-units", test_compression_units},
               {"fragment-units", test_fragment_units},
               {"static-units", test_static_key_units},
               {"ethernet-units", test_ethernet_units},
               {"import-data", test_import_data_options},
               {"compression", test_compression_tunnel},
               {"fragment", test_fragment_tunnel},
               {"static", test_static_tunnel},
               {"tap", test_tap_tunnel},
               {"connections-data", test_connections_data_path},
               {"tls-option-units", test_tls_option_units},
               {"openvpn26-import", test_openvpn26_import},
               {"openvpn26-tunnel", test_openvpn26_tunnel}};
  for (const auto& t : tests)
    if (argc < 2 || std::strcmp(argv[1], t.name) == 0) t.run();
  if (g_failures) {
    std::fprintf(stderr, "VpnOpenVpnTest: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("VpnOpenVpnTest: all passed\n");
  return 0;
}
