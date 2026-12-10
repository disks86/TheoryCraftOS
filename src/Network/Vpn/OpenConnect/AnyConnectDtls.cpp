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

#include "Network/Vpn/OpenConnect/AnyConnectDtls.hpp"
#include "Crypto/Aead.hpp"
#include "Crypto/Ecc.hpp"
#include "Network/Tls/TlsCertificate.hpp"
#include "Network/Tls/TlsClientKey.hpp"
#include "Network/Tls/TlsKeys.hpp"
#include "Network/Tls/TlsSocket.hpp"
#include "Utility/ByteStream.hpp"

namespace network::vpn::anyconnect {

using crypto::HashKind;

namespace {

constexpr uint8_t kChangeCipherSpec = 20, kAlert = 21, kHandshake = 22, kApplicationData = 23;
constexpr uint8_t kHelloRequest = 0, kClientHello = 1, kServerHello = 2, kHelloVerifyRequest = 3, kCertificate = 11, kServerKeyExchange = 12,
                  kCertificateRequest = 13, kServerHelloDone = 14, kCertificateVerify = 15, kClientKeyExchange = 16, kFinished = 20;
constexpr uint8_t kAlertCloseNotify = 0, kAlertUnexpectedMessage = 10, kAlertDecryptError = 51, kAlertHandshakeFailure = 40,
                  kAlertIllegalParameter = 47, kAlertDecodeError = 50, kAlertProtocolVersion = 70, kAlertInternalError = 80;
constexpr uint32_t kRecordHeader = 13, kHandshakeHeader = 12, kMaxPlaintext = 16384, kMaxHandshakeMessage = 16384;
constexpr uint16_t kExtEms = 0x0017, kExtRenegotiation = 0xFF01, kExtServerName = 0, kExtGroups = 10, kExtPointFormats = 11, kExtSigAlgs = 13;
constexpr uint16_t kGroupX25519 = 0x001D, kGroupP256 = 0x0017, kGroupP384 = 0x0018;
constexpr uint8_t kAlertBadCertificate = 42, kAlertUnsupportedExtension = 110;
// The datagrams of a flight stay below this (handshake messages are fragmented to fit, RFC 6347 4.2.3): more than the IPv6 minimum MTU
// leaves room for, less than any Ethernet path.
constexpr uint32_t kMaxFlightDatagram = 1200, kMaxFragment = 1000;
constexpr uint64_t kMaxTimeoutMs = 60000;

constexpr DtlsSuiteInfo kSuites[] = {
    {0x002F, "AES128-SHA", false, 16, HashKind::Sha1, HashKind::Sha256, false, true},
    {0x0035, "AES256-SHA", false, 32, HashKind::Sha1, HashKind::Sha256, false, true},
    {0x003C, "AES128-SHA256", false, 16, HashKind::Sha256, HashKind::Sha256, false, false},
    {0x003D, "AES256-SHA256", false, 32, HashKind::Sha256, HashKind::Sha256, false, false},
    {0x009C, "AES128-GCM-SHA256", true, 16, HashKind::Sha256, HashKind::Sha256, false, false},
    {0x009D, "AES256-GCM-SHA384", true, 32, HashKind::Sha384, HashKind::Sha384, false, false},
    // (in a resumed session the key exchange of a suite plays no part: these protect records as the plain AES-GCM ones)
    {0xC02F, "ECDHE-RSA-AES128-GCM-SHA256", true, 16, HashKind::Sha256, HashKind::Sha256, false, false, true, tls::SuiteAuth::Rsa},
    {0xC030, "ECDHE-RSA-AES256-GCM-SHA384", true, 32, HashKind::Sha384, HashKind::Sha384, false, false, true, tls::SuiteAuth::Rsa},
    // (offered only in Certificate mode)
    {0xC02B, "ECDHE-ECDSA-AES128-GCM-SHA256", true, 16, HashKind::Sha256, HashKind::Sha256, false, false, true, tls::SuiteAuth::Ecdsa},
    {0xC02C, "ECDHE-ECDSA-AES256-GCM-SHA384", true, 32, HashKind::Sha384, HashKind::Sha384, false, false, true, tls::SuiteAuth::Ecdsa},
    {0xC027, "ECDHE-RSA-AES128-SHA256", false, 16, HashKind::Sha256, HashKind::Sha256, false, false, true, tls::SuiteAuth::Rsa},
    {0xC028, "ECDHE-RSA-AES256-SHA384", false, 32, HashKind::Sha384, HashKind::Sha384, false, false, true, tls::SuiteAuth::Rsa},
    {0xC023, "ECDHE-ECDSA-AES128-SHA256", false, 16, HashKind::Sha256, HashKind::Sha256, false, false, true, tls::SuiteAuth::Ecdsa},
    {0xC024, "ECDHE-ECDSA-AES256-SHA384", false, 32, HashKind::Sha384, HashKind::Sha384, false, false, true, tls::SuiteAuth::Ecdsa},
    {0xC013, "ECDHE-RSA-AES128-SHA", false, 16, HashKind::Sha1, HashKind::Sha256, false, false, true, tls::SuiteAuth::Rsa},
    {0xC014, "ECDHE-RSA-AES256-SHA", false, 32, HashKind::Sha1, HashKind::Sha256, false, false, true, tls::SuiteAuth::Rsa},
    {0xC009, "ECDHE-ECDSA-AES128-SHA", false, 16, HashKind::Sha1, HashKind::Sha256, false, false, true, tls::SuiteAuth::Ecdsa},
    {0xC00A, "ECDHE-ECDSA-AES256-SHA", false, 32, HashKind::Sha1, HashKind::Sha256, false, false, true, tls::SuiteAuth::Ecdsa},
    {0x00A8, "PSK-AES128-GCM-SHA256", true, 16, HashKind::Sha256, HashKind::Sha256, true, false},
    {0x00A9, "PSK-AES256-GCM-SHA384", true, 32, HashKind::Sha384, HashKind::Sha384, true, false},
};

void put16(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v >> 8);
  p[1] = static_cast<uint8_t>(v);
}
void put24(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v >> 16);
  p[1] = static_cast<uint8_t>(v >> 8);
  p[2] = static_cast<uint8_t>(v);
}
void put_sequence(uint8_t out[8], uint16_t epoch, uint64_t sequence) {
  put16(out, epoch);
  for (int i = 0; i < 6; ++i) out[2 + i] = static_cast<uint8_t>(sequence >> (8 * (5 - i)));
}
void wipe_bytes(ByteView bytes) {
  for (uint8_t& b : bytes) {
    volatile uint8_t* p = &b;   // (volatile: the compiler may not drop stores to memory about to be freed)
    *p = 0;
  }
}

// P_hash (RFC 2246 5) XORed into `out`.
void p_hash_xor(HashKind hash, ConstByteView secret, ConstByteView seed, ByteView out) {
  const uint32_t size = crypto::hash_size(hash);
  uint8_t a[crypto::kMaxHashSize], block[crypto::kMaxHashSize], input[crypto::kMaxHashSize + 128];
  if (seed.size() > 128) return;   // (labels and two randoms: always far less)
  crypto::hmac(hash, secret, seed, a);
  for (uint64_t at = 0; at < out.size(); at += size) {
    ByteWriter w(ByteView(input, size + seed.size()));
    w.bytes(ConstByteView(a, size));
    w.bytes(seed);
    crypto::hmac(hash, secret, w.written(), block);
    const uint64_t n = out.size() - at < size ? out.size() - at : size;
    for (uint64_t i = 0; i < n; ++i) out[at + i] ^= block[i];
    crypto::hmac(hash, secret, ConstByteView(a, size), a);
  }
  wipe_bytes(ByteView(a, sizeof a));
  wipe_bytes(ByteView(block, sizeof block));
}

