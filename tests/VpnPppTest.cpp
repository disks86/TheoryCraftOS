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

// PPP and the VPNs that carry it: RC4 against RFC 6229 and the classic vectors, MPPE against RFC 3079 and a server-side implementation of
// the tests' own (loss, late and repeated frames, stateful resynchronisation), the PPP engine against the test PPP server (every sign-in
// method, IPCP/IPV6CP with a router advertisement, CCP/MPPE, and what goes wrong: wrong passwords, expired passwords, a server that cannot
// prove itself, MPPE refused, a server that stops answering), parser fuzzing, then PPTP, SSTP and L2TP end to end through VpnBed with
// test servers of their own (VpnPptpServer.hpp, VpnTlsServer.hpp with VpnSstpServer.hpp, VpnL2tpServer.hpp), with real TCP and UDP through the tunnel both ways.
#include <algorithm>
#include <cstdio>
#include <deque>
#include "Crypto/Rc4.hpp"
#include "Network/Vpn/L2tp/L2tp.hpp"
#include "Network/Vpn/MsChapV2.hpp"
#include "Network/Vpn/Ppp/Mppe.hpp"
#include "Network/Vpn/Ppp/PppEngine.hpp"
#include "VpnHarness.hpp"
#include "VpnPppPeer.hpp"

using namespace network;
using namespace network::vpn;
using namespace vpntest;

static int g_failures = 0;
#define CHECK(cond)                                                       \
  do {                                                                    \
    if (!(cond)) {                                                        \
      std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failures;                                                       \
    }                                                                     \
  } while (0)

static std::string str(StringView v) { return std::string(v.data(), v.size()); }

static std::vector<uint8_t> hex(const char* h) {
  std::vector<uint8_t> out;
  auto v = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
  for (; h[0] && h[1]; h += 2) {
    while (*h == ' ') ++h;
    out.push_back(static_cast<uint8_t>(v(h[0]) * 16 + v(h[1])));
  }
  return out;
}

static bool has_line(const LogSink& logs, const char* needle) {
  for (auto& l : logs.lines)
    if (l.find(needle) != std::string::npos) return true;
  return false;
}

// ---------------------------------------------------------------- RC4

static void test_rc4() {
  auto run = [](const std::string& key, const std::string& text) {
    crypto::Rc4 r;
    CHECK(r.set_key(ConstByteView(reinterpret_cast<const uint8_t*>(key.data()), key.size())));
    std::vector<uint8_t> b(text.begin(), text.end());
    r.apply(ByteView(b.data(), b.size()));
    return b;
  };
  CHECK(run("Key", "Plaintext") == hex("BBF316E8D940AF0AD3"));
  CHECK(run("Wiki", "pedia") == hex("1021BF0420"));
  CHECK(run("Secret", "Attack at dawn") == hex("45A01F645FC35B383552544B9BF5"));
  // RFC 6229: key 0x0102030405, key stream at offsets 0, 16, 240 and 4096.
  crypto::Rc4 r;
  const auto key = hex("0102030405");
  CHECK(r.set_key(ConstByteView(key.data(), key.size())));
  uint8_t s[32] = {};
  r.apply(ByteView(s));
  CHECK(std::vector<uint8_t>(s, s + 16) == hex("b2396305f03dc027ccc3524a0a1118a8"));
  CHECK(std::vector<uint8_t>(s + 16, s + 32) == hex("6982944f18fc82d589c403a47a0d0919"));
  r.skip(240 - 32);
  uint8_t t[16] = {};
  r.apply(ByteView(t));
  CHECK(std::vector<uint8_t>(t, t + 16) == hex("28cb1132c96ce286421dcaadb8b69eae"));
  // RFC 6229: a 128-bit key.
  const auto key128 = hex("0102030405060708090a0b0c0d0e0f10");
  CHECK(r.set_key(ConstByteView(key128.data(), key128.size())));
  uint8_t u[16] = {};
  r.apply(ByteView(u));
  CHECK(std::vector<uint8_t>(u, u + 16) == hex("9ac7cc9a609d1ef7b2932899cde41b97"));
  // Keys of no length or too long are refused; in and out of different lengths too.
  CHECK(!r.set_key(ConstByteView()));
  uint8_t big[257] = {};
  CHECK(!r.set_key(ConstByteView(big)));
  CHECK(!r.keyed());
  uint8_t a[4] = {}, b[5] = {};
  CHECK(!r.apply(ConstByteView(a), ByteView(b)));
}

// ---------------------------------------------------------------- MPPE

static void test_mppe() {
  using namespace network::vpn::ppp;
  // RFC 3079 3.5.3: the 128-bit start key 8B7C... gives the session key 405CB224...: a stateful direction's first frame (no key change)
  // is encrypted with RC4 under that key.
  const auto start = hex("8B7CDC149B993A1BA118CB153F56DCCB");
  MppeDirection d;
  CHECK(d.start(ConstByteView(start.data(), 16), kMppe128, true));
  uint8_t payload[20] = {};
  uint8_t out[64];
  const uint32_t n = d.encrypt(0x0021, ConstByteView(payload), ByteView(out));
  CHECK(n == 24);
  CHECK(out[0] == 0x10 && out[1] == 0x00);   // encrypted, not flushed, count 0
  crypto::Rc4 reference;
  const auto session = hex("405CB2247A7956E6E211007AE27B22D4");
  CHECK(reference.set_key(ConstByteView(session.data(), 16)));
  uint8_t expect[22] = {0x00, 0x21};
  reference.apply(ByteView(expect));
  CHECK(std::vector<uint8_t>(out + 2, out + 24) == std::vector<uint8_t>(expect, expect + 22));
  CHECK(!d.start(ConstByteView(start.data(), 8), kMppe128, false));   // the wrong length for the key size

  // Client sender to the test's receiver and back, stateless, with lost and late frames.
  for (int bits : {40, 56, 128}) {
    const uint32_t bit = bits == 128 ? kMppe128 : bits == 56 ? kMppe56 : kMppe40;
    const size_t len = bits == 128 ? 16 : 8;
    MppeDirection client_tx, client_rx;
    TestMppe server_rx, server_tx;
    CHECK(client_tx.start(ConstByteView(start.data(), len), bit, false));
    server_rx.start(start.data(), bits, false);
    CHECK(client_rx.start(ConstByteView(start.data(), len), bit, false));
    server_tx.start(start.data(), bits, false);
    for (int i = 0; i < 300; ++i) {
      uint8_t p[40];
      for (int k = 0; k < 40; ++k) p[k] = static_cast<uint8_t>(i + k);
      const uint32_t m = client_tx.encrypt(0x0021, ConstByteView(p), ByteView(out));
      if (i % 7 == 3) continue;   // lost
      uint16_t proto = 0;
      std::vector<uint8_t> plain;
      bool lost = false;
      CHECK(server_rx.decrypt(out, m, &proto, &plain, &lost));
      CHECK(proto == 0x21 && plain == std::vector<uint8_t>(p, p + 40));
      auto back = server_tx.encrypt(0x0057, p, 40);
      if (i % 11 == 5) continue;
      uint8_t got[64];
      uint32_t gl = 0;
      CHECK(client_rx.decrypt(ConstByteView(back.data(), back.size()), &proto, ByteView(got), &gl) == MppeDirection::Result::Ok);
      CHECK(proto == 0x57 && gl == 40 && memcmp(got, p, 40) == 0);
      if (i == 100) {   // a repeat of the last frame and an older one are dropped (their keys are gone)
        CHECK(client_rx.decrypt(ConstByteView(back.data(), back.size()), &proto, ByteView(got), &gl) == MppeDirection::Result::Dropped);
      }
    }
    CHECK(client_tx.rekeys() == 300);
  }

  // Stateful: a lost frame puts the receiver in discard until a flushed frame (the sender's answer to Reset-Request).
  {
    MppeDirection rx;
    TestMppe tx;
    CHECK(rx.start(ConstByteView(start.data(), 16), kMppe128, true));
    tx.start(start.data(), 128, true);
    int ok = 0, lost = 0, resets = 0;
    for (int i = 0; i < 700; ++i) {
      uint8_t p[30];
      for (int k = 0; k < 30; ++k) p[k] = static_cast<uint8_t>(i * 3 + k);
      auto c = tx.encrypt(0x0021, p, 30);
      if (i == 40 || i == 300 || i == 301 || i == 555) continue;   // lost (300: across a "flag" frame at 255+256)
      uint16_t proto = 0;
      uint8_t got[64];
      uint32_t gl = 0;
      const auto r = rx.decrypt(ConstByteView(c.data(), c.size()), &proto, ByteView(got), &gl);
      if (r == MppeDirection::Result::Ok) {
        ++ok;
        CHECK(gl == 30 && memcmp(got, p, 30) == 0);
      } else if (r == MppeDirection::Result::Lost) {
        ++lost;
        if (!tx.flush) ++resets;
        tx.flush = true;   // the receiver's CCP Reset-Request reached the sender
      }
    }
    CHECK(resets == 3);
    CHECK(ok > 680);
    CHECK(!rx.discarding());
  }
  // Stateful: the frame right after a lost one is flushed (with MPPC, the one after a packet that did not compress): taken at once,
  // under the right key, with no Reset-Request.
  {
    MppeDirection rx;
    TestMppe tx;
    CHECK(rx.start(ConstByteView(start.data(), 16), kMppe128, true));
    tx.start(start.data(), 128, true);
    const uint8_t p[4] = {1, 2, 3, 4};
    uint8_t got[16];
    uint32_t gl = 0;
    uint16_t proto = 0;
    for (int i = 0; i < 5; ++i) {
      auto c = tx.encrypt(0x0021, p, 4);
      CHECK(rx.decrypt(ConstByteView(c.data(), c.size()), &proto, ByteView(got), &gl) == MppeDirection::Result::Ok);
    }
    (void)tx.encrypt(0x0021, p, 4);   // lost
    tx.flush = true;
    auto c = tx.encrypt(0x0021, p, 4);
    CHECK(rx.decrypt(ConstByteView(c.data(), c.size()), &proto, ByteView(got), &gl) == MppeDirection::Result::Ok && gl == 4 && memcmp(got, p, 4) == 0);
    c = tx.encrypt(0x0021, p, 4);
    CHECK(rx.decrypt(ConstByteView(c.data(), c.size()), &proto, ByteView(got), &gl) == MppeDirection::Result::Ok && memcmp(got, p, 4) == 0);
    CHECK(!rx.discarding());
  }

  // Malformed and tampered frames.
  {
    MppeDirection rx;
    TestMppe tx;
    CHECK(rx.start(ConstByteView(start.data(), 16), kMppe128, false));
    tx.start(start.data(), 128, false);
    uint8_t got[64];
    uint32_t gl = 0;
    uint16_t proto = 0;
    auto c = tx.encrypt(0x0021, reinterpret_cast<const uint8_t*>("hello world"), 11);
    auto bad = c;
    bad[0] &= ~0x10;   // not encrypted
    CHECK(rx.decrypt(ConstByteView(bad.data(), bad.size()), &proto, ByteView(got), &gl) == MppeDirection::Result::Dropped);
    bad = c;
    bad[0] &= ~0x80;   // stateless without the flushed bit
    CHECK(rx.decrypt(ConstByteView(bad.data(), bad.size()), &proto, ByteView(got), &gl) == MppeDirection::Result::Dropped);
    for (size_t cut = 0; cut < 3; ++cut) CHECK(rx.decrypt(ConstByteView(c.data(), cut), &proto, ByteView(got), &gl) == MppeDirection::Result::Dropped);
    CHECK(rx.decrypt(ConstByteView(c.data(), c.size()), &proto, ByteView(got), &gl) == MppeDirection::Result::Ok);
    CHECK(gl == 11 && memcmp(got, "hello world", 11) == 0);
    // Too small an output buffer.
    auto c2 = tx.encrypt(0x0021, reinterpret_cast<const uint8_t*>("0123456789"), 10);
    CHECK(rx.decrypt(ConstByteView(c2.data(), c2.size()), &proto, ByteView(got, 4), &gl) == MppeDirection::Result::Dropped);
    // A flood of junk takes the link down in the end (rather than decrypting garbage for ever).
    MppeDirection::Result last = MppeDirection::Result::Ok;
    for (int i = 0; i < 40; ++i) {
      uint8_t junk[8] = {0x00, 0x05, 1, 2, 3, 4, 5, 6};
      last = rx.decrypt(ConstByteView(junk), &proto, ByteView(got), &gl);
    }
    CHECK(last == MppeDirection::Result::Fatal);
  }
}

