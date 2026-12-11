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

// RDP auto-detection and the UDP multitransport (Rdp/RdpMultitransport.hpp) against a server end made of the test's parts: the
// MS-RDPEUDP server of tests/RdpUdpServer.hpp, the TLS server of tests/VpnTlsServer.hpp over its reliable stream, the DTLS server of
// tests/DtlsTestServer.hpp over its lossy datagrams, and the MS-RDPEMT tunnel PDUs written here:
//   * every Auto-Detect Request type answered as MS-RDPBCGR 2.2.14 says, on each path; truncated and bit-flipped requests;
//   * tunnel PDUs written, parsed, cut short and with bits flipped;
//   * a reliable and a lossy tunnel made (Initiate Multitransport Request, UDP, TLS / DTLS, Tunnel Create Request and Response, the
//     Initiate Multitransport Response S_OK), DVC PDUs both ways (those before the Soft-Sync switch held), auto-detection in a tunnel;
//   * the fallbacks, each answered E_ABORT once: UDP blocked, a server that never answers, another certificate over UDP, a refused Tunnel
//     Create, a server without Soft-Sync, a request that is not valid.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <deque>
#include <memory>
#include <string>
#include <vector>
#include "Network/RemoteDesktop/Rdp/RdpMultitransport.hpp"
#include "Network/Udp/IUdpSocket.hpp"
#include "FakeNet.hpp"
#include "RdpUdpServer.hpp"
using namespace network;   // (VpnTlsServer.hpp names network types unqualified)
#include "VpnTlsServer.hpp"
#include "DtlsTestServer.hpp"

using namespace network::remote::rdp;
using Bytes = std::vector<uint8_t>;

namespace {

struct TestAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return size ? malloc(size) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    return size ? aligned_alloc(alignment < 16 ? 16 : alignment, (size + alignment - 1) / alignment * alignment) : nullptr;
  }
  void deallocate(void* p) override { free(p); }
};

struct CounterRandom final : crypto::IRandom {
  uint64_t state = 0x9E3779B97F4A7C15ull;
  bool fill(ByteView out) override {
    for (uint8_t& b : out) {
      state ^= state << 13, state ^= state >> 7, state ^= state << 17;
      b = static_cast<uint8_t>(state);
    }
    return true;
  }
};

int g_failed = 0;
#define CHECK(...)                                            \
  do {                                                        \
    if (!(__VA_ARGS__)) {                                     \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); \
      ++g_failed;                                             \
    }                                                         \
  } while (0)

void le16(Bytes& b, uint32_t v) { b.push_back(uint8_t(v)), b.push_back(uint8_t(v >> 8)); }
void le32(Bytes& b, uint32_t v) { le16(b, v), le16(b, v >> 16); }
uint32_t rd_le16(const Bytes& b, size_t at) { return uint32_t(b[at]) | uint32_t(b[at + 1]) << 8; }
uint32_t rd_le32(const Bytes& b, size_t at) { return rd_le16(b, at) | rd_le16(b, at + 2) << 16; }
Bytes copy_of(const ByteBuffer& b) { return Bytes(b.view().data(), b.view().data() + b.size()); }

Bytes request(uint16_t sequence, uint16_t type, const Bytes& extra = {}) {
  Bytes r = {uint8_t(6 + extra.size()), 0x00};
  le16(r, sequence), le16(r, type);
  r.insert(r.end(), extra.begin(), extra.end());
  return r;
}

