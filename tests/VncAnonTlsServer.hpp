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
// A test-only TLS 1.2 server with anonymous Diffie-Hellman for tests/VncTest.cpp (VeNCrypt TLSNone/TLSVnc/TLSPlain and the old "TLS" type),
// written from RFC 5246 (the handshake, 7.4; DH_anon's ServerDHParams, 7.4.3; ClientDiffieHellmanPublic, 7.4.7.2; the pre-master secret, 8.1.2;
// the key block, 6.3), RFC 4492 (ECDH_anon, 2.5 and 5.4), RFC 7627 (the extended master secret) and RFC 7366 (encrypt-then-MAC): the server's
// half of what GnuTLS servers (libvncserver, Vino, TigerVNC) speak. The record protection and the PRF are the project's (tested on their own by
// TlsReplayTest); the handshake is this file's. Test code: std containers, no side-channel care.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>
#include "Crypto/Aead.hpp"
#include "Crypto/BigInt.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Ecc.hpp"
#include "Crypto/Random.hpp"
#include "Network/Tcp/ITcpSocket.hpp"
#include "Network/Tls/TlsKeys.hpp"

namespace vnctest {

// RFC 2409 6.2 and RFC 3526 3: the 1024-bit group libvncserver and Vino use the size of, and the 2048-bit one. The generator is 2.
static const uint8_t kTestModp1024[128] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC9, 0x0F, 0xDA, 0xA2, 0x21, 0x68, 0xC2, 0x34, 0xC4, 0xC6, 0x62, 0x8B, 0x80, 0xDC, 0x1C, 0xD1,
    0x29, 0x02, 0x4E, 0x08, 0x8A, 0x67, 0xCC, 0x74, 0x02, 0x0B, 0xBE, 0xA6, 0x3B, 0x13, 0x9B, 0x22, 0x51, 0x4A, 0x08, 0x79, 0x8E, 0x34, 0x04, 0xDD,
    0xEF, 0x95, 0x19, 0xB3, 0xCD, 0x3A, 0x43, 0x1B, 0x30, 0x2B, 0x0A, 0x6D, 0xF2, 0x5F, 0x14, 0x37, 0x4F, 0xE1, 0x35, 0x6D, 0x6D, 0x51, 0xC2, 0x45,
    0xE4, 0x85, 0xB5, 0x76, 0x62, 0x5E, 0x7E, 0xC6, 0xF4, 0x4C, 0x42, 0xE9, 0xA6, 0x37, 0xED, 0x6B, 0x0B, 0xFF, 0x5C, 0xB6, 0xF4, 0x06, 0xB7, 0xED,
    0xEE, 0x38, 0x6B, 0xFB, 0x5A, 0x89, 0x9F, 0xA5, 0xAE, 0x9F, 0x24, 0x11, 0x7C, 0x4B, 0x1F, 0xE6, 0x49, 0x28, 0x66, 0x51, 0xEC, 0xE6, 0x53, 0x81,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
static const uint8_t kTestModp2048[256] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC9, 0x0F, 0xDA, 0xA2, 0x21, 0x68, 0xC2, 0x34, 0xC4, 0xC6, 0x62, 0x8B, 0x80, 0xDC, 0x1C, 0xD1,
    0x29, 0x02, 0x4E, 0x08, 0x8A, 0x67, 0xCC, 0x74, 0x02, 0x0B, 0xBE, 0xA6, 0x3B, 0x13, 0x9B, 0x22, 0x51, 0x4A, 0x08, 0x79, 0x8E, 0x34, 0x04, 0xDD,
    0xEF, 0x95, 0x19, 0xB3, 0xCD, 0x3A, 0x43, 0x1B, 0x30, 0x2B, 0x0A, 0x6D, 0xF2, 0x5F, 0x14, 0x37, 0x4F, 0xE1, 0x35, 0x6D, 0x6D, 0x51, 0xC2, 0x45,
    0xE4, 0x85, 0xB5, 0x76, 0x62, 0x5E, 0x7E, 0xC6, 0xF4, 0x4C, 0x42, 0xE9, 0xA6, 0x37, 0xED, 0x6B, 0x0B, 0xFF, 0x5C, 0xB6, 0xF4, 0x06, 0xB7, 0xED,
    0xEE, 0x38, 0x6B, 0xFB, 0x5A, 0x89, 0x9F, 0xA5, 0xAE, 0x9F, 0x24, 0x11, 0x7C, 0x4B, 0x1F, 0xE6, 0x49, 0x28, 0x66, 0x51, 0xEC, 0xE4, 0x5B, 0x3D,
    0xC2, 0x00, 0x7C, 0xB8, 0xA1, 0x63, 0xBF, 0x05, 0x98, 0xDA, 0x48, 0x36, 0x1C, 0x55, 0xD3, 0x9A, 0x69, 0x16, 0x3F, 0xA8, 0xFD, 0x24, 0xCF, 0x5F,
    0x83, 0x65, 0x5D, 0x23, 0xDC, 0xA3, 0xAD, 0x96, 0x1C, 0x62, 0xF3, 0x56, 0x20, 0x85, 0x52, 0xBB, 0x9E, 0xD5, 0x29, 0x07, 0x70, 0x96, 0x96, 0x6D,
    0x67, 0x0C, 0x35, 0x4E, 0x4A, 0xBC, 0x98, 0x04, 0xF1, 0x74, 0x6C, 0x08, 0xCA, 0x18, 0x21, 0x7C, 0x32, 0x90, 0x5E, 0x46, 0x2E, 0x36, 0xCE, 0x3B,
    0xE3, 0x9E, 0x77, 0x2C, 0x18, 0x0E, 0x86, 0x03, 0x9B, 0x27, 0x83, 0xA2, 0xEC, 0x07, 0xA2, 0x8F, 0xB5, 0xC5, 0x5D, 0xF0, 0x6F, 0x4C, 0x52, 0xC9,
    0xDE, 0x2B, 0xCB, 0xF6, 0x95, 0x58, 0x17, 0x18, 0x39, 0x95, 0x49, 0x7C, 0xEA, 0x95, 0x6A, 0xE5, 0x15, 0xD2, 0x26, 0x18, 0x98, 0xFA, 0x05, 0x10,
    0x15, 0x72, 0x8E, 0x5A, 0x8A, 0xAC, 0xAA, 0x68, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

struct AnonTlsServer {
  using Bytes = std::vector<uint8_t>;
  enum class State { Hello, KeyExchange, ChangeCipherSpec, Finished, Open, Failed, Closed };
  static constexpr uint16_t kX25519 = 29, kP256 = 23;

