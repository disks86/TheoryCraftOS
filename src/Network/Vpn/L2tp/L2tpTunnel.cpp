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

// L2TP (RFC 2661) over an IDatagramChannel: see L2tp.hpp.
#include "Network/Vpn/L2tp/L2tp.hpp"
#include "Crypto/Crypto.hpp"
#include "Network/Vpn/Ppp/LogLine.hpp"
#include "Network/Vpn/Ppp/PppEapTls.hpp"
#include "Network/Vpn/Ppp/PppEngine.hpp"
#include "Network/Vpn/VpnSettings.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Move.hpp"

namespace network::vpn {

namespace {

using ppp::LogLine;

// Header bits (3.1).
constexpr uint16_t kType = 0x8000, kLength = 0x4000, kSequence = 0x0800, kOffset = 0x0200, kPriority = 0x0100, kVersionMask = 0x000F;
constexpr uint16_t kVersion = 2;
constexpr uint16_t kControlFlags = kType | kLength | kSequence | kVersion;
// Message types (3.2).
constexpr uint16_t kSccrq = 1, kSccrp = 2, kScccn = 3, kStopCcn = 4, kHello = 6, kOcrq = 7, kOcrp = 8, kOccn = 9, kIcrq = 10, kIcrp = 11,
                   kIccn = 12, kCdn = 14, kWen = 15, kSli = 16;
// AVPs (4.4).
constexpr uint16_t kAvpMessageType = 0, kAvpResultCode = 1, kAvpProtocolVersion = 2, kAvpFramingCapabilities = 3, kAvpBearerCapabilities = 4,
                   kAvpTieBreaker = 5, kAvpFirmwareRevision = 6, kAvpHostName = 7, kAvpVendorName = 8, kAvpAssignedTunnel = 9,
                   kAvpReceiveWindow = 10, kAvpChallenge = 11, kAvpChallengeResponse = 13, kAvpAssignedSession = 14, kAvpCallSerial = 15,
                   kAvpBearerType = 18, kAvpFramingType = 19, kAvpTxConnectSpeed = 24, kAvpRandomVector = 36, kAvpSequencingRequired = 39;
constexpr uint16_t kAvpMandatory = 0x8000, kAvpHidden = 0x4000, kAvpLengthMask = 0x03FF;
constexpr uint32_t kFramingSync = 1, kFramingAsync = 2;
constexpr uint16_t kOurWindow = 4;              // control messages this end takes out of order... none: it takes them in order only
constexpr uint32_t kMaxControl = 1024;
constexpr uint32_t kSlots = 8;                   // unacknowledged control messages kept for retransmission
constexpr uint32_t kAckDelayMs = 100;            // an acknowledgement waits this long for a message to ride on (5.8: well under the 1 s timeout)
constexpr uint32_t kFirstTimeoutMs = 1000, kMaxTimeoutMs = 8000;
constexpr uint32_t kSetupTimeoutMs = 60000;
constexpr uint32_t kStopWaitMs = 4000;
constexpr uint32_t kMaxDatagram = 4096;
constexpr uint32_t kMaxSecret = 256;

const char* message_name(uint16_t type) {
  switch (type) {
    case kSccrq: return "SCCRQ";
    case kSccrp: return "SCCRP";
    case kScccn: return "SCCCN";
    case kStopCcn: return "StopCCN";
    case kHello: return "HELLO";
    case kIcrq: return "ICRQ";
    case kIcrp: return "ICRP";
    case kIccn: return "ICCN";
    case kCdn: return "CDN";
    case kWen: return "WEN";
    case kSli: return "SLI";
    default: return "a message";
  }
}

const char* stop_result_text(uint16_t code) {
  switch (code) {
    case 1: return "the server cleared the tunnel";
    case 2: return "the server reports a general error";
    case 3: return "the server already has a tunnel to this computer";
    case 4: return "the server does not allow this computer to connect";
    case 5: return "the server does not speak L2TP version 2";
    case 6: return "the server is shutting down";
    case 7: return "the server reports a protocol state error";
    default: return "the server ended the tunnel";
  }
}

const char* call_result_text(uint16_t code) {
  switch (code) {
    case 1: return "the server reports the call's carrier was lost";
    case 2: return "the server reports a general error on the call";
    case 3: return "the server's administrator ended the call";
    case 4: return "the server has no facilities for the call";
    case 5: return "the server has no facilities for the call (permanent)";
    case 6: return "the server refused the call (invalid destination)";
    case 7: return "the server could not complete the call (no carrier)";
    case 8: return "the server could not complete the call (busy)";
    case 9: return "the server could not complete the call (no dial tone)";
    case 10: return "the server could not complete the call in time";
    case 11: return "the server could not complete the call (no framing)";
    default: return "the server ended the call";
  }
}

uint16_t be16(ConstByteView v) { return static_cast<uint16_t>((v[0] << 8) | v[1]); }
// Sequence numbers are 16-bit and wrap (5.8): a is before b.
bool before(uint16_t a, uint16_t b) { return static_cast<int16_t>(static_cast<uint16_t>(a - b)) < 0; }

void wipe(ByteView bytes) {
  volatile uint8_t* p = bytes.data();
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}

// What a received control message said (only what this end uses).
struct Message {
  uint16_t type = 0;
  bool have_type = false;
  uint16_t result = 0, error = 0;
  bool have_result = false;
  char result_text[96] = {};
  uint32_t result_text_length = 0;
  uint16_t protocol_version = 0;
  uint16_t assigned_tunnel = 0, assigned_session = 0;
  bool have_tunnel = false, have_session = false;
  uint16_t receive_window = 4;
  uint8_t challenge[64] = {};
  uint32_t challenge_length = 0;
  uint8_t response[16] = {};
  bool have_response = false;
  bool sequencing_required = false;
  char host[64] = {};
  uint32_t host_length = 0;
  uint16_t unknown_mandatory = 0;   // the attribute type of an unknown mandatory AVP (0: none)
  bool hidden_unreadable = false;
};

class L2tpTunnel final : public IVpnTunnel, public ppp::IPppLink {
 public:
  L2tpTunnel(const TunnelEnvironment& env, UniquePointer<IDatagramChannel> channel) : env_(env), channel_(util::move(channel)) {}
  ~L2tpTunnel() {
    if (channel_) channel_->close();
    wipe(ByteView(secret_));
  }

