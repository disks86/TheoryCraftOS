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

// PPTP (RFC 2637), the client side (the PNS): a TCP control connection to port 1723 (Start-Control-Connection, Outgoing-Call,
// Set-Link-Info, Echo, Call-Clear, Stop-Control-Connection), and the call's PPP frames in Enhanced GRE (IP protocol 47) with sequence
// and acknowledgement numbers, a receive window, and a small reorder buffer for frames that arrive out of order. PPP signs in with
// MS-CHAPv2 and encrypts with 128-bit MPPE, both mandatory (see Ppp/PppSettings.hpp for the settings): that is all PPTP has, and it
// can be broken offline from a captured sign-in, so the connection says so in its log.
#include "Network/Vpn/IVpnTunnel.hpp"
#include "Network/Vpn/Ppp/LogLine.hpp"
#include "Network/Vpn/Ppp/Mppe.hpp"
#include "Network/Vpn/Ppp/PppEapTls.hpp"
#include "Network/Vpn/Ppp/PppEngine.hpp"
#include "Utility/ByteStream.hpp"

namespace network::vpn {

namespace {

using ppp::LogLine;

constexpr uint32_t kMagicCookie = 0x1A2B3C4D;
constexpr uint16_t kMessageControl = 1;
// Control message types (RFC 2637 2.1).
constexpr uint16_t kStartRequest = 1, kStartReply = 2, kStopRequest = 3, kStopReply = 4, kEchoRequest = 5, kEchoReply = 6;
constexpr uint16_t kOutgoingRequest = 7, kOutgoingReply = 8, kIncomingRequest = 9, kCallClearRequest = 12, kDisconnectNotify = 13;
constexpr uint16_t kWanErrorNotify = 14, kSetLinkInfo = 15;
constexpr uint8_t kGreProtocol = 47;
constexpr uint16_t kGrePpp = 0x880B;
constexpr uint16_t kReceiveWindow = 64;          // what this end takes before acknowledging (RFC 2637 4.4)
constexpr uint32_t kReorderSlots = 16;
constexpr uint32_t kReorderWaitMs = 100;         // how long a gap is waited for before the frames behind it are delivered
constexpr uint32_t kAckDelayMs = 50;             // how long an acknowledgement waits for a data frame to ride on
constexpr uint32_t kSetupTimeoutMs = 30000;
constexpr uint32_t kEchoIdleMs = 60000;          // RFC 2637 2.12/2.13: an Echo-Request after 60 seconds of silence, an answer within 60
constexpr uint32_t kGoodbyeTimeoutMs = 3000;
constexpr uint32_t kMaxControl = 512;

const char* start_result_text(uint8_t code) {
  switch (code) {
    case 2: return "the server refused the control connection (general error)";
    case 3: return "the server already has a control connection from this computer";
    case 4: return "the server does not allow this computer to connect";
    case 5: return "the server does not speak this PPTP version";
    default: return "the server refused the control connection";
  }
}

const char* call_result_text(uint8_t code) {
  switch (code) {
    case 2: return "the server could not place the call (general error)";
    case 3: return "the server could not place the call (no carrier)";
    case 4: return "the server is busy";
    case 5: return "the server could not place the call (no dial tone)";
    case 6: return "the server could not place the call (time-out)";
    case 7: return "the server does not accept calls from this computer";
    default: return "the server refused the call";
  }
}

class PptpTunnel final : public IVpnTunnel, public ppp::IPppLink {
 public:
  explicit PptpTunnel(const TunnelEnvironment& env) : env_(env) {}
  ~PptpTunnel() {
    if (tcp_) tcp_->abort();
    if (gre_) gre_->close();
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
    s.packets_dropped += gre_dropped_;
    return s;
  }
  uint32_t poll_interval_ms() const override { return reorder_count_ || ack_pending_ ? 5 : 20; }
  StringView description() const override { return StringView(description_, description_length_); }

  // IPppLink
  bool send_frame(ConstByteView frame) override;

 private:
  enum class Step : uint8_t { Idle, Connecting, StartSent, CallSent, Call, ClearSent, StopSent, Done };
  struct Held {
    bool used = false;
    uint32_t sequence = 0;
    uint64_t arrived_ms = 0;
    uint16_t length = 0;
    uint8_t data[1600];
  };

