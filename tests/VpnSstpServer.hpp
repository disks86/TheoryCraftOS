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

// The SSTP test server (included by VpnPppTest.cpp): HTTPS on lan.b port 443 (VpnTlsServer.hpp), the SSTP_DUPLEX_POST request, the SSTP
// control messages ([MS-SSTP] 2.2) and PPP (PppPeer) in data packets. It checks the client's crypto binding (3.2.5.2) the way a server
// does: nonce, certificate hash and compound MAC from the server's HLAK (MasterReceiveKey | MasterSendKey).

struct SstpServer {
  VpnBed& bed;
  TestPki& pki;
  TestRandom random{77};
  PppPeer peer;
  SharedPointer<ITcpSocket> listener;
  UniquePointer<TlsServer> tls;
  bool http_done = false, connected = false, binding_ok = false, aborted = false, disconnected = false, closed = false;
  std::string request, correlation;
  std::vector<uint8_t> stream;
  uint8_t nonce[32] = {};
  // What the server does.
  uint8_t hash_bitmask = 3;             // SHA-1 and SHA-256
  bool send_binding_request = true;
  bool nak_connect = false;
  int http_status = 200;
  bool silent = false;                  // stops answering once PPP is up
  bool check_binding = true;
  int echo_requests = 0;
  uint8_t binding_hash_seen = 0;
  std::string abort_reason;

  SstpServer(VpnBed& b, TestPki& p) : bed(b), pki(p) {
    listener = bed.lan.b.tcp_open();
    assert(listener->listen(443));
    peer.mppe = PppPeer::Mppe::Off;
    peer.send = [this](const std::vector<uint8_t>& f) { data(f); };
    peer.deliver = [this](const uint8_t* p2, size_t n) { bed.tunnel_b.deliver(ConstByteView(p2, n)); };
  }

  void raw(const std::vector<uint8_t>& packet) {
    if (tls && !silent) tls->send(packet.data(), packet.size());
  }
  void data(const std::vector<uint8_t>& frame) {
    std::vector<uint8_t> p = {0x10, 0x00, static_cast<uint8_t>((frame.size() + 4) >> 8), static_cast<uint8_t>(frame.size() + 4)};
    p.insert(p.end(), frame.begin(), frame.end());
    raw(p);
  }
  void control(uint16_t type, const std::vector<std::vector<uint8_t>>& attributes) {
    std::vector<uint8_t> body;
    for (auto& a : attributes) {
      body.insert(body.end(), {0, a[0], static_cast<uint8_t>((a.size() + 3) >> 8), static_cast<uint8_t>(a.size() + 3)});
      body.insert(body.end(), a.begin() + 1, a.end());
    }
    const size_t length = 8 + body.size();
    std::vector<uint8_t> p = {0x10, 0x01, static_cast<uint8_t>(length >> 8), static_cast<uint8_t>(length), static_cast<uint8_t>(type >> 8), static_cast<uint8_t>(type),
                              0, static_cast<uint8_t>(attributes.size())};
    p.insert(p.end(), body.begin(), body.end());
    raw(p);
  }
  // An attribute: its id, then its value.
  static std::vector<uint8_t> status_info(uint8_t attribute, uint32_t status) {
    return {2, 0, 0, 0, attribute, static_cast<uint8_t>(status >> 24), static_cast<uint8_t>(status >> 16), static_cast<uint8_t>(status >> 8), static_cast<uint8_t>(status)};
  }
  void abort_call(uint32_t status, const std::string& why) {
    abort_reason = why;
    aborted = true;
    control(5, {status_info(3, status)});
  }

  void poll() {
    {
      // (a new connection replaces the last: a client that refused the certificate on the first comes back)
      SharedPointer<ITcpSocket> c = listener->accept();
      if (c) {
        http_done = false;
        stream.clear();
        tls = UniquePointer<TlsServer>::make(bed.lan.alloc);
        tls->tcp = c;
        tls->pki = &pki;
        tls->random = &random;
      }
    }
    if (tls) {
      tls->poll();
      if (!tls->app_in.empty()) {
        stream.insert(stream.end(), tls->app_in.begin(), tls->app_in.end());
        tls->app_in.clear();
      }
      if (!http_done) http();
      if (http_done) packets();
      if (tls->state == TlsServer::State::Closed) closed = true;
    }
    if (!silent) peer.poll(bed.lan.clock.us / 1000);
  }

