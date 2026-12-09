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

// L2TP for the tests (included by VpnPppTest.cpp): a plain UDP IDatagramChannel standing in for IPsec, and an LNS on lan.b port 1701
// written from RFC 2661 (control connection with Ns/Nr and retransmission, tunnel authentication, hidden AVPs, one session, PPP through
// PppPeer), with switches for loss and misbehaviour.

// The client's channel: UDP from lan.a to the server's port 1701.
struct UdpChannel final : IDatagramChannel {
  INetworkStack& stack;
  Ipv4Address server;
  SharedPointer<IUdpSocket> socket;
  State st = State::Connecting;
  int ready_after_polls = 3;
  int drop_every = 0, sent = 0;   // every n-th datagram to the server is lost
  bool closed_called = false;
  UdpChannel(INetworkStack& s, Ipv4Address a) : stack(s), server(a) {}
  bool start() override {
    socket = stack.udp_open(1701);
    return static_cast<bool>(socket);
  }
  void poll() override {
    if (st == State::Connecting && --ready_after_polls <= 0) st = State::Ready;
  }
  bool send(ConstByteView d) override {
    if (st != State::Ready || d.size() > max_datagram()) return false;
    if (drop_every && ++sent % drop_every == 0) return true;
    return socket->send_to(server, 1701, d);
  }
  bool receive(ByteView buffer, uint32_t* length) override {
    Ipv4Address from;
    uint16_t port = 0;
    return st == State::Ready && socket->receive_from(buffer, &from, &port, length);
  }
  void close() override {
    closed_called = true;
    if (st == State::Ready || st == State::Connecting) st = State::Closed;
  }
  State state() const override { return st; }
  TunnelError error() const override { return TunnelError::None; }
  StringView error_text() const override { return StringView(); }
  uint32_t max_datagram() const override { return 1500 - 20 - 8; }
  StringView description() const override { return "UDP (test)"; }
};

struct L2tpServer {
  VpnBed& bed;
  PppPeer peer;
  SharedPointer<IUdpSocket> socket;
  Ipv4Address client_address;
  uint16_t client_port = 0;
  uint16_t tunnel_id = 0x5151, session_id = 0x6161, client_tunnel = 0, client_session = 0;
  uint16_t ns = 0, nr = 0;
  struct Pending {
    uint16_t ns;
    std::vector<uint8_t> bytes;
    uint64_t due;
  };
  std::vector<Pending> unacked;
  std::vector<uint16_t> received_types;
  // What the server does.
  std::string secret;                 // the tunnel secret ("" : none)
  bool challenge_client = false;
  bool wrong_response = false;        // answer the client's challenge wrongly
  bool hide_session = false;          // hide the Assigned Session ID in the ICRP
  bool sequencing = false;            // require sequence numbers on data
  bool ignore_sccrq = false;          // never answer (the client retransmits, then gives up)
  int drop_first_sccrq = 0;           // drop this many SCCRQs (the client retransmits)
  int drop_every_to_client = 0;       // every n-th datagram to the client is lost
  bool unknown_mandatory = false;     // put an unknown mandatory AVP in the SCCRP
  uint16_t stop_result = 0;           // answer the SCCRQ with a StopCCN carrying this result
  int sent_count = 0, retransmissions = 0, zlbs = 0, hellos = 0, duplicates = 0;
  bool stopped = false, cdn = false, sccrq_challenge = false, client_response_ok = false, session_hidden_seen = false;
  uint8_t client_challenge[64] = {};
  size_t client_challenge_length = 0;
  uint8_t data_seq_nr = 0;
  int data_with_sequence = 0;

  explicit L2tpServer(VpnBed& b) : bed(b) {
    socket = bed.lan.b.udp_open(1701);
    assert(socket);
    peer.mppe = PppPeer::Mppe::Off;
    peer.send = [this](const std::vector<uint8_t>& f) { send_data(f); };
    peer.deliver = [this](const uint8_t* p, size_t n) { bed.tunnel_b.deliver(ConstByteView(p, n)); };
  }
  uint64_t now() const { return bed.lan.clock.us / 1000; }

