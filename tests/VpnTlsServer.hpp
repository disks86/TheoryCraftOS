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

// A minimal TLS 1.3 server for tests (RFC 8446), over any ITcpSocket: TLS_AES_128_GCM_SHA256 with an X25519 key share, an ECDSA P-256
// certificate (made here, with a CA of its own: TestPki), no HelloRetryRequest; on request a CertificateRequest (ECDSA P-256 client
// certificates, whose CertificateVerify is checked), a NewSessionTicket after the handshake, and the exporter (RFC 8446 7.5). With a
// Tls13Tickets store the tickets are real: a client that offers one (pre_shared_key with psk_dhe_ke, its binder checked) is resumed, with no
// Certificate or CertificateVerify (RFC 8446 2.2, 4.2.11). It does
// what a server must for the client in src/Network/Tls to connect, and checks the client's Finished. Built from the RFC on the crypto primitives and the
// record layer (tls::RecordProtection), not on the client's handshake code.
#pragma once
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "Crypto/Aead.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Ecc.hpp"
#include "Crypto/X509.hpp"
#include "Network/Tls/TlsKeys.hpp"

namespace vpntest {

// ---- DER, enough for certificates

inline std::vector<uint8_t> der(uint8_t tag, const std::vector<uint8_t>& content) {
  std::vector<uint8_t> out = {tag};
  const size_t n = content.size();
  if (n < 0x80) out.push_back(static_cast<uint8_t>(n));
  else if (n < 0x100) out.insert(out.end(), {0x81, static_cast<uint8_t>(n)});
  else out.insert(out.end(), {0x82, static_cast<uint8_t>(n >> 8), static_cast<uint8_t>(n)});
  out.insert(out.end(), content.begin(), content.end());
  return out;
}
inline std::vector<uint8_t> cat(std::initializer_list<std::vector<uint8_t>> parts) {
  std::vector<uint8_t> out;
  for (auto& p : parts) out.insert(out.end(), p.begin(), p.end());
  return out;
}
inline std::vector<uint8_t> der_uint(const uint8_t* p, size_t n) {
  while (n > 1 && p[0] == 0 && !(p[1] & 0x80)) ++p, --n;
  std::vector<uint8_t> v;
  if (p[0] & 0x80) v.push_back(0);
  v.insert(v.end(), p, p + n);
  return der(0x02, v);
}
inline std::vector<uint8_t> der_oid(std::initializer_list<uint8_t> bytes) { return der(0x06, std::vector<uint8_t>(bytes)); }
inline std::vector<uint8_t> der_name(const std::string& cn) {
  return der(0x30, der(0x31, der(0x30, cat({der_oid({0x55, 0x04, 0x03}), der(0x0C, std::vector<uint8_t>(cn.begin(), cn.end()))}))));
}
// r | s (32 bytes each) as an ECDSA-Sig-Value.
inline std::vector<uint8_t> der_ecdsa(const uint8_t raw[64]) { return der(0x30, cat({der_uint(raw, 32), der_uint(raw + 32, 32)})); }

struct TestKey {
  uint8_t priv[32] = {}, pub[65] = {};
  void make(crypto::IRandom& r) {
    (void)crypto::ec_generate_private(crypto::EcCurve::P256, r, priv);
    (void)crypto::ec_public_key(crypto::EcCurve::P256, priv, pub);
  }
  std::vector<uint8_t> sign(ConstByteView data, crypto::IRandom& r) const {
    uint8_t digest[32], raw[64];
    crypto::hash(crypto::HashKind::Sha256, data, digest);
    (void)crypto::ecdsa_sign(crypto::EcCurve::P256, priv, digest, 32, r, raw);
    return der_ecdsa(raw);
  }
};

// A CA and a server certificate it signed (for `host`), ECDSA P-256, valid 2024 to 2049.
struct TestPki {
  TestKey ca_key, server_key;
  std::vector<uint8_t> ca_der, server_der;
  std::string ca_pem;

