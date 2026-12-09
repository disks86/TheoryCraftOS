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

// The PPTP test server (included by VpnPppTest.cpp, after its helpers): a PAC on lan.b answering the control connection on TCP 1723 and
// carrying the call's PPP (PppPeer) in Enhanced GRE, with switches for loss, reordering and misbehaviour.

static uint16_t be16_at(const std::vector<uint8_t>& v, size_t i) { return static_cast<uint16_t>((v[i] << 8) | v[i + 1]); }
static uint32_t be32_at(const uint8_t* p) { return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | p[3]; }
static void put16(std::vector<uint8_t>& v, uint16_t x) { v.push_back(static_cast<uint8_t>(x >> 8)), v.push_back(static_cast<uint8_t>(x)); }
static void put32(std::vector<uint8_t>& v, uint32_t x) { put16(v, static_cast<uint16_t>(x >> 16)), put16(v, static_cast<uint16_t>(x)); }

struct PptpServer {
  VpnBed& bed;
  PppPeer peer;
  SharedPointer<ITcpSocket> listener, conn;
  SharedPointer<IRawSocket> gre;
  std::vector<uint8_t> in;
  uint16_t call_id = 0x4242, client_call = 0;
  bool call_up = false, stopped = false, cleared = false;
  uint32_t send_sequence = 1000, received = 0;
  bool have_received = false;
  int start_result = 1, call_result = 1;
  int drop_every = 0;             // every n-th GRE frame to the client is lost
  bool reorder = false;           // frames to the client go out in swapped pairs
  bool corrupt_magic = false;
  std::vector<uint8_t> held;      // (reordering)
  int frames_to_client = 0, gre_from_client = 0, duplicates = 0, acks_only = 0;
  std::vector<uint16_t> messages;  // control message types received
  bool silent_after_start = false;

  explicit PptpServer(VpnBed& b) : bed(b) {
    listener = bed.lan.b.tcp_open();
    assert(listener->listen(1723));
    gre = bed.lan.b.raw_open(false, 47, RawKind::Packets, 0);
    assert(gre);
    peer.mppe = PppPeer::Mppe::Stateless;
    peer.send = [this](const std::vector<uint8_t>& f) { send_gre(f); };
    peer.deliver = [this](const uint8_t* p, size_t n) { bed.tunnel_b.deliver(ConstByteView(p, n)); };
  }

  void control(uint16_t type, const std::vector<uint8_t>& body) {
    std::vector<uint8_t> m;
    put16(m, static_cast<uint16_t>(12 + body.size()));
    put16(m, 1);
    put32(m, corrupt_magic ? 0x1A2B3C4E : 0x1A2B3C4D);
    put16(m, type);
    put16(m, 0);
    m.insert(m.end(), body.begin(), body.end());
    CHECK(conn->send(ConstByteView(m.data(), m.size())) == m.size());
  }

  void send_raw_gre(const std::vector<uint8_t>& frame, bool with_ack) {
    std::vector<uint8_t> g = {static_cast<uint8_t>(0x20 | (frame.empty() ? 0 : 0x10)), static_cast<uint8_t>((with_ack ? 0x80 : 0) | 1)};
    put16(g, 0x880B);
    put16(g, static_cast<uint16_t>(frame.size()));
    put16(g, client_call);
    if (!frame.empty()) put32(g, send_sequence++);
    if (with_ack) put32(g, received);
    g.insert(g.end(), frame.begin(), frame.end());
    gre->send_to_ip(IpAddress(Ipv4Address::make(10, 0, 0, 1)), 0, ConstByteView(g.data(), g.size()));
  }
  void send_gre(const std::vector<uint8_t>& frame) {
    if (!call_up) return;
    ++frames_to_client;
    if (drop_every && frames_to_client % drop_every == 0) {
      ++send_sequence;   // lost on the way
      return;
    }
    if (reorder) {
      // Build the packet now (so its sequence number is this frame's) but send it after the next one.
      std::vector<uint8_t> g = {0x30, static_cast<uint8_t>(0x80 | 1)};
      put16(g, 0x880B);
      put16(g, static_cast<uint16_t>(frame.size()));
      put16(g, client_call);
      put32(g, send_sequence++);
      put32(g, received);
      g.insert(g.end(), frame.begin(), frame.end());
      if (held.empty()) {
        held = g;
      } else {
        gre->send_to_ip(IpAddress(Ipv4Address::make(10, 0, 0, 1)), 0, ConstByteView(g.data(), g.size()));
        gre->send_to_ip(IpAddress(Ipv4Address::make(10, 0, 0, 1)), 0, ConstByteView(held.data(), held.size()));
        held.clear();
      }
      return;
    }
    send_raw_gre(frame, have_received);
  }