  uint64_t now() const { return env_.transport->now_ms(); }
  void fail(TunnelError e, StringView why);
  void finish_closed();
  bool send_control(uint16_t type, ConstByteView body);
  void read_control();
  void handle_control(uint16_t type, ConstByteView body);
  void read_gre();
  void handle_gre(ConstByteView packet);
  void deliver_frame(ConstByteView frame);
  void flush_reorder(bool force);
  bool send_gre(ConstByteView payload, bool data);
  void begin_goodbye();
  void set_description();

  TunnelEnvironment env_;
  TunnelState state_ = TunnelState::Idle;
  TunnelError error_ = TunnelError::None;
  char error_text_[200] = {};
  uint32_t error_length_ = 0;
  char description_[96] = {};
  uint32_t description_length_ = 0;
  TunnelAddresses none_;
  Step step_ = Step::Idle;
  SharedPointer<ITcpSocket> tcp_;
  SharedPointer<IRawSocket> gre_;
  UniquePointer<ppp::EapTlsSetup> eap_setup_;   // (before engine_, which points into it)
  UniquePointer<ppp::PppEngine> engine_;
  ppp::PppConfig config_;
  uint64_t step_deadline_ = 0;
  uint64_t last_control_ms_ = 0;
  bool echo_outstanding_ = false;
  uint32_t echo_id_ = 0;
  uint16_t call_id_ = 0, peer_call_id_ = 0, call_serial_ = 0;
  uint16_t peer_window_ = kReceiveWindow;
  bool closing_ = false;
  bool ppp_started_ = false;

  // GRE sequence state.
  uint32_t send_sequence_ = 0;                // the next to send
  bool peer_acked_any_ = false;
  uint32_t peer_ack_ = 0;                     // the highest of ours the peer acknowledged
  uint64_t window_full_since_ = 0;
  bool have_received_ = false;
  uint32_t expected_ = 0;                     // the next sequence number to deliver
  uint32_t last_received_ = 0;                // the highest delivered (what we acknowledge)
  bool ack_pending_ = false;
  uint64_t ack_due_ = 0;
  Held held_[kReorderSlots];
  uint32_t reorder_count_ = 0;
  uint64_t gre_dropped_ = 0;