// The TLS 1.0 / 1.1 PRF (RFC 2246 5): P_MD5 over the first half of the secret XOR P_SHA1 over the second.
void prf10(ConstByteView secret, const char* label, ConstByteView seed1, ConstByteView seed2, ByteView out) {
  uint8_t seed[128];
  ByteWriter w{ByteView(seed)};
  w.bytes(StringView(label).bytes());
  w.bytes(seed1);
  w.bytes(seed2);
  if (!w.ok()) return;
  out.fill(0);
  const uint64_t half = (secret.size() + 1) / 2;
  p_hash_xor(HashKind::Md5, secret.first(half), w.written(), out);
  p_hash_xor(HashKind::Sha1, secret.subview(secret.size() - half), w.written(), out);
}

}  // namespace

const DtlsSuiteInfo* find_dtls_suite(StringView name) {
  for (const DtlsSuiteInfo& s : kSuites)
    if (name.trimmed().equals_ignore_case(s.name)) return &s;
  return nullptr;
}

const DtlsSuiteInfo* find_dtls_suite(uint16_t id) {
  for (const DtlsSuiteInfo& s : kSuites)
    if (s.id == id) return &s;
  return nullptr;
}

DtlsClient::DtlsClient(crypto::IRandom& random, IDtlsTransport& transport, allocators::IAllocator& allocator)
    : random_(random), transport_(transport), allocator_(allocator), transcript_(allocator), reassembly_(allocator), have_(allocator),
      flight_(allocator), scratch_(allocator), leaf_(allocator), request_schemes_(allocator) {}

DtlsClient::~DtlsClient() { wipe(); }

void DtlsClient::wipe() {
  wipe_bytes(ByteView(master_));
  wipe_bytes(ByteView(config_.master_secret));
  wipe_bytes(ByteView(config_.psk));
  wipe_bytes(ByteView(ske_point_));
  wipe_bytes(ByteView(write_.mac_key));
  wipe_bytes(ByteView(read_.mac_key));
  const uint8_t zero[32] = {};
  (void)write_.aes.set_key(ConstByteView(zero, 16));
  (void)read_.aes.set_key(ConstByteView(zero, 16));
  (void)write_.gcm.set_key(ConstByteView(zero, 16));
  (void)read_.gcm.set_key(ConstByteView(zero, 16));
  write_.active = read_.active = false;
}

uint32_t DtlsClient::overhead() const {
  if (!suite_) return kRecordHeader + 16 + 48 + 16;
  if (suite_->gcm) return kRecordHeader + 8 + 16;
  return kRecordHeader + 16 + crypto::hash_size(suite_->mac) + 16;
}

bool DtlsClient::fail(const char* why, uint8_t alert) {
  if (state_ == State::Failed) return false;
  if (alert) {
    const uint8_t body[2] = {2, alert};
    ByteBuffer datagram(allocator_);
    if (seal(kAlert, ConstByteView(body), write_sequence_[write_epoch_]++, &datagram)) (void)transport_.send_datagram(datagram.view());
  }
  failure_ = why;
  state_ = State::Failed;
  wipe();
  return false;
}

bool DtlsClient::start(const Config& config, uint64_t now_ms) {
  config_ = config;
  state_ = State::Handshaking;
  if (config.version != kDtls09 && config.version != kDtls12) [[unlikely]] return fail("unknown DTLS version", 0);
  if (config.session_id_length > 32) [[unlikely]] return fail("session id too long", 0);
  if (config.mode == Mode::Resume) {
    suite_ = find_dtls_suite(config.suite);
    if (!suite_ || suite_->psk || (config.version == kDtls09 && !suite_->dtls09)) [[unlikely]]
      return fail("the server chose a DTLS cipher suite this client does not have for that version", 0);
    for (uint32_t i = 0; i < 48; ++i) master_[i] = config.master_secret[i];
  } else if (config.version != kDtls12) [[unlikely]] {
    return fail(config.mode == Mode::Psk ? "PSK-NEGOTIATE is DTLS 1.2 only" : "the certificate handshake is DTLS 1.2 only", 0);
  } else if (config.mode == Mode::Certificate && !config.tls) [[unlikely]] {
    return fail("no TLS configuration to check the server's certificate with", 0);
  }
  if (!random_.fill(ByteView(client_random_))) [[unlikely]] return fail("no random numbers", 0);
  write_epoch_ = read_epoch_ = 0;
  write_sequence_[0] = write_sequence_[1] = 0;
  send_message_seq_ = receive_message_seq_ = 0;
  window_top_ = window_bits_ = 0;
  window_seen_ = false;
  cookie_length_ = 0;
  transcript_.clear();
  reassembling_ = false;
  leaf_.clear();
  request_schemes_.clear();
  got_certificate_ = got_key_exchange_ = certificate_requested_ = false;
  certificate_refused_ = client_certificate_sent_ = false;
  wait_ = Wait::ServerHello;
  timeout_ms_ = 1000;
  retransmit_at_ = now_ms + timeout_ms_;
  return send_client_hello();
}

// ---------------------------------------------------------------- records

