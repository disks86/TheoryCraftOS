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

#include "Network/RemoteDesktop/Rdp/RdpMultitransport.hpp"
#include "Network/Udp/IUdpSocket.hpp"
#include "Utility/ByteStream.hpp"

namespace network::remote::rdp {

namespace {

constexpr uint16_t kSecTransportRsp = 0x0004, kSecAutodetectRsp = 0x2000;

bool put_results(ByteBuffer* out, uint16_t sequence, uint16_t type, uint32_t delta, uint32_t bytes) {
  // RDP_BW_RESULTS (2.2.14.2.2): headerLength 0x0E, TYPE_ID_AUTODETECT_RESPONSE, the sequence number, responseType, timeDelta, byteCount.
  return out->put8(0x0E) && out->put8(AutoDetect::kTypeResponse) && out->put16(sequence) && out->put16(type) && out->put32(delta) && out->put32(bytes);
}

uint32_t clamp32(uint64_t v) { return v > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(v); }

}  // namespace

// ---- AutoDetect

bool AutoDetect::handle(ConstByteView request, AutoDetectPath path, uint64_t now_ms, ByteBuffer* response) {
  ByteReader r(request);
  const uint8_t length = r.u8();
  const uint8_t type = r.u8();
  const uint16_t sequence = r.le16();
  const uint16_t request_type = r.le16();
  if (!r.ok() || type != kTypeRequest || length < 6 || length > request.size()) [[unlikely]] return false;
  Measure& m = measure_[static_cast<uint8_t>(path)];
  switch (request_type) {
    case 0x0001:   // RTT Measure Request, continuous
    case 0x1001:   // connect-time
      if (length != 6) [[unlikely]] return false;
      ++answered_;
      return response->put8(6) && response->put8(kTypeResponse) && response->put16(sequence) && response->put16(0x0000);
    case 0x0014:   // Bandwidth Measure Start: continuous, or on the reliable tunnel
    case 0x0114:   // on the lossy tunnel
    case 0x1014:   // connect-time
      if (length != 6) [[unlikely]] return false;
      m.running = true;
      m.sequence = sequence;
      m.start_ms = now_ms;
      m.bytes = 0;
      return true;
    case 0x0002: {   // Bandwidth Measure Payload: its bytes were counted with the PDU's (count())
      const uint16_t payload = r.le16();
      if (!r.ok() || length != 8 || payload > r.remaining()) [[unlikely]] return false;
      return true;
    }
    case 0x002B: {   // Bandwidth Measure Stop, connect-time (with a payload)
      const uint16_t payload = r.le16();
      if (!r.ok() || length != 8 || payload > r.remaining()) [[unlikely]] return false;
      if (!m.running) return true;
      m.running = false;
      ++answered_;
      return put_results(response, sequence, 0x0003, clamp32(now_ms - m.start_ms), clamp32(m.bytes));
    }
    case 0x0429:   // Bandwidth Measure Stop, continuous or on the reliable tunnel
    case 0x0629:   // on the lossy tunnel: for the measurement its Start began
      if (length != 6) [[unlikely]] return false;
      if (!m.running || (request_type == 0x0629 && sequence != m.sequence)) return true;
      m.running = false;
      ++answered_;
      return put_results(response, sequence, 0x000B, clamp32(now_ms - m.start_ms), clamp32(m.bytes));
    case 0x0840:   // Network Characteristics Result: baseRTT, averageRTT
    case 0x0880:   // bandwidth, averageRTT
    case 0x08C0: {   // baseRTT, bandwidth, averageRTT
      const bool three = request_type == 0x08C0;
      const uint32_t first = r.le32();
      const uint32_t second = r.le32();
      const uint32_t third = three ? r.le32() : 0;
      if (!r.ok() || length != (three ? 0x12 : 0x0E)) [[unlikely]] return false;
      if (request_type == 0x0840) {
        characteristics_.base_rtt_ms = first, characteristics_.average_rtt_ms = second;
        characteristics_.have_base_rtt = characteristics_.have_average_rtt = true;
      } else if (request_type == 0x0880) {
        characteristics_.bandwidth_kbps = first, characteristics_.average_rtt_ms = second;
        characteristics_.have_bandwidth = characteristics_.have_average_rtt = true;
      } else {
        characteristics_.base_rtt_ms = first, characteristics_.bandwidth_kbps = second, characteristics_.average_rtt_ms = third;
        characteristics_.have_base_rtt = characteristics_.have_bandwidth = characteristics_.have_average_rtt = true;
      }
      return true;
    }
    default: return true;   // (a request type of a later version: nothing to answer)
  }
}

// ---- tunnel PDUs

bool parse_tunnel_pdu(ConstByteView data, TunnelPdu* pdu, uint64_t* used, bool* incomplete) {
  // RDP_TUNNEL_HEADER: Action (low nibble) and Flags, PayloadLength, HeaderLength (4 and the subheaders), then the subheaders and payload.
  *incomplete = false;
  ByteReader r(data);
  const uint8_t first = r.u8();
  const uint16_t payload_length = r.le16();
  const uint8_t header_length = r.u8();
  if (!r.ok()) {
    *incomplete = true;
    return false;
  }
  if (header_length < 4) [[unlikely]] return false;
  const ConstByteView subheaders = r.take(header_length - 4u);
  const ConstByteView payload = r.take(payload_length);
  if (!r.ok()) {
    *incomplete = true;
    return false;
  }
  // The subheaders: each its length (at least 2) and type, filling HeaderLength exactly.
  ByteReader s(subheaders);
  while (!s.at_end()) {
    const uint8_t n = s.u8();
    if (!s.ok() || n < 2 || !s.skip(n - 1u)) [[unlikely]] return false;
  }
  pdu->action = first & 0x0F;
  pdu->flags = first >> 4;
  pdu->subheaders = subheaders;
  pdu->payload = payload;
  *used = r.position();
  return true;
}

bool write_tunnel_pdu(ByteBuffer* out, uint8_t action, uint8_t subheader_type, ConstByteView subheader, ConstByteView payload) {
  if (payload.size() > 0xFFFF || subheader.size() > 0xFF - 4 - 2) [[unlikely]] return false;
  const uint32_t sub = subheader.empty() ? 0 : 2 + static_cast<uint32_t>(subheader.size());
  if (!out->put8(action & 0x0F) || !out->put16(static_cast<uint32_t>(payload.size())) || !out->put8(4 + sub)) [[unlikely]] return false;
  if (sub && (!out->put8(sub) || !out->put8(subheader_type) || !out->append(subheader))) [[unlikely]] return false;
  return out->append(payload);
}

// ---- the tunnels

namespace {

// RDP-UDP-R's byte stream as the TCP socket TlsSocket runs on.
class StreamOverUdp final : public ITcpSocket {
 public:
  StreamOverUdp(udp::Connection& connection, INetworkStack& stack, const IpAddress& peer, uint16_t port)
      : connection_(connection), stack_(stack), peer_(peer), port_(port) {}
  TcpState state() const override { return connection_.established() ? TcpState::Established : connection_.closed() ? TcpState::Closed : TcpState::SynSent; }
  bool connect(Ipv4Address, uint16_t) override { return false; }
  bool listen(uint16_t) override { return false; }
  SharedPointer<ITcpSocket> accept() override { return SharedPointer<ITcpSocket>(); }
  uint32_t send(ConstByteView data) override {
    if (!connection_.established()) return 0;
    return connection_.write(data, stack_.now_ms()) ? static_cast<uint32_t>(data.size()) : 0;
  }
  uint32_t receive(ByteView buffer) override { return static_cast<uint32_t>(connection_.read(buffer)); }
  uint32_t available() const override { return clamp32(connection_.readable()); }
  uint32_t unsent_or_unacknowledged() const override { return clamp32(connection_.unacknowledged()); }
  bool is_connected() const override { return connection_.established(); }
  bool peer_closed() const override { return connection_.closed(); }
  bool failed() const override { return connection_.closed(); }
  void close() override { connection_.close(); }
  void abort() override { connection_.close(); }
  uint16_t local_port() const override { return 0; }
  Ipv4Address remote_address() const override { return peer_.v6 ? kAnyAddress : peer_.ipv4; }
  uint16_t remote_port() const override { return port_; }
  IpAddress remote_ip() const override { return peer_; }