  static std::vector<uint8_t> certificate(const std::string& subject, const std::string& issuer, const TestKey& subject_key, const TestKey& issuer_key, bool ca,
                                          const std::string& dns, uint8_t serial, crypto::IRandom& r) {
    const auto alg = der(0x30, der_oid({0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x02}));
    const auto validity = der(0x30, cat({der(0x17, {'2', '4', '0', '1', '0', '1', '0', '0', '0', '0', '0', '0', 'Z'}),
                                         der(0x17, {'4', '9', '1', '2', '3', '1', '2', '3', '5', '9', '5', '9', 'Z'})}));
    const auto spki = der(0x30, cat({der(0x30, cat({der_oid({0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01}), der_oid({0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07})})),
                                     der(0x03, cat({{0}, std::vector<uint8_t>(subject_key.pub, subject_key.pub + 65)}))}));
    std::vector<uint8_t> extensions;
    if (ca) {
      extensions = cat({der(0x30, cat({der_oid({0x55, 0x1D, 0x13}), der(0x01, {0xFF}), der(0x04, der(0x30, der(0x01, {0xFF})))})),
                        der(0x30, cat({der_oid({0x55, 0x1D, 0x0F}), der(0x01, {0xFF}), der(0x04, der(0x03, {0x01, 0x06}))}))});
    } else {
      extensions = cat({der(0x30, cat({der_oid({0x55, 0x1D, 0x0F}), der(0x01, {0xFF}), der(0x04, der(0x03, {0x07, 0x80}))})),
                        der(0x30, cat({der_oid({0x55, 0x1D, 0x25}), der(0x04, der(0x30, der_oid({0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x03, 0x01})))})),
                        der(0x30, cat({der_oid({0x55, 0x1D, 0x11}), der(0x04, der(0x30, der(0x82, std::vector<uint8_t>(dns.begin(), dns.end()))))}))});
    }
    const uint8_t serial_bytes[2] = {0x10, serial};
    const auto tbs = der(0x30, cat({der(0xA0, der(0x02, {0x02})), der_uint(serial_bytes, 2), alg, der_name(issuer), validity, der_name(subject), spki,
                                    der(0xA3, der(0x30, extensions))}));
    const auto signature = issuer_key.sign(ConstByteView(tbs.data(), tbs.size()), r);
    return der(0x30, cat({tbs, alg, der(0x03, cat({{0}, signature}))}));
  }

  static std::string pem(const std::vector<uint8_t>& d) {
    static const char* b64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string body;
    for (size_t i = 0; i < d.size(); i += 3) {
      const uint32_t v = (uint32_t{d[i]} << 16) | (i + 1 < d.size() ? uint32_t{d[i + 1]} << 8 : 0) | (i + 2 < d.size() ? d[i + 2] : 0);
      body += b64[v >> 18];
      body += b64[(v >> 12) & 63];
      body += i + 1 < d.size() ? b64[(v >> 6) & 63] : '=';
      body += i + 2 < d.size() ? b64[v & 63] : '=';
    }
    std::string out = "-----BEGIN CERTIFICATE-----\n";
    for (size_t i = 0; i < body.size(); i += 64) out += body.substr(i, 64) + "\n";
    return out + "-----END CERTIFICATE-----\n";
  }

  void make(const std::string& host, crypto::IRandom& r, const std::string& ca_name = "Test VPN CA") {
    ca_key.make(r);
    server_key.make(r);
    ca_der = certificate(ca_name, ca_name, ca_key, ca_key, true, "", 1, r);
    server_der = certificate(host, ca_name, server_key, ca_key, false, host, 2, r);
    ca_pem = pem(ca_der);
  }
};

// ---- the server

// The tickets a TLS 1.3 server issued (ticket -> its PSK, RFC 8446 4.6.1), kept across connections; the test owns it.
struct Tls13Tickets {
  std::map<std::vector<uint8_t>, std::vector<uint8_t>> psk_by_ticket;
  int issued = 0, resumptions = 0, refused = 0;
};

struct TlsServer {
  enum class State { Hello, ClientFinished, Open, Failed, Closed };
  SharedPointer<ITcpSocket> tcp;
  const TestPki* pki = nullptr;
  crypto::IRandom* random = nullptr;
  State state = State::Hello;
  std::string failure;
  std::vector<uint8_t> in, app_in, transcript;
  network::tls::RecordProtection rx, tx;
  uint8_t handshake_secret[32] = {}, client_hs[32] = {}, server_hs[32] = {}, client_ap[32] = {}, server_ap[32] = {};
  bool tamper_next = false;   // flip a bit in the next application record sent
  bool replay_next = false;   // send the next application record twice
  bool request_client_certificate = false;   // send a CertificateRequest (ecdsa_secp256r1_sha256)
  bool send_ticket = false;                  // a NewSessionTicket once the client's Finished checks out
  Tls13Tickets* tickets = nullptr;           // with send_ticket: real tickets, kept here, and resumed when a client offers one
  bool refuse_resumption = false;            // a full handshake whatever ticket the client offers
  bool resumed = false;                      // this connection resumed a ticket (no certificate was sent)
  uint8_t master_secret[32] = {};
  std::vector<uint8_t> client_certificate;   // the client's leaf, once its CertificateVerify checked out
  std::vector<uint8_t> client_handshake;     // the client's second flight, collected until whole messages are there
  uint8_t exporter_master[32] = {};

