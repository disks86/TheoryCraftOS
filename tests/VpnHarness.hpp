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

// A test bed for VPN protocols: the two machines of a Lan (NetworkHarness.hpp: a = 10.0.0.1 is the client, b = 10.0.0.2 the server) and,
// on each, a tunnel interface with a network stack on it:
//   inner_a - the client's end of the tunnel (by default 10.99.0.2/24, fd99::2/64): what the client computer's programs would use
//   inner_b - the network behind the VPN server (10.99.0.1/24, fd99::1/64): a TCP echo service on port 7 runs there (echo_server())
// The protocol's client tunnel (IVpnTunnel) runs over lan.a, delivering into tunnel_a; the test's server side runs over lan.b and delivers
// into tunnel_b. step() advances the fake clock by a millisecond and moves everything once: both machines, the client tunnel, the server,
// the packets each tunnel interface's stack sent. Single-threaded, deterministic.
//
//   VpnBed bed;
//   ...make the client tunnel with bed.environment(profile) and the test server on bed.lan.b ...
//   bed.client = client.get();
//   bed.server_poll = [&] { server.poll(); };
//   bed.server_send = [&](ConstByteView p) { return server.send_packet(p); };
//   assert(client->start());
//   assert(bed.run_until([&] { return client->state() == TunnelState::Up; }));
//   bed.bring_up(client->addresses());        // inner_a gets what the server gave; inner_b its own
//   assert(bed.echo(20000));                  // 20000 bytes over TCP through the tunnel and back
#pragma once
#include "NetworkHarness.hpp"
#include <map>
#include <string>
#include "Crypto/Random.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/Vpn/IVpnTunnel.hpp"
#include "Network/Vpn/TunnelInterface.hpp"

namespace vpntest {

using namespace network::vpn;

// Deterministic "random" bytes (xorshift): tests must not depend on the host's randomness. A different seed per side.
struct TestRandom final : crypto::IRandom {
  uint64_t state;
  explicit TestRandom(uint64_t seed = 0x9E3779B97F4A7C15ull) : state(seed ? seed : 1) {}
  bool fill(ByteView out) override {
    for (uint8_t& b : out) {
      state ^= state << 13;
      state ^= state >> 7;
      state ^= state << 17;
      b = static_cast<uint8_t>(state >> 24);
    }
    return true;
  }
};

// Secrets from a table, questions answered from a table, identities trusted unless told otherwise. Records what was asked.
struct TestSecrets final : ISecretSource {
  std::map<std::string, std::string> secrets, answers;
  bool trust_identities = true;
  std::vector<std::string> asked, identities;
  bool secret(StringView name, String* out) override {
    asked.push_back(std::string(name.data(), name.size()));
    auto it = secrets.find(asked.back());
    return it != secrets.end() && out->assign(StringView(it->second.c_str(), it->second.size()));
  }
  bool ask(StringView title, StringView prompt, bool, String* answer) override {
    const std::string key(prompt.data(), prompt.size());
    asked.push_back("ask:" + key);
    auto it = answers.find(key);
    if (it == answers.end()) it = answers.find(std::string(title.data(), title.size()));
    return it != answers.end() && answer->assign(StringView(it->second.c_str(), it->second.size()));
  }
  bool confirm_identity(StringView key, const uint8_t (&)[32], StringView) override {
    identities.push_back(std::string(key.data(), key.size()));
    return trust_identities;
  }
  // Single sign-on: what the "browser" does (NoBrowser by default), the value it gives, and what it was asked to open.
  WebSignInResult web_result = WebSignInResult::NoBrowser;
  std::string web_value;
  std::vector<std::string> web_asked;   // "login|final|token cookie|error cookie"
  WebSignInResult web_sign_in(StringView, StringView login, StringView final_url, StringView token, StringView error, String* value) override {
    web_asked.push_back(std::string(login.data(), login.size()) + "|" + std::string(final_url.data(), final_url.size()) + "|" +
                        std::string(token.data(), token.size()) + "|" + std::string(error.data(), error.size()));
    if (web_result == WebSignInResult::Done || web_result == WebSignInResult::Refused)
      (void)value->assign(StringView(web_value.c_str(), web_value.size()));
    return web_result;
  }
  // The final-page sign-in (web_sign_in_page): the same result, web_value is the page; asked as "page:login|final|marker".
  WebSignInResult web_sign_in_page(StringView, StringView login, StringView final_url, StringView marker, String* page) override {
    web_asked.push_back("page:" + std::string(login.data(), login.size()) + "|" + std::string(final_url.data(), final_url.size()) + "|" +
                        std::string(marker.data(), marker.size()));
    if (web_result == WebSignInResult::Done) (void)page->assign(StringView(web_value.c_str(), web_value.size()));
    return web_result;
  }
  // The final-response sign-in (web_sign_in_response): web_value is the page and web_headers its response's header lines; asked as
  // "response:login|final|marker|header marker".
  std::string web_headers;
  WebSignInResult web_sign_in_response(StringView, StringView login, StringView final_url, StringView marker, StringView header_marker, String* page,
                                       String* headers) override {
    web_asked.push_back("response:" + std::string(login.data(), login.size()) + "|" + std::string(final_url.data(), final_url.size()) + "|" +
                        std::string(marker.data(), marker.size()) + "|" + std::string(header_marker.data(), header_marker.size()));
    headers->clear();
    if (web_result == WebSignInResult::Done) {
      (void)page->assign(StringView(web_value.c_str(), web_value.size()));
      (void)headers->assign(StringView(web_headers.c_str(), web_headers.size()));
    }
    return web_result;
  }