void test_auto_detect() {
  TestAllocator a;
  AutoDetect ad;
  ByteBuffer out(a);
  // RTT, connect-time and continuous: RTT Measure Response (len 6, type 1, the sequence number, 0x0000).
  for (uint16_t type : {uint16_t(0x1001), uint16_t(0x0001)}) {
    out.clear();
    const Bytes rq = request(0x77, type);
    CHECK(ad.handle(ConstByteView(rq.data(), rq.size()), AutoDetectPath::MessageChannel, 100, &out));
    CHECK(copy_of(out) == Bytes({6, 1, 0x77, 0, 0, 0}));
  }
  // Connect-time bandwidth: Start, a payload, Stop with a payload: Results 0x0003 with the time and the bytes counted.
  out.clear();
  Bytes rq = request(1, 0x1014);
  CHECK(ad.handle(ConstByteView(rq.data(), rq.size()), AutoDetectPath::MessageChannel, 1000, &out) && out.size() == 0);
  Bytes payload = {0, 0};
  payload[0] = 100;
  payload.resize(102, 0xAB);
  rq = request(2, 0x0002, payload);
  rq[0] = 8;
  ad.count(AutoDetectPath::MessageChannel, rq.size());
  CHECK(ad.handle(ConstByteView(rq.data(), rq.size()), AutoDetectPath::MessageChannel, 1010, &out) && out.size() == 0);
  Bytes stop_extra = {20, 0};
  stop_extra.resize(22, 0xCD);
  rq = request(3, 0x002B, stop_extra);
  rq[0] = 8;
  ad.count(AutoDetectPath::MessageChannel, rq.size());
  CHECK(ad.handle(ConstByteView(rq.data(), rq.size()), AutoDetectPath::MessageChannel, 1050, &out));
  Bytes got = copy_of(out);
  CHECK(got.size() == 14 && got[0] == 0x0E && got[1] == 1 && rd_le16(got, 2) == 3 && rd_le16(got, 4) == 0x0003 && rd_le32(got, 6) == 50 &&
        rd_le32(got, 10) == 108 + 28);
  // Continuous (0x0014 / 0x0429): Results 0x000B; nothing counted on another path.
  out.clear();
  rq = request(4, 0x0014);
  CHECK(ad.handle(ConstByteView(rq.data(), rq.size()), AutoDetectPath::ReliableTunnel, 2000, &out));
  ad.count(AutoDetectPath::ReliableTunnel, 5000);
  ad.count(AutoDetectPath::LossyTunnel, 7000);
  rq = request(5, 0x0429);
  CHECK(ad.handle(ConstByteView(rq.data(), rq.size()), AutoDetectPath::ReliableTunnel, 2100, &out));
  got = copy_of(out);
  CHECK(got.size() == 14 && rd_le16(got, 4) == 0x000B && rd_le32(got, 6) == 100 && rd_le32(got, 10) == 5000);
  // The lossy tunnel's Stop answers only the Start with its sequence number.
  out.clear();
  rq = request(9, 0x0114);
  CHECK(ad.handle(ConstByteView(rq.data(), rq.size()), AutoDetectPath::LossyTunnel, 3000, &out));
  ad.count(AutoDetectPath::LossyTunnel, 1234);
  rq = request(8, 0x0629);
  CHECK(ad.handle(ConstByteView(rq.data(), rq.size()), AutoDetectPath::LossyTunnel, 3010, &out) && out.size() == 0);
  rq = request(9, 0x0629);
  CHECK(ad.handle(ConstByteView(rq.data(), rq.size()), AutoDetectPath::LossyTunnel, 3020, &out));
  got = copy_of(out);
  CHECK(got.size() == 14 && rd_le16(got, 2) == 9 && rd_le32(got, 10) == 1234);
  // A Stop with no Start: nothing.
  out.clear();
  rq = request(10, 0x0429);
  CHECK(ad.handle(ConstByteView(rq.data(), rq.size()), AutoDetectPath::MessageChannel, 4000, &out) && out.size() == 0);
  // Network Characteristics Result: kept.
  Bytes three;
  le32(three, 5), le32(three, 20000), le32(three, 12);
  rq = request(11, 0x08C0, three);
  CHECK(ad.handle(ConstByteView(rq.data(), rq.size()), AutoDetectPath::MessageChannel, 4000, &out) && out.size() == 0);
  CHECK(ad.characteristics().have_bandwidth && ad.characteristics().bandwidth_kbps == 20000 && ad.characteristics().base_rtt_ms == 5 &&
        ad.characteristics().average_rtt_ms == 12);
  Bytes two;
  le32(two, 7), le32(two, 9);
  rq = request(12, 0x0840, two);
  CHECK(ad.handle(ConstByteView(rq.data(), rq.size()), AutoDetectPath::MessageChannel, 4000, &out) && ad.characteristics().base_rtt_ms == 7);
  // Not valid: a response's type, a wrong length, cut short; bit flips: never out of bounds.
  const Bytes wrong_type = {6, 1, 0, 0, 1, 0};
  CHECK(!ad.handle(ConstByteView(wrong_type.data(), wrong_type.size()), AutoDetectPath::MessageChannel, 0, &out));
  const Bytes long_rtt = {8, 0, 0, 0, 1, 0, 0, 0};
  CHECK(!ad.handle(ConstByteView(long_rtt.data(), long_rtt.size()), AutoDetectPath::MessageChannel, 0, &out));
  const Bytes all[] = {request(1, 0x1001), request(2, 0x08C0, three), request(3, 0x002B, stop_extra), request(4, 0x0840, two)};
  for (const Bytes& b : all) {
    for (size_t n = 0; n < b.size(); ++n) {
      const Bytes cut(b.begin(), b.begin() + long(n));
      CHECK(!ad.handle(ConstByteView(cut.data(), cut.size()), AutoDetectPath::MessageChannel, 0, &out));
    }
    for (size_t bit = 0; bit < b.size() * 8; ++bit) {
      Bytes f = b;
      f[bit / 8] ^= uint8_t(1 << (bit % 8));
      (void)ad.handle(ConstByteView(f.data(), f.size()), AutoDetectPath::LossyTunnel, 0, &out);
    }
  }
}