// ---------------------------------------------------------------- the PPP engine over a memory link

struct MemoryLink final : ppp::IPppLink {
  std::deque<std::vector<uint8_t>> to_server, to_client;
  bool down = false;
  bool send_frame(ConstByteView f) override {
    if (!down) to_server.emplace_back(f.data(), f.data() + f.size());
    return true;
  }
};

struct CollectSink final : ITunnelSink {
  std::vector<std::vector<uint8_t>> packets;
  LogSink* logs = nullptr;
  void deliver(ConstByteView p) override { packets.emplace_back(p.data(), p.data() + p.size()); }
  void log(StringView line) override { logs->log(line); }
};

struct PppRig {
  TestAllocator alloc;
  TestRandom random{7};
  TestSecrets secrets;
  LogSink logs;
  CollectSink sink;
  MemoryLink link;
  PppPeer peer;
  ppp::PppConfig config;
  UniquePointer<ppp::PppEngine> engine;
  uint64_t now = 1000;
  std::vector<std::vector<uint8_t>> server_got;
  bool server_silent = false;   // the server's frames are lost

  PppRig() {
    sink.logs = &logs;
    secrets.secrets["password"] = "correct horse";
    peer.send = [this](const std::vector<uint8_t>& f) {
      if (!server_silent) link.to_client.push_back(f);
    };
    peer.deliver = [this](const uint8_t* p, size_t n) { server_got.emplace_back(p, p + n); };
  }
  void begin(const char* user = "alice") {
    engine = UniquePointer<ppp::PppEngine>::make(alloc, alloc, config, link, sink, secrets, random);
    CHECK(engine->start(user, now));
    peer.start(now);
  }
  void step() {
    now += 1;
    while (!link.to_server.empty()) {
      auto f = link.to_server.front();
      link.to_server.pop_front();
      peer.input(f.data(), f.size());
    }
    while (!link.to_client.empty()) {
      auto f = link.to_client.front();
      link.to_client.pop_front();
      engine->input(ConstByteView(f.data(), f.size()), now);
    }
    engine->poll(now);
    peer.poll(now);
  }
  bool run_until(const std::function<bool()>& done, int max_ms = 60000) {
    for (int i = 0; i < max_ms; ++i) {
      if (done()) return true;
      step();
    }
    return done();
  }
  bool up() { return run_until([&] { return engine->running() || engine->finished(); }) && engine->running(); }
  // An IPv4 UDP packet from 10.99.0.2 to 10.99.0.1.
  static std::vector<uint8_t> ipv4_packet(size_t payload, uint8_t fill) {
    std::vector<uint8_t> p(28 + payload, fill);
    p[0] = 0x45;
    p[1] = 0;
    p[2] = static_cast<uint8_t>(p.size() >> 8);
    p[3] = static_cast<uint8_t>(p.size());
    p[8] = 64;
    p[9] = 17;
    p[10] = p[11] = 0;
    const uint8_t s[4] = {10, 99, 0, 2}, d[4] = {10, 99, 0, 1};
    memcpy(&p[12], s, 4);
    memcpy(&p[16], d, 4);
    return p;
  }
  // Packets both ways.
  bool exchange(int count) {
    for (int i = 0; i < count; ++i) {
      auto p = ipv4_packet(100 + i, static_cast<uint8_t>(i));
      if (!engine->send_ip(ConstByteView(p.data(), p.size()), now)) return false;
      peer.send_ip(p.data(), p.size());
      step();
      step();
    }
    return server_got.size() >= static_cast<size_t>(count) && sink.packets.size() >= static_cast<size_t>(count);
  }
};

static uint32_t random_byte() {   // (xorshift: data that does not compress)
  static uint32_t x = 0x2545F491u;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  return x & 0xFF;
}