  // A secret the user changed (an expired password): replaced in the table if it was there, as the vault does with a saved one.
  std::vector<std::string> updated;
  bool update_secret(StringView name, StringView value) override {
    const std::string key(name.data(), name.size());
    updated.push_back(key);
    auto it = secrets.find(key);
    if (it == secrets.end()) return false;
    it->second.assign(value.data(), value.size());
    return true;
  }
};

// Collects a tunnel's log lines (printed when VPN_TEST_VERBOSE is set) and, when `forward` is set, passes packets on to it.
struct LogSink final : ITunnelSink {
  ITunnelSink* forward = nullptr;
  std::vector<std::string> lines;
  void deliver(ConstByteView p) override {
    if (forward) forward->deliver(p);
  }
  void log(StringView line) override {
    lines.push_back(std::string(line.data(), line.size()));
    if (getenv("VPN_TEST_VERBOSE")) fprintf(stderr, "  [vpn] %s\n", lines.back().c_str());
  }
};

// The tunnel's sink: packets to tunnel_a, log lines to the log.
struct ClientSink final : ITunnelSink {
  TunnelInterface* tunnel = nullptr;
  LogSink* logs = nullptr;
  void deliver(ConstByteView p) override { tunnel->deliver(p); }
  void log(StringView line) override { logs->log(line); }
};

inline uint64_t fake_wall_clock(void* context) { return 1765000000ull + static_cast<FakeClock*>(context)->us / 1000000; }

struct VpnBed {
  Lan lan;
  TunnelInterface tunnel_a{lan.alloc}, tunnel_b{lan.alloc};
  NetworkStack inner_a{tunnel_a, lan.clock, lan.alloc}, inner_b{tunnel_b, lan.clock, lan.alloc};
  TestRandom client_random{1}, server_random{2};
  TestSecrets secrets;
  LogSink logs;
  ClientSink sink;
  IVpnTunnel* client = nullptr;
  IEndpointInfo* endpoint = nullptr;                 // what a host scan is told about the client computer (null: nothing)
  std::function<void()> server_poll;                 // the server's work for a step
  std::function<bool(ConstByteView)> server_send;    // the server sends an inner packet to the client
  std::function<void()> each_step;                   // anything else a test wants done every step
  uint64_t steps = 0;
  bool stepping = false;
  SharedPointer<ITcpSocket> echo_listener;
  std::vector<SharedPointer<ITcpSocket>> echo_connections;