void test_tunnel_pdus() {
  TestAllocator a;
  ByteBuffer out(a);
  const Bytes sub = {1, 2, 3, 4, 5, 6};
  const Bytes payload = {9, 8, 7};
  CHECK(write_tunnel_pdu(&out, TunnelPdu::kData, TunnelPdu::kSubheaderAutoDetectResponse, ConstByteView(sub.data(), sub.size()), ConstByteView(payload.data(), payload.size())));
  const Bytes wire = copy_of(out);
  CHECK(wire == Bytes({0x02, 3, 0, 12, 8, 1, 1, 2, 3, 4, 5, 6, 9, 8, 7}));
  TunnelPdu pdu;
  uint64_t used = 0;
  bool incomplete = false;
  CHECK(parse_tunnel_pdu(ConstByteView(wire.data(), wire.size()), &pdu, &used, &incomplete) && used == wire.size() && pdu.action == 2 &&
        pdu.payload.size() == 3 && pdu.subheaders.size() == 8);
  for (size_t n = 0; n < wire.size(); ++n) {
    CHECK(!parse_tunnel_pdu(ConstByteView(wire.data(), n), &pdu, &used, &incomplete) && incomplete);
  }
  const Bytes short_header = {0x02, 0, 0, 3};
  CHECK(!parse_tunnel_pdu(ConstByteView(short_header.data(), short_header.size()), &pdu, &used, &incomplete) && !incomplete);
  const Bytes bad_sub = {0x02, 0, 0, 6, 1, 0};   // (a subheader of length 1)
  CHECK(!parse_tunnel_pdu(ConstByteView(bad_sub.data(), bad_sub.size()), &pdu, &used, &incomplete) && !incomplete);
  for (size_t bit = 0; bit < wire.size() * 8; ++bit) {
    Bytes f = wire;
    f[bit / 8] ^= uint8_t(1 << (bit % 8));
    if (parse_tunnel_pdu(ConstByteView(f.data(), f.size()), &pdu, &used, &incomplete)) CHECK(used <= f.size());
  }
}

// ---- the network: a UDP socket of the client, the server's end of it
struct ClientSocket final : IUdpSocket {
  std::deque<Bytes> inbox;
  std::vector<Bytes> outbox;
  IpAddress server;
  uint16_t port = 3389;
  bool closed = false;
  uint16_t local_port() const override { return 50000; }
  bool send_to(Ipv4Address, uint16_t, ConstByteView) override { return false; }
  bool send_to_ip(const IpAddress& address, uint16_t to_port, ConstByteView data) override {
    if (closed || !(address == server) || to_port != port) return false;
    outbox.emplace_back(data.data(), data.data() + data.size());
    return true;
  }
  bool receive_from(ByteView, Ipv4Address*, uint16_t*, uint32_t*) override { return false; }
  bool receive_from_ip(ByteView buffer, IpAddress* from, uint16_t* from_port, uint32_t* length) override {
    if (inbox.empty()) return false;
    const Bytes d = inbox.front();
    inbox.pop_front();
    if (d.size() > buffer.size()) return false;
    for (size_t i = 0; i < d.size(); ++i) buffer[i] = d[i];
    *from = server, *from_port = port, *length = uint32_t(d.size());
    return true;
  }
  uint32_t pending() const override { return uint32_t(inbox.size()); }
  void close() override { closed = true; }
};