bool DtlsClient::seal(uint8_t type, ConstByteView plain, uint64_t sequence, ByteBuffer* out) {
  if (plain.size() > kMaxPlaintext) [[unlikely]] return false;
  uint8_t header[kRecordHeader];
  header[0] = type;
  put16(header + 1, config_.version);
  put_sequence(header + 3, write_epoch_, sequence);
  if (write_epoch_ == 0 || !write_.active) {
    put16(header + 11, static_cast<uint32_t>(plain.size()));
    return out->append(ConstByteView(header)) && out->append(plain);
  }
  // pseudo-header of the MAC / AAD: epoch+seq, type, version, plaintext length
  uint8_t aad[13];
  for (int i = 0; i < 8; ++i) aad[i] = header[3 + i];
  aad[8] = type;
  aad[9] = header[1];
  aad[10] = header[2];
  put16(aad + 11, static_cast<uint32_t>(plain.size()));
  const uint64_t start = out->size();
  if (suite_->gcm) {
    const uint32_t length = 8 + static_cast<uint32_t>(plain.size()) + 16;
    put16(header + 11, length);
    if (!out->append(ConstByteView(header)) || !out->append(ConstByteView(header + 3, 8)) || !out->append(plain) || !out->put_zeros(16))
      [[unlikely]]
      return false;
    uint8_t nonce[12];
    for (int i = 0; i < 4; ++i) nonce[i] = write_.salt[i];
    for (int i = 0; i < 8; ++i) nonce[4 + i] = header[3 + i];
    ByteView record = out->writable_view().subview(start + kRecordHeader);
    ByteView data = record.subview(8, plain.size());
    uint8_t tag[16];
    write_.gcm.seal(nonce, ConstByteView(aad), data, tag);
    record.subview(8 + plain.size(), 16).copy_from(ConstByteView(tag));
    return true;
  }
  const uint32_t mac_size = crypto::hash_size(suite_->mac);
  const uint32_t content = static_cast<uint32_t>(plain.size()) + mac_size;
  const uint32_t pad = 16 - content % 16;   // padding bytes, the length byte among them (1 to 16)
  const uint32_t length = 16 + content + pad;
  put16(header + 11, length);
  if (!out->append(ConstByteView(header)) || !out->append_unwritten(16)) [[unlikely]] return false;
  ByteView iv = out->writable_view().subview(start + kRecordHeader, 16);
  if (!random_.fill(iv)) [[unlikely]] return false;
  uint8_t iv_copy[16];
  ByteView(iv_copy).copy_from(iv);
  if (!out->append(plain) || !out->append_unwritten(mac_size + pad)) [[unlikely]] return false;
  ByteView body = out->writable_view().subview(start + kRecordHeader + 16, content + pad);
  // MAC over the pseudo-header and the plaintext
  {
    uint8_t mac[crypto::kMaxHashSize];
    // HMAC(key, aad | plain): one call over a joined buffer
    ByteBuffer joined(allocator_);
    if (!joined.append(ConstByteView(aad)) || !joined.append(plain)) [[unlikely]] return false;
    crypto::hmac(suite_->mac, ConstByteView(write_.mac_key, mac_size), joined.view(), mac);
    body.subview(plain.size(), mac_size).copy_from(ConstByteView(mac, mac_size));
  }
  body.subview(content, pad).fill(static_cast<uint8_t>(pad - 1));
  write_.aes.cbc(iv_copy, body, false);
  return true;
}

bool DtlsClient::open(uint8_t type, uint16_t version, uint16_t epoch, uint64_t sequence, ConstByteView fragment, ByteBuffer* plain) {
  plain->clear();
  uint8_t aad[13];
  put_sequence(aad, epoch, sequence);
  aad[8] = type;
  put16(aad + 9, version);
  if (suite_->gcm) {
    if (fragment.size() < 8 + 16) [[unlikely]] return false;
    const uint64_t n = fragment.size() - 24;
    put16(aad + 11, static_cast<uint32_t>(n));
    uint8_t nonce[12], tag[16];
    for (int i = 0; i < 4; ++i) nonce[i] = read_.salt[i];
    for (int i = 0; i < 8; ++i) nonce[4 + i] = fragment[i];
    ByteView(tag).copy_from(fragment.subview(8 + n, 16));
    if (!plain->append(fragment.subview(8, n))) [[unlikely]] return false;
    if (!read_.gcm.open(nonce, ConstByteView(aad), plain->writable_view(), tag)) [[unlikely]] {
      plain->clear();
      return false;
    }
    return true;
  }
  const uint32_t mac_size = crypto::hash_size(suite_->mac);
  if (fragment.size() < 16 + 16 || (fragment.size() - 16) % 16 != 0 || fragment.size() - 16 < mac_size + 1) [[unlikely]] return false;
  uint8_t iv[16];
  ByteView(iv).copy_from(fragment.first(16));
  if (!plain->append(fragment.subview(16))) [[unlikely]] return false;
  ByteView data = plain->writable_view();
  read_.aes.cbc(iv, data, true);
  const uint64_t total = data.size();
  // The padding, checked without branching on its bytes (RFC 5246 6.2.3.2 and the Lucky Thirteen advice).
  const uint32_t pad = data[total - 1];
  uint32_t good = static_cast<uint32_t>(pad + 1 + mac_size <= total);
  const uint32_t checked = total < 256 ? static_cast<uint32_t>(total) : 256;
  for (uint32_t i = 1; i <= checked; ++i) {
    const uint32_t in_pad = static_cast<uint32_t>(i <= pad + 1);
    good &= ~in_pad | static_cast<uint32_t>(data[total - i] == pad);
  }
  good &= 1;
  const uint64_t plain_length = good ? total - pad - 1 - mac_size : total - mac_size;
  put16(aad + 11, static_cast<uint32_t>(plain_length));
  ByteBuffer joined(allocator_);
  if (!joined.append(ConstByteView(aad)) || !joined.append(data.first(plain_length))) [[unlikely]] return false;
  uint8_t mac[crypto::kMaxHashSize];
  crypto::hmac(suite_->mac, ConstByteView(read_.mac_key, mac_size), joined.view(), mac);
  const bool mac_ok = crypto::equal_constant_time(mac, data.subview(plain_length, mac_size).data(), mac_size);
  if (!(mac_ok & (good != 0))) [[unlikely]] {
    plain->clear();
    return false;
  }
  plain->truncate(plain_length);
  return true;
}

bool DtlsClient::replay_check(uint64_t sequence) const {
  if (!window_seen_ || sequence > window_top_) return true;
  const uint64_t behind = window_top_ - sequence;
  if (behind >= 64) return false;
  return (window_bits_ >> behind & 1) == 0;
}

void DtlsClient::replay_accept(uint64_t sequence) {
  if (!window_seen_) {
    window_seen_ = true;
    window_top_ = sequence;
    window_bits_ = 1;
    return;
  }
  if (sequence > window_top_) {
    const uint64_t shift = sequence - window_top_;
    window_bits_ = shift >= 64 ? 0 : window_bits_ << shift;
    window_bits_ |= 1;
    window_top_ = sequence;
  } else {
    window_bits_ |= uint64_t{1} << (window_top_ - sequence);
  }
}

// ---------------------------------------------------------------- flights

// A record of the current flight: sealed into the datagram being built (scratch_) and kept in flight_ (type, epoch, length, payload) for
// retransmission.
bool DtlsClient::send_record(uint8_t type, ConstByteView payload, ByteBuffer* flight) {
  if (flight) {
    const uint8_t head[4] = {type, static_cast<uint8_t>(write_epoch_), static_cast<uint8_t>(payload.size() >> 8),
                             static_cast<uint8_t>(payload.size())};
    if (!flight->append(ConstByteView(head)) || !flight->append(payload)) [[unlikely]] return false;
  }
  flush_scratch_for(payload.size());
  return seal(type, payload, write_sequence_[write_epoch_]++, &scratch_);
}

// Sends what the datagram being built holds when a record of `record_bytes` would take it past kMaxFlightDatagram (the small flights of
// the Resume and Psk modes always fit one).
void DtlsClient::flush_scratch_for(uint64_t record_bytes) {
  if (scratch_.size() == 0 || scratch_.size() + record_bytes + overhead() <= kMaxFlightDatagram) return;
  (void)transport_.send_datagram(scratch_.view());
  scratch_.clear();
}

void DtlsClient::add_transcript(uint8_t type, uint16_t sequence, ConstByteView body) {
  uint8_t header[kHandshakeHeader];
  header[0] = type;
  put24(header + 1, static_cast<uint32_t>(body.size()));
  put16(header + 4, sequence);
  put24(header + 6, 0);
  put24(header + 9, static_cast<uint32_t>(body.size()));
  bool ok = true;
  if (config_.version == kDtls09) {
    // DTLS 0.9 (OpenSSL's DTLS1_BAD_VER) hashes the messages without their DTLS handshake header
    ok = transcript_.append(body);
  } else {
    ok = transcript_.append(ConstByteView(header)) && transcript_.append(body);
  }
  if (!ok) [[unlikely]] (void)fail("out of memory", kAlertInternalError);
}