  void fail(const std::string& why) {
    if (state == State::Failed) return;
    failure = why;
    state = State::Failed;
    if (tcp) tcp->abort();
  }

  static void put16(std::vector<uint8_t>& v, uint32_t x) { v.push_back(static_cast<uint8_t>(x >> 8)), v.push_back(static_cast<uint8_t>(x)); }
  static void put24(std::vector<uint8_t>& v, uint32_t x) { v.push_back(static_cast<uint8_t>(x >> 16)), put16(v, x); }
  static std::vector<uint8_t> handshake(uint8_t type, const std::vector<uint8_t>& body) {
    std::vector<uint8_t> m = {type};
    put24(m, static_cast<uint32_t>(body.size()));
    m.insert(m.end(), body.begin(), body.end());
    return m;
  }
  void transcript_hash(uint8_t out[32]) const { crypto::hash(crypto::HashKind::Sha256, ConstByteView(transcript.data(), transcript.size()), out); }
  static void set(network::tls::RecordProtection& side, const uint8_t secret[32]) {
    uint8_t key[16], iv[12];
    (void)network::tls::hkdf_expand_label(crypto::HashKind::Sha256, ConstByteView(secret, 32), "key", ConstByteView(), ByteView(key));
    (void)network::tls::hkdf_expand_label(crypto::HashKind::Sha256, ConstByteView(secret, 32), "iv", ConstByteView(), ByteView(iv));
    side.reset();
    (void)side.set_keys(network::tls::AeadKind::Aes128Gcm, true, key, iv, 12);
  }
  void send_record(uint8_t type, const std::vector<uint8_t>& plain) {
    std::vector<uint8_t> out(plain.size() + 64);
    const uint32_t n = tx.seal(type, ConstByteView(plain.data(), plain.size()), out.data(), static_cast<uint32_t>(out.size()));
    out.resize(n);
    if (type == network::tls::kApplicationData && tamper_next) {
      out[out.size() - 3] ^= 0x10;
      tamper_next = false;
    }
    send_raw(out);
    if (type == network::tls::kApplicationData && replay_next) {
      replay_next = false;
      send_raw(out);
    }
  }
  void send_raw(const std::vector<uint8_t>& bytes) {
    size_t at = 0;
    while (at < bytes.size()) {
      const uint32_t k = tcp->send(ConstByteView(bytes.data() + at, bytes.size() - at));
      if (!k) {
        fail("the test server's send buffer is full");
        return;
      }
      at += k;
    }
  }

  // Application data to the client.
  void send(const uint8_t* p, size_t n) {
    if (state != State::Open) return;
    for (size_t at = 0; at < n; at += 16384) send_record(network::tls::kApplicationData, std::vector<uint8_t>(p + at, p + std::min(n, at + 16384)));
  }