// The reliable stream of the server's RDP-UDP-R as the TLS server's socket.
struct StreamEnd final : ITcpSocket {
  rdpudptest::UdpServer* udp = nullptr;
  size_t read = 0;
  TcpState state() const override { return TcpState::Established; }
  bool connect(Ipv4Address, uint16_t) override { return true; }
  bool listen(uint16_t) override { return false; }
  SharedPointer<ITcpSocket> accept() override { return SharedPointer<ITcpSocket>(); }
  uint32_t send(ConstByteView data) override {
    for (uint64_t at = 0; at < data.size(); at += 1000) {
      const uint64_t n = data.size() - at < 1000 ? data.size() - at : 1000;
      udp->send(Bytes(data.data() + at, data.data() + at + n));
    }
    return uint32_t(data.size());
  }
  uint32_t receive(ByteView buffer) override {
    size_t n = udp->stream.size() - read;
    if (n > buffer.size()) n = buffer.size();
    for (size_t i = 0; i < n; ++i) buffer[i] = udp->stream[read + i];
    read += n;
    return uint32_t(n);
  }
  uint32_t available() const override { return uint32_t(udp->stream.size() - read); }
  uint32_t unsent_or_unacknowledged() const override { return 0; }
  bool is_connected() const override { return true; }
  bool peer_closed() const override { return false; }
  bool failed() const override { return false; }
  void close() override {}
  void abort() override {}
  uint16_t local_port() const override { return 3389; }
  Ipv4Address remote_address() const override { return Ipv4Address::make(10, 0, 0, 1); }
  uint16_t remote_port() const override { return 50000; }
};

// One tunnel's server end: RDP-UDP, then TLS or DTLS, then the tunnel PDUs.
struct TunnelServer {
  TestAllocator& a;
  rdpudptest::UdpServer udp;
  SharedPointer<StreamEnd> end;
  vpntest::TlsServer tls;
  dtlstest::DtlsServer dtls;
  size_t datagrams_seen = 0;
  Bytes tunnel_in;                      // the reliable stream's tunnel PDUs not yet parsed
  bool created = false, refuse_create = false;
  uint32_t create_request_id = 0;
  Bytes create_cookie;
  std::vector<Bytes> dvc_in;            // the client's DVC PDUs
  std::vector<Bytes> autodetect_responses;
  TunnelServer(TestAllocator& alloc, const vpntest::TestPki& pki, crypto::IRandom& random) : a(alloc), tls() {
    end = SharedPointer<StreamEnd>::make(a);
    end->udp = &udp;
    tls.tcp = SharedPointer<ITcpSocket>(end);
    tls.pki = &pki;
    tls.random = &random;
    dtls.pki = &pki;
    dtls.random = &random;
    dtls.fragment = 400;
  }
  bool open() const { return udp.lossy ? dtls.done : tls.state == vpntest::TlsServer::State::Open; }
  void send_pdu(const Bytes& pdu) {
    if (udp.lossy) udp.send(dtls.record(23, 1, pdu));
    else tls.send(pdu.data(), pdu.size());
  }
  void on_pdu(const Bytes& p) {
    const uint8_t action = p[0] & 0x0F;
    const size_t header = p[3];
    const Bytes subheaders(p.begin() + 4, p.begin() + long(header));
    const Bytes payload(p.begin() + long(header), p.end());
    if (subheaders.size() >= 2 && subheaders[1] == 1) autodetect_responses.emplace_back(subheaders.begin() + 2, subheaders.end());
    if (action == 0 && payload.size() == 24) {
      create_request_id = rd_le32(payload, 0);
      create_cookie.assign(payload.begin() + 8, payload.end());
      Bytes response = {0x01, 4, 0, 4};
      le32(response, refuse_create ? 0x80004005u : 0);
      send_pdu(response);
      created = !refuse_create;
    } else if (action == 2 && !payload.empty()) {
      dvc_in.push_back(payload);
    }
  }
  void step() {
    udp.step();
    if (udp.lossy) {
      for (; datagrams_seen < udp.datagrams.size(); ++datagrams_seen) {
        const size_t before = dtls.received_app.size();
        dtls.from_client(udp.datagrams[datagrams_seen]);
        for (size_t i = before; i < dtls.received_app.size(); ++i) on_pdu(dtls.received_app[i]);
      }
      for (Bytes& d : dtls.out) udp.send(d);
      dtls.out.clear();
      return;
    }
    tls.poll();
    tunnel_in.insert(tunnel_in.end(), tls.app_in.begin(), tls.app_in.end());
    tls.app_in.clear();
    while (tunnel_in.size() >= 4) {
      const size_t n = rd_le16(tunnel_in, 1) + size_t(tunnel_in[3]);
      if (tunnel_in.size() < n) break;
      on_pdu(Bytes(tunnel_in.begin(), tunnel_in.begin() + long(n)));
      tunnel_in.erase(tunnel_in.begin(), tunnel_in.begin() + long(n));
    }
  }
};

