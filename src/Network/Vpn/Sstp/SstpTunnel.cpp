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

// SSTP ([MS-SSTP]), the client side: an HTTPS connection to the server (port 443), the SSTP_DUPLEX_POST request that turns it into a
// byte stream, the SSTP control messages (Call Connect Request / Acknowledge / Nak, Call Connected with the crypto binding, Echo,
// Call Abort, Call Disconnect) and SSTP data packets carrying PPP frames. PPP itself (Ppp/PppEngine) signs in with MS-CHAPv2, EAP-MSCHAPv2,
// PEAP, EAP-TLS, CHAP or PAP; TLS does the encryption, so MPPE is not asked for (ppp_mppe "allow": used only if the server insists).
// The crypto binding's HLAK is the sign-in's (3.2.5.2.2: MS-CHAPv2's master keys, or the first 32 bytes of PEAP's or EAP-TLS's MSK).
//
// The server's certificate: checked against the profile's `ca` certificates if it has some (and then nothing else is accepted), else
// against the system's roots; if those do not vouch for it, the user is asked to trust its SHA-256 fingerprint (TOFU). The crypto binding
// (3.2.5.2) ties the PPP sign-in to that certificate, so a man in the middle with another certificate cannot relay the sign-in.
#include "Crypto/Crypto.hpp"
#include "Crypto/X509.hpp"
#include "Network/ByteRing.hpp"
#include "Network/Tls/TlsSocket.hpp"
#include "Network/Vpn/IVpnTunnel.hpp"
#include "Network/Vpn/Ppp/LogLine.hpp"
#include "Network/Vpn/Ppp/PppEapTls.hpp"
#include "Network/Vpn/Ppp/PppEngine.hpp"
#include "Network/Vpn/VpnSettings.hpp"
#include "Utility/ByteStream.hpp"