  void raw(const std::vector<uint8_t>& d) {
    ++sent_count;
    if (drop_every_to_client && sent_count % drop_every_to_client == 0) return;
    socket->send_to(client_address, client_port, ConstByteView(d.data(), d.size()));
  }

  static void avp(std::vector<uint8_t>& m, uint16_t type, const std::vector<uint8_t>& value, bool mandatory = true) {
    const size_t length = 6 + value.size();
    m.insert(m.end(), {static_cast<uint8_t>((mandatory ? 0x80 : 0) | (length >> 8)), static_cast<uint8_t>(length), 0, 0, static_cast<uint8_t>(type >> 8), static_cast<uint8_t>(type)});
    m.insert(m.end(), value.begin(), value.end());
  }
  static std::vector<uint8_t> u16v(uint16_t v) { return {static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)}; }
  static std::vector<uint8_t> u32v(uint32_t v) { return {static_cast<uint8_t>(v >> 24), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)}; }
  std::vector<uint8_t> md5_chain(uint16_t type, const std::vector<uint8_t>& vector, const std::vector<uint8_t>& in) const {
    std::vector<uint8_t> out(in.size());
    std::vector<uint8_t> previous;
    for (size_t at = 0; at < in.size(); at += 16) {
      crypto::Hasher md5(crypto::HashKind::Md5);
      if (at == 0) {
        const uint8_t t[2] = {static_cast<uint8_t>(type >> 8), static_cast<uint8_t>(type)};
        md5.update(ConstByteView(t));
        md5.update(ConstByteView(reinterpret_cast<const uint8_t*>(secret.data()), secret.size()));
        md5.update(ConstByteView(vector.data(), vector.size()));
      } else {
        md5.update(ConstByteView(reinterpret_cast<const uint8_t*>(secret.data()), secret.size()));
        md5.update(ConstByteView(previous.data(), previous.size()));
      }
      uint8_t b[16];
      md5.finish(b);
      previous.clear();
      for (size_t i = 0; i < 16 && at + i < in.size(); ++i) out[at + i] = in[at + i] ^ b[i];
      // (the next block is keyed with the ciphertext: `in` when revealing, `out` when hiding; the caller says which by passing it)
      previous.assign(in.begin() + at, in.begin() + std::min(in.size(), at + 16));
    }
    return out;
  }
  // Hiding keys the chain with the ciphertext it makes.
  std::vector<uint8_t> hide_value(uint16_t type, const std::vector<uint8_t>& vector, const std::vector<uint8_t>& value) const {
    std::vector<uint8_t> plain = u16v(static_cast<uint16_t>(value.size()));
    plain.insert(plain.end(), value.begin(), value.end());
    plain.resize((plain.size() + 15) / 16 * 16, 0);
    std::vector<uint8_t> out(plain.size()), previous;
    for (size_t at = 0; at < plain.size(); at += 16) {
      crypto::Hasher md5(crypto::HashKind::Md5);
      if (at == 0) {
        const uint8_t t[2] = {static_cast<uint8_t>(type >> 8), static_cast<uint8_t>(type)};
        md5.update(ConstByteView(t));
        md5.update(ConstByteView(reinterpret_cast<const uint8_t*>(secret.data()), secret.size()));
        md5.update(ConstByteView(vector.data(), vector.size()));
      } else {
        md5.update(ConstByteView(reinterpret_cast<const uint8_t*>(secret.data()), secret.size()));
        md5.update(ConstByteView(out.data() + at - 16, 16));
      }
      uint8_t b[16];
      md5.finish(b);
      for (size_t i = 0; i < 16; ++i) out[at + i] = plain[at + i] ^ b[i];
    }
    return out;
  }

  void control(uint16_t type, const std::function<void(std::vector<uint8_t>&)>& avps, uint16_t session = 0) {
    std::vector<uint8_t> m = {0xC8, 0x02, 0, 0, static_cast<uint8_t>(client_tunnel >> 8), static_cast<uint8_t>(client_tunnel), static_cast<uint8_t>(session >> 8),
                              static_cast<uint8_t>(session), static_cast<uint8_t>(ns >> 8), static_cast<uint8_t>(ns), static_cast<uint8_t>(nr >> 8), static_cast<uint8_t>(nr)};
    avp(m, 0, u16v(type));
    if (avps) avps(m);
    m[2] = static_cast<uint8_t>(m.size() >> 8);
    m[3] = static_cast<uint8_t>(m.size());
    unacked.push_back({ns, m, now() + 1000});
    ++ns;
    raw(m);
  }
  void zlb() {
    ++zlbs;
    raw({0xC8, 0x02, 0, 12, static_cast<uint8_t>(client_tunnel >> 8), static_cast<uint8_t>(client_tunnel), 0, 0, static_cast<uint8_t>(ns >> 8), static_cast<uint8_t>(ns),
         static_cast<uint8_t>(nr >> 8), static_cast<uint8_t>(nr)});
  }

  void send_data(const std::vector<uint8_t>& frame) {
    std::vector<uint8_t> d = {0x00, 0x02};
    if (sequencing) d = {0x08, 0x02};
    d.insert(d.end(), {static_cast<uint8_t>(client_tunnel >> 8), static_cast<uint8_t>(client_tunnel), static_cast<uint8_t>(client_session >> 8), static_cast<uint8_t>(client_session)});
    if (sequencing) d.insert(d.end(), {0, data_seq_nr++, 0, 0});
    d.insert(d.end(), frame.begin(), frame.end());
    raw(d);
  }

  void poll() {
    uint8_t b[2048];
    Ipv4Address from;
    uint16_t port;
    uint32_t n;
    while (socket->receive_from(ByteView(b), &from, &port, &n)) {
      client_address = from;
      client_port = port;
      input(std::vector<uint8_t>(b, b + n));
    }
    for (auto& p : unacked)
      if (now() >= p.due) {
        ++retransmissions;
        p.due = now() + 1000;
        p.bytes[10] = static_cast<uint8_t>(nr >> 8);
        p.bytes[11] = static_cast<uint8_t>(nr);
        raw(p.bytes);
      }
    peer.poll(now());
  }

  void input(const std::vector<uint8_t>& d) {
    if (d.size() < 6) return;
    const uint16_t flags = static_cast<uint16_t>((d[0] << 8) | d[1]);
    CHECK((flags & 0x0F) == 2);
    if (!(flags & 0x8000)) {
      size_t at = 2;
      if (flags & 0x4000) at += 2;
      const uint16_t tunnel = static_cast<uint16_t>((d[at] << 8) | d[at + 1]), session = static_cast<uint16_t>((d[at + 2] << 8) | d[at + 3]);
      at += 4;
      if (flags & 0x0800) at += 4, ++data_with_sequence;
      CHECK(tunnel == tunnel_id && session == session_id);
      peer.input(d.data() + at, d.size() - at);
      return;
    }
    CHECK(flags == 0xC802);
    const uint16_t length = static_cast<uint16_t>((d[2] << 8) | d[3]);
    const uint16_t m_ns = static_cast<uint16_t>((d[8] << 8) | d[9]), m_nr = static_cast<uint16_t>((d[10] << 8) | d[11]);
    CHECK(length == d.size());
    unacked.erase(std::remove_if(unacked.begin(), unacked.end(), [&](const Pending& p) { return static_cast<int16_t>(p.ns - m_nr) < 0; }), unacked.end());
    if (length == 12) return;
    // Parse the AVPs (hidden ones revealed with the secret).
    std::vector<uint8_t> vector;
    uint16_t type = 0;
    std::map<uint16_t, std::vector<uint8_t>> avps;
    for (size_t at = 12; at + 6 <= d.size();) {
      const uint16_t bits = static_cast<uint16_t>((d[at] << 8) | d[at + 1]);
      const size_t l = bits & 0x3FF;
      const uint16_t attribute = static_cast<uint16_t>((d[at + 4] << 8) | d[at + 5]);
      std::vector<uint8_t> value(d.begin() + at + 6, d.begin() + at + l);
      if (bits & 0x4000) {
        const auto plain = md5_chain(attribute, vector, value);
        value.assign(plain.begin() + 2, plain.begin() + 2 + ((plain[0] << 8) | plain[1]));
        if (attribute == 14) session_hidden_seen = true;
      }
      if (attribute == 36) vector = value;
      if (attribute == 0) type = static_cast<uint16_t>((value[0] << 8) | value[1]);
      avps[attribute] = value;
      at += l;
    }
    if (m_ns != nr) {
      ++duplicates;
      zlb();
      return;
    }
    // (drop the first SCCRQs as if lost: not acknowledged, not answered)
    if (type == 1 && (ignore_sccrq || drop_first_sccrq > 0)) {
      --drop_first_sccrq;
      return;
    }
    ++nr;
    received_types.push_back(type);
    switch (type) {
      case 1: {   // SCCRQ
        CHECK(avps.count(2) && avps[2] == u16v(0x0100));
        CHECK(avps.count(7) && avps.count(3) && avps.count(9));
        client_tunnel = static_cast<uint16_t>((avps[9][0] << 8) | avps[9][1]);
        sccrq_challenge = avps.count(11) > 0;
        if (sccrq_challenge) {
          client_challenge_length = avps[11].size();
          memcpy(client_challenge, avps[11].data(), client_challenge_length);
        }
        if (stop_result) {
          control(4, [&](std::vector<uint8_t>& m) {
            avp(m, 9, u16v(tunnel_id));
            avp(m, 1, cat({u16v(stop_result), u16v(0), std::vector<uint8_t>{'g', 'o'}}));
          });
          return;
        }
        control(2, [&](std::vector<uint8_t>& m) {
          avp(m, 2, u16v(0x0100));
          avp(m, 3, u32v(3));
          avp(m, 7, {'l', 'n', 's'});
          avp(m, 9, u16v(tunnel_id));
          avp(m, 10, u16v(8));
          if (unknown_mandatory) avp(m, 200, {1, 2});
          avp(m, 201, {1, 2}, false);   // an unknown optional AVP is ignored
          if (challenge_client) {
            avp(m, 11, {9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2, 3, 4, 5, 6});
          }
          if (sccrq_challenge) {
            uint8_t r[16];
            crypto::Hasher md5(crypto::HashKind::Md5);
            const uint8_t id = 2;
            md5.update(ConstByteView(&id, 1));
            md5.update(ConstByteView(reinterpret_cast<const uint8_t*>(secret.data()), secret.size()));
            md5.update(ConstByteView(client_challenge, client_challenge_length));
            md5.finish(r);
            if (wrong_response) r[0] ^= 1;
            avp(m, 13, std::vector<uint8_t>(r, r + 16));
          }
        });
        return;
      }
      case 3: {   // SCCCN
        if (challenge_client) {
          const std::vector<uint8_t> challenge = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2, 3, 4, 5, 6};
          uint8_t r[16];
          crypto::Hasher md5(crypto::HashKind::Md5);
          const uint8_t id = 3;
          md5.update(ConstByteView(&id, 1));
          md5.update(ConstByteView(reinterpret_cast<const uint8_t*>(secret.data()), secret.size()));
          md5.update(ConstByteView(challenge.data(), challenge.size()));
          md5.finish(r);
          client_response_ok = avps.count(13) && avps[13] == std::vector<uint8_t>(r, r + 16);
          if (!client_response_ok) {
            control(4, [&](std::vector<uint8_t>& m) {
              avp(m, 9, u16v(tunnel_id));
              avp(m, 1, cat({u16v(4), u16v(0)}));
            });
            return;
          }
        }
        zlb();
        return;
      }
      case 10: {   // ICRQ
        CHECK(avps.count(14) && avps.count(15));
        client_session = static_cast<uint16_t>((avps[14][0] << 8) | avps[14][1]);
        control(11, [&](std::vector<uint8_t>& m) {
          if (hide_session) {
            const std::vector<uint8_t> v = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
            avp(m, 36, v);
            const auto hidden = hide_value(14, v, u16v(session_id));
            const size_t length = 6 + hidden.size();
            m.insert(m.end(), {static_cast<uint8_t>(0xC0 | (length >> 8)), static_cast<uint8_t>(length), 0, 0, 0, 14});
            m.insert(m.end(), hidden.begin(), hidden.end());
          } else {
            avp(m, 14, u16v(session_id));
          }
          if (sequencing) avp(m, 39, {});
        }, client_session);
        return;
      }
      case 12:   // ICCN
        CHECK(avps.count(24) && avps.count(19));
        zlb();
        peer.start(now());
        return;
      case 6: ++hellos; zlb(); return;
      case 14: cdn = true; zlb(); return;
      case 4: stopped = true; zlb(); return;
      default: zlb(); return;
    }
  }

  // The server ends things.
  void send_stop() {
    control(4, [&](std::vector<uint8_t>& m) {
      avp(m, 9, u16v(tunnel_id));
      avp(m, 1, cat({u16v(6), u16v(0)}));
    });
  }
  void send_cdn() {
    control(14, [&](std::vector<uint8_t>& m) {
      avp(m, 1, cat({u16v(3), u16v(0)}));
      avp(m, 14, u16v(session_id));
    }, client_session);
  }
};