struct Host final : IMultitransportHost {
  Bytes certificate;
  std::vector<std::pair<uint16_t, Bytes>> message_channel;
  std::vector<std::pair<uint32_t, Bytes>> dvc;
  std::vector<uint32_t> closed;
  bool mt_send_message_channel(uint16_t flags, ConstByteView payload) override {
    message_channel.emplace_back(flags, Bytes(payload.data(), payload.data() + payload.size()));
    return true;
  }
  ConstByteView mt_tcp_certificate() const override { return ConstByteView(certificate.data(), certificate.size()); }
  bool mt_dvc_pdu(uint32_t type, ConstByteView pdu) override {
    dvc.emplace_back(type, Bytes(pdu.data(), pdu.data() + pdu.size()));
    return true;
  }
  void mt_tunnel_closed(uint32_t type) override { closed.push_back(type); }
};

struct World {
  TestAllocator a;
  CounterRandom random;
  vpntest::TestPki pki;
  fakenet::FakeStack stack;
  Host host;
  std::vector<SharedPointer<ClientSocket>> sockets;   // (kept here too: the client lets go of a closed one)
  std::vector<std::unique_ptr<TunnelServer>> servers;
  std::unique_ptr<Multitransport> mt;
  bool udp_blocked = false, drop_all = false;
  uint64_t now = 10000;
  IpAddress server = IpAddress(Ipv4Address::make(10, 0, 0, 2));

  World() {
    pki.make("rdp.example.test", random);
    host.certificate = pki.server_der;
    stack.udp_factory = [this]() {
      if (udp_blocked) return SharedPointer<IUdpSocket>();
      SharedPointer<ClientSocket> s = SharedPointer<ClientSocket>::make(a);
      s->server = server;
      sockets.push_back(s);
      servers.push_back(std::make_unique<TunnelServer>(a, pki, random));
      return SharedPointer<IUdpSocket>(s);
    };
    MultitransportConfig config;
    config.stack = &stack;
    config.server = server;
    config.port = 3389;
    config.random = &random;
    mt = std::make_unique<Multitransport>(a, host, config);
    mt->set_server_flags(Multitransport::kOfferedFlags);
  }
  Bytes initiate(uint32_t id, uint16_t protocol) {
    Bytes b;
    le32(b, id), le16(b, protocol), le16(b, 0);
    for (int i = 0; i < 16; ++i) b.push_back(uint8_t(0xA0 + i));
    return b;
  }
  void step(uint64_t ms = 10) {
    for (size_t i = 0; i < sockets.size(); ++i) {
      ClientSocket& s = *sockets[i];
      TunnelServer& t = *servers[i];
      for (Bytes& d : s.outbox)
        if (!drop_all) t.udp.from_client(d);
      s.outbox.clear();
      t.step();
      for (Bytes& d : t.udp.out)
        if (!drop_all) s.inbox.push_back(d);
      t.udp.out.clear();
    }
    now += ms;
    CHECK(mt->poll(now));
  }
  // The last Initiate Multitransport Response: (requestId, hrResponse).
  bool response(uint32_t* id, uint32_t* hr) const {
    for (size_t i = host.message_channel.size(); i-- > 0;) {
      const auto& m = host.message_channel[i];
      if (m.first != 0x0004 || m.second.size() != 8) continue;
      *id = rd_le32(m.second, 0), *hr = rd_le32(m.second, 4);
      return true;
    }
    return false;
  }
  int responses() const {
    int n = 0;
    for (const auto& m : host.message_channel) n += m.first == 0x0004;
    return n;
  }
};