  void poll() {
    if (!conn) conn = listener->accept();
    if (conn) {
      uint8_t b[2048];
      for (uint32_t n; (n = conn->receive(ByteView(b))) > 0;) in.insert(in.end(), b, b + n);
      while (in.size() >= 2) {
        const uint16_t length = be16_at(in, 0);
        if (in.size() < length || length < 12) break;
        std::vector<uint8_t> m(in.begin(), in.begin() + length);
        in.erase(in.begin(), in.begin() + length);
        handle(be16_at(m, 8), std::vector<uint8_t>(m.begin() + 12, m.end()));
      }
    }
    uint8_t buffer[2048];
    IpAddress from;
    uint16_t port;
    uint32_t n;
    while (gre->receive_from_ip(ByteView(buffer), &from, &port, &n)) {
      if (n < 20) continue;
      const uint32_t ihl = (buffer[0] & 15) * 4u;
      handle_gre(buffer + ihl, n - ihl);
    }
    if (!held.empty() && bed.steps % 50 == 0) {   // a frame without a partner goes out on its own
      gre->send_to_ip(IpAddress(Ipv4Address::make(10, 0, 0, 1)), 0, ConstByteView(held.data(), held.size()));
      held.clear();
    }
    peer.poll(bed.lan.clock.us / 1000);
  }

  void handle(uint16_t type, const std::vector<uint8_t>& body) {
    messages.push_back(type);
    switch (type) {
      case 1: {   // Start-Control-Connection-Request
        if (silent_after_start) return;
        CHECK(body.size() == 144 && be16_at(body, 0) == 0x0100);
        std::vector<uint8_t> r;
        put16(r, 0x0100);
        r.push_back(static_cast<uint8_t>(start_result));
        r.push_back(0);
        put32(r, 3);
        put32(r, 3);
        put16(r, 1);
        put16(r, 1);
        std::string host = "testpac";
        host.resize(64, '\0');
        r.insert(r.end(), host.begin(), host.end());
        r.insert(r.end(), 64, 0);
        control(2, r);
        break;
      }
      case 7: {   // Outgoing-Call-Request
        CHECK(body.size() == 156);
        client_call = be16_at(body, 0);
        std::vector<uint8_t> r;
        put16(r, call_id);
        put16(r, client_call);
        r.push_back(static_cast<uint8_t>(call_result));
        r.push_back(0);
        put16(r, 0);
        put32(r, 100000000);
        put16(r, 32);
        put16(r, 0);
        put32(r, 0);
        control(8, r);
        if (call_result == 1) {
          call_up = true;
          peer.start(bed.lan.clock.us / 1000);
        }
        break;
      }
      case 15: break;   // Set-Link-Info
      case 5: {          // Echo-Request
        std::vector<uint8_t> r(body.begin(), body.begin() + 4);
        r.insert(r.end(), {1, 0, 0, 0});
        control(6, r);
        break;
      }
      case 12: {         // Call-Clear-Request
        cleared = true;
        call_up = false;
        std::vector<uint8_t> r;
        put16(r, call_id);
        r.push_back(1);
        r.push_back(0);
        put16(r, 0);
        put16(r, 0);
        r.insert(r.end(), 128, 0);
        control(13, r);
        break;
      }
      case 3:            // Stop-Control-Connection-Request
        stopped = true;
        control(4, {1, 0, 0, 0});
        break;
      default: break;
    }
  }