  bool start() override;
  void poll() override;
  bool send_packet(ConstByteView ip_packet) override;
  void stop() override;
  TunnelState state() const override { return state_; }
  TunnelError error() const override { return error_; }
  StringView error_text() const override { return StringView(error_text_, error_length_); }
  const TunnelAddresses& addresses() const override { return engine_ ? engine_->addresses() : none_; }
  TunnelStatistics statistics() const override {
    TunnelStatistics s;
    if (engine_) engine_->statistics(&s);
    s.packets_dropped += dropped_;
    return s;
  }
  uint32_t poll_interval_ms() const override {
    const uint32_t mine = ack_pending_ || unacked_ ? 10 : 20;
    const uint32_t theirs = channel_ ? channel_->poll_interval_ms() : 20;
    return mine < theirs ? mine : theirs;
  }
  StringView description() const override { return StringView(description_, description_length_); }

  bool send_frame(ConstByteView frame) override;

 private:
  enum class Step : uint8_t { Idle, Channel, Sccrq, Icrq, Session, Stopping, Done };
  struct Slot {
    bool used = false;
    uint16_t ns = 0;
    uint16_t length = 0;
    uint32_t tries = 0;
    uint64_t due = 0;
    uint32_t timeout = 0;
    uint8_t data[kMaxControl];
  };

  uint64_t now() const { return env_.transport->now_ms(); }
  void fail(TunnelError e, StringView why);
  void finish_closed();
  bool need_secret();
  // Building control messages.
  class Builder;
  bool send_control(Builder& b);
  void send_zlb();
  void retransmit(uint64_t t);
  void read_datagrams();
  void handle_control(ConstByteView datagram);
  bool parse_avps(ConstByteView avps, Message* m);
  void handle_message(const Message& m);
  void handle_data(ConstByteView datagram);
  void send_sccrq();
  void send_stop(uint16_t result, uint16_t error, StringView why);
  void challenge_response(uint8_t type, ConstByteView challenge, uint8_t out[16]);
  void hide(uint16_t attribute, ConstByteView vector, ByteView value);
  void unhide(uint16_t attribute, ConstByteView vector, ConstByteView hidden, ByteView out);
  void set_description();

  TunnelEnvironment env_;
  UniquePointer<IDatagramChannel> channel_;
  TunnelState state_ = TunnelState::Idle;
  TunnelError error_ = TunnelError::None;
  char error_text_[200] = {};
  uint32_t error_length_ = 0;
  char description_[160] = {};
  uint32_t description_length_ = 0;
  TunnelAddresses none_;
  Step step_ = Step::Idle;
  UniquePointer<ppp::EapTlsSetup> eap_setup_;   // (before engine_, which points into it)
  UniquePointer<ppp::PppEngine> engine_;
  ppp::PppConfig config_;
  uint64_t deadline_ = 0;
  // Identifiers.
  uint16_t tunnel_id_ = 0, peer_tunnel_ = 0, session_id_ = 0, peer_session_ = 0, call_serial_ = 0;
  // Reliable delivery (5.8).
  uint16_t ns_ = 0, nr_ = 0;                  // the next Ns we send; the next Ns we expect (what we acknowledge)
  uint16_t peer_window_ = 4;
  Slot slots_[kSlots];
  uint32_t unacked_ = 0;
  bool ack_pending_ = false;
  uint64_t ack_due_ = 0;
  uint32_t max_retries_ = 5;
  uint64_t last_control_ = 0;
  uint32_t hello_ms_ = 60000;
  // Data sequencing, when the server requires it (5.4).
  bool data_sequencing_ = false;
  uint16_t data_ns_ = 0, data_nr_ = 0;
  // Tunnel authentication.
  bool challenge_server_ = false, hide_ = false;
  uint8_t our_challenge_[16] = {};
  uint8_t secret_[kMaxSecret] = {};
  uint32_t secret_length_ = 0;
  bool secret_known_ = false, secret_asked_ = false;
  char host_name_[64] = {};
  uint32_t host_name_length_ = 0;
  uint64_t dropped_ = 0;
  uint8_t datagram_[kMaxDatagram] = {};
};

// A control message under construction: header, then AVPs; send_control fills Ns/Nr and the length.
class L2tpTunnel::Builder {
 public:
  Builder(L2tpTunnel& t, uint16_t type, uint16_t tunnel, uint16_t session) : t_(t), w_(ByteView(buffer_)) {
    w_.be16(kControlFlags);
    w_.be16(0);   // length
    w_.be16(tunnel);
    w_.be16(session);
    w_.be16(0);   // Ns
    w_.be16(0);   // Nr
    type_ = type;
    if (type) u16(kAvpMessageType, type);
  }
  void avp(uint16_t attribute, ConstByteView value, bool mandatory = true, bool hidden = false) {
    if (!hidden) {
      w_.be16(static_cast<uint16_t>((mandatory ? kAvpMandatory : 0) | (6 + value.size())));
      w_.be16(0);
      w_.be16(attribute);
      w_.bytes(value);
      return;
    }
    // Hidden (4.3): a Random Vector AVP first, then the value hidden as Original Length | value, XORed with an MD5 chain.
    uint8_t vector[16];
    if (!t_.env_.random->fill(ByteView(vector))) [[unlikely]] {
      broken_ = true;
      return;
    }
    avp(kAvpRandomVector, ConstByteView(vector));
    uint8_t plain[2 + 256] = {};
    if (value.size() > 256) [[unlikely]] {
      broken_ = true;
      return;
    }
    plain[0] = static_cast<uint8_t>(value.size() >> 8);
    plain[1] = static_cast<uint8_t>(value.size());
    ByteView(plain).subview(2, value.size()).copy_from(value);
    const uint32_t total = static_cast<uint32_t>(2 + value.size());
    const uint32_t padded = (total + 15) & ~15u;
    t_.hide(attribute, ConstByteView(vector), ByteView(plain).first(padded));
    w_.be16(static_cast<uint16_t>((mandatory ? kAvpMandatory : 0) | kAvpHidden | (6 + padded)));
    w_.be16(0);
    w_.be16(attribute);
    w_.bytes(ConstByteView(plain).first(padded));
  }
  void u16(uint16_t attribute, uint16_t value, bool mandatory = true, bool hidden = false) {
    const uint8_t b[2] = {static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)};
    avp(attribute, ConstByteView(b), mandatory, hidden);
  }
  void u32(uint16_t attribute, uint32_t value, bool mandatory = true, bool hidden = false) {
    const uint8_t b[4] = {static_cast<uint8_t>(value >> 24), static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)};
    avp(attribute, ConstByteView(b), mandatory, hidden);
  }
  bool ok() const { return w_.ok() && !broken_; }
  ByteView bytes() { return ByteView(buffer_).first(w_.position()); }
  uint16_t type() const { return type_; }