void test_tunnel(bool lossy) {
  World w;
  const uint32_t type = lossy ? Multitransport::kTunnelUdpFecL : Multitransport::kTunnelUdpFecR;
  const Bytes rq = w.initiate(0x1234, lossy ? Multitransport::kProtocolUdpFecL : Multitransport::kProtocolUdpFecR);
  CHECK(w.mt->handle_request(ConstByteView(rq.data(), rq.size()), w.now));
  CHECK(w.sockets.size() == 1 && w.responses() == 0);
  for (int i = 0; i < 400 && !w.mt->tunnel_ready(type); ++i) w.step();
  CHECK(w.mt->tunnel_ready(type));
  if (w.servers.empty()) return;
  TunnelServer& t = *w.servers[0];
  CHECK(t.udp.lossy == lossy && t.open() && t.created && t.create_request_id == 0x1234 && t.create_cookie.size() == 16 && t.create_cookie[0] == 0xA0);
  uint32_t id = 0, hr = 1;
  CHECK(w.response(&id, &hr) && id == 0x1234 && hr == Multitransport::kSOk && w.responses() == 1);
  // DVC PDUs from the server before the switch: held; after it, given to the session in order.
  const Bytes early = {0x30, 7, 'e', 'a', 'r', 'l', 'y'}, late = {0x30, 7, 'l', 'a', 't', 'e'};
  t.send_pdu([&] { Bytes p = {0x02}; le16(p, uint32_t(early.size())); p.push_back(4); p.insert(p.end(), early.begin(), early.end()); return p; }());
  for (int i = 0; i < 20; ++i) w.step();
  CHECK(w.host.dvc.empty());
  w.mt->dvc_tunnel_switched(type);
  CHECK(w.host.dvc.size() == 1 && w.host.dvc[0].first == type && w.host.dvc[0].second == early);
  t.send_pdu([&] { Bytes p = {0x02}; le16(p, uint32_t(late.size())); p.push_back(4); p.insert(p.end(), late.begin(), late.end()); return p; }());
  for (int i = 0; i < 20; ++i) w.step();
  CHECK(w.host.dvc.size() == 2 && w.host.dvc[1].second == late);
  // The client's DVC PDUs to the server.
  const Bytes up = {0x30, 7, 'u', 'p'};
  CHECK(w.mt->dvc_tunnel_send(type, ConstByteView(up.data(), up.size())));
  CHECK(w.mt->dvc_tunnel_max_pdu(type) >= 900 && w.mt->dvc_tunnel_max_pdu(type) <= Multitransport::kMaxPdu);
  for (int i = 0; i < 20; ++i) w.step();
  CHECK(t.dvc_in.size() == 1 && t.dvc_in[0] == up);
  // An RTT Measure Request in a subheader: answered in a subheader on the tunnel.
  Bytes ad = {0x02, 0, 0, uint8_t(4 + 2 + 6), 8, 0};
  const Bytes rtt = request(0x55, 0x0001);
  ad.insert(ad.end(), rtt.begin(), rtt.end());
  t.send_pdu(ad);
  for (int i = 0; i < 20; ++i) w.step();
  CHECK(t.autodetect_responses.size() == 1 && t.autodetect_responses[0] == Bytes({6, 1, 0x55, 0, 0, 0}));
  // A second request for the same kind of tunnel: refused; the tunnel stays.
  const Bytes again = w.initiate(0x9999, lossy ? Multitransport::kProtocolUdpFecL : Multitransport::kProtocolUdpFecR);
  CHECK(w.mt->handle_request(ConstByteView(again.data(), again.size()), w.now));
  CHECK(w.response(&id, &hr) && id == 0x9999 && hr == Multitransport::kEAbort && w.mt->tunnel_ready(type));
  // The server goes silent: after the peer timeout the tunnel closes and its channels go back to TCP.
  w.drop_all = true;
  for (int i = 0; i < 1000 && w.mt->tunnel_ready(type); ++i) w.step(100);
  CHECK(!w.mt->tunnel_ready(type) && w.host.closed == std::vector<uint32_t>({type}));
  CHECK(w.responses() == 2);   // (no E_ABORT for a tunnel already answered S_OK)
}