  // --- what it does
  SharedPointer<network::ITcpSocket> tcp;
  crypto::IRandom* random = nullptr;
  uint16_t suite = 0x00a6;   // the cipher suite it picks (the client must have offered it)
  uint16_t group = kX25519;  // ECDH_anon: the curve
  Bytes dh_p = Bytes(kTestModp2048, kTestModp2048 + sizeof kTestModp2048), dh_g = {2};
  std::function<void(Bytes& body)> edit_key_exchange;   // changes the ServerKeyExchange's body before it goes (bad groups, damage)
  bool send_certificate_request = false;                // what an anonymous server must not do (RFC 5246 7.4.4)
  bool flip_finished = false;                            // a bit of the server's Finished flipped
  bool pick_unoffered = false;                           // pick `suite` even if the client did not offer it

  // --- what it saw
  State state = State::Hello;
  std::string failure;
  Bytes app_in;
  std::vector<uint16_t> client_suites;
  bool client_offered_tls13 = false, ems = false, etm = false;
  bool client_sent_alert = false;

  // --- the connection
  Bytes in, transcript, handshake_in;
  network::tls::RecordProtection rx, tx;
  const network::tls::CipherSuite* cs = nullptr;
  uint8_t client_random[32] = {}, server_random[32] = {}, master[48] = {};
  uint8_t dh_private[32] = {}, ec_private[66] = {};
  Bytes key_block;
  bool client_ems = false, client_etm = false;