bool DtlsClient::add_handshake(uint8_t type, ConstByteView body, ByteBuffer* flight) {
  if (body.size() > kMaxHandshakeMessage) [[unlikely]] return false;
  add_transcript(type, send_message_seq_, body);
  // A record per fragment of at most kMaxFragment bytes (a message that fits is one fragment).
  uint64_t offset = 0;
  do {
    const uint64_t length = body.size() - offset < kMaxFragment ? body.size() - offset : kMaxFragment;
    ByteBuffer message(allocator_);
    uint8_t header[kHandshakeHeader];
    header[0] = type;
    put24(header + 1, static_cast<uint32_t>(body.size()));
    put16(header + 4, send_message_seq_);
    put24(header + 6, static_cast<uint32_t>(offset));
    put24(header + 9, static_cast<uint32_t>(length));
    if (!message.append(ConstByteView(header)) || !message.append(body.subview(offset, length))) [[unlikely]] return false;
    if (!send_record(kHandshake, message.view(), flight)) [[unlikely]] return false;
    offset += length;
  } while (offset < body.size());
  ++send_message_seq_;
  return true;
}

bool DtlsClient::send_client_hello() {
  uint8_t body[1024];
  ByteWriter w{ByteView(body)};
  w.be16(config_.version);
  w.bytes(ConstByteView(client_random_));
  w.u8(static_cast<uint8_t>(config_.session_id_length));
  w.bytes(ConstByteView(config_.session_id, config_.session_id_length));
  w.u8(static_cast<uint8_t>(cookie_length_));
  w.bytes(ConstByteView(cookie_, cookie_length_));
  if (config_.mode == Mode::Resume) {
    w.be16(2);
    w.be16(suite_->id);
  } else if (config_.mode == Mode::Certificate) {
    // AEAD first, then the CBC ones for servers that have nothing else
    static constexpr uint16_t kOffered[] = {0xC02B, 0xC02F, 0xC02C, 0xC030, 0xC023, 0xC027, 0xC024, 0xC028, 0xC009, 0xC013, 0xC00A, 0xC014};
    w.be16(sizeof kOffered);
    for (uint16_t id : kOffered) w.be16(id);
  } else {
    w.be16(4);
    w.be16(0x00A9);
    w.be16(0x00A8);
  }
  w.u8(1);
  w.u8(0);   // null compression
  ems_offered_ = reneg_offered_ = sni_offered_ = false;
  if (config_.mode == Mode::Certificate) {
    const uint64_t length_at = w.position();
    w.be16(0);
    // server_name (RFC 6066 3), unless the server is reached by its address
    const char* name = config_.tls->server_name;
    const StringView host = name ? StringView(name) : StringView();
    bool literal = true;
    for (char c : host) literal &= uint32_t(c - '0') < 10 || c == '.' || c == ':';
    if (!host.empty() && !literal && host.size() < 256) {
      w.be16(kExtServerName);
      w.be16(static_cast<uint16_t>(host.size() + 5));
      w.be16(static_cast<uint16_t>(host.size() + 3));
      w.u8(0);
      w.be16(static_cast<uint16_t>(host.size()));
      w.bytes(host.bytes());
      sni_offered_ = true;
    }
    static constexpr uint16_t kGroups[] = {kGroupX25519, kGroupP256, kGroupP384};
    w.be16(kExtGroups);
    w.be16(2 + sizeof kGroups);
    w.be16(sizeof kGroups);
    for (uint16_t g : kGroups) w.be16(g);
    w.be16(kExtPointFormats);
    w.be16(2);
    w.u8(1);
    w.u8(0);   // uncompressed
    static constexpr uint16_t kSchemes[] = {0x0403, 0x0503, 0x0804, 0x0805, 0x0806, 0x0401, 0x0501, 0x0601};
    w.be16(kExtSigAlgs);
    w.be16(2 + sizeof kSchemes);
    w.be16(sizeof kSchemes);
    for (uint16_t scheme : kSchemes) w.be16(scheme);
    w.be16(kExtEms);
    w.be16(0);
    w.be16(kExtRenegotiation);
    w.be16(1);
    w.u8(0);
    ems_offered_ = reneg_offered_ = true;
    w.patch_be16(length_at, static_cast<uint16_t>(w.position() - length_at - 2));
  } else if (config_.version == kDtls12) {
    const bool psk = config_.mode == Mode::Psk;
    w.be16(psk ? 9 : 5);
    if (psk) {
      w.be16(kExtEms);
      w.be16(0);
      ems_offered_ = true;
    }
    w.be16(kExtRenegotiation);
    w.be16(1);
    w.u8(0);
    reneg_offered_ = true;
  }
  if (!w.ok()) [[unlikely]] return fail("ClientHello too large", 0);
  flight_.clear();
  scratch_.clear();
  if (!add_handshake(kClientHello, w.written(), &flight_)) [[unlikely]] return fail("out of memory", 0);
  (void)transport_.send_datagram(scratch_.view());
  return true;
}

void DtlsClient::resend(uint64_t now_ms) {
  if (flight_.size() == 0) return;
  scratch_.clear();
  const uint16_t epoch_now = write_epoch_;
  ByteReader r(flight_.view());
  while (r.remaining()) {
    const uint8_t type = r.u8();
    const uint8_t epoch = r.u8();
    const uint16_t length = r.be16();
    const ConstByteView payload = r.take(length);
    if (!r.ok()) break;
    write_epoch_ = epoch;
    flush_scratch_for(payload.size());
    if (!seal(type, payload, write_sequence_[epoch]++, &scratch_)) [[unlikely]] break;
  }
  write_epoch_ = epoch_now;
  (void)transport_.send_datagram(scratch_.view());
  timeout_ms_ = timeout_ms_ * 2 > kMaxTimeoutMs ? kMaxTimeoutMs : timeout_ms_ * 2;
  retransmit_at_ = now_ms + timeout_ms_;
}

void DtlsClient::tick(uint64_t now_ms) {
  if (state_ != State::Handshaking || now_ms < retransmit_at_) return;
  // (resume mode, our final flight: nothing more is expected from the server, so it is resent only when the server repeats its own)
  resend(now_ms);
}

// ---------------------------------------------------------------- keys

void DtlsClient::prf(ConstByteView secret, const char* label, ConstByteView seed1, ConstByteView seed2, ByteView out) const {
  if (config_.version == kDtls09) prf10(secret, label, seed1, seed2, out);
  else tls::tls12_prf(suite_->prf, secret, label, seed1, seed2, out);
}

void DtlsClient::transcript_digest(uint8_t* out, uint32_t* length) const {
  if (config_.version == kDtls09) {
    crypto::hash(HashKind::Md5, transcript_.view(), out);
    crypto::hash(HashKind::Sha1, transcript_.view(), out + 16);
    *length = 36;
    return;
  }
  crypto::hash(suite_->prf, transcript_.view(), out);
  *length = crypto::hash_size(suite_->prf);
}

