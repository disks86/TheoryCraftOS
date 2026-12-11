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

#include "Network/Tls/DtlsClient.hpp"
#include "Network/Tls/TlsCertificate.hpp"
#include "Network/Tls/TlsWire.hpp"
#include "Utility/ByteStream.hpp"

namespace network {

using namespace tlswire;
using tls::AeadKind;
using tls::CipherSuite;

namespace {

constexpr uint16_t kDtls12 = 0xFEFD, kDtls10 = 0xFEFF;
constexpr uint8_t kHsHelloVerifyRequest = 3;
// The suites offered, best first: ECDHE with an AEAD (the TLS 1.2 ones TlsKeys knows).
constexpr uint16_t kSuites[] = {0xC02B, 0xC02F, 0xCCA9, 0xCCA8, 0xC02C, 0xC030};
constexpr uint16_t kGroups[] = {kGroupX25519, kGroupP256, kGroupP384};
constexpr uint16_t kSchemes[] = {kSigEcdsaP256, kSigEcdsaP384, kSigPssSha256, kSigPssSha384, kSigPssSha512, kSigPkcs1Sha256, kSigPkcs1Sha384, kSigPkcs1Sha512};

bool suite_offered(uint16_t id) {
  for (uint16_t s : kSuites)
    if (s == id) return true;
  return false;
}
bool group_offered(uint16_t id) {
  for (uint16_t g : kGroups)
    if (g == id) return true;
  return false;
}

void put48(uint8_t* out, uint64_t v) {
  for (int i = 0; i < 6; ++i) out[i] = static_cast<uint8_t>(v >> (40 - 8 * i));
}

}  // namespace

// A handshake message being put together from its fragments.
struct DtlsClient::Pending {
  explicit Pending(allocators::IAllocator& allocator) : body(allocator), have(allocator) {}
  uint16_t message_seq = 0;
  uint8_t type = 0;
  uint32_t length = 0, received = 0;
  ByteBuffer body, have;   // the bytes, and which of them came (one byte each)
};

struct DtlsClient::Handshake {
  explicit Handshake(allocators::IAllocator& allocator) : transcript(allocator), pending(allocator), cookie(allocator) {}
  ByteBuffer transcript;   // every handshake message but the first ClientHello and the HelloVerifyRequest, as if unfragmented
  List<UniquePointer<Pending>> pending;
  ByteBuffer cookie;
  uint8_t client_random[32] = {}, server_random[32] = {};
  uint32_t hello_verify_requests = 0;
  bool saw_certificate = false, saw_key_exchange = false, certificate_requested = false, server_ems = false;
  bool server_ccs = false;
  uint16_t group = 0;
  uint8_t server_public[tls::kMaxShareBytes] = {};
  uint32_t server_public_length = 0;
  uint8_t master[48] = {};
  ~Handshake() {
    for (uint8_t& b : master) b = 0;
  }
};

DtlsClient::DtlsClient(allocators::IAllocator& allocator, const TlsConfig& config, IDtlsTransport& transport, uint32_t max_datagram)
    : allocator_(allocator), config_(config), transport_(transport), max_datagram_(max_datagram < 256 ? 256 : max_datagram > 16384 ? 16384 : max_datagram),
      leaf_(allocator), incoming_(allocator), flight_(allocator) {}

DtlsClient::~DtlsClient() {
  write_gcm_ = crypto::AesGcm();
  read_gcm_ = crypto::AesGcm();
  write_chacha_.wipe();
  read_chacha_.wipe();
}

bool DtlsClient::fail(TlsError error, uint8_t alert) {
  if (state_ == State::Failed) return false;
  if (alert && state_ != State::Idle) {   // (a fatal alert, in the epoch now written: a courtesy, it may be lost)
    const uint8_t body[2] = {2, alert};
    ByteBuffer datagram(allocator_);
    if (emit_record(&datagram, tls::kAlert, write_epoch_ == 1, ConstByteView(body))) (void)flush_datagram(&datagram);
  }
  state_ = State::Failed;
  error_ = error;
  hs_ = UniquePointer<Handshake>();
  return false;
}

uint32_t DtlsClient::max_application_data() const {
  const uint32_t overhead = kRecordHeader + 8 + 16;
  return max_datagram_ > overhead ? max_datagram_ - overhead : 0;
}

bool DtlsClient::start(uint64_t now_ms) {
  if (state_ != State::Idle || !config_.random) [[unlikely]] return false;
  hs_ = UniquePointer<Handshake>::make(allocator_, allocator_);
  if (!hs_ || !config_.random->fill(ByteView(hs_->client_random))) [[unlikely]] return fail(TlsError::Internal, 0);
  state_ = State::WaitServerHello;
  if (!send_client_hello()) return false;
  timeout_ms_ = kInitialTimeoutMs;
  attempts_ = 0;
  return send_flight(now_ms);
}

bool DtlsClient::send_client_hello() {
  // RFC 6347 4.2.1 / RFC 5246 7.4.1.2: client_version, random, an empty session_id, the cookie, the suites, null compression, extensions.
  Handshake& h = *hs_;
  uint8_t buffer[1024];
  Writer w(buffer, sizeof buffer);
  w.u16(kDtls12);
  w.bytes(h.client_random, 32);
  w.u8(0);
  w.u8(static_cast<uint32_t>(h.cookie.size()));
  w.bytes(h.cookie.view().data(), static_cast<uint32_t>(h.cookie.size()));
  w.u16(sizeof kSuites);
  for (uint16_t s : kSuites) w.u16(s);
  w.u8(1);
  w.u8(0);
  const uint32_t extensions = w.mark16();
  if (config_.server_name && config_.server_name[0]) {
    const uint32_t n = length_of(config_.server_name);
    w.u16(kExtServerName);
    w.u16(n + 5);
    w.u16(n + 3);
    w.u8(0);
    w.u16(n);
    w.bytes(reinterpret_cast<const uint8_t*>(config_.server_name), n);   // (the name's characters as bytes: ASCII host names)
  }
  w.u16(kExtGroups);
  w.u16(2 + sizeof kGroups);
  w.u16(sizeof kGroups);
  for (uint16_t g : kGroups) w.u16(g);
  w.u16(kExtPointFormats);
  w.u16(2);
  w.u8(1);
  w.u8(0);
  w.u16(kExtSigAlgs);
  w.u16(2 + sizeof kSchemes);
  w.u16(sizeof kSchemes);
  for (uint16_t s : kSchemes) w.u16(s);
  w.u16(kExtEms);
  w.u16(0);
  w.u16(kExtRenegotiation);
  w.u16(1);
  w.u8(0);
  w.end16(extensions);
  if (!w.ok) [[unlikely]] return fail(TlsError::Internal, 0);
  // A new ClientHello starts the flight and the transcript over (the one answering a HelloVerifyRequest is the first in the Finished hash).
  flight_.clear();
  h.transcript.clear();
  return queue_message(kHsClientHello, ConstByteView(buffer, w.n), false);
}

bool DtlsClient::queue_message(uint8_t type, ConstByteView body, bool epoch1) {
  if (body.size() > kMaxHandshakeMessage) [[unlikely]] return fail(TlsError::Internal, 0);
  const uint32_t length = static_cast<uint32_t>(body.size());
  const uint16_t seq = send_message_seq_++;
  const uint8_t header[12] = {type, static_cast<uint8_t>(length >> 16), static_cast<uint8_t>(length >> 8), static_cast<uint8_t>(length), static_cast<uint8_t>(seq >> 8),
                              static_cast<uint8_t>(seq), 0, 0, 0, static_cast<uint8_t>(length >> 16), static_cast<uint8_t>(length >> 8), static_cast<uint8_t>(length)};
  const bool ok = hs_->transcript.append(ConstByteView(header)) && hs_->transcript.append(body) && flight_.put8(epoch1 ? 2 : 0) &&
                  flight_.put32(12 + length) && flight_.append(ConstByteView(header)) && flight_.append(body);
  if (!ok) [[unlikely]] return fail(TlsError::Internal, 0);
  return true;
}

bool DtlsClient::queue_change_cipher_spec() {
  if (!flight_.put8(1) || !flight_.put32(1) || !flight_.put8(1)) [[unlikely]] return fail(TlsError::Internal, 0);
  return true;
}

bool DtlsClient::seal(uint8_t type, uint16_t epoch, uint64_t sequence, ConstByteView plain, ByteBuffer* out) {
  uint8_t header[kRecordHeader] = {type, static_cast<uint8_t>(kDtls12 >> 8), static_cast<uint8_t>(kDtls12), static_cast<uint8_t>(epoch >> 8), static_cast<uint8_t>(epoch)};
  put48(header + 5, sequence);
  if (epoch == 0) {
    header[11] = static_cast<uint8_t>(plain.size() >> 8);
    header[12] = static_cast<uint8_t>(plain.size());
    return out->append(ConstByteView(header)) && out->append(plain);
  }
  // AEAD (RFC 5246 6.2.3.3 with the DTLS sequence number, RFC 6347 4.1.2.1): additional data epoch|seq|type|version|length.
  const bool gcm = suite_->aead != AeadKind::ChaCha20Poly1305;
  const uint32_t explicit_bytes = gcm ? 8 : 0;
  const uint64_t length = explicit_bytes + plain.size() + 16;
  header[11] = static_cast<uint8_t>(length >> 8);
  header[12] = static_cast<uint8_t>(length);
  uint8_t aad[13];
  ByteView(aad).first(8).copy_from(ConstByteView(header).subview(3, 8));
  aad[8] = type;
  aad[9] = header[1];
  aad[10] = header[2];
  aad[11] = static_cast<uint8_t>(plain.size() >> 8);
  aad[12] = static_cast<uint8_t>(plain.size());
  uint8_t nonce[12];
  if (gcm) {
    ByteView(nonce).first(4).copy_from(ConstByteView(write_iv_).first(4));
    ByteView(nonce).subview(4).copy_from(ConstByteView(header).subview(3, 8));
  } else {
    for (uint32_t i = 0; i < 12; ++i) nonce[i] = static_cast<uint8_t>(write_iv_[i] ^ (i >= 4 ? header[3 + i - 4] : 0));
  }
  const uint64_t at = out->size();
  if (!out->append(ConstByteView(header)) || (gcm && !out->append(ConstByteView(header).subview(3, 8))) || !out->append(plain) || !out->put_zeros(16)) [[unlikely]]
    return false;
  const ByteView data = out->writable_view().subview(at + kRecordHeader + explicit_bytes, plain.size());
  uint8_t tag[16];
  if (gcm) write_gcm_.seal(nonce, ConstByteView(aad), data, tag);
  else write_chacha_.seal(nonce, ConstByteView(aad), data, tag);
  out->writable_view().subview(at + kRecordHeader + explicit_bytes + plain.size(), 16).copy_from(ConstByteView(tag));
  return true;
}

bool DtlsClient::open(uint8_t type, uint16_t epoch, uint64_t sequence, ByteView fragment, ConstByteView* plain) {
  const bool gcm = suite_->aead != AeadKind::ChaCha20Poly1305;
  const uint32_t explicit_bytes = gcm ? 8 : 0;
  if (fragment.size() < explicit_bytes + 16) return false;
  const uint64_t length = fragment.size() - explicit_bytes - 16;
  uint8_t seq[8] = {static_cast<uint8_t>(epoch >> 8), static_cast<uint8_t>(epoch)};
  put48(seq + 2, sequence);
  const uint8_t aad[13] = {seq[0], seq[1], seq[2], seq[3], seq[4], seq[5], seq[6], seq[7], type, static_cast<uint8_t>(kDtls12 >> 8), static_cast<uint8_t>(kDtls12),
                           static_cast<uint8_t>(length >> 8), static_cast<uint8_t>(length)};
  uint8_t nonce[12];
  if (gcm) {
    ByteView(nonce).first(4).copy_from(ConstByteView(read_iv_).first(4));
    ByteView(nonce).subview(4).copy_from(fragment.first(8));   // (the explicit nonce as the server sent it)
  } else {
    for (uint32_t i = 0; i < 12; ++i) nonce[i] = static_cast<uint8_t>(read_iv_[i] ^ (i >= 4 ? seq[i - 4] : 0));
  }
  const ByteView data = fragment.subview(explicit_bytes, length);
  uint8_t tag[16];
  ByteView(tag).copy_from(fragment.subview(explicit_bytes + length, 16));
  const bool ok = gcm ? read_gcm_.open(nonce, ConstByteView(aad), data, tag) : read_chacha_.open(nonce, ConstByteView(aad), data, tag);
  if (!ok) return false;
  *plain = data;
  return true;
}

bool DtlsClient::replayed(uint64_t sequence) const {
  if (!read_any_ || sequence > read_highest_) return false;
  const uint64_t behind = read_highest_ - sequence;
  return behind >= 64 || ((read_window_ >> behind) & 1);
}

void DtlsClient::mark_received(uint64_t sequence) {
  if (!read_any_) {
    read_any_ = true;
    read_highest_ = sequence;
    read_window_ = 1;
    return;
  }
  if (sequence > read_highest_) {
    const uint64_t shift = sequence - read_highest_;
    read_window_ = shift >= 64 ? 1 : (read_window_ << shift) | 1;
    read_highest_ = sequence;
  } else {
    read_window_ |= uint64_t{1} << (read_highest_ - sequence);
  }
}

bool DtlsClient::flush_datagram(ByteBuffer* datagram) {
  if (datagram->size() == 0) return true;
  (void)transport_.dtls_send(datagram->view());   // (a refused datagram is lost: the timer sends the flight again)
  datagram->clear();
  return true;
}

bool DtlsClient::emit_record(ByteBuffer* datagram, uint8_t type, bool epoch1, ConstByteView plain) {
  const uint16_t epoch = epoch1 ? 1 : 0;
  const uint64_t size = kRecordHeader + plain.size() + (epoch1 ? 8 + 16 : 0);
  if (size > max_datagram_) [[unlikely]] return false;
  if (datagram->size() + size > max_datagram_ && !flush_datagram(datagram)) return false;
  if (write_sequence_[epoch] >= (uint64_t{1} << 48) - 1) [[unlikely]] return false;   // (the sequence numbers ran out: no renegotiation here)
  return seal(type, epoch, write_sequence_[epoch]++, plain, datagram);
}

bool DtlsClient::send_flight(uint64_t now_ms) {
  // Every message of the flight again, with new record sequence numbers, fragmented to fit (4.2.3); records share datagrams where they fit.
  ByteBuffer datagram(allocator_);
  ByteBuffer record(allocator_);
  ByteReader r(flight_.view());
  while (!r.at_end()) {
    const uint8_t kind = r.u8();
    const uint32_t length = r.le32();
    const ConstByteView message = r.take(length);
    if (!r.ok()) [[unlikely]] return fail(TlsError::Internal, 0);
    if (kind == 1) {
      if (!emit_record(&datagram, tls::kChangeCipherSpec, false, message)) return fail(TlsError::Internal, 0);
      continue;
    }
    const bool epoch1 = kind == 2;
    const uint32_t body_length = length - kHandshakeHeader;
    const uint32_t room = max_datagram_ - kRecordHeader - kHandshakeHeader - (epoch1 ? 24 : 0);
    uint32_t offset = 0;
    do {
      const uint32_t n = body_length - offset < room ? body_length - offset : room;
      record.clear();
      const uint8_t fragment_header[6] = {static_cast<uint8_t>(offset >> 16), static_cast<uint8_t>(offset >> 8), static_cast<uint8_t>(offset),
                                          static_cast<uint8_t>(n >> 16), static_cast<uint8_t>(n >> 8), static_cast<uint8_t>(n)};
      if (!record.append(message.first(6)) || !record.append(ConstByteView(fragment_header)) || !record.append(message.subview(kHandshakeHeader + offset, n)))
        [[unlikely]]
        return fail(TlsError::Internal, 0);
      if (!emit_record(&datagram, tls::kHandshake, epoch1, record.view())) return fail(TlsError::Internal, 0);
      offset += n;
    } while (offset < body_length);
  }
  if (!flush_datagram(&datagram)) return false;
  timer_due_ms_ = now_ms + timeout_ms_;
  return true;
}

bool DtlsClient::poll(uint64_t now_ms) {
  if (state_ == State::Failed) return false;
  if (state_ == State::Open || state_ == State::Closed || state_ == State::Idle || now_ms < timer_due_ms_) return true;
  // 4.2.4.1: the flight again, the timer doubled; after kMaxRetransmits the server is taken to be gone.
  if (++attempts_ > kMaxRetransmits) return fail(TlsError::Timeout, 0);
  timeout_ms_ = timeout_ms_ * 2 > kMaxTimeoutMs ? kMaxTimeoutMs : timeout_ms_ * 2;
  ++retransmissions_;
  return send_flight(now_ms);
}

bool DtlsClient::receive(ConstByteView datagram, uint64_t now_ms) {
  if (state_ == State::Failed) return false;
  if (state_ == State::Idle || state_ == State::Closed) return true;
  // Records one after another (4.1); a datagram that does not parse is dropped from where it stops making sense.
  ByteReader r(datagram);
  uint8_t copy[16384 + 2048];
  while (r.remaining() >= kRecordHeader) {
    const uint8_t type = r.u8();
    const uint16_t version = r.be16();
    const uint16_t epoch = r.be16();
    const uint64_t sequence = uint64_t{r.be16()} << 32 | r.be32();
    const uint16_t length = r.be16();
    const ConstByteView fragment = r.take(length);
    if (!r.ok() || length > sizeof copy) return true;
    if (version != kDtls12 && !(version == kDtls10 && epoch == 0)) continue;   // (the HelloVerifyRequest may carry 1.0, 4.2.1)
    const ByteView buffer = ByteView(copy).first(length);
    buffer.copy_from(fragment);
    if (!handle_record(type, epoch, sequence, buffer, now_ms)) return false;
    if (state_ == State::Failed || state_ == State::Closed) break;
  }
  return state_ != State::Failed;
}

bool DtlsClient::handle_record(uint8_t type, uint16_t epoch, uint64_t sequence, ByteView fragment, uint64_t now_ms) {
  if (epoch != read_epoch_) {
    // An epoch-0 handshake record after the server's ChangeCipherSpec, or before ours was answered: its earlier flight again, which means
    // ours was lost (4.2.4): sent again, at most once per timer interval.
    if (epoch < read_epoch_ && type == tls::kHandshake && hs_ && !flight_.view().empty() && now_ms - last_resend_ms_ >= timeout_ms_ / 2) {
      last_resend_ms_ = now_ms;
      ++retransmissions_;
      return send_flight(now_ms);
    }
    return true;   // (a later epoch before its ChangeCipherSpec: dropped, the server sends it again)
  }
  if (replayed(sequence)) return true;
  ConstByteView plain = fragment;
  if (epoch == 1 && !open(type, epoch, sequence, fragment, &plain)) return true;   // (4.1.2.7: dropped silently)
  mark_received(sequence);
  switch (type) {
    case tls::kHandshake: return handle_handshake_fragment(plain, now_ms);
    case tls::kChangeCipherSpec:
      if (plain.size() != 1 || plain[0] != 1) [[unlikely]] return fail(TlsError::Protocol, kAlertDecode);
      if (state_ != State::WaitFinished || !keys_ready_ || epoch != 0) return true;   // (early or repeated: ignored)
      read_epoch_ = 1;
      read_any_ = false;
      hs_->server_ccs = true;
      return true;
    case tls::kAlert: {
      if (plain.size() != 2) [[unlikely]] return fail(TlsError::Protocol, kAlertDecode);
      alert_received_ = plain[1];
      if (plain[1] == kAlertCloseNotify) {
        state_ = State::Closed;
        return true;
      }
      if (plain[0] == 2) return fail(TlsError::Alert, 0);
      return true;
    }
    case tls::kApplicationData:
      if (state_ != State::Open) return true;
      if (incoming_.size() - incoming_read_ + plain.size() > kMaxIncoming) return true;   // (not taken: dropped, as a lost datagram)
      if (!incoming_.put32(static_cast<uint32_t>(plain.size())) || !incoming_.append(plain)) [[unlikely]] return fail(TlsError::Internal, 0);
      return true;
    default: return true;
  }
}

bool DtlsClient::handle_handshake_fragment(ConstByteView data, uint64_t now_ms) {
  if (!hs_) return true;   // (the handshake is over: a retransmitted Finished, nothing to do)
  ByteReader r(data);
  while (!r.at_end()) {
    const uint8_t type = r.u8();
    const uint32_t length = uint32_t{r.u8()} << 16 | r.be16();
    const uint16_t message_seq = r.be16();
    const uint32_t offset = uint32_t{r.u8()} << 16 | r.be16();
    const uint32_t fragment_length = uint32_t{r.u8()} << 16 | r.be16();
    const ConstByteView bytes = r.take(fragment_length);
    if (!r.ok() || length > kMaxHandshakeMessage || offset > length || fragment_length > length - offset) [[unlikely]] return fail(TlsError::Protocol, kAlertDecode);
    if (message_seq < receive_message_seq_) {   // (a message of the server's previous flight again: ours was lost)
      if (!flight_.view().empty() && now_ms - last_resend_ms_ >= timeout_ms_ / 2) {
        last_resend_ms_ = now_ms;
        ++retransmissions_;
        if (!send_flight(now_ms)) return false;
      }
      continue;
    }
    if (static_cast<uint16_t>(message_seq - receive_message_seq_) >= kMaxPendingMessages) continue;   // (too far ahead: dropped, it comes again)
    Pending* pending = nullptr;
    for (UniquePointer<Pending>& p : hs_->pending)
      if (p->message_seq == message_seq) pending = p.get();
    if (!pending) {
      UniquePointer<Pending> p = UniquePointer<Pending>::make(allocator_, allocator_);
      if (!p || !p->body.put_zeros(length) || !p->have.put_zeros(length) || !hs_->pending.push_back(util::move(p))) [[unlikely]] return fail(TlsError::Internal, 0);
      pending = hs_->pending[hs_->pending.count() - 1].get();
      pending->message_seq = message_seq;
      pending->type = type;
      pending->length = length;
    }
    if (pending->type != type || pending->length != length) [[unlikely]] return fail(TlsError::Protocol, kAlertIllegalParameter);
    const ByteView body = pending->body.writable_view().subview(offset, fragment_length);
    const ByteView have = pending->have.writable_view().subview(offset, fragment_length);
    for (uint64_t i = 0; i < fragment_length; ++i) {
      pending->received += have[i] == 0;
      have[i] = 1;
      body[i] = bytes[i];
    }
  }
  // The messages that are whole, in order.
  for (;;) {
    Pending* next = nullptr;
    uint64_t index = 0;
    for (uint64_t i = 0; i < hs_->pending.count(); ++i)
      if (hs_->pending[i]->message_seq == receive_message_seq_) next = hs_->pending[i].get(), index = i;
    if (!next || next->received != next->length) return true;
    UniquePointer<Pending> taken = util::move(hs_->pending[index]);
    (void)hs_->pending.remove_at(index);
    ++receive_message_seq_;
    const uint8_t header[12] = {taken->type, static_cast<uint8_t>(taken->length >> 16), static_cast<uint8_t>(taken->length >> 8), static_cast<uint8_t>(taken->length),
                                static_cast<uint8_t>(taken->message_seq >> 8), static_cast<uint8_t>(taken->message_seq), 0, 0, 0,
                                static_cast<uint8_t>(taken->length >> 16), static_cast<uint8_t>(taken->length >> 8), static_cast<uint8_t>(taken->length)};
    ByteBuffer whole(allocator_);
    if (!whole.append(ConstByteView(header)) || !whole.append(taken->body.view())) [[unlikely]] return fail(TlsError::Internal, 0);
    if (!handle_message(taken->type, taken->body.view(), whole.view(), now_ms)) return false;
    if (!hs_) return true;
  }
}

bool DtlsClient::handle_message(uint8_t type, ConstByteView body, ConstByteView whole, uint64_t now_ms) {
  // The order of RFC 5246 7.3: HelloVerifyRequest or ServerHello, Certificate, ServerKeyExchange, CertificateRequest, ServerHelloDone;
  // after ours, Finished.
  if (type == kHsHelloVerifyRequest) {
    if (state_ != State::WaitServerHello) [[unlikely]] return fail(TlsError::Protocol, kAlertUnexpected);
    return on_hello_verify_request(body, now_ms);
  }
  if (type == kHsFinished) {
    if (state_ != State::WaitFinished || !hs_->server_ccs) [[unlikely]] return fail(TlsError::Protocol, kAlertUnexpected);
    return on_finished(body);
  }
  if (!hs_->transcript.append(whole)) [[unlikely]] return fail(TlsError::Internal, 0);
  switch (type) {
    case kHsServerHello:
      if (state_ != State::WaitServerHello) [[unlikely]] return fail(TlsError::Protocol, kAlertUnexpected);
      return on_server_hello(body);
    case kHsCertificate:
      if (state_ != State::WaitServerHelloDone || hs_->saw_certificate || suite_->anonymous()) [[unlikely]] return fail(TlsError::Protocol, kAlertUnexpected);
      return on_certificate(body);
    case kHsServerKeyExchange:
      if (state_ != State::WaitServerHelloDone || !hs_->saw_certificate || hs_->saw_key_exchange) [[unlikely]] return fail(TlsError::Protocol, kAlertUnexpected);
      return on_server_key_exchange(body);
    case kHsCertificateRequest:
      if (state_ != State::WaitServerHelloDone || !hs_->saw_key_exchange) [[unlikely]] return fail(TlsError::Protocol, kAlertUnexpected);
      hs_->certificate_requested = true;
      return true;
    case kHsServerHelloDone:
      if (state_ != State::WaitServerHelloDone || !hs_->saw_key_exchange || !body.empty()) [[unlikely]] return fail(TlsError::Protocol, kAlertUnexpected);
      return on_server_hello_done(now_ms);
    default: return fail(TlsError::Protocol, kAlertUnexpected);
  }
}

bool DtlsClient::on_hello_verify_request(ConstByteView body, uint64_t now_ms) {
  // 4.2.1: server_version, cookie<0..2^8-1>; the ClientHello is sent again with it (message_seq goes on), the timer starts over.
  ByteReader r(body);
  const uint16_t version = r.be16();
  const uint8_t length = r.u8();
  const ConstByteView cookie = r.take(length);
  if (!r.ok() || !r.at_end() || (version != kDtls12 && version != kDtls10)) [[unlikely]] return fail(TlsError::Protocol, kAlertIllegalParameter);
  if (++hs_->hello_verify_requests > 3) [[unlikely]] return fail(TlsError::Protocol, kAlertUnexpected);
  hs_->cookie.clear();
  if (!hs_->cookie.append(cookie)) [[unlikely]] return fail(TlsError::Internal, 0);
  if (!send_client_hello()) return false;
  timeout_ms_ = kInitialTimeoutMs;
  attempts_ = 0;
  return send_flight(now_ms);
}

bool DtlsClient::on_server_hello(ConstByteView body) {
  Reader r(body);
  const uint16_t version = r.u16();
  const ConstByteView random = r.take(32);
  const uint8_t session_length = r.u8();
  r.take(session_length);
  const uint16_t suite = r.u16();
  const uint8_t compression = r.u8();
  if (!r.ok || session_length > 32) [[unlikely]] return fail(TlsError::Protocol, kAlertDecode);
  if (version != kDtls12) [[unlikely]] return fail(TlsError::Unsupported, kAlertProtocolVersion);
  const CipherSuite* s = tls::find_suite(suite);
  if (!suite_offered(suite) || !s || s->tls13 || s->cbc() || s->kx != tls::SuiteKx::Ecdhe || compression != 0) [[unlikely]]
    return fail(TlsError::Unsupported, kAlertHandshakeFailure);
  if (r.n) {
    const uint16_t total = r.u16();
    Reader e(r.take(total));
    if (!r.done()) [[unlikely]] return fail(TlsError::Protocol, kAlertDecode);
    while (e.n) {
      const uint16_t type = e.u16();
      const uint16_t length = e.u16();
      const ConstByteView data = e.take(length);
      if (!e.ok) [[unlikely]] return fail(TlsError::Protocol, kAlertDecode);
      if (type == kExtEms) {
        if (length) [[unlikely]] return fail(TlsError::Protocol, kAlertDecode);
        hs_->server_ems = true;
      } else if (type == kExtRenegotiation) {
        if (length != 1 || data[0] != 0) [[unlikely]] return fail(TlsError::Protocol, kAlertHandshakeFailure);
      } else if (type != kExtPointFormats && type != kExtServerName) [[unlikely]] {
        return fail(TlsError::Protocol, kAlertUnsupportedExtension);   // (nothing else was offered)
      }
    }
  }
  if (config_.require_extended_master_secret && !hs_->server_ems) [[unlikely]] return fail(TlsError::Unsupported, kAlertHandshakeFailure);
  ByteView(hs_->server_random).copy_from(random);
  suite_ = s;
  ems_ = hs_->server_ems;
  state_ = State::WaitServerHelloDone;
  // The server's flight answers ours: the timer stops until the next flight of ours.
  flight_.clear();
  return true;
}

bool DtlsClient::on_certificate(ConstByteView body) {
  tls::CertificateProblem problem;
  leaf_.clear();
  if (!tls::check_server_certificate(allocator_, config_, config_.server_ipv4, body, false, suite_->auth, &leaf_, &problem)) {
    cert_status_ = problem.status;
    return fail(problem.error, problem.alert);
  }
  hs_->saw_certificate = true;
  return true;
}

bool DtlsClient::on_server_key_exchange(ConstByteView body) {
  // ServerECDHParams (RFC 8422 5.4): named_curve, the point; signed with the certificate's key over both randoms and the params.
  Reader r(body);
  const uint8_t curve_type = r.u8();
  const uint16_t group = r.u16();
  const uint8_t point_length = r.u8();
  const ConstByteView point = r.take(point_length);
  const tls::GroupInfo* info = tls::find_group(group);
  if (!r.ok || curve_type != 3 || !group_offered(group) || !info || !info->tls12_ecdhe) [[unlikely]] return fail(TlsError::Unsupported, kAlertHandshakeFailure);
  if (point_length != tls::group_share_bytes(*info)) [[unlikely]] return fail(TlsError::Protocol, kAlertIllegalParameter);
  const uint32_t params_length = static_cast<uint32_t>(body.size() - r.n);
  const uint16_t scheme = r.u16();
  const uint16_t signature_length = r.u16();
  const ConstByteView signature = r.take(signature_length);
  if (!r.done()) [[unlikely]] return fail(TlsError::Protocol, kAlertDecode);
  ByteBuffer content(allocator_);
  if (!content.append(ConstByteView(hs_->client_random)) || !content.append(ConstByteView(hs_->server_random)) || !content.append(body.first(params_length))) [[unlikely]]
    return fail(TlsError::Internal, 0);
  if (!tls::verify_leaf_signature(leaf_.view(), scheme, content.view(), signature, false)) {
    cert_status_ = crypto::CertStatus::BadSignature;
    return fail(TlsError::Certificate, kAlertDecrypt);
  }
  hs_->group = group;
  hs_->server_public_length = point_length;
  ByteView(hs_->server_public).first(point_length).copy_from(point);
  hs_->saw_key_exchange = true;
  return true;
}

bool DtlsClient::derive_keys() {
  // RFC 5246 6.3: key_block = PRF(master, "key expansion", server_random | client_random): client key, server key, client IV, server IV.
  const AeadKind kind = suite_->aead;
  const uint32_t key_length = tls::aead_key_size(kind);
  const uint32_t iv_length = kind == AeadKind::ChaCha20Poly1305 ? 12 : 4;
  uint8_t block[2 * 32 + 2 * 12];
  const ByteView key_block = ByteView(block).first(2 * key_length + 2 * iv_length);
  tls::tls12_prf(suite_->hash, ConstByteView(hs_->master), "key expansion", ConstByteView(hs_->server_random), ConstByteView(hs_->client_random), key_block);
  const ConstByteView client_key = key_block.first(key_length), server_key = key_block.subview(key_length, key_length);
  ByteView(write_iv_).first(iv_length).copy_from(key_block.subview(2 * key_length, iv_length));
  ByteView(read_iv_).first(iv_length).copy_from(key_block.subview(2 * key_length + iv_length, iv_length));
  bool ok;
  if (kind == AeadKind::ChaCha20Poly1305) ok = write_chacha_.set_key(client_key) && read_chacha_.set_key(server_key);
  else ok = write_gcm_.set_key(client_key) && read_gcm_.set_key(server_key);
  key_block.fill(0);
  keys_ready_ = ok;
  return ok;
}

bool DtlsClient::on_server_hello_done(uint64_t now_ms) {
  Handshake& h = *hs_;
  // The client's key share in the server's group, and the premaster secret (the shared X coordinate, RFC 8422 5.10).
  tls::KeyShare share;
  if (!share.generate(h.group, *config_.random, allocator_)) [[unlikely]] return fail(TlsError::Internal, 0);
  uint8_t premaster[tls::kMaxGroupSecretBytes];
  uint32_t premaster_length = 0;
  if (!share.shared_secret(ConstByteView(h.server_public).first(h.server_public_length), allocator_, ByteView(premaster), &premaster_length)) [[unlikely]]
    return fail(TlsError::Protocol, kAlertIllegalParameter);
  send_message_seq_ = static_cast<uint16_t>(send_message_seq_);   // (continues after the ClientHello)
  if (h.certificate_requested && !queue_message(kHsCertificate, ConstByteView(reinterpret_cast<const uint8_t*>("\0\0\0"), 3), false)) return false;
  const ConstByteView pub = share.public_value();
  ByteBuffer cke(allocator_);
  if (!cke.put8(static_cast<uint8_t>(pub.size())) || !cke.append(pub) || !queue_message(kHsClientKeyExchange, cke.view(), false)) [[unlikely]]
    return fail(TlsError::Internal, 0);
  // The master secret: RFC 7627's over the session hash (the transcript through the ClientKeyExchange), else RFC 5246's.
  const ConstByteView pre(premaster, premaster_length);
  if (ems_) {
    uint8_t session_hash[64];
    crypto::hash(suite_->hash, h.transcript.view(), session_hash);
    tls::tls12_prf(suite_->hash, pre, "extended master secret", ConstByteView(session_hash).first(crypto::hash_size(suite_->hash)), ConstByteView(), ByteView(h.master));
  } else {
    tls::tls12_prf(suite_->hash, pre, "master secret", ConstByteView(h.client_random), ConstByteView(h.server_random), ByteView(h.master));
  }
  ByteView(premaster).fill(0);
  if (!derive_keys()) [[unlikely]] return fail(TlsError::Internal, 0);
  // Finished: PRF(master, "client finished", Hash(transcript)), after ChangeCipherSpec in epoch 1.
  uint8_t transcript_hash[64], verify[12];
  crypto::hash(suite_->hash, h.transcript.view(), transcript_hash);
  tls::tls12_prf(suite_->hash, ConstByteView(h.master), "client finished", ConstByteView(transcript_hash).first(crypto::hash_size(suite_->hash)), ConstByteView(), ByteView(verify));
  if (!queue_change_cipher_spec() || !queue_message(kHsFinished, ConstByteView(verify), true)) return false;
  write_epoch_ = 1;
  state_ = State::WaitFinished;
  timeout_ms_ = kInitialTimeoutMs;
  attempts_ = 0;
  return send_flight(now_ms);
}

bool DtlsClient::on_finished(ConstByteView body) {
  uint8_t transcript_hash[64], expected[12];
  crypto::hash(suite_->hash, hs_->transcript.view(), transcript_hash);
  tls::tls12_prf(suite_->hash, ConstByteView(hs_->master), "server finished", ConstByteView(transcript_hash).first(crypto::hash_size(suite_->hash)), ConstByteView(),
                 ByteView(expected));
  if (body.size() != 12 || !crypto::equal_constant_time(body.data(), expected, 12)) [[unlikely]] return fail(TlsError::Protocol, kAlertDecrypt);
  state_ = State::Open;
  hs_ = UniquePointer<Handshake>();
  flight_.clear();
  return true;
}

bool DtlsClient::send(ConstByteView data) {
  if (state_ != State::Open || data.size() > max_application_data()) [[unlikely]] return false;
  ByteBuffer datagram(allocator_);
  if (!emit_record(&datagram, tls::kApplicationData, true, data)) [[unlikely]] return false;
  return transport_.dtls_send(datagram.view());
}

bool DtlsClient::take(ByteBuffer* out) {
  if (incoming_read_ >= incoming_.size()) return false;
  ByteReader r(incoming_.view().subview(incoming_read_));
  const uint32_t length = r.le32();
  const ConstByteView data = r.take(length);
  if (!r.ok() || !out->append(data)) [[unlikely]] return false;
  incoming_read_ += 4u + length;
  if (incoming_read_ == incoming_.size()) {
    incoming_.clear();
    incoming_read_ = 0;
  }
  return true;
}

void DtlsClient::close() {
  if (state_ == State::Open) {
    const uint8_t body[2] = {1, kAlertCloseNotify};
    ByteBuffer datagram(allocator_);
    if (emit_record(&datagram, tls::kAlert, true, ConstByteView(body))) (void)flush_datagram(&datagram);
  }
  if (state_ != State::Failed) state_ = State::Closed;
  hs_ = UniquePointer<Handshake>();
}

}  // namespace network