namespace network::vpn {

namespace {

using ppp::LogLine;

// Packet header (2.2.1): version 1.0, the control bit, a 12-bit length that includes the header.
constexpr uint8_t kVersion = 0x10;
constexpr uint8_t kControlBit = 0x01;
constexpr uint32_t kHeader = 4;
constexpr uint32_t kMaxPacket = 0x0FFF;
// Control message types (2.2.8).
constexpr uint16_t kConnectRequest = 1, kConnectAck = 2, kConnectNak = 3, kConnected = 4, kAbort = 5, kDisconnect = 6, kDisconnectAck = 7,
                   kEchoRequest = 8, kEchoResponse = 9;
// Attributes (2.2.9).
constexpr uint8_t kAttrEncapsulatedProtocol = 1, kAttrStatusInfo = 2, kAttrCryptoBinding = 3, kAttrCryptoBindingRequest = 4;
constexpr uint16_t kProtocolPpp = 1;
constexpr uint8_t kHashSha1 = 1, kHashSha256 = 2;
constexpr uint32_t kCryptoBindingLength = 104, kConnectedLength = kHeader + 4 + kCryptoBindingLength;   // 112
// Timers (3.1.2, 3.2.2).
constexpr uint32_t kNegotiationMs = 60000;
constexpr uint32_t kHelloMs = 60000;
constexpr uint32_t kDisconnectMs = 5000;
constexpr uint32_t kAbortMs = 3000;
constexpr uint32_t kOutboxBytes = 128 * 1024;
constexpr uint32_t kOutboxDataLimit = 96 * 1024;   // data packets beyond this are dropped (the TCP connection is not keeping up)
// The request URI and the content length of the duplex POST (2.2.2, 3.2.4.1).
constexpr char kUri[] = "/sra_{BA195980-CD49-458b-9E23-C84EE0ADCD75}/";
constexpr uint32_t kTlsOverhead = 29;   // a TLS 1.2/1.3 AEAD record: 5-byte header, 8-byte explicit nonce or 1-byte type, 16-byte tag

const char* status_text(uint32_t status) {
  switch (status) {
    case 0: return "no error";
    case 1: return "duplicate attribute";
    case 2: return "unrecognized attribute";
    case 3: return "invalid attribute value length";
    case 4: return "attribute value not supported";
    case 5: return "unacceptable frame received";
    case 6: return "retry count exceeded";
    case 7: return "invalid frame received";
    case 8: return "negotiation timed out";
    case 9: return "attribute not supported in this message";
    case 10: return "required attribute missing";
    case 11: return "status info not supported in this message";
    default: return "unknown status";
  }
}

void wipe(ByteView bytes) {
  volatile uint8_t* p = bytes.data();
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}

uint32_t load_be32(ConstByteView v) { return (uint32_t{v[0]} << 24) | (uint32_t{v[1]} << 16) | (uint32_t{v[2]} << 8) | v[3]; }

bool is_ip_literal(StringView host) {
  if (host.empty()) return false;
  bool colon = false, other = false;
  for (char c : host) {
    colon |= c == ':';
    other |= !(uint32_t(c - '0') < 10 || c == '.');
  }
  return colon || !other;
}

class SstpTunnel final : public IVpnTunnel, public ppp::IPppLink {
 public:
  explicit SstpTunnel(const TunnelEnvironment& env)
      : env_(env), outbox_(*env.allocator), certificate_(*env.allocator) {}
  ~SstpTunnel() {
    if (tls_) tls_->abort();
    wipe(ByteView(hlak_));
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
  uint32_t poll_interval_ms() const override { return outbox_.size() ? 5 : 20; }
  StringView description() const override { return StringView(description_, description_length_); }

  bool send_frame(ConstByteView frame) override;

 private:
  enum class Step : uint8_t { Idle, Tls, Http, Connect, Ppp, Disconnecting, Aborting, Done };

  uint64_t now() const { return env_.transport->now_ms(); }
  void fail(TunnelError e, StringView why);
  void finish_closed();
  bool open_tls(bool verify);
  void tls_ready();
  void read_http();
  void read_packets();
  void handle_packet(ConstByteView packet);
  void handle_control(uint16_t type, ConstByteView attributes, uint16_t count);
  bool queue(ConstByteView bytes, bool data);
  bool queue_control(uint16_t type, ConstByteView attributes, uint16_t count);
  void flush();
  void send_connected();
  void send_abort(uint32_t status, uint8_t attribute);
  void set_description();

  TunnelEnvironment env_;
  TunnelState state_ = TunnelState::Idle;
  TunnelError error_ = TunnelError::None;
  char error_text_[200] = {};
  uint32_t error_length_ = 0;
  char description_[128] = {};
  uint32_t description_length_ = 0;
  TunnelAddresses none_;
  Step step_ = Step::Idle;
  UniquePointer<crypto::TrustStore> profile_trust_;
  SharedPointer<ITcpSocket> tls_;
  TlsSocket* tls_socket_ = nullptr;
  bool verifying_ = false, tofu_ = false, tofu_allowed_ = false;
  char host_[256] = {};
  ByteRing outbox_;
  ByteBuffer certificate_;
  UniquePointer<ppp::EapTlsSetup> eap_setup_;   // (before engine_, which points into it)
  UniquePointer<ppp::PppEngine> engine_;
  ppp::PppConfig config_;
  uint64_t deadline_ = 0;
  uint64_t last_heard_ = 0;
  bool echo_sent_ = false;
  bool connected_sent_ = false;
  uint8_t binding_hash_ = 0;
  uint8_t nonce_[32] = {};
  uint8_t hlak_[32] = {};
  uint64_t dropped_ = 0;
  uint8_t in_[2 * (kMaxPacket + 1)] = {};
  uint32_t in_length_ = 0;
  char http_[2048] = {};
  uint32_t http_length_ = 0;
  uint8_t frame_[kMaxPacket + 1] = {};
};

void SstpTunnel::fail(TunnelError e, StringView why) {
  if (tunnel_finished(state_)) return;
  if (error_ == TunnelError::None) {
    error_ = e;
    const uint64_t n = why.size() < sizeof error_text_ ? why.size() : sizeof error_text_;
    for (uint64_t i = 0; i < n; ++i) error_text_[i] = why[i];
    error_length_ = static_cast<uint32_t>(n);
    env_.sink->log(LogLine("SSTP: ").s(why).view());
  }
  if (engine_ && !engine_->finished()) engine_->lower_down(e, why);
  if (tls_) tls_->abort();
  wipe(ByteView(hlak_));
  step_ = Step::Done;
  state_ = TunnelState::Failed;
}

void SstpTunnel::finish_closed() {
  flush();
  if (tls_) tls_->close();
  wipe(ByteView(hlak_));
  step_ = Step::Done;
  state_ = TunnelState::Closed;
  env_.sink->log(LogLine("SSTP: closed").view());
}

bool SstpTunnel::start() {
  state_ = TunnelState::Connecting;
  if (!env_.transport || !env_.profile || !env_.sink || !env_.secrets || !env_.random || !env_.allocator) [[unlikely]] {
    fail(TunnelError::Internal, "the tunnel was not given what it needs");
    return false;
  }
  ppp::PppConfig defaults;
  defaults.auth = ppp::kAuthMsChapV2 | ppp::kAuthEap;
  defaults.mppe = ppp::MppePolicy::Allow;
  const char* why = nullptr;
  if (!ppp::config_from_settings(env_.profile->settings, defaults, false, &config_, &why)) {
    fail(TunnelError::Configuration, why);
    return false;
  }
  // The largest PPP frame that fits one 1500-byte IP packet: IP, TCP, a TLS record and the SSTP header around it.
  const uint32_t ip_header = env_.server_address.v6 ? 40 : 20;
  config_.link_mtu = static_cast<uint16_t>(1500 - ip_header - 20 - kTlsOverhead - kHeader);
  const StringView user = env_.profile->settings.get(keys::kUser).trimmed();
  if (user.empty()) {
    fail(TunnelError::Configuration, "no user name is set (user)");
    return false;
  }
  const StringView host = env_.server_name;
  if (host.empty() || host.size() >= sizeof host_) {
    fail(TunnelError::Configuration, "the server has no usable name");
    return false;
  }
  for (uint64_t i = 0; i < host.size(); ++i) host_[i] = host[i];
  host_[host.size()] = 0;
  // Who vouches for the server.
  const StringView ca = env_.profile->settings.get(keys::kCaCertificate);
  if (!ca.trimmed().empty()) {
    profile_trust_ = UniquePointer<crypto::TrustStore>::make(*env_.allocator, *env_.allocator);
    if (!profile_trust_ || profile_trust_->add_pem(ca.data(), ca.size()) == 0) {
      fail(TunnelError::Configuration, "the CA certificate (ca) holds no certificate that can be read");
      return false;
    }
  }
  tofu_allowed_ = !profile_trust_;
  engine_ = UniquePointer<ppp::PppEngine>::make(*env_.allocator, *env_.allocator, config_, *this, *env_.sink, *env_.secrets, *env_.random);
  if (!engine_ || !outbox_.reserve(kOutboxBytes)) [[unlikely]] {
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
  LogLine line("SSTP: connecting to ");
  line.s(host).s(" (").ip(env_.server_address).s(") port ").u(env_.port ? env_.port : 443);
  env_.sink->log(line.view());
  return open_tls(profile_trust_ || env_.trust);
}

bool SstpTunnel::open_tls(bool verify) {
  TlsConfig config;
  config.server_name = is_ip_literal(StringView(host_)) ? nullptr : host_;
  config.trust = profile_trust_ ? profile_trust_.get() : env_.trust;
  config.verify_certificates = verify;
  config.clock = env_.wall_clock;
  config.clock_context = env_.wall_clock_context;
  config.random = env_.random;
  config.alpn = nullptr;
  verifying_ = verify;
  tofu_ = !verify;
  in_length_ = 0;
  http_length_ = 0;
  tls_ = SharedPointer<ITcpSocket>::make_as<TlsSocket>(*env_.allocator, *env_.transport, *env_.allocator, config);
  tls_socket_ = static_cast<TlsSocket*>(tls_.get());
  if (!tls_ || !tls_->connect_ip(env_.server_address, env_.port ? env_.port : 443)) {
    fail(TunnelError::Unreachable, "could not open a connection to the server");
    return false;
  }
  step_ = Step::Tls;
  deadline_ = now() + kNegotiationMs;
  return true;
}

// The TLS handshake is done: the server's identity, then the HTTP request.
void SstpTunnel::tls_ready() {
  const ConstByteView der = tls_socket_->server_certificate();
  if (der.empty() || !certificate_.append(der)) [[unlikely]] return fail(TunnelError::Protocol, "the server showed no certificate");
  if (tofu_) {
    uint8_t fingerprint[32];
    crypto::hash(crypto::HashKind::Sha256, der, fingerprint);
    LogLine key("sstp:");
    key.s(StringView(host_)).s(":").u(env_.port ? env_.port : 443);
    LogLine what("the TLS certificate of ");
    what.s(StringView(host_)).s(", which no certificate authority this computer trusts has signed");
    if (!env_.secrets->confirm_identity(key.view(), fingerprint, what.view()))
      return fail(TunnelError::ServerIdentity, "the server's certificate is not trusted");
    env_.sink->log(LogLine("SSTP: the server's certificate is trusted by the user (it is not signed by a known authority)").view());
  }
  LogLine line("SSTP: TLS ");
  line.s(tls_socket_->protocol_version() == 0x0304 ? "1.3, " : "1.2, ").s(tls_socket_->cipher_suite_name());
  env_.sink->log(line.view());
  // SSTP_DUPLEX_POST (3.2.4.1) with a fresh correlation ID.
  uint8_t guid[16];
  if (!env_.random->fill(ByteView(guid))) [[unlikely]] return fail(TunnelError::Internal, "no random numbers");
  guid[7] = static_cast<uint8_t>((guid[7] & 0x0F) | 0x40);   // (a version 4 GUID, as Windows makes them)
  guid[8] = static_cast<uint8_t>((guid[8] & 0x3F) | 0x80);
  char request[640];
  ByteWriter w{ByteView(reinterpret_cast<uint8_t*>(request), sizeof request)};
  auto text = [&](StringView s) { w.bytes(s.bytes()); };
  static const char kHex[] = "0123456789ABCDEF";
  text("SSTP_DUPLEX_POST ");
  text(kUri);
  text(" HTTP/1.1\r\nHost: ");
  text(StringView(host_));
  text("\r\nContent-Length: 18446744073709551615\r\nSSTPCORRELATIONID: {");
  // Data1 (4 bytes), Data2, Data3 (2 each) little-endian as a GUID is written, then Data4.
  const uint8_t order[16] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
  for (uint32_t i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) w.u8('-');
    w.u8(static_cast<uint8_t>(kHex[guid[order[i]] >> 4]));
    w.u8(static_cast<uint8_t>(kHex[guid[order[i]] & 15]));
  }
  text("}\r\n\r\n");
  if (!w.ok() || !queue(w.written(), false)) [[unlikely]] return fail(TunnelError::Internal, "the request does not fit");
  step_ = Step::Http;
  deadline_ = now() + kNegotiationMs;
}

void SstpTunnel::read_http() {
  // The response: "HTTP/1.1 200 ..." and headers up to the empty line; the bytes after it are SSTP packets.
  for (;;) {
    if (http_length_ >= sizeof http_) [[unlikely]] return fail(TunnelError::Protocol, "the server's HTTP response is too long");
    const uint32_t n = tls_->receive(ByteView(reinterpret_cast<uint8_t*>(http_), sizeof http_).subview(http_length_));
    if (!n) return;
    http_length_ += n;
    const StringView all(http_, http_length_);
    const int64_t end = all.find("\r\n\r\n");
    if (end < 0) continue;
    StringView status_line, rest;
    if (!all.first(static_cast<uint64_t>(end)).split_once('\n', &status_line, &rest)) status_line = all.first(static_cast<uint64_t>(end));
    status_line = status_line.trimmed();
    StringView version, code;
    StringView after;
    if (!status_line.split_once(' ', &version, &after)) [[unlikely]] return fail(TunnelError::Protocol, "the server did not answer with HTTP");
    code = after.first(after.size() < 3 ? after.size() : 3);
    if (!version.starts_with("HTTP/1.")) [[unlikely]] return fail(TunnelError::Protocol, "the server did not answer with HTTP");
    if (!code.equals("200")) {
      LogLine why("the server refused the SSTP request (HTTP ");
      why.s(after.first(after.size() < 60 ? after.size() : 60)).s(")");
      // 401/403: the server wants something this client cannot give at the HTTP layer; 404: no SSTP service there.
      return fail(code.equals("404") ? TunnelError::Unsupported : TunnelError::Protocol, why.view());
    }
    // What came after the headers belongs to the SSTP stream.
    const uint32_t body = static_cast<uint32_t>(end + 4);
    const uint32_t extra = http_length_ - body;
    if (extra > sizeof in_) [[unlikely]] return fail(TunnelError::Protocol, "the server sent too much at once");
    for (uint32_t i = 0; i < extra; ++i) in_[i] = static_cast<uint8_t>(http_[body + i]);
    in_length_ = extra;
    env_.sink->log(LogLine("SSTP: HTTPS channel open").view());
    // Call Connect Request (2.2.9.1): Encapsulated Protocol = PPP.
    const uint8_t attribute[6] = {0, kAttrEncapsulatedProtocol, 0, 6, 0, kProtocolPpp};
    if (!queue_control(kConnectRequest, ConstByteView(attribute), 1)) return fail(TunnelError::Internal, "out of buffer space");
    step_ = Step::Connect;
    deadline_ = now() + kNegotiationMs;
    last_heard_ = now();
    return;
  }
}

bool SstpTunnel::queue(ConstByteView bytes, bool data) {
  if (data && outbox_.size() + bytes.size() > kOutboxDataLimit) {
    ++dropped_;
    return false;
  }
  if (outbox_.free_space() < bytes.size()) [[unlikely]] return false;
  (void)outbox_.write(bytes);
  flush();
  return true;
}

void SstpTunnel::flush() {
  if (!tls_) return;
  uint8_t chunk[4096];
  while (outbox_.size()) {
    const uint32_t n = outbox_.peek(0, ByteView(chunk));
    const uint32_t sent = tls_->send(ConstByteView(chunk, n));
    outbox_.discard(sent);
    if (sent < n) return;
  }
}

bool SstpTunnel::queue_control(uint16_t type, ConstByteView attributes, uint16_t count) {
  uint8_t packet[kMaxPacket + 1];
  ByteWriter w{ByteView(packet)};
  const uint32_t length = kHeader + 4 + static_cast<uint32_t>(attributes.size());
  if (length > kMaxPacket) [[unlikely]] return false;
  w.u8(kVersion);
  w.u8(kControlBit);
  w.be16(static_cast<uint16_t>(length));
  w.be16(type);
  w.be16(count);
  w.bytes(attributes);
  return w.ok() && queue(w.written(), false);
}

bool SstpTunnel::send_frame(ConstByteView frame) {
  if (step_ != Step::Ppp && step_ != Step::Disconnecting) return false;
  if (frame.size() + kHeader > kMaxPacket) [[unlikely]] {
    ++dropped_;
    return false;
  }
  ByteWriter w{ByteView(frame_)};
  w.u8(kVersion);
  w.u8(0);
  w.be16(static_cast<uint16_t>(frame.size() + kHeader));
  w.bytes(frame);
  return w.ok() && queue(w.written(), true);
}

void SstpTunnel::send_abort(uint32_t status, uint8_t attribute) {
  // Call Abort (2.2.13) with a Status Info attribute naming what was wrong.
  uint8_t info[12];
  ByteWriter w{ByteView(info)};
  w.u8(0);
  w.u8(kAttrStatusInfo);
  w.be16(12);
  w.zeros(3);
  w.u8(attribute);
  w.be32(status);
  (void)queue_control(kAbort, w.written(), 1);
}

void SstpTunnel::read_packets() {
  for (;;) {
    if (in_length_ < sizeof in_) in_length_ += tls_->receive(ByteView(in_).subview(in_length_));
    if (in_length_ < kHeader) return;
    const uint32_t length = ((uint32_t{in_[2]} << 8) | in_[3]) & 0x0FFF;
    if (in_[0] != kVersion || (in_[1] & 0xFE) != 0 || length < kHeader) [[unlikely]] {
      send_abort(7, 0);   // ATTRIB_STATUS_INVALID_FRAME_RECEIVED
      flush();
      return fail(TunnelError::Protocol, "the server sent something that is not an SSTP packet");
    }
    if (in_length_ < length) return;
    last_heard_ = now();
    echo_sent_ = false;
    handle_packet(ConstByteView(in_, length));
    if (tunnel_finished(state_)) return;
    const uint32_t rest = in_length_ - length;
    for (uint32_t i = 0; i < rest; ++i) in_[i] = in_[length + i];
    in_length_ = rest;
  }
}

void SstpTunnel::handle_packet(ConstByteView packet) {
  if (!(packet[1] & kControlBit)) {
    // A data packet: one PPP frame.
    if (step_ == Step::Ppp || step_ == Step::Disconnecting) engine_->input(packet.dropped(kHeader), now());
    return;
  }
  ByteReader in(packet.dropped(kHeader));
  const uint16_t type = in.be16(), count = in.be16();
  if (!in.ok()) [[unlikely]] {
    send_abort(7, 0);
    flush();
    return fail(TunnelError::Protocol, "the server sent a control message that is too short");
  }
  handle_control(type, in.rest(), count);
}

void SstpTunnel::handle_control(uint16_t type, ConstByteView attributes, uint16_t count) {
  // Walk the attributes once: each is reserved(1), id(1), 12-bit length (header included), value.
  bool have_binding_request = false, have_status = false;
  uint8_t hash_bitmask = 0;
  uint32_t status = 0;
  uint8_t status_attribute = 0;
  ByteReader in(attributes);
  for (uint16_t i = 0; i < count; ++i) {
    in.skip(1);
    const uint8_t id = in.u8();
    const uint32_t length = in.be16() & 0x0FFF;
    if (!in.ok() || length < 4 || length - 4 > in.remaining()) [[unlikely]] {
      send_abort(3, id);   // ATTRIB_STATUS_INVALID_ATTRIB_VALUE_LENGTH
      flush();
      return fail(TunnelError::Protocol, "the server sent a malformed SSTP attribute");
    }
    const ConstByteView value = in.take(length - 4);
    if (id == kAttrCryptoBindingRequest) {
      if (value.size() != 36) [[unlikely]] {
        send_abort(3, id);
        flush();
        return fail(TunnelError::Protocol, "the server's crypto binding request has the wrong length");
      }
      hash_bitmask = value[3];
      ByteView(nonce_).copy_from(value.subview(4, 32));
      have_binding_request = true;
    } else if (id == kAttrStatusInfo && value.size() >= 8) {
      status_attribute = value[3];
      status = load_be32(value.subview(4, 4));
      have_status = true;
    }
  }
  switch (type) {
    case kConnectAck: {
      if (step_ != Step::Connect) return;
      if (!have_binding_request) {
        send_abort(10, kAttrCryptoBindingRequest);   // ATTRIB_STATUS_REQUIRED_ATTRIBUTE_MISSING
        flush();
        return fail(TunnelError::Protocol, "the server did not ask for the crypto binding (no Crypto Binding Request)");
      }
      // SHA-256 if the server can, else SHA-1 (3.2.5.2).
      binding_hash_ = (hash_bitmask & kHashSha256) ? kHashSha256 : (hash_bitmask & kHashSha1) ? kHashSha1 : 0;
      if (!binding_hash_) {
        send_abort(4, kAttrCryptoBindingRequest);   // ATTRIB_STATUS_VALUE_NOT_SUPPORTED
        flush();
        return fail(TunnelError::Unsupported, "the server offers no crypto binding hash this client knows (SHA-1 or SHA-256)");
      }
      step_ = Step::Ppp;
      deadline_ = 0;
      if (!engine_->start(env_.profile->settings.get(keys::kUser).trimmed(), now())) return fail(engine_->error(), engine_->error_text());
      return;
    }
    case kConnectNak: {
      if (step_ != Step::Connect) return;
      LogLine why("the server refused the call");
      if (have_status) why.s(" (").s(status_text(status)).s(")");
      return fail(TunnelError::Unsupported, why.view());
    }
    case kEchoRequest: (void)queue_control(kEchoResponse, ConstByteView(), 0); return;
    case kEchoResponse: return;
    case kAbort: {
      LogLine why("the server aborted the connection");
      if (have_status) why.s(" (").s(status_text(status)).s(", attribute ").u(status_attribute).s(")");
      // An abort right after Call Connected means the crypto binding was refused: someone is in the middle, or the sign-in keys differ.
      const TunnelError e = connected_sent_ && engine_ && !engine_->running() ? TunnelError::ServerIdentity : TunnelError::Protocol;
      if (step_ != Step::Aborting) send_abort(0, 0);
      flush();
      return fail(e, why.view());
    }
    case kDisconnect: {
      (void)queue_control(kDisconnectAck, ConstByteView(), 0);
      flush();
      if (engine_ && !engine_->finished()) {
        if (engine_->running() || step_ == Step::Disconnecting) engine_->lower_down(TunnelError::None, StringView());
        else engine_->lower_down(TunnelError::Protocol, "the server disconnected while the connection was being set up");
      }
      if (engine_ && engine_->phase() == ppp::PppEngine::Phase::Failed) return fail(engine_->error(), engine_->error_text());
      env_.sink->log(LogLine("SSTP: the server disconnected").view());
      return finish_closed();
    }
    case kDisconnectAck:
      if (step_ == Step::Disconnecting) {
        if (engine_ && !engine_->finished()) engine_->lower_down(TunnelError::None, StringView());
        return finish_closed();
      }
      return;
    case kConnectRequest:
    case kConnected:
    default:
      // A server sends neither: refuse what makes no sense from it.
      send_abort(5, 0);   // ATTRIB_STATUS_UNACCEPTED_FRAME_RECEIVED
      flush();
      return fail(TunnelError::Protocol, "the server sent an SSTP message only a client sends");
  }
}

// Call Connected (2.2.11) with the crypto binding (3.2.5.2): the nonce the server sent, the hash of its certificate, and a compound MAC
// over the whole message keyed from the PPP sign-in's keys (the HLAK).
void SstpTunnel::send_connected() {
  const bool sha256 = binding_hash_ == kHashSha256;
  const crypto::HashKind kind = sha256 ? crypto::HashKind::Sha256 : crypto::HashKind::Sha1;
  const uint32_t mac_length = sha256 ? 32 : 20;
  engine_->higher_layer_key(hlak_);
  // CMK = PRF+(HLAK, "SSTP inner method derived CMK", LEN): the first block, HMAC(HLAK, S | LEN (16-bit, little-endian) | 0x01).
  static const char kSeed[] = "SSTP inner method derived CMK";
  uint8_t seed[sizeof kSeed - 1 + 3];
  ByteView(seed).first(sizeof kSeed - 1).copy_from(StringView(kSeed).bytes());
  seed[sizeof kSeed - 1] = static_cast<uint8_t>(mac_length);
  seed[sizeof kSeed] = 0;
  seed[sizeof kSeed + 1] = 1;
  uint8_t cmk[32] = {};
  crypto::hmac(kind, ConstByteView(hlak_), ConstByteView(seed), cmk);
  uint8_t message[kConnectedLength];
  ByteWriter w{ByteView(message)};
  w.u8(kVersion);
  w.u8(kControlBit);
  w.be16(static_cast<uint16_t>(kConnectedLength));
  w.be16(kConnected);
  w.be16(1);
  w.u8(0);
  w.u8(kAttrCryptoBinding);
  w.be16(static_cast<uint16_t>(kCryptoBindingLength));
  w.zeros(3);
  w.u8(binding_hash_);
  w.bytes(ConstByteView(nonce_));
  uint8_t cert_hash[32] = {};
  crypto::hash(kind, certificate_.view(), cert_hash);
  w.bytes(ConstByteView(cert_hash));
  w.zeros(32);   // the compound MAC, computed over the message with this field zero
  if (!w.ok()) [[unlikely]] return fail(TunnelError::Internal, "the crypto binding does not fit");
  uint8_t mac[32] = {};
  crypto::hmac(kind, ConstByteView(cmk, mac_length), ConstByteView(message), mac);
  ByteView(message).subview(kConnectedLength - 32, mac_length).copy_from(ConstByteView(mac, mac_length));
  wipe(ByteView(cmk));
  if (!queue(ConstByteView(message), false)) return fail(TunnelError::Internal, "out of buffer space");
  connected_sent_ = true;
  env_.sink->log(LogLine(sha256 ? "SSTP: call connected (crypto binding with SHA-256)" : "SSTP: call connected (crypto binding with SHA-1)").view());
}

void SstpTunnel::set_description() {
  LogLine line("SSTP, ");
  line.s(tls_socket_->protocol_version() == 0x0304 ? "TLS 1.3 " : "TLS 1.2 ").s(tls_socket_->cipher_suite_name()).s(", ").s(engine_->description());
  const StringView text = line.view();
  description_length_ = static_cast<uint32_t>(text.size() < sizeof description_ ? text.size() : sizeof description_);
  for (uint32_t i = 0; i < description_length_; ++i) description_[i] = text[i];
}

void SstpTunnel::poll() {
  if (tunnel_finished(state_) || state_ == TunnelState::Idle) return;
  const uint64_t t = now();
  if (step_ == Step::Tls) {
    if (tls_socket_->handshake_complete()) {
      tls_ready();
      if (tunnel_finished(state_)) return;
    } else if (tls_->failed()) {
      if (tls_socket_->error() == TlsError::Certificate) {
        if (verifying_ && tofu_allowed_) {
          // The system's roots do not vouch for it: ask the user about it on a new connection that does not check.
          env_.sink->log(LogLine("SSTP: the server's certificate is not signed by a trusted authority").view());
          tls_->abort();
          (void)open_tls(false);
          return;
        }
        return fail(TunnelError::ServerIdentity, "the server's certificate is not signed by the configured certificate authority (ca), or is not for this server");
      }
      if (tls_socket_->reached_server() || tls_socket_->error() != TlsError::Transport) {
        LogLine why("the TLS connection to the server failed (");
        why.s(tls_socket_->error() == TlsError::Alert ? "the server sent an alert" : tls_socket_->error() == TlsError::Unsupported ? "nothing in common" : "a protocol error").s(")");
        return fail(TunnelError::Protocol, why.view());
      }
      return fail(TunnelError::Unreachable, "the server did not accept a connection on its HTTPS port");
    }
  }
  if (step_ == Step::Http || step_ == Step::Connect || step_ == Step::Ppp || step_ == Step::Disconnecting || step_ == Step::Aborting) {
    flush();
    if (step_ == Step::Http) read_http();
    else read_packets();
    if (tunnel_finished(state_)) return;
    if (tls_->failed() || (tls_->peer_closed() && tls_->available() == 0)) {
      if (step_ == Step::Disconnecting) {
        if (engine_ && !engine_->finished()) engine_->lower_down(TunnelError::None, StringView());
        return finish_closed();
      }
      return fail(TunnelError::Timeout, "the server closed the connection");
    }
  }
  if (deadline_ && t >= deadline_) {
    if (step_ == Step::Disconnecting || step_ == Step::Aborting) {
      if (engine_ && !engine_->finished()) engine_->lower_down(TunnelError::None, StringView());
      if (step_ == Step::Disconnecting) return finish_closed();
      return fail(error_ == TunnelError::None ? TunnelError::Protocol : error_, error_text());
    }
    if (step_ == Step::Connect) {
      send_abort(8, 0);   // ATTRIB_STATUS_NEGOTIATION_TIMEOUT
      flush();
    }
    return fail(TunnelError::Timeout, "the server did not finish setting up the connection in time");
  }
  // Hello timer (3.1.2.3): an Echo Request after a quiet minute, and the connection is dead if nothing comes in the next.
  if (step_ == Step::Ppp && last_heard_ && t - last_heard_ >= kHelloMs) {
    if (echo_sent_) return fail(TunnelError::Timeout, "the server stopped answering");
    (void)queue_control(kEchoRequest, ConstByteView(), 0);
    echo_sent_ = true;
    last_heard_ = t;
  }
  if (engine_ && (step_ == Step::Ppp || step_ == Step::Disconnecting)) {
    engine_->poll(t);
    if (engine_->authenticated() && !connected_sent_) {
      send_connected();
      if (tunnel_finished(state_)) return;
    }
    if (engine_->phase() == ppp::PppEngine::Phase::Failed) {
      // Tell the server the call is over (a PPP failure is not an SSTP protocol error: a disconnect, not an abort).
      (void)queue_control(kDisconnect, ConstByteView(), 0);
      flush();
      return fail(engine_->error(), engine_->error_text());
    }
    if (engine_->running() && state_ == TunnelState::Connecting) {
      set_description();
      state_ = TunnelState::Up;
    }
    if (engine_->phase() == ppp::PppEngine::Phase::Closed && step_ == Step::Ppp) {
      env_.sink->log(LogLine("SSTP: the server ended the PPP link").view());
      (void)queue_control(kDisconnect, ConstByteView(), 0);
      step_ = Step::Disconnecting;
      deadline_ = t + kDisconnectMs;
    }
    if (engine_->finished() && step_ == Step::Disconnecting && !deadline_) {
      (void)queue_control(kDisconnect, ConstByteView(), 0);
      deadline_ = t + kDisconnectMs;
    }
  }
  flush();
}

bool SstpTunnel::send_packet(ConstByteView ip_packet) {
  if (state_ != TunnelState::Up || !engine_) return false;
  return engine_->send_ip(ip_packet, now());
}

void SstpTunnel::stop() {
  if (tunnel_finished(state_)) return;
  if (state_ == TunnelState::Idle) {
    state_ = TunnelState::Closed;
    return;
  }
  if (state_ == TunnelState::Up && engine_ && step_ == Step::Ppp) {
    // LCP Terminate first; once PPP is down (poll), Call Disconnect, and the connection closes on its acknowledgement.
    state_ = TunnelState::Closing;
    engine_->close(now());
    step_ = Step::Disconnecting;
    deadline_ = 0;
    return;
  }
  if (step_ == Step::Connect || step_ == Step::Ppp) {
    (void)queue_control(kDisconnect, ConstByteView(), 0);
    flush();
  }
  if (engine_ && !engine_->finished()) engine_->lower_down(TunnelError::None, StringView());
  finish_closed();
}

}  // namespace

UniquePointer<IVpnTunnel> make_sstp_tunnel(const TunnelEnvironment& env) {
  if (!env.allocator) return UniquePointer<IVpnTunnel>();
  return UniquePointer<IVpnTunnel>(UniquePointer<SstpTunnel>::make(*env.allocator, env));
}

}  // namespace network::vpn