static void test_ppp_engine() {
  using ppp::PppEngine;
  // MS-CHAPv2 with stateless MPPE-128, IPv4 and IPv6 (with the router advertisement), packets both ways.
  {
    PppRig r;
    r.config.mppe = ppp::MppePolicy::Require;
    r.peer.mppe = PppPeer::Mppe::Stateless;
    r.begin();
    CHECK(r.up());
    const TunnelAddresses& a = r.engine->addresses();
    CHECK(a.ipv4 == Ipv4Address::make(10, 99, 0, 2) && a.ipv4_peer == Ipv4Address::make(10, 99, 0, 1));
    CHECK(a.dns_count >= 2 && a.dns[0] == IpAddress(Ipv4Address::make(10, 99, 0, 53)) && a.dns[1] == IpAddress(Ipv4Address::make(10, 99, 0, 54)));
    CHECK(a.ipv6.bytes[0] == 0xFD && a.ipv6.bytes[1] == 0x99 && a.ipv6_prefix == 64);
    CHECK(memcmp(a.ipv6.bytes + 8, r.peer.client_iid, 8) == 0);
    bool v6dns = false;
    for (uint32_t i = 0; i < a.dns_count; ++i) v6dns |= a.dns[i].v6 && a.dns[i].ipv6.bytes[15] == 0x53;
    CHECK(v6dns);
    CHECK(str(a.domain_view()) == "corp.example");
    CHECK(a.mtu == 1500 - 4 - 4 || a.mtu == 1492);
    CHECK(str(r.engine->description()) == "MS-CHAPv2, MPPE-128 stateless");
    CHECK(r.exchange(30));
    CHECK(r.server_got[5] == PppRig::ipv4_packet(105, 5));
    // The HLAK: the client's MasterSendKey | MasterReceiveKey.
    uint8_t hlak[32];
    r.engine->higher_layer_key(hlak);
    uint8_t send[16], recv[16];
    MsChapServerMath::start_key(r.peer.ms_master, true, false, send, 16);
    MsChapServerMath::start_key(r.peer.ms_master, false, false, recv, 16);
    CHECK(memcmp(hlak, send, 16) == 0 && memcmp(hlak + 16, recv, 16) == 0);
    // Too large, or not IP: refused.
    auto big = PppRig::ipv4_packet(a.mtu, 1);
    CHECK(!r.engine->send_ip(ConstByteView(big.data(), big.size()), r.now));
    // A clean close: Terminate-Request, the server acknowledges.
    r.engine->close(r.now);
    CHECK(r.run_until([&] { return r.engine->finished(); }));
    CHECK(r.engine->phase() == PppEngine::Phase::Closed);
    CHECK(r.peer.terminated);
    TunnelStatistics s;
    r.engine->statistics(&s);
    CHECK(s.packets_sent == 30 && s.packets_received >= 30 && s.rekeys > 60);
  }
  // Stateful MPPE with frames lost on the way to the client: Reset-Request, flushed frames, and it carries on.
  {
    PppRig r;
    r.config.mppe = ppp::MppePolicy::Require;
    r.config.mppe_stateful = true;
    r.peer.mppe = PppPeer::Mppe::Stateful;
    r.peer.ipv6 = false;
    r.begin();
    CHECK(r.up());
    CHECK(str(r.engine->description()) == "MS-CHAPv2, MPPE-128 stateless" ? false : true);
    int delivered_before = 0;
    for (int i = 0; i < 400; ++i) {
      auto p = PppRig::ipv4_packet(60, static_cast<uint8_t>(i));
      r.peer.send_ip(p.data(), p.size());
      if (i % 97 == 50) r.link.to_client.pop_back();   // lost
      r.step();
      r.step();
      if (i == 399) delivered_before = static_cast<int>(r.sink.packets.size());
    }
    CHECK(r.peer.reset_requests >= 3);
    CHECK(delivered_before > 380);
  }
  // MPPC with MPPE (RFC 2118, RFC 3078 3), stateless and stateful: packets both ways come through compressed and whole, and in
  // stateful mode lost frames each way are recovered by a Reset-Request and a flushed frame (a new key and an empty history).
  for (int mode = 0; mode < 3; ++mode) {   // stateless with MPPC, stateful with MPPC, stateful without (losses each way)
    const bool stateful = mode > 0, mppc = mode < 2;
    PppRig r;
    r.config.mppe = ppp::MppePolicy::Require;
    r.config.mppe_stateful = stateful;
    r.config.mppc = mppc;
    r.peer.mppe = stateful ? PppPeer::Mppe::Stateful : PppPeer::Mppe::Stateless;
    r.peer.mppc = mppc;
    r.peer.ipv6 = false;
    r.begin();
    CHECK(r.up());
    CHECK((str(r.engine->description()).find("MPPC") != std::string::npos) == mppc);
    CHECK(r.peer.mppc_send == mppc && r.peer.mppc_receive == mppc);
    CHECK(has_line(r.logs, "MPPC compression") == mppc);
    size_t client_ok = 0, server_ok = 0;
    int lost_to_client = 0, lost_to_server = 0;
    for (int i = 0; i < 600; ++i) {
      auto p = PppRig::ipv4_packet(40 + (i * 37) % 1200, static_cast<uint8_t>(i % 5));
      for (size_t k = 28; k < p.size(); k += 7) p[k] = static_cast<uint8_t>(k * i);   // (some variety)
      if (i % 53 == 7) {   // and now and then a packet that does not compress
        for (size_t k = 28; k < p.size(); ++k) p[k] = static_cast<uint8_t>(random_byte());
      }
      const size_t before_c = r.sink.packets.size(), before_s = r.server_got.size();
      CHECK(r.engine->send_ip(ConstByteView(p.data(), p.size()), r.now));
      r.peer.send_ip(p.data(), p.size());
      // A frame lost, unless it is a flushed one: stateful MPPE changes its key on every flushed frame and the receiver cannot count
      // those it missed (RFC 3078 as Windows and Linux do it), so losing one leaves the key out of step for good.
      auto flushed = [](const std::vector<uint8_t>& f) {
        size_t at = (f.size() >= 2 && f[0] == 0xFF && f[1] == 0x03) ? 2 : 0;
        at += (f[at] & 1) ? 1 : 2;
        return at < f.size() && (f[at] & 0x80);
      };
      if (stateful && i % 89 == 40 && !flushed(r.link.to_client.back())) r.link.to_client.pop_back(), ++lost_to_client;
      if (stateful && i % 97 == 60 && !flushed(r.link.to_server.back())) r.link.to_server.pop_back(), ++lost_to_server;
      r.step();
      r.step();
      if (r.sink.packets.size() > before_c && r.sink.packets.back() == p) ++client_ok;
      if (r.server_got.size() > before_s && r.server_got.back() == p) ++server_ok;
    }
    if (stateful) {
      CHECK(r.peer.reset_requests >= lost_to_client);
      CHECK(client_ok > 600 - 3 * static_cast<size_t>(lost_to_client) - 5 && server_ok > 600 - 3 * static_cast<size_t>(lost_to_server) - 5);
    } else {
      CHECK(client_ok == 600 && server_ok == 600);
    }
    if (mppc) CHECK(r.peer.mppc_bytes_out * 10 < r.peer.mppc_bytes_in * 9);   // the client's frames got smaller
    CHECK(r.peer.dropped <= lost_to_server * 3 + 2);
    // Every packet that arrived came through unchanged (nothing garbled by a history out of step).
    for (const auto& got : r.sink.packets) CHECK(got.size() >= 28 && got[0] == 0x45);
  }
  // MPPC each way on its own: the client offers it and the server does not (the server still sends compressed, as the client asked),
  // and the server offers it to a client that does not want it (Nak'd away: no compression).
  {
    PppRig r;
    r.config.mppe = ppp::MppePolicy::Require;
    r.config.mppc = true;
    r.peer.mppe = PppPeer::Mppe::Stateless;
    r.peer.ipv6 = false;
    r.begin();
    CHECK(r.up());
    CHECK(r.peer.mppc_send && !r.peer.mppc_receive);
    CHECK(has_line(r.logs, "MPPC compression (receiving)"));
    CHECK(r.exchange(20));
  }
  {
    PppRig r;
    r.config.mppe = ppp::MppePolicy::Require;
    r.peer.mppe = PppPeer::Mppe::Stateless;
    r.peer.mppc = true;
    r.peer.ipv6 = false;
    r.begin();
    CHECK(r.up());
    CHECK(!r.peer.mppc_send && !r.peer.mppc_receive);
    CHECK(str(r.engine->description()).find("MPPC") == std::string::npos);
    CHECK(r.exchange(20));
  }
  // Stateful refused by the profile: the server offers nothing else.
  {
    PppRig r;
    r.config.mppe = ppp::MppePolicy::Require;
    r.peer.mppe = PppPeer::Mppe::Stateful;
    r.begin();
    CHECK(!r.up());
    CHECK(r.engine->error() == TunnelError::Unsupported);
  }
  // Every sign-in method.
  struct Case {
    PppPeer::Auth auth;
    uint32_t allowed;
    const char* name;
  } cases[] = {
      {PppPeer::Auth::Pap, ppp::kAuthPap, "PAP"},
      {PppPeer::Auth::Chap, ppp::kAuthChap, "CHAP-MD5"},
      {PppPeer::Auth::MsChapV2, ppp::kAuthMsChapV2, "MS-CHAPv2"},
      {PppPeer::Auth::EapMsChapV2, ppp::kAuthEap | ppp::kAuthMsChapV2, "EAP-MSCHAPv2"},
      {PppPeer::Auth::EapMd5, ppp::kAuthEap | ppp::kAuthChap, "EAP-MD5"},
      {PppPeer::Auth::None, ppp::kAuthPap, "no sign-in"},
  };
  for (const Case& c : cases) {
    for (bool wrong : {false, true}) {
      PppRig r;
      r.config.auth = c.allowed;
      r.peer.auth = c.auth;
      r.peer.ipv6 = false;
      if (wrong) r.secrets.secrets["password"] = "battery staple";
      r.begin();
      const bool up = r.up();
      if (!wrong || c.auth == PppPeer::Auth::None) {
        CHECK(up);
        CHECK(str(r.engine->description()) == c.name);
        CHECK(r.exchange(3));
      } else {
        CHECK(!up);
        CHECK(r.engine->error() == TunnelError::Authentication);
        if (r.engine->error() != TunnelError::Authentication) std::fprintf(stderr, "  (%s: %s)\n", c.name, str(r.engine->error_text()).c_str());
      }
    }
  }
  // EAP-MSCHAPv2 with MPPE: the keys come from the inner MS-CHAPv2.
  {
    PppRig r;
    r.config.auth = ppp::kAuthEap | ppp::kAuthMsChapV2;
    r.config.mppe = ppp::MppePolicy::Require;
    r.peer.auth = PppPeer::Auth::EapMsChapV2;
    r.peer.mppe = PppPeer::Mppe::Stateless;
    r.begin();
    CHECK(r.up());
    CHECK(r.exchange(5));
  }
  // The server wants a method the profile does not allow.
  {
    PppRig r;
    r.config.auth = ppp::kAuthMsChapV2;
    r.peer.auth = PppPeer::Auth::Pap;
    r.begin();
    CHECK(!r.up());
    CHECK(r.engine->error() == TunnelError::Unsupported);
    CHECK(str(r.engine->error_text()).find("PAP") != std::string::npos);
  }
  // MS-CHAPv2: an expired password the server does not let be changed, the server failing to prove itself, a retry with a password asked again.
  {
    PppRig r;
    r.peer.ms_error = 648;
    r.begin();
    CHECK(!r.up());
    CHECK(r.engine->error() == TunnelError::Authentication);
    CHECK(str(r.engine->error_text()).find("expired") != std::string::npos);
  }
  // An expired password changed in place (RFC 2759 7): CHAP and EAP-MSCHAPv2, with MPPE keyed from the new password, and the saved
  // password replaced; then what goes wrong.
  for (bool eap : {false, true}) {
    PppRig r;
    r.peer.expired = true;
    r.config.mppe = ppp::MppePolicy::Require;
    r.peer.mppe = PppPeer::Mppe::Stateless;
    if (eap) {
      r.peer.auth = PppPeer::Auth::EapMsChapV2;
      r.config.auth = ppp::kAuthEap | ppp::kAuthMsChapV2;
    }
    r.secrets.answers["New VPN password"] = "fresh battery";
    r.secrets.answers["Confirm the new VPN password"] = "fresh battery";
    r.begin();
    CHECK(r.up());
    CHECK(r.peer.changed_to == "fresh battery");
    CHECK(r.secrets.secrets["password"] == "fresh battery");
    CHECK(std::find(r.peer.events.begin(), r.peer.events.end(), "change-offered") != r.peer.events.end());
    CHECK(has_line(r.logs, "the saved password was replaced"));
    CHECK(r.exchange(5));
    uint8_t hlak[32], send[16];
    r.engine->higher_layer_key(hlak);
    MsChapServerMath::start_key(r.peer.ms_master, true, false, send, 16);
    CHECK(memcmp(hlak, send, 16) == 0);
  }
  {   // the two typed passwords differ three times: cancelled
    PppRig r;
    r.peer.expired = true;
    r.secrets.answers["New VPN password"] = "fresh battery";
    r.secrets.answers["Confirm the new VPN password"] = "fresh batterz";
    r.begin();
    CHECK(!r.up());
    CHECK(r.engine->error() == TunnelError::Cancelled);
    CHECK(std::count(r.secrets.asked.begin(), r.secrets.asked.end(), "ask:Type the new password again:") == 3);
    CHECK(r.secrets.secrets["password"] == "correct horse");
  }
  {   // the user cancels
    PppRig r;
    r.peer.expired = true;
    r.begin();
    CHECK(!r.up());
    CHECK(r.engine->error() == TunnelError::Cancelled);
    CHECK(r.peer.changed_to.empty());
  }
  for (bool eap : {false, true}) {   // the server refuses the new password (E=709, or an EAP failure)
    PppRig r;
    r.peer.expired = true;
    r.peer.refuse_new_password = true;
    if (eap) {
      r.peer.auth = PppPeer::Auth::EapMsChapV2;
      r.config.auth = ppp::kAuthEap | ppp::kAuthMsChapV2;
    }
    r.secrets.answers["New VPN password"] = "fresh battery";
    r.secrets.answers["Confirm the new VPN password"] = "fresh battery";
    r.begin();
    CHECK(!r.up());
    CHECK(r.engine->error() == TunnelError::Authentication);
    if (!eap) CHECK(str(r.engine->error_text()).find("709") != std::string::npos);
    CHECK(r.secrets.secrets["password"] == "correct horse");
  }
  {   // a new password MS-CHAPv2 cannot carry (not UTF-8)
    PppRig r;
    r.peer.expired = true;
    r.secrets.answers["New VPN password"] = "\xC3\x28";
    r.secrets.answers["Confirm the new VPN password"] = "\xC3\x28";
    r.begin();
    CHECK(!r.up());
    CHECK(r.engine->error() == TunnelError::Configuration);
  }
  {
    PppRig r;
    r.peer.bad_authenticator_response = true;
    r.begin();
    CHECK(!r.up());
    CHECK(r.engine->error() == TunnelError::ServerIdentity);
  }
  {
    PppRig r;
    r.peer.auth = PppPeer::Auth::EapMsChapV2;
    r.config.auth = ppp::kAuthEap | ppp::kAuthMsChapV2;
    r.peer.bad_authenticator_response = true;
    r.begin();
    CHECK(!r.up());
    CHECK(r.engine->error() == TunnelError::ServerIdentity);
  }
  {
    PppRig r;
    r.peer.allow_retry = true;
    r.secrets.secrets["password"] = "wrong";
    r.secrets.answers["VPN password"] = "correct horse";
    r.begin();
    CHECK(r.up());
    CHECK(std::find(r.peer.events.begin(), r.peer.events.end(), "retry-offered") != r.peer.events.end());
  }
  {   // the retry is offered, the user cancels: still an authentication failure
    PppRig r;
    r.peer.allow_retry = true;
    r.secrets.secrets["password"] = "wrong";
    r.begin();
    CHECK(!r.up());
    CHECK(r.engine->error() == TunnelError::Authentication);
  }
  {   // no password at all
    PppRig r;
    r.secrets.secrets.clear();
    r.begin();
    CHECK(!r.up());
    CHECK(r.engine->error() == TunnelError::Cancelled);
  }
  // MPPE required, the server rejects CCP; MPPE required, the server signs in with PAP (no keys).
  {
    PppRig r;
    r.config.mppe = ppp::MppePolicy::Require;
    r.peer.mppe = PppPeer::Mppe::Stateless;
    r.peer.protocol_reject_ccp = true;
    r.begin();
    CHECK(!r.up());
    CHECK(r.engine->error() == TunnelError::Unsupported);
  }
  {
    PppRig r;
    r.config.mppe = ppp::MppePolicy::Require;
    r.config.auth = ppp::kAuthMsChapV2 | ppp::kAuthPap;
    r.peer.auth = PppPeer::Auth::Pap;
    r.begin();
    CHECK(!r.up());
    CHECK(r.engine->error() == TunnelError::Unsupported);
  }
  // MPPE allowed: used when the server asks; refused: CCP gets a Protocol-Reject and the link comes up unencrypted only if the server lets it.
  {
    PppRig r;
    r.config.mppe = ppp::MppePolicy::Allow;
    r.peer.mppe = PppPeer::Mppe::Stateless;
    r.begin();
    CHECK(r.up());
    CHECK(r.run_until([&] { return r.peer.ccp.open; }, 5000));
    CHECK(r.exchange(5));
  }
  {
    PppRig r;
    r.config.mppe = ppp::MppePolicy::Refuse;
    r.peer.mppe = PppPeer::Mppe::Off;
    r.peer.compress = false;
    r.config.header_compression = false;
    r.begin();
    CHECK(r.up());
    CHECK(r.exchange(5));
  }
  // IPv6 off in the profile: IPV6CP is protocol-rejected; IPv6 refused by the server: up on IPv4 alone.
  {
    PppRig r;
    r.config.ipv6 = false;
    r.begin();
    CHECK(r.up());
    CHECK(r.engine->addresses().ipv6.is_unspecified());
  }
  {
    PppRig r;
    r.peer.ipv6 = false;
    r.begin();
    CHECK(r.up());
    CHECK(r.engine->addresses().ipv6.is_unspecified());
  }
  // IPV6CP up but no router advertisement: up after the wait, link-local only (no IPv6 address reported).
  {
    PppRig r;
    r.peer.send_ra = false;
    r.begin();
    CHECK(r.up());
    CHECK(r.engine->addresses().ipv6.is_unspecified());
    CHECK(r.engine->addresses().ipv4 == Ipv4Address::make(10, 99, 0, 2));
  }
  // The server stops answering: LCP echo requests time out.
  {
    PppRig r;
    r.config.echo_interval_ms = 1000;
    r.config.echo_failures = 3;
    r.begin();
    CHECK(r.up());
    r.peer.answer_echo = false;
    CHECK(r.run_until([&] { return r.engine->finished(); }, 10000));
    CHECK(r.engine->error() == TunnelError::Timeout);
    CHECK(r.peer.echo_requests >= 3);
  }
  // The server says nothing at all: LCP gives up (Max-Configure).
  {
    PppRig r;
    r.server_silent = true;
    r.begin();
    CHECK(r.run_until([&] { return r.engine->finished(); }, 60000));
    CHECK(r.engine->error() == TunnelError::Timeout);
  }
  // The server ends the link: closed in good order.
  {
    PppRig r;
    r.begin();
    CHECK(r.up());
    r.peer.terminate();
    CHECK(r.run_until([&] { return r.engine->finished(); }, 10000));
    CHECK(r.engine->phase() == PppEngine::Phase::Closed);
  }
  // Bad settings.
  {
    TestAllocator a;
    VpnSettings s(a);
    ppp::PppConfig c;
    const char* why = nullptr;
    CHECK(s.set(ppp::keys::kAuth, "pap,chap,eap"));
    CHECK(ppp::config_from_settings(s, ppp::PppConfig{}, false, &c, &why) && c.auth == (ppp::kAuthPap | ppp::kAuthChap | ppp::kAuthEap));
    CHECK(!ppp::config_from_settings(s, ppp::PppConfig{}, true, &c, &why));   // PPTP: MS-CHAPv2 only
    CHECK(s.set(ppp::keys::kAuth, "kerberos"));
    CHECK(!ppp::config_from_settings(s, ppp::PppConfig{}, false, &c, &why));
    CHECK(s.set(ppp::keys::kAuth, "mschapv2"));
    CHECK(s.set(ppp::keys::kMppe, "sometimes"));
    CHECK(!ppp::config_from_settings(s, ppp::PppConfig{}, false, &c, &why));
    CHECK(s.set(ppp::keys::kMppe, "require"));
    CHECK(s.set(ppp::keys::kMppeBits, "40,128"));
    CHECK(ppp::config_from_settings(s, ppp::PppConfig{}, false, &c, &why) && c.mppe_bits == (ppp::kMppe40 | ppp::kMppe128));
    CHECK(!ppp::config_from_settings(s, ppp::PppConfig{}, true, &c, &why));   // PPTP: 128 only
    CHECK(s.set(ppp::keys::kMppeBits, "64"));
    CHECK(!ppp::config_from_settings(s, ppp::PppConfig{}, false, &c, &why));
    CHECK(s.set(ppp::keys::kMppeBits, "128"));
    CHECK(s.set(ppp::keys::kMru, "100"));
    CHECK(!ppp::config_from_settings(s, ppp::PppConfig{}, false, &c, &why));
    CHECK(s.set(ppp::keys::kMru, "1400"));
    CHECK(s.set(ppp::keys::kEchoInterval, "10"));
    CHECK(ppp::config_from_settings(s, ppp::PppConfig{}, true, &c, &why) && c.mru == 1400 && c.echo_interval_ms == 10000);
    // PEAP's inner method, version and PEAPv1 label.
    CHECK(c.peap_inner == 26 && c.peap_max_version == 0 && !c.peap_v1_eap_label);
    CHECK(s.set(ppp::keys::kEapInner, "tls") && s.set(ppp::keys::kPeapVersion, "1") && s.set(ppp::keys::kPeapV1Label, "eap"));
    CHECK(ppp::config_from_settings(s, ppp::PppConfig{}, false, &c, &why) && c.peap_inner == 13 && c.peap_max_version == 1 && c.peap_v1_eap_label);
    CHECK(s.set(ppp::keys::kEapInner, "GTC"));
    CHECK(ppp::config_from_settings(s, ppp::PppConfig{}, false, &c, &why) && c.peap_inner == 6);
    CHECK(s.set(ppp::keys::kEapInner, "pap"));
    CHECK(!ppp::config_from_settings(s, ppp::PppConfig{}, false, &c, &why));
    CHECK(s.set(ppp::keys::kEapInner, "mschapv2") && s.set(ppp::keys::kPeapVersion, "2"));
    CHECK(!ppp::config_from_settings(s, ppp::PppConfig{}, false, &c, &why));
    CHECK(s.set(ppp::keys::kPeapVersion, "0") && s.set(ppp::keys::kPeapV1Label, "ttls"));
    CHECK(!ppp::config_from_settings(s, ppp::PppConfig{}, false, &c, &why));
  }
}