  uint8_t control_[kMaxControl * 2] = {};
  uint32_t control_length_ = 0;
  uint8_t packet_[2048] = {};
};

void PptpTunnel::fail(TunnelError e, StringView why) {
  if (tunnel_finished(state_)) return;
  if (error_ == TunnelError::None) {
    error_ = e;
    const uint64_t n = why.size() < sizeof error_text_ ? why.size() : sizeof error_text_;
    for (uint64_t i = 0; i < n; ++i) error_text_[i] = why[i];
    error_length_ = static_cast<uint32_t>(n);
    env_.sink->log(LogLine("PPTP: ").s(why).view());
  }
  if (engine_ && !engine_->finished()) engine_->lower_down(e, why);
  if (tcp_) tcp_->abort();
  if (gre_) gre_->close();
  step_ = Step::Done;
  state_ = TunnelState::Failed;
}

void PptpTunnel::finish_closed() {
  if (tcp_) tcp_->close();
  if (gre_) gre_->close();
  step_ = Step::Done;
  state_ = TunnelState::Closed;
  env_.sink->log(LogLine("PPTP: closed").view());
}

bool PptpTunnel::start() {
  state_ = TunnelState::Connecting;
  if (!env_.transport || !env_.profile || !env_.sink || !env_.secrets || !env_.random || !env_.allocator) [[unlikely]] {
    fail(TunnelError::Internal, "the tunnel was not given what it needs");
    return false;
  }
  ppp::PppConfig defaults;
  defaults.auth = ppp::kAuthMsChapV2;
  defaults.mppe = ppp::MppePolicy::Require;
  defaults.mppe_bits = ppp::kMppe128;
  const char* why = nullptr;
  if (!ppp::config_from_settings(env_.profile->settings, defaults, true, &config_, &why)) {
    fail(TunnelError::Configuration, why);
    return false;
  }
  // GRE adds 16 bytes (with sequence and acknowledgement numbers) to the frame, IP 20 (or 40).
  const uint32_t ip_header = env_.server_address.v6 ? 40 : 20;
  config_.link_mtu = static_cast<uint16_t>(1500 - ip_header - 16);
  const StringView user = env_.profile->settings.get(keys::kUser).trimmed();
  if (user.empty()) {
    fail(TunnelError::Configuration, "no user name is set (user)");
    return false;
  }
  engine_ = UniquePointer<ppp::PppEngine>::make(*env_.allocator, *env_.allocator, config_, *this, *env_.sink, *env_.secrets, *env_.random);
  if (!engine_) [[unlikely]] {
    fail(TunnelError::Internal, "out of memory");
    return false;
  }
  if (ppp::EapTlsSetup::wanted(config_)) {
    // EAP-TLS and PEAP: this computer's certificate and the check of the EAP server's (Ppp/PppEapTls.hpp).
    eap_setup_ = UniquePointer<ppp::EapTlsSetup>::make(*env_.allocator, env_, config_);
    TunnelError eap_error = TunnelError::Internal;
    const char* eap_why = "out of memory";
    if (!eap_setup_ || !eap_setup_->load(&eap_error, &eap_why)) {
      fail(eap_error, eap_why);
      return false;
    }
    engine_->set_eap_tls(eap_setup_->peer_config());
  }
  env_.sink->log(LogLine("PPTP: warning: PPTP's security (MS-CHAPv2 sign-in, MPPE encryption) is broken; a captured connection can be "
                         "decrypted. Use it only for servers that offer nothing else.").view());
  gre_ = env_.transport->raw_open(env_.server_address.v6, kGreProtocol, RawKind::Packets, 0);
  if (!gre_) {
    fail(TunnelError::Internal, "the network stack cannot send or receive GRE (IP protocol 47)");
    return false;
  }
  tcp_ = env_.transport->tcp_open();
  if (!tcp_ || !tcp_->connect_ip(env_.server_address, env_.port ? env_.port : 1723)) {
    fail(TunnelError::Unreachable, "could not open a TCP connection to the server");
    return false;
  }
  (void)env_.random->fill(bytes_of(call_id_));
  if (call_id_ == 0) call_id_ = 1;
  step_ = Step::Connecting;
  step_deadline_ = now() + kSetupTimeoutMs;
  LogLine line("PPTP: connecting to ");
  line.ip(env_.server_address).s(" port ").u(env_.port ? env_.port : 1723);
  env_.sink->log(line.view());
  return true;
}

bool PptpTunnel::send_control(uint16_t type, ConstByteView body) {
  uint8_t message[kMaxControl];
  ByteWriter w{ByteView(message)};
  w.be16(static_cast<uint16_t>(12 + body.size()));
  w.be16(kMessageControl);
  w.be32(kMagicCookie);
  w.be16(type);
  w.be16(0);
  w.bytes(body);
  if (!w.ok() || !tcp_) [[unlikely]] return false;
  const ConstByteView all = w.written();
  return tcp_->send(all) == all.size();   // (control messages are small: the send buffer has room for them)
}

// A text field of `size` bytes, zero-padded.
void put_text(ByteWriter& w, StringView text, uint32_t size) {
  const uint64_t n = text.size() < size - 1 ? text.size() : size - 1;
  w.bytes(text.bytes().first(n));
  w.zeros(size - n);
}

void PptpTunnel::read_control() {
  for (;;) {
    if (control_length_ < sizeof control_) {
      const uint32_t n = tcp_->receive(ByteView(control_).subview(control_length_));
      control_length_ += n;
    }
    if (control_length_ < 2) return;
    const uint32_t length = (uint32_t{control_[0]} << 8) | control_[1];
    if (length < 12 || length > kMaxControl) [[unlikely]] {
      fail(TunnelError::Protocol, "the server sent a control message of an impossible length");
      return;
    }
    if (control_length_ < length) return;
    ByteReader in(ConstByteView(control_, length));
    in.skip(2);
    const uint16_t message_type = in.be16();
    const uint32_t magic = in.be32();
    const uint16_t type = in.be16();
    in.skip(2);
    if (magic != kMagicCookie || message_type != kMessageControl) [[unlikely]] {
      fail(TunnelError::Protocol, "the server's control message has a bad magic cookie: this is not a PPTP server");
      return;
    }
    last_control_ms_ = now();
    handle_control(type, ConstByteView(control_, length).dropped(12));
    if (tunnel_finished(state_)) return;
    const uint32_t rest = control_length_ - length;
    for (uint32_t i = 0; i < rest; ++i) control_[i] = control_[length + i];
    control_length_ = rest;
  }
}

void PptpTunnel::handle_control(uint16_t type, ConstByteView body) {
  ByteReader in(body);
  switch (type) {
    case kStartReply: {
      if (step_ != Step::StartSent) return;
      const uint16_t version = in.be16();
      const uint8_t result = in.u8();
      in.skip(1);
      if (!in.ok()) [[unlikely]] return fail(TunnelError::Protocol, "the server's Start-Control-Connection-Reply is too short");
      if (result != 1) return fail(TunnelError::Unsupported, start_result_text(result));
      if (version != 0x0100) return fail(TunnelError::Unsupported, "the server speaks another PPTP version");
      in.skip(4 + 4 + 2 + 2);
      char host[65] = {};
      const ConstByteView name = in.take(64);
      uint32_t n = 0;
      for (uint8_t c : name) {
        if (!c) break;
        host[n++] = static_cast<char>(c);
      }
      LogLine line("PPTP: control connection up");
      if (n) line.s(" (server ").s(StringView(host, n)).s(")");
      env_.sink->log(line.view());
      // Outgoing-Call-Request (RFC 2637 2.7).
      uint8_t call[156];
      ByteWriter w{ByteView(call)};
      w.be16(call_id_);
      w.be16(++call_serial_);
      w.be32(300);          // minimum BPS
      w.be32(100000000);    // maximum BPS
      w.be32(3);            // bearer: analog or digital
      w.be32(3);            // framing: asynchronous or synchronous
      w.be16(kReceiveWindow);
      w.be16(0);            // packet processing delay
      w.be16(0);            // phone number length
      w.be16(0);
      w.zeros(64);          // phone number
      w.zeros(64);          // subaddress
      if (!send_control(kOutgoingRequest, w.written())) return fail(TunnelError::Unreachable, "the control connection failed");
      step_ = Step::CallSent;
      return;
    }
    case kOutgoingReply: {
      if (step_ != Step::CallSent) return;
      const uint16_t their_id = in.be16(), our_id = in.be16();
      const uint8_t result = in.u8(), error = in.u8();
      in.skip(2);
      in.skip(4);   // connect speed
      const uint16_t window = in.be16();
      if (!in.ok() || our_id != call_id_) [[unlikely]] return fail(TunnelError::Protocol, "the server's Outgoing-Call-Reply is malformed");
      if (result != 1) {
        LogLine why(call_result_text(result));
        if (error) why.s(" (error ").u(error).s(")");
        return fail(TunnelError::Unsupported, why.view());
      }
      peer_call_id_ = their_id;
      peer_window_ = window ? window : 1;
      step_ = Step::Call;
      step_deadline_ = 0;
      env_.sink->log(LogLine("PPTP: call ").u(call_id_).s(" connected (server call ").u(peer_call_id_).s(", window ").u(peer_window_).s(")").view());
      // Set-Link-Info (RFC 2637 2.15): a synchronous link; nothing needs escaping.
      uint8_t link[12];
      ByteWriter sli{ByteView(link)};
      sli.be16(peer_call_id_);
      sli.be16(0);
      sli.be32(0);
      sli.be32(0);
      (void)send_control(kSetLinkInfo, sli.written());
      if (!engine_->start(env_.profile->settings.get(keys::kUser).trimmed(), now())) return fail(engine_->error(), engine_->error_text());
      ppp_started_ = true;
      return;
    }
    case kEchoRequest: {
      const uint32_t id = in.be32();
      uint8_t reply[8];
      ByteWriter w{ByteView(reply)};
      w.be32(id);
      w.u8(1);
      w.u8(0);
      w.be16(0);
      (void)send_control(kEchoReply, w.written());
      return;
    }
    case kEchoReply:
      if (in.be32() == echo_id_) echo_outstanding_ = false;
      return;
    case kSetLinkInfo: return;   // (the ACCMs mean nothing to a synchronous link)
    case kWanErrorNotify: env_.sink->log(LogLine("PPTP: the server reports line errors").view()); return;
    case kIncomingRequest: {
      // A client places calls; it does not take them (RFC 2637 2.9): refuse.
      const uint16_t their_id = in.be16();
      uint8_t reply[20] = {};
      ByteWriter w{ByteView(reply)};
      w.be16(0);
      w.be16(their_id);
      w.u8(3);   // do not accept
      w.zeros(15);
      (void)send_control(10, w.written());
      return;
    }
    case kDisconnectNotify: {
      const uint16_t id = in.be16();
      const uint8_t result = in.u8();
      if (id != peer_call_id_) return;
      if (step_ == Step::ClearSent) {
        step_ = Step::StopSent;
        step_deadline_ = now() + kGoodbyeTimeoutMs;
        uint8_t stop[4] = {1, 0, 0, 0};   // reason: none
        (void)send_control(kStopRequest, ConstByteView(stop));
        return;
      }
      env_.sink->log(LogLine("PPTP: the server ended the call (result ").u(result).s(")").view());
      if (engine_ && !engine_->finished()) {
        if (engine_->running()) engine_->lower_down(TunnelError::None, StringView());
        else engine_->lower_down(TunnelError::Protocol, "the server ended the call while it was being set up");
      }
      step_ = Step::StopSent;
      step_deadline_ = now() + kGoodbyeTimeoutMs;
      uint8_t stop[4] = {1, 0, 0, 0};
      (void)send_control(kStopRequest, ConstByteView(stop));
      return;
    }
    case kStopRequest: {
      uint8_t reply[4] = {1, 0, 0, 0};
      (void)send_control(kStopReply, ConstByteView(reply));
      if (engine_ && !engine_->finished()) {
        if (engine_->running()) engine_->lower_down(TunnelError::None, StringView());
        else engine_->lower_down(TunnelError::Protocol, "the server closed the control connection while the call was being set up");
      }
      if (engine_ && engine_->phase() == ppp::PppEngine::Phase::Failed) return fail(engine_->error(), engine_->error_text());
      env_.sink->log(LogLine("PPTP: the server closed the control connection").view());
      finish_closed();
      return;
    }
    case kStopReply:
      if (step_ == Step::StopSent) {
        if (engine_ && engine_->phase() == ppp::PppEngine::Phase::Failed) return fail(engine_->error(), engine_->error_text());
        finish_closed();
      }
      return;
    default: return;   // (Incoming-Call-Connected and the rest belong to calls this end never makes)
  }
}

// ---- GRE (RFC 2637 4.1): C R K S s Recur A Flags Ver | Protocol | Payload Length | Call ID | [Sequence] | [Acknowledgment]

bool PptpTunnel::send_gre(ConstByteView payload, bool data) {
  if (!gre_ || step_ != Step::Call) return false;
  (void)data;
  if (!payload.empty()) {
    const uint32_t outstanding = peer_acked_any_ ? send_sequence_ - 1 - peer_ack_ : send_sequence_;
    if (outstanding >= peer_window_) {
      // The peer's receive window is full. If its acknowledgements stopped coming for a second, they were lost: go on regardless.
      if (!window_full_since_) window_full_since_ = now();
      if (now() - window_full_since_ < 1000) return false;
    } else {
      window_full_since_ = 0;
    }
  }
  ByteWriter w{ByteView(packet_)};
  const bool with_payload = !payload.empty();
  const bool ack = have_received_ && (ack_pending_ || with_payload);
  w.u8(static_cast<uint8_t>(0x20 | (with_payload ? 0x10 : 0)));
  w.u8(static_cast<uint8_t>((ack ? 0x80 : 0) | 0x01));
  w.be16(kGrePpp);
  w.be16(static_cast<uint16_t>(payload.size()));
  w.be16(peer_call_id_);
  if (with_payload) w.be32(send_sequence_);
  if (ack) w.be32(last_received_);
  w.bytes(payload);
  if (!w.ok()) [[unlikely]] return false;
  if (!gre_->send_to_ip(env_.server_address, 0, w.written())) return false;
  if (with_payload) ++send_sequence_;
  if (ack) ack_pending_ = false;
  return true;
}

bool PptpTunnel::send_frame(ConstByteView frame) { return send_gre(frame, false); }

void PptpTunnel::read_gre() {
  uint8_t buffer[2048];
  for (int k = 0; k < 64; ++k) {
    IpAddress from;
    uint16_t port = 0;
    uint32_t n = 0;
    if (!gre_->receive_from_ip(ByteView(buffer), &from, &port, &n)) return;
    if (!(from == env_.server_address)) continue;
    ConstByteView packet(buffer, n);
    if (!env_.server_address.v6) {   // an IPv4 raw socket hands out the IP header too
      if (packet.size() < 20) continue;
      const uint32_t header = (packet[0] & 0x0F) * 4u;
      if (header < 20 || header > packet.size()) continue;
      packet = packet.dropped(header);
    }
    handle_gre(packet);
    if (tunnel_finished(state_)) return;
  }
}

void PptpTunnel::handle_gre(ConstByteView packet) {
  ByteReader in(packet);
  const uint8_t flags = in.u8(), version = in.u8();
  const uint16_t protocol = in.be16(), length = in.be16(), call = in.be16();
  if (!in.ok() || (version & 0x07) != 1 || protocol != kGrePpp || !(flags & 0x20) || (flags & 0xC0) || (flags & 0x0F) || call != call_id_) {
    ++gre_dropped_;
    return;
  }
  const bool has_sequence = (flags & 0x10) != 0, has_ack = (version & 0x80) != 0;
  const uint32_t sequence = has_sequence ? in.be32() : 0;
  const uint32_t ack = has_ack ? in.be32() : 0;
  if (!in.ok() || in.remaining() < length) [[unlikely]] {
    ++gre_dropped_;
    return;
  }
  if (has_ack) {
    // Acknowledgements only move forward (modulo 2^32).
    if (!peer_acked_any_ || static_cast<int32_t>(ack - peer_ack_) > 0) peer_ack_ = ack;
    peer_acked_any_ = true;
  }
  if (!has_sequence) return;   // an acknowledgement alone
  if (length == 0) return;
  const ConstByteView frame = in.take(length);
  if (!have_received_) {
    have_received_ = true;
    expected_ = sequence;
  }
  const int32_t ahead = static_cast<int32_t>(sequence - expected_);
  if (ahead < 0) {   // late or repeated: PPP must not see it twice
    ++gre_dropped_;
    return;
  }
  if (ahead == 0) {
    last_received_ = sequence;
    expected_ = sequence + 1;
    if (!ack_pending_) {
      ack_pending_ = true;
      ack_due_ = now() + kAckDelayMs;
    }
    deliver_frame(frame);
    flush_reorder(false);
    return;
  }
  // Ahead of a gap: held for a while in case the missing frames are only late.
  if (static_cast<uint32_t>(ahead) > kReceiveWindow || frame.size() > sizeof(held_[0].data)) {
    ++gre_dropped_;
    return;
  }
  for (const Held& h : held_)
    if (h.used && h.sequence == sequence) return;   // already held
  Held* slot = nullptr;
  for (Held& h : held_)
    if (!h.used) {
      slot = &h;
      break;
    }
  if (!slot) {   // full: give up on the gap
    flush_reorder(true);
    for (Held& h : held_)
      if (!h.used) {
        slot = &h;
        break;
      }
    if (!slot || static_cast<int32_t>(sequence - expected_) < 0) {
      ++gre_dropped_;
      return;
    }
  }
  slot->used = true;
  slot->sequence = sequence;
  slot->arrived_ms = now();
  slot->length = static_cast<uint16_t>(frame.size());
  ByteView(slot->data).first(frame.size()).copy_from(frame);
  ++reorder_count_;
}

// Delivers held frames that are next in order; with `force`, skips the gap before the oldest one.
void PptpTunnel::flush_reorder(bool force) {
  while (reorder_count_) {
    Held* best = nullptr;
    for (Held& h : held_)
      if (h.used && (!best || static_cast<int32_t>(h.sequence - best->sequence) < 0)) best = &h;
    if (!best) return;
    if (static_cast<int32_t>(best->sequence - expected_) < 0) {   // (overtaken)
      best->used = false;
      --reorder_count_;
      continue;
    }
    if (best->sequence != expected_) {
      if (!force) return;
      force = false;   // one gap skipped; the rest must follow in order (or wait their own time)
    }
    best->used = false;
    --reorder_count_;
    last_received_ = best->sequence;
    expected_ = best->sequence + 1;
    if (!ack_pending_) {
      ack_pending_ = true;
      ack_due_ = now() + kAckDelayMs;
    }
    deliver_frame(ConstByteView(best->data, best->length));
    if (tunnel_finished(state_)) return;
  }
}

void PptpTunnel::deliver_frame(ConstByteView frame) {
  if (engine_ && ppp_started_) engine_->input(frame, now());
}

void PptpTunnel::begin_goodbye() {
  // Call-Clear-Request (RFC 2637 2.10), then Stop-Control-Connection once the server says the call is gone.
  uint8_t clear[4];
  ByteWriter w{ByteView(clear)};
  w.be16(call_id_);
  w.be16(0);
  if (step_ == Step::Call && send_control(kCallClearRequest, w.written())) {
    step_ = Step::ClearSent;
  } else {
    uint8_t stop[4] = {1, 0, 0, 0};
    (void)send_control(kStopRequest, ConstByteView(stop));
    step_ = Step::StopSent;
  }
  step_deadline_ = now() + kGoodbyeTimeoutMs;
}

void PptpTunnel::set_description() {
  LogLine line("PPTP, ");
  line.s(engine_->description());
  const StringView text = line.view();
  description_length_ = static_cast<uint32_t>(text.size() < sizeof description_ ? text.size() : sizeof description_);
  for (uint32_t i = 0; i < description_length_; ++i) description_[i] = text[i];
}

void PptpTunnel::poll() {
  if (tunnel_finished(state_) || state_ == TunnelState::Idle) return;
  const uint64_t t = now();
  // The control connection.
  if (step_ == Step::Connecting) {
    if (tcp_->failed()) return fail(TunnelError::Unreachable, "the server did not accept a TCP connection on the PPTP port");
    if (tcp_->is_connected()) {
      uint8_t body[144];
      ByteWriter w{ByteView(body)};
      w.be16(0x0100);   // protocol version 1.0
      w.be16(0);
      w.be32(3);        // framing: asynchronous and synchronous
      w.be32(3);        // bearer: analog and digital
      w.be16(0);        // maximum channels (a PNS says 0)
      w.be16(1);        // firmware revision
      put_text(w, "TheoryCraftOS", 64);
      put_text(w, "TheoryCraftOS", 64);
      if (!send_control(kStartRequest, w.written())) return fail(TunnelError::Unreachable, "the control connection failed");
      step_ = Step::StartSent;
      last_control_ms_ = t;
    }
  }
  if (step_ != Step::Connecting && step_ != Step::Done) {
    read_control();
    if (tunnel_finished(state_)) return;
    if (tcp_->failed() || (tcp_->peer_closed() && control_length_ == 0)) {
      if (step_ == Step::StopSent || step_ == Step::ClearSent || closing_) {
        if (engine_ && engine_->phase() == ppp::PppEngine::Phase::Failed) return fail(engine_->error(), engine_->error_text());
        return finish_closed();
      }
      return fail(TunnelError::Timeout, "the server closed the control connection");
    }
  }
  if (step_deadline_ && t >= step_deadline_) {
    if (step_ == Step::ClearSent || step_ == Step::StopSent) {
      if (step_ == Step::ClearSent) {
        uint8_t stop[4] = {1, 0, 0, 0};
        (void)send_control(kStopRequest, ConstByteView(stop));
        step_ = Step::StopSent;
        step_deadline_ = t + kGoodbyeTimeoutMs;
      } else {
        if (engine_ && engine_->phase() == ppp::PppEngine::Phase::Failed) return fail(engine_->error(), engine_->error_text());
        return finish_closed();
      }
    } else {
      return fail(TunnelError::Timeout, "the server did not answer the PPTP control connection in time");
    }
  }
  // Control keepalive (RFC 2637 2.12).
  if (step_ == Step::Call && t - last_control_ms_ >= kEchoIdleMs) {
    if (echo_outstanding_) return fail(TunnelError::Timeout, "the server stopped answering on the control connection");
    ++echo_id_;
    uint8_t body[4];
    ByteWriter w{ByteView(body)};
    w.be32(echo_id_);
    (void)send_control(kEchoRequest, w.written());
    echo_outstanding_ = true;
    last_control_ms_ = t;
  }
  // The data path.
  if (step_ == Step::Call || step_ == Step::ClearSent) {
    read_gre();
    if (tunnel_finished(state_)) return;
    if (reorder_count_) {
      for (const Held& h : held_)
        if (h.used && t - h.arrived_ms >= kReorderWaitMs) {
          flush_reorder(true);
          break;
        }
    }
  }
  if (engine_ && ppp_started_) {
    engine_->poll(t);
    if (ack_pending_ && t >= ack_due_ && step_ == Step::Call) (void)send_gre(ConstByteView(), false);
    if (engine_->phase() == ppp::PppEngine::Phase::Failed) {
      if (step_ == Step::Call) {
        // Fail at once, but tell the server the call is over first.
        uint8_t clear[4] = {static_cast<uint8_t>(call_id_ >> 8), static_cast<uint8_t>(call_id_), 0, 0};
        (void)send_control(kCallClearRequest, ConstByteView(clear));
        uint8_t stop[4] = {1, 0, 0, 0};
        (void)send_control(kStopRequest, ConstByteView(stop));
      }
      return fail(engine_->error(), engine_->error_text());
    }
    if (engine_->running() && state_ == TunnelState::Connecting) {
      set_description();
      state_ = TunnelState::Up;
    }
    if (engine_->phase() == ppp::PppEngine::Phase::Closed && step_ == Step::Call) {
      if (!closing_) env_.sink->log(LogLine("PPTP: the server ended the PPP link").view());
      begin_goodbye();
    }
  }
}

bool PptpTunnel::send_packet(ConstByteView ip_packet) {
  if (state_ != TunnelState::Up || !engine_) return false;
  return engine_->send_ip(ip_packet, now());
}

void PptpTunnel::stop() {
  if (tunnel_finished(state_)) return;
  if (state_ == TunnelState::Idle) {
    state_ = TunnelState::Closed;
    return;
  }
  closing_ = true;
  if (state_ == TunnelState::Up && engine_ && step_ == Step::Call) {
    state_ = TunnelState::Closing;
    engine_->close(now());   // LCP Terminate, then (in poll) Call-Clear and Stop-Control-Connection
    return;
  }
  // Not up: close at once, telling the server what can be told.
  if (step_ == Step::Call || step_ == Step::CallSent || step_ == Step::StartSent) {
    if (step_ == Step::Call) {
      uint8_t clear[4] = {static_cast<uint8_t>(call_id_ >> 8), static_cast<uint8_t>(call_id_), 0, 0};
      (void)send_control(kCallClearRequest, ConstByteView(clear));
    }
    uint8_t stop[4] = {1, 0, 0, 0};
    (void)send_control(kStopRequest, ConstByteView(stop));
  }
  if (engine_ && !engine_->finished()) engine_->lower_down(TunnelError::None, StringView());
  finish_closed();
}

}  // namespace

UniquePointer<IVpnTunnel> make_pptp_tunnel(const TunnelEnvironment& env) {
  if (!env.allocator) return UniquePointer<IVpnTunnel>();
  return UniquePointer<IVpnTunnel>(UniquePointer<PptpTunnel>::make(*env.allocator, env));
}

}  // namespace network::vpn