  void poll() {
    if (!tcp || state == State::Failed || state == State::Closed) return;
    uint8_t b[4096];
    for (uint32_t n; (n = tcp->receive(ByteView(b))) > 0;) in.insert(in.end(), b, b + n);
    while (in.size() >= 5 && state != State::Failed && state != State::Closed) {
      const uint8_t type = in[0];
      const size_t length = (in[3] << 8) | in[4];
      if (in.size() < 5 + length) break;
      std::vector<uint8_t> payload(in.begin() + 5, in.begin() + 5 + length);
      in.erase(in.begin(), in.begin() + 5 + length);
      if (type == network::tls::kChangeCipherSpec) continue;   // (middlebox compatibility: ignored)
      ConstByteView plain;
      uint8_t inner = type;
      if (rx.active()) {
        if (!rx.open(type, payload.data(), static_cast<uint32_t>(payload.size()), &plain, &inner)) return fail("a record from the client does not authenticate");
      } else {
        plain = ConstByteView(payload.data(), payload.size());
      }
      std::vector<uint8_t> data(plain.data(), plain.data() + plain.size());
      if (inner == network::tls::kAlert) {
        state = State::Closed;
        return;
      }
      if (state == State::Hello && inner == network::tls::kHandshake) client_hello(data);
      else if (state == State::ClientFinished && inner == network::tls::kHandshake) client_flight(data);
      else if (state == State::Open && inner == network::tls::kApplicationData) app_in.insert(app_in.end(), data.begin(), data.end());
      else if (state == State::Open && inner == network::tls::kHandshake) continue;   // (KeyUpdate and the like are not sent by the client)
      else return fail("an unexpected record");
    }
    if (tcp->peer_closed() && in.empty() && state == State::Open) state = State::Closed;
  }