 private:
  L2tpTunnel& t_;
  uint8_t buffer_[kMaxControl] = {};
  ByteWriter w_;
  uint16_t type_ = 0;
  bool broken_ = false;
};

void L2tpTunnel::fail(TunnelError e, StringView why) {
  if (tunnel_finished(state_)) return;
  if (error_ == TunnelError::None) {
    error_ = e;
    const uint64_t n = why.size() < sizeof error_text_ ? why.size() : sizeof error_text_;
    for (uint64_t i = 0; i < n; ++i) error_text_[i] = why[i];
    error_length_ = static_cast<uint32_t>(n);
    env_.sink->log(LogLine("L2TP: ").s(why).view());
  }
  if (engine_ && !engine_->finished()) engine_->lower_down(e, why);
  if (channel_) channel_->close();
  wipe(ByteView(secret_));
  step_ = Step::Done;
  state_ = TunnelState::Failed;
}

void L2tpTunnel::finish_closed() {
  if (channel_) channel_->close();
  wipe(ByteView(secret_));
  step_ = Step::Done;
  state_ = TunnelState::Closed;
  env_.sink->log(LogLine("L2TP: closed").view());
}

// The tunnel secret, from the vault (or the user), the first time it is needed.
bool L2tpTunnel::need_secret() {
  if (secret_known_) return true;
  if (secret_asked_) return false;
  secret_asked_ = true;
  String value(*env_.allocator);
  if (!env_.secrets->secret(l2tp::secrets::kTunnelSecret, &value) || value.view().empty()) return false;
  const bool fits = value.size() <= sizeof secret_;
  if (fits) {
    ByteView(secret_).first(value.size()).copy_from(value.view().bytes());
    secret_length_ = static_cast<uint32_t>(value.size());
  }
  for (uint64_t i = 0; i < value.size(); ++i) value.set(i, 0);
  if (!fits) return false;
  secret_known_ = true;
  return true;
}

bool L2tpTunnel::start() {
  state_ = TunnelState::Connecting;
  if (!env_.transport || !env_.profile || !env_.sink || !env_.secrets || !env_.random || !env_.allocator) [[unlikely]] {
    fail(TunnelError::Internal, "the tunnel was not given what it needs");
    return false;
  }
  if (!channel_) {
    fail(TunnelError::Internal, "the secure channel for L2TP could not be made");
    return false;
  }
  const VpnSettings& settings = env_.profile->settings;
  ppp::PppConfig defaults;
  defaults.auth = ppp::kAuthMsChapV2 | ppp::kAuthEap;
  defaults.mppe = ppp::MppePolicy::Allow;
  const char* why = nullptr;
  if (!ppp::config_from_settings(settings, defaults, false, &config_, &why)) {
    fail(TunnelError::Configuration, why);
    return false;
  }
  const StringView user = settings.get(keys::kUser).trimmed();
  if (user.empty()) {
    fail(TunnelError::Configuration, "no user name is set (user)");
    return false;
  }
  const uint64_t hello = settings.get_uint(l2tp::keys::kHello, 60);
  const uint64_t retries = settings.get_uint(l2tp::keys::kRetries, 5);
  if (hello < 10 || hello > 3600) {
    fail(TunnelError::Configuration, "l2tp_hello must be 10 to 3600 seconds");
    return false;
  }
  if (retries < 1 || retries > 10) {
    fail(TunnelError::Configuration, "l2tp_retries must be 1 to 10");
    return false;
  }
  hello_ms_ = static_cast<uint32_t>(hello * 1000);
  max_retries_ = static_cast<uint32_t>(retries);
  challenge_server_ = settings.get_bool(l2tp::keys::kTunnelAuth, false);
  hide_ = settings.get_bool(l2tp::keys::kHide, false);
  StringView host = settings.get(l2tp::keys::kHostName).trimmed();
  if (host.empty()) host = "theorycraftos";
  if (host.size() > sizeof host_name_) {
    fail(TunnelError::Configuration, "l2tp_hostname is too long (at most 64 bytes)");
    return false;
  }
  for (uint64_t i = 0; i < host.size(); ++i) host_name_[i] = host[i];
  host_name_length_ = static_cast<uint32_t>(host.size());
  if ((challenge_server_ || hide_) && !need_secret()) {
    fail(TunnelError::Cancelled, "no tunnel secret (l2tp_secret) was given");
    return false;
  }
  if (!env_.random->fill(bytes_of(tunnel_id_)) || !env_.random->fill(bytes_of(session_id_)) || !env_.random->fill(bytes_of(call_serial_))) [[unlikely]] {
    fail(TunnelError::Internal, "no random numbers");
    return false;
  }
  tunnel_id_ |= tunnel_id_ == 0;
  session_id_ |= session_id_ == 0;
  if (!channel_->start()) {
    fail(channel_->error() == TunnelError::None ? TunnelError::Internal : channel_->error(), channel_->error_text());
    return false;
  }
  step_ = Step::Channel;
  deadline_ = 0;
  return true;
}