bool DtlsClient::finished_data(const char* label, uint8_t out[12]) const {
  uint8_t digest[crypto::kMaxHashSize];
  uint32_t length = 0;
  transcript_digest(digest, &length);
  prf(ConstByteView(master_), label, ConstByteView(digest, length), ConstByteView(), ByteView(out, 12));
  return true;
}

bool DtlsClient::derive_keys() {
  const uint32_t mac = suite_->gcm ? 0 : crypto::hash_size(suite_->mac);
  const uint32_t key = suite_->key_bytes, iv = suite_->gcm ? 4 : 0;
  uint8_t block[2 * (48 + 32 + 4)];
  const uint32_t total = 2 * (mac + key + iv);
  prf(ConstByteView(master_), "key expansion", ConstByteView(server_random_), ConstByteView(client_random_), ByteView(block, total));
  const uint8_t* p = block;
  for (uint32_t i = 0; i < mac; ++i) write_.mac_key[i] = p[i];
  p += mac;
  for (uint32_t i = 0; i < mac; ++i) read_.mac_key[i] = p[i];
  p += mac;
  const ConstByteView client_key(p, key), server_key(p + key, key);
  p += 2 * key;
  bool ok = true;
  if (suite_->gcm) {
    ok = write_.gcm.set_key(client_key) && read_.gcm.set_key(server_key);
    for (int i = 0; i < 4; ++i) write_.salt[i] = p[i];
    for (int i = 0; i < 4; ++i) read_.salt[i] = p[4 + i];
  } else {
    ok = write_.aes.set_key(client_key) && read_.aes.set_key(server_key);
  }
  wipe_bytes(ByteView(block));
  write_.active = read_.active = ok;
  return ok;
}

// CCS, then the Finished in epoch 1.
bool DtlsClient::send_final_flight() {
  flight_.clear();
  scratch_.clear();
  if (config_.version == kDtls09) {
    const uint8_t ccs[3] = {1, static_cast<uint8_t>(send_message_seq_ >> 8), static_cast<uint8_t>(send_message_seq_)};
    ++send_message_seq_;
    if (!send_record(kChangeCipherSpec, ConstByteView(ccs), &flight_)) [[unlikely]] return false;
  } else {
    const uint8_t ccs = 1;
    if (!send_record(kChangeCipherSpec, ConstByteView(&ccs, 1), &flight_)) [[unlikely]] return false;
  }
  write_epoch_ = 1;
  uint8_t verify[12];
  finished_data("client finished", verify);
  if (!add_handshake(kFinished, ConstByteView(verify), &flight_)) [[unlikely]] return false;
  (void)transport_.send_datagram(scratch_.view());
  return true;
}

// ---------------------------------------------------------------- handshake

bool DtlsClient::on_hello_verify(ConstByteView body) {
  ByteReader r(body);
  (void)r.be16();   // (server_version: DTLS 1.0 servers say FEFF here whatever they speak)
  const uint8_t length = r.u8();
  const ConstByteView cookie = r.take(length);
  if (!r.ok()) [[unlikely]] return fail("malformed HelloVerifyRequest", kAlertDecodeError);
  if (cookie_length_ != 0) [[unlikely]] return fail("a second HelloVerifyRequest", kAlertUnexpectedMessage);
  ByteView(cookie_, length).copy_from(cookie);
  cookie_length_ = length;
  // RFC 6347 4.2.1: the first ClientHello and the HelloVerifyRequest stay out of the Finished hash.
  transcript_.clear();
  return send_client_hello();
}

bool DtlsClient::on_server_hello(ConstByteView body) {
  ByteReader r(body);
  const uint16_t version = r.be16();
  const ConstByteView random = r.take(32);
  const uint8_t sid_length = r.u8();
  const ConstByteView sid = r.take(sid_length);
  const uint16_t suite = r.be16();
  const uint8_t compression = r.u8();
  if (!r.ok() || sid_length > 32) [[unlikely]] return fail("malformed ServerHello", kAlertDecodeError);
  if (version != config_.version) [[unlikely]] return fail("the server answered with another DTLS version", kAlertProtocolVersion);
  if (compression != 0) [[unlikely]] return fail("the server chose compression", kAlertIllegalParameter);
  bool ems = false;
  if (r.remaining()) {
    const uint16_t length = r.be16();
    ByteReader e(r.take(length));
    if (!r.ok() || !r.at_end()) [[unlikely]] return fail("malformed ServerHello extensions", kAlertDecodeError);
    while (e.remaining()) {
      const uint16_t type = e.be16();
      const uint16_t size = e.be16();
      ByteReader data(e.take(size));
      if (!e.ok()) [[unlikely]] return fail("malformed ServerHello extensions", kAlertDecodeError);
      if (type == kExtEms) {
        if (!ems_offered_ || size != 0) [[unlikely]] return fail("unexpected extended_master_secret", kAlertIllegalParameter);
        ems = true;
      } else if (type == kExtRenegotiation) {
        if (!reneg_offered_ || size != 1 || data.u8() != 0) [[unlikely]] return fail("bad renegotiation_info", kAlertHandshakeFailure);
      } else if (type == kExtPointFormats && config_.mode == Mode::Certificate) {
        // (RFC 8422 5.2: the formats the server takes; uncompressed is the one every server has)
        const uint8_t count = data.u8();
        if (!data.ok() || count == 0 || count != data.remaining()) [[unlikely]] return fail("malformed ec_point_formats", kAlertDecodeError);
      } else if (type == kExtServerName && sni_offered_ && size == 0) {
        // (the server used the name)
      } else [[unlikely]] {
        return fail("the server sent an extension that was not offered", kAlertUnsupportedExtension);
      }
    }
  }
  ByteView(server_random_).copy_from(random);
  if (config_.mode == Mode::Resume) {
    if (suite != suite_->id) [[unlikely]] return fail("the server chose another DTLS cipher suite", kAlertIllegalParameter);
    if (sid_length != config_.session_id_length ||
        !crypto::equal_constant_time(sid.data(), config_.session_id, sid_length)) [[unlikely]]
      return fail("the server did not resume the DTLS session (it wants a full handshake)", kAlertHandshakeFailure);
    if (!derive_keys()) [[unlikely]] return fail("bad keys", kAlertInternalError);
    wait_ = Wait::ChangeCipherSpec;
    return true;
  }
  suite_ = find_dtls_suite(suite);
  if (config_.mode == Mode::Certificate) {
    if (!suite_ || !suite_->ecdhe) [[unlikely]] return fail("the server chose a DTLS cipher suite that was not offered", kAlertIllegalParameter);
    ems_ = ems;
    wait_ = Wait::ServerHelloDone;
    return true;
  }
  if (!suite_ || !suite_->psk || (suite != 0x00A8 && suite != 0x00A9)) [[unlikely]]
    return fail("the server chose a DTLS cipher suite that was not offered", kAlertIllegalParameter);
  ems_ = ems;
  wait_ = Wait::ServerHelloDone;
  return true;
}

bool DtlsClient::on_server_finished(ConstByteView body) {
  uint8_t expected[12];
  finished_data("server finished", expected);
  if (body.size() != 12 || !crypto::equal_constant_time(expected, body.data(), 12)) [[unlikely]]
    return fail("the server's DTLS Finished does not verify", kAlertDecryptError);
  return true;
}