 private:
  udp::Connection& connection_;
  INetworkStack& stack_;
  IpAddress peer_;
  uint16_t port_;
};

}  // namespace

struct Multitransport::Tunnel final : udp::IDatagramOut, IDtlsTransport {
  enum class State : uint8_t { Udp, Securing, Creating, Ready, Closed };
  Tunnel(allocators::IAllocator& allocator, Multitransport& owner) : owner(owner), rx(allocator), held(allocator) {}

  Multitransport& owner;
  State state = State::Udp;
  bool lossy = false;
  bool switched = false;     // the Soft-Sync Response went out: DVC PDUs go to the session
  bool answered = false;     // the Initiate Multitransport Response went out
  uint32_t request_id = 0;
  uint8_t cookie[16] = {};
  uint64_t started_ms = 0;
  SharedPointer<IUdpSocket> socket;
  UniquePointer<udp::Connection> connection;
  UniquePointer<TlsSocket> tls;         // reliable
  UniquePointer<DtlsClient> dtls;       // lossy
  ByteBuffer rx;                        // the reliable stream's bytes not yet a whole tunnel PDU
  ByteBuffer held;                      // [u32 length][pdu] DVC PDUs before the switch

  uint32_t tunnel_type() const { return lossy ? kTunnelUdpFecL : kTunnelUdpFecR; }
  AutoDetectPath path() const { return lossy ? AutoDetectPath::LossyTunnel : AutoDetectPath::ReliableTunnel; }
  bool send_datagram(ConstByteView datagram) override {
    return socket && socket->send_to_ip(owner.config_.server, owner.config_.port, datagram);
  }
  bool dtls_send(ConstByteView datagram) override { return connection && connection->send_datagram(datagram, owner.config_.stack->now_ms()); }
};

Multitransport::Multitransport(allocators::IAllocator& allocator, IMultitransportHost& host, const MultitransportConfig& config)
    : allocator_(allocator), host_(host), config_(config) {}

Multitransport::~Multitransport() { close_all(); }

void Multitransport::close_all() {
  for (UniquePointer<Tunnel>& t : tunnels_) {
    if (!t) continue;
    if (t->dtls) t->dtls->close();
    if (t->tls) t->tls->close();
    if (t->socket) t->socket->close();
    t = UniquePointer<Tunnel>();
  }
}

Multitransport::Tunnel* Multitransport::find(uint32_t tunnel_type) const {
  const uint32_t index = tunnel_type == kTunnelUdpFecL ? 1 : 0;
  Tunnel* t = tunnels_[index].get();
  return t && t->tunnel_type() == tunnel_type ? t : nullptr;
}

bool Multitransport::respond(uint32_t request_id, uint32_t result) {
  // Initiate Multitransport Response PDU (2.2.15.2): requestId, hrResponse.
  ByteBuffer body(allocator_);
  if (!body.put32(request_id) || !body.put32(result)) [[unlikely]] return false;
  return host_.mt_send_message_channel(kSecTransportRsp, body.view());
}

bool Multitransport::refuse(Tunnel& tunnel) {
  // Closes the tunnel; a server that has not been answered is told E_ABORT (once: 3.2.5.15.1 forbids asking again).
  const bool was_ready = tunnel.state == Tunnel::State::Ready;
  const bool answer = !tunnel.answered;
  const uint32_t request_id = tunnel.request_id;
  const uint32_t type = tunnel.tunnel_type();
  if (tunnel.dtls) tunnel.dtls->close();
  if (tunnel.tls) tunnel.tls->close();
  if (tunnel.socket) tunnel.socket->close();
  for (UniquePointer<Tunnel>& t : tunnels_)
    if (t.get() == &tunnel) t = UniquePointer<Tunnel>();
  ++refused_;
  if (was_ready) host_.mt_tunnel_closed(type);
  return answer ? respond(request_id, kEAbort) : true;
}

bool Multitransport::handle_request(ConstByteView body, uint64_t now_ms) {
  // Initiate Multitransport Request PDU (2.2.15.1): requestId, requestedProtocol, reserved, securityCookie.
  ByteReader r(body);
  const uint32_t request_id = r.le32();
  const uint16_t protocol = r.le16();
  r.le16();
  const ConstByteView cookie = r.take(16);
  if (!r.ok() || !r.at_end()) [[unlikely]] return respond(request_id, kEAbort);
  const bool lossy = protocol == kProtocolUdpFecL;
  const uint32_t index = lossy ? 1 : 0;
  const bool usable = (protocol == kProtocolUdpFecR || lossy) && (server_flags_ & kSoftSyncTcpToUdp) && config_.stack && config_.random && !tunnels_[index] &&
                      !host_.mt_tcp_certificate().empty();
  if (!usable) {
    ++refused_;
    return respond(request_id, kEAbort);
  }
  UniquePointer<Tunnel> t = UniquePointer<Tunnel>::make(allocator_, allocator_, *this);
  if (!t) [[unlikely]] return respond(request_id, kEAbort);
  t->lossy = lossy;
  t->request_id = request_id;
  ByteView(t->cookie).copy_from(cookie);
  t->started_ms = now_ms;
  t->socket = config_.stack->udp_open(0);
  udp::ConnectionConfig cc;
  cc.lossy = lossy;
  cc.mtu = config_.mtu;
  uint8_t random[20];
  if (!t->socket || !config_.random->fill(ByteView(random))) {   // (UDP is not to be had: the session stays on TCP)
    ++refused_;
    return respond(request_id, kEAbort);
  }
  cc.initial_sn = uint32_t{random[0]} | uint32_t{random[1]} << 8 | uint32_t{random[2]} << 16 | uint32_t{random[3]} << 24;
  ByteView(cc.correlation_id).copy_from(ConstByteView(random).subview(4, 16));
  udp::make_correlation_id(cc.correlation_id);
  t->connection = UniquePointer<udp::Connection>::make(allocator_, allocator_, *t, cc);
  if (!t->connection || !t->connection->start(now_ms)) {
    ++refused_;
    return respond(request_id, kEAbort);
  }
  tunnels_[index] = util::move(t);
  return true;
}

uint32_t Multitransport::poll_interval_ms() const {
  for (const UniquePointer<Tunnel>& t : tunnels_)
    if (t) return t->state == Tunnel::State::Ready ? 50 : 10;
  return 0;
}

bool Multitransport::poll(uint64_t now_ms) {
  for (UniquePointer<Tunnel>& t : tunnels_)
    if (t && !poll_tunnel(*t, now_ms)) return false;
  return true;
}

bool Multitransport::on_secure(Tunnel& tunnel) {
  // The certificate must be the TCP connection's (the one checked there), then the Tunnel Create Request (2.2.2.1).
  const ConstByteView here = tunnel.lossy ? tunnel.dtls->server_certificate() : tunnel.tls->server_certificate();
  const ConstByteView tcp = host_.mt_tcp_certificate();
  if (here.size() != tcp.size() || !crypto::equal_constant_time(here.data(), tcp.data(), tcp.size())) return refuse(tunnel);
  ByteBuffer payload(allocator_), pdu(allocator_);
  if (!payload.put32(tunnel.request_id) || !payload.put32(0) || !payload.append(ConstByteView(tunnel.cookie)) ||
      !write_tunnel_pdu(&pdu, TunnelPdu::kCreateRequest, 0, ConstByteView(), payload.view())) [[unlikely]]
    return refuse(tunnel);
  tunnel.state = Tunnel::State::Creating;
  return send_tunnel_pdu(tunnel, pdu.view());
}

bool Multitransport::send_tunnel_pdu(Tunnel& tunnel, ConstByteView bytes) {
  if (tunnel.lossy) {
    (void)tunnel.dtls->send(bytes);   // (a datagram that could not go is lost, as any)
    return true;
  }
  if (tunnel.tls->send(bytes) != bytes.size()) return refuse(tunnel);
  return true;
}

bool Multitransport::on_tunnel_pdu(Tunnel& tunnel, const TunnelPdu& pdu, uint64_t now_ms) {
  // Auto-detect requests in the subheaders, answered in a Data PDU's subheader on the same tunnel (MS-RDPEMT 2.2.1.1.1).
  auto_detect_.count(tunnel.path(), pdu.payload.size());
  ByteReader s(pdu.subheaders);
  while (!s.at_end()) {
    const uint8_t n = s.u8();
    const uint8_t type = s.u8();
    const ConstByteView data = s.take(n - 2u);
    if (!s.ok()) [[unlikely]] return refuse(tunnel);
    if (type != TunnelPdu::kSubheaderAutoDetectRequest) continue;
    ByteBuffer answer(allocator_);
    if (!auto_detect_.handle(data, tunnel.path(), now_ms, &answer)) continue;   // (one that does not parse is not answered)
    if (answer.size() == 0) continue;
    ByteBuffer out(allocator_);
    if (!write_tunnel_pdu(&out, TunnelPdu::kData, TunnelPdu::kSubheaderAutoDetectResponse, answer.view(), ConstByteView()) || !send_tunnel_pdu(tunnel, out.view())) return false;
    if (!find(tunnel.tunnel_type())) return true;
  }
  switch (pdu.action) {
    case TunnelPdu::kCreateResponse: {
      ByteReader r(pdu.payload);
      const uint32_t hr = r.le32();
      if (tunnel.state != Tunnel::State::Creating || !r.ok() || hr != kSOk) return refuse(tunnel);   // (2.2.2.2: a failure disconnects it)
      tunnel.state = Tunnel::State::Ready;
      tunnel.answered = true;
      return respond(tunnel.request_id, kSOk);
    }
    case TunnelPdu::kData: {
      if (tunnel.state != Tunnel::State::Ready || pdu.payload.empty()) return true;
      if (tunnel.switched) return host_.mt_dvc_pdu(tunnel.tunnel_type(), pdu.payload);
      // (MS-RDPEDYC 3.1.5.1.1: not read until the Soft-Sync Request switched the tunnel; kept until then, within reason)
      if (tunnel.held.size() + pdu.payload.size() > (4u << 20)) return true;
      if (!tunnel.held.put32(static_cast<uint32_t>(pdu.payload.size())) || !tunnel.held.append(pdu.payload)) [[unlikely]] return refuse(tunnel);
      return true;
    }
    default: return true;
  }
}

bool Multitransport::poll_tunnel(Tunnel& tunnel, uint64_t now_ms) {
  // Datagrams from the server's address and port only.
  uint8_t buffer[2048];
  for (int i = 0; i < 256; ++i) {
    IpAddress from;
    uint16_t port = 0;
    uint32_t length = 0;
    if (!tunnel.socket->receive_from_ip(ByteView(buffer), &from, &port, &length)) break;
    if (!(from == config_.server) || port != config_.port || length > sizeof buffer) continue;
    (void)tunnel.connection->receive(ConstByteView(buffer, length), now_ms);
  }
  (void)tunnel.connection->poll(now_ms);
  if (tunnel.connection->closed()) return refuse(tunnel);
  if (tunnel.state != Tunnel::State::Ready && now_ms - tunnel.started_ms > kSetupTimeoutMs) return refuse(tunnel);
  if (!tunnel.connection->established()) return true;
  const uint32_t type = tunnel.tunnel_type();
  if (tunnel.state == Tunnel::State::Udp) {
    // The security handshake: TLS over RDP-UDP-R, DTLS over RDP-UDP-L (MS-RDPEMT 1.3.1). The certificate is compared afterwards.
    TlsConfig tc;
    tc.server_name = config_.server_name;
    tc.verify_certificates = false;
    tc.skip_hostname_check = true;
    tc.random = config_.random;
    tunnel.state = Tunnel::State::Securing;
    if (tunnel.lossy) {
      tunnel.dtls = UniquePointer<DtlsClient>::make(allocator_, allocator_, tc, tunnel, tunnel.connection->payload_limit());
      if (!tunnel.dtls || !tunnel.dtls->start(now_ms)) return refuse(tunnel);
    } else {
      SharedPointer<StreamOverUdp> stream = SharedPointer<StreamOverUdp>::make(allocator_, *tunnel.connection, *config_.stack, config_.server, config_.port);
      if (!stream) [[unlikely]] return refuse(tunnel);
      tunnel.tls = UniquePointer<TlsSocket>::make(allocator_, *config_.stack, allocator_, tc, SharedPointer<ITcpSocket>(stream));
      if (!tunnel.tls) [[unlikely]] return refuse(tunnel);
    }
  }
  if (tunnel.lossy) {
    ByteBuffer datagram(allocator_);
    bool gap = false;
    while (tunnel.connection->take_datagram(&datagram, &gap)) {
      if (!tunnel.dtls->receive(datagram.view(), now_ms)) return refuse(tunnel);
      datagram.clear();
    }
    if (!tunnel.dtls->poll(now_ms) || tunnel.dtls->closed()) return refuse(tunnel);
    if (tunnel.state == Tunnel::State::Securing && tunnel.dtls->handshake_complete()) {
      if (!on_secure(tunnel)) return false;   // (the session failed)
      if (!find(type)) return true;
    }
    ByteBuffer record(allocator_);
    while (find(type) && tunnel.dtls->take(&record)) {
      TunnelPdu pdu;
      uint64_t used = 0;
      bool incomplete = false;
      if (parse_tunnel_pdu(record.view(), &pdu, &used, &incomplete) && !on_tunnel_pdu(tunnel, pdu, now_ms)) return false;   // (a damaged one is dropped)
      record.clear();
    }
    return true;
  }
  (void)tunnel.tls->is_connected();   // (moves the handshake on)
  if (tunnel.tls->failed()) return refuse(tunnel);
  if (tunnel.state == Tunnel::State::Securing) {
    if (!tunnel.tls->handshake_complete()) return true;
    if (!on_secure(tunnel)) return false;   // (the session failed)
      if (!find(type)) return true;
  }
  for (;;) {
    const uint32_t got = tunnel.tls->receive(ByteView(buffer));
    if (!got) break;
    if (tunnel.rx.size() + got > (1u << 20) || !tunnel.rx.append(ConstByteView(buffer, got))) [[unlikely]] return refuse(tunnel);
  }
  uint64_t at = 0;
  while (find(type) && at < tunnel.rx.size()) {
    TunnelPdu pdu;
    uint64_t used = 0;
    bool incomplete = false;
    if (!parse_tunnel_pdu(tunnel.rx.view().subview(at), &pdu, &used, &incomplete)) {
      if (incomplete) break;
      return refuse(tunnel);   // (the reliable stream is out of step: no way back into it)
    }
    if (!on_tunnel_pdu(tunnel, pdu, now_ms)) return false;
    at += used;
  }
  if (find(type) && at) {
    ByteBuffer rest(allocator_);
    if (!rest.append(tunnel.rx.view().subview(at))) [[unlikely]] return refuse(tunnel);
    tunnel.rx.clear();
    if (!tunnel.rx.append(rest.view())) [[unlikely]] return refuse(tunnel);
  }
  return true;
}

bool Multitransport::dvc_tunnel_ready(uint32_t tunnel_type) const {
  const Tunnel* t = find(tunnel_type);
  return t && t->state == Tunnel::State::Ready;
}

uint32_t Multitransport::dvc_tunnel_max_pdu(uint32_t tunnel_type) const {
  const Tunnel* t = find(tunnel_type);
  if (!t || !t->lossy) return kMaxPdu;
  const uint32_t room = t->dtls ? t->dtls->max_application_data() : 0;
  return room > 4 ? room - 4 : 0;   // (the tunnel header)
}

bool Multitransport::dvc_tunnel_send(uint32_t tunnel_type, ConstByteView pdu) {
  Tunnel* t = find(tunnel_type);
  if (!t || t->state != Tunnel::State::Ready) return true;
  ByteBuffer out(allocator_);
  if (!write_tunnel_pdu(&out, TunnelPdu::kData, 0, ConstByteView(), pdu)) [[unlikely]] return false;
  return send_tunnel_pdu(*t, out.view());
}

void Multitransport::dvc_tunnel_switched(uint32_t tunnel_type) {
  Tunnel* t = find(tunnel_type);
  if (!t || t->state != Tunnel::State::Ready || t->switched) return;
  t->switched = true;
  // What came before the switch, in order.
  ByteBuffer held(allocator_);
  if (!held.append(t->held.view())) [[unlikely]] return;
  t->held.clear();
  ByteReader r(held.view());
  while (!r.at_end()) {
    const uint32_t n = r.le32();
    const ConstByteView pdu = r.take(n);
    if (!r.ok() || !host_.mt_dvc_pdu(tunnel_type, pdu)) return;
  }
}

}  // namespace network::remote::rdp