void L2tpTunnel::hide(uint16_t attribute, ConstByteView vector, ByteView value) {
  // b1 = MD5(attribute type | secret | random vector), c1 = p1 ^ b1, bi = MD5(secret | c(i-1)) (4.3).
  uint8_t block[16];
  for (uint32_t at = 0; at < value.size(); at += 16) {
    crypto::Hasher md5(crypto::HashKind::Md5);
    if (at == 0) {
      const uint8_t type[2] = {static_cast<uint8_t>(attribute >> 8), static_cast<uint8_t>(attribute)};
      md5.update(ConstByteView(type));
      md5.update(ConstByteView(secret_, secret_length_));
      md5.update(vector);
    } else {
      md5.update(ConstByteView(secret_, secret_length_));
      md5.update(ConstByteView(value).subview(at - 16, 16));
    }
    md5.finish(block);
    const uint32_t n = value.size() - at < 16 ? static_cast<uint32_t>(value.size() - at) : 16;
    for (uint32_t i = 0; i < n; ++i) value[at + i] ^= block[i];
  }
  wipe(ByteView(block));
}

void L2tpTunnel::unhide(uint16_t attribute, ConstByteView vector, ConstByteView hidden, ByteView out) {
  uint8_t block[16];
  for (uint32_t at = 0; at < hidden.size(); at += 16) {
    crypto::Hasher md5(crypto::HashKind::Md5);
    if (at == 0) {
      const uint8_t type[2] = {static_cast<uint8_t>(attribute >> 8), static_cast<uint8_t>(attribute)};
      md5.update(ConstByteView(type));
      md5.update(ConstByteView(secret_, secret_length_));
      md5.update(vector);
    } else {
      md5.update(ConstByteView(secret_, secret_length_));
      md5.update(hidden.subview(at - 16, 16));
    }
    md5.finish(block);
    const uint32_t n = hidden.size() - at < 16 ? static_cast<uint32_t>(hidden.size() - at) : 16;
    for (uint32_t i = 0; i < n; ++i) out[at + i] = static_cast<uint8_t>(hidden[at + i] ^ block[i]);
  }
  wipe(ByteView(block));
}

void L2tpTunnel::challenge_response(uint8_t type, ConstByteView challenge, uint8_t out[16]) {
  // MD5(Chap ID = the message type the response travels in | secret | challenge) (5.1.1, RFC 1994).
  crypto::Hasher md5(crypto::HashKind::Md5);
  md5.update(ConstByteView(&type, 1));
  md5.update(ConstByteView(secret_, secret_length_));
  md5.update(challenge);
  md5.finish(out);
}

bool L2tpTunnel::send_control(Builder& b) {
  if (!b.ok()) [[unlikely]] return false;
  ByteView m = b.bytes();
  if (m.size() > kMaxControl) [[unlikely]] return false;
  Slot* slot = nullptr;
  for (Slot& s : slots_)
    if (!s.used) {
      slot = &s;
      break;
    }
  if (!slot) [[unlikely]] return false;
  m[2] = static_cast<uint8_t>(m.size() >> 8);
  m[3] = static_cast<uint8_t>(m.size());
  m[8] = static_cast<uint8_t>(ns_ >> 8);
  m[9] = static_cast<uint8_t>(ns_);
  m[10] = static_cast<uint8_t>(nr_ >> 8);
  m[11] = static_cast<uint8_t>(nr_);
  slot->used = true;
  slot->ns = ns_;
  slot->length = static_cast<uint16_t>(m.size());
  ByteView(slot->data).first(m.size()).copy_from(m);
  slot->tries = 0;
  slot->timeout = kFirstTimeoutMs;
  ++ns_;
  ++unacked_;
  ack_pending_ = false;
  // Within the peer's receive window it goes now; beyond it, it waits for acknowledgements (retransmit() sends it).
  uint32_t ahead = 0;
  for (const Slot& s : slots_) ahead += s.used && before(s.ns, slot->ns);
  if (ahead < peer_window_) {
    slot->due = now() + slot->timeout;
    (void)channel_->send(ConstByteView(slot->data, slot->length));
    slot->tries = 1;
  } else {
    slot->due = now();
  }
  last_control_ = now();
  return true;
}

void L2tpTunnel::send_zlb() {
  // A Zero-Length Body message: an acknowledgement alone (5.8). Not sequenced (Ns is the next, unchanged).
  uint8_t m[12];
  ByteWriter w{ByteView(m)};
  w.be16(kControlFlags);
  w.be16(12);
  w.be16(peer_tunnel_);
  w.be16(0);
  w.be16(ns_);
  w.be16(nr_);
  (void)channel_->send(w.written());
  ack_pending_ = false;
}

void L2tpTunnel::retransmit(uint64_t t) {
  // The oldest unacknowledged messages, within the window, whose time has come.
  uint32_t rank = 0;
  for (uint32_t pass = 0; pass < kSlots; ++pass) {
    Slot* oldest = nullptr;
    for (Slot& s : slots_) {
      if (!s.used) continue;
      uint32_t older = 0;
      for (const Slot& o : slots_) older += o.used && before(o.ns, s.ns);
      if (older == rank) {
        oldest = &s;
        break;
      }
    }
    if (!oldest || rank >= peer_window_) return;
    ++rank;
    if (t < oldest->due) continue;
    if (oldest->tries > max_retries_) {
      LogLine why("the server did not acknowledge ");
      why.s(message_name(be16(ConstByteView(oldest->data, oldest->length).subview(18, 2)))).s(" after ").u(max_retries_).s(" retransmissions");
      return fail(TunnelError::Timeout, why.view());
    }
    // Nr is refreshed: it may have moved since.
    oldest->data[10] = static_cast<uint8_t>(nr_ >> 8);
    oldest->data[11] = static_cast<uint8_t>(nr_);
    (void)channel_->send(ConstByteView(oldest->data, oldest->length));
    if (oldest->tries) oldest->timeout = oldest->timeout * 2 < kMaxTimeoutMs ? oldest->timeout * 2 : kMaxTimeoutMs;
    ++oldest->tries;
    oldest->due = t + oldest->timeout;
    ack_pending_ = false;
  }
}

