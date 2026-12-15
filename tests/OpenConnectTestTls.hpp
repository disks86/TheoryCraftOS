// Test-only TLS 1.2 and DTLS servers for the OpenConnect (Cisco AnyConnect / ocserv) client tests, written from the RFCs independently of the
// client in src/Network/Vpn/OpenConnect:
//   make_test_certificate() - a self-signed P-256 server certificate (RFC 5280) for a DNS name, and pem_of()
//   TlsServer               - TLS 1.2 (RFC 5246) over a byte stream: ECDHE (X25519) + ECDSA, AES-128-GCM (RFC 5288), extended master secret
//                             (RFC 7627), renegotiation_info (RFC 5746), the RFC 5705 exporter; with a TlsServerSessions, session resumption
//                             by session ID (RFC 5246 7.3) and session tickets (RFC 5077)
//   DtlsServer              - the AnyConnect data channel (RFC 6347): Cisco's "legacy" abbreviated handshake on a session the HTTPS channel
//                             agreed on (DTLS 1.2, or the pre-standard DTLS 0.9 / OpenSSL's DTLS1_BAD_VER), or ocserv's PSK-NEGOTIATE
//                             (DTLS 1.2 full handshake with plain PSK, RFC 4279)
// Test code: std containers, assert, no attempt at side-channel hardening beyond what the RFCs call for.
#pragma once
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include "Crypto/Aead.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Ecc.hpp"
#include "Crypto/Random.hpp"
#include "Crypto/X509.hpp"
#include "Network/Tls/TlsKeys.hpp"