  void http() {
    const std::string s(stream.begin(), stream.end());
    const size_t end = s.find("\r\n\r\n");
    if (end == std::string::npos) return;
    request = s.substr(0, end + 4);
    stream.erase(stream.begin(), stream.begin() + end + 4);
    CHECK(request.rfind("SSTP_DUPLEX_POST /sra_{BA195980-CD49-458b-9E23-C84EE0ADCD75}/ HTTP/1.1\r\n", 0) == 0);
    CHECK(request.find("\r\nContent-Length: 18446744073709551615\r\n") != std::string::npos);
    CHECK(request.find("\r\nHost: vpn.example.test\r\n") != std::string::npos);
    const size_t c = request.find("SSTPCORRELATIONID: {");
    CHECK(c != std::string::npos);
    if (c != std::string::npos) correlation = request.substr(c + 20, 36);
    std::string response = http_status == 200 ? "HTTP/1.1 200\r\nContent-Length: 18446744073709551615\r\nServer: Microsoft-HTTPAPI/2.0\r\n\r\n"
                                              : "HTTP/1.1 " + std::to_string(http_status) + " Nope\r\nContent-Length: 0\r\n\r\n";
    tls->send(reinterpret_cast<const uint8_t*>(response.data()), response.size());
    http_done = true;
  }

  void packets() {
    while (stream.size() >= 4) {
      CHECK(stream[0] == 0x10);
      const size_t length = ((stream[2] & 0x0F) << 8) | stream[3];
      if (length < 4 || stream.size() < length) {
        CHECK(length >= 4);
        if (length < 4) stream.clear();
        return;
      }
      std::vector<uint8_t> p(stream.begin(), stream.begin() + length);
      stream.erase(stream.begin(), stream.begin() + length);
      if (silent) continue;
      if (p[1] & 1) control_in(p);
      else peer.input(p.data() + 4, p.size() - 4);
    }
  }

  void control_in(const std::vector<uint8_t>& p) {
    const uint16_t type = static_cast<uint16_t>((p[4] << 8) | p[5]);
    switch (type) {
      case 1: {   // Call Connect Request
        CHECK(p.size() == 14 && p[7] == 1 && p[9] == 1 && p[11] == 6 && p[13] == 1);
        if (nak_connect) {
          control(3, {status_info(1, 4)});
          return;
        }
        (void)random.fill(ByteView(nonce));
        std::vector<std::vector<uint8_t>> attributes;
        if (send_binding_request) {
          std::vector<uint8_t> a = {4, 0, 0, 0, hash_bitmask};
          a.insert(a.end(), nonce, nonce + 32);
          attributes.push_back(a);
        }
        control(2, attributes);
        peer.start(bed.lan.clock.us / 1000);
        return;
      }
      case 4: check_connected(p); return;
      case 8: ++echo_requests; control(9, {}); return;
      case 6: control(7, {}); disconnected = true; return;
      case 5: aborted = true; return;
      default: return;
    }
  }