  void fail(const std::string& why) {
    if (state == State::Failed) return;
    failure = why;
    state = State::Failed;
    if (tcp) tcp->abort();
  }
  static void put16(Bytes& v, uint32_t x) { v.push_back(static_cast<uint8_t>(x >> 8)), v.push_back(static_cast<uint8_t>(x)); }
  static void put24(Bytes& v, uint32_t x) { v.push_back(static_cast<uint8_t>(x >> 16)), put16(v, x); }
  static Bytes message(uint8_t type, const Bytes& body) {
    Bytes m = {type};
    put24(m, static_cast<uint32_t>(body.size()));
    m.insert(m.end(), body.begin(), body.end());
    return m;
  }
  Bytes transcript_hash() const {
    Bytes h(crypto::hash_size(cs->hash));
    crypto::hash(cs->hash, ConstByteView(transcript.data(), transcript.size()), h.data());
    return h;
  }
  Bytes prf(ConstByteView secret, const char* label, const Bytes& seed1, const Bytes& seed2, size_t length) const {
    Bytes out(length);
    network::tls::tls12_prf(cs->hash, secret, label, ConstByteView(seed1.data(), seed1.size()), ConstByteView(seed2.data(), seed2.size()), ByteView(out.data(), out.size()));
    return out;
  }
  void send_raw(const Bytes& bytes) {
    size_t at = 0;
    while (at < bytes.size()) {
      const uint32_t k = tcp->send(ConstByteView(bytes.data() + at, bytes.size() - at));
      if (!k) return fail("the test server's send buffer is full");
      at += k;
    }
  }
  void send_record(uint8_t type, const Bytes& plain) {
    Bytes out(plain.size() + 128);
    const uint32_t n = tx.seal(type, ConstByteView(plain.data(), plain.size()), out.data(), static_cast<uint32_t>(out.size()));
    out.resize(n);
    send_raw(out);
  }
  void send_handshake(const Bytes& m) {
    transcript.insert(transcript.end(), m.begin(), m.end());
    send_record(network::tls::kHandshake, m);
  }
  // Application data to the client.
  void send(const uint8_t* p, size_t n) {
    if (state != State::Open) return;
    for (size_t at = 0; at < n; at += 16384) send_record(network::tls::kApplicationData, Bytes(p + at, p + std::min(n, at + 16384)));
  }

  // b^e mod p (big-endian, p's length).
  static Bytes power(const Bytes& p, const Bytes& base, const uint8_t* exponent, size_t exponent_length) {
    crypto::MontRsaPrime mont;
    if (!mont.init(ConstByteView(p.data(), p.size()))) return {};
    crypto::MontRsaPrime::Num b, bm, r, plain;
    if (!mont.load(ConstByteView(base.data(), base.size()), &b)) return {};
    mont.to_mont(b, &bm);
    mont.pow_secret(bm, ConstByteView(exponent, exponent_length), &r);
    mont.from_mont(r, &plain);
    Bytes out(p.size());
    if (!mont.store(plain, ByteView(out.data(), out.size()))) return {};
    return out;
  }

  void poll() {
    if (!tcp || state == State::Failed || state == State::Closed) return;
    uint8_t b[4096];
    for (uint32_t n; (n = tcp->receive(ByteView(b))) > 0;) in.insert(in.end(), b, b + n);
    while (in.size() >= 5 && state != State::Failed && state != State::Closed) {
      const uint8_t type = in[0];
      const size_t length = (size_t{in[3]} << 8) | in[4];
      if (in.size() < 5 + length) break;
      Bytes payload(in.begin() + 5, in.begin() + 5 + length);
      in.erase(in.begin(), in.begin() + 5 + length);
      if (type == network::tls::kChangeCipherSpec) {
        if (state != State::ChangeCipherSpec || payload != Bytes{1}) return fail("an unexpected ChangeCipherSpec");
        set_read_keys();
        state = State::Finished;
        continue;
      }
      ConstByteView plain(payload.data(), payload.size());
      uint8_t inner = type;
      if (rx.active() && !rx.open(type, payload.data(), static_cast<uint32_t>(payload.size()), &plain, &inner)) return fail("a record from the client does not authenticate");
      Bytes data(plain.data(), plain.data() + plain.size());
      if (inner == network::tls::kAlert) {
        client_sent_alert = true;
        state = State::Closed;
        return;
      }
      if (inner == network::tls::kApplicationData) {
        if (state != State::Open) return fail("application data before the handshake is done");
        app_in.insert(app_in.end(), data.begin(), data.end());
        continue;
      }
      if (inner != network::tls::kHandshake) return fail("an unexpected record");
      handshake_in.insert(handshake_in.end(), data.begin(), data.end());
      while (handshake_in.size() >= 4 && state != State::Failed) {
        const size_t ml = (size_t{handshake_in[1]} << 16) | (size_t{handshake_in[2]} << 8) | handshake_in[3];
        if (handshake_in.size() < 4 + ml) break;
        const Bytes m(handshake_in.begin(), handshake_in.begin() + 4 + ml);
        handshake_in.erase(handshake_in.begin(), handshake_in.begin() + 4 + ml);
        handshake_message(m);
      }
    }
  }