bool DtlsClient::handle_message(uint8_t type, uint16_t sequence, ConstByteView body) {
  if (type == kHelloRequest) return true;   // (renegotiation is not done; ignored as RFC 5246 allows)
  switch (wait_) {
    case Wait::ServerHello:
      if (type == kHelloVerifyRequest) return on_hello_verify(body);
      if (type != kServerHello) [[unlikely]] return fail("expected ServerHello", kAlertUnexpectedMessage);
      add_transcript(type, sequence, body);
      return on_server_hello(body);
    case Wait::ServerHelloDone: {
      if (config_.mode == Mode::Certificate) return handle_certificate_message(type, sequence, body);
      if (type == kServerKeyExchange) {   // a PSK identity hint, which plain "psk" does not use
        ByteReader r(body);
        const uint16_t length = r.be16();
        r.skip(length);
        if (!r.ok() || !r.at_end()) [[unlikely]] return fail("malformed ServerKeyExchange", kAlertDecodeError);
        add_transcript(type, sequence, body);
        return true;
      }
      if (type != kServerHelloDone || !body.empty()) [[unlikely]] return fail("expected ServerHelloDone", kAlertUnexpectedMessage);
      add_transcript(type, sequence, body);
      // ClientKeyExchange: the identity
      static constexpr uint8_t kIdentity[] = {0, 3, 'p', 's', 'k'};
      flight_.clear();
      scratch_.clear();
      if (!add_handshake(kClientKeyExchange, ConstByteView(kIdentity), &flight_)) [[unlikely]] return fail("out of memory", kAlertInternalError);
      // RFC 4279 2: the premaster secret of plain PSK
      uint8_t premaster[2 + 32 + 2 + 32] = {};
      premaster[1] = 32;
      premaster[35] = 32;
      for (int i = 0; i < 32; ++i) premaster[36 + i] = config_.psk[i];
      if (ems_) {
        uint8_t session_hash[crypto::kMaxHashSize];
        uint32_t length = 0;
        transcript_digest(session_hash, &length);
        prf(ConstByteView(premaster), "extended master secret", ConstByteView(session_hash, length), ConstByteView(), ByteView(master_));
      } else {
        prf(ConstByteView(premaster), "master secret", ConstByteView(client_random_), ConstByteView(server_random_), ByteView(master_));
      }
      wipe_bytes(ByteView(premaster));
      if (!derive_keys()) [[unlikely]] return fail("bad keys", kAlertInternalError);
      // (the ClientKeyExchange, CCS and Finished go out as one flight)
      const uint8_t ccs = 1;
      if (!send_record(kChangeCipherSpec, ConstByteView(&ccs, 1), &flight_)) [[unlikely]] return fail("out of memory", kAlertInternalError);
      write_epoch_ = 1;
      uint8_t verify[12];
      finished_data("client finished", verify);
      if (!add_handshake(kFinished, ConstByteView(verify), &flight_)) [[unlikely]] return fail("out of memory", kAlertInternalError);
      (void)transport_.send_datagram(scratch_.view());
      wait_ = Wait::ChangeCipherSpec;
      return true;
    }
    case Wait::ChangeCipherSpec:
      return fail("expected ChangeCipherSpec", kAlertUnexpectedMessage);
    case Wait::Finished: {
      if (type != kFinished) [[unlikely]] return fail("expected Finished", kAlertUnexpectedMessage);
      if (!on_server_finished(body)) return false;
      add_transcript(type, sequence, body);
      if (config_.mode == Mode::Resume && !send_final_flight()) [[unlikely]] return fail("out of memory", kAlertInternalError);
      wait_ = Wait::Done;
      state_ = State::Established;
      return true;
    }
    case Wait::Done:
      return true;
  }
  return true;
}

// ---------------------------------------------------------------- the certificate handshake (Certificate mode)

namespace {

// The hash a TLS 1.2 signature scheme signs with (RFC 8446 4.2.3 numbering, which TLS 1.2 shares).
HashKind scheme_hash(uint16_t scheme) {
  switch (scheme) {
    case 0x0503: case 0x0805: case 0x0501: return HashKind::Sha384;
    case 0x0603: case 0x0806: case 0x0601: return HashKind::Sha512;
    default: return HashKind::Sha256;
  }
}

}  // namespace

// The server's flight after its ServerHello: Certificate, ServerKeyExchange, CertificateRequest (optional), ServerHelloDone, in that order.
bool DtlsClient::handle_certificate_message(uint8_t type, uint16_t sequence, ConstByteView body) {
  switch (type) {
    case kCertificate:
      if (got_certificate_) [[unlikely]] return fail("a second Certificate", kAlertUnexpectedMessage);
      add_transcript(type, sequence, body);
      return on_certificate(body);
    case kServerKeyExchange:
      if (!got_certificate_ || got_key_exchange_) [[unlikely]] return fail("ServerKeyExchange out of order", kAlertUnexpectedMessage);
      add_transcript(type, sequence, body);
      return on_server_key_exchange(body);
    case kCertificateRequest:
      if (!got_key_exchange_ || certificate_requested_) [[unlikely]] return fail("CertificateRequest out of order", kAlertUnexpectedMessage);
      add_transcript(type, sequence, body);
      return on_certificate_request(body);
    case kServerHelloDone:
      if (!got_key_exchange_ || !body.empty()) [[unlikely]] return fail("expected ServerHelloDone", kAlertUnexpectedMessage);
      add_transcript(type, sequence, body);
      return send_key_exchange_flight();
    default:
      return fail("unexpected handshake message", kAlertUnexpectedMessage);
  }
}

bool DtlsClient::on_certificate(ConstByteView body) {
  // With a pinned certificate the chain is not checked (the user trusted that exact certificate): only that it reads, and is the one.
  TlsConfig check = *config_.tls;
  const bool pinned = !config_.pinned_leaf.empty();
  if (pinned) {
    check.verify_certificates = false;
    check.skip_hostname_check = true;
  }
  tls::CertificateProblem problem;
  leaf_.clear();
  if (!tls::check_server_certificate(allocator_, check, config_.peer_ipv4, body, false, suite_->auth, &leaf_, &problem)) [[unlikely]] {
    certificate_refused_ = true;
    leaf_.clear();
    return fail("the server's DTLS certificate was refused", problem.alert ? problem.alert : kAlertBadCertificate);
  }
  if (pinned && (leaf_.size() != config_.pinned_leaf.size() ||
                 !crypto::equal_constant_time(leaf_.view().data(), config_.pinned_leaf.data(), static_cast<uint32_t>(leaf_.size())))) [[unlikely]] {
    certificate_refused_ = true;
    leaf_.clear();
    return fail("the server's DTLS certificate is not the one its HTTPS connection showed", kAlertBadCertificate);
  }
  got_certificate_ = true;
  return true;
}

