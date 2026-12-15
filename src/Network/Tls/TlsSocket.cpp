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

#include "Network/Tls/TlsSocket.hpp"
#include "Network/Tls/TlsSession.hpp"
#include "Crypto/BigInt.hpp"
#include "Crypto/Ecc.hpp"
#include "Network/Tls/TlsCertificate.hpp"
#include "Network/Tls/TlsClientKey.hpp"
#include "Network/Tls/TlsWire.hpp"

namespace network {

using namespace crypto;
using namespace tls;

using namespace tlswire;

namespace {
// Appends a big-endian 16-bit value (ByteBuffer::put16 is little-endian).
bool put_be16(ByteBuffer& b, uint32_t v) { return b.put8(static_cast<uint8_t>(v >> 8)) && b.put8(static_cast<uint8_t>(v)); }
}  // namespace

// The largest public point of the curves spoken (P-521: 1 + 2 * 66).
constexpr uint32_t kMaxPoint = 133;
// Finite-field Diffie-Hellman (DH_anon, DHE_RSA): the largest prime taken (8192 bits), and the length of this end's private exponent (512 bits: twice the
// strength of the largest groups, as RFC 7919 5.2 and NIST SP 800-56A ask, short enough to keep the exponentiation quick).
constexpr uint32_t kMaxDhBytes = 1024, kDhExponentBytes = 64;
static_assert(kMaxDhBytes <= 4 * 258, "MontRsaPrime holds the largest prime");

namespace {
// Clears secret bytes (volatile, so that the stores are not left out as dead).
void wipe(ByteView bytes) {
  for (uint8_t& b : bytes) *static_cast<volatile uint8_t*>(&b) = 0;
}
template <uint32_t N>
void wipe(crypto::BigNum<N>& n) {
  for (uint32_t& limb : n.w) *static_cast<volatile uint32_t*>(&limb) = 0;
}
// A big-endian number without its leading zero bytes.
ConstByteView trim_zeros(ConstByteView v) {
  uint64_t i = 0;
  while (i < v.size() && v[i] == 0) ++i;
  return v.subview(i);
}
// The size of a big-endian number without leading zeros, in bits.
uint32_t bit_length(ConstByteView v) {
  if (v.empty()) return 0;
  return static_cast<uint32_t>((v.size() - 1) * 8) + (32 - static_cast<uint32_t>(__builtin_clz(uint32_t{v[0]})));
}
// 1 < x < p - 1 for big-endian x and an odd p, both without leading zeros: a Diffie-Hellman generator, public value or shared secret that is
// none of 0, 1 and p - 1 (RFC 7919 5.1, NIST SP 800-56A 5.6.2.3.1), whose subgroups have one or two elements. (Public values: no secret in it,
// except for the shared secret, of which only whether it is degenerate is learnt.)
bool dh_value_ok(ConstByteView x, ConstByteView p) {
  if (x.empty() || (x.size() == 1 && x[0] <= 1)) return false;
  if (x.size() != p.size()) return x.size() < p.size();
  for (uint64_t i = 0; i + 1 < p.size(); ++i)
    if (x[i] != p[i]) return x[i] < p[i];
  return x[x.size() - 1] + 1 < p[p.size() - 1];   // (p is odd: p - 1 differs from it in the last byte only)
}
// The Montgomery arithmetic of exponentiations modulo a prime of up to 8192 bits, and the secret exponent: kilobytes, kept off the stack.
struct DhWork {
  crypto::MontRsaPrime mont;
  crypto::MontRsaPrime::Num value, value_mont, power, plain;
  uint8_t exponent[kDhExponentBytes] = {};
  ~DhWork() {
    wipe(ByteView(exponent));
    wipe(power);
    wipe(plain);
  }
  // base^exponent mod p into `out` (p's length, big-endian). `base` is below p.
  [[nodiscard]] bool power_of(ConstByteView base, ByteView out) {
    if (!mont.load(base, &value)) [[unlikely]] return false;
    mont.to_mont(value, &value_mont);
    mont.pow_secret(value_mont, ConstByteView(exponent), &power);
    mont.from_mont(power, &plain);
    return mont.store(plain, out);
  }
};
}  // namespace

struct TlsSocket::Handshake {
  using Share = tls::KeyShare;
  Handshake(allocators::IAllocator& a) : t256(HashKind::Sha256), t384(HashKind::Sha384), leaf(a) {}
  ~Handshake() {
    // wipe the secrets
    for (Share& s : shares) s.wipe();
    for (uint8_t& b : handshake_secret) b = 0;
    for (uint8_t& b : master_secret) b = 0;
    for (uint8_t& b : client_hs_secret) b = 0;
    for (uint8_t& b : server_hs_secret) b = 0;
  }
  Hasher t256, t384;
  uint8_t client_random[32] = {}, server_random[32] = {}, session_id[32] = {};
  Share shares[3];
  uint32_t share_count = 0;
  uint8_t cookie[256] = {};
  uint32_t cookie_length = 0;
  bool retried = false;
  uint16_t selected_group = 0;
  // the cipher suites the ClientHello offered (a server may only pick one of them, RFC 5246 7.4.1.3, RFC 8446 4.1.3)
  uint16_t offered_suites[48] = {};
  uint32_t offered_suite_count = 0;
  bool cert_requested = false;
  // what the CertificateRequest said: its context (TLS 1.3) and the signature schemes the server takes (big-endian u16 list)
  uint8_t request_context[255] = {};
  uint32_t request_context_length = 0;
  uint8_t request_schemes[128] = {};
  uint32_t request_schemes_length = 0;
  bool saw_certificate = false;
  bool sent_ccs = false;
  // resumption: the ticket taken from the cache, whether it was offered and whether the server took it
  TlsTicket ticket;
  bool have_ticket = false, psk_offered = false, psk_accepted = false;
  // TLS 1.2 resumption: the session taken from the cache and offered (by its session ID, or by its ticket with a random session ID, RFC 5077 3.4)
  TlsTicket session12;
  bool have_session12 = false;
  uint8_t session_id_length = 32;   // how much of session_id the ClientHello carried
  bool abbreviated = false;         // the server resumed it (RFC 5246 7.3): its ChangeCipherSpec and Finished come first
  bool ticket_offered = false;      // the ClientHello had the session_ticket extension
  bool expect_ticket = false;       // the ServerHello had it: a NewSessionTicket comes before the server's ChangeCipherSpec (RFC 5077 3.3)
  bool got_ticket = false;
  TlsTicket new_ticket;             // the ticket the server sent, kept until its Finished checks out
  uint8_t server_session_id[32] = {};
  uint8_t server_session_id_length = 0;   // the ServerHello's session ID, when it is one the server gave the new session
  // TLS 1.3
  uint8_t handshake_secret[48] = {}, master_secret[48] = {}, client_hs_secret[48] = {}, server_hs_secret[48] = {};
  // TLS 1.2
  uint8_t ske_pub[kMaxPoint] = {};
  uint32_t ske_pub_length = 0;
  uint16_t ske_group = 0;
  uint16_t ske_scheme = 0;
  uint8_t ske_params[2 + 1 + kMaxPoint] = {};
  uint32_t ske_params_length = 0;
  uint8_t ske_signature[600] = {};
  uint32_t ske_signature_length = 0;
  // TLS 1.2 finite-field Diffie-Hellman (DH_anon, DHE_RSA): the server's prime, generator and public value, big-endian without leading zeros
  uint8_t dh_p[kMaxDhBytes] = {}, dh_g[kMaxDhBytes] = {}, dh_ys[kMaxDhBytes] = {};
  uint32_t dh_p_length = 0, dh_g_length = 0, dh_ys_length = 0;
  ByteBuffer leaf;   // the server's certificate
};

TlsSocket::TlsSocket(INetworkStack& stack, allocators::IAllocator& allocator, const TlsConfig& config, SharedPointer<ITcpSocket> inner)
    : stack_(stack), allocator_(allocator), config_(config), inner_(static_cast<SharedPointer<ITcpSocket>&&>(inner)), server_certificate_(allocator), presented_chain_(allocator), server_chain_(allocator), handshake_data_(allocator), in_(allocator), out_(allocator) {
  uint32_t n = 0;
  for (; config.server_name && config.server_name[n] && n + 1 < sizeof server_name_; ++n) server_name_[n] = config.server_name[n];
  server_name_[n] = 0;
  n = 0;
  for (; config.session_name && config.session_name[n] && n + 1 < sizeof session_name_; ++n) session_name_[n] = config.session_name[n];
  session_name_[n] = 0;
  n = 0;
  for (; config.alpn && config.alpn[n] && n + 1 < sizeof alpn_; ++n) alpn_[n] = config.alpn[n];
  alpn_[n] = 0;
  config_.server_name = server_name_[0] ? server_name_ : nullptr;
  config_.session_name = session_name_[0] ? session_name_ : nullptr;
  config_.alpn = alpn_[0] ? alpn_ : nullptr;
  if (config_.anonymous) config_.allow_tls13 = false;   // (TLS 1.3 has no anonymous key exchange)
  if (inner_) {
    state_ = St::Connecting;
    started_ms_ = stack_.now_ms();
  }
}

TlsSocket::~TlsSocket() {
  if (state_ == St::Open && !sent_close_) close();
  for (uint8_t& b : resumption_master_) b = 0;
  for (uint8_t& b : client_traffic_secret_) b = 0;
  for (uint8_t& b : server_traffic_secret_) b = 0;
  for (uint8_t& b : export_secret_) b = 0;
}

bool TlsSocket::export_keying_material(StringView label, ConstByteView context, bool use_context, ByteView out) const {
  kernel::ScopedRecursiveMutex lock(lock_);
  if (!have_export_ || !suite_) [[unlikely]] return false;
  if (tls13_) return tls::tls13_export(suite_->hash, ConstByteView(export_secret_, hash_size(suite_->hash)), label, use_context ? context : ConstByteView(), out);
  return tls::tls12_export(suite_->hash, ConstByteView(export_secret_, 48), ConstByteView(export_randoms_, 32), ConstByteView(export_randoms_ + 32, 32), label, context, use_context, out);
}

// ------------------------------------------------------------------------------------------------ ITcpSocket

bool TlsSocket::connect_ip(const IpAddress& address, uint16_t port) {
  kernel::ScopedRecursiveMutex lock(lock_);
  if (state_ != St::Idle || inner_) return false;
  inner_ = stack_.tcp_open();
  if (!inner_ || !inner_->connect_ip(address, port)) {
    inner_ = SharedPointer<ITcpSocket>();
    return false;
  }
  if (!address.v6 && config_.server_ipv4 == 0) config_.server_ipv4 = address.ipv4.value();
  if (address.v6 && config_.server_ipv4 == 0 && !config_.has_server_ipv6) {
    config_.has_server_ipv6 = true;
    config_.server_ipv6 = address.ipv6;
  }
  state_ = St::Connecting;
  started_ms_ = stack_.now_ms();
  return true;
}

TcpState TlsSocket::state() const {
  kernel::ScopedRecursiveMutex lock(lock_);
  const_cast<TlsSocket*>(this)->pump();
  if (!inner_) return TcpState::Closed;
  if (state_ == St::Failed) return TcpState::Closed;
  const TcpState s = inner_->state();
  if (!handshake_complete() && s == TcpState::Established) return TcpState::SynSent;   // not usable yet
  return s;
}

bool TlsSocket::is_connected() const {
  kernel::ScopedRecursiveMutex lock(lock_);
  const_cast<TlsSocket*>(this)->pump();
  return state_ == St::Open;
}

bool TlsSocket::failed() const {
  kernel::ScopedRecursiveMutex lock(lock_);
  const_cast<TlsSocket*>(this)->pump();
  return state_ == St::Failed || (inner_ && inner_->failed());
}

bool TlsSocket::peer_closed() const {
  kernel::ScopedRecursiveMutex lock(lock_);
  const_cast<TlsSocket*>(this)->pump();
  return peer_closed_ && in_.size() == 0;
}

uint32_t TlsSocket::available() const {
  kernel::ScopedRecursiveMutex lock(lock_);
  const_cast<TlsSocket*>(this)->pump();
  return in_.size();
}

uint32_t TlsSocket::unsent_or_unacknowledged() const {
  kernel::ScopedRecursiveMutex lock(lock_);
  const_cast<TlsSocket*>(this)->pump();
  return out_.size() + (inner_ ? inner_->unsent_or_unacknowledged() : 0);
}

uint32_t TlsSocket::receive(ByteView buffer) {
  kernel::ScopedRecursiveMutex lock(lock_);
  pump();
  const uint32_t n = in_.read(buffer);
  if (n) pump();   // room for more
  return n;
}

uint32_t TlsSocket::send(ConstByteView data) {
  kernel::ScopedRecursiveMutex lock(lock_);
  pump();
  if (state_ != St::Open || sent_close_) return 0;
  uint32_t done = 0;
  while (done < data.size()) {
    // room in the output queue for a whole record (header, explicit nonce, tag, inner type)
    const uint32_t chunk = static_cast<uint32_t>(data.size() - done < kMaxPlaintext ? data.size() - done : kMaxPlaintext);
    if (out_.free_space() < chunk + 64) {
      flush();
      if (out_.free_space() < chunk + 64) break;
    }
    if (!send_record(kApplicationData, data.subview(done, chunk))) break;
    done += chunk;
  }
  flush();
  return done;
}

void TlsSocket::close() {
  kernel::ScopedRecursiveMutex lock(lock_);
  if (!inner_) return;
  pump();
  if (state_ == St::Open && !sent_close_) {
    send_alert(1, kAlertCloseNotify);
    sent_close_ = true;
    state_ = St::Closed;
  }
  flush();
  inner_->close();
}

SharedPointer<ITcpSocket> TlsSocket::release_inner() {
  kernel::ScopedRecursiveMutex lock(lock_);
  pump();
  if (state_ != St::Open || out_.size() != 0 || rx_length_ != 0 || available() != 0) return SharedPointer<ITcpSocket>();
  state_ = St::Closed;
  return static_cast<SharedPointer<ITcpSocket>&&>(inner_);
}

void TlsSocket::abort() {
  kernel::ScopedRecursiveMutex lock(lock_);
  if (inner_) inner_->abort();
  if (state_ != St::Failed) state_ = St::Closed;
}

// ------------------------------------------------------------------------------------------------ plumbing

void TlsSocket::flush() {
  if (!inner_ || out_.size() == 0) return;
  uint8_t chunk[1024];
  while (out_.size() > 0) {
    const uint32_t n = out_.peek(0, ByteView(chunk, sizeof chunk));
    const uint32_t sent = inner_->send(ConstByteView(chunk, n));
    out_.discard(sent);
    if (sent < n) break;
  }
}

void TlsSocket::fail(TlsError error, uint8_t alert) {
  if (state_ == St::Failed) return;
  error_ = error;
  if (alert != 0 && inner_ && inner_->is_connected() && (state_ != St::Idle && state_ != St::Connecting)) {
    send_alert(2, alert);
    flush();
  }
  state_ = St::Failed;
  hs_.reset();
  if (inner_) inner_->close();
}

void TlsSocket::send_alert(uint8_t level, uint8_t description) {
  const uint8_t body[2] = {level, description};
  send_record(kAlert, ConstByteView(body, 2));
}

bool TlsSocket::send_record(uint8_t type, ConstByteView data) {
  const uint32_t n = write_.seal(type, data, tx_, sizeof tx_);
  if (n == 0 || out_.free_space() < n) return false;
  out_.write(ConstByteView(tx_, n));
  return true;
}

bool TlsSocket::send_handshake(const uint8_t* message, uint32_t length) {
  if (hs_) transcript_add(ConstByteView(message, length));
  uint32_t done = 0;
  while (done < length) {   // a handshake message may need several records
    const uint32_t chunk = length - done < kMaxPlaintext ? length - done : kMaxPlaintext;
    if (!send_record(kHandshake, ConstByteView(message + done, chunk))) return false;
    done += chunk;
  }
  return true;
}

void TlsSocket::transcript_add(ConstByteView message) {
  hs_->t256.update(message);
  hs_->t384.update(message);
}

void TlsSocket::transcript_hash(uint8_t* out) {
  if (suite_ && suite_->hash == HashKind::Sha384) {
    Hasher copy = hs_->t384;
    copy.finish(out);
  } else {
    Hasher copy = hs_->t256;
    copy.finish(out);
  }
}

// ------------------------------------------------------------------------------------------------ the pump

void TlsSocket::pump() {
  if (pumping_ || !inner_ || state_ == St::Failed || state_ == St::Idle) return;
  pumping_ = true;
  if (state_ == St::Connecting) {
    if (inner_->failed()) fail(TlsError::Transport, 0);
    else if (inner_->is_connected()) {
      reached_server_ = true;
      start_handshake();
    }
    else if (stack_.now_ms() - started_ms_ > config_.handshake_timeout_ms) fail(TlsError::Timeout, 0);
  }
  if (state_ != St::Connecting && state_ != St::Failed) {
    flush();
    read_records();
    flush();
    if (state_ != St::Failed && !handshake_complete() && stack_.now_ms() - started_ms_ > config_.handshake_timeout_ms) fail(TlsError::Timeout, kAlertInternal);
  }
  pumping_ = false;
}

bool TlsSocket::read_records() {
  for (int guard = 0; guard < 64; ++guard) {
    if (state_ == St::Failed) return false;
    if ((state_ == St::Open || state_ == St::Closed) && in_.free_space() < kMaxPlaintext) return true;   // the reader has to catch up first
    // header
    while (rx_length_ < kRecordHeader) {
      const uint32_t n = inner_->receive(ByteView(rx_ + rx_length_, kRecordHeader - rx_length_));
      if (n == 0) goto no_more;
      rx_length_ += n;
    }
    {
      const uint32_t length = static_cast<uint32_t>(rx_[3] << 8 | rx_[4]);
      if (rx_[1] != 3 || (rx_[2] > 3)) { fail(TlsError::Protocol, kAlertProtocolVersion); return false; }
      if (length > kMaxRecordPayload) [[unlikely]] { fail(TlsError::BadRecord, kAlertOverflow); return false; }
      if (tls13_ && read_.active() && length > kMaxPlaintext + 256) [[unlikely]] { fail(TlsError::BadRecord, kAlertOverflow); return false; }
      while (rx_length_ < kRecordHeader + length) {
        const uint32_t n = inner_->receive(ByteView(rx_ + rx_length_, kRecordHeader + length - rx_length_));
        if (n == 0) goto no_more;
        rx_length_ += n;
      }
      const uint8_t type = rx_[0];
      rx_length_ = 0;
      if (!handle_record(type, rx_ + kRecordHeader, length)) return false;
    }
  }
  return true;
no_more:
  if (inner_->peer_closed() && inner_->available() == 0 && !peer_closed_) {
    if (!handshake_complete()) {
      fail(TlsError::Transport, 0);
      return false;
    }
    peer_closed_ = true;
    if (error_ == TlsError::None) error_ = TlsError::Truncated;   // no close_notify came first
  }
  if (inner_->failed() && !handshake_complete()) fail(TlsError::Transport, 0);
  return true;
}

bool TlsSocket::handle_record(uint8_t type, uint8_t* payload, uint32_t length) {
  if (type == kChangeCipherSpec) {
    // never encrypted
    if (length != 1 || payload[0] != 1) { fail(TlsError::Protocol, kAlertUnexpected); return false; }
    if (tls13_) {
      if (state_ == St::Open) { fail(TlsError::Protocol, kAlertUnexpected); return false; }
      return true;   // the middlebox compatibility record: ignored
    }
    if (state_ != St::ChangeCipherSpec12 || handshake_pos_ != handshake_data_.size()) { fail(TlsError::Protocol, kAlertUnexpected); return false; }
    // a server that announced a ticket sends it first (RFC 5077 3.3)
    if (hs_->expect_ticket && !hs_->got_ticket) [[unlikely]] { fail(TlsError::Protocol, kAlertUnexpected); return false; }
    // switch to the server's keys
    if (!set_keys_12(read_, false)) { fail(TlsError::Internal, kAlertInternal); return false; }
    state_ = St::Finished12;
    return true;
  }
  ConstByteView plain;
  uint8_t inner_type = 0;
  if (!read_.open(type, payload, length, &plain, &inner_type)) {
    fail(TlsError::BadRecord, kAlertBadMac);
    return false;
  }
  if (plain.size() > kMaxPlaintext) { fail(TlsError::BadRecord, kAlertOverflow); return false; }
  switch (inner_type) {
    case kHandshake:
      if (plain.empty()) { fail(TlsError::Protocol, kAlertUnexpected); return false; }
      return handle_handshake_data(plain);
    case kAlert:
      return handle_alert(plain);
    case kApplicationData:
      if (state_ != St::Open && state_ != St::Closed) { fail(TlsError::Protocol, kAlertUnexpected); return false; }
      if (!plain.empty()) in_.write(plain);
      return true;
    default:
      fail(TlsError::Protocol, kAlertUnexpected);
      return false;
  }
}

bool TlsSocket::handle_alert(ConstByteView data) {
  if (data.size() != 2) { fail(TlsError::Protocol, kAlertDecode); return false; }
  const uint8_t level = data[0], description = data[1];
  if (description == kAlertCloseNotify) {
    peer_closed_ = true;
    if (state_ == St::Open) {
      // answer with our own close_notify, as TLS asks
      if (!sent_close_) {
        send_alert(1, kAlertCloseNotify);
        sent_close_ = true;
        flush();
      }
    }
    return true;
  }
  if (level == 1 && !tls13_ && description != kAlertCloseNotify) return true;   // a TLS 1.2 warning
  if (tls13_ && description == 90) return true;   // user_canceled
  alert_received_ = description;
  state_ = St::Failed;
  error_ = TlsError::Alert;
  hs_.reset();
  if (inner_) inner_->close();
  return false;
}

bool TlsSocket::handle_handshake_data(ConstByteView data) {
  if (handshake_data_.size() + data.size() > 128 * 1024) { fail(TlsError::Protocol, kAlertInternal); return false; }
  if (!handshake_data_.append(data)) { fail(TlsError::Internal, kAlertInternal); return false; }
  while (handshake_data_.size() - handshake_pos_ >= 4) {
    const ConstByteView all = handshake_data_.view().subview(handshake_pos_);
    const uint32_t body_length = static_cast<uint32_t>(all[1]) << 16 | static_cast<uint32_t>(all[2]) << 8 | all[3];
    if (body_length > 120 * 1024) { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }
    if (all.size() < 4 + body_length) break;
    const uint8_t type = all[0];
    const ConstByteView whole = all.first(4 + body_length), body = all.subview(4, body_length);
    // The message must not move while it is handled: the buffer only grows in handle_handshake_data, never inside the handlers.
    if (!handle_message(type, body, whole)) return false;
    handshake_pos_ += 4 + body_length;
  }
  if (handshake_pos_ == handshake_data_.size()) {
    handshake_data_.clear();
    handshake_pos_ = 0;
  }
  return state_ != St::Failed;
}

// ------------------------------------------------------------------------------------------------ the handshake

bool TlsSocket::start_handshake() {
  if (!config_.random || (!config_.allow_tls12 && !config_.allow_tls13)) { fail(TlsError::Internal, 0); return false; }
  hs_ = UniquePointer<Handshake>::make(allocator_, allocator_);
  if (!hs_ || !in_.reserve(32 * 1024) || !out_.reserve(40 * 1024)) { fail(TlsError::Internal, 0); return false; }
  if (!config_.random->fill(ByteView(hs_->client_random, 32)) || !config_.random->fill(ByteView(hs_->session_id, 32))) { fail(TlsError::Internal, 0); return false; }
  if (config_.allow_tls13 && config_.sessions && session_key()) {
    // (a resumed handshake has no certificate: a connection that checks certificates only resumes a session whose certificate was checked)
    hs_->have_ticket = config_.sessions->take(session_key(), false, stack_.now_ms(), &hs_->ticket) && tls::find_suite(hs_->ticket.suite_id) != nullptr &&
                       (hs_->ticket.certificate_verified || !config_.verify_certificates);
  }
  if (config_.allow_tls12 && config_.sessions && session_key()) hs_->have_session12 = take_session_12();
  // key shares: X25519 and P-256 by default, else the first group of TlsConfig::groups that TLS 1.3 has (as OpenSSL sends one for the first
  // of its list; the TLS 1.2 code points of the Brainpool curves have no TLS 1.3 key share)
  if (config_.allow_tls13) {
    uint16_t groups[kMaxOfferedGroups];
    const uint32_t n = offered_groups(groups);
    if (n == 0) { fail(TlsError::Internal, 0); return false; }
    const uint32_t shares = config_.groups.empty() ? 2 : 1;
    for (uint32_t i = 0; i < n && hs_->share_count < shares; ++i) {
      const GroupInfo* g = find_group(groups[i]);
      if (!g || !g->tls13) continue;
      if (!hs_->shares[hs_->share_count].generate(groups[i], *config_.random, allocator_)) [[unlikely]] { fail(TlsError::Internal, 0); return false; }
      ++hs_->share_count;
    }
    if (hs_->share_count == 0 && !config_.allow_tls12) [[unlikely]] { fail(TlsError::Unsupported, 0); return false; }   // (no group TLS 1.3 can use)
  }
  state_ = St::ServerHello;
  return build_client_hello(false);
}

bool TlsSocket::build_client_hello(bool retry) {
  // (on the heap: with a TLS 1.3 ticket and a TLS 1.2 one it is several kilobytes)
  constexpr uint32_t kCapacity = 1100 + 2 * (kMaxTicketBytes + 8) + 160 + tls::kMaxShareBytes + 2 * kMaxOfferedGroups;
  ByteBuffer message(allocator_);
  if (!message.put_zeros(kCapacity)) [[unlikely]] { fail(TlsError::Internal, kAlertInternal); return false; }
  uint8_t* const buffer = message.writable_view().data();
  Writer w(buffer, kCapacity);
  w.u8(kHsClientHello);
  const uint32_t length_mark = w.mark24();
  w.u16(0x0303);
  w.bytes(hs_->client_random, 32);
  w.u8(hs_->session_id_length);
  w.bytes(hs_->session_id, hs_->session_id_length);
  const uint32_t suites_mark = w.mark16();
  hs_->offered_suite_count = 0;
  const auto put_suite = [&](uint16_t id) {
    if (hs_->offered_suite_count >= sizeof hs_->offered_suites / sizeof hs_->offered_suites[0]) return;
    hs_->offered_suites[hs_->offered_suite_count++] = id;
    w.u16(id);
  };
  const auto offer = [&](uint16_t id) {
    if (suite_allowed(id)) put_suite(id);
  };
  if (config_.suites_in_order && !config_.suites.empty()) {
    // (the caller's order; only what this TLS has and the versions allow)
    for (uint16_t id : config_.suites) {
      const CipherSuite* suite = find_suite(id);
      if (suite && (suite->tls13 ? config_.allow_tls13 : config_.allow_tls12) && (config_.allow_cbc_suites || !suite->cbc()) && suite->anonymous() == config_.anonymous) put_suite(id);
    }
  } else if (config_.anonymous) {
    // Anonymous (EC)DH only (TLS 1.2): the AEAD ones first, then elliptic curves before finite fields (quicker for the same strength).
    if (config_.allow_tls12) {
      offer(0x00a7);
      offer(0x00a6);
      if (config_.allow_cbc_suites) {
        offer(0xc019);
        offer(0xc018);
        offer(0x006d);
        offer(0x006c);
        offer(0x003a);
        offer(0x0034);
      }
    }
  } else {
  if (config_.allow_tls13) {
    offer(0x1303);
    offer(0x1301);
    offer(0x1302);
  }
  if (config_.allow_tls12) {
    offer(0xcca9);
    offer(0xcca8);
    offer(0xc02b);
    offer(0xc02f);
    offer(0xc02c);
    offer(0xc030);
    // Signed finite-field Diffie-Hellman, when the groups name an FFDHE group (RFC 7919 section 3: such a client offers DHE suites, and the
    // server then uses one of its groups); after the elliptic-curve suites, which are quicker for the same strength.
    if (offers_ffdhe()) {
      offer(0xccaa);
      offer(0x009e);
      offer(0x009f);
    }
    if (config_.allow_cbc_suites) {   // (last: only for servers with nothing better)
      offer(0xc027);
      offer(0xc023);
      offer(0xc028);
      offer(0xc024);
      offer(0xc013);
      offer(0xc009);
      offer(0xc014);
      offer(0xc00a);
    }
  }
  }
  w.end16(suites_mark);
  w.u8(1);
  w.u8(0);
  const uint32_t ext_mark = w.mark16();
  if (config_.server_name) {
    const uint32_t n = length_of(config_.server_name);
    w.u16(kExtServerName);
    w.u16(n + 5);
    w.u16(n + 3);
    w.u8(0);
    w.u16(n);
    w.bytes(reinterpret_cast<const uint8_t*>(config_.server_name), n);
  }
  {
    uint16_t groups[kMaxOfferedGroups];
    const uint32_t n = offered_groups(groups);
    w.u16(kExtGroups);
    w.u16(static_cast<uint16_t>(2 + 2 * n));
    w.u16(static_cast<uint16_t>(2 * n));
    for (uint32_t i = 0; i < n; ++i) w.u16(groups[i]);
  }
  if (config_.allow_tls12) {
    w.u16(kExtPointFormats);
    w.u16(2);
    w.u8(1);
    w.u8(0);
  }
  w.u16(kExtSigAlgs);
  w.u16(18);
  w.u16(16);
  const uint16_t schemes[8] = {kSigEcdsaP256, kSigEcdsaP384, kSigPssSha256, kSigPssSha384, kSigPssSha512, kSigPkcs1Sha256, kSigPkcs1Sha384, kSigPkcs1Sha512};
  for (uint16_t s : schemes) w.u16(s);
  if (config_.allow_tls12) {
    w.u16(kExtEms);
    w.u16(0);
    if (config_.allow_cbc_suites) {
      w.u16(kExtEncryptThenMac);
      w.u16(0);
    }
    w.u16(kExtRenegotiation);
    w.u16(1);
    w.u8(0);
    // RFC 5077 3.2: empty to ask for a ticket, or the ticket of the session being resumed
    hs_->ticket_offered = config_.sessions && session_key();
    if (hs_->ticket_offered) {
      const uint32_t n = hs_->have_session12 ? hs_->session12.ticket_length : 0;
      w.u16(kExtSessionTicket);
      w.u16(n);
      w.bytes(hs_->session12.ticket, n);
    }
  }
  if (config_.alpn) {
    const uint32_t n = length_of(config_.alpn);
    w.u16(kExtAlpn);
    w.u16(n + 3);
    w.u16(n + 1);
    w.u8(n);
    w.bytes(reinterpret_cast<const uint8_t*>(config_.alpn), n);
  }
  w.u16(kExtVersions);
  w.u16((config_.allow_tls13 ? 2 : 0) + (config_.allow_tls12 ? 2 : 0) + 1);
  w.u8((config_.allow_tls13 ? 2 : 0) + (config_.allow_tls12 ? 2 : 0));
  if (config_.allow_tls13) w.u16(0x0304);
  if (config_.allow_tls12) w.u16(0x0303);
  if (config_.allow_tls13) {
    w.u16(kExtKeyShare);
    const uint32_t outer = w.mark16();
    const uint32_t inner = w.mark16();
    for (uint32_t i = 0; i < hs_->share_count; ++i) {
      const Handshake::Share& s = hs_->shares[i];
      if (!s.ready()) continue;
      if (retry && s.group() != hs_->selected_group) continue;
      const ConstByteView value = s.public_value();
      w.u16(s.group());
      w.u16(static_cast<uint32_t>(value.size()));
      w.bytes(value.data(), static_cast<uint32_t>(value.size()));
    }
    w.end16(inner);
    w.end16(outer);
    if (retry && hs_->cookie_length) {
      w.u16(kExtCookie);
      w.u16(hs_->cookie_length + 2);
      w.u16(hs_->cookie_length);
      w.bytes(hs_->cookie, hs_->cookie_length);
    }
  }
  // resumption: the pre_shared_key extension, which has to be the last one; its binder is made once the message is complete. (After a HelloRetryRequest the
  // ticket is not offered again.)
  uint32_t binder_length = 0;
  hs_->psk_offered = false;
  if (config_.allow_tls13 && config_.sessions) w.n += tls::write_psk_modes(w.p + w.n, w.cap - w.n);   // (so that the server sends tickets)
  if (config_.allow_tls13 && !retry && hs_->have_ticket) {
    const CipherSuite* ticket_suite = tls::find_suite(hs_->ticket.suite_id);
    const uint32_t n = tls::write_pre_shared_key(hs_->ticket, ticket_suite->hash, stack_.now_ms(), w.p + w.n, w.cap - w.n);
    if (n) {
      w.n += n;
      hs_->psk_offered = true;
      binder_length = hash_size(ticket_suite->hash);
    }
  }
  w.end16(ext_mark);
  w.end24(length_mark);
  if (!w.ok) { fail(TlsError::Internal, kAlertInternal); return false; }
  if (binder_length) {   // the binder covers the message up to the binders list (2 bytes of length, 1 of binder length, the binder)
    const CipherSuite* ticket_suite = tls::find_suite(hs_->ticket.suite_id);
    if (!tls::psk_binder(ticket_suite->hash, ConstByteView(hs_->ticket.psk, hs_->ticket.psk_length), ConstByteView(buffer, w.n - binder_length - 3), buffer + w.n - binder_length)) {
      fail(TlsError::Internal, kAlertInternal);
      return false;
    }
  }
  if (!send_handshake(buffer, w.n)) { fail(TlsError::Internal, kAlertInternal); return false; }
  flush();
  return true;
}

bool TlsSocket::handle_message(uint8_t type, ConstByteView body, ConstByteView whole) {
  switch (state_) {
    case St::ServerHello:
      if (type != kHsServerHello) break;
      return on_server_hello(body, whole);
    case St::EncryptedExtensions:
      if (type != kHsEncryptedExtensions) break;
      if (!on_encrypted_extensions(body)) return false;
      transcript_add(whole);
      state_ = hs_->psk_accepted ? St::Finished13 : St::CertificateOrRequest13;   // (a resumed handshake has no certificate)
      return true;
    case St::CertificateOrRequest13:
      if (type == kHsCertificateRequest) {
        if (!on_certificate_request(body, true)) return false;
        transcript_add(whole);
        state_ = St::Certificate13;
        return true;
      }
      if (type != kHsCertificate) break;
      if (!on_certificate(body, true)) return false;
      transcript_add(whole);
      state_ = St::CertificateVerify13;
      return true;
    case St::Certificate13:
      if (type != kHsCertificate) break;
      if (!on_certificate(body, true)) return false;
      transcript_add(whole);
      state_ = St::CertificateVerify13;
      return true;
    case St::CertificateVerify13:
      if (type != kHsCertificateVerify) break;
      if (!on_certificate_verify(body)) return false;
      transcript_add(whole);
      state_ = St::Finished13;
      return true;
    case St::Finished13:
      if (type != kHsFinished) break;
      return on_finished_13(body, whole);
    case St::Certificate12:
      if (type != kHsCertificate) break;
      if (!on_certificate(body, false)) return false;
      transcript_add(whole);
      state_ = St::KeyExchange12;
      return true;
    case St::KeyExchange12:
      if (type != kHsServerKeyExchange) break;
      if (!on_server_key_exchange(body)) return false;
      transcript_add(whole);
      state_ = St::RequestOrDone12;
      return true;
    case St::RequestOrDone12:
      if (type == kHsCertificateRequest) {
        // RFC 5246 7.4.4: an anonymous server asking the client for a certificate is a fatal handshake_failure
        if (suite_->anonymous()) [[unlikely]] { fail(TlsError::Protocol, kAlertHandshakeFailure); return false; }
        if (!on_certificate_request(body, false)) return false;
        transcript_add(whole);
        state_ = St::Done12;
        return true;
      }
      if (type != kHsServerHelloDone) break;
      transcript_add(whole);
      return body.empty() ? on_server_hello_done() : (fail(TlsError::Protocol, kAlertDecode), false);
    case St::Done12:
      if (type != kHsServerHelloDone) break;
      transcript_add(whole);
      return body.empty() ? on_server_hello_done() : (fail(TlsError::Protocol, kAlertDecode), false);
    case St::ChangeCipherSpec12:
      if (type != kHsNewSessionTicket || !hs_->expect_ticket || hs_->got_ticket) break;
      if (!on_new_session_ticket_12(body)) return false;
      transcript_add(whole);   // (the Finished messages cover it)
      return true;
    case St::Finished12:
      if (type != kHsFinished) break;
      return on_finished_12(body, whole);
    case St::Open:
      return on_post_handshake(type, body);
    default:
      break;
  }
  fail(TlsError::Protocol, kAlertUnexpected);
  return false;
}

// ---- ServerHello

bool TlsSocket::on_server_hello(ConstByteView body, ConstByteView whole) {
  Reader r(body);
  const uint16_t legacy_version = r.u16();
  const ConstByteView random = r.take(32);
  const uint8_t sid_length = r.u8();
  const ConstByteView sid = r.take(sid_length);
  const uint16_t suite_id = r.u16();
  const uint8_t compression = r.u8();
  if (!r.ok || sid_length > 32) { fail(TlsError::Protocol, kAlertDecode); return false; }
  uint16_t selected_version = 0, key_share_group = 0;
  ConstByteView key_share_data, cookie;
  bool have_key_share = false, have_ems = false, have_reneg = false, have_psk = false, have_etm = false, have_ticket_ext = false;
  uint16_t psk_selected = 0;
  char alpn_chosen[32] = {};
  if (r.n > 0) {
    const uint16_t ext_length = r.u16();
    Reader e(r.take(ext_length));
    if (!r.ok || !r.done()) { fail(TlsError::Protocol, kAlertDecode); return false; }
    while (e.n > 0) {
      const uint16_t type = e.u16();
      const uint16_t length = e.u16();
      Reader d(e.take(length));
      if (!e.ok) { fail(TlsError::Protocol, kAlertDecode); return false; }
      switch (type) {
        case kExtVersions: selected_version = d.u16(); if (!d.done()) { fail(TlsError::Protocol, kAlertDecode); return false; } break;
        case kExtKeyShare: {
          key_share_group = d.u16();
          have_key_share = true;
          if (d.n > 0) {   // not in a HelloRetryRequest
            const uint16_t kl = d.u16();
            key_share_data = d.take(kl);
          }
          if (!d.done()) { fail(TlsError::Protocol, kAlertDecode); return false; }
          break;
        }
        case kExtCookie: {
          const uint16_t cl = d.u16();
          cookie = d.take(cl);
          if (!d.done()) { fail(TlsError::Protocol, kAlertDecode); return false; }
          break;
        }
        case kExtPreSharedKey: psk_selected = d.u16(); have_psk = true; if (!d.done()) { fail(TlsError::Protocol, kAlertDecode); return false; } break;
        case kExtEms: have_ems = true; break;
        case kExtSessionTicket: have_ticket_ext = true; if (d.n != 0) { fail(TlsError::Protocol, kAlertDecode); return false; } break;
        case kExtEncryptThenMac: have_etm = true; if (d.n != 0) { fail(TlsError::Protocol, kAlertDecode); return false; } break;
        case kExtRenegotiation: have_reneg = true; if (!(d.n == 1 && d.u8() == 0)) { fail(TlsError::Protocol, kAlertHandshakeFailure); return false; } break;
        case kExtAlpn: {
          d.u16();
          const uint8_t pl = d.u8();
          const ConstByteView proto = d.take(pl);
          if (!d.done() || pl >= sizeof alpn_chosen || !config_.alpn || pl != length_of(config_.alpn)) { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }
          for (uint32_t i = 0; i < pl; ++i) alpn_chosen[i] = static_cast<char>(proto[i]);
          if (!equal_constant_time(reinterpret_cast<const uint8_t*>(alpn_chosen), reinterpret_cast<const uint8_t*>(config_.alpn), pl)) { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }
          break;
        }
        default: break;   // server_name, ec_point_formats and unknown ones are ignored in TLS 1.2
      }
    }
  }
  (void)have_reneg;
  const bool hello_retry = random.size() == 32 && equal_constant_time(random.data(), kHelloRetryMagic, 32);
  const CipherSuite* suite = find_suite(suite_id);
  if (compression != 0 || !suite) { fail(TlsError::Unsupported, kAlertIllegalParameter); return false; }
  if (!suite_allowed(suite_id) || !suite_offered(suite_id)) { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }   // (it was not offered)
  // An anonymous suite is never taken unless asked for (and only those are offered then): a server without a certificate cannot slip one past a
  // connection that checks certificates.
  if (suite->anonymous() != config_.anonymous) [[unlikely]] { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }
  if (selected_version == 0x0304) {
    if (!config_.allow_tls13 || !suite->tls13 || legacy_version != 0x0303 || sid_length != hs_->session_id_length || !equal_constant_time(sid.data(), hs_->session_id, sid_length)) { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }
    if (hello_retry) {
      if (!have_key_share || key_share_data.size() != 0) { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }
      return on_hello_retry_request(body, whole, suite_id, key_share_group, cookie);
    }
    if (!have_key_share || !hs_->share_count) { fail(TlsError::Protocol, kAlertMissingExtension); return false; }
    if (have_psk) {   // the server took the ticket: it must be the one offered, and for a suite with the same hash
      if (!hs_->psk_offered || psk_selected != 0 || tls::find_suite(hs_->ticket.suite_id)->hash != suite->hash) { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }
      hs_->psk_accepted = true;
    }
    suite_ = suite;
    tls13_ = true;
    hs_->selected_group = key_share_group;
    for (uint32_t i = 0; i < 32; ++i) hs_->server_random[i] = random[i];
    transcript_add(whole);
    // the shared secret
    const Handshake::Share* share = nullptr;
    for (uint32_t i = 0; i < hs_->share_count; ++i)
      if (hs_->shares[i].ready() && hs_->shares[i].group() == key_share_group) share = &hs_->shares[i];
    if (!share) { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }
    // (X25519 / X448 output, a curve's X coordinate, or g^xy mod p left padded to the prime's size: RFC 8446 7.4)
    uint8_t shared[tls::kMaxGroupSecretBytes];
    uint32_t shared_length = 0;
    if (!share->shared_secret(key_share_data, allocator_, ByteView(shared), &shared_length)) { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }
    key_exchange_group_ = key_share_group;
    const bool derived = derive_handshake_keys_13(ConstByteView(shared, shared_length));
    wipe(ByteView(shared, shared_length));
    if (!derived) return false;
    // middlebox compatibility: one change_cipher_spec record, before anything encrypted is sent
    if (!hs_->sent_ccs) {
      const uint8_t ccs = 1;
      send_record(kChangeCipherSpec, ConstByteView(&ccs, 1));
      hs_->sent_ccs = true;
    }
    state_ = St::EncryptedExtensions;
    return true;
  }
  // TLS 1.2
  if (selected_version != 0 || !config_.allow_tls12 || legacy_version != 0x0303 || suite->tls13 || hello_retry) {
    fail(selected_version == 0 && legacy_version < 0x0303 ? TlsError::Unsupported : TlsError::Protocol, kAlertProtocolVersion);
    return false;
  }
  if (config_.allow_tls13) {   // downgrade protection (RFC 8446 4.1.3)
    static const uint8_t kDowngrade[7] = {'D', 'O', 'W', 'N', 'G', 'R', 'D'};
    if (equal_constant_time(random.data() + 24, kDowngrade, 7) && (random[31] == 0 || random[31] == 1)) { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }
  }
  if (config_.require_extended_master_secret && !have_ems) { fail(TlsError::Unsupported, kAlertHandshakeFailure); return false; }
  if (suite->cbc() && !config_.allow_cbc_suites) { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }   // (it was not offered)
  if (have_ticket_ext && !hs_->ticket_offered) { fail(TlsError::Protocol, kAlertUnsupportedExtension); return false; }   // (RFC 5246 7.4.1.4)
  suite_ = suite;
  tls13_ = false;
  ems_ = have_ems;
  etm_ = have_etm && suite->cbc();
  hs_->expect_ticket = have_ticket_ext;
  for (uint32_t i = 0; i < 32; ++i) hs_->server_random[i] = random[i];
  for (uint32_t i = 0; i < sizeof alpn_selected_; ++i) alpn_selected_[i] = alpn_chosen[i];
  // The server resumed the session offered when it echoes the session ID (RFC 5246 7.4.1.3; with a ticket, the random one sent with it,
  // RFC 5077 3.4); any other ID (or none) is a full handshake.
  const bool echoed = hs_->have_session12 && sid_length != 0 && sid_length == hs_->session_id_length && equal_constant_time(sid.data(), hs_->session_id, sid_length);
  if (echoed) {
    if (!on_server_hello_12_resumption(suite_id, have_ems, have_etm)) return false;
    transcript_add(whole);
    state_ = St::ChangeCipherSpec12;   // (the server's NewSessionTicket, if it sends one, then its ChangeCipherSpec and Finished)
    return true;
  }
  if (hs_->have_session12) {   // refused: the session is of no further use
    config_.sessions->forget_tls12(session_key());
    hs_->have_session12 = false;
    hs_->session12.wipe();
  }
  // A session ID for the new session: one the server chose (not the random one this end sent, which a server that keeps no sessions may echo).
  const bool ours = sid_length == hs_->session_id_length && equal_constant_time(sid.data(), hs_->session_id, sid_length);
  if (!ours) {
    for (uint32_t i = 0; i < sid_length; ++i) hs_->server_session_id[i] = sid[i];
    hs_->server_session_id_length = sid_length;
  }
  transcript_add(whole);
  state_ = suite->anonymous() ? St::KeyExchange12 : St::Certificate12;   // (an anonymous server sends no Certificate: RFC 5246 7.4.2)
  return true;
}

// The cached session, if there is one this connection can offer (RFC 5246 7.4.1.2, RFC 5077 3.4, RFC 7627 5.3).
bool TlsSocket::take_session_12() {
  TlsTicket& session = hs_->session12;
  if (!config_.sessions->take_tls12(session_key(), stack_.now_ms(), &session)) return false;
  const CipherSuite* suite = tls::find_suite(session.suite_id);
  // Offered only with its cipher suite among those this ClientHello offers, its master secret whole, and an extended master secret: RFC 7627 5.3
  // says not to offer an abbreviated handshake for a session without one (and require_extended_master_secret would refuse it anyway).
  const bool usable = suite && !suite->tls13 && (!suite->cbc() || config_.allow_cbc_suites) && suite->anonymous() == config_.anonymous && session.psk_length == 48 &&
                      session.extended_master_secret &&
                      (session.ticket_length != 0 || session.session_id_length != 0) && (session.certificate_verified || !config_.verify_certificates);
  if (!usable) {
    session.wipe();
    return false;   // (kept for a connection that can use it; a ticket was taken out of the cache already)
  }
  if (session.ticket_length == 0) {   // resumed by its ID; with a ticket, the random session ID made for this ClientHello goes with it
    for (uint32_t i = 0; i < session.session_id_length; ++i) hs_->session_id[i] = session.session_id[i];
    hs_->session_id_length = session.session_id_length;
  }
  return true;
}

// A ServerHello that resumes the session offered: it must be the session's (RFC 5246 7.4.1.3: the same cipher suite; RFC 7627 5.3: the
// extended master secret again; RFC 7366 3.1: encrypt-then-MAC is not downgraded). The keys come from the session's master secret and the new randoms.
bool TlsSocket::on_server_hello_12_resumption(uint16_t suite_id, bool have_ems, bool have_etm) {
  const TlsTicket& session = hs_->session12;
  if (suite_id != session.suite_id) [[unlikely]] { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }
  if (have_ems != session.extended_master_secret) [[unlikely]] { fail(TlsError::Protocol, kAlertHandshakeFailure); return false; }
  if (session.encrypt_then_mac && suite_->cbc() && !have_etm) [[unlikely]] { fail(TlsError::Protocol, kAlertHandshakeFailure); return false; }
  for (uint32_t i = 0; i < 48; ++i) hs_->master_secret[i] = session.psk[i];
  hs_->abbreviated = true;
  return true;
}

bool TlsSocket::on_hello_retry_request(ConstByteView body, ConstByteView whole, uint16_t suite_id, uint16_t group, ConstByteView cookie) {
  (void)body;
  const GroupInfo* wanted = find_group(group);
  if (hs_->retried || !group_offered(group) || !wanted || !wanted->tls13 || hs_->share_count >= sizeof hs_->shares / sizeof hs_->shares[0]) { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }
  for (uint32_t i = 0; i < hs_->share_count; ++i)
    if (hs_->shares[i].ready() && hs_->shares[i].group() == group) { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }   // it would not ask for what we sent
  if (cookie.size() > sizeof hs_->cookie) { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }
  suite_ = find_suite(suite_id);
  // the transcript so far (ClientHello) is replaced by a message_hash message
  uint8_t digest[kMaxHashSize];
  transcript_hash(digest);
  const uint32_t hl = hash_size(suite_->hash);
  hs_->t256 = Hasher(HashKind::Sha256);
  hs_->t384 = Hasher(HashKind::Sha384);
  uint8_t synthetic[4 + kMaxHashSize] = {kHsMessageHash, 0, 0, static_cast<uint8_t>(hl)};
  for (uint32_t i = 0; i < hl; ++i) synthetic[4 + i] = digest[i];
  transcript_add(ConstByteView(synthetic, 4 + hl));
  transcript_add(whole);
  hs_->retried = true;
  hs_->selected_group = group;
  hs_->cookie_length = static_cast<uint32_t>(cookie.size());
  for (uint32_t i = 0; i < cookie.size(); ++i) hs_->cookie[i] = cookie[i];
  // a share for the group it wants
  if (!hs_->shares[hs_->share_count++].generate(group, *config_.random, allocator_)) { fail(TlsError::Internal, kAlertInternal); return false; }
  tls13_ = true;
  if (!hs_->sent_ccs) {
    const uint8_t ccs = 1;
    send_record(kChangeCipherSpec, ConstByteView(&ccs, 1));
    hs_->sent_ccs = true;
  }
  return build_client_hello(true);
}

// ---- TLS 1.3 key schedule and the server's flight

bool TlsSocket::set_traffic_keys(RecordProtection& side, const uint8_t* secret) {
  const HashKind h = suite_->hash;
  uint8_t key[32], iv[12];
  const ConstByteView s(secret, hash_size(h));
  if (!hkdf_expand_label(h, s, "key", ConstByteView(), ByteView(key, aead_key_size(suite_->aead))) || !hkdf_expand_label(h, s, "iv", ConstByteView(), ByteView(iv, 12))) return false;
  const bool ok = side.set_keys(suite_->aead, true, key, iv, 12);
  for (uint8_t& b : key) b = 0;
  return ok;
}

bool TlsSocket::derive_handshake_keys_13(ConstByteView shared) {
  const HashKind h = suite_->hash;
  const uint32_t hl = hash_size(h);
  uint8_t zeros[kMaxHashSize] = {0}, early[kMaxHashSize], derived[kMaxHashSize], empty[kMaxHashSize], th[kMaxHashSize];
  hash(h, ConstByteView(), empty);
  if (hs_->psk_accepted) tls::early_secret(h, ConstByteView(hs_->ticket.psk, hs_->ticket.psk_length), early);
  else hkdf_extract(h, ConstByteView(), ConstByteView(zeros, hl), early);
  if (!derive_secret(h, ConstByteView(early, hl), "derived", ConstByteView(empty, hl), derived)) { fail(TlsError::Internal, kAlertInternal); return false; }
  hkdf_extract(h, ConstByteView(derived, hl), shared, hs_->handshake_secret);
  transcript_hash(th);
  if (!derive_secret(h, ConstByteView(hs_->handshake_secret, hl), "c hs traffic", ConstByteView(th, hl), hs_->client_hs_secret) ||
      !derive_secret(h, ConstByteView(hs_->handshake_secret, hl), "s hs traffic", ConstByteView(th, hl), hs_->server_hs_secret) ||
      !derive_secret(h, ConstByteView(hs_->handshake_secret, hl), "derived", ConstByteView(empty, hl), derived)) { fail(TlsError::Internal, kAlertInternal); return false; }
  hkdf_extract(h, ConstByteView(derived, hl), ConstByteView(zeros, hl), hs_->master_secret);
  if (!set_traffic_keys(read_, hs_->server_hs_secret)) { fail(TlsError::Internal, kAlertInternal); return false; }
  return true;
}

bool TlsSocket::on_encrypted_extensions(ConstByteView body) {
  Reader r(body);
  const uint16_t length = r.u16();
  Reader e(r.take(length));
  if (!r.done()) { fail(TlsError::Protocol, kAlertDecode); return false; }
  while (e.n > 0) {
    const uint16_t type = e.u16();
    const uint16_t l = e.u16();
    Reader d(e.take(l));
    if (!e.ok) { fail(TlsError::Protocol, kAlertDecode); return false; }
    if (type == kExtAlpn) {
      d.u16();
      const uint8_t pl = d.u8();
      const ConstByteView proto = d.take(pl);
      if (!d.done() || !config_.alpn || pl != length_of(config_.alpn) || pl >= sizeof alpn_selected_ ||
          !equal_constant_time(proto.data(), reinterpret_cast<const uint8_t*>(config_.alpn), pl)) { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }
      for (uint32_t i = 0; i < pl; ++i) alpn_selected_[i] = static_cast<char>(proto[i]);
      alpn_selected_[pl] = 0;
    }
  }
  return true;
}

bool TlsSocket::on_certificate(ConstByteView body, bool tls13) {
  CertificateProblem problem;
  if (!check_server_certificate(allocator_, config_, inner_->remote_address().value(), body, tls13, suite_ ? suite_->auth : SuiteAuth::Any, &hs_->leaf, &problem)) {
    cert_status_ = problem.status;
    fail(problem.error, problem.alert);
    return false;
  }
  cert_status_ = CertStatus::Ok;
  hs_->saw_certificate = true;
  // the list as it came (each entry's length and DER; TLS 1.3's per-certificate extensions left out), for server_chain_certificate()
  presented_chain_.clear();
  Reader r(body);
  if (tls13) r.take(r.u8());
  Reader list(r.take(r.u24()));
  while (list.ok && list.n > 0) {
    const uint32_t length = list.u24();
    const ConstByteView der = list.take(length);
    if (tls13) list.take(list.u16());
    if (!list.ok) [[unlikely]] break;   // (check_server_certificate accepted the message: this does not happen)
    if (!presented_chain_.put8(static_cast<uint8_t>(length >> 16)) || !presented_chain_.put8(static_cast<uint8_t>(length >> 8)) ||
        !presented_chain_.put8(static_cast<uint8_t>(length)) || !presented_chain_.append(der)) [[unlikely]] {
      fail(TlsError::Internal, kAlertInternal);
      return false;
    }
  }
  return true;
}

uint32_t TlsSocket::offered_groups(uint16_t (&out)[kMaxOfferedGroups]) const {
  if (config_.groups.empty()) {
    out[0] = kGroupX25519;
    out[1] = kGroupP256;
    out[2] = kGroupP384;
    return 3;
  }
  // The groups asked for, in order, without repeats, of those this TLS has and the versions allowed can use: the TLS 1.3 key share groups
  // with TLS 1.3, the TLS 1.2 ECDHE curves and the FFDHE groups (which name a DHE suite's group, RFC 7919) with TLS 1.2.
  uint32_t n = 0;
  for (uint16_t g : config_.groups) {
    const GroupInfo* info = find_group(g);
    if (!info) continue;
    const bool usable = (config_.allow_tls13 && info->tls13) || (config_.allow_tls12 && (info->tls12_ecdhe || info->kind == GroupKind::Ffdhe));
    bool seen = false;
    for (uint32_t i = 0; i < n; ++i) seen |= out[i] == g;
    if (usable && !seen && n < kMaxOfferedGroups) out[n++] = g;
  }
  return n;
}

bool TlsSocket::offers_ffdhe() const {
  uint16_t groups[kMaxOfferedGroups];
  const uint32_t n = offered_groups(groups);
  for (uint32_t i = 0; i < n; ++i)
    if (group_is_ffdhe_range(groups[i])) return true;
  return false;
}

bool TlsSocket::suite_offered(uint16_t id) const {
  for (uint32_t i = 0; i < hs_->offered_suite_count; ++i)
    if (hs_->offered_suites[i] == id) return true;
  return false;
}

bool TlsSocket::group_offered(uint16_t group) const {
  uint16_t groups[kMaxOfferedGroups];
  const uint32_t n = offered_groups(groups);
  for (uint32_t i = 0; i < n; ++i)
    if (groups[i] == group) return true;
  return false;
}

bool TlsSocket::suite_allowed(uint16_t id) const {
  if (config_.suites.empty()) return true;
  for (uint16_t allowed : config_.suites)
    if (allowed == id) return true;
  return false;
}

uint32_t TlsSocket::server_chain_length() const {
  uint32_t count = 0;
  for (ConstByteView rest = server_chain_.view(); rest.size() >= 3;) {
    const uint64_t length = static_cast<uint64_t>(rest[0]) << 16 | static_cast<uint64_t>(rest[1]) << 8 | rest[2];
    if (length > rest.size() - 3) [[unlikely]] break;
    rest = rest.subview(3 + length);
    ++count;
  }
  return count;
}

ConstByteView TlsSocket::server_chain_certificate(uint32_t index) const {
  for (ConstByteView rest = server_chain_.view(); rest.size() >= 3;) {
    const uint64_t length = static_cast<uint64_t>(rest[0]) << 16 | static_cast<uint64_t>(rest[1]) << 8 | rest[2];
    if (length > rest.size() - 3) [[unlikely]] break;
    if (index-- == 0) return rest.subview(3, length);
    rest = rest.subview(3 + length);
  }
  return ConstByteView();
}

bool TlsSocket::verify_signature_with_leaf(uint16_t scheme, const uint8_t* content, uint32_t content_length, ConstByteView signature, bool tls13) {
  return verify_leaf_signature(hs_->leaf.view(), scheme, ConstByteView(content, content_length), signature, tls13);
}

bool TlsSocket::on_certificate_verify(ConstByteView body) {
  Reader r(body);
  const uint16_t scheme = r.u16();
  const uint16_t sl = r.u16();
  const ConstByteView signature = r.take(sl);
  if (!r.done()) { fail(TlsError::Protocol, kAlertDecode); return false; }
  uint8_t content[64 + 34 + kMaxHashSize];
  uint32_t n = 0;
  for (int i = 0; i < 64; ++i) content[n++] = 0x20;
  for (const char* c = "TLS 1.3, server CertificateVerify"; *c; ++c) content[n++] = static_cast<uint8_t>(*c);
  content[n++] = 0;
  transcript_hash(content + n);
  n += hash_size(suite_->hash);
  if (!verify_signature_with_leaf(scheme, content, n, signature, true)) { fail(TlsError::Certificate, kAlertDecrypt); cert_status_ = CertStatus::BadSignature; return false; }
  return true;
}

bool TlsSocket::on_finished_13(ConstByteView body, ConstByteView whole) {
  const HashKind h = suite_->hash;
  const uint32_t hl = hash_size(h);
  uint8_t th[kMaxHashSize], key[kMaxHashSize], expected[kMaxHashSize];
  if (body.size() != hl) { fail(TlsError::Protocol, kAlertDecode); return false; }
  transcript_hash(th);
  if (!hkdf_expand_label(h, ConstByteView(hs_->server_hs_secret, hl), "finished", ConstByteView(), ByteView(key, hl))) { fail(TlsError::Internal, kAlertInternal); return false; }
  hmac(h, ConstByteView(key, hl), ConstByteView(th, hl), expected);
  if (!equal_constant_time(expected, body.data(), hl)) { fail(TlsError::Protocol, kAlertDecrypt); return false; }
  transcript_add(whole);
  // application secrets cover everything up to the server's Finished
  transcript_hash(th);
  if (!derive_secret(h, ConstByteView(hs_->master_secret, hl), "c ap traffic", ConstByteView(th, hl), client_traffic_secret_) ||
      !derive_secret(h, ConstByteView(hs_->master_secret, hl), "s ap traffic", ConstByteView(th, hl), server_traffic_secret_) ||
      !derive_secret(h, ConstByteView(hs_->master_secret, hl), "exp master", ConstByteView(th, hl), export_secret_)) { fail(TlsError::Internal, kAlertInternal); return false; }
  have_export_ = true;
  // our flight under the handshake keys: our Certificate if one was asked for (empty if we have none, or no scheme in common) and its
  // CertificateVerify, then Finished
  if (!set_traffic_keys(write_, hs_->client_hs_secret)) { fail(TlsError::Internal, kAlertInternal); return false; }
  if (hs_->cert_requested) {
    uint16_t scheme = 0;
    if (!send_client_certificate(true, &scheme)) return false;
    if (scheme) {
      // the content signed: 64 spaces, the context string, a zero, the transcript hash (RFC 8446 4.4.3), hashed with the scheme's hash
      uint8_t content[64 + 34 + kMaxHashSize];
      uint32_t n = 0;
      for (int i = 0; i < 64; ++i) content[n++] = 0x20;
      for (const char* c = "TLS 1.3, client CertificateVerify"; *c; ++c) content[n++] = static_cast<uint8_t>(*c);
      content[n++] = 0;
      transcript_hash(content + n);
      n += hl;
      uint8_t digest[kMaxHashSize];
      hash(scheme_hash(scheme), ConstByteView(content, n), digest);
      if (!send_certificate_verify(scheme, ConstByteView(digest, hash_size(scheme_hash(scheme))))) return false;
    }
  }
  transcript_hash(th);
  if (!hkdf_expand_label(h, ConstByteView(hs_->client_hs_secret, hl), "finished", ConstByteView(), ByteView(key, hl))) { fail(TlsError::Internal, kAlertInternal); return false; }
  uint8_t finished[4 + kMaxHashSize] = {kHsFinished, 0, 0, static_cast<uint8_t>(hl)};
  hmac(h, ConstByteView(key, hl), ConstByteView(th, hl), finished + 4);
  if (!send_handshake(finished, 4 + hl)) { fail(TlsError::Internal, kAlertInternal); return false; }
  // the resumption master secret covers everything up to our Finished; tickets sent later are made from it
  transcript_hash(th);
  have_resumption_ = tls::resumption_master_secret(h, ConstByteView(hs_->master_secret, hl), ConstByteView(th, hl), resumption_master_);
  resumed_ = hs_->psk_accepted;
  // switch to the application keys
  if (!set_traffic_keys(write_, client_traffic_secret_) || !set_traffic_keys(read_, server_traffic_secret_)) { fail(TlsError::Internal, kAlertInternal); return false; }
  finish_handshake();
  return true;
}

// ---- TLS 1.2

bool TlsSocket::on_server_key_exchange(ConstByteView body) {
  if (suite_->kx == SuiteKx::Dhe) return on_server_key_exchange_dh(body);
  Reader r(body);
  const uint8_t curve_type = r.u8();
  const uint16_t group = r.u16();
  const uint8_t pl = r.u8();
  const ConstByteView pub = r.take(pl);
  // (a named curve offered, of those TLS 1.2 has: not an FFDHE group, nor a Brainpool curve's TLS 1.3 code point, RFC 8734)
  const GroupInfo* info = find_group(group);
  if (!r.ok || curve_type != 3 || !group_offered(group) || !info || !info->tls12_ecdhe) { fail(TlsError::Unsupported, kAlertHandshakeFailure); return false; }
  const uint32_t expected = group_share_bytes(*info);
  if (pl != expected || pl > sizeof hs_->ske_pub) { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }
  if (suite_->anonymous()) {   // ECDH_anon: the ServerECDHParams alone, unsigned (RFC 4492 5.4)
    if (!r.done()) [[unlikely]] { fail(TlsError::Protocol, kAlertDecode); return false; }
  } else {
    const uint32_t params_length = static_cast<uint32_t>(body.size() - r.n);
    const uint16_t scheme = r.u16();
    const uint16_t sl = r.u16();
    const ConstByteView signature = r.take(sl);
    if (!r.done()) { fail(TlsError::Protocol, kAlertDecode); return false; }
    if (!hs_->saw_certificate) { fail(TlsError::Protocol, kAlertUnexpected); return false; }
    uint8_t content[64 + 4 + kMaxPoint];
    uint32_t n = 0;
    for (int i = 0; i < 32; ++i) content[n++] = hs_->client_random[i];
    for (int i = 0; i < 32; ++i) content[n++] = hs_->server_random[i];
    for (uint32_t i = 0; i < params_length; ++i) content[n++] = body[i];
    if (!verify_signature_with_leaf(scheme, content, n, signature, false)) { cert_status_ = CertStatus::BadSignature; fail(TlsError::Certificate, kAlertDecrypt); return false; }
  }
  hs_->ske_group = group;
  key_exchange_group_ = group;
  hs_->ske_pub_length = pl;
  for (uint32_t i = 0; i < pl; ++i) hs_->ske_pub[i] = pub[i];
  return true;
}

// ServerDHParams (RFC 5246 7.4.3): dh_p<1..2^16-1>, dh_g<1..2^16-1>, dh_Ys<1..2^16-1>, which DH_anon does not sign and DHE_RSA signs with
// the server's key (over both randoms and the parameters, as for ECDHE). A prime that is one of RFC 7919's groups is that group (the one
// the server took from our supported_groups); any other is the server's own (RFC 7919 section 3 leaves it to local policy, which here is
// TlsConfig::min_dh_bits to 8192 bits and an odd prime). Either way the generator and the server's public value must each be strictly
// between 1 and p - 1 (RFC 7919 5.1).
bool TlsSocket::on_server_key_exchange_dh(ConstByteView body) {
  Reader r(body);
  const ConstByteView p_raw = r.take(r.u16());
  const ConstByteView g_raw = r.take(r.u16());
  const ConstByteView ys_raw = r.take(r.u16());
  if (!r.ok || p_raw.empty() || g_raw.empty() || ys_raw.empty()) [[unlikely]] { fail(TlsError::Protocol, kAlertDecode); return false; }
  const uint32_t params_length = static_cast<uint32_t>(body.size() - r.n);
  if (suite_->anonymous()) {
    if (!r.done()) [[unlikely]] { fail(TlsError::Protocol, kAlertDecode); return false; }
  } else {
    const uint16_t scheme = r.u16();
    const uint16_t sl = r.u16();
    const ConstByteView signature = r.take(sl);
    if (!r.done()) [[unlikely]] { fail(TlsError::Protocol, kAlertDecode); return false; }
    if (!hs_->saw_certificate) [[unlikely]] { fail(TlsError::Protocol, kAlertUnexpected); return false; }
    ByteBuffer content(allocator_);
    if (!content.append(ConstByteView(hs_->client_random, 32)) || !content.append(ConstByteView(hs_->server_random, 32)) || !content.append(body.first(params_length))) [[unlikely]] {
      fail(TlsError::Internal, kAlertInternal);
      return false;
    }
    if (!verify_signature_with_leaf(scheme, content.view().data(), static_cast<uint32_t>(content.size()), signature, false)) [[unlikely]] {
      cert_status_ = CertStatus::BadSignature;
      fail(TlsError::Certificate, kAlertDecrypt);
      return false;
    }
  }
  const ConstByteView p = trim_zeros(p_raw), g = trim_zeros(g_raw), ys = trim_zeros(ys_raw);
  const uint32_t bits = bit_length(p);
  const Optional<FfdhGroup> named = ffdhe_group_of_prime(p);
  const GroupInfo* named_info = named.has_value() ? find_ffdhe_group(named.value()) : nullptr;
  if (named_info) {
    // RFC 7919's groups have generator 2
    if (!(g.size() == 1 && g[0] == 2)) [[unlikely]] { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }
  } else {
    const uint32_t min_bits = config_.min_dh_bits < 512 ? 512 : config_.min_dh_bits;   // (never less than 512, whatever the setting)
    if (bits < min_bits || p.size() > kMaxDhBytes) [[unlikely]] { fail(TlsError::Unsupported, kAlertInsufficientSecurity); return false; }
  }
  if ((p[p.size() - 1] & 1) == 0 || !dh_value_ok(g, p) || !dh_value_ok(ys, p)) [[unlikely]] { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }
  ByteView(hs_->dh_p).first(p.size()).copy_from(p);
  ByteView(hs_->dh_g).first(g.size()).copy_from(g);
  ByteView(hs_->dh_ys).first(ys.size()).copy_from(ys);
  hs_->dh_p_length = static_cast<uint32_t>(p.size());
  hs_->dh_g_length = static_cast<uint32_t>(g.size());
  hs_->dh_ys_length = static_cast<uint32_t>(ys.size());
  dh_bits_ = bits;
  key_exchange_group_ = named_info ? named_info->id : 0;
  return true;
}

// This end's side of the finite-field exchange: a fresh exponent x, the ClientKeyExchange with g^x mod p (ClientDiffieHellmanPublic, RFC 5246
// 7.4.7.2: dh_Yc<1..2^16-1>) into `message`, and the pre-master secret Ys^x mod p with its leading zero bytes taken off (RFC 5246 8.1.2) into
// `shared` (kMaxDhBytes).
bool TlsSocket::dh_key_exchange(ByteBuffer* message, uint8_t* shared, uint32_t* shared_length) {
  UniquePointer<DhWork> work = UniquePointer<DhWork>::make(allocator_);
  if (!work) [[unlikely]] { fail(TlsError::Internal, kAlertInternal); return false; }
  const ConstByteView p(hs_->dh_p, hs_->dh_p_length);
  const uint32_t length = hs_->dh_p_length;
  if (!work->mont.init(p)) [[unlikely]] { fail(TlsError::Protocol, kAlertIllegalParameter); return false; }
  if (!config_.random->fill(ByteView(work->exponent))) [[unlikely]] { fail(TlsError::Internal, kAlertInternal); return false; }
  work->exponent[0] |= 0x80;   // (a full-length exponent: never a short one)
  uint8_t yc[kMaxDhBytes], z[kMaxDhBytes];
  const bool computed = work->power_of(ConstByteView(hs_->dh_g, hs_->dh_g_length), ByteView(yc, length)) &&
                        work->power_of(ConstByteView(hs_->dh_ys, hs_->dh_ys_length), ByteView(z, length));
  if (!computed) [[unlikely]] {
    wipe(ByteView(z, length));
    fail(TlsError::Internal, kAlertInternal);
    return false;
  }
  const ConstByteView secret = trim_zeros(ConstByteView(z, length));
  // (with Ys checked this is not 0, 1 or p - 1 unless the group is not what it claims, a prime)
  if (!dh_value_ok(secret, p)) [[unlikely]] {
    wipe(ByteView(z, length));
    fail(TlsError::Protocol, kAlertIllegalParameter);
    return false;
  }
  ByteView(shared, secret.size()).copy_from(secret);
  *shared_length = static_cast<uint32_t>(secret.size());
  wipe(ByteView(z, length));
  const bool ok = message->put8(kHsClientKeyExchange) && message->put8(0) && put_be16(*message, 2 + length) && put_be16(*message, length) &&
                  message->append(ConstByteView(yc, length));
  if (!ok) [[unlikely]] { fail(TlsError::Internal, kAlertInternal); return false; }
  return true;
}

bool TlsSocket::on_server_hello_done() {
  const CipherSuite* s = suite_;
  const uint32_t hl = hash_size(s->hash);
  // our ephemeral key, the ClientKeyExchange and the pre-master secret
  uint8_t shared[kMaxDhBytes];
  uint32_t shared_length = 0;
  ByteBuffer cke(allocator_);
  if (s->kx == SuiteKx::Dhe) {
    if (!dh_key_exchange(&cke, shared, &shared_length)) return false;
  } else if (!ec_key_exchange(&cke, shared, &shared_length)) {
    return false;
  }
  uint16_t client_scheme = 0;
  if (hs_->cert_requested && !send_client_certificate(false, &client_scheme)) return false;
  if (!send_handshake(cke.view().data(), static_cast<uint32_t>(cke.size()))) { fail(TlsError::Internal, kAlertInternal); return false; }
  // master secret (the extended one's session hash ends with the ClientKeyExchange: RFC 7627 3)
  if (ems_) {
    uint8_t session_hash[kMaxHashSize];
    transcript_hash(session_hash);
    tls12_prf(s->hash, ConstByteView(shared, shared_length), "extended master secret", ConstByteView(session_hash, hl), ConstByteView(), ByteView(hs_->master_secret, 48));
  } else {
    tls12_prf(s->hash, ConstByteView(shared, shared_length), "master secret", ConstByteView(hs_->client_random, 32), ConstByteView(hs_->server_random, 32), ByteView(hs_->master_secret, 48));
  }
  wipe(ByteView(shared, shared_length));
  return finish_client_flight_12(client_scheme);
}

// The elliptic-curve side (ECDHE and ECDH_anon): a fresh key on the server's curve, the ClientKeyExchange with its point (ClientECDiffieHellmanPublic,
// RFC 4492 5.7) into `message`, the pre-master secret into `shared`.
bool TlsSocket::ec_key_exchange(ByteBuffer* message, uint8_t* shared, uint32_t* shared_length) {
  tls::KeyShare key;
  if (!key.generate(hs_->ske_group, *config_.random, allocator_)) [[unlikely]] { fail(TlsError::Internal, kAlertInternal); return false; }
  // (shared is kMaxDhBytes: room for any group's secret)
  if (!key.shared_secret(ConstByteView(hs_->ske_pub, hs_->ske_pub_length), allocator_, ByteView(shared, kMaxDhBytes), shared_length)) [[unlikely]] {
    fail(TlsError::Protocol, kAlertIllegalParameter);
    return false;
  }
  const ConstByteView pub = key.public_value();
  const bool built = message->put8(kHsClientKeyExchange) && message->put8(0) && put_be16(*message, 1 + static_cast<uint32_t>(pub.size())) &&
                     message->put8(static_cast<uint8_t>(pub.size())) && message->append(pub);
  if (!built) [[unlikely]] { fail(TlsError::Internal, kAlertInternal); return false; }
  return true;
}

// After the ClientKeyExchange: the CertificateVerify (when a certificate was sent), our ChangeCipherSpec and Finished.
bool TlsSocket::finish_client_flight_12(uint16_t client_scheme) {
  const CipherSuite* s = suite_;
  const uint32_t hl = hash_size(s->hash);
  if (client_scheme) {   // CertificateVerify: a signature over the handshake messages so far (RFC 5246 7.4.8), with the scheme's hash
    uint8_t digest[kMaxHashSize];
    Hasher copy = scheme_hash(client_scheme) == HashKind::Sha384 ? hs_->t384 : hs_->t256;
    copy.finish(digest);
    if (!send_certificate_verify(client_scheme, ConstByteView(digest, hash_size(scheme_hash(client_scheme))))) return false;
  }
  // keys
  const uint8_t ccs = 1;
  if (!send_record(kChangeCipherSpec, ConstByteView(&ccs, 1)) || !set_keys_12(write_, true)) { fail(TlsError::Internal, kAlertInternal); return false; }
  uint8_t th[kMaxHashSize];
  transcript_hash(th);
  uint8_t finished[4 + 12] = {kHsFinished, 0, 0, 12};
  tls12_prf(s->hash, ConstByteView(hs_->master_secret, 48), "client finished", ConstByteView(th, hl), ConstByteView(), ByteView(finished + 4, 12));
  if (!send_handshake(finished, 16)) { fail(TlsError::Internal, kAlertInternal); return false; }
  ByteView(first_finished_).copy_from(ConstByteView(finished).subview(4));
  first_finished_length_ = 12;
  state_ = St::ChangeCipherSpec12;
  flush();
  return true;
}

// The key block of the connection (RFC 5246 6.3): for the AEAD suites the two keys and the two implicit IVs, for CBC the two MAC keys and the two keys.
bool TlsSocket::set_keys_12(RecordProtection& side, bool client_write) {
  const CipherSuite* s = suite_;
  uint8_t block[2 * 48 + 2 * 32 + 2 * 12];
  const uint32_t key_len = aead_key_size(s->aead);
  if (s->cbc()) {
    const uint32_t mac_len = hash_size(s->mac);
    tls12_prf(s->hash, ConstByteView(hs_->master_secret, 48), "key expansion", ConstByteView(hs_->server_random, 32), ConstByteView(hs_->client_random, 32), ByteView(block, 2 * mac_len + 2 * key_len));
    const uint8_t* mac_key = block + (client_write ? 0 : mac_len);
    const uint8_t* key = block + 2 * mac_len + (client_write ? 0 : key_len);
    const bool ok = side.set_cbc_keys(s->aead, s->mac, key, mac_key, etm_, config_.random);
    for (uint8_t& b : block) b = 0;
    return ok;
  }
  const uint32_t iv_len = s->aead == AeadKind::ChaCha20Poly1305 ? 12 : 4;
  tls12_prf(s->hash, ConstByteView(hs_->master_secret, 48), "key expansion", ConstByteView(hs_->server_random, 32), ConstByteView(hs_->client_random, 32), ByteView(block, 2 * key_len + 2 * iv_len));
  const bool ok = client_write ? side.set_keys(s->aead, false, block, block + 2 * key_len, iv_len) : side.set_keys(s->aead, false, block + key_len, block + 2 * key_len + iv_len, iv_len);
  for (uint8_t& b : block) b = 0;
  return ok;
}

bool TlsSocket::on_finished_12(ConstByteView body, ConstByteView whole) {
  const uint32_t hl = hash_size(suite_->hash);
  uint8_t th[kMaxHashSize], expected[12];
  transcript_hash(th);
  tls12_prf(suite_->hash, ConstByteView(hs_->master_secret, 48), "server finished", ConstByteView(th, hl), ConstByteView(), ByteView(expected, 12));
  if (body.size() != 12 || !equal_constant_time(expected, body.data(), 12)) { fail(TlsError::Protocol, kAlertDecrypt); return false; }
  if (hs_->abbreviated) {
    ByteView(first_finished_).copy_from(body);
    first_finished_length_ = 12;
    // RFC 5246 7.3: in a resumed handshake the server finishes first; our ChangeCipherSpec and Finished (over everything, its Finished too) answer
    transcript_add(whole);
    const uint8_t ccs = 1;
    if (!send_record(kChangeCipherSpec, ConstByteView(&ccs, 1)) || !set_keys_12(write_, true)) { fail(TlsError::Internal, kAlertInternal); return false; }
    transcript_hash(th);
    uint8_t finished[4 + 12] = {kHsFinished, 0, 0, 12};
    tls12_prf(suite_->hash, ConstByteView(hs_->master_secret, 48), "client finished", ConstByteView(th, hl), ConstByteView(), ByteView(finished + 4, 12));
    if (!send_handshake(finished, 16)) { fail(TlsError::Internal, kAlertInternal); return false; }
    flush();
    resumed_ = true;
  }
  store_session_12();
  finish_handshake();
  return true;
}

// RFC 5077 3.3: lifetime_hint_in_seconds (uint32), ticket<0..2^16-1>. An empty ticket: the server keeps none for us this time.
bool TlsSocket::on_new_session_ticket_12(ConstByteView body) {
  Reader r(body);
  const uint32_t hint = (static_cast<uint32_t>(r.u16()) << 16) | r.u16();
  const uint16_t length = r.u16();
  const ConstByteView ticket = r.take(length);
  if (!r.done()) [[unlikely]] { fail(TlsError::Protocol, kAlertDecode); return false; }
  hs_->got_ticket = true;
  TlsTicket& t = hs_->new_ticket;
  t.ticket_length = 0;
  if (length == 0 || length > kMaxTicketBytes) return true;   // (one too long to keep is not kept: the next connection makes a full handshake)
  for (uint32_t i = 0; i < length; ++i) t.ticket[i] = ticket[i];
  t.ticket_length = length;
  t.lifetime_s = hint;
  return true;
}

// After a TLS 1.2 handshake whose Finished checked out: the session, kept for the next connection to the same server. A new ticket, or (after
// a full handshake) a session ID the server gave, replaces what was kept; a session resumed by its ID without a new ticket stays as it is.
void TlsSocket::store_session_12() {
  const char* key = session_key();
  if (!config_.sessions || !key) return;
  if (!ems_) return;   // (never offered again: RFC 7627 5.3)
  constexpr uint32_t kSessionLifetime = 24 * 3600;   // RFC 5246 F.1.4 suggests no more than 24 hours
  constexpr uint32_t kMaxTicketLifetime = 7 * 24 * 3600;
  const bool ticket = hs_->new_ticket.ticket_length != 0;
  const bool by_id = !hs_->abbreviated && hs_->server_session_id_length != 0;
  if (!ticket && !by_id) return;
  UniquePointer<TlsTicket> s = UniquePointer<TlsTicket>::make(allocator_);
  if (!s) [[unlikely]] return;   // (the next connection makes a full handshake)
  uint32_t n = 0;
  for (; key[n] && n + 1 < sizeof s->server_name; ++n) s->server_name[n] = key[n] >= 'A' && key[n] <= 'Z' ? static_cast<char>(key[n] + 32) : key[n];
  s->server_name[n] = 0;
  s->version = kTlsTicketVersion12;
  s->suite_id = suite_->id;
  s->certificate_verified = config_.verify_certificates && !suite_->anonymous();
  s->extended_master_secret = ems_;
  s->encrypt_then_mac = etm_;
  s->received_ms = stack_.now_ms();
  for (uint32_t i = 0; i < 48; ++i) s->psk[i] = hs_->master_secret[i];
  s->psk_length = 48;
  if (hs_->abbreviated) {   // (a renewed ticket for the resumed session: its ID, if it had one, goes with it)
    for (uint32_t i = 0; i < hs_->session12.session_id_length; ++i) s->session_id[i] = hs_->session12.session_id[i];
    s->session_id_length = hs_->session12.session_id_length;
  } else {
    for (uint32_t i = 0; i < hs_->server_session_id_length; ++i) s->session_id[i] = hs_->server_session_id[i];
    s->session_id_length = hs_->server_session_id_length;
  }
  if (ticket) {
    const TlsTicket& t = hs_->new_ticket;
    for (uint32_t i = 0; i < t.ticket_length; ++i) s->ticket[i] = t.ticket[i];
    s->ticket_length = t.ticket_length;
    s->lifetime_s = t.lifetime_s == 0 ? kSessionLifetime : (t.lifetime_s > kMaxTicketLifetime ? kMaxTicketLifetime : t.lifetime_s);
  } else {
    s->lifetime_s = kSessionLifetime;
  }
  (void)config_.sessions->store(*s);   // (without room for it the next connection makes a full handshake)
}

bool TlsSocket::on_certificate_request(ConstByteView body, bool tls13) {
  Reader r(body);
  ConstByteView schemes;
  if (tls13) {   // certificate_request_context<0..255>, extensions<2..2^16-1> (signature_algorithms among them, RFC 8446 4.3.2)
    const uint8_t cl = r.u8();
    const ConstByteView context = r.take(cl);
    const uint16_t el = r.u16();
    Reader e(r.take(el));
    if (!r.done()) { fail(TlsError::Protocol, kAlertDecode); return false; }
    for (uint32_t i = 0; i < context.size(); ++i) hs_->request_context[i] = context[i];
    hs_->request_context_length = static_cast<uint32_t>(context.size());
    while (e.n > 0) {
      const uint16_t type = e.u16();
      const uint16_t l = e.u16();
      Reader d(e.take(l));
      if (!e.ok) { fail(TlsError::Protocol, kAlertDecode); return false; }
      if (type == kExtSigAlgs) {
        const uint16_t sl = d.u16();
        schemes = d.take(sl);
        if (!d.done() || (sl & 1)) { fail(TlsError::Protocol, kAlertDecode); return false; }
      }
    }
    if (schemes.empty()) { fail(TlsError::Protocol, kAlertMissingExtension); return false; }
  } else {   // certificate_types<1..2^8-1>, supported_signature_algorithms<2..2^16-2>, certificate_authorities<0..2^16-1> (RFC 5246 7.4.4)
    const uint8_t tl = r.u8();
    r.take(tl);
    const uint16_t sl = r.u16();
    schemes = r.take(sl);
    const uint16_t al = r.u16();
    r.take(al);
    if (!r.done() || tl == 0 || (sl & 1)) { fail(TlsError::Protocol, kAlertDecode); return false; }
  }
  // (more schemes than fit are not looked at: the list is in the server's order of preference and ours are among the common ones)
  const uint32_t keep = schemes.size() < sizeof hs_->request_schemes ? static_cast<uint32_t>(schemes.size()) : static_cast<uint32_t>(sizeof hs_->request_schemes);
  for (uint32_t i = 0; i < keep; ++i) hs_->request_schemes[i] = schemes[i];
  hs_->request_schemes_length = keep;
  hs_->cert_requested = true;
  return true;
}

// Our Certificate message: the identity's chain when there is one and it can sign with a scheme the server takes (*scheme: that scheme), an
// empty one otherwise (*scheme 0).
bool TlsSocket::send_client_certificate(bool tls13, uint16_t* scheme) {
  *scheme = 0;
  const tls::ClientIdentity* id = config_.client_identity;
  if (id && id->loaded()) *scheme = id->choose_scheme(ConstByteView(hs_->request_schemes, hs_->request_schemes_length), tls13);
  ByteBuffer message(allocator_);
  bool ok = message.put8(kHsCertificate) && message.put8(0) && put_be16(message, 0);   // (length patched below)
  if (tls13) ok = ok && message.put8(static_cast<uint8_t>(hs_->request_context_length)) && message.append(ConstByteView(hs_->request_context, hs_->request_context_length));
  const uint64_t list_at = message.size();
  ok = ok && message.put8(0) && put_be16(message, 0);
  if (*scheme) {
    for (uint32_t i = 0; i < id->chain_length(); ++i) {
      const ConstByteView der = id->certificate(i);
      ok = ok && message.put8(static_cast<uint8_t>(der.size() >> 16)) && put_be16(message, static_cast<uint32_t>(der.size() & 0xFFFF)) && message.append(der);
      if (tls13) ok = ok && put_be16(message, 0);   // no per-certificate extensions
    }
  }
  if (!ok || message.size() - 4 > 0xFFFFFF) { fail(TlsError::Internal, kAlertInternal); return false; }
  const uint64_t list_length = message.size() - list_at - 3, body_length = message.size() - 4;
  ok = message.patch8(1, static_cast<uint8_t>(body_length >> 16)) && message.patch8(2, static_cast<uint8_t>(body_length >> 8)) &&
       message.patch8(3, static_cast<uint8_t>(body_length)) && message.patch8(list_at, static_cast<uint8_t>(list_length >> 16)) &&
       message.patch8(list_at + 1, static_cast<uint8_t>(list_length >> 8)) && message.patch8(list_at + 2, static_cast<uint8_t>(list_length));
  if (!ok || !send_handshake(message.view().data(), static_cast<uint32_t>(message.size()))) { fail(TlsError::Internal, kAlertInternal); return false; }
  return true;
}

bool TlsSocket::send_certificate_verify(uint16_t scheme, ConstByteView digest) {
  ByteBuffer signature(allocator_), message(allocator_);
  if (!config_.client_identity->sign_digest(scheme, digest, *config_.random, &signature) || signature.size() > 0xFFFF) { fail(TlsError::Internal, kAlertInternal); return false; }
  const uint64_t body = 4 + signature.size();
  const bool ok = message.put8(kHsCertificateVerify) && message.put8(0) && put_be16(message, static_cast<uint32_t>(body)) && put_be16(message, scheme) &&
                  put_be16(message, static_cast<uint32_t>(signature.size())) && message.append(signature.view());
  if (!ok || !send_handshake(message.view().data(), static_cast<uint32_t>(message.size()))) { fail(TlsError::Internal, kAlertInternal); return false; }
  client_certificate_sent_ = true;
  return true;
}

void TlsSocket::finish_handshake() {
  if (hs_) {
    server_certificate_.clear();
    server_certificate_.append(hs_->leaf.view());
    server_chain_.clear();
    if (!hs_->leaf.view().empty()) server_chain_.append(presented_chain_.view());
    presented_chain_.clear();
    if (!tls13_) {   // what the TLS 1.2 exporter needs
      for (uint32_t i = 0; i < 48; ++i) export_secret_[i] = hs_->master_secret[i];
      for (uint32_t i = 0; i < 32; ++i) export_randoms_[i] = hs_->client_random[i], export_randoms_[32 + i] = hs_->server_random[i];
      have_export_ = true;
    }
  }
  hs_.reset();
  state_ = St::Open;
}

// ---- after the handshake

bool TlsSocket::update_keys_13(bool send_side) {
  const HashKind h = suite_->hash;
  const uint32_t hl = hash_size(h);
  uint8_t* secret = send_side ? client_traffic_secret_ : server_traffic_secret_;
  uint8_t next[kMaxHashSize];
  if (!hkdf_expand_label(h, ConstByteView(secret, hl), "traffic upd", ConstByteView(), ByteView(next, hl))) return false;
  for (uint32_t i = 0; i < hl; ++i) secret[i] = next[i];
  return set_traffic_keys(send_side ? write_ : read_, secret);
}

bool TlsSocket::on_post_handshake(uint8_t type, ConstByteView body) {
  if (!tls13_) {
    if (type == 0) {   // HelloRequest: renegotiation is not supported
      send_alert(1, kAlertNoRenegotiation);
      return true;
    }
    fail(TlsError::Protocol, kAlertUnexpected);
    return false;
  }
  if (type == kHsNewSessionTicket) {
    if (config_.sessions && have_resumption_ && session_key() && suite_) {
      UniquePointer<TlsTicket> ticket = UniquePointer<TlsTicket>::make(allocator_);
      if (ticket && tls::make_ticket(suite_->hash, suite_->id, ConstByteView(resumption_master_, hash_size(suite_->hash)), body, session_key(), false, stack_.now_ms(), ticket.get())) {
        ticket->certificate_verified = config_.verify_certificates;
        (void)config_.sessions->store(*ticket);   // (without room for it the next connection makes a full handshake)
      }
    }
    return true;
  }
  if (type == kHsKeyUpdate) {
    if (body.size() != 1 || body[0] > 1) { fail(TlsError::Protocol, kAlertDecode); return false; }
    if (!update_keys_13(false)) { fail(TlsError::Internal, kAlertInternal); return false; }
    if (body[0] == 1) {   // asked to do the same for our direction
      const uint8_t message[5] = {kHsKeyUpdate, 0, 0, 1, 0};
      if (!send_handshake(message, 5) || !update_keys_13(true)) { fail(TlsError::Internal, kAlertInternal); return false; }
      flush();
    }
    return true;
  }
  fail(TlsError::Protocol, kAlertUnexpected);
  return false;
}

}  // namespace network