  void handle_gre(const uint8_t* p, size_t n) {
    if (n < 8 || p[0] & 0x0F || (p[1] & 7) != 1 || p[2] != 0x88 || p[3] != 0x0B) return;
    const uint16_t length = static_cast<uint16_t>((p[4] << 8) | p[5]);
    CHECK(static_cast<uint16_t>((p[6] << 8) | p[7]) == call_id);
    size_t at = 8;
    uint32_t seq = 0;
    if (p[0] & 0x10) seq = be32_at(p + at), at += 4;
    if (p[1] & 0x80) at += 4;
    if (!(p[0] & 0x10)) {
      ++acks_only;
      return;
    }
    if (at + length > n) return;
    ++gre_from_client;
    if (have_received && static_cast<int32_t>(seq - received) <= 0) {
      ++duplicates;
      return;
    }
    have_received = true;
    received = seq;
    peer.input(p + at, length);
  }
};

static VpnProfile& pptp_profile(VpnProfile& p) {
  p.protocol = VpnProtocol::Pptp;
  CHECK(p.name.assign("PPTP office"));
  CHECK(p.server.assign("10.0.0.2"));
  CHECK(p.settings.set(keys::kUser, "alice"));
  return p;
}

struct PptpRun {
  VpnBed bed;
  VpnProfile profile{bed.lan.alloc};
  PptpServer server{bed};
  UniquePointer<IVpnTunnel> client;
  PptpRun() {
    pptp_profile(profile);
    bed.secrets.secrets["password"] = "correct horse";
    bed.server_poll = [this] { server.poll(); };
    bed.server_send = [this](ConstByteView p) { return server.peer.send_ip(p.data(), p.size()); };
  }
  bool connect() {
    client = make_pptp_tunnel(bed.environment(profile));
    if (!client) return false;
    bed.client = client.get();
    if (!client->start()) return false;
    bed.run_until([&] { return client->state() == TunnelState::Up || tunnel_finished(client->state()); }, 60000);
    if (client->state() != TunnelState::Up) return false;
    bed.bring_up(client->addresses());
    return true;
  }
  bool stop() {
    client->stop();
    return bed.run_until([&] { return tunnel_finished(client->state()); }, 20000);
  }
};