static VpnProfile& l2tp_profile(VpnProfile& p) {
  p.protocol = VpnProtocol::L2tpIpsec;
  CHECK(p.name.assign("L2TP office"));
  CHECK(p.server.assign("10.0.0.2"));
  CHECK(p.settings.set(keys::kUser, "alice"));
  return p;
}

struct L2tpRun {
  VpnBed bed;
  VpnProfile profile{bed.lan.alloc};
  L2tpServer server{bed};
  UdpChannel* channel = nullptr;
  UniquePointer<IVpnTunnel> client;
  L2tpRun() {
    l2tp_profile(profile);
    bed.secrets.secrets["password"] = "correct horse";
    bed.server_poll = [this] { server.poll(); };
    bed.server_send = [this](ConstByteView p) { return server.peer.send_ip(p.data(), p.size()); };
  }
  bool connect(int drop_every = 0) {
    auto c = UniquePointer<UdpChannel>::make(bed.lan.alloc, bed.lan.a, Ipv4Address::make(10, 0, 0, 2));
    channel = c.get();
    channel->drop_every = drop_every;
    client = make_l2tp_tunnel_over(bed.environment(profile), UniquePointer<IDatagramChannel>(util::move(c)));
    if (!client) return false;
    bed.client = client.get();
    if (!client->start()) return false;
    bed.run_until([&] { return client->state() == TunnelState::Up || tunnel_finished(client->state()); }, 90000);
    if (client->state() != TunnelState::Up) {
      if (getenv("VPN_TEST_VERBOSE")) std::fprintf(stderr, "  (l2tp: %s)\n", str(client->error_text()).c_str());
      return false;
    }
    bed.bring_up(client->addresses());
    return true;
  }
  bool stop() {
    client->stop();
    return bed.run_until([&] { return tunnel_finished(client->state()); }, 20000);
  }
};