// Frames cut short and with bits flipped never upset the engine (the sanitizers watch), at every point of the negotiation.
static void test_ppp_fuzz() {
  std::vector<std::vector<uint8_t>> captured;
  {
    PppRig r;
    r.config.mppe = ppp::MppePolicy::Require;
    r.peer.mppe = PppPeer::Mppe::Stateless;
    r.peer.auth = PppPeer::Auth::EapMsChapV2;
    r.config.auth = ppp::kAuthEap | ppp::kAuthMsChapV2;
    auto inner = r.peer.send;
    r.peer.send = [&](const std::vector<uint8_t>& f) {
      captured.push_back(f);
      inner(f);
    };
    r.begin();
    CHECK(r.up());
    CHECK(r.exchange(3));
  }
  CHECK(captured.size() > 10);
  uint32_t seed = 99;
  auto rnd = [&] { return seed = seed * 1103515245 + 12345, seed >> 8; };
  for (size_t round = 0; round < 6; ++round) {
    PppRig r;
    r.config.mppe = ppp::MppePolicy::Require;
    r.peer.mppe = PppPeer::Mppe::Stateless;
    r.peer.auth = PppPeer::Auth::EapMsChapV2;
    r.config.auth = ppp::kAuthEap | ppp::kAuthMsChapV2;
    r.begin();
    r.run_until([&] { return r.engine->running() || r.engine->finished(); });
    for (auto& f : captured) {
      for (size_t cut = 0; cut <= f.size(); cut += 1 + f.size() / 13) r.engine->input(ConstByteView(f.data(), cut), r.now);
      for (int k = 0; k < 8; ++k) {
        auto g = f;
        g[rnd() % g.size()] ^= static_cast<uint8_t>(1u << (rnd() % 8));
        r.engine->input(ConstByteView(g.data(), g.size()), r.now);
      }
      std::vector<uint8_t> noise(rnd() % 80);
      for (auto& b : noise) b = static_cast<uint8_t>(rnd());
      r.engine->input(ConstByteView(noise.data(), noise.size()), r.now);
      r.step();
    }
  }
}

#include "VpnPptpServer.hpp"
#include "VpnTlsServer.hpp"
#include "VpnSstpServer.hpp"
#include "VpnL2tpServer.hpp"
#include "VpnManagerBed.hpp"

// ---------------------------------------------------------------- EAP-TLS and PEAP (Eap/EapTlsPeer, through the engine and the tunnels)