  VpnBed() {
    lan.configure_static();
    assert(tunnel_a.initialize() && tunnel_b.initialize());
    inner_a.set_manual_ipv6(true);
    inner_b.set_manual_ipv6(true);
    assert(inner_a.initialize() && inner_b.initialize());
    sink.tunnel = &tunnel_a;
    sink.logs = &logs;
  }

  // An environment for a client tunnel of `profile` reaching the server at 10.0.0.2 (or `server`) over lan.a.
  TunnelEnvironment environment(const VpnProfile& profile, IpAddress server = IpAddress(Ipv4Address::make(10, 0, 0, 2))) {
    TunnelEnvironment env;
    env.allocator = &lan.alloc;
    env.transport = &lan.a;
    env.server_address = server;
    env.server_name = profile.host();
    env.port = profile.effective_port();
    env.profile = &profile;
    env.sink = &sink;
    env.secrets = &secrets;
    env.random = &client_random;
    env.trust = nullptr;
    env.wall_clock = &fake_wall_clock;
    env.wall_clock_context = &lan.clock;
    env.endpoint = endpoint;
    return env;
  }

  // Moves everything once and advances the clock by a millisecond.
  void step() {
    if (stepping) return;
    stepping = true;
    ++steps;
    lan.step();
    tunnel_a.set_time(lan.clock.us / 1000);
    tunnel_b.set_time(lan.clock.us / 1000);
    if (client) client->poll();
    if (server_poll) server_poll();
    uint8_t packet[hardware::kEthernetMaxFrame];
    uint32_t length = 0;
    while (tunnel_a.take_outbound(ByteView(packet), &length))
      if (client) client->send_packet(ConstByteView(packet, length));
    while (tunnel_b.take_outbound(ByteView(packet), &length))
      if (server_send) server_send(ConstByteView(packet, length));
    inner_a.poll();
    inner_b.poll();
    if (each_step) each_step();
    serve_echo();
    stepping = false;
  }
  bool run_until(const std::function<bool()>& done, int max_ms = 60000) {
    for (int i = 0; i < max_ms; ++i) {
      if (done()) return true;
      step();
    }
    return done();
  }

  // The client's end gets what its tunnel was given (`a`); the far network 10.99.0.1 / fd99::1 (or `b`), both up.
  void bring_up(const TunnelAddresses& a, const TunnelAddresses* b = nullptr) {
    TunnelAddresses far;
    if (b) {
      far = *b;
    } else {
      far.ipv4 = Ipv4Address::make(10, 99, 0, 1);
      far.ipv4_prefix = 24;
      far.ipv6 = Ipv6Address::make(0xFD99, 0, 0, 0, 0, 0, 0, 1);
      far.ipv6_prefix = 64;
      far.mtu = a.mtu;
    }
    tunnel_a.set_up(a);
    tunnel_b.set_up(far);
    configure(inner_a, a);
    configure(inner_b, far);
  }
  static void configure(NetworkStack& stack, const TunnelAddresses& t) {
    IpConfiguration c;
    c.address = t.ipv4;
    c.netmask = network::vpn::netmask_from_length(t.ipv4_prefix);
    // (a made-up gateway outside the point-to-point subnet: the tunnel interface answers ARP for anything)
    c.gateway = t.ipv4_peer.is_unspecified() ? Ipv4Address::make(10, 255, 255, 254) : t.ipv4_peer;
    for (uint32_t i = 0; i < t.dns_count; ++i)
      if (!t.dns[i].v6) {
        c.dns = t.dns[i].ipv4;
        break;
      }
    stack.configure(c);
    stack.configure6(t.ipv6, t.ipv6_prefix, TunnelInterface::kPeerLinkLocal, kIpv6Any);
    // (the tunnel's other addresses beside the primary ones, as VpnManager puts them on the adapter)
    stack.clear_secondary_addresses();
    for (uint32_t i = 0; i < t.extra_address_count && i < TunnelAddresses::kMaxExtraAddresses; ++i) {
      const bool added = stack.add_address(t.extra_addresses[i]);
      assert(added);
      (void)added;
    }
  }