  void check_connected(const std::vector<uint8_t>& p) {
    connected = true;
    if (p.size() != 112 || p[7] != 1 || p[9] != 3 || p[11] != 104) return abort_call(7, "malformed Call Connected");
    const uint8_t hash = p[15];
    binding_hash_seen = hash;
    if (!(hash & hash_bitmask) || (hash != 1 && hash != 2)) return abort_call(4, "hash not offered");
    if (memcmp(&p[16], nonce, 32) != 0) return abort_call(4, "wrong nonce");
    const crypto::HashKind kind = hash == 2 ? crypto::HashKind::Sha256 : crypto::HashKind::Sha1;
    const size_t mac_length = hash == 2 ? 32 : 20;
    uint8_t cert_hash[32] = {};
    crypto::hash(kind, ConstByteView(pki.server_der.data(), pki.server_der.size()), cert_hash);
    if (memcmp(&p[48], cert_hash, 32) != 0) return abort_call(4, "wrong certificate hash");
    // The server's HLAK: MasterReceiveKey | MasterSendKey (zeros when the sign-in made no keys).
    uint8_t hlak[32] = {};
    if (peer.eap_msk.size() >= 32) {
      memcpy(hlak, peer.eap_msk.data(), 32);   // (3.2.5.2.2: EAP-TLS's Server MasterReceiveKey, PEAP's MSK: the MSK's first 32 bytes)
    } else if (peer.have_master) {
      MsChapServerMath::start_key(peer.ms_master, false, true, hlak, 16);
      MsChapServerMath::start_key(peer.ms_master, true, true, hlak + 16, 16);
    }
    std::vector<uint8_t> seed = {'S', 'S', 'T', 'P', ' ', 'i', 'n', 'n', 'e', 'r', ' ', 'm', 'e', 't', 'h', 'o', 'd', ' ', 'd', 'e', 'r', 'i', 'v', 'e', 'd', ' ', 'C', 'M', 'K'};
    seed.insert(seed.end(), {static_cast<uint8_t>(mac_length), 0, 1});
    uint8_t cmk[32];
    crypto::hmac(kind, ConstByteView(hlak, 32), ConstByteView(seed.data(), seed.size()), cmk);
    std::vector<uint8_t> zeroed = p;
    std::fill(zeroed.begin() + 80, zeroed.end(), 0);
    uint8_t mac[32] = {};
    crypto::hmac(kind, ConstByteView(cmk, mac_length), ConstByteView(zeroed.data(), zeroed.size()), mac);
    if (memcmp(&p[80], mac, mac_length) != 0) {
      if (check_binding) return abort_call(4, "wrong compound MAC");
    }
    for (size_t i = 80 + mac_length; i < 112; ++i) CHECK(p[i] == 0);
    binding_ok = true;
  }
};

static VpnProfile& sstp_profile(VpnProfile& p) {
  p.protocol = VpnProtocol::Sstp;
  CHECK(p.name.assign("SSTP office"));
  CHECK(p.server.assign("vpn.example.test"));
  CHECK(p.settings.set(keys::kUser, "alice"));
  return p;
}