  void handshake_message(const Bytes& m) {
    const Bytes body(m.begin() + 4, m.end());
    if (state == State::Hello && m[0] == 1) return client_hello(m, body);
    if (state == State::KeyExchange && m[0] == 16) return client_key_exchange(m, body);
    if (state == State::Finished && m[0] == 20) return client_finished(m, body);
    fail("an unexpected handshake message " + std::to_string(m[0]));
  }

  void client_hello(const Bytes& m, const Bytes& b) {
    transcript.insert(transcript.end(), m.begin(), m.end());
    size_t at = 0;
    auto need = [&](size_t n) { return at + n <= b.size(); };
    if (!need(35)) return fail("ClientHello cut short");
    if (((b[0] << 8) | b[1]) != 0x0303) return fail("the client does not offer TLS 1.2");
    memcpy(client_random, b.data() + 2, 32);
    at = 34;
    at += 1 + b[at];
    if (!need(2)) return fail("ClientHello cut short");
    const size_t suites = (size_t{b[at]} << 8) | b[at + 1];
    at += 2;
    if (!need(suites)) return fail("ClientHello cut short");
    for (size_t i = 0; i + 1 < suites; i += 2) client_suites.push_back(static_cast<uint16_t>((b[at + i] << 8) | b[at + i + 1]));
    at += suites;
    if (!need(1)) return fail("ClientHello cut short");
    at += 1 + b[at];
    if (need(2)) {
      const size_t end = at + 2 + ((size_t{b[at]} << 8) | b[at + 1]);
      at += 2;
      while (at + 4 <= end && end <= b.size()) {
        const uint16_t type = static_cast<uint16_t>((b[at] << 8) | b[at + 1]);
        const size_t l = (size_t{b[at + 2]} << 8) | b[at + 3];
        at += 4;
        if (type == 0x0017) client_ems = true;
        if (type == 0x0016) client_etm = true;
        if (type == 0x002b)
          for (size_t i = 1; i + 2 <= l && at + i + 1 < b.size(); i += 2) client_offered_tls13 |= b[at + i] == 3 && b[at + i + 1] == 4;
        at += l;
      }
    }
    if (!pick_unoffered && std::find(client_suites.begin(), client_suites.end(), suite) == client_suites.end()) return fail("the client did not offer the suite");
    cs = network::tls::find_suite(suite);
    if (!cs) return fail("unknown suite");
    // ServerHello
    (void)random->fill(ByteView(server_random, 32));
    Bytes hello;
    put16(hello, 0x0303);
    hello.insert(hello.end(), server_random, server_random + 32);
    hello.push_back(0);   // (no session ID: nothing to resume)
    put16(hello, suite);
    hello.push_back(0);
    Bytes ext;
    if (client_ems) put16(ext, 0x0017), put16(ext, 0), ems = true;
    if (client_etm && cs->cbc()) put16(ext, 0x0016), put16(ext, 0), etm = true;
    put16(ext, 0xff01), put16(ext, 1), ext.push_back(0);
    put16(hello, static_cast<uint32_t>(ext.size()));
    hello.insert(hello.end(), ext.begin(), ext.end());
    send_handshake(message(2, hello));
    // ServerKeyExchange: ServerDHParams or ServerECDHParams, unsigned
    Bytes ske;
    if (cs->kx == network::tls::SuiteKx::Dhe) {
      (void)random->fill(ByteView(dh_private, 32));
      dh_private[0] |= 0x80;
      const Bytes ys = power(dh_p, dh_g, dh_private, 32);
      put16(ske, static_cast<uint32_t>(dh_p.size()));
      ske.insert(ske.end(), dh_p.begin(), dh_p.end());
      put16(ske, static_cast<uint32_t>(dh_g.size()));
      ske.insert(ske.end(), dh_g.begin(), dh_g.end());
      put16(ske, static_cast<uint32_t>(ys.size()));
      ske.insert(ske.end(), ys.begin(), ys.end());
    } else {
      ske.push_back(3);
      put16(ske, group);
      if (group == kX25519) {
        (void)random->fill(ByteView(ec_private, 32));
        uint8_t pub[32];
        crypto::x25519_public_key(ec_private, pub);
        ske.push_back(32);
        ske.insert(ske.end(), pub, pub + 32);
      } else {
        uint8_t pub[65];
        if (!crypto::ec_generate_private(crypto::EcCurve::P256, *random, ec_private) || !crypto::ec_public_key(crypto::EcCurve::P256, ec_private, pub)) return fail("P-256 key");
        ske.push_back(65);
        ske.insert(ske.end(), pub, pub + 65);
      }
    }
    if (edit_key_exchange) edit_key_exchange(ske);
    send_handshake(message(12, ske));
    if (send_certificate_request) send_handshake(message(13, Bytes{1, 64, 0, 2, 4, 3, 0, 0}));
    send_handshake(message(14, {}));
    state = State::KeyExchange;
  }