  void client_hello(const std::vector<uint8_t>& m) {
    if (m.size() < 4 || m[0] != 1) return fail("not a ClientHello");
    transcript.insert(transcript.end(), m.begin(), m.end());
    size_t at = 4 + 2 + 32;
    const size_t sid_length = m[at];
    const std::vector<uint8_t> session_id(m.begin() + at + 1, m.begin() + at + 1 + sid_length);
    at += 1 + sid_length;
    const size_t suites = (m[at] << 8) | m[at + 1];
    bool aes128 = false;
    for (size_t i = 0; i < suites; i += 2) aes128 |= m[at + 2 + i] == 0x13 && m[at + 3 + i] == 0x01;
    at += 2 + suites;
    at += 1 + m[at];
    const size_t ext_end = at + 2 + ((m[at] << 8) | m[at + 1]);
    at += 2;
    const uint8_t* client_share = nullptr;
    std::vector<uint8_t> psk;   // the ticket's, when the client offered one we issued and its binder checks out
    bool psk_dhe_ke = false;
    while (at + 4 <= ext_end) {
      const uint16_t type = static_cast<uint16_t>((m[at] << 8) | m[at + 1]);
      const size_t length = (m[at + 2] << 8) | m[at + 3];
      if (at + 4 + length > ext_end || ext_end > m.size()) return fail("a malformed ClientHello extension");
      if (type == 0x002D) {   // psk_key_exchange_modes
        for (size_t k = at + 5; k < at + 4 + length; ++k) psk_dhe_ke |= m[k] == 1;
      } else if (type == 0x0029) {   // pre_shared_key: identities, then binders; it is the last extension (RFC 8446 4.2.11)
        if (at + 4 + length != ext_end) return fail("pre_shared_key is not the last extension");
        if (!parse_pre_shared_key(m, at + 4, at + 4 + length, psk_dhe_ke, &psk)) return;
      } else if (type == 0x0033) {
        for (size_t k = at + 6; k + 4 <= at + 4 + length;) {
          const uint16_t group = static_cast<uint16_t>((m[k] << 8) | m[k + 1]);
          const size_t kl = (m[k + 2] << 8) | m[k + 3];
          if (group == 0x001D && kl == 32) client_share = &m[k + 4];
          k += 4 + kl;
        }
      }
      at += 4 + length;
    }
    if (!aes128 || !client_share) return fail("the client offers nothing this server does");
    resumed = !psk.empty();
    if (resumed) ++tickets->resumptions;
    uint8_t priv[32], pub[32], shared[32], server_random[32];
    (void)random->fill(ByteView(priv));
    (void)random->fill(ByteView(server_random));
    crypto::x25519_public_key(priv, pub);
    if (!crypto::x25519_shared_secret(priv, client_share, shared)) return fail("a bad key share");
    std::vector<uint8_t> sh = {0x03, 0x03};
    sh.insert(sh.end(), server_random, server_random + 32);
    sh.push_back(static_cast<uint8_t>(session_id.size()));
    sh.insert(sh.end(), session_id.begin(), session_id.end());
    sh.insert(sh.end(), {0x13, 0x01, 0x00});
    std::vector<uint8_t> ext = {0x00, 0x2B, 0x00, 0x02, 0x03, 0x04, 0x00, 0x33, 0x00, 0x24, 0x00, 0x1D, 0x00, 0x20};
    ext.insert(ext.end(), pub, pub + 32);
    if (resumed) ext.insert(ext.end(), {0x00, 0x29, 0x00, 0x02, 0x00, 0x00});   // selected_identity 0
    put16(sh, static_cast<uint32_t>(ext.size()));
    sh.insert(sh.end(), ext.begin(), ext.end());
    const auto sh_message = handshake(2, sh);
    transcript.insert(transcript.end(), sh_message.begin(), sh_message.end());
    send_record(network::tls::kHandshake, sh_message);
    send_raw({0x14, 0x03, 0x03, 0x00, 0x01, 0x01});
    // Key schedule (RFC 8446 7.1).
    const uint8_t zeros[32] = {};
    uint8_t early[32], derived[32], empty_hash[32], hash[32];
    crypto::hash(crypto::HashKind::Sha256, ConstByteView(), empty_hash);
    if (resumed) crypto::hkdf_extract(crypto::HashKind::Sha256, ConstByteView(zeros), ConstByteView(psk.data(), psk.size()), early);
    else crypto::hkdf_extract(crypto::HashKind::Sha256, ConstByteView(zeros), ConstByteView(zeros), early);
    (void)network::tls::derive_secret(crypto::HashKind::Sha256, ConstByteView(early), "derived", ConstByteView(empty_hash), derived);
    crypto::hkdf_extract(crypto::HashKind::Sha256, ConstByteView(derived), ConstByteView(shared), handshake_secret);
    transcript_hash(hash);
    (void)network::tls::derive_secret(crypto::HashKind::Sha256, ConstByteView(handshake_secret), "c hs traffic", ConstByteView(hash), client_hs);
    (void)network::tls::derive_secret(crypto::HashKind::Sha256, ConstByteView(handshake_secret), "s hs traffic", ConstByteView(hash), server_hs);
    set(tx, server_hs);
    set(rx, client_hs);
    // EncryptedExtensions, Certificate, CertificateVerify, Finished.
    std::vector<uint8_t> flight;
    auto add = [&](const std::vector<uint8_t>& message) {
      transcript.insert(transcript.end(), message.begin(), message.end());
      flight.insert(flight.end(), message.begin(), message.end());
    };
    add(handshake(8, {0x00, 0x00}));
    if (request_client_certificate && !resumed)   // context empty; signature_algorithms: ecdsa_secp256r1_sha256
      add(handshake(13, {0x00, 0x00, 0x08, 0x00, 0x0D, 0x00, 0x04, 0x00, 0x02, 0x04, 0x03}));
    if (!resumed) certificate_and_verify(add);
    finish_flight(add, flight, empty_hash);
  }

  template <typename Add>
  void certificate_and_verify(Add& add) {
    uint8_t hash[32];
    std::vector<uint8_t> cert = {0x00};
    std::vector<uint8_t> list;
    put24(list, static_cast<uint32_t>(pki->server_der.size()));
    list.insert(list.end(), pki->server_der.begin(), pki->server_der.end());
    put16(list, 0);
    put24(cert, static_cast<uint32_t>(list.size()));
    cert.insert(cert.end(), list.begin(), list.end());
    add(handshake(11, cert));
    transcript_hash(hash);
    std::vector<uint8_t> content(64, 0x20);
    const char* context = "TLS 1.3, server CertificateVerify";
    content.insert(content.end(), context, context + strlen(context));
    content.push_back(0);
    content.insert(content.end(), hash, hash + 32);
    const auto signature = pki->server_key.sign(ConstByteView(content.data(), content.size()), *random);
    std::vector<uint8_t> cv = {0x04, 0x03};
    put16(cv, static_cast<uint32_t>(signature.size()));
    cv.insert(cv.end(), signature.begin(), signature.end());
    add(handshake(15, cv));
  }