void test_fallbacks() {
  uint32_t id = 0, hr = 0;
  {   // UDP blocked: no socket to be had.
    World w;
    w.udp_blocked = true;
    const Bytes rq = w.initiate(1, Multitransport::kProtocolUdpFecR);
    CHECK(w.mt->handle_request(ConstByteView(rq.data(), rq.size()), w.now));
    CHECK(w.response(&id, &hr) && id == 1 && hr == Multitransport::kEAbort && w.responses() == 1);
  }
  {   // The datagrams go nowhere: E_ABORT once the setup times out (or the SYNs run out), and only once.
    World w;
    w.drop_all = true;
    const Bytes rq = w.initiate(2, Multitransport::kProtocolUdpFecL);
    CHECK(w.mt->handle_request(ConstByteView(rq.data(), rq.size()), w.now));
    for (int i = 0; i < 300; ++i) w.step(100);
    CHECK(w.response(&id, &hr) && id == 2 && hr == Multitransport::kEAbort && w.responses() == 1 && !w.mt->tunnel_ready(Multitransport::kTunnelUdpFecL));
    CHECK(w.sockets[0]->closed);
  }
  {   // Another certificate over UDP than over TCP.
    World w;
    w.host.certificate[w.host.certificate.size() - 1] ^= 1;
    const Bytes rq = w.initiate(3, Multitransport::kProtocolUdpFecR);
    CHECK(w.mt->handle_request(ConstByteView(rq.data(), rq.size()), w.now));
    for (int i = 0; i < 300 && !w.responses(); ++i) w.step();
    CHECK(w.response(&id, &hr) && id == 3 && hr == Multitransport::kEAbort && w.servers[0]->create_request_id == 0);
  }
  {   // The Tunnel Create Response refuses.
    World w;
    const Bytes rq = w.initiate(4, Multitransport::kProtocolUdpFecL);
    CHECK(w.mt->handle_request(ConstByteView(rq.data(), rq.size()), w.now));
    w.servers[0]->refuse_create = true;
    for (int i = 0; i < 300 && !w.responses(); ++i) w.step();
    CHECK(w.response(&id, &hr) && id == 4 && hr == Multitransport::kEAbort && !w.mt->tunnel_ready(Multitransport::kTunnelUdpFecL));
  }
  {   // A server without Soft-Sync; a request that is cut short; an unknown protocol.
    World w;
    w.mt->set_server_flags(Multitransport::kTransportUdpFecR);
    Bytes rq = w.initiate(5, Multitransport::kProtocolUdpFecR);
    CHECK(w.mt->handle_request(ConstByteView(rq.data(), rq.size()), w.now) && w.response(&id, &hr) && id == 5 && hr == Multitransport::kEAbort);
    w.mt->set_server_flags(Multitransport::kOfferedFlags);
    rq = w.initiate(6, Multitransport::kProtocolUdpFecR);
    rq.pop_back();
    CHECK(w.mt->handle_request(ConstByteView(rq.data(), rq.size()), w.now) && w.response(&id, &hr) && id == 6 && hr == Multitransport::kEAbort);
    rq = w.initiate(7, 0x0004);
    CHECK(w.mt->handle_request(ConstByteView(rq.data(), rq.size()), w.now) && w.response(&id, &hr) && id == 7 && hr == Multitransport::kEAbort);
    CHECK(w.sockets.empty());
  }
}

}  // namespace

int main() {
  printf("auto-detect\n");
  test_auto_detect();
  printf("tunnel PDUs\n");
  test_tunnel_pdus();
  printf("reliable tunnel\n");
  test_tunnel(false);
  printf("lossy tunnel\n");
  test_tunnel(true);
  printf("fallbacks\n");
  test_fallbacks();
  if (g_failed) {
    printf("RdpMultitransportTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("RdpMultitransportTest: all passed\n");
  return 0;
}