  void client_key_exchange(const Bytes& m, const Bytes& b) {
    transcript.insert(transcript.end(), m.begin(), m.end());
    Bytes premaster;
    if (cs->kx == network::tls::SuiteKx::Dhe) {
      if (b.size() < 2 || b.size() != 2 + ((size_t{b[0]} << 8) | b[1])) return fail("ClientDiffieHellmanPublic is not valid");
      const Bytes yc(b.begin() + 2, b.end());
      if (yc.size() != dh_p.size()) return fail("the client's public value is not as long as the prime");
      const Bytes z = power(dh_p, yc, dh_private, 32);
      size_t skip = 0;
      while (skip < z.size() && z[skip] == 0) ++skip;   // (RFC 5246 8.1.2: without its leading zeros)
      premaster.assign(z.begin() + skip, z.end());
    } else {
      if (b.empty() || b.size() != 1 + size_t{b[0]}) return fail("ClientECDiffieHellmanPublic is not valid");
      if (group == kX25519) {
        if (b[0] != 32) return fail("not an X25519 key");
        premaster.resize(32);
        if (!crypto::x25519_shared_secret(ec_private, b.data() + 1, premaster.data())) return fail("X25519");
      } else {
        premaster.resize(32);
        if (!crypto::ec_ecdh(crypto::EcCurve::P256, ec_private, ConstByteView(b.data() + 1, b.size() - 1), premaster.data())) return fail("P-256 ECDH");
      }
    }
    const Bytes randoms_c(client_random, client_random + 32), randoms_s(server_random, server_random + 32);
    const Bytes m48 = ems ? prf(ConstByteView(premaster.data(), premaster.size()), "extended master secret", transcript_hash(), {}, 48)
                          : prf(ConstByteView(premaster.data(), premaster.size()), "master secret", randoms_c, randoms_s, 48);
    memcpy(master, m48.data(), 48);
    const uint32_t key = network::tls::aead_key_size(cs->aead), mac = cs->cbc() ? crypto::hash_size(cs->mac) : 0, iv = cs->cbc() ? 0 : 4;
    key_block = prf(ConstByteView(master, 48), "key expansion", randoms_s, randoms_c, 2 * mac + 2 * key + 2 * iv);
    state = State::ChangeCipherSpec;
  }

  // The key block (RFC 5246 6.3): client MAC key, server MAC key, client key, server key, client IV, server IV.
  void set_side(network::tls::RecordProtection& side, bool client) {
    const uint32_t key = network::tls::aead_key_size(cs->aead), mac = cs->cbc() ? crypto::hash_size(cs->mac) : 0;
    const uint8_t* k = key_block.data() + 2 * mac + (client ? 0 : key);
    if (cs->cbc()) {
      (void)side.set_cbc_keys(cs->aead, cs->mac, k, key_block.data() + (client ? 0 : mac), etm, random);
    } else {
      (void)side.set_keys(cs->aead, false, k, key_block.data() + 2 * key + (client ? 0 : 4), 4);
    }
  }
  void set_read_keys() { set_side(rx, true); }

  void client_finished(const Bytes& m, const Bytes& b) {
    const Bytes expected = prf(ConstByteView(master, 48), "client finished", transcript_hash(), {}, 12);
    if (b != expected) return fail("the client's Finished is wrong");
    transcript.insert(transcript.end(), m.begin(), m.end());
    send_record(network::tls::kChangeCipherSpec, Bytes{1});
    set_side(tx, false);
    Bytes verify = prf(ConstByteView(master, 48), "server finished", transcript_hash(), {}, 12);
    if (flip_finished) verify[3] ^= 0x20;
    send_handshake(message(20, verify));
    state = State::Open;
  }
};

}  // namespace vnctest