namespace octest {

using Bytes = std::vector<uint8_t>;
using crypto::HashKind;

// ---- byte helpers ----------------------------------------------------------------------------------------------------------------------

inline ConstByteView cv(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
inline void put8(Bytes& b, uint64_t v) { b.push_back(static_cast<uint8_t>(v)); }
inline void put16(Bytes& b, uint64_t v) { put8(b, v >> 8); put8(b, v); }
inline void put24(Bytes& b, uint64_t v) { put8(b, v >> 16); put16(b, v); }
inline void put48(Bytes& b, uint64_t v) { put16(b, v >> 32); put16(b, v >> 16); put16(b, v); }
inline void put64(Bytes& b, uint64_t v) { put16(b, v >> 48); put48(b, v); }
inline void append(Bytes& b, const uint8_t* p, size_t n) { b.insert(b.end(), p, p + n); }
inline void append(Bytes& b, const Bytes& c) { b.insert(b.end(), c.begin(), c.end()); }
inline Bytes cat(Bytes a, const Bytes& b) { append(a, b); return a; }
inline Bytes str(const char* s) { return Bytes(s, s + strlen(s)); }

// A bounds-checked reader: any read past the end clears `ok` and returns zeros / empty.
struct Reader {
  const uint8_t* p;
  size_t n, pos = 0;
  bool ok = true;
  Reader(const uint8_t* data, size_t length) : p(data), n(length) {}
  explicit Reader(const Bytes& b) : p(b.data()), n(b.size()) {}
  size_t left() const { return ok ? n - pos : 0; }
  bool done() const { return ok && pos == n; }
  bool need(size_t k) {
    if (ok && k > n - pos) ok = false;
    return ok;
  }
  uint32_t u8() { return need(1) ? p[pos++] : 0; }
  uint32_t u16() { const uint32_t a = u8(); const uint32_t b = u8(); return a << 8 | b; }
  uint32_t u24() { const uint32_t a = u8(); const uint32_t b = u16(); return a << 16 | b; }
  uint64_t u48() { const uint64_t a = u16(); const uint64_t b = u16(); const uint64_t c = u16(); return a << 32 | b << 16 | c; }
  Bytes bytes(size_t k) {
    if (!need(k)) return {};
    Bytes r(p + pos, p + pos + k);
    pos += k;
    return r;
  }
  Reader sub(size_t k) {
    if (!need(k)) {
      Reader bad(nullptr, 0);
      bad.ok = false;
      return bad;
    }
    Reader r(p + pos, k);
    pos += k;
    return r;
  }
};

// ---- hashes and PRFs -------------------------------------------------------------------------------------------------------------------

inline Bytes digest(HashKind k, const Bytes& data) {
  Bytes out(crypto::hash_size(k));
  crypto::hash(k, cv(data), out.data());
  return out;
}
inline Bytes hmac(HashKind k, const Bytes& key, const Bytes& data) {
  Bytes out(crypto::hash_size(k));
  crypto::hmac(k, cv(key), cv(data), out.data());
  return out;
}
// P_hash (RFC 5246 5 / RFC 2246 5).
inline Bytes p_hash(HashKind k, const Bytes& secret, const Bytes& seed, size_t length) {
  Bytes out, a = hmac(k, secret, seed);
  while (out.size() < length) {
    const Bytes block = hmac(k, secret, cat(a, seed));
    out.insert(out.end(), block.begin(), block.begin() + std::min(block.size(), length - out.size()));
    a = hmac(k, secret, a);
  }
  return out;
}
// TLS 1.2 PRF with the suite's hash (the project's tested implementation).
inline Bytes prf12(HashKind k, const Bytes& secret, const char* label, const Bytes& seed, size_t length) {
  Bytes out(length);
  network::tls::tls12_prf(k, cv(secret), label, cv(seed), ConstByteView(), ByteView(out.data(), out.size()));
  return out;
}
// TLS 1.0 / 1.1 PRF (RFC 2246 5): P_MD5 over the first half of the secret XOR P_SHA1 over the second (the halves share a byte if odd).
inline Bytes prf10(const Bytes& secret, const char* label, const Bytes& seed, size_t length) {
  const size_t half = (secret.size() + 1) / 2;
  const Bytes s1(secret.begin(), secret.begin() + half), s2(secret.end() - half, secret.end()), ls = cat(str(label), seed);
  Bytes a = p_hash(HashKind::Md5, s1, ls, length);
  const Bytes b = p_hash(HashKind::Sha1, s2, ls, length);
  for (size_t i = 0; i < length; ++i) a[i] ^= b[i];
  return a;
}

// ---- DER and the test certificate ------------------------------------------------------------------------------------------------------

inline Bytes der(uint8_t tag, const Bytes& content) {
  const size_t n = content.size();
  assert(n < 65536);
  Bytes out{tag};
  if (n < 128) {
    put8(out, n);
  } else if (n < 256) {
    put8(out, 0x81);
    put8(out, n);
  } else {
    put8(out, 0x82);
    put16(out, n);
  }
  append(out, content);
  return out;
}
// A positive INTEGER from big-endian bytes (minimal: leading zeros dropped, one added when the top bit is set).
inline Bytes der_uint(const uint8_t* be, size_t n) {
  size_t skip = 0;
  while (skip + 1 < n && be[skip] == 0) ++skip;
  Bytes body;
  if (be[skip] & 0x80) put8(body, 0);
  append(body, be + skip, n - skip);
  return der(0x02, body);
}
// ECDSA-Sig-Value from r | s (32 bytes each).
inline Bytes der_ecdsa_signature(const uint8_t raw[64]) { return der(0x30, cat(der_uint(raw, 32), der_uint(raw + 32, 32))); }

// `ipv4` (four bytes, may be empty) is an address the certificate is for as well.
inline Bytes make_test_certificate(crypto::IRandom& random, const char* dns_name, uint8_t private_key_out[32], const Bytes& ipv4 = {}) {
  uint8_t point[65], serial[8];
  bool ok = crypto::ec_generate_private(crypto::EcCurve::P256, random, private_key_out) && crypto::ec_public_key(crypto::EcCurve::P256, private_key_out, point) &&
            random.fill(ByteView(serial, 8));
  assert(ok);
  serial[0] = static_cast<uint8_t>((serial[0] & 0x7F) | 0x40);   // positive, eight bytes
  const Bytes ecdsa_sha256 = der(0x30, der(0x06, Bytes{0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x02}));   // 1.2.840.10045.4.3.2
  const Bytes dns = str(dns_name);
  const Bytes name = der(0x30, der(0x31, der(0x30, cat(der(0x06, Bytes{0x55, 0x04, 0x03}), der(0x0C, dns)))));   // CN=dns_name
  // RFC 5280 4.1.2.5: UTCTime for dates through 2049
  const Bytes validity = der(0x30, cat(der(0x17, str("200101000000Z")), der(0x17, str("491231235959Z"))));
  const Bytes spki = der(0x30, cat(der(0x30, cat(der(0x06, Bytes{0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01}),             // id-ecPublicKey
                                                 der(0x06, Bytes{0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07}))),    // prime256v1
                                   der(0x03, cat(Bytes{0}, Bytes(point, point + 65)))));
  auto extension = [](const Bytes& oid, bool critical, const Bytes& value) {
    return der(0x30, cat(cat(der(0x06, oid), critical ? Bytes{0x01, 0x01, 0xFF} : Bytes{}), der(0x04, value)));
  };
  Bytes extensions = extension({0x55, 0x1D, 0x11}, false, der(0x30, cat(der(0x82, dns), ipv4.empty() ? Bytes{} : der(0x87, ipv4))));   // subjectAltName dNSName, iPAddress
  append(extensions, extension({0x55, 0x1D, 0x0F}, true, Bytes{0x03, 0x02, 0x07, 0x80}));               // keyUsage digitalSignature
  append(extensions, extension({0x55, 0x1D, 0x13}, false, Bytes{0x30, 0x00}));                          // basicConstraints CA:FALSE
  append(extensions, extension({0x55, 0x1D, 0x25}, false, der(0x30, der(0x06, Bytes{0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x03, 0x01}))));   // serverAuth
  Bytes tbs_body = Bytes{0xA0, 0x03, 0x02, 0x01, 0x02};   // v3
  append(tbs_body, der_uint(serial, 8));
  append(tbs_body, ecdsa_sha256);
  append(tbs_body, name);
  append(tbs_body, validity);
  append(tbs_body, name);
  append(tbs_body, spki);
  append(tbs_body, der(0xA3, der(0x30, extensions)));
  const Bytes tbs = der(0x30, tbs_body);
  uint8_t raw[64];
  ok = crypto::ecdsa_sign(crypto::EcCurve::P256, private_key_out, digest(HashKind::Sha256, tbs).data(), 32, random, raw);
  assert(ok);
  (void)ok;
  return der(0x30, cat(cat(tbs, ecdsa_sha256), der(0x03, cat(Bytes{0}, der_ecdsa_signature(raw)))));
}

inline std::string pem_of(const Bytes& der_bytes) {
  static const char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string b64;
  for (size_t i = 0; i < der_bytes.size(); i += 3) {
    const uint32_t n = std::min<size_t>(3, der_bytes.size() - i);
    uint32_t v = static_cast<uint32_t>(der_bytes[i]) << 16;
    if (n > 1) v |= static_cast<uint32_t>(der_bytes[i + 1]) << 8;
    if (n > 2) v |= der_bytes[i + 2];
    b64 += kAlphabet[v >> 18 & 63];
    b64 += kAlphabet[v >> 12 & 63];
    b64 += n > 1 ? kAlphabet[v >> 6 & 63] : '=';
    b64 += n > 2 ? kAlphabet[v & 63] : '=';
  }
  std::string out = "-----BEGIN CERTIFICATE-----\n";
  for (size_t i = 0; i < b64.size(); i += 64) out += b64.substr(i, 64) + "\n";
  return out + "-----END CERTIFICATE-----\n";
}

// ---- TLS 1.2 server ---------------------------------------------------------------------------------------------------------------------

constexpr uint8_t kAlertCloseNotify = 0, kAlertUnexpectedMessage = 10, kAlertBadRecordMac = 20, kAlertRecordOverflow = 22, kAlertHandshakeFailure = 40,
                  kAlertIllegalParameter = 47, kAlertDecodeError = 50, kAlertDecryptError = 51, kAlertProtocolVersion = 70, kAlertUnknownPskIdentity = 115;

// The sessions a TLS 1.2 server keeps across connections (RFC 5246 7.3) and the key its tickets are sealed with (RFC 5077 4: here AES-128-GCM
// over the session state, so a ticket changed on the way does not open). The test owns it and gives it to each TlsServer.
struct TlsServerSessions {
  struct Session {
    uint16_t suite = 0;
    bool ems = false;
    uint8_t master[48] = {};
  };
  std::map<Bytes, Session> by_id;
  uint8_t ticket_key[16] = {};
  uint64_t ticket_serial = 0;
  // counted over every connection
  int full_handshakes = 0, resumptions = 0, tickets_issued = 0, session_ids_issued = 0, tickets_refused = 0;

  explicit TlsServerSessions(crypto::IRandom& random) {
    const bool ok = random.fill(ByteView(ticket_key, 16));
    assert(ok);
    (void)ok;
  }
  // nonce (12) | AES-GCM(suite (2) | ems (1) | master (48)) | tag (16)
  Bytes seal(const Session& session) {
    crypto::AesGcm gcm;
    const bool ok = gcm.set_key(ConstByteView(ticket_key, 16));
    assert(ok);
    (void)ok;
    Bytes nonce;
    put32(nonce, 0x54494B54);
    put64(nonce, ++ticket_serial);
    Bytes plain;
    put16(plain, session.suite);
    put8(plain, session.ems);
    append(plain, session.master, 48);
    uint8_t tag[16];
    gcm.seal(nonce.data(), ConstByteView(), ByteView(plain.data(), plain.size()), tag);
    return cat(cat(nonce, plain), Bytes(tag, tag + 16));
  }
  bool open(const Bytes& ticket, Session* out) const {
    if (ticket.size() != 12 + 51 + 16) return false;
    crypto::AesGcm gcm;
    if (!gcm.set_key(ConstByteView(ticket_key, 16))) return false;
    Bytes plain(ticket.begin() + 12, ticket.end() - 16);
    if (!gcm.open(ticket.data(), ConstByteView(), ByteView(plain.data(), plain.size()), ticket.data() + ticket.size() - 16)) return false;
    out->suite = static_cast<uint16_t>(plain[0] << 8 | plain[1]);
    out->ems = plain[2] != 0;
    memcpy(out->master, plain.data() + 3, 48);
    return true;
  }

 private:
  static void put32(Bytes& b, uint64_t v) { put16(b, v >> 16); put16(b, v); }
};

// One connection, server side: TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256 with X25519 and ecdsa_secp256r1_sha256, nothing else.
class TlsServer {
 public:
  bool corrupt_finished = false;   // send a Finished whose verify_data is wrong (negative tests)
  // Session resumption (all off unless `sessions` is set; then the ServerHello of a full handshake carries a new session ID or none, never the
  // client's):
  TlsServerSessions* sessions = nullptr;   // the sessions kept across connections (owned by the test)
  bool offer_session_ids = false;          // give each full handshake a session ID and resume it when a client offers it
  bool issue_tickets = false;              // send a NewSessionTicket to a client that asks (session_ticket extension), and resume its tickets
  bool refuse_resumption = false;          // never resume: a full handshake whatever the client offers
  bool drop_ems_on_resumption = false;     // (negative test) resume without the extended_master_secret extension in the ServerHello
  uint16_t resumption_suite = 0;           // (negative test) not 0: the cipher suite a resumed ServerHello names
  uint16_t resumption_version = 0;         // (negative test) not 0: the version a resumed ServerHello names
  bool offer_ems = true;                   // false: never agree to the extended master secret
  bool truncate_new_session_ticket = false;   // (negative test) a NewSessionTicket cut short by a byte
  // What happened on this connection:
  bool resumed() const { return resumed_; }
  bool ticket_issued() const { return ticket_issued_; }
  bool ticket_offered() const { return ticket_offered_; }   // the client's session_ticket extension carried a ticket
  const Bytes& offered_session_id() const { return offered_session_id_; }
  const Bytes& session_id() const { return session_id_; }   // the one in our ServerHello
  bool request_certificate = false;   // send a CertificateRequest (ecdsa_sign, ecdsa_secp256r1_sha256); an empty answer is accepted
  Bytes client_certificate;           // the leaf the client sent, once its CertificateVerify has checked out with the certificate's key

  TlsServer(crypto::IRandom& random, Bytes certificate_der, const uint8_t private_key[32]) : random_(random), certificate_(std::move(certificate_der)) {
    memcpy(key_, private_key, 32);
  }

  Bytes client_finished;              // the verify_data of the client's Finished ("tls-unique" of a full handshake, RFC 5929 3)

  // Bytes read from TCP. False once the connection has failed (failure() says why; the fatal alert is in take_output()).
  bool receive(ConstByteView bytes) {
    if (state_ == St::Failed) return false;
    append(in_, bytes.data(), bytes.size());
    while (state_ != St::Failed && in_.size() >= 5) {
      const uint8_t type = in_[0];
      const uint32_t length = static_cast<uint32_t>(in_[3]) << 8 | in_[4];
      if (in_[1] != 3) return fail(kAlertDecodeError, "not a TLS record");
      if (length > 16384 + 2048) return fail(kAlertRecordOverflow, "record too long");
      if (in_.size() < 5 + length) break;
      Bytes payload(in_.begin() + 5, in_.begin() + 5 + length);
      in_.erase(in_.begin(), in_.begin() + 5 + length);
      if (!handle_record(type, std::move(payload))) return false;
    }
    return state_ != St::Failed;
  }
  Bytes take_output() { Bytes o; o.swap(out_); return o; }
  bool established() const { return state_ == St::Open; }
  const char* failure() const { return failure_; }
  bool send_application(ConstByteView data) {
    if (state_ != St::Open || closed_) return false;
    if (data.size()) send_record(23, data);
    return true;
  }
  Bytes take_application() { Bytes o; o.swap(application_); return o; }
  bool peer_closed() const { return peer_closed_; }
  void close() {
    if (closed_ || state_ == St::Failed) return;
    const uint8_t alert[2] = {1, kAlertCloseNotify};
    send_record(21, ConstByteView(alert, 2));
    closed_ = true;
  }
  bool extended_master_secret() const { return ems_; }
  // RFC 5705: PRF(master_secret, label, client_random + server_random [+ uint16 context length + context]).
  bool export_keying_material(const std::string& label, const uint8_t* context, size_t context_length, bool use_context, uint8_t* out, size_t length) const {
    if (state_ != St::Open || (use_context && context_length > 0xFFFF)) return false;
    Bytes seed(client_random_, client_random_ + 32);
    append(seed, server_random_, 32);
    if (use_context) {
      put16(seed, context_length);
      append(seed, context, context_length);
    }
    network::tls::tls12_prf(HashKind::Sha256, ConstByteView(master_, 48), label.c_str(), cv(seed), ConstByteView(), ByteView(out, length));
    return true;
  }
  const uint8_t* master_secret() const { return master_; }
  const uint8_t* client_random() const { return client_random_; }
  const uint8_t* server_random() const { return server_random_; }

 private:
  enum class St : uint8_t { ClientHello, ClientCertificate, ClientKeyExchange, CertificateVerify, ChangeCipherSpec, Finished, Open, Failed };

  bool fail(uint8_t alert, const char* why) {
    if (state_ != St::Failed) {
      const uint8_t a[2] = {2, alert};
      send_record(21, ConstByteView(a, 2));
      failure_ = why;
      state_ = St::Failed;
    }
    return false;
  }

  void send_record(uint8_t type, ConstByteView data) {
    size_t offset = 0;
    do {
      const size_t n = std::min<size_t>(16384, data.size() - offset);
      Bytes body(data.data() + offset, data.data() + offset + n);
      offset += n;
      put8(out_, type);
      put16(out_, 0x0303);
      if (!write_active_) {
        put16(out_, n);
        append(out_, body);
        continue;
      }
      uint8_t nonce[12], tag[16];
      memcpy(nonce, server_salt_, 4);
      Bytes explicit_nonce;
      put64(explicit_nonce, write_seq_);
      memcpy(nonce + 4, explicit_nonce.data(), 8);
      Bytes aad = explicit_nonce;
      put8(aad, type);
      put16(aad, 0x0303);
      put16(aad, n);
      write_gcm_.seal(nonce, cv(aad), ByteView(body.data(), body.size()), tag);
      ++write_seq_;
      put16(out_, 8 + n + 16);
      append(out_, explicit_nonce);
      append(out_, body);
      append(out_, tag, 16);
    } while (offset < data.size());
  }
  void send_handshake(uint8_t type, const Bytes& body) {
    Bytes message{type};
    put24(message, body.size());
    append(message, body);
    append(transcript_, message);
    send_record(22, cv(message));
  }

  bool handle_record(uint8_t type, Bytes payload) {
    if (read_active_) {
      if (payload.size() < 24) return fail(kAlertBadRecordMac, "record too short to authenticate");
      uint8_t nonce[12];
      memcpy(nonce, client_salt_, 4);
      memcpy(nonce + 4, payload.data(), 8);
      const size_t n = payload.size() - 24;
      Bytes aad;
      put64(aad, read_seq_);
      put8(aad, type);
      put16(aad, 0x0303);
      put16(aad, n);
      Bytes body(payload.begin() + 8, payload.end() - 16);
      if (!read_gcm_.open(nonce, cv(aad), ByteView(body.data(), body.size()), payload.data() + payload.size() - 16)) return fail(kAlertBadRecordMac, "record failed authentication");
      ++read_seq_;
      payload.swap(body);
    }
    switch (type) {
      case 22:
        if (state_ == St::Open) return fail(kAlertUnexpectedMessage, "handshake message after the handshake (renegotiation is not supported)");
        append(handshake_, payload);
        return process_handshake();
      case 20:
        if (state_ != St::ChangeCipherSpec || !handshake_.empty() || payload.size() != 1 || payload[0] != 1) return fail(kAlertUnexpectedMessage, "unexpected ChangeCipherSpec");
        read_active_ = true;
        read_seq_ = 0;
        state_ = St::Finished;
        return true;
      case 21:
        if (payload.size() != 2) return fail(kAlertDecodeError, "malformed alert");
        if (payload[1] == kAlertCloseNotify) {
          peer_closed_ = true;
          return true;
        }
        if (payload[0] == 1) return true;   // other warnings are ignored
        failure_ = "peer sent a fatal alert";
        state_ = St::Failed;
        return false;
      case 23:
        if (state_ != St::Open) return fail(kAlertUnexpectedMessage, "application data before the handshake finished");
        append(application_, payload);
        return true;
      default:
        return fail(kAlertUnexpectedMessage, "unknown record type");
    }
  }

  bool process_handshake() {
    while (handshake_.size() >= 4) {
      const uint32_t length = static_cast<uint32_t>(handshake_[1]) << 16 | static_cast<uint32_t>(handshake_[2]) << 8 | handshake_[3];
      if (length > 65536) return fail(kAlertDecodeError, "handshake message too long");
      if (handshake_.size() < 4 + length) break;
      const Bytes message(handshake_.begin(), handshake_.begin() + 4 + length);
      handshake_.erase(handshake_.begin(), handshake_.begin() + 4 + length);
      bool ok;
      if (message[0] == 1 && state_ == St::ClientHello) ok = on_client_hello(message);
      else if (message[0] == 11 && state_ == St::ClientCertificate) ok = on_client_certificate(message);
      else if (message[0] == 16 && state_ == St::ClientKeyExchange) ok = on_client_key_exchange(message);
      else if (message[0] == 15 && state_ == St::CertificateVerify) ok = on_certificate_verify(message);
      else if (message[0] == 20 && state_ == St::Finished) ok = on_finished(message);
      else ok = fail(kAlertUnexpectedMessage, "unexpected handshake message");
      if (!ok) return false;
    }
    return true;
  }

  bool on_client_hello(const Bytes& message) {
    Reader r(message.data() + 4, message.size() - 4);
    const uint32_t client_version = r.u16();
    const Bytes random = r.bytes(32);
    const Bytes session_id = r.bytes(r.u8());
    const uint32_t suites_length = r.u16();
    Reader suites = r.sub(suites_length);
    const Bytes compressions = r.bytes(r.u8());
    bool offered = false, groups_ok = false, signature_ok = true, ems = false, reneg = false, ticket_extension = false;
    Bytes client_ticket;
    while (suites.left() >= 2) {
      const uint32_t s = suites.u16();
      offered |= s == 0xC02B;
      reneg |= s == 0x00FF;
    }
    if (r.ok && r.left()) {
      Reader extensions = r.sub(r.u16());
      while (extensions.ok && extensions.left()) {
        const uint32_t type = extensions.u16();
        Reader e = extensions.sub(extensions.u16());
        if (type == 10) {
          Reader g = e.sub(e.u16());
          while (g.left() >= 2) groups_ok |= g.u16() == 29;
        } else if (type == 13) {
          signature_ok = false;
          Reader s = e.sub(e.u16());
          while (s.left() >= 2) signature_ok |= s.u16() == 0x0403;
        } else if (type == 23) {
          ems = true;
        } else if (type == 35) {   // RFC 5077 3.2
          ticket_extension = true;
          client_ticket = e.bytes(e.left());
        } else if (type == 0xFF01) {
          reneg = true;
          if (e.u8() != 0 || !e.done()) return fail(kAlertHandshakeFailure, "renegotiation_info is not empty");
        }
        if (!e.ok) return fail(kAlertDecodeError, "malformed ClientHello extension");
      }
      if (!extensions.ok) return fail(kAlertDecodeError, "malformed ClientHello extensions");
    }
    if (!r.done() || session_id.size() > 32 || suites_length % 2 || compressions.empty()) return fail(kAlertDecodeError, "malformed ClientHello");
    if (client_version < 0x0303) return fail(kAlertProtocolVersion, "client does not offer TLS 1.2");
    if (std::find(compressions.begin(), compressions.end(), 0) == compressions.end()) return fail(kAlertHandshakeFailure, "no null compression");
    if (!offered) return fail(kAlertHandshakeFailure, "client does not offer TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256");
    if (!groups_ok) return fail(kAlertHandshakeFailure, "client does not offer X25519");
    if (!signature_ok) return fail(kAlertHandshakeFailure, "client does not accept ecdsa_secp256r1_sha256");
    ems = ems && offer_ems;
    ems_ = ems;
    memcpy(client_random_, random.data(), 32);
    append(transcript_, message);
    if (!random_.fill(ByteView(server_random_, 32)) || !random_.fill(ByteView(ephemeral_, 32))) return fail(80, "no random numbers");
    offered_session_id_ = session_id;
    ticket_offered_ = !client_ticket.empty();
    send_ticket_ = sessions && issue_tickets && ticket_extension;
    if (sessions && !refuse_resumption) {
      // a session to resume: the ticket's (RFC 5077 3.4) or the one with that ID (RFC 5246 7.4.1.2)
      TlsServerSessions::Session session;
      bool found = false;
      if (issue_tickets && !client_ticket.empty()) {
        found = sessions->open(client_ticket, &session);
        if (!found) ++sessions->tickets_refused;
      }
      if (!found && offer_session_ids && !session_id.empty()) {
        const auto it = sessions->by_id.find(session_id);
        if (it != sessions->by_id.end()) session = it->second, found = true;
      }
      if (found && session.suite == 0xC02B) {
        // RFC 7627 5.3: a session with an extended master secret is not resumed without the extension; one without it is not resumed by a
        // client that has it (a full handshake instead)
        if (session.ems && !ems) return fail(kAlertHandshakeFailure, "the session has an extended master secret, the ClientHello does not");
        if (session.ems == ems) return resume(session, session_id, reneg);
      }
    }
    uint8_t public_key[32];
    crypto::x25519_public_key(ephemeral_, public_key);
    if (sessions) {
      ++sessions->full_handshakes;
      session_id_.clear();
      if (offer_session_ids) {
        session_id_.resize(32);
        if (!random_.fill(ByteView(session_id_.data(), 32))) return fail(80, "no random numbers");
      }
    } else {
      session_id_ = session_id;   // (the client's: what this server has always done)
    }

    Bytes hello;
    put16(hello, 0x0303);
    append(hello, server_random_, 32);
    put8(hello, session_id_.size());
    append(hello, session_id_);
    put16(hello, 0xC02B);
    put8(hello, 0);
    Bytes extensions;
    if (reneg) append(extensions, Bytes{0xFF, 0x01, 0x00, 0x01, 0x00});
    if (ems) append(extensions, Bytes{0x00, 0x17, 0x00, 0x00});
    if (send_ticket_) append(extensions, Bytes{0x00, 0x23, 0x00, 0x00});
    append(extensions, Bytes{0x00, 0x0B, 0x00, 0x02, 0x01, 0x00});
    put16(hello, extensions.size());
    append(hello, extensions);
    send_handshake(2, hello);

    Bytes certificate;
    put24(certificate, certificate_.size() + 3);
    put24(certificate, certificate_.size());
    append(certificate, certificate_);
    send_handshake(11, certificate);

    Bytes params{3, 0x00, 0x1D, 32};   // named_curve x25519
    append(params, public_key, 32);
    Bytes signed_data(client_random_, client_random_ + 32);
    append(signed_data, server_random_, 32);
    append(signed_data, params);
    uint8_t raw[64];
    if (!crypto::ecdsa_sign(crypto::EcCurve::P256, key_, digest(HashKind::Sha256, signed_data).data(), 32, random_, raw)) return fail(80, "signing failed");
    const Bytes signature = der_ecdsa_signature(raw);
    Bytes key_exchange = params;
    put16(key_exchange, 0x0403);
    put16(key_exchange, signature.size());
    append(key_exchange, signature);
    send_handshake(12, key_exchange);
    if (request_certificate) send_handshake(13, Bytes{1, 64, 0x00, 0x02, 0x04, 0x03, 0x00, 0x00});   // ecdsa_sign; ecdsa_secp256r1_sha256; any CA
    send_handshake(14, Bytes{});
    state_ = request_certificate ? St::ClientCertificate : St::ClientKeyExchange;
    return true;
  }

  // RFC 5246 7.4.6: the chain, leaf first; it may be empty
  bool on_client_certificate(const Bytes& message) {
    Reader r(message.data() + 4, message.size() - 4);
    Reader list = r.sub(r.u24());
    Bytes leaf;
    if (list.left()) leaf = list.bytes(list.u24());
    while (list.ok && list.left()) (void)list.bytes(list.u24());
    if (!r.done() || !list.ok) return fail(kAlertDecodeError, "malformed Certificate");
    if (!leaf.empty()) {
      crypto::Certificate parsed;
      if (crypto::parse_certificate(cv(leaf), &parsed) != crypto::CertStatus::Ok || parsed.ec_point.size() != 65)
        return fail(kAlertHandshakeFailure, "the client certificate is not a P-256 certificate");
      pending_certificate_ = leaf;
    }
    append(transcript_, message);
    state_ = St::ClientKeyExchange;
    return true;
  }

  // RFC 5246 7.4.8: a signature over every handshake message so far
  bool on_certificate_verify(const Bytes& message) {
    Reader r(message.data() + 4, message.size() - 4);
    const uint32_t scheme = r.u16();
    const Bytes signature = r.bytes(r.u16());
    if (!r.done()) return fail(kAlertDecodeError, "malformed CertificateVerify");
    if (scheme != 0x0403) return fail(kAlertIllegalParameter, "CertificateVerify with a scheme that was not asked for");
    crypto::Certificate parsed;
    ConstByteView sr, ss;
    const Bytes hash = digest(HashKind::Sha256, transcript_);
    if (crypto::parse_certificate(cv(pending_certificate_), &parsed) != crypto::CertStatus::Ok || !crypto::parse_ecdsa_signature(cv(signature), &sr, &ss) ||
        !crypto::ecdsa_verify(crypto::EcCurve::P256, parsed.ec_point, hash.data(), 32, sr, ss))
      return fail(kAlertDecryptError, "CertificateVerify does not verify");
    client_certificate = pending_certificate_;
    append(transcript_, message);
    state_ = St::ChangeCipherSpec;
    return true;
  }

  bool on_client_key_exchange(const Bytes& message) {
    Reader r(message.data() + 4, message.size() - 4);
    const uint32_t n = r.u8();
    const Bytes peer = r.bytes(n);
    if (!r.done() || n != 32) return fail(kAlertDecodeError, "malformed ClientKeyExchange");
    uint8_t shared[32];
    if (!crypto::x25519_shared_secret(ephemeral_, peer.data(), shared)) return fail(kAlertIllegalParameter, "bad X25519 key share");
    append(transcript_, message);
    const Bytes premaster(shared, shared + 32);
    const Bytes randoms = cat(Bytes(client_random_, client_random_ + 32), Bytes(server_random_, server_random_ + 32));
    const Bytes master = ems_ ? prf12(HashKind::Sha256, premaster, "extended master secret", digest(HashKind::Sha256, transcript_), 48)
                              : prf12(HashKind::Sha256, premaster, "master secret", randoms, 48);
    memcpy(master_, master.data(), 48);
    if (!derive_keys()) return fail(80, "key setup failed");
    state_ = pending_certificate_.empty() ? St::ChangeCipherSpec : St::CertificateVerify;
    return true;
  }

  bool derive_keys() {
    const Bytes block = prf12(HashKind::Sha256, Bytes(master_, master_ + 48), "key expansion", cat(Bytes(server_random_, server_random_ + 32), Bytes(client_random_, client_random_ + 32)), 40);
    if (!read_gcm_.set_key(ConstByteView(block.data(), 16)) || !write_gcm_.set_key(ConstByteView(block.data() + 16, 16))) return false;
    memcpy(client_salt_, block.data() + 32, 4);
    memcpy(server_salt_, block.data() + 36, 4);
    return true;
  }

  // RFC 5077 3.3: lifetime_hint (uint32), ticket<0..2^16-1>
  void send_new_session_ticket() {
    TlsServerSessions::Session session;
    session.suite = 0xC02B;
    session.ems = ems_;
    memcpy(session.master, master_, 48);
    const Bytes ticket = sessions->seal(session);
    Bytes body;
    put16(body, 0);
    put16(body, 3600);
    put16(body, ticket.size());
    append(body, ticket);
    if (truncate_new_session_ticket) body.pop_back();
    send_handshake(4, body);
    ticket_issued_ = true;
    ++sessions->tickets_issued;
  }

  // The abbreviated handshake (RFC 5246 7.3): ServerHello echoing the client's session ID, [NewSessionTicket], ChangeCipherSpec, Finished; the
  // client answers with its ChangeCipherSpec and Finished.
  bool resume(const TlsServerSessions::Session& session, const Bytes& client_session_id, bool reneg) {
    memcpy(master_, session.master, 48);
    ems_ = session.ems;
    resumed_ = true;
    ++sessions->resumptions;
    session_id_ = client_session_id;
    Bytes hello;
    put16(hello, resumption_version ? resumption_version : 0x0303);
    append(hello, server_random_, 32);
    put8(hello, session_id_.size());
    append(hello, session_id_);
    put16(hello, resumption_suite ? resumption_suite : session.suite);
    put8(hello, 0);
    Bytes extensions;
    if (reneg) append(extensions, Bytes{0xFF, 0x01, 0x00, 0x01, 0x00});
    if (ems_ && !drop_ems_on_resumption) append(extensions, Bytes{0x00, 0x17, 0x00, 0x00});
    if (send_ticket_) append(extensions, Bytes{0x00, 0x23, 0x00, 0x00});   // (a renewed ticket)
    append(extensions, Bytes{0x00, 0x0B, 0x00, 0x02, 0x01, 0x00});
    put16(hello, extensions.size());
    append(hello, extensions);
    send_handshake(2, hello);
    if (!derive_keys()) return fail(80, "key setup failed");
    if (send_ticket_) send_new_session_ticket();
    const uint8_t ccs = 1;
    send_record(20, ConstByteView(&ccs, 1));
    write_active_ = true;
    write_seq_ = 0;
    Bytes verify = prf12(HashKind::Sha256, Bytes(master_, master_ + 48), "server finished", digest(HashKind::Sha256, transcript_), 12);
    if (corrupt_finished) verify[0] ^= 0x01;
    send_handshake(20, verify);
    state_ = St::ChangeCipherSpec;
    return true;
  }

  bool on_finished(const Bytes& message) {
    const Bytes master(master_, master_ + 48);
    const Bytes expected = prf12(HashKind::Sha256, master, "client finished", digest(HashKind::Sha256, transcript_), 12);
    if (message.size() != 16 || !crypto::equal_constant_time(message.data() + 4, expected.data(), 12)) return fail(kAlertDecryptError, "client Finished does not verify");
    client_finished.assign(message.begin() + 4, message.end());
    append(transcript_, message);
    if (resumed_) {   // (our Finished came first)
      state_ = St::Open;
      return true;
    }
    if (sessions && offer_session_ids && !session_id_.empty()) {
      TlsServerSessions::Session& kept = sessions->by_id[session_id_];
      kept.suite = 0xC02B;
      kept.ems = ems_;
      memcpy(kept.master, master_, 48);
      ++sessions->session_ids_issued;
    }
    if (send_ticket_) send_new_session_ticket();
    const uint8_t ccs = 1;
    send_record(20, ConstByteView(&ccs, 1));
    write_active_ = true;
    write_seq_ = 0;
    Bytes verify = prf12(HashKind::Sha256, master, "server finished", digest(HashKind::Sha256, transcript_), 12);
    if (corrupt_finished) verify[0] ^= 0x01;
    send_handshake(20, verify);
    state_ = St::Open;
    return true;
  }

  crypto::IRandom& random_;
  Bytes certificate_, pending_certificate_;
  uint8_t key_[32];
  St state_ = St::ClientHello;
  const char* failure_ = nullptr;
  Bytes in_, out_, handshake_, transcript_, application_;
  uint8_t client_random_[32] = {}, server_random_[32] = {}, ephemeral_[32] = {}, master_[48] = {};
  uint8_t client_salt_[4] = {}, server_salt_[4] = {};
  crypto::AesGcm read_gcm_, write_gcm_;
  bool read_active_ = false, write_active_ = false, ems_ = false, peer_closed_ = false, closed_ = false;
  uint64_t read_seq_ = 0, write_seq_ = 0;
  bool resumed_ = false, ticket_issued_ = false, ticket_offered_ = false, send_ticket_ = false;
  Bytes offered_session_id_, session_id_;
};

// ---- DTLS server ------------------------------------------------------------------------------------------------------------------------

struct DtlsSuite {
  uint16_t id;
  bool gcm;
  uint32_t key;      // encryption key bytes
  HashKind mac;      // CBC: the record HMAC
  uint32_t mac_length;
  HashKind prf;      // DTLS 1.2: the PRF and Finished hash
};
inline const DtlsSuite* dtls_suite(uint32_t id) {
  static const DtlsSuite kSuites[] = {
      {0x002F, false, 16, HashKind::Sha1, 20, HashKind::Sha256},   {0x0035, false, 32, HashKind::Sha1, 20, HashKind::Sha256},
      {0x003C, false, 16, HashKind::Sha256, 32, HashKind::Sha256}, {0x003D, false, 32, HashKind::Sha256, 32, HashKind::Sha256},
      {0x009C, true, 16, HashKind::Sha256, 0, HashKind::Sha256},   {0x009D, true, 32, HashKind::Sha256, 0, HashKind::Sha384},
      {0x00A8, true, 16, HashKind::Sha256, 0, HashKind::Sha256},   {0x00A9, true, 32, HashKind::Sha256, 0, HashKind::Sha384},
      {0xC02B, true, 16, HashKind::Sha256, 0, HashKind::Sha256},
  };
  for (const DtlsSuite& s : kSuites)
    if (s.id == id) return &s;
  return nullptr;
}

// The 12-byte DTLS handshake header of an unfragmented message.
inline Bytes dtls_handshake_header(uint8_t type, size_t length, uint16_t message_seq) {
  Bytes h{type};
  put24(h, length);
  put16(h, message_seq);
  put24(h, 0);
  put24(h, length);
  return h;
}

// Record protection in one direction. CBC (RFC 4346 / 5246 6.2.3.2 with the DTLS sequence epoch|seq) or AES-GCM (RFC 5288 with the
// explicit nonce = epoch|seq).
struct DtlsCipher {
  const DtlsSuite* suite = nullptr;
  crypto::Aes aes;
  crypto::AesGcm gcm;
  Bytes mac_key;
  uint8_t salt[4] = {};

  void set(const DtlsSuite* s, const uint8_t* mac, const uint8_t* key, const uint8_t* iv) {
    suite = s;
    const bool ok = s->gcm ? gcm.set_key(ConstByteView(key, s->key)) : aes.set_key(ConstByteView(key, s->key));
    assert(ok);
    (void)ok;
    mac_key.assign(mac, mac + (s->gcm ? 0 : s->mac_length));
    if (s->gcm) memcpy(salt, iv, 4);
  }
  static Bytes pseudo_header(uint8_t type, uint16_t epoch, uint64_t seq, uint16_t version, size_t length) {
    Bytes h;
    put16(h, epoch);
    put48(h, seq);
    put8(h, type);
    put16(h, version);
    put16(h, length);
    return h;
  }
  Bytes seal(uint8_t type, uint16_t epoch, uint64_t seq, uint16_t version, ConstByteView plain, crypto::IRandom& random) const {
    if (suite->gcm) {
      uint8_t nonce[12], tag[16];
      memcpy(nonce, salt, 4);
      Bytes out;
      put16(out, epoch);
      put48(out, seq);
      memcpy(nonce + 4, out.data(), 8);
      Bytes data(plain.data(), plain.data() + plain.size());
      gcm.seal(nonce, cv(pseudo_header(type, epoch, seq, version, plain.size())), ByteView(data.data(), data.size()), tag);
      append(out, data);
      append(out, tag, 16);
      return out;
    }
    Bytes data(plain.data(), plain.data() + plain.size());
    append(data, hmac(suite->mac, mac_key, cat(pseudo_header(type, epoch, seq, version, plain.size()), data)));
    const size_t pad = 15 - data.size() % 16;
    data.insert(data.end(), pad + 1, static_cast<uint8_t>(pad));
    Bytes iv(16);
    const bool ok = random.fill(ByteView(iv.data(), 16));
    assert(ok);
    (void)ok;
    aes.cbc(iv.data(), ByteView(data.data(), data.size()), false);
    return cat(iv, data);
  }
  // False if the record does not authenticate (or is malformed).
  bool open(uint8_t type, uint16_t epoch, uint64_t seq, uint16_t version, const Bytes& payload, Bytes* plain) const {
    if (suite->gcm) {
      if (payload.size() < 24) return false;
      uint8_t nonce[12];
      memcpy(nonce, salt, 4);
      memcpy(nonce + 4, payload.data(), 8);
      Bytes data(payload.begin() + 8, payload.end() - 16);
      if (!gcm.open(nonce, cv(pseudo_header(type, epoch, seq, version, data.size())), ByteView(data.data(), data.size()), payload.data() + payload.size() - 16)) return false;
      plain->swap(data);
      return true;
    }
    const size_t mac = suite->mac_length;
    if (payload.size() < 32 || payload.size() % 16) return false;
    Bytes data(payload.begin() + 16, payload.end());
    aes.cbc(payload.data(), ByteView(data.data(), data.size()), true);
    const size_t n = data.size();
    const uint32_t pad = data[n - 1];
    // padding check without data-dependent branches: every byte of the claimed padding must equal its length
    uint32_t bad = static_cast<uint32_t>(pad + 1 + mac > n);
    for (size_t i = 0; i < 256 && i < n; ++i) bad |= static_cast<uint32_t>(i <= pad) & static_cast<uint32_t>(data[n - 1 - i] != pad);
    const size_t length = bad ? n - mac - (n > mac ? 1 : 0) : n - pad - 1 - mac;   // (on bad padding, still compute a MAC)
    const Bytes content(data.begin(), data.begin() + length);
    const Bytes expected = hmac(suite->mac, mac_key, cat(pseudo_header(type, epoch, seq, version, length), content));
    const bool mac_ok = crypto::equal_constant_time(expected.data(), data.data() + length, static_cast<uint32_t>(mac));
    if (bad | !mac_ok) return false;
    *plain = content;
    return true;
  }
};

class DtlsServer {
 public:
  bool send_hello_verify = false;   // answer the first ClientHello with a HelloVerifyRequest (cookie exchange, RFC 6347 4.2.1)
  uint64_t replays_dropped = 0, bad_records = 0;

  explicit DtlsServer(crypto::IRandom& random) : random_(random) {}

  // Cisco "legacy" DTLS: an abbreviated handshake resuming the session the HTTPS channel set up. version 0xFEFD (DTLS 1.2) or 0x0100 (DTLS 0.9).
  void configure_resume(uint16_t version, uint16_t suite, const uint8_t session_id[32], const uint8_t master_secret[48]) {
    mode_ = Mode::Resume;
    version_ = version;
    suite_ = dtls_suite(suite);
    session_id_.assign(session_id, session_id + 32);
    memcpy(master_, master_secret, 48);
    const bool ok = suite_ && suite != 0x00A8 && suite != 0x00A9 && (version == 0xFEFD || (version == 0x0100 && (suite == 0x002F || suite == 0x0035)));
    if (!ok) {
      failure_ = "unsupported version or cipher suite for resumption";
      state_ = St::Failed;
    }
  }
  // A full DTLS 1.2 handshake with a certificate (as FortiGates do): TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256 over X25519, the
  // ServerKeyExchange signed with the P-256 key of `certificate_der`.
  void configure_certificate(const Bytes& certificate_der, const uint8_t private_key[32]) {
    mode_ = Mode::Certificate;
    version_ = 0xFEFD;
    certificate_ = certificate_der;
    memcpy(key_, private_key, 32);
  }
  // ocserv PSK-NEGOTIATE: DTLS 1.2, plain PSK, identity "psk".
  void configure_psk(const uint8_t psk[32], const Bytes& expected_session_id) {
    mode_ = Mode::Psk;
    version_ = 0xFEFD;
    memcpy(psk_, psk, 32);
    expected_session_id_ = expected_session_id;
  }

  void receive(ConstByteView datagram, uint64_t now_ms) {
    now_ = now_ms;
    if (mode_ == Mode::None || state_ == St::Failed) return;
    Reader r(datagram.data(), datagram.size());
    while (state_ != St::Failed && r.left() >= 13) {
      const uint8_t type = static_cast<uint8_t>(r.u8());
      const uint16_t version = static_cast<uint16_t>(r.u16());
      const uint16_t epoch = static_cast<uint16_t>(r.u16());
      const uint64_t seq = r.u48();
      const Bytes payload = r.bytes(r.u16());
      if (!r.ok) return;   // a truncated record: the rest of the datagram is dropped
      handle_record(type, version, epoch, seq, payload);
    }
  }
  std::vector<Bytes> take_datagrams() { std::vector<Bytes> o; o.swap(out_); return o; }
  bool established() const { return state_ == St::Established; }
  const char* failure() const { return failure_; }
  bool peer_closed() const { return peer_closed_; }
  bool send_application(ConstByteView data) {
    if (state_ != St::Established || data.size() > 16384) return false;
    out_.push_back(encode_record(23, 1, version_, Bytes(data.data(), data.data() + data.size())));
    return true;
  }
  std::vector<Bytes> take_application() { std::vector<Bytes> o; o.swap(application_); return o; }
  void close() {
    if (state_ != St::Established) return;
    out_.push_back(encode_record(21, 1, version_, Bytes{1, kAlertCloseNotify}));
  }
  // Retransmits the last flight when the client's next one is overdue (1 s, doubling up to 60 s).
  void tick(uint64_t now_ms) {
    now_ = now_ms;
    if (!armed_ || state_ == St::Established || state_ == St::Failed || now_ms < next_retransmit_) return;
    transmit_flight();
    timeout_ = std::min<uint64_t>(timeout_ * 2, 60000);
    next_retransmit_ = now_ms + timeout_;
  }
  uint16_t suite() const { return suite_ ? suite_->id : 0; }
  uint16_t version() const { return version_; }
  const Bytes& session_id() const { return session_id_; }   // PSK mode: the one the ServerHello carried
  const uint8_t* master_secret() const { return master_; }
  bool extended_master_secret() const { return ems_; }
  uint64_t retransmissions() const { return retransmissions_; }

 private:
  enum class Mode : uint8_t { None, Resume, Psk, Certificate };
  enum class St : uint8_t { Hello, ClientKeyExchange, ChangeCipherSpec, Finished, Established, Failed };
  struct FlightRecord {
    uint8_t type;
    uint16_t epoch, version;
    Bytes payload;
  };
  struct Partial {
    bool started = false;
    uint8_t type = 0;
    uint16_t epoch = 0;
    uint32_t length = 0, received = 0;
    Bytes body;
    std::vector<bool> have;
  };

  void fail(uint8_t alert, const char* why) {
    if (state_ == St::Failed) return;
    out_.push_back(encode_record(21, write_epoch_, version_, Bytes{2, alert}));
    failure_ = why;
    state_ = St::Failed;
  }

  Bytes encode_record(uint8_t type, uint16_t epoch, uint16_t version, const Bytes& payload) {
    const uint64_t seq = write_seq_[epoch]++;
    const Bytes body = epoch ? write_.seal(type, epoch, seq, version, cv(payload), random_) : payload;
    Bytes record{type};
    put16(record, version);
    put16(record, epoch);
    put48(record, seq);
    put16(record, body.size());
    append(record, body);
    return record;
  }
  void transmit_flight() {
    Bytes datagram;
    for (const FlightRecord& f : flight_) append(datagram, encode_record(f.type, f.epoch, f.version, f.payload));
    out_.push_back(datagram);
    ++retransmissions_;
  }
  void send_new_flight(bool arm) {
    transmit_flight();
    --retransmissions_;
    armed_ = arm;
    timeout_ = 1000;
    next_retransmit_ = now_ + timeout_;
  }
  void add_transcript(const Bytes& full) {
    // DTLS 0.9 (OpenSSL DTLS1_BAD_VER, GnuTLS DTLS0_9) hashes the handshake message bodies without their DTLS headers; DTLS 1.0+ hashes
    // the messages with the 12-byte header as if they were sent unfragmented (RFC 6347 4.2.6).
    if (version_ == 0x0100) transcript_.insert(transcript_.end(), full.begin() + 12, full.end());
    else append(transcript_, full);
  }
  void send_handshake(uint8_t type, const Bytes& body, uint16_t epoch) {
    const Bytes full = cat(dtls_handshake_header(type, body.size(), next_tx_++), body);
    add_transcript(full);
    flight_.push_back(FlightRecord{22, epoch, version_, full});
  }
  void add_change_cipher_spec() {
    Bytes body{1};
    if (version_ == 0x0100) put16(body, next_tx_++);   // DTLS 0.9: the CCS carries (and uses up) a handshake message_seq
    flight_.push_back(FlightRecord{20, 0, version_, body});
  }
  Bytes prf(const Bytes& secret, const char* label, const Bytes& seed, size_t length) const {
    return version_ == 0x0100 ? prf10(secret, label, seed, length) : prf12(suite_->prf, secret, label, seed, length);
  }
  Bytes finished_mac(const char* label) const {
    const Bytes master(master_, master_ + 48);
    if (version_ == 0x0100) return prf10(master, label, cat(digest(HashKind::Md5, transcript_), digest(HashKind::Sha1, transcript_)), 12);
    return prf12(suite_->prf, master, label, digest(suite_->prf, transcript_), 12);
  }
  void derive_keys() {
    const DtlsSuite& s = *suite_;
    const size_t mac = s.gcm ? 0 : s.mac_length, iv = s.gcm ? 4 : 0;
    const Bytes block = prf(Bytes(master_, master_ + 48), "key expansion", cat(server_random_, client_random_), 2 * (mac + s.key + iv));
    const uint8_t* p = block.data();
    read_.set(&s, p, p + 2 * mac, p + 2 * mac + 2 * s.key);
    write_.set(&s, p + mac, p + 2 * mac + s.key, p + 2 * mac + 2 * s.key + iv);
  }

  // RFC 6347 4.1.2.6
  bool replayed(uint64_t seq) const {
    if (!window_any_ || seq > window_top_) return false;
    const uint64_t d = window_top_ - seq;
    return d >= 64 || ((window_bits_ >> d) & 1);
  }
  void mark_received(uint64_t seq) {
    if (!window_any_) {
      window_any_ = true;
      window_top_ = seq;
      window_bits_ = 1;
    } else if (seq > window_top_) {
      const uint64_t d = seq - window_top_;
      window_bits_ = (d >= 64 ? 0 : window_bits_ << d) | 1;
      window_top_ = seq;
    } else {
      window_bits_ |= 1ull << (window_top_ - seq);
    }
  }

  void handle_record(uint8_t type, uint16_t version, uint16_t epoch, uint64_t seq, const Bytes& payload) {
    if (epoch == 0) {
      const bool version_ok = version_ == 0x0100 ? version == 0x0100 : version == 0xFEFD || version == 0xFEFF;
      if (!version_ok) return;
      if (type == 22) handle_handshake(payload, 0);
      else if (type == 20) handle_change_cipher_spec(payload);
      else if (type == 21 && state_ != St::Established) handle_alert(payload);
      return;   // (application data is never sent in epoch 0)
    }
    if (epoch != 1 || !receiving_epoch1_) return;
    if (version != version_) {
      ++bad_records;
      return;
    }
    if (replayed(seq)) {
      ++replays_dropped;
      return;
    }
    Bytes plain;
    if (!read_.open(type, epoch, seq, version, payload, &plain)) {
      ++bad_records;
      return;
    }
    mark_received(seq);
    if (type == 22) handle_handshake(plain, 1);
    else if (type == 23 && state_ == St::Established) application_.push_back(std::move(plain));
    else if (type == 21) handle_alert(plain);
  }

  void handle_alert(const Bytes& payload) {
    if (payload.size() != 2) return;
    if (payload[1] == kAlertCloseNotify) {
      peer_closed_ = true;
    } else if (payload[0] == 2) {
      failure_ = "peer sent a fatal alert";
      state_ = St::Failed;
    }
  }

  void handle_change_cipher_spec(const Bytes& payload) {
    if (state_ != St::ChangeCipherSpec) return;   // early, or a retransmission of one already handled
    if (version_ == 0x0100) {
      if (payload.size() != 3 || payload[0] != 1) return fail(kAlertUnexpectedMessage, "malformed ChangeCipherSpec");
      const uint32_t seq = static_cast<uint32_t>(payload[1]) << 8 | payload[2];
      if (seq != next_rx_) return fail(kAlertUnexpectedMessage, "ChangeCipherSpec message_seq out of order");
      ++next_rx_;
    } else if (payload.size() != 1 || payload[0] != 1) {
      return fail(kAlertUnexpectedMessage, "malformed ChangeCipherSpec");
    }
    armed_ = false;
    receiving_epoch1_ = true;
    window_any_ = false;
    state_ = St::Finished;
    deliver_ready();
  }

  void handle_handshake(const Bytes& payload, uint16_t epoch) {
    Reader r(payload);
    while (state_ != St::Failed && r.left() >= 12) {
      const uint8_t type = static_cast<uint8_t>(r.u8());
      const uint32_t length = r.u24();
      const uint16_t seq = static_cast<uint16_t>(r.u16());
      const uint32_t offset = r.u24(), fragment_length = r.u24();
      const Bytes fragment = r.bytes(fragment_length);
      if (!r.ok || length > 65536 || offset > length || fragment_length > length - offset) return;
      if (seq < next_rx_) {   // a retransmission: the client lost our flight
        if (seq == last_trigger_ && offset == 0 && !flight_.empty()) transmit_flight();
        continue;
      }
      if (seq > next_rx_ + 4) continue;
      Partial& p = pending_[seq];
      if (!p.started) {
        p.started = true;
        p.type = type;
        p.length = length;
        p.body.assign(length, 0);
        p.have.assign(length, false);
      }
      if (p.type != type || p.length != length) continue;
      for (uint32_t i = 0; i < fragment_length; ++i) {
        if (p.have[offset + i]) continue;
        p.have[offset + i] = true;
        p.body[offset + i] = fragment[i];
        ++p.received;
      }
      p.epoch = epoch;
      deliver_ready();
    }
  }
  void deliver_ready() {
    while (state_ != St::Failed) {
      const auto it = pending_.find(next_rx_);
      if (it == pending_.end() || it->second.received != it->second.length) return;
      const Partial p = std::move(it->second);
      pending_.erase(it);
      const uint16_t seq = next_rx_++;
      handle_message(p.type, seq, p.body, p.epoch);
    }
  }

  void handle_message(uint8_t type, uint16_t seq, const Bytes& body, uint16_t epoch) {
    armed_ = false;   // the client's next flight is arriving
    const Bytes full = cat(dtls_handshake_header(type, body.size(), seq), body);
    if (type == 1 && state_ == St::Hello && epoch == 0) return on_client_hello(seq, full, body);
    if (type == 16 && state_ == St::ClientKeyExchange && epoch == 0) return on_client_key_exchange(full, body);
    if (type == 20 && state_ == St::Finished && epoch == 1) return on_finished(seq, full, body);
    fail(kAlertUnexpectedMessage, "unexpected handshake message");
  }

  void on_client_hello(uint16_t seq, const Bytes& full, const Bytes& body) {
    Reader r(body);
    const uint32_t client_version = r.u16();
    const Bytes random = r.bytes(32);
    const Bytes session_id = r.bytes(r.u8());
    const Bytes cookie = r.bytes(r.u8());
    const uint32_t suites_length = r.u16();
    Reader suites = r.sub(suites_length);
    const Bytes compressions = r.bytes(r.u8());
    bool ems = false, reneg = false;
    if (r.ok && r.left()) {
      Reader extensions = r.sub(r.u16());
      while (extensions.ok && extensions.left()) {
        const uint32_t t = extensions.u16();
        Reader e = extensions.sub(extensions.u16());
        ems |= t == 0x0017;
        reneg |= t == 0xFF01;
        (void)e;
      }
      if (!extensions.ok) return fail(kAlertDecodeError, "malformed ClientHello extensions");
    }
    if (!r.done() || session_id.size() > 32 || suites_length == 0 || suites_length % 2 || compressions.empty()) return fail(kAlertDecodeError, "malformed ClientHello");
    const bool version_ok = version_ == 0x0100 ? client_version == 0x0100 : client_version <= 0xFEFD && client_version >= 0xFE00;
    if (!version_ok) return fail(kAlertProtocolVersion, "ClientHello version not supported");
    if (std::find(compressions.begin(), compressions.end(), 0) == compressions.end()) return fail(kAlertHandshakeFailure, "no null compression");
    const DtlsSuite* chosen = nullptr;
    bool offered = false;
    while (suites.left() >= 2) {
      const uint32_t s = suites.u16();
      reneg |= s == 0x00FF;
      if (mode_ == Mode::Resume) offered |= s == suite_->id;
      else if (mode_ == Mode::Certificate) chosen = chosen ? chosen : s == 0xC02B ? dtls_suite(s) : nullptr;
      else if (!chosen && (s == 0x00A8 || s == 0x00A9)) chosen = dtls_suite(s);
    }
    if (mode_ == Mode::Resume) {
      if (session_id != session_id_) return fail(kAlertHandshakeFailure, "ClientHello session id does not match");
      if (!offered) return fail(kAlertHandshakeFailure, "ClientHello does not offer the session's cipher suite");
    } else if (mode_ == Mode::Certificate) {
      if (!chosen) return fail(kAlertHandshakeFailure, "ClientHello does not offer TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256");
      suite_ = chosen;
    } else {
      if (session_id != expected_session_id_) return fail(kAlertHandshakeFailure, "ClientHello session id does not match");
      if (!chosen) return fail(kAlertHandshakeFailure, "ClientHello offers no PSK cipher suite");
      suite_ = chosen;
    }
    if (send_hello_verify) {
      if (cookie_.empty()) {
        cookie_.resize(16);
        const bool ok = random_.fill(ByteView(cookie_.data(), 16));
        assert(ok);
        (void)ok;
      }
      if (cookie.empty()) {
        // HelloVerifyRequest: left out of the transcript with the ClientHello it answers; DTLS 1.2 servers send it as DTLS 1.0 (RFC 6347 4.2.1)
        const uint16_t hv_version = version_ == 0x0100 ? 0x0100 : 0xFEFF;
        Bytes hv;
        put16(hv, hv_version);
        put8(hv, cookie_.size());
        append(hv, cookie_);
        flight_.clear();
        flight_.push_back(FlightRecord{22, 0, hv_version, cat(dtls_handshake_header(3, hv.size(), next_tx_++), hv)});
        last_trigger_ = seq;
        send_new_flight(false);   // (a stateless exchange: not retransmitted on a timer)
        return;
      }
      if (cookie != cookie_) return fail(kAlertHandshakeFailure, "ClientHello cookie does not match");
    }
    ems_ = ems;
    client_random_ = random;
    server_random_.assign(32, 0);
    transcript_.clear();
    add_transcript(full);
    if (!random_.fill(ByteView(server_random_.data(), 32))) return fail(80, "no random numbers");
    if (mode_ == Mode::Psk || mode_ == Mode::Certificate) {
      session_id_.assign(32, 0);
      if (!random_.fill(ByteView(session_id_.data(), 32))) return fail(80, "no random numbers");
    }
    Bytes hello;
    put16(hello, version_);
    append(hello, server_random_);
    put8(hello, session_id_.size());
    append(hello, session_id_);
    put16(hello, suite_->id);
    put8(hello, 0);
    Bytes extensions;
    if (version_ != 0x0100) {
      if (reneg) append(extensions, Bytes{0xFF, 0x01, 0x00, 0x01, 0x00});
      if (mode_ != Mode::Resume && ems_) append(extensions, Bytes{0x00, 0x17, 0x00, 0x00});
      if (mode_ == Mode::Certificate) append(extensions, Bytes{0x00, 0x0B, 0x00, 0x02, 0x01, 0x00});
    }
    if (!extensions.empty()) {
      put16(hello, extensions.size());
      append(hello, extensions);
    }
    if (mode_ == Mode::Resume) ems_ = false;   // (EMS only means something for the full handshake)
    flight_.clear();
    last_trigger_ = seq;
    send_handshake(2, hello, 0);
    if (mode_ == Mode::Resume) {
      derive_keys();
      add_change_cipher_spec();
      write_epoch_ = 1;
      send_handshake(20, finished_mac("server finished"), 1);
      state_ = St::ChangeCipherSpec;
    } else if (mode_ == Mode::Certificate) {
      Bytes certificate;
      put24(certificate, certificate_.size() + 3);
      put24(certificate, certificate_.size());
      append(certificate, certificate_);
      send_handshake(11, certificate, 0);
      if (!random_.fill(ByteView(ephemeral_, 32))) return fail(80, "no random numbers");
      uint8_t public_key[32];
      crypto::x25519_public_key(ephemeral_, public_key);
      Bytes params{3, 0x00, 0x1D, 32};   // named_curve x25519
      append(params, public_key, 32);
      const Bytes signed_data = cat(cat(client_random_, server_random_), params);
      uint8_t raw[64];
      if (!crypto::ecdsa_sign(crypto::EcCurve::P256, key_, digest(HashKind::Sha256, signed_data).data(), 32, random_, raw)) return fail(80, "signing failed");
      const Bytes signature = der_ecdsa_signature(raw);
      Bytes key_exchange = params;
      put16(key_exchange, 0x0403);
      put16(key_exchange, signature.size());
      append(key_exchange, signature);
      send_handshake(12, key_exchange, 0);
      send_handshake(14, Bytes{}, 0);
      state_ = St::ClientKeyExchange;
    } else {
      send_handshake(14, Bytes{}, 0);
      state_ = St::ClientKeyExchange;
    }
    send_new_flight(true);
  }

  void on_client_key_exchange(const Bytes& full, const Bytes& body) {
    Reader r(body);
    if (mode_ == Mode::Certificate) {
      const uint32_t n = r.u8();
      const Bytes peer = r.bytes(n);
      if (!r.done() || n != 32) return fail(kAlertDecodeError, "malformed ClientKeyExchange");
      uint8_t shared[32];
      if (!crypto::x25519_shared_secret(ephemeral_, peer.data(), shared)) return fail(kAlertIllegalParameter, "bad X25519 key share");
      add_transcript(full);
      const Bytes premaster(shared, shared + 32);
      const Bytes master = ems_ ? prf12(suite_->prf, premaster, "extended master secret", digest(suite_->prf, transcript_), 48)
                                : prf12(suite_->prf, premaster, "master secret", cat(client_random_, server_random_), 48);
      memcpy(master_, master.data(), 48);
      derive_keys();
      state_ = St::ChangeCipherSpec;
      return;
    }
    const Bytes identity = r.bytes(r.u16());
    if (!r.done()) return fail(kAlertDecodeError, "malformed ClientKeyExchange");
    if (identity != str("psk")) return fail(kAlertUnknownPskIdentity, "unknown PSK identity");
    add_transcript(full);
    Bytes premaster;   // RFC 4279 2: uint16 N | N zero bytes | uint16 N | psk
    put16(premaster, 32);
    premaster.insert(premaster.end(), 32, 0);
    put16(premaster, 32);
    append(premaster, psk_, 32);
    const Bytes master = ems_ ? prf12(suite_->prf, premaster, "extended master secret", digest(suite_->prf, transcript_), 48)
                              : prf12(suite_->prf, premaster, "master secret", cat(client_random_, server_random_), 48);
    memcpy(master_, master.data(), 48);
    derive_keys();
    state_ = St::ChangeCipherSpec;
  }

  void on_finished(uint16_t seq, const Bytes& full, const Bytes& body) {
    const Bytes expected = finished_mac("client finished");
    if (body.size() != 12 || !crypto::equal_constant_time(body.data(), expected.data(), 12)) return fail(kAlertDecryptError, "client Finished does not verify");
    add_transcript(full);
    if (mode_ != Mode::Resume) {
      flight_.clear();
      add_change_cipher_spec();
      write_epoch_ = 1;
      send_handshake(20, finished_mac("server finished"), 1);
      last_trigger_ = seq;
      send_new_flight(false);   // the last flight is resent only when the client retransmits its own
    }
    armed_ = false;
    state_ = St::Established;
  }

  crypto::IRandom& random_;
  Mode mode_ = Mode::None;
  St state_ = St::Hello;
  uint16_t version_ = 0;
  const DtlsSuite* suite_ = nullptr;
  const char* failure_ = nullptr;
  Bytes session_id_, expected_session_id_, cookie_, transcript_, client_random_, server_random_;
  uint8_t master_[48] = {}, psk_[32] = {}, key_[32] = {}, ephemeral_[32] = {};
  Bytes certificate_;
  bool ems_ = false, receiving_epoch1_ = false, peer_closed_ = false, armed_ = false;
  DtlsCipher read_, write_;
  uint16_t next_rx_ = 0, next_tx_ = 0, write_epoch_ = 0;
  int32_t last_trigger_ = -1;
  uint64_t write_seq_[2] = {0, 0};
  std::vector<FlightRecord> flight_;
  uint64_t now_ = 0, next_retransmit_ = 0, timeout_ = 1000, retransmissions_ = 0;
  std::map<uint16_t, Partial> pending_;
  uint64_t window_top_ = 0, window_bits_ = 0;
  bool window_any_ = false;
  std::vector<Bytes> out_, application_;
};

}  // namespace octest