bool DtlsClient::on_server_key_exchange(ConstByteView body) {
  // ECParameters (named_curve), the point, then the signature over client_random | server_random | the parameters (RFC 8422 5.4)
  ByteReader r(body);
  const uint8_t curve_type = r.u8();
  const uint16_t group = r.be16();
  const uint8_t length = r.u8();
  const ConstByteView point = r.take(length);
  const uint64_t params_length = r.position();
  const uint16_t scheme = r.be16();
  const uint16_t signature_length = r.be16();
  const ConstByteView signature = r.take(signature_length);
  if (!r.ok() || !r.at_end()) [[unlikely]] return fail("malformed ServerKeyExchange", kAlertDecodeError);
  if (curve_type != 3 || (group != kGroupX25519 && group != kGroupP256 && group != kGroupP384)) [[unlikely]]
    return fail("the server chose a key exchange group that was not offered", kAlertHandshakeFailure);
  const uint32_t expected = group == kGroupX25519 ? 32 : crypto::ec_point_size(group == kGroupP256 ? crypto::EcCurve::P256 : crypto::EcCurve::P384);
  if (length != expected || length > sizeof ske_point_) [[unlikely]] return fail("the server's key exchange point has the wrong size", kAlertIllegalParameter);
  uint8_t content[64 + 4 + sizeof ske_point_];
  ByteWriter w{ByteView(content)};
  w.bytes(ConstByteView(client_random_));
  w.bytes(ConstByteView(server_random_));
  w.bytes(body.first(params_length));
  if (!w.ok() || !tls::verify_leaf_signature(leaf_.view(), scheme, w.written(), signature, false)) [[unlikely]] {
    certificate_refused_ = true;
    return fail("the server's DTLS key exchange is not signed by its certificate", kAlertDecryptError);
  }
  ske_group_ = group;
  ByteView(ske_point_).first(length).copy_from(point);
  ske_point_length_ = length;
  got_key_exchange_ = true;
  return true;
}

bool DtlsClient::on_certificate_request(ConstByteView body) {
  // certificate_types<1..2^8-1>, supported_signature_algorithms<2..2^16-2>, certificate_authorities<0..2^16-1> (RFC 5246 7.4.4)
  ByteReader r(body);
  const uint8_t types = r.u8();
  r.skip(types);
  const uint16_t schemes_length = r.be16();
  const ConstByteView schemes = r.take(schemes_length);
  const uint16_t authorities = r.be16();
  r.skip(authorities);
  if (!r.ok() || !r.at_end() || types == 0 || (schemes_length & 1) != 0) [[unlikely]] return fail("malformed CertificateRequest", kAlertDecodeError);
  request_schemes_.clear();
  if (!request_schemes_.append(schemes)) [[unlikely]] return fail("out of memory", kAlertInternalError);
  certificate_requested_ = true;
  return true;
}

// The client's flight: Certificate and CertificateVerify if one was asked for, ClientKeyExchange, ChangeCipherSpec, Finished.
bool DtlsClient::send_key_exchange_flight() {
  flight_.clear();
  scratch_.clear();
  const tls::ClientIdentity* identity = config_.tls->client_identity;
  uint16_t scheme = 0;
  if (certificate_requested_) {
    if (identity && identity->loaded()) scheme = identity->choose_scheme(request_schemes_.view(), false);
    // (no certificate, or no scheme in common: an empty list, and the server decides whether that will do)
    ByteBuffer list(allocator_);
    bool ok = list.put_zeros(3);
    for (uint32_t i = 0; scheme && i < identity->chain_length(); ++i) {
      const ConstByteView der = identity->certificate(i);
      const uint8_t length[3] = {static_cast<uint8_t>(der.size() >> 16), static_cast<uint8_t>(der.size() >> 8), static_cast<uint8_t>(der.size())};
      ok = ok && list.append(ConstByteView(length)) && list.append(der);
    }
    if (!ok || list.size() - 3 > 0xFFFFFF) [[unlikely]] return fail("out of memory", kAlertInternalError);
    put24(list.writable_view().data(), static_cast<uint32_t>(list.size() - 3));
    if (!add_handshake(kCertificate, list.view(), &flight_)) [[unlikely]] return fail("out of memory", kAlertInternalError);
  }
  // ECDHE: our key, the shared secret
  uint8_t secret[48] = {}, point[sizeof ske_point_] = {}, shared[48] = {};
  uint32_t point_length = 32, shared_length = 32;
  bool agreed = false;
  if (ske_group_ == kGroupX25519) {
    if (!random_.fill(ByteView(secret, 32))) [[unlikely]] return fail("no random numbers", kAlertInternalError);
    crypto::x25519_public_key(secret, point);
    agreed = crypto::x25519_shared_secret(secret, ske_point_, shared);
  } else {
    const crypto::EcCurve curve = ske_group_ == kGroupP256 ? crypto::EcCurve::P256 : crypto::EcCurve::P384;
    point_length = crypto::ec_point_size(curve);
    shared_length = crypto::ec_field_size(curve);
    if (!crypto::ec_generate_private(curve, random_, secret) || !crypto::ec_public_key(curve, secret, point)) [[unlikely]]
      return fail("no random numbers", kAlertInternalError);
    agreed = crypto::ec_ecdh(curve, secret, ConstByteView(ske_point_, ske_point_length_), shared);
  }
  wipe_bytes(ByteView(secret));
  if (!agreed) [[unlikely]] return fail("the server's key exchange point is not valid", kAlertIllegalParameter);
  uint8_t exchange[1 + sizeof ske_point_];
  exchange[0] = static_cast<uint8_t>(point_length);
  ByteView(exchange).subview(1, point_length).copy_from(ConstByteView(point, point_length));
  if (!add_handshake(kClientKeyExchange, ConstByteView(exchange, 1 + point_length), &flight_)) [[unlikely]] return fail("out of memory", kAlertInternalError);
  // The master secret (the extended one's session hash ends with the ClientKeyExchange, RFC 7627 3)
  if (ems_) {
    uint8_t session_hash[crypto::kMaxHashSize];
    uint32_t length = 0;
    transcript_digest(session_hash, &length);
    prf(ConstByteView(shared, shared_length), "extended master secret", ConstByteView(session_hash, length), ConstByteView(), ByteView(master_));
  } else {
    prf(ConstByteView(shared, shared_length), "master secret", ConstByteView(client_random_), ConstByteView(server_random_), ByteView(master_));
  }
  wipe_bytes(ByteView(shared));
  if (scheme) {
    // CertificateVerify: a signature over the handshake messages so far (RFC 5246 7.4.8)
    const HashKind hash = scheme_hash(scheme);
    uint8_t digest[crypto::kMaxHashSize];
    crypto::hash(hash, transcript_.view(), digest);
    ByteBuffer signature(allocator_);
    if (!identity->sign_digest(scheme, ConstByteView(digest, crypto::hash_size(hash)), random_, &signature) || signature.size() > 0xFFFF) [[unlikely]]
      return fail("the client certificate's key could not sign", kAlertInternalError);
    ByteBuffer verify(allocator_);
    const uint8_t head[4] = {static_cast<uint8_t>(scheme >> 8), static_cast<uint8_t>(scheme), static_cast<uint8_t>(signature.size() >> 8),
                             static_cast<uint8_t>(signature.size())};
    if (!verify.append(ConstByteView(head)) || !verify.append(signature.view()) || !add_handshake(kCertificateVerify, verify.view(), &flight_)) [[unlikely]]
      return fail("out of memory", kAlertInternalError);
    client_certificate_sent_ = true;
  }
  if (!derive_keys()) [[unlikely]] return fail("bad keys", kAlertInternalError);
  const uint8_t ccs = 1;
  if (!send_record(kChangeCipherSpec, ConstByteView(&ccs, 1), &flight_)) [[unlikely]] return fail("out of memory", kAlertInternalError);
  write_epoch_ = 1;
  uint8_t verify_data[12];
  finished_data("client finished", verify_data);
  if (!add_handshake(kFinished, ConstByteView(verify_data), &flight_)) [[unlikely]] return fail("out of memory", kAlertInternalError);
  (void)transport_.send_datagram(scratch_.view());
  wait_ = Wait::ChangeCipherSpec;
  return true;
}