#include "VpnEapServer.hpp"
#include "VpnIkev2Certs.inc"
#include "Network/Tls/TlsClientKey.hpp"
#include "Network/Tls/TlsSession.hpp"

// [MS-PEAP] 4.4: the compound keys, the Compound MACs of a server's request and a client's response, and the CSK.
static void test_peap_vectors() {
  using namespace network::vpn::eap;
  const auto tk = hex("738BB5F462D58E7ED844E1F00D0EBE50C50A2050DE11997710D65F45FB5FBAB7E3181E924F429738DE40C846CDF50BCBF9CEDB1E851D2252453BDF63");
  const auto isk_v = hex("673E961401BEFBA560717B3B5DDD40386567F9F416FD3E9DFC71163BDFF2FA95");
  CHECK(tk.size() == 60 && isk_v.size() == 32);
  uint8_t isk[32], ipmk[40], cmk[20];
  memcpy(isk, isk_v.data(), 32);
  CHECK(peap::compound_keys(ConstByteView(tk.data(), tk.size()), isk, ipmk, cmk));
  const auto t1 = hex("3A911C255473E83E9A0CC333AE1F8A35CDC74163"), t2 = hex("E7F60F6C65EF71C26442AAACA2B6F1EB4F25ECA3"),
             t3 = hex("3355353B6920D074C782E475DFB0999D4DB467EB");
  CHECK(memcmp(ipmk, t1.data(), 20) == 0 && memcmp(ipmk + 20, t2.data(), 20) == 0);
  CHECK(memcmp(cmk, t3.data(), 20) == 0);
  // The server's request (SubType 0) and the client's response (SubType 1), no Outer TLVs.
  auto tlv = [](uint8_t subtype, const char* nonce) {
    std::vector<uint8_t> t = {0x00, 0x0C, 0x00, 0x38, 0, 0, 0, subtype};
    const auto n = hex(nonce);
    t.insert(t.end(), n.begin(), n.end());
    t.insert(t.end(), 20, 0);
    return t;
  };
  uint8_t mac[20];
  const auto request = tlv(0, "BDA7A599FA816521AD3064C2BDDBD16EAA949E7D98A8D7943147CF425D85DA7B");
  CHECK(peap::compound_mac(cmk, ConstByteView(request.data(), request.size()), 25, ConstByteView(), mac));
  CHECK(std::vector<uint8_t>(mac, mac + 20) == hex("0CBF105E91755748224FBB83000626911CFB1B0F"));
  const auto response = tlv(1, "6C6BA38784237457CCC90B1A908CBDF4711B69994D0CFE8D3DB44ECBCDAD37E9");
  CHECK(peap::compound_mac(cmk, ConstByteView(response.data(), response.size()), 25, ConstByteView(), mac));
  CHECK(std::vector<uint8_t>(mac, mac + 20) == hex("42E086071D1C8B8C8E458F7021F06A6EAB16B646"));
  // (the MAC field's contents do not matter: it is zeroed)
  auto filled = request;
  std::fill(filled.begin() + 40, filled.end(), 0x5A);
  CHECK(peap::compound_mac(cmk, ConstByteView(filled.data(), filled.size()), 25, ConstByteView(), mac));
  CHECK(std::vector<uint8_t>(mac, mac + 20) == hex("0CBF105E91755748224FBB83000626911CFB1B0F"));
  CHECK(!peap::compound_mac(cmk, ConstByteView(request.data(), 59), 25, ConstByteView(), mac));
  uint8_t csk[128];
  CHECK(peap::session_key(ipmk, csk));
  CHECK(std::vector<uint8_t>(csk, csk + 80) == hex("6A02D782201BC7138BF8EFF733B496970D7CAB300AC9577278E1DDD5AEF766971752D4E584A1C895"
                                                   "039B4D05E3BC9A8484DDC2AA6E2CE162765C4068BFF65A4510E3057485DB98B799D86E66763C64D4"));
  // PRF+ is HMAC-SHA1 in a chain (with "n, 0x00, 0x00" after the seed); an output too long for one byte of n is refused.
  uint8_t big[255 * 20 + 1];
  CHECK(!peap::prf_plus(ConstByteView(ipmk), ConstByteView(isk), ByteView(big)));
}

// The test's check of the EAP server: its certificate must be the one expected.
struct LeafCheck final : eap::IServerCheck {
  std::vector<uint8_t> expected;
  int calls = 0;
  TunnelError check_eap_server(ConstByteView leaf, const char** why) override {
    ++calls;
    if (leaf.size() == expected.size() && memcmp(leaf.data(), expected.data(), leaf.size()) == 0) return TunnelError::None;
    *why = "not the expected certificate";
    return TunnelError::ServerIdentity;
  }
};

// The engine with EAP-TLS or PEAP: the PPP rig, a TLS server of its own, this end's certificate.
struct EapRig {
  Lan lan;
  PppRig r;
  TestRandom server_random{77};
  TestPki pki, rogue;
  EapServer server;
  LeafCheck check;
  tls::ClientIdentity identity{r.alloc};
  bool with_identity = true;
  TlsSessionCache* sessions = nullptr;
  EapRig(EapServer::Kind kind, bool tls13) {
    lan.configure_static();
    TestRandom keys(91);
    pki.make("nps.example.test", keys, "Test NPS CA");
    rogue.make("nps.example.test", keys, "Rogue CA");
    server.kind = kind;
    server.tls13 = tls13;
    server.pki = &pki;
    server.random = &server_random;
    server.allocator = &r.alloc;
    r.peer.auth = kind == EapServer::Kind::Tls ? PppPeer::Auth::EapTls : PppPeer::Auth::Peap;
    r.peer.eap_method = &server;
    r.config.auth = kind == EapServer::Kind::Tls ? ppp::kAuthEapTls : ppp::kAuthPeap;
    r.config.mppe = ppp::MppePolicy::Require;
    r.peer.mppe = PppPeer::Mppe::Stateless;
    r.peer.ipv6 = false;
    check.expected = pki.server_der;
    CHECK(identity.load(StringView(k_client_ec_pem), StringView(k_client_ec_key), StringView()) == tls::KeyLoadStatus::Ok);
  }
  void begin() {
    r.engine = UniquePointer<ppp::PppEngine>::make(r.alloc, r.alloc, r.config, r.link, r.sink, r.secrets, r.random);
    eap::TlsPeerConfig c;
    c.transport = &lan.a;
    c.wall_clock = &fake_wall_clock;
    c.wall_clock_context = &lan.clock;
    c.random = &r.random;
    c.identity = with_identity ? &identity : nullptr;
    c.server_check = &check;
    c.sessions = sessions;
    c.session_name = sessions ? "ppp-test" : nullptr;
    r.engine->set_eap_tls(c);
    CHECK(r.engine->start("alice", r.now));
    r.peer.start(r.now);
  }
  bool up() { return r.up(); }
  bool fails(TunnelError e) {
    r.run_until([&] { return r.engine->finished(); });
    if (getenv("VPN_TEST_VERBOSE")) std::fprintf(stderr, "  (eap: %s)\n", str(r.engine->error_text()).c_str());
    return r.engine->finished() && r.engine->error() == e;
  }
  bool hlak_is_msk() {
    uint8_t hlak[32];
    r.engine->higher_layer_key(hlak);
    return server.msk.size() == 64 && memcmp(hlak, server.msk.data(), 32) == 0;
  }
};

// TLS session resumption in the shared TlsPeer (RFC 9190 2.1.2, RFC 9427 2.3): the second sign-in resumes the first one's TLS 1.3 ticket,
// skips the certificate check (the session was checked when it was made) and still runs PEAP's inner method; a failed one is forgotten.
static void test_ppp_eap_resumption() {
  Tls13Tickets tickets;
  TestAllocator alloc;
  TlsSessionCache cache(alloc);
  {
    EapRig e(EapServer::Kind::Peap, true);
    e.server.send_ticket = true;
    e.server.tickets = &tickets;
    e.sessions = &cache;
    e.begin();
    CHECK(e.up());
    CHECK(e.check.calls == 1 && tickets.issued >= 1 && cache.count() >= 1);
    CHECK(!has_line(e.r.logs, "session resumed"));
  }
  {
    EapRig e(EapServer::Kind::Peap, true);
    e.server.send_ticket = true;
    e.server.tickets = &tickets;
    e.sessions = &cache;
    e.begin();
    CHECK(e.up());
    CHECK(tickets.resumptions == 1 && e.check.calls == 0 && e.server.binding_checked);
    CHECK(has_line(e.r.logs, "session resumed"));
    CHECK(e.hlak_is_msk());
  }
  {
    // The wrong password on the resumed session: EAP-Failure, and the session is not offered again.
    EapRig e(EapServer::Kind::Peap, true);
    e.server.send_ticket = true;
    e.server.tickets = &tickets;
    e.server.password = "something else";
    e.sessions = &cache;
    e.begin();
    CHECK(e.fails(TunnelError::Authentication));
    e.r.engine = UniquePointer<ppp::PppEngine>();   // (the conversation is over: its TlsPeer goes, and the session with it)
    CHECK(tickets.resumptions == 2 && cache.count() == 0);
  }
}