struct SstpRun {
  VpnBed bed;
  TestPki pki;
  VpnProfile profile{bed.lan.alloc};
  UniquePointer<SstpServer> server;
  UniquePointer<IVpnTunnel> client;
  crypto::TrustStore roots{bed.lan.alloc};
  bool use_roots = false;
  explicit SstpRun(const char* ca_name = "Test VPN CA") {
    TestRandom r(31);
    pki.make("vpn.example.test", r, ca_name);
    server = UniquePointer<SstpServer>::make(bed.lan.alloc, bed, pki);
    sstp_profile(profile);
    bed.secrets.secrets["password"] = "correct horse";
    bed.server_poll = [this] { server->poll(); };
    bed.server_send = [this](ConstByteView p) { return server->peer.send_ip(p.data(), p.size()); };
  }
  void with_ca() { CHECK(profile.settings.set(keys::kCaCertificate, StringView(pki.ca_pem.c_str(), pki.ca_pem.size()))); }
  bool connect() {
    TunnelEnvironment env = bed.environment(profile);
    if (use_roots) env.trust = &roots;
    client = make_sstp_tunnel(env);
    if (!client) return false;
    bed.client = client.get();
    if (!client->start()) return false;
    bed.run_until([&] { return client->state() == TunnelState::Up || tunnel_finished(client->state()); }, 90000);
    if (client->state() != TunnelState::Up) {
      if (getenv("VPN_TEST_VERBOSE")) std::fprintf(stderr, "  (sstp: %s; server: %s %s)\n", str(client->error_text()).c_str(), server->abort_reason.c_str(),
                                                   server->tls ? server->tls->failure.c_str() : "");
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

static void test_sstp() {
  // With the profile's CA: MS-CHAPv2, the crypto binding with SHA-256, IPv4 and IPv6, TCP and UDP, a clean stop.
  {
    SstpRun r;
    r.with_ca();
    CHECK(r.connect());
    CHECK(r.server->binding_ok && r.server->binding_hash_seen == 2);
    CHECK(r.bed.secrets.identities.empty());   // (no question: the CA vouched)
    CHECK(str(r.client->description()).find("SSTP, TLS 1.3 TLS_AES_128_GCM_SHA256, MS-CHAPv2") == 0);
    CHECK(r.server->correlation.size() == 36);
    CHECK(r.client->addresses().mtu <= 1500 - 20 - 20 - 29 - 4 - 4);
    CHECK(r.bed.echo(20000));
    CHECK(r.bed.echo(10000, true));
    CHECK(r.bed.udp_round_trip(r.client->addresses().mtu - 28));
    CHECK(r.stop());
    CHECK(r.client->state() == TunnelState::Closed);
    CHECK(r.server->disconnected);
    CHECK(r.server->peer.terminated);
  }
  // SHA-1 only; EAP-MSCHAPv2; PAP (no keys: the binding is keyed with zeros).
  {
    SstpRun r;
    r.with_ca();
    r.server->hash_bitmask = 1;
    CHECK(r.connect());
    CHECK(r.server->binding_ok && r.server->binding_hash_seen == 1);
    CHECK(r.bed.echo(5000));
  }
  {
    SstpRun r;
    r.with_ca();
    r.server->peer.auth = PppPeer::Auth::EapMsChapV2;
    CHECK(r.connect());
    CHECK(r.server->binding_ok);
    CHECK(r.bed.echo(5000));
  }
  {
    SstpRun r;
    r.with_ca();
    r.server->peer.auth = PppPeer::Auth::Pap;
    CHECK(r.profile.settings.set(ppp::keys::kAuth, "pap"));
    CHECK(r.connect());
    CHECK(r.server->binding_ok);
  }
  // No CA in the profile, no system roots: the user is asked about the fingerprint (TOFU), and says yes; then no.
  {
    SstpRun r;
    CHECK(r.connect());
    CHECK(r.bed.secrets.identities.size() == 1 && r.bed.secrets.identities[0] == "sstp:vpn.example.test:443");
  }
  {
    SstpRun r;
    r.bed.secrets.trust_identities = false;
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::ServerIdentity);
  }
  // System roots that do not include the server's CA: refused by them, then asked about. With them including it: no question.
  {
    SstpRun r;
    r.use_roots = true;
    TestPki other;
    TestRandom rr(5);
    other.make("other.example", rr, "Other CA");
    CHECK(r.roots.add(ConstByteView(other.ca_der.data(), other.ca_der.size())));
    CHECK(r.connect());
    CHECK(r.bed.secrets.identities.size() == 1);
  }
  {
    SstpRun r;
    r.use_roots = true;
    CHECK(r.roots.add(ConstByteView(r.pki.ca_der.data(), r.pki.ca_der.size())));
    CHECK(r.connect());
    CHECK(r.bed.secrets.identities.empty());
  }
  // The profile's CA is another one: refused, and no question (the profile says whom to trust).
  {
    SstpRun r;
    TestPki other;
    TestRandom rr(9);
    other.make("vpn.example.test", rr, "Other CA");
    CHECK(r.profile.settings.set(keys::kCaCertificate, StringView(other.ca_pem.c_str(), other.ca_pem.size())));
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::ServerIdentity);
    CHECK(r.bed.secrets.identities.empty());
  }
  {
    SstpRun r;
    CHECK(r.profile.settings.set(keys::kCaCertificate, "-----BEGIN CERTIFICATE-----\nnot base64\n-----END CERTIFICATE-----\n"));
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Configuration);
  }
  // A server that does not ask for the crypto binding (a downgrade): refused. One that refuses the client's binding: ServerIdentity.
  {
    SstpRun r;
    r.with_ca();
    r.server->send_binding_request = false;
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Protocol);
    CHECK(str(r.client->error_text()).find("crypto binding") != std::string::npos);
  }
  {
    SstpRun r;
    r.with_ca();
    r.server->peer.password = "server thinks otherwise";   // (the sign-in fails before any binding)
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Authentication);
  }
  {
    SstpRun r;
    r.with_ca();
    // A man in the middle relaying the sign-in to the real server would show its own certificate, so the binding's certificate hash
    // would not be the one the real server has: here the server compares against a certificate other than the one it showed.
    bool swapped = false;
    r.bed.each_step = [&] {
      // Once the TLS handshake is over, the server compares the binding against another certificate.
      if (!swapped && r.server->tls && r.server->tls->state == TlsServer::State::Open) {
        r.pki.server_der.back() ^= 0x01;
        swapped = true;
      }
    };
    CHECK(!r.connect());
    CHECK(r.server->abort_reason == "wrong certificate hash");
    CHECK(r.client->error() == TunnelError::ServerIdentity);
  }
  {
    SstpRun r;
    r.with_ca();
    r.server->nak_connect = true;
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Unsupported);
  }
  {
    SstpRun r;
    r.with_ca();
    r.server->http_status = 404;
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Unsupported);
  }
  {
    SstpRun r;
    r.with_ca();
    r.server->hash_bitmask = 0x0C;   // nothing known
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::Unsupported);
  }
  // A TLS record changed on the way, or one sent twice: the connection fails rather than taking it.
  for (int replay = 0; replay < 2; ++replay) {
    SstpRun r;
    r.with_ca();
    CHECK(r.connect());
    if (replay) r.server->tls->replay_next = true;
    else r.server->tls->tamper_next = true;
    r.server->control(8, {});
    CHECK(r.bed.run_until([&] { return tunnel_finished(r.client->state()); }, 5000));
    CHECK(r.client->state() == TunnelState::Failed);
  }
  // The server goes silent: PPP's echo finds out.
  {
    SstpRun r;
    r.with_ca();
    CHECK(r.profile.settings.set(ppp::keys::kEchoInterval, "2"));
    CHECK(r.connect());
    r.server->silent = true;
    CHECK(r.bed.run_until([&] { return tunnel_finished(r.client->state()); }, 30000));
    CHECK(r.client->error() == TunnelError::Timeout);
  }
  // The server's Echo Request is answered; the server disconnects: closed.
  {
    SstpRun r;
    r.with_ca();
    CHECK(r.connect());
    r.server->control(6, {});
    CHECK(r.bed.run_until([&] { return tunnel_finished(r.client->state()); }, 5000));
    CHECK(r.client->state() == TunnelState::Closed);
  }
  // Nothing listens.
  {
    VpnBed bed;
    VpnProfile p(bed.lan.alloc);
    sstp_profile(p);
    auto c = make_sstp_tunnel(bed.environment(p));
    bed.client = c.get();
    CHECK(c->start());
    CHECK(bed.run_until([&] { return tunnel_finished(c->state()); }, 60000));
    CHECK(c->error() == TunnelError::Unreachable);
  }
  // Fuzz: SSTP packets cut short or with bits flipped, from an up server; the client fails or carries on, never misreads memory.
  {
    uint32_t seed = 17;
    auto rnd = [&] { return seed = seed * 1103515245 + 12345, seed >> 8; };
    const std::vector<std::vector<uint8_t>> samples = {
        {0x10, 0x01, 0x00, 0x08, 0x00, 0x08, 0x00, 0x00},
        {0x10, 0x01, 0x00, 0x14, 0x00, 0x05, 0x00, 0x01, 0x00, 0x02, 0x00, 0x0C, 0, 0, 0, 3, 0, 0, 0, 4},
        {0x10, 0x01, 0x00, 0x30, 0x00, 0x02, 0x00, 0x01, 0x00, 0x04, 0x00, 0x28, 0, 0, 0, 3},
        {0x10, 0x00, 0x00, 0x0A, 0xFF, 0x03, 0xC0, 0x21, 0x09, 0x01},
    };
    for (int round = 0; round < 24; ++round) {
      SstpRun r;
      r.with_ca();
      CHECK(r.connect());
      for (int k = 0; k < 6 && !tunnel_finished(r.client->state()); ++k) {
        auto s = samples[rnd() % samples.size()];
        if (s.size() == 16) s.resize(48, 0x5A);
        s[rnd() % s.size()] ^= static_cast<uint8_t>(1u << (rnd() % 8));
        r.server->raw(s);
        r.bed.run_until([] { return false; }, 20);
      }
      CHECK(r.client->state() == TunnelState::Up || r.client->state() == TunnelState::Failed || r.client->state() == TunnelState::Closed);
    }
  }
}