void L2tpTunnel::send_sccrq() {
  Builder b(*this, kSccrq, 0, 0);
  b.u16(kAvpProtocolVersion, 0x0100);
  b.avp(kAvpHostName, ConstByteView(reinterpret_cast<const uint8_t*>(host_name_), host_name_length_));
  b.u32(kAvpFramingCapabilities, kFramingSync | kFramingAsync);
  b.u32(kAvpBearerCapabilities, 0, false);
  b.u16(kAvpFirmwareRevision, 0x0100, false);
  static const char kVendor[] = "TheoryCraftOS";
  b.avp(kAvpVendorName, ConstByteView(reinterpret_cast<const uint8_t*>(kVendor), sizeof kVendor - 1), false);
  b.u16(kAvpAssignedTunnel, tunnel_id_);
  b.u16(kAvpReceiveWindow, kOurWindow);
  if (challenge_server_) {
    if (!env_.random->fill(ByteView(our_challenge_))) [[unlikely]] return fail(TunnelError::Internal, "no random numbers");
    b.avp(kAvpChallenge, ConstByteView(our_challenge_));
  }
  if (!send_control(b)) return fail(TunnelError::Internal, "the SCCRQ could not be sent");
  step_ = Step::Sccrq;
  deadline_ = now() + kSetupTimeoutMs;
  env_.sink->log(LogLine("L2TP: starting the control connection (tunnel ").u(tunnel_id_).s(")").view());
}

void L2tpTunnel::send_stop(uint16_t result, uint16_t error, StringView why) {
  Builder b(*this, kStopCcn, peer_tunnel_, 0);
  b.u16(kAvpAssignedTunnel, tunnel_id_);
  uint8_t value[4 + 64];
  ByteWriter w{ByteView(value)};
  w.be16(result);
  w.be16(error);
  w.bytes(why.bytes().first(why.size() < 64 ? why.size() : 64));
  b.avp(kAvpResultCode, w.written());
  (void)send_control(b);
}

bool L2tpTunnel::parse_avps(ConstByteView avps, Message* m) {
  ByteReader in(avps);
  ConstByteView vector;
  bool first = true;
  while (in.remaining()) {
    const uint16_t bits = in.be16();
    const uint16_t vendor = in.be16();
    const uint16_t attribute = in.be16();
    const uint32_t length = bits & kAvpLengthMask;
    if (!in.ok() || length < 6 || length - 6 > in.remaining() || (bits & 0x3C00)) [[unlikely]] return false;
    ConstByteView value = in.take(length - 6);
    // The Message Type AVP comes first, unhidden (4.4.1).
    if (first) {
      if (vendor != 0 || attribute != kAvpMessageType || (bits & kAvpHidden) || value.size() != 2) [[unlikely]] return false;
      m->type = be16(value);
      m->have_type = true;
      first = false;
      continue;
    }
    uint8_t revealed[1024];
    if (bits & kAvpHidden) {
      if (vector.empty() || !need_secret() || value.size() > sizeof revealed || value.size() < 2) {
        m->hidden_unreadable = true;
        continue;
      }
      unhide(attribute, vector, value, ByteView(revealed));
      const uint32_t original = (uint32_t{revealed[0]} << 8) | revealed[1];
      if (original > value.size() - 2) {
        m->hidden_unreadable = true;
        continue;
      }
      value = ConstByteView(revealed).subview(2, original);
    }
    if (vendor != 0) {
      if (bits & kAvpMandatory) m->unknown_mandatory = attribute ? attribute : 0xFFFF;
      continue;
    }
    switch (attribute) {
      case kAvpResultCode:
        if (value.size() < 2) return false;
        m->result = be16(value);
        m->error = value.size() >= 4 ? be16(value.subview(2, 2)) : 0;
        if (value.size() > 4) {
          const ConstByteView text = value.dropped(4);
          const uint32_t n = text.size() < sizeof m->result_text ? static_cast<uint32_t>(text.size()) : sizeof m->result_text;
          for (uint32_t i = 0; i < n; ++i) m->result_text[i] = text[i] >= 0x20 && text[i] < 0x7F ? static_cast<char>(text[i]) : '?';
          m->result_text_length = n;
        }
        m->have_result = true;
        break;
      case kAvpProtocolVersion:
        if (value.size() != 2) return false;
        m->protocol_version = be16(value);
        break;
      case kAvpAssignedTunnel:
        if (value.size() != 2) return false;
        m->assigned_tunnel = be16(value);
        m->have_tunnel = true;
        break;
      case kAvpAssignedSession:
        if (value.size() != 2) return false;
        m->assigned_session = be16(value);
        m->have_session = true;
        break;
      case kAvpReceiveWindow:
        if (value.size() != 2) return false;
        m->receive_window = be16(value);
        break;
      case kAvpChallenge:
        if (value.empty() || value.size() > sizeof m->challenge) return false;
        ByteView(m->challenge).first(value.size()).copy_from(value);
        m->challenge_length = static_cast<uint32_t>(value.size());
        break;
      case kAvpChallengeResponse:
        if (value.size() != 16) return false;
        ByteView(m->response).copy_from(value);
        m->have_response = true;
        break;
      case kAvpRandomVector:
        if (value.empty()) return false;
        vector = value;
        break;
      case kAvpSequencingRequired: m->sequencing_required = true; break;
      case kAvpHostName: {
        const uint32_t n = value.size() < sizeof m->host ? static_cast<uint32_t>(value.size()) : sizeof m->host;
        for (uint32_t i = 0; i < n; ++i) m->host[i] = value[i] >= 0x20 && value[i] < 0x7F ? static_cast<char>(value[i]) : '?';
        m->host_length = n;
        break;
      }
      case kAvpFramingCapabilities: case kAvpBearerCapabilities: case kAvpTieBreaker: case kAvpFirmwareRevision: case kAvpVendorName:
      case kAvpCallSerial: case kAvpBearerType: case kAvpFramingType: case kAvpTxConnectSpeed: case 12: case 16: case 17: case 20: case 21:
      case 22: case 23: case 25: case 26: case 27: case 28: case 29: case 30: case 31: case 32: case 33: case 34: case 35: case 37: case 38:
      case 46: case 47:
        break;   // known, and nothing this end needs from them
      default:
        if (bits & kAvpMandatory) m->unknown_mandatory = attribute;
        break;
    }
  }
  return !first;
}