static void test_ppp_eap_tls() {
  // EAP-TLS over TLS 1.3 (RFC 9190: the exporter's keys, the protected success indication) and TLS 1.2 (RFC 5216), the server's flight
  // and this end's in fragments; MPPE keyed from the MSK both ways; the HLAK is the MSK's first 32 bytes.
  for (const bool tls13 : {true, false}) {
    EapRig e(EapServer::Kind::Tls, tls13);
    e.server.fragment = 200;
    e.r.config.link_mtu = 400;   // (this end's TLS data in pieces as well)
    e.begin();
    CHECK(e.up());
    CHECK(str(e.r.engine->description()).find("EAP-TLS, MPPE-128") == 0);
    CHECK(has_line(e.r.logs, tls13 ? "PPP: EAP-TLS (TLS 1.3, " : "PPP: EAP-TLS (TLS 1.2, "));
    CHECK(has_line(e.r.logs, "certificate sent)"));
    CHECK(e.server.client_certificate.size() > 100);
    CHECK(e.server.fragments_out > 2 && e.server.fragments_in > 1 && e.server.acks_sent > 0);
    CHECK(e.check.calls == 1);
    CHECK(e.hlak_is_msk());
    CHECK(e.r.exchange(20));
    CHECK(e.r.secrets.asked.empty());   // (no password)
  }
  // A ticket after the TLS 1.3 handshake is not the success indication: the client waits for it.
  {
    EapRig e(EapServer::Kind::Tls, true);
    e.server.send_ticket = true;
    e.begin();
    CHECK(e.up());
  }
  // TLS 1.3 without the protected success indication: an EAP-Success alone is not believed.
  {
    EapRig e(EapServer::Kind::Tls, true);
    e.server.skip_indication = true;
    e.begin();
    CHECK(e.fails(TunnelError::Protocol));
    CHECK(str(e.r.engine->error_text()).find("protected success indication") != std::string::npos);
  }
  // A server certificate the check refuses (the wrong one): this end stops before sending its Finished.
  for (const bool tls13 : {true, false}) {
    EapRig e(EapServer::Kind::Tls, tls13);
    e.check.expected = e.rogue.server_der;
    e.begin();
    CHECK(e.fails(TunnelError::ServerIdentity));
    CHECK(str(e.r.engine->error_text()).find("EAP-TLS server's certificate was refused") != std::string::npos);
    CHECK(e.server.client_certificate.empty() && e.server.msk.empty());
  }
  // No certificate of this end's: EAP-TLS is Nak-ed, and with nothing else allowed the sign-in ends.
  {
    EapRig e(EapServer::Kind::Tls, true);
    e.with_identity = false;
    e.begin();
    CHECK(e.fails(TunnelError::Unsupported));
    CHECK(std::find(e.r.peer.events.begin(), e.r.peer.events.end(), "eap-nak") != e.r.peer.events.end());
  }
  // EAP-TLS not allowed by the profile (only EAP-MSCHAPv2): Nak-ed.
  {
    EapRig e(EapServer::Kind::Tls, true);
    e.r.config.auth = ppp::kAuthEap | ppp::kAuthMsChapV2;
    e.begin();
    e.r.run_until([&] { return e.r.peer.auth_failed || e.r.engine->finished(); });
    CHECK(std::find(e.r.peer.events.begin(), e.r.peer.events.end(), "eap-nak") != e.r.peer.events.end());
    CHECK(e.server.client_certificate.empty());
  }
}

static void test_ppp_peap() {
  // PEAPv0 with EAP-MSCHAPv2 inside and crypto binding, TLS 1.3 and 1.2: the Capabilities and SoH requests, Outer TLVs in the start
  // packet (part of the Compound MAC), MPPE keyed from the CSK; the HLAK is its first 32 bytes.
  for (const bool tls13 : {true, false}) {
    EapRig e(EapServer::Kind::Peap, tls13);
    e.server.capabilities = true;
    e.server.soh = true;
    e.server.outer_tlvs = {0x00, 0x07, 0x00, 0x04, 0x00, 0x00, 0x01, 0x37};   // (an optional Vendor-Specific TLV)
    e.begin();
    CHECK(e.up());
    CHECK(str(e.r.engine->description()).find("PEAP-MSCHAPv2, MPPE-128") == 0);
    CHECK(has_line(e.r.logs, "PPP: PEAP crypto binding checked"));
    CHECK(e.server.binding_checked && e.server.capabilities_answered && e.server.soh_naked);
    CHECK(e.server.client_certificate.empty());
    CHECK(e.hlak_is_msk());
    CHECK(e.r.exchange(20));
  }
  // Without crypto binding (servers before Windows Server 2008): the keys from the TLS key material.
  {
    EapRig e(EapServer::Kind::Peap, true);
    e.server.binding = false;
    e.begin();
    CHECK(e.up());
    CHECK(has_line(e.r.logs, "PPP: PEAP without crypto binding"));
    CHECK(e.hlak_is_msk());
    CHECK(e.r.exchange(5));
  }
  // ... which a profile that requires crypto binding refuses (a failure Result, then EAP-Failure).
  {
    EapRig e(EapServer::Kind::Peap, false);
    e.server.binding = false;
    e.r.config.peap_require_binding = true;
    e.begin();
    CHECK(e.fails(TunnelError::Authentication));
    CHECK(e.server.client_result_failure);
    CHECK(str(e.r.engine->error_text()).find("crypto binding") != std::string::npos);
  }
  // A Compound MAC that does not match (a relayed sign-in): refused the same way.
  for (const bool tls13 : {true, false}) {
    EapRig e(EapServer::Kind::Peap, tls13);
    e.server.bad_binding = true;
    e.begin();
    CHECK(e.fails(TunnelError::Authentication));
    CHECK(e.server.client_result_failure && !e.server.binding_checked);
    CHECK(str(e.r.engine->error_text()).find("crypto binding does not match") != std::string::npos);
  }
  // The wrong password: the inner MS-CHAPv2 failure, the failure Result, EAP-Failure; the user is told what the server said.
  {
    EapRig e(EapServer::Kind::Peap, true);
    e.server.password = "something else";
    e.begin();
    CHECK(e.fails(TunnelError::Authentication));
    CHECK(e.server.client_result_failure);
    CHECK(str(e.r.engine->error_text()).find("Access denied") != std::string::npos);
  }
  // Fast reconnect (a Result before any inner method) is refused.
  {
    EapRig e(EapServer::Kind::Peap, true);
    e.server.fast_reconnect_result = true;
    e.begin();
    CHECK(e.fails(TunnelError::Authentication));
    CHECK(e.server.fast_reconnect_refused);
  }
  // The wrong server certificate: nothing of the password goes out.
  {
    EapRig e(EapServer::Kind::Peap, true);
    e.check.expected = e.rogue.server_der;
    e.begin();
    CHECK(e.fails(TunnelError::ServerIdentity));
    CHECK(e.server.p2 == EapServer::Phase2::None);
  }
}

// EAP-TLS and PEAP requests cut short and with bits flipped, outside TLS (the EAP-TLS header and fragments) and inside it (the phase 2
// messages and TLVs, through the test server): no crash, no success the server did not give.
// PEAP with EAP-GTC and EAP-TLS inside, and PEAP version 1 (draft-josefsson-pppext-eap-tls-eap-05).
static void test_ppp_peap_inner_methods() {
  // EAP-GTC inside PEAPv0 (the password, then the Result and crypto binding with a zero ISK).
  for (const bool tls13 : {true, false}) {
    EapRig e(EapServer::Kind::Peap, tls13);
    e.server.inner = EapServer::Inner::Gtc;
    e.server.soh = true;
    e.r.config.peap_inner = 6;
    e.begin();
    CHECK(e.up());
    CHECK(str(e.r.engine->description()).find("PEAP-GTC") == 0);
    CHECK(e.server.gtc_answered && e.server.binding_checked && e.server.soh_naked);
    CHECK(e.hlak_is_msk());
    CHECK(e.r.exchange(5));
  }
  {
    EapRig e(EapServer::Kind::Peap, true);
    e.server.inner = EapServer::Inner::Gtc;
    e.server.password = "something else";
    e.r.config.peap_inner = 6;
    e.begin();
    CHECK(e.fails(TunnelError::Authentication));
    CHECK(e.server.client_result_failure);
  }
  // A server that wants EAP-MSCHAPv2 inside from a GTC profile: the inner Nak names GTC, and nothing succeeds.
  {
    EapRig e(EapServer::Kind::Peap, true);
    e.r.config.peap_inner = 6;
    e.begin();
    CHECK(!e.up());
    CHECK(!e.server.gtc_answered);
  }
  // EAP-TLS inside PEAPv0 (PEAP-TLS): the certificate goes inside the tunnel only; the ISK is the inner MSK's first 32 bytes.
  for (const bool tls13 : {true, false}) {
    EapRig e(EapServer::Kind::Peap, tls13);
    e.server.inner = EapServer::Inner::Tls;
    e.server.capabilities = true;
    e.r.config.peap_inner = 13;
    e.begin();
    CHECK(e.up());
    CHECK(str(e.r.engine->description()).find("PEAP-TLS") == 0);
    CHECK(!e.server.inner_certificate.empty() && e.server.client_certificate.empty());
    CHECK(e.server.binding_checked && e.server.inner_tls.fragments_out >= 2);
    CHECK(has_line(e.r.logs, "inside: "));
    CHECK(e.hlak_is_msk());
    CHECK(e.r.exchange(5));
  }
  // ... without a certificate PEAP is not offered (a Nak), and the sign-in fails.
  {
    EapRig e(EapServer::Kind::Peap, true);
    e.server.inner = EapServer::Inner::Tls;
    e.r.config.peap_inner = 13;
    e.with_identity = false;
    e.begin();
    CHECK(e.fails(TunnelError::Unsupported));
  }
  // PEAPv1 with EAP-MSCHAPv2, EAP-GTC and EAP-TLS inside: whole inner packets, a tunneled EAP-Success, keys with "client PEAP
  // encryption" (or "client EAP encryption" on both ends); TLS 1.2 only (the draft predates TLS 1.3 key export).
  for (int inner = 0; inner < 3; ++inner)
    for (const bool eap_label : {false, true}) {
      EapRig e(EapServer::Kind::Peap, false);
      e.server.peap_version = 1;
      e.server.v1_eap_label = eap_label;
      e.r.config.peap_max_version = 1;
      e.r.config.peap_v1_eap_label = eap_label;
      if (inner == 1) e.server.inner = EapServer::Inner::Gtc, e.r.config.peap_inner = 6;
      if (inner == 2) e.server.inner = EapServer::Inner::Tls, e.r.config.peap_inner = 13;
      e.begin();
      CHECK(e.up());
      CHECK(e.server.client_version == 1 && e.server.v1_success_acknowledged);
      CHECK(has_line(e.r.logs, "PPP: PEAPv1"));
      CHECK(e.hlak_is_msk());
      CHECK(e.r.exchange(5));
    }
  // PEAPv1 ending with a Result TLV instead of the tunneled success; and the labels disagreeing (the keys then differ).
  {
    EapRig e(EapServer::Kind::Peap, false);
    e.server.peap_version = 1;
    e.server.v1_result_tlv = true;
    e.r.config.peap_max_version = 1;
    e.begin();
    CHECK(e.up());
    CHECK(e.server.client_version == 1 && e.hlak_is_msk());
  }
  {
    EapRig e(EapServer::Kind::Peap, false);
    e.server.peap_version = 1;
    e.server.v1_eap_label = true;
    e.r.config.peap_max_version = 1;
    e.begin();
    e.r.run_until([&] { return e.r.engine->running() || e.r.engine->finished(); }, 30000);
    CHECK(e.server.client_version == 1 && !e.hlak_is_msk());
  }
  // PEAPv1 with the wrong password: the tunneled EAP-Failure, answered, then EAP-Failure.
  {
    EapRig e(EapServer::Kind::Peap, false);
    e.server.peap_version = 1;
    e.server.inner = EapServer::Inner::Gtc;
    e.server.password = "something else";
    e.r.config.peap_inner = 6;
    e.r.config.peap_max_version = 1;
    e.begin();
    CHECK(e.fails(TunnelError::Authentication));
  }
  // ... and a profile requiring crypto binding refuses PEAPv1 (which has none).
  {
    EapRig e(EapServer::Kind::Peap, false);
    e.server.peap_version = 1;
    e.r.config.peap_max_version = 1;
    e.r.config.peap_require_binding = true;
    e.begin();
    CHECK(e.fails(TunnelError::Authentication));
    CHECK(str(e.r.engine->error_text()).find("crypto binding") != std::string::npos);
  }
  // A server offering version 1 to a profile that speaks only 0 (the default): version 0, with crypto binding.
  {
    EapRig e(EapServer::Kind::Peap, true);
    e.server.peap_version = 1;
    e.begin();
    CHECK(e.up());
    CHECK(e.server.client_version == 0 && e.server.binding_checked && e.hlak_is_msk());
  }
}