static void test_pptp() {
  // The whole of it: MS-CHAPv2, MPPE-128, IPv4 and IPv6, TCP both ways, UDP near the MTU, a clean stop.
  {
    PptpRun r;
    CHECK(r.connect());
    CHECK(has_line(r.bed.logs, "warning"));
    CHECK(str(r.client->description()) == "PPTP, MS-CHAPv2, MPPE-128 stateless");
    CHECK(r.client->addresses().ipv4 == Ipv4Address::make(10, 99, 0, 2));
    CHECK(r.client->addresses().mtu <= 1500 - 20 - 16 - 4 - 4);
    CHECK(r.bed.echo(30000));
    CHECK(r.bed.echo(10000, true));
    CHECK(r.bed.udp_round_trip(r.client->addresses().mtu - 28));
    CHECK(r.stop());
    CHECK(r.client->state() == TunnelState::Closed);
    CHECK(r.server.cleared && r.server.stopped);
    CHECK(r.server.peer.terminated);
    const TunnelStatistics s = r.client->statistics();
    CHECK(s.packets_sent > 20 && s.packets_received > 20);
  }
  // GRE frames lost and reordered on the way to the client: TCP still gets through whole.
  {
    PptpRun r;
    r.server.drop_every = 9;
    CHECK(r.connect());
    // (less than the echo service's send buffer holds: with frames lost, what it has sent stays there until acknowledged)
    for (int i = 0; i < 3; ++i) CHECK(r.bed.echo(6000));
    CHECK(r.stop());
  }
  {
    PptpRun r;
    r.server.reorder = true;
    CHECK(r.connect());
    CHECK(r.bed.echo(20000));
    CHECK(r.client->statistics().packets_dropped < 5);
  }
  // Refusals and misbehaviour.
  {
    PptpRun r;
    r.server.peer.password = "something else";
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Authentication);
  }
  {
    PptpRun r;
    r.server.peer.mppe = PppPeer::Mppe::Off;   // MPPE refused by the server
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Unsupported);
  }
  {
    PptpRun r;
    r.server.start_result = 4;
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Unsupported);
  }
  {
    PptpRun r;
    r.server.call_result = 4;
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Unsupported);
    CHECK(str(r.client->error_text()).find("busy") != std::string::npos);
  }
  {
    PptpRun r;
    r.server.corrupt_magic = true;
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Protocol);
  }
  {
    PptpRun r;
    r.server.silent_after_start = true;
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Timeout);
  }
  {
    PptpRun r;
    CHECK(r.profile.settings.set(ppp::keys::kMppe, "allow"));
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Configuration);
  }
  {   // nothing listens on 1723
    VpnBed bed;
    VpnProfile p(bed.lan.alloc);
    pptp_profile(p);
    bed.secrets.secrets["password"] = "x";
    auto c = make_pptp_tunnel(bed.environment(p));
    bed.client = c.get();
    CHECK(c->start());
    CHECK(bed.run_until([&] { return tunnel_finished(c->state()); }, 60000));
    CHECK(c->error() == TunnelError::Unreachable);
  }
  // The server goes away while up: the PPP echo finds out.
  {
    PptpRun r;
    CHECK(r.profile.settings.set(ppp::keys::kEchoInterval, "2"));
    CHECK(r.connect());
    r.server.peer.answer_echo = false;
    r.server.call_up = false;   // nothing more from the server
    CHECK(r.bed.run_until([&] { return tunnel_finished(r.client->state()); }, 30000));
    CHECK(r.client->error() == TunnelError::Timeout);
  }
  // The server ends the call: closed, not failed.
  {
    PptpRun r;
    CHECK(r.connect());
    r.server.peer.terminate();
    CHECK(r.bed.run_until([&] { return tunnel_finished(r.client->state()); }, 20000));
    CHECK(r.client->state() == TunnelState::Closed);
  }
  // Fuzzing the GRE and control parsers from the server's side.
  {
    PptpRun r;
    CHECK(r.connect());
    uint32_t seed = 5;
    auto rnd = [&] { return seed = seed * 1103515245 + 12345, seed >> 8; };
    for (int i = 0; i < 400; ++i) {
      std::vector<uint8_t> g = {0x30, 0x81, 0x88, 0x0B, 0, 20};
      put16(g, r.server.client_call);
      put32(g, rnd());
      put32(g, rnd());
      for (int k = 0; k < 20; ++k) g.push_back(static_cast<uint8_t>(rnd()));
      g.resize(rnd() % (g.size() + 1));
      if (!g.empty()) g[rnd() % g.size()] ^= static_cast<uint8_t>(1u << (rnd() % 8));
      r.server.gre->send_to_ip(IpAddress(Ipv4Address::make(10, 0, 0, 1)), 0, ConstByteView(g.data(), g.size()));
      if (i % 20 == 0) r.bed.step();
    }
    r.bed.run_until([] { return false; }, 300);
    CHECK(r.client->state() == TunnelState::Up || r.client->state() == TunnelState::Failed);
    // Junk control messages: unknown types are ignored, a broken length fails the tunnel.
    r.server.control(99, {1, 2, 3});
    r.bed.run_until([] { return false; }, 50);
    std::vector<uint8_t> broken = {0, 4, 0, 1};
    r.server.conn->send(ConstByteView(broken.data(), broken.size()));
    CHECK(r.bed.run_until([&] { return tunnel_finished(r.client->state()); }, 2000));
    CHECK(r.client->error() == TunnelError::Protocol);
  }
}