void L2tpTunnel::read_datagrams() {
  for (int k = 0; k < 64; ++k) {
    uint32_t n = 0;
    if (!channel_->receive(ByteView(datagram_), &n)) return;
    const ConstByteView d(datagram_, n);
    if (d.size() < 6 || (be16(d) & kVersionMask) != kVersion) {
      ++dropped_;
      continue;
    }
    if (be16(d) & kType) handle_control(d);
    else handle_data(d);
    if (tunnel_finished(state_)) return;
  }
}

void L2tpTunnel::handle_control(ConstByteView d) {
  ByteReader in(d);
  const uint16_t flags = in.be16();
  const uint16_t length = in.be16();
  const uint16_t tunnel = in.be16();
  in.skip(2);   // session
  const uint16_t ns = in.be16(), nr = in.be16();
  // A control message has L and S set, O and P clear (3.1).
  if (!in.ok() || (flags & (kLength | kSequence)) != (kLength | kSequence) || (flags & (kOffset | kPriority)) || length < 12 || length > d.size()) [[unlikely]] {
    ++dropped_;
    return;
  }
  if (tunnel != tunnel_id_) {   // (not ours: a stale tunnel, or a forgery)
    ++dropped_;
    return;
  }
  // Acknowledgements: every message of ours before Nr is done with.
  for (Slot& s : slots_)
    if (s.used && before(s.ns, nr)) {
      s.used = false;
      --unacked_;
    }
  last_control_ = now();
  if (length == 12) return;   // a ZLB: only the acknowledgement
  if (ns != nr_) {
    // A repeat (our acknowledgement was lost: acknowledge again) or one from beyond a gap (dropped: it will come again in order).
    if (before(ns, nr_)) send_zlb();
    ++dropped_;
    return;
  }
  Message m;
  if (!parse_avps(d.subview(12, length - 12), &m)) [[unlikely]] {
    ++dropped_;
    return;   // (not acknowledged: a malformed message is as good as lost)
  }
  ++nr_;
  ack_pending_ = true;
  ack_due_ = now() + kAckDelayMs;
  handle_message(m);
}