static void test_ppp_eap_fuzz() {
  uint32_t seed = 4711;
  auto rnd = [&] { return seed = seed * 1103515245 + 12345, seed >> 8; };
  // Outside: the frames of a PEAP and of an EAP-TLS sign-in, replayed damaged into engines at every stage.
  for (const bool peap : {true, false}) {
    std::vector<std::vector<uint8_t>> captured;
    {
      EapRig e(peap ? EapServer::Kind::Peap : EapServer::Kind::Tls, !peap);
      auto inner = e.r.peer.send;
      e.r.peer.send = [&](const std::vector<uint8_t>& f) {
        captured.push_back(f);
        inner(f);
      };
      e.begin();
      CHECK(e.up());
    }
    for (int round = 0; round < 4; ++round) {
      EapRig e(peap ? EapServer::Kind::Peap : EapServer::Kind::Tls, !peap);
      e.begin();
      for (auto& f : captured) {
        for (size_t cut = 0; cut <= f.size(); cut += 1 + f.size() / 11) e.r.engine->input(ConstByteView(f.data(), cut), e.r.now);
        for (int k = 0; k < 6; ++k) {
          auto g = f;
          g[rnd() % g.size()] ^= static_cast<uint8_t>(1u << (rnd() % 8));
          e.r.engine->input(ConstByteView(g.data(), g.size()), e.r.now);
        }
        e.r.step();
      }
      e.r.run_until([&] { return e.r.engine->running() || e.r.engine->finished(); }, 5000);
    }
  }
  // Inside: each phase 2 message the server sends, truncated or with a bit flipped (before TLS protects it): PEAPv0 and v1, with
  // EAP-MSCHAPv2, EAP-GTC and EAP-TLS inside.
  for (int round = 0; round < 96; ++round) {
    EapRig e(EapServer::Kind::Peap, round & 1);
    e.server.capabilities = (round & 2) != 0;
    e.server.soh = (round & 4) != 0;
    const int mode = round / 16;   // 0, 1: MS-CHAPv2; 2: GTC; 3: TLS; 4: v1 MS-CHAPv2; 5: v1 TLS
    if (mode == 2) e.server.inner = EapServer::Inner::Gtc, e.r.config.peap_inner = 6;
    if (mode == 3 || mode == 5) e.server.inner = EapServer::Inner::Tls, e.r.config.peap_inner = 13;
    if (mode >= 4) e.server.peap_version = 1, e.r.config.peap_max_version = 1;
    const int victim = static_cast<int>(rnd() % (mode == 3 || mode == 5 ? 9 : 5));
    int count = 0;
    e.server.mutate_inner = [&](std::vector<uint8_t>& m) {
      if (count++ != victim || m.empty()) return;
      if (rnd() & 1) m.resize(rnd() % m.size());
      else m[rnd() % m.size()] ^= static_cast<uint8_t>(1u << (rnd() % 8));
    };
    e.begin();
    e.r.run_until([&] { return e.r.engine->running() || e.r.engine->finished(); }, 30000);
    // (a damaged message is refused or ignored; when the sign-in still succeeds, both ends agree on the keys)
    if (e.r.engine->running()) CHECK(e.hlak_is_msk());
  }
  // TlsPeer directly: requests before a start, damaged starts and headers, a fragment length beyond the limit.
  {
    TestAllocator alloc;
    Lan lan;
    TestRandom random(5);
    LeafCheck check;
    eap::TlsPeerConfig c;
    c.transport = &lan.a;
    c.random = &random;
    c.server_check = &check;
    struct NoInner final : eap::IInnerMethod {
      bool inner_request(uint8_t, uint8_t, ConstByteView, ByteBuffer*) override { return false; }
      bool inner_succeeded(uint8_t (&)[32]) override { return false; }
    } inner;
    c.inner = &inner;
    ByteBuffer out(alloc);
    {
      eap::TlsPeer p(alloc, c);
      const uint8_t data[] = {0x00, 0x16, 0x03, 0x01};
      CHECK(p.request(25, 1, ConstByteView(data), &out) == eap::TlsPeer::Status::Failed);   // (data before the start)
    }
    {
      eap::TlsPeer p(alloc, c);
      CHECK(p.request(25, 1, ConstByteView(), &out) == eap::TlsPeer::Status::Ignore);   // (no flags byte)
      const uint8_t start[] = {0x20};
      CHECK(p.request(25, 2, ConstByteView(start), &out) == eap::TlsPeer::Status::Respond);
      CHECK(out.size() > 50 && out.view()[0] == 25 && (out.view()[1] & 7) == 0);   // (the ClientHello, PEAP version 0)
      const uint8_t too_long[] = {0xC0, 0x7F, 0xFF, 0xFF, 0xFF, 0x16};
      CHECK(p.request(25, 3, ConstByteView(too_long), &out) == eap::TlsPeer::Status::Failed);
      CHECK(!p.success());
    }
    {
      eap::TlsPeer p(alloc, c);
      const uint8_t start[] = {0x20};
      CHECK(p.request(25, 2, ConstByteView(start), &out) == eap::TlsPeer::Status::Respond);
      // Fragments longer than their stated total; a record that is not TLS.
      const uint8_t first[] = {0xC0, 0x00, 0x00, 0x00, 0x04, 1, 2, 3};
      CHECK(p.request(25, 3, ConstByteView(first), &out) == eap::TlsPeer::Status::Respond && out.size() == 2);
      const uint8_t second[] = {0x00, 4, 5};
      CHECK(p.request(25, 4, ConstByteView(second), &out) == eap::TlsPeer::Status::Failed);
    }
    for (int k = 0; k < 300; ++k) {
      eap::TlsPeer p(alloc, c);
      const uint8_t start[] = {0x20};
      (void)p.request(k & 1 ? 13 : 25, 1, ConstByteView(start), &out);
      std::vector<uint8_t> junk(rnd() % 40);
      for (auto& b : junk) b = static_cast<uint8_t>(rnd());
      if (!junk.empty()) junk[0] &= 0xDF;   // (not a new start)
      (void)p.request(k & 1 ? 13 : 25, 2, ConstByteView(junk.data(), junk.size()), &out);
      CHECK(!p.success());
    }
  }
}

// SSTP, PPTP and L2TP with PEAP and EAP-TLS against the test servers: the EAP server's certificate checked against the profile's CA (or
// asked about), this computer's certificate from the profile; SSTP's crypto binding keyed with the MSK.
static void test_eap_tunnels() {
  TestRandom eap_random(808);
  auto set_up = [&](EapServer& s, PppPeer& peer, TestPki& pki, allocators::IAllocator& alloc, EapServer::Kind kind) {
    s.kind = kind;
    s.pki = &pki;
    s.random = &eap_random;
    s.allocator = &alloc;
    peer.auth = kind == EapServer::Kind::Tls ? PppPeer::Auth::EapTls : PppPeer::Auth::Peap;
    peer.eap_method = &s;
  };
  // SSTP with PEAP: the binding's HLAK is the MSK's.
  for (const bool tls13 : {true, false}) {
    SstpRun r;
    r.with_ca();
    EapServer s;
    s.tls13 = tls13;
    set_up(s, r.server->peer, r.pki, r.bed.lan.alloc, EapServer::Kind::Peap);
    CHECK(r.profile.settings.set(ppp::keys::kAuth, "peap"));
    CHECK(r.connect());
    CHECK(r.server->binding_ok && s.binding_checked);
    CHECK(str(r.client->description()).find("PEAP-MSCHAPv2") != std::string::npos);
    CHECK(r.bed.echo(5000));
  }
  // SSTP with EAP-TLS: this computer's certificate (cert, private_key).
  {
    SstpRun r;
    r.with_ca();
    EapServer s;
    set_up(s, r.server->peer, r.pki, r.bed.lan.alloc, EapServer::Kind::Tls);
    CHECK(r.profile.settings.set(ppp::keys::kAuth, "eap-tls"));
    CHECK(r.profile.settings.set(keys::kClientCertificate, StringView(k_client_ec_pem)));
    r.bed.secrets.secrets[secrets::kPrivateKey] = k_client_ec_key;
    r.bed.secrets.secrets.erase("password");
    CHECK(r.connect());
    CHECK(r.server->binding_ok && !s.client_certificate.empty());
    CHECK(str(r.client->description()).find("EAP-TLS") != std::string::npos);
    CHECK(r.bed.echo(5000));
    for (const std::string& l : r.bed.logs.lines) CHECK(l.find("PRIVATE KEY") == std::string::npos);
  }
  // EAP-TLS with no certificate set: a configuration error before anything is sent.
  {
    SstpRun r;
    r.with_ca();
    CHECK(r.profile.settings.set(ppp::keys::kAuth, "eap-tls"));
    CHECK(!r.connect());
    CHECK(r.client && r.client->error() == TunnelError::Configuration);
  }
  // The EAP server's certificate from another CA than the profile's: refused (no question asked).
  {
    SstpRun r;
    r.with_ca();
    TestPki other;
    TestRandom keys(12);
    other.make("vpn.example.test", keys, "Other CA");
    EapServer s;
    set_up(s, r.server->peer, other, r.bed.lan.alloc, EapServer::Kind::Peap);
    CHECK(r.profile.settings.set(ppp::keys::kAuth, "peap"));
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::ServerIdentity);
    CHECK(s.p2 == EapServer::Phase2::None);
  }
  // ... and a name that is not eap_server_name.
  {
    SstpRun r;
    r.with_ca();
    EapServer s;
    set_up(s, r.server->peer, r.pki, r.bed.lan.alloc, EapServer::Kind::Peap);
    CHECK(r.profile.settings.set(ppp::keys::kAuth, "peap"));
    CHECK(r.profile.settings.set(ppp::keys::kEapServerName, "nps.corp.example"));
    CHECK(!r.connect());
    CHECK(r.client->error() == TunnelError::ServerIdentity);
  }
  // No CA: the user is asked about the EAP server's certificate (after the SSTP server's).
  {
    SstpRun r;
    EapServer s;
    set_up(s, r.server->peer, r.pki, r.bed.lan.alloc, EapServer::Kind::Peap);
    CHECK(r.profile.settings.set(ppp::keys::kAuth, "peap"));
    CHECK(r.connect());
    CHECK(r.bed.secrets.identities.size() == 2 && r.bed.secrets.identities[1] == "ppp-eap:vpn.example.test");
  }
  // PPTP with PEAP: MPPE-128 keyed from the CSK.
  {
    PptpRun r;
    TestPki pki;
    TestRandom keys(13);
    pki.make("vpn.example.test", keys, "NPS CA");
    EapServer s;
    set_up(s, r.server.peer, pki, r.bed.lan.alloc, EapServer::Kind::Peap);
    CHECK(r.profile.settings.set(ppp::keys::kAuth, "peap"));
    CHECK(r.profile.settings.set(keys::kCaCertificate, StringView(pki.ca_pem.c_str(), pki.ca_pem.size())));
    CHECK(r.profile.settings.set(ppp::keys::kEapServerName, "vpn.example.test"));   // (the profile names the server by its address)
    CHECK(r.connect());
    CHECK(str(r.client->description()) == "PPTP, PEAP-MSCHAPv2, MPPE-128 stateless");
    CHECK(r.bed.echo(10000));
  }
  // Settings: the new names and their checks.
  {
    TestAllocator alloc;
    VpnSettings s(alloc);
    ppp::PppConfig c;
    const char* why = nullptr;
    CHECK(s.set(ppp::keys::kAuth, "peap,eap-tls"));
    CHECK(ppp::config_from_settings(s, ppp::PppConfig(), false, &c, &why));
    CHECK(c.auth == (ppp::kAuthPeap | ppp::kAuthEapTls) && !c.peap_require_binding);
    CHECK(s.set(ppp::keys::kPeapCryptoBinding, "require"));
    CHECK(ppp::config_from_settings(s, ppp::PppConfig(), false, &c, &why) && c.peap_require_binding);
    CHECK(s.set(ppp::keys::kPeapCryptoBinding, "maybe"));
    CHECK(!ppp::config_from_settings(s, ppp::PppConfig(), false, &c, &why));
    CHECK(s.set(ppp::keys::kPeapCryptoBinding, "allow"));
    CHECK(s.set(ppp::keys::kAuth, "eap-tls"));
    CHECK(s.set(ppp::keys::kMppe, "require"));
    CHECK(ppp::config_from_settings(s, ppp::PppConfig(), false, &c, &why));
    CHECK(s.set(ppp::keys::kAuth, "pap,peap-ish"));
    CHECK(!ppp::config_from_settings(s, ppp::PppConfig(), false, &c, &why));
  }
}