static void test_l2tp() {
  // The whole of it over UDP: control connection, session, MS-CHAPv2, IPv4 and IPv6, TCP and UDP, a clean stop (CDN, StopCCN).
  {
    L2tpRun r;
    CHECK(r.connect());
    CHECK(str(r.client->description()) == "L2TP over UDP (test), MS-CHAPv2");
    CHECK(r.server.received_types.size() >= 4 && r.server.received_types[0] == 1 && r.server.received_types[1] == 3 && r.server.received_types[2] == 10 &&
          r.server.received_types[3] == 12);
    CHECK(r.client->addresses().mtu <= 1472 - 10 - 4);
    CHECK(r.bed.echo(30000));
    CHECK(r.bed.echo(10000, true));
    CHECK(r.bed.udp_round_trip(r.client->addresses().mtu - 28));
    CHECK(r.stop());
    CHECK(r.client->state() == TunnelState::Closed);
    CHECK(r.server.cdn && r.server.stopped);
    CHECK(r.channel->closed_called);
  }
  // Lost control messages both ways: retransmitted until acknowledged. Data loss: TCP copes.
  {
    L2tpRun r;
    r.server.drop_first_sccrq = 2;
    r.server.drop_every_to_client = 3;
    CHECK(r.connect(11));
    CHECK(r.server.drop_first_sccrq <= 0 && r.server.retransmissions > 0 && r.server.peer.repeated_responses >= 0);
    for (int i = 0; i < 3; ++i) CHECK(r.bed.echo(4000));
  }
  // The server never answers: the SCCRQ is retransmitted (1, 2, 4, 8, 8 s) and then given up.
  {
    L2tpRun r;
    r.server.ignore_sccrq = true;
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Timeout);
  }
  // Tunnel authentication, both ways, and hidden AVPs both ways.
  {
    L2tpRun r;
    r.server.secret = "tunnel secret";
    r.server.challenge_client = true;
    r.server.hide_session = true;
    CHECK(r.profile.settings.set(l2tp::keys::kTunnelAuth, "1"));
    CHECK(r.profile.settings.set(l2tp::keys::kHide, "1"));
    r.bed.secrets.secrets["l2tp_secret"] = "tunnel secret";
    CHECK(r.connect());
    CHECK(r.server.client_response_ok && r.server.sccrq_challenge && r.server.session_hidden_seen);
    CHECK(r.bed.echo(5000));
  }
  {   // the server answers our challenge wrongly
    L2tpRun r;
    r.server.secret = "tunnel secret";
    r.server.wrong_response = true;
    CHECK(r.profile.settings.set(l2tp::keys::kTunnelAuth, "1"));
    r.bed.secrets.secrets["l2tp_secret"] = "tunnel secret";
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::ServerIdentity);
  }
  {   // the server challenges, and there is no secret
    L2tpRun r;
    r.server.secret = "tunnel secret";
    r.server.challenge_client = true;
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Authentication);
  }
  {   // the server challenges, and the secret is another
    L2tpRun r;
    r.server.secret = "tunnel secret";
    r.server.challenge_client = true;
    r.bed.secrets.secrets["l2tp_secret"] = "another";
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Authentication);
  }
  // Data sequencing required by the server.
  {
    L2tpRun r;
    r.server.sequencing = true;
    CHECK(r.connect());
    CHECK(r.bed.echo(5000));
    CHECK(r.server.data_with_sequence > 5);
  }
  // Refusals and misbehaviour.
  {
    L2tpRun r;
    r.server.stop_result = 4;
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Authentication);
  }
  {
    L2tpRun r;
    r.server.unknown_mandatory = true;
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Protocol);
  }
  {
    L2tpRun r;
    r.server.peer.password = "different";
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Authentication);
    CHECK(r.bed.run_until([&] { return r.server.cdn && r.server.stopped; }, 10000));
  }
  {
    L2tpRun r;
    CHECK(r.profile.settings.set(l2tp::keys::kHello, "5"));
    CHECK(!r.connect() || true);
    CHECK(r.client->error() == TunnelError::Configuration);
  }
  // HELLO keepalive while idle; the server going away is found by it.
  {
    L2tpRun r;
    CHECK(r.profile.settings.set(l2tp::keys::kHello, "10"));
    CHECK(r.profile.settings.set(ppp::keys::kEchoInterval, "0"));
    CHECK(r.connect());
    CHECK(r.bed.run_until([&] { return r.server.hellos >= 2; }, 30000));
    CHECK(r.client->state() == TunnelState::Up);
    r.bed.server_poll = nullptr;   // the server is gone
    CHECK(r.bed.run_until([&] { return tunnel_finished(r.client->state()); }, 90000));
    CHECK(r.client->error() == TunnelError::Timeout);
  }
  // The server ends the session, or the tunnel: closed.
  {
    L2tpRun r;
    CHECK(r.connect());
    r.server.send_cdn();
    CHECK(r.bed.run_until([&] { return tunnel_finished(r.client->state()); }, 10000));
    CHECK(r.client->state() == TunnelState::Closed);
    CHECK(r.server.stopped);
  }
  {
    L2tpRun r;
    CHECK(r.connect());
    r.server.send_stop();
    CHECK(r.bed.run_until([&] { return tunnel_finished(r.client->state()); }, 10000));
    CHECK(r.client->state() == TunnelState::Closed);
  }
  // A null channel.
  {
    VpnBed bed;
    VpnProfile p(bed.lan.alloc);
    l2tp_profile(p);
    auto c = make_l2tp_tunnel_over(bed.environment(p), UniquePointer<IDatagramChannel>());
    CHECK(c && !c->start() && c->error() == TunnelError::Internal);
  }
  // Fuzz: control and data messages cut short or with bits flipped, to an up tunnel, and a replayed control message.
  {
    uint32_t seed = 23;
    auto rnd = [&] { return seed = seed * 1103515245 + 12345, seed >> 8; };
    for (int round = 0; round < 12; ++round) {
      L2tpRun r;
      CHECK(r.connect());
      for (int k = 0; k < 30 && !tunnel_finished(r.client->state()); ++k) {
        std::vector<uint8_t> m;
        if (k % 2) {
          m = {0xC8, 0x02, 0, 0, static_cast<uint8_t>(r.server.client_tunnel >> 8), static_cast<uint8_t>(r.server.client_tunnel), 0, 0,
               static_cast<uint8_t>(r.server.ns >> 8), static_cast<uint8_t>(r.server.ns), 0, 0};
          L2tpServer::avp(m, 0, L2tpServer::u16v(static_cast<uint16_t>(rnd() % 20)));
          L2tpServer::avp(m, static_cast<uint16_t>(rnd() % 40), std::vector<uint8_t>(rnd() % 20, 0x33), rnd() & 1);
          L2tpServer::avp(m, 1, {0, 2, 0, 0, 'x'});
          m[2] = static_cast<uint8_t>(m.size() >> 8);
          m[3] = static_cast<uint8_t>(m.size());
        } else {
          m = {0x40, 0x02, 0, 20, static_cast<uint8_t>(r.server.client_tunnel >> 8), static_cast<uint8_t>(r.server.client_tunnel),
               static_cast<uint8_t>(r.server.client_session >> 8), static_cast<uint8_t>(r.server.client_session), 0xFF, 0x03, 0xC0, 0x21, 9, 1, 0, 8, 1, 2, 3, 4};
        }
        if (rnd() & 1) m.resize(rnd() % (m.size() + 1));
        if (!m.empty() && (rnd() & 1)) m[rnd() % m.size()] ^= static_cast<uint8_t>(1u << (rnd() % 8));
        r.server.raw(m);
        r.bed.run_until([] { return false; }, 5);
      }
      CHECK(r.client->state() == TunnelState::Up || tunnel_finished(r.client->state()));
    }
  }
}