  template <typename Add>
  void finish_flight(Add& add, std::vector<uint8_t>& flight, const uint8_t empty_hash[32]) {
    const uint8_t zeros[32] = {};
    uint8_t hash[32];
    transcript_hash(hash);
    uint8_t finished_key[32], verify[32];
    (void)network::tls::hkdf_expand_label(crypto::HashKind::Sha256, ConstByteView(server_hs), "finished", ConstByteView(), ByteView(finished_key));
    crypto::hmac(crypto::HashKind::Sha256, ConstByteView(finished_key), ConstByteView(hash), verify);
    add(handshake(20, std::vector<uint8_t>(verify, verify + 32)));
    send_record(network::tls::kHandshake, flight);
    // Application secrets (from the transcript up to the server's Finished).
    uint8_t derived2[32];
    uint8_t* const master = master_secret;
    (void)network::tls::derive_secret(crypto::HashKind::Sha256, ConstByteView(handshake_secret), "derived", ConstByteView(empty_hash, 32), derived2);
    crypto::hkdf_extract(crypto::HashKind::Sha256, ConstByteView(derived2), ConstByteView(zeros), master);
    transcript_hash(hash);
    (void)network::tls::derive_secret(crypto::HashKind::Sha256, ConstByteView(master, 32), "c ap traffic", ConstByteView(hash), client_ap);
    (void)network::tls::derive_secret(crypto::HashKind::Sha256, ConstByteView(master, 32), "s ap traffic", ConstByteView(hash), server_ap);
    (void)network::tls::derive_secret(crypto::HashKind::Sha256, ConstByteView(master, 32), "exp master", ConstByteView(hash), exporter_master);
    set(tx, server_ap);
    state = State::ClientFinished;
  }

  // pre_shared_key in a ClientHello (RFC 8446 4.2.11): identities<7..2^16-1> of (identity<1..2^16-1>, obfuscated_ticket_age u32), binders<33..2^16-1>
  // of PskBinderEntry<32..255>. The first identity is taken when it is a ticket this server issued, the client allows psk_dhe_ke, and its binder
  // (HMAC over the ClientHello up to the binders, with the binder key of the PSK, 4.2.11.2) checks out. False if the extension is malformed or
  // the binder is wrong (the connection has failed).
  bool parse_pre_shared_key(const std::vector<uint8_t>& m, size_t at, size_t end, bool psk_dhe_ke, std::vector<uint8_t>* psk) {
    if (at + 2 > end) return fail("a malformed pre_shared_key"), false;
    const size_t identities_end = at + 2 + ((m[at] << 8) | m[at + 1]);
    if (identities_end + 2 > end) return fail("a malformed pre_shared_key"), false;
    std::vector<uint8_t> first;
    for (size_t k = at + 2; k < identities_end;) {
      if (k + 2 > identities_end) return fail("a malformed pre_shared_key"), false;
      const size_t n = (m[k] << 8) | m[k + 1];
      if (n == 0 || k + 2 + n + 4 > identities_end) return fail("a malformed pre_shared_key"), false;
      if (first.empty()) first.assign(m.begin() + k + 2, m.begin() + k + 2 + n);
      k += 2 + n + 4;
    }
    const size_t binders_at = identities_end;   // the ClientHello up to here is what the binders cover
    const size_t binders_end = binders_at + 2 + ((m[binders_at] << 8) | m[binders_at + 1]);
    if (binders_end != end || binders_at + 3 > end) return fail("a malformed pre_shared_key"), false;
    const size_t binder_length = m[binders_at + 2];
    if (binder_length < 32 || binders_at + 3 + binder_length > end) return fail("a malformed pre_shared_key"), false;
    if (!tickets || refuse_resumption || !psk_dhe_ke || first.empty()) return true;
    const auto it = tickets->psk_by_ticket.find(first);
    if (it == tickets->psk_by_ticket.end() || binder_length != 32) {
      ++tickets->refused;
      return true;   // (not ours: a full handshake)
    }
    const uint8_t zeros[32] = {};
    uint8_t early[32], empty_hash[32], binder_key[32], finished_key[32], hash[32], expected[32];
    crypto::hkdf_extract(crypto::HashKind::Sha256, ConstByteView(zeros), ConstByteView(it->second.data(), it->second.size()), early);
    crypto::hash(crypto::HashKind::Sha256, ConstByteView(), empty_hash);
    (void)network::tls::derive_secret(crypto::HashKind::Sha256, ConstByteView(early), "res binder", ConstByteView(empty_hash), binder_key);
    (void)network::tls::hkdf_expand_label(crypto::HashKind::Sha256, ConstByteView(binder_key), "finished", ConstByteView(), ByteView(finished_key));
    crypto::hash(crypto::HashKind::Sha256, ConstByteView(m.data(), binders_at), hash);
    crypto::hmac(crypto::HashKind::Sha256, ConstByteView(finished_key), ConstByteView(hash), expected);
    if (memcmp(expected, m.data() + binders_at + 3, 32) != 0) return fail("the PSK binder is wrong"), false;
    *psk = it->second;
    tickets->psk_by_ticket.erase(it);   // (a ticket is used once)
    return true;
  }