void L2tpTunnel::handle_message(const Message& m) {
  if (m.unknown_mandatory) {
    LogLine why("the server sent an attribute this client does not know, marked mandatory (");
    why.u(m.unknown_mandatory).s(")");
    // 4.2: an unknown mandatory AVP ends the tunnel (in a tunnel message) or the session (in a session message); there is one of each.
    send_stop(2, 8, "unknown mandatory AVP");
    return fail(TunnelError::Protocol, why.view());
  }
  switch (m.type) {
    case kSccrp: {
      if (step_ != Step::Sccrq) return;
      if (!m.have_tunnel || m.assigned_tunnel == 0) return fail(TunnelError::Protocol, "the server's SCCRP has no tunnel ID");
      peer_tunnel_ = m.assigned_tunnel;
      peer_window_ = m.receive_window ? m.receive_window : 4;
      if (m.protocol_version != 0x0100) {
        send_stop(5, 0, "protocol version");
        return fail(TunnelError::Unsupported, "the server does not speak L2TP version 2 (1.0)");
      }
      if (m.hidden_unreadable) {
        send_stop(4, 0, "hidden AVPs without a shared secret");
        return fail(TunnelError::Authentication, "the server hides attributes with a tunnel secret this end does not have (l2tp_secret)");
      }
      if (challenge_server_) {
        uint8_t expected[16];
        challenge_response(kSccrp, ConstByteView(our_challenge_), expected);
        const bool ok = m.have_response && crypto::equal_constant_time(expected, m.response, 16);
        wipe(ByteView(expected));
        if (!ok) {
          send_stop(4, 0, "tunnel authentication failed");
          return fail(TunnelError::ServerIdentity, m.have_response ? "the server's answer to the tunnel challenge is wrong (l2tp_secret)"
                                                                   : "the server did not answer the tunnel challenge (l2tp_tunnel_auth)");
        }
      }
      Builder cn(*this, kScccn, peer_tunnel_, 0);
      if (m.challenge_length) {
        if (!need_secret()) {
          send_stop(4, 0, "no shared secret");
          return fail(TunnelError::Authentication, "the server requires tunnel authentication, and no tunnel secret (l2tp_secret) was given");
        }
        uint8_t response[16];
        challenge_response(kScccn, ConstByteView(m.challenge, m.challenge_length), response);
        cn.avp(kAvpChallengeResponse, ConstByteView(response));
        wipe(ByteView(response));
      }
      if (!send_control(cn)) return fail(TunnelError::Internal, "the SCCCN could not be sent");
      LogLine line("L2TP: control connection up (server tunnel ");
      line.u(peer_tunnel_);
      if (m.host_length) line.s(", ").s(StringView(m.host, m.host_length));
      line.s(")");
      env_.sink->log(line.view());
      // The session (5.4.1, incoming call).
      Builder rq(*this, kIcrq, peer_tunnel_, 0);
      rq.u16(kAvpAssignedSession, session_id_, true, hide_);
      rq.u32(kAvpCallSerial, call_serial_, true, hide_);
      rq.u32(kAvpBearerType, 0, false);
      if (!send_control(rq)) return fail(TunnelError::Internal, "the ICRQ could not be sent");
      step_ = Step::Icrq;
      return;
    }
    case kIcrp: {
      if (step_ != Step::Icrq) return;
      if (!m.have_session || m.assigned_session == 0) {
        if (m.hidden_unreadable) return fail(TunnelError::Authentication, "the server hides attributes with a tunnel secret this end does not have (l2tp_secret)");
        return fail(TunnelError::Protocol, "the server's ICRP has no session ID");
      }
      peer_session_ = m.assigned_session;
      Builder cn(*this, kIccn, peer_tunnel_, peer_session_);
      cn.u32(kAvpTxConnectSpeed, 100000000);
      cn.u32(kAvpFramingType, kFramingSync);
      if (!send_control(cn)) return fail(TunnelError::Internal, "the ICCN could not be sent");
      data_sequencing_ = m.sequencing_required;
      step_ = Step::Session;
      deadline_ = 0;
      env_.sink->log(LogLine("L2TP: session ").u(session_id_).s(" up (server session ").u(peer_session_).s(")").view());
      if (!engine_->start(env_.profile->settings.get(keys::kUser).trimmed(), now())) return fail(engine_->error(), engine_->error_text());
      return;
    }
    case kStopCcn: {
      LogLine why(stop_result_text(m.result));
      if (m.result_text_length) why.s(": ").s(StringView(m.result_text, m.result_text_length));
      // Acknowledge it at once; the server waits for that before it forgets the tunnel (5.7).
      send_zlb();
      if (step_ == Step::Stopping) return finish_closed();
      if (engine_ && engine_->running()) {
        engine_->lower_down(TunnelError::None, StringView());
        env_.sink->log(LogLine("L2TP: ").s(why.view()).view());
        return finish_closed();
      }
      return fail(m.result == 4 ? TunnelError::Authentication : m.result == 5 ? TunnelError::Unsupported : TunnelError::Protocol, why.view());
    }
    case kCdn: {
      LogLine why(call_result_text(m.result));
      if (m.result_text_length) why.s(": ").s(StringView(m.result_text, m.result_text_length));
      if (step_ == Step::Stopping) return;
      if (engine_ && !engine_->finished()) {
        if (engine_->running()) engine_->lower_down(TunnelError::None, StringView());
        else engine_->lower_down(TunnelError::Protocol, why.view());
      }
      env_.sink->log(LogLine("L2TP: ").s(why.view()).view());
      if (engine_ && engine_->phase() == ppp::PppEngine::Phase::Failed) {
        send_stop(1, 0, StringView());
        return fail(engine_->error(), engine_->error_text());
      }
      // The only session is gone: so is the tunnel.
      send_stop(1, 0, StringView());
      step_ = Step::Stopping;
      deadline_ = now() + kStopWaitMs;
      state_ = TunnelState::Closing;
      return;
    }
    case kHello: return;
    case kSli: case kWen: return;   // (ACCM and line errors mean nothing to a synchronous link over IP)
    case kSccrq: case kScccn: case kIcrq: case kIccn: case kOcrq: case kOcrp: case kOccn:
    default:
      // A LAC is not called: a server asking for a tunnel or a call here is refused (an SCCRQ with a StopCCN, a call with a CDN).
      if (m.type == kIcrq || m.type == kOcrq) {
        Builder b(*this, kCdn, peer_tunnel_, m.have_session ? m.assigned_session : 0);
        const uint8_t result[4] = {0, 4, 0, 0};   // no facilities
        b.avp(kAvpResultCode, ConstByteView(result));
        b.u16(kAvpAssignedSession, 0);
        (void)send_control(b);
      }
      return;
  }
}

void L2tpTunnel::handle_data(ConstByteView d) {
  ByteReader in(d);
  const uint16_t flags = in.be16();
  uint32_t length = static_cast<uint32_t>(d.size());
  if (flags & kLength) length = in.be16();
  const uint16_t tunnel = in.be16(), session = in.be16();
  if (flags & kSequence) {
    const uint16_t ns = in.be16();
    in.skip(2);
    // With sequencing (5.4), older data is dropped; data from beyond a gap is taken (PPP copes with loss).
    if (data_sequencing_ && before(ns, data_nr_)) {
      ++dropped_;
      return;
    }
    data_nr_ = static_cast<uint16_t>(ns + 1);
  }
  if (flags & kOffset) in.skip(in.be16());
  if (!in.ok() || length > d.size() || length < in.position() || tunnel != tunnel_id_ || session != session_id_ || step_ != Step::Session) {
    ++dropped_;
    return;
  }
  engine_->input(d.subview(in.position(), length - in.position()), now());
}

bool L2tpTunnel::send_frame(ConstByteView frame) {
  if (step_ != Step::Session && step_ != Step::Stopping) return false;
  uint8_t header[10];
  ByteWriter w{ByteView(header)};
  w.be16(static_cast<uint16_t>(kVersion | (data_sequencing_ ? kSequence : 0)));
  w.be16(peer_tunnel_);
  w.be16(peer_session_);
  if (data_sequencing_) {
    w.be16(data_ns_++);
    w.be16(data_nr_);
  }
  const uint32_t total = static_cast<uint32_t>(w.position() + frame.size());
  if (total > sizeof datagram_ || total > channel_->max_datagram()) [[unlikely]] {
    ++dropped_;
    return false;
  }
  uint8_t out[kMaxDatagram];
  ByteView(out).first(w.position()).copy_from(w.written());
  ByteView(out).subview(w.position(), frame.size()).copy_from(frame);
  return channel_->send(ConstByteView(out, total));
}

void L2tpTunnel::set_description() {
  LogLine line("L2TP");
  const StringView channel = channel_->description();
  if (!channel.empty()) line.s(" over ").s(channel);
  line.s(", ").s(engine_->description());
  const StringView text = line.view();
  description_length_ = static_cast<uint32_t>(text.size() < sizeof description_ ? text.size() : sizeof description_);
  for (uint32_t i = 0; i < description_length_; ++i) description_[i] = text[i];
}