  // The echo service on inner_b port 7 (started by echo()).
  void serve_echo() {
    if (!echo_listener) return;
    for (SharedPointer<ITcpSocket> c; (c = echo_listener->accept());) echo_connections.push_back(c);
    for (auto& c : echo_connections) {
      uint8_t buffer[4096];
      const uint32_t n = c->receive(ByteView(buffer));
      for (uint32_t w = 0; w < n;) {
        const uint32_t k = c->send(ConstByteView(buffer + w, n - w));
        if (!k) break;   // (the echo can lose bytes only when its send buffer is full: tests send less than fits)
        w += k;
      }
      if (c->peer_closed() && c->state() == TcpState::CloseWait) c->close();
    }
  }

  // Sends `total` bytes from inner_a to inner_b's echo service over TCP (IPv6 when `v6`) and checks they all come back. False on a mismatch,
  // a failed connection or a time-out.
  bool echo(uint32_t total, bool v6 = false, int max_ms = 120000) {
    if (!echo_listener) {
      echo_listener = inner_b.tcp_open();
      if (!echo_listener || !echo_listener->listen(7)) return false;
    }
    SharedPointer<ITcpSocket> conn = inner_a.tcp_open();
    const IpAddress target = v6 ? IpAddress(inner_b.configuration6().global) : IpAddress(inner_b.configuration().address);
    if (!conn || !conn->connect_ip(target, 7)) return false;
    std::vector<uint8_t> sent(total), got;
    for (uint32_t i = 0; i < total; ++i) sent[i] = static_cast<uint8_t>(i * 7 + (i >> 9));
    uint32_t offset = 0;
    const bool done = run_until([&] {
      if (conn->failed()) return true;
      if (conn->is_connected() && offset < total) offset += conn->send(ConstByteView(sent.data() + offset, total - offset));
      uint8_t buffer[4096];
      for (uint32_t n; (n = conn->receive(ByteView(buffer))) > 0;) got.insert(got.end(), buffer, buffer + n);
      return got.size() >= total;
    }, max_ms);
    conn->close();
    return done && !conn->failed() && got == sent;
  }

  // A UDP datagram of `size` bytes from inner_a to inner_b and back (an echo on port 9 run here). For packets near the MTU.
  bool udp_round_trip(uint32_t size, int max_ms = 10000) {
    SharedPointer<IUdpSocket> server = inner_b.udp_open(9), client_socket = inner_a.udp_open(0);
    if (!server || !client_socket) return false;
    std::vector<uint8_t> payload(size);
    for (uint32_t i = 0; i < size; ++i) payload[i] = static_cast<uint8_t>(i ^ 0x5A);
    if (!client_socket->send_to(inner_b.configuration().address, 9, ConstByteView(payload.data(), payload.size()))) return false;
    std::vector<uint8_t> got;
    const bool done = run_until([&] {
      uint8_t buffer[2048];
      Ipv4Address from;
      uint16_t port = 0;
      uint32_t n = 0;
      if (server->receive_from(ByteView(buffer), &from, &port, &n)) server->send_to(from, port, ConstByteView(buffer, n));
      if (client_socket->receive_from(ByteView(buffer), &from, &port, &n)) got.assign(buffer, buffer + n);
      return !got.empty();
    }, max_ms);
    server->close();
    client_socket->close();
    return done && got == payload;
  }
};

inline String text(allocators::IAllocator& a, const char* s) {
  String out(a);
  (void)out.assign(StringView(s));
  return out;
}

}  // namespace vpntest