  // RFC 8446 7.5: HKDF-Expand-Label(Derive-Secret(exporter_master, label, ""), "exporter", Hash(context), length). (Written out here
  // rather than through tls13_export, so a mistake there does not cancel out; hkdf_expand_label takes labels of 12 bytes at most.)
  static std::vector<uint8_t> expand_label(const uint8_t* secret, const std::string& label, const uint8_t* context, size_t context_length, size_t length) {
    std::vector<uint8_t> info = {static_cast<uint8_t>(length >> 8), static_cast<uint8_t>(length), static_cast<uint8_t>(6 + label.size())};
    const std::string full = "tls13 " + label;
    info.insert(info.end(), full.begin(), full.end());
    info.push_back(static_cast<uint8_t>(context_length));
    info.insert(info.end(), context, context + context_length);
    std::vector<uint8_t> out(length);
    if (!crypto::hkdf_expand(crypto::HashKind::Sha256, ConstByteView(secret, 32), ConstByteView(info.data(), info.size()), ByteView(out.data(), out.size()))) out.clear();
    return out;
  }
  std::vector<uint8_t> export_keying_material(const std::string& label, const std::vector<uint8_t>& context, size_t length) const {
    uint8_t empty_hash[32], context_hash[32];
    crypto::hash(crypto::HashKind::Sha256, ConstByteView(), empty_hash);
    crypto::hash(crypto::HashKind::Sha256, ConstByteView(context.data(), context.size()), context_hash);
    const std::vector<uint8_t> secret = expand_label(exporter_master, label, empty_hash, 32, 32);
    return expand_label(secret.data(), "exporter", context_hash, 32, length);
  }