void L2tpTunnel::poll() {
  if (tunnel_finished(state_) || state_ == TunnelState::Idle) return;
  channel_->poll();
  const uint64_t t = now();
  const IDatagramChannel::State cs = channel_->state();
  if (cs == IDatagramChannel::State::Failed) {
    return fail(channel_->error() == TunnelError::None ? TunnelError::Protocol : channel_->error(), channel_->error_text());
  }
  if (cs == IDatagramChannel::State::Closed) {
    if (step_ == Step::Stopping) return finish_closed();
    return fail(TunnelError::Timeout, "the secure channel to the server closed");
  }
  if (step_ == Step::Channel) {
    if (cs != IDatagramChannel::State::Ready) return;
    // The PPP frames must fit the channel with the L2TP data header (6 bytes, 10 with sequence numbers) in front.
    const uint32_t room = channel_->max_datagram();
    if (room < 128 + 10) return fail(TunnelError::Internal, "the secure channel carries datagrams too small for PPP");
    config_.link_mtu = static_cast<uint16_t>(room - 10 < 1500 ? room - 10 : 1500);
    engine_ = UniquePointer<ppp::PppEngine>::make(*env_.allocator, *env_.allocator, config_, *this, *env_.sink, *env_.secrets, *env_.random);
    if (!engine_) [[unlikely]] return fail(TunnelError::Internal, "out of memory");
    if (ppp::EapTlsSetup::wanted(config_)) {
      // EAP-TLS and PEAP: this computer's certificate and the check of the EAP server's (Ppp/PppEapTls.hpp).
      eap_setup_ = UniquePointer<ppp::EapTlsSetup>::make(*env_.allocator, env_, config_);
      TunnelError eap_error = TunnelError::Internal;
      const char* eap_why = "out of memory";
      if (!eap_setup_ || !eap_setup_->load(&eap_error, &eap_why)) return fail(eap_error, eap_why);
      engine_->set_eap_tls(eap_setup_->peer_config());
    }
    send_sccrq();
    if (tunnel_finished(state_)) return;
  }
  read_datagrams();
  if (tunnel_finished(state_)) return;
  retransmit(t);
  if (tunnel_finished(state_)) return;
  if (ack_pending_ && t >= ack_due_) send_zlb();
  if (deadline_ && t >= deadline_) {
    if (step_ == Step::Stopping) return finish_closed();
    send_stop(2, 0, "timeout");
    return fail(TunnelError::Timeout, "the server did not set up the tunnel in time");
  }
  // HELLO keepalive (6.5): a reliable message after a quiet spell; if it is never acknowledged, retransmit() gives the tunnel up.
  if (step_ == Step::Session && t - last_control_ >= hello_ms_) {
    Builder b(*this, kHello, peer_tunnel_, 0);
    (void)send_control(b);
  }
  if (engine_ && (step_ == Step::Session || step_ == Step::Stopping)) {
    engine_->poll(t);
    if (engine_->phase() == ppp::PppEngine::Phase::Failed && step_ == Step::Session) {
      // The call and the tunnel end with it.
      Builder b(*this, kCdn, peer_tunnel_, peer_session_);
      const uint8_t result[4] = {0, 3, 0, 0};   // administrative
      b.avp(kAvpResultCode, ConstByteView(result));
      b.u16(kAvpAssignedSession, session_id_);
      (void)send_control(b);
      send_stop(1, 0, StringView());
      return fail(engine_->error(), engine_->error_text());
    }
    if (engine_->running() && state_ == TunnelState::Connecting) {
      set_description();
      state_ = TunnelState::Up;
    }
    if (engine_->finished() && step_ == Step::Session) {
      if (!engine_->running() && state_ != TunnelState::Closing) env_.sink->log(LogLine("L2TP: the PPP link ended").view());
      Builder b(*this, kCdn, peer_tunnel_, peer_session_);
      const uint8_t result[4] = {0, 3, 0, 0};
      b.avp(kAvpResultCode, ConstByteView(result));
      b.u16(kAvpAssignedSession, session_id_);
      (void)send_control(b);
      send_stop(1, 0, StringView());
      step_ = Step::Stopping;
      deadline_ = t + kStopWaitMs;
      if (state_ != TunnelState::Closing) state_ = TunnelState::Closing;
    }
  }
  if (step_ == Step::Stopping && unacked_ == 0) return finish_closed();   // the StopCCN was acknowledged
}

bool L2tpTunnel::send_packet(ConstByteView ip_packet) {
  if (state_ != TunnelState::Up || !engine_) return false;
  return engine_->send_ip(ip_packet, now());
}

void L2tpTunnel::stop() {
  if (tunnel_finished(state_)) return;
  if (state_ == TunnelState::Idle) {
    state_ = TunnelState::Closed;
    return;
  }
  if (state_ == TunnelState::Up && engine_ && step_ == Step::Session) {
    // LCP Terminate; once PPP is down (poll), CDN and StopCCN, and the tunnel closes when the server acknowledges them.
    state_ = TunnelState::Closing;
    engine_->close(now());
    return;
  }
  if (step_ == Step::Sccrq || step_ == Step::Icrq || step_ == Step::Session) {
    if (peer_tunnel_) send_stop(6, 0, "closing");
  }
  if (engine_ && !engine_->finished()) engine_->lower_down(TunnelError::None, StringView());
  finish_closed();
}

}  // namespace

UniquePointer<IVpnTunnel> make_l2tp_tunnel_over(const TunnelEnvironment& env, UniquePointer<IDatagramChannel> channel) {
  if (!env.allocator) return UniquePointer<IVpnTunnel>();
  return UniquePointer<IVpnTunnel>(UniquePointer<L2tpTunnel>::make(*env.allocator, env, util::move(channel)));
}

}  // namespace network::vpn