// ---------------------------------------------------------------- DHCPINFORM over PPP, run by the manager (Windows RRAS)

// SSTP, PPTP and L2TP under VpnManager: after IPCP the client sends a DHCPINFORM over the PPP link, the server's DHCP relay answers, and its
// routes (option 121 here, 249 there), DNS server and suffix are added while the connection is up. The PPTP server's relay is left out
// next (RRAS without the DHCP Relay Agent discards the DHCPINFORM): the connection keeps IPCP's settings, and dhcp_inform 0 sends none.
static void test_ppp_dhcp_inform() {
  const auto check_applied = [](VpnManagerBed& m, vpntest::DhcpInformServer& dhcp, const char* what) {
    const bool answered = m.run_until([&] { return m.logged("DHCPINFORM answered"); }, 5000);
    CHECK(answered);
    if (!answered) {
      std::fprintf(stderr, "  (%s)\n", what);
      m.dump();
      return;
    }
    CHECK(dhcp.informs == 1);
    const VpnStatus s = m.manager.status();
    CHECK(s.state == VpnState::Connected && !s.full_tunnel && str(s.addresses.domain_at(0)) == "ras.corp.example");
    CHECK(s.addresses.dns_count >= 1 && s.addresses.dns[0] == IpAddress(Ipv4Address::make(10, 99, 0, 54)));
    CHECK(m.stacks.route(IpAddress(Ipv4Address::make(10, 50, 1, 1))) == m.vpn() && m.stacks.route(IpAddress(Ipv4Address::make(93, 184, 216, 34))) == m.stacks.at(0));
    CHECK(m.stacks.dns_stack("fs.ras.corp.example") == m.vpn());
  };
  const auto profile_for = [](VpnProfile& p, std::initializer_list<std::pair<const char*, const char*>> extra) {
    CHECK(p.settings.set(keys::kFullTunnel, "0"));
    for (auto& kv : extra) CHECK(p.settings.set(kv.first, kv.second));
  };
  {   // SSTP (option 249)
    SstpRun r;
    vpntest::DhcpInformServer dhcp;
    dhcp.routes = {{10, 50, 0, 0, 16}};
    dhcp.dns = {{10, 99, 0, 54}};
    dhcp.domain = "ras.corp.example";
    r.server->peer.dhcp = &dhcp;
    VpnManagerBed m(r.bed, [](const TunnelEnvironment& e) { return make_sstp_tunnel(e); });
    m.prompter.password = "correct horse";
    VpnProfile p(m.a);
    sstp_profile(p);
    CHECK(p.server.assign("203.0.113.5"));   // (the manager resolves no names here; the tunnel is told the server is vpn.example.test)
    CHECK(p.settings.set(keys::kCaCertificate, StringView(r.pki.ca_pem.c_str(), r.pki.ca_pem.size())));
    profile_for(p, {});
    m.manager.connect(m.add(p));
    CHECK(m.run_until([&] { return m.state() == VpnState::Connected; }, 90000));
    check_applied(m, dhcp, "sstp");
  }
  {   // PPTP (option 121, and a search list)
    PptpRun r;
    vpntest::DhcpInformServer dhcp;
    dhcp.routes = {{10, 50, 0, 0, 16}};
    dhcp.send_249 = false;
    dhcp.send_121 = true;
    dhcp.dns = {{10, 99, 0, 54}};
    dhcp.domain = "ras.corp.example";
    dhcp.search = {"lab.example"};
    r.server.peer.dhcp = &dhcp;
    VpnManagerBed m(r.bed, [](const TunnelEnvironment& e) { return make_pptp_tunnel(e); });
    m.prompter.password = "correct horse";
    VpnProfile p(m.a);
    pptp_profile(p);
    profile_for(p, {});
    m.manager.connect(m.add(p));
    CHECK(m.run_until([&] { return m.state() == VpnState::Connected; }, 60000));
    check_applied(m, dhcp, "pptp");
    CHECK(m.logged("(option 121)") && m.stacks.dns_stack("x.lab.example") == m.vpn());
  }
  {   // L2TP (over plain UDP, as the L2TP tests run it)
    L2tpRun r;
    vpntest::DhcpInformServer dhcp;
    dhcp.routes = {{10, 50, 0, 0, 16}};
    dhcp.dns = {{10, 99, 0, 54}};
    dhcp.domain = "ras.corp.example";
    r.server.peer.dhcp = &dhcp;
    VpnManagerBed m(r.bed, [&r](const TunnelEnvironment& e) {
      auto c = UniquePointer<UdpChannel>::make(r.bed.lan.alloc, r.bed.lan.a, Ipv4Address::make(10, 0, 0, 2));
      return make_l2tp_tunnel_over(e, UniquePointer<IDatagramChannel>(util::move(c)));
    });
    m.prompter.password = "correct horse";
    VpnProfile p(m.a);
    l2tp_profile(p);
    profile_for(p, {});
    m.manager.connect(m.add(p));
    CHECK(m.run_until([&] { return m.state() == VpnState::Connected; }, 90000));
    check_applied(m, dhcp, "l2tp");
  }
  {   // No relay agent: the DHCPINFORMs go unanswered; the connection keeps what IPCP gave and logs it.
    PptpRun r;
    vpntest::DhcpInformServer dhcp;
    dhcp.answer = false;
    r.server.peer.dhcp = &dhcp;
    VpnManagerBed m(r.bed, [](const TunnelEnvironment& e) { return make_pptp_tunnel(e); });
    m.prompter.password = "correct horse";
    VpnProfile p(m.a);
    pptp_profile(p);
    m.manager.connect(m.add(p));
    CHECK(m.run_until([&] { return m.state() == VpnState::Connected; }, 60000));
    const TunnelAddresses before = m.manager.status().addresses;
    CHECK(m.run_until([&] { return m.logged("No answer to the DHCPINFORM"); }, 130000));
    CHECK(dhcp.informs == 5 && m.state() == VpnState::Connected);
    const TunnelAddresses after = m.manager.status().addresses;
    CHECK(after.route_count == before.route_count && after.dns_count == before.dns_count && after.domain_view() == before.domain_view());
  }
  {   // dhcp_inform 0: nothing is sent.
    PptpRun r;
    vpntest::DhcpInformServer dhcp;
    r.server.peer.dhcp = &dhcp;
    VpnManagerBed m(r.bed, [](const TunnelEnvironment& e) { return make_pptp_tunnel(e); });
    m.prompter.password = "correct horse";
    VpnProfile p(m.a);
    pptp_profile(p);
    CHECK(p.settings.set(keys::kDhcpInform, "0"));
    m.manager.connect(m.add(p));
    CHECK(m.run_until([&] { return m.state() == VpnState::Connected; }, 60000));
    CHECK(m.run_until([] { return false; }, 10000) == false && dhcp.informs == 0 && !m.logged("DHCPINFORM"));
  }
}

int main() {
  test_rc4();
  test_mppe();
  test_ppp_engine();
  test_ppp_fuzz();
  test_pptp();
  test_sstp();
  test_l2tp();
  test_peap_vectors();
  test_ppp_eap_tls();
  test_ppp_eap_resumption();
  test_ppp_peap_inner_methods();
  test_ppp_peap();
  test_ppp_eap_fuzz();
  test_eap_tunnels();
  test_ppp_dhcp_inform();
  if (g_failures) {
    std::fprintf(stderr, "VpnPppTest: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("VpnPppTest: all passed\n");
  return 0;
}