  // The client's Certificate, CertificateVerify (when a certificate was asked for) and Finished, however they were split into records.
  void client_flight(const std::vector<uint8_t>& data) {
    client_handshake.insert(client_handshake.end(), data.begin(), data.end());
    while (client_handshake.size() >= 4 && state == State::ClientFinished) {
      const size_t length = (size_t{client_handshake[1]} << 16) | (client_handshake[2] << 8) | client_handshake[3];
      if (client_handshake.size() < 4 + length) return;
      const std::vector<uint8_t> m(client_handshake.begin(), client_handshake.begin() + 4 + length);
      client_handshake.erase(client_handshake.begin(), client_handshake.begin() + 4 + length);
      if (m[0] == 11 && request_client_certificate) client_certificate_message(m);
      else if (m[0] == 15 && request_client_certificate && !pending_leaf.empty()) client_certificate_verify(m);
      else if (m[0] == 20) client_finished(m);
      else return fail("an unexpected message in the client's second flight");
    }
  }
  std::vector<uint8_t> pending_leaf;
  void client_certificate_message(const std::vector<uint8_t>& m) {
    // context<0..255>, certificate_list<0..2^24-1> of (cert_data<1..2^24-1>, extensions<0..2^16-1>)
    if (m.size() < 4 + 1 + 3 || m[4] != 0) return fail("a malformed client Certificate");
    const size_t list = (size_t{m[5]} << 16) | (m[6] << 8) | m[7];
    if (8 + list != m.size()) return fail("a malformed client Certificate");
    if (list) {
      if (list < 3) return fail("a malformed client Certificate");
      const size_t n = (size_t{m[8]} << 16) | (m[9] << 8) | m[10];
      if (11 + n > m.size()) return fail("a malformed client Certificate");
      pending_leaf.assign(m.begin() + 11, m.begin() + 11 + n);
    }
    transcript.insert(transcript.end(), m.begin(), m.end());
  }
  void client_certificate_verify(const std::vector<uint8_t>& m) {
    if (m.size() < 8 || m[4] != 0x04 || m[5] != 0x03) return fail("a client CertificateVerify with a scheme that was not asked for");
    const size_t n = (m[6] << 8) | m[7];
    if (8 + n != m.size()) return fail("a malformed client CertificateVerify");
    uint8_t hash[32], digest[32];
    transcript_hash(hash);
    std::vector<uint8_t> content(64, 0x20);
    const char* context = "TLS 1.3, client CertificateVerify";
    content.insert(content.end(), context, context + strlen(context));
    content.push_back(0);
    content.insert(content.end(), hash, hash + 32);
    crypto::hash(crypto::HashKind::Sha256, ConstByteView(content.data(), content.size()), digest);
    crypto::Certificate leaf;
    ConstByteView r, sv;
    if (crypto::parse_certificate(ConstByteView(pending_leaf.data(), pending_leaf.size()), &leaf) != crypto::CertStatus::Ok || leaf.ec_point.size() != 65 ||
        !crypto::parse_ecdsa_signature(ConstByteView(m.data() + 8, n), &r, &sv) || !crypto::ecdsa_verify(crypto::EcCurve::P256, leaf.ec_point, digest, 32, r, sv))
      return fail("the client's CertificateVerify does not verify");
    client_certificate = pending_leaf;
    transcript.insert(transcript.end(), m.begin(), m.end());
  }

  void client_finished(const std::vector<uint8_t>& m) {
    if (m.size() != 36 || m[0] != 20) return fail("not the client's Finished");
    uint8_t hash[32], finished_key[32], verify[32];
    transcript_hash(hash);
    (void)network::tls::hkdf_expand_label(crypto::HashKind::Sha256, ConstByteView(client_hs), "finished", ConstByteView(), ByteView(finished_key));
    crypto::hmac(crypto::HashKind::Sha256, ConstByteView(finished_key), ConstByteView(hash), verify);
    if (memcmp(verify, m.data() + 4, 32) != 0) return fail("the client's Finished is wrong");
    transcript.insert(transcript.end(), m.begin(), m.end());
    set(rx, client_ap);
    state = State::Open;
    if (send_ticket) {   // lifetime 7200, age_add, nonce "n", ticket of 16 bytes, no extensions
      std::vector<uint8_t> ticket(16, 0xAB);
      if (tickets) {   // a ticket of its own, whose PSK (RFC 8446 4.6.1) is remembered
        (void)random->fill(ByteView(ticket.data(), ticket.size()));
        uint8_t res_master[32];
        std::vector<uint8_t> psk(32);
        transcript_hash(hash);
        (void)network::tls::derive_secret(crypto::HashKind::Sha256, ConstByteView(master_secret), "res master", ConstByteView(hash), res_master);
        const uint8_t nonce = 'n';
        (void)network::tls::hkdf_expand_label(crypto::HashKind::Sha256, ConstByteView(res_master), "resumption", ConstByteView(&nonce, 1), ByteView(psk.data(), psk.size()));
        tickets->psk_by_ticket[ticket] = psk;
        ++tickets->issued;
      }
      std::vector<uint8_t> t = {0x00, 0x00, 0x1C, 0x20, 0x11, 0x22, 0x33, 0x44, 0x01, 'n', 0x00, 0x10};
      t.insert(t.end(), ticket.begin(), ticket.end());
      t.insert(t.end(), {0x00, 0x00});
      send_record(network::tls::kHandshake, handshake(4, t));
    }
  }
};

}  // namespace vpntest