void DtlsClient::handle_handshake(ConstByteView record, bool* resent) {
  ByteReader r(record);
  while (r.remaining() && state_ != State::Failed) {
    const uint8_t type = r.u8();
    const uint32_t length = r.be16() << 8;
    const uint32_t full_length = length | r.u8();
    const uint16_t sequence = r.be16();
    const uint32_t offset = static_cast<uint32_t>(r.be16()) << 8;
    const uint32_t fragment_offset = offset | r.u8();
    const uint32_t fl = static_cast<uint32_t>(r.be16()) << 8;
    const uint32_t fragment_length = fl | r.u8();
    const ConstByteView fragment = r.take(fragment_length);
    if (!r.ok() || full_length > kMaxHandshakeMessage || fragment_offset > full_length || fragment_length > full_length - fragment_offset)
      [[unlikely]] {
      ++dropped_;
      return;
    }
    if (sequence < receive_message_seq_) {
      // the server repeats a flight: ours was lost
      if (!*resent && flight_.size()) {
        resend(now_ms_);
        *resent = true;
      }
      continue;
    }
    if (sequence > receive_message_seq_ || state_ != State::Handshaking) continue;   // (a later message: the server will send it again)
    if (!reassembling_ || fragment_type_ != type || fragment_length_ != full_length) {
      reassembly_.clear();
      have_.clear();
      if (!reassembly_.put_zeros(full_length) || !have_.put_zeros(full_length)) [[unlikely]] {
        (void)fail("out of memory", kAlertInternalError);
        return;
      }
      reassembling_ = true;
      fragment_type_ = type;
      fragment_length_ = full_length;
    }
    reassembly_.writable_view().subview(fragment_offset, fragment_length).copy_from(fragment);
    have_.writable_view().subview(fragment_offset, fragment_length).fill(1);
    bool whole = true;
    for (uint8_t b : have_.view()) whole &= b != 0;
    if (!whole) continue;
    reassembling_ = false;
    ++receive_message_seq_;
    ByteBuffer message(allocator_);
    if (!message.append(reassembly_.view())) [[unlikely]] {
      (void)fail("out of memory", kAlertInternalError);
      return;
    }
    if (!handle_message(type, sequence, message.view())) return;
  }
}

void DtlsClient::handle_record(uint8_t type, uint16_t epoch, uint64_t sequence, ConstByteView fragment, uint64_t now_ms, bool* resent) {
  ByteBuffer plain(allocator_);
  ConstByteView data = fragment;
  if (epoch == 1) {
    if (!read_.active || read_epoch_ != 1) {   // (before the server's CCS: a reordered record, dropped)
      ++dropped_;
      return;
    }
    if (!replay_check(sequence)) {
      ++replays_;
      return;
    }
    if (!open(type, config_.version, epoch, sequence, fragment, &plain)) {
      ++dropped_;
      return;
    }
    replay_accept(sequence);
    data = plain.view();
  } else if (epoch != 0) {
    ++dropped_;
    return;
  }
  switch (type) {
    case kHandshake:
      if (epoch == 0 && state_ == State::Established) {
        // the server repeats its flight: our Finished was lost
        if (!*resent) {
          resend(now_ms);
          *resent = true;
        }
        return;
      }
      if (state_ == State::Handshaking) handle_handshake(data, resent);
      return;
    case kChangeCipherSpec: {
      if (state_ != State::Handshaking || wait_ != Wait::ChangeCipherSpec || epoch != 0) return;   // (a repeat)
      if (config_.version == kDtls09) {
        ByteReader r(data);
        const uint8_t one = r.u8();
        const uint16_t seq = r.be16();
        if (!r.ok() || !r.at_end() || one != 1 || seq != receive_message_seq_) [[unlikely]] {
          (void)fail("malformed ChangeCipherSpec", kAlertUnexpectedMessage);
          return;
        }
        ++receive_message_seq_;
      } else if (data.size() != 1 || data[0] != 1) [[unlikely]] {
        (void)fail("malformed ChangeCipherSpec", kAlertUnexpectedMessage);
        return;
      }
      read_epoch_ = 1;
      wait_ = Wait::Finished;
      return;
    }
    case kAlert: {
      if (data.size() != 2) return;
      if (data[1] == kAlertCloseNotify) {
        if (state_ == State::Established) {
          state_ = State::Closed;
          wipe();
        }
        return;
      }
      if (data[0] == 2 && (epoch == 1 || state_ == State::Handshaking)) {
        failure_ = state_ == State::Handshaking ? "the server refused the DTLS handshake" : "the server sent a fatal DTLS alert";
        state_ = State::Failed;
        wipe();
      }
      return;
    }
    case kApplicationData:
      if (epoch == 1 && state_ == State::Established) transport_.deliver(data);
      return;
    default:
      ++dropped_;
      return;
  }
}

void DtlsClient::receive(ConstByteView datagram, uint64_t now_ms) {
  if (state_ != State::Handshaking && state_ != State::Established) return;
  ByteReader r(datagram);
  bool resent = false;
  now_ms_ = now_ms;
  while (r.remaining() >= kRecordHeader && (state_ == State::Handshaking || state_ == State::Established)) {
    const uint8_t type = r.u8();
    const uint16_t version = r.be16();
    const uint16_t epoch = r.be16();
    const uint64_t high = r.be16();
    const uint64_t sequence = high << 32 | r.be32();
    const uint16_t length = r.be16();
    const ConstByteView fragment = r.take(length);
    if (!r.ok()) [[unlikely]] {
      ++dropped_;
      return;
    }
    // (a HelloVerifyRequest may carry DTLS 1.0's version whatever is spoken)
    const bool version_ok = version == config_.version || (epoch == 0 && config_.version == kDtls12 && version == 0xFEFF);
    if (!version_ok) [[unlikely]] {
      ++dropped_;
      continue;
    }
    handle_record(type, epoch, sequence, fragment, now_ms, &resent);
  }
}

bool DtlsClient::send_application(ConstByteView data) {
  if (state_ != State::Established) return false;
  scratch_.clear();
  if (!seal(kApplicationData, data, write_sequence_[1]++, &scratch_)) [[unlikely]] return false;
  return transport_.send_datagram(scratch_.view());
}

void DtlsClient::close() {
  if (state_ == State::Established) {
    const uint8_t body[2] = {1, kAlertCloseNotify};
    scratch_.clear();
    if (seal(kAlert, ConstByteView(body), write_sequence_[1]++, &scratch_)) (void)transport_.send_datagram(scratch_.view());
  }
  if (state_ != State::Failed) state_ = State::Closed;
  wipe();
}

}  // namespace network::vpn::anyconnect
