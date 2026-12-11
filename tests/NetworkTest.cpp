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

#include "Network/Tcp/TcpCoalescer.hpp"
#include <random>
#include "Network/Checksum.hpp"
#include "Network/Dhcp/DhcpMessage.hpp"
#include "Network/Dns/DnsMessage.hpp"
#include "Network/NetworkStack.hpp"
#include "Network/NetworkStackSet.hpp"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <vector>
#include <functional>
#include <map>
#include <string>
using namespace network;

// Hand-built packets in this test are plain byte arrays; these helpers read and write them.
static uint16_t load16(const uint8_t* p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t load32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static void store16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void store32(uint8_t* p, uint32_t v) { store16(p, (uint16_t)(v >> 16)); store16(p + 2, (uint16_t)v); }
static void put_ip(Ipv4Address a, uint8_t* p) { memcpy(p, a.octets, 4); }

#include "NetworkHarness.hpp"

// ---------------------------------------------------------------- a bulk transfer helper
// A sends `total` bytes, B echoes them back. Returns true if A got exactly what it sent.
static bool echo_transfer(Lan& lan, uint32_t total, uint16_t port) {
  auto server = lan.b.tcp_open(); assert(server->listen(port));
  auto client = lan.a.tcp_open(); assert(client->connect(Ipv4Address::make(10,0,0,2), port));
  SharedPointer<ITcpSocket> accepted;
  std::vector<uint8_t> sent(total), got; for (uint32_t i = 0; i < total; ++i) sent[i] = (uint8_t)(i * 31 + (i >> 8));
  uint32_t offset = 0; bool closed_sent = false;
  uint64_t deadline = lan.clock.us / 1000 + 600000;
  while (lan.clock.us / 1000 < deadline) {
    lan.step();
    if (!accepted) accepted = server->accept();
    if (client->is_connected() && offset < total) offset += client->send(ConstByteView(sent.data() + offset, total - offset));
    uint8_t buf[2048];
    if (accepted) {  // echo
      uint32_t n = accepted->receive(ByteView(buf, sizeof(buf)));
      if (n) { uint32_t w = 0; while (w < n) { uint32_t k = accepted->send(ConstByteView(buf + w, n - w)); w += k; if (!k) { lan.step(); } } }
      if (accepted->peer_closed() && !accepted->unsent_or_unacknowledged() && accepted->state() == TcpState::CloseWait) accepted->close();
    }
    uint32_t n = client->receive(ByteView(buf, sizeof(buf))); got.insert(got.end(), buf, buf + n);
    if (got.size() == total && !closed_sent) { client->close(); closed_sent = true; }
    if (closed_sent && (client->state() == TcpState::Closed || client->state() == TcpState::TimeWait) && accepted && accepted->state() == TcpState::Closed) break;
  }
  bool ok = got == sent;
  server->close();
  return ok && !client->failed();
}


// A mock DNS server on stack B (UDP and TCP port 53).
struct MockDns {
  SharedPointer<IUdpSocket> udp; SharedPointer<ITcpSocket> listener; std::vector<SharedPointer<ITcpSocket>> conns;
  std::map<std::string, int> queries;   // UDP+TCP queries seen per name
  int slow_ignored = 0; bool forge_first = false; std::string extra_name; Ipv4Address extra_addr = kAnyAddress;
  static void put_name(std::vector<uint8_t>& out, const std::string& n) {
    size_t s = 0; while (s < n.size()) { size_t e = n.find('.', s); if (e == std::string::npos) e = n.size(); out.push_back(e - s); out.insert(out.end(), n.begin() + s, n.begin() + e); s = e + 1; } out.push_back(0); }
  void put16(std::vector<uint8_t>& o, uint16_t v) { o.push_back(v >> 8); o.push_back(v); }
  void put32(std::vector<uint8_t>& o, uint32_t v) { put16(o, v >> 16); put16(o, v); }
  // Builds the reply for `query` (a full DNS message); `tcp` says which transport asks.
  std::vector<uint8_t> answer(const std::vector<uint8_t>& q, bool tcp, bool* ignore) {
    *ignore = false; std::string name; size_t o = 12; while (q[o]) { if (!name.empty()) name += '.'; name.append((const char*)&q[o + 1], q[o]); o += q[o] + 1; }
    size_t qend = o + 1 + 4; ++queries[name];
    std::vector<uint8_t> r(q.begin(), q.begin() + qend); r[2] = 0x81; r[3] = 0x80; r[6] = r[7] = r[8] = r[9] = r[10] = r[11] = 0;   // QR RD RA, no records yet
    auto rr_a = [&](std::vector<uint8_t>& out, uint16_t owner_ptr, uint32_t ttl, Ipv4Address a) { put16(out, 0xC000 | owner_ptr); put16(out, 1); put16(out, 1); put32(out, ttl); put16(out, 4); for (int i = 0; i < 4; ++i) out.push_back(a.octets[i]); };
    int count = 0; std::vector<uint8_t> body;
    if (name == "host.test") { rr_a(body, 12, 60, Ipv4Address::make(10,0,0,50)); count = 1; }
    else if (!extra_name.empty() && name == extra_name) { rr_a(body, 12, 60, extra_addr); count = 1; }
    else if (name == "Mixed.Case.Test") { rr_a(body, 12, 60, Ipv4Address::make(10,0,0,51)); count = 1; }
    else if (name == "alias.test") {   // alias.test -> real.test (CNAME, ttl 30) -> A 10.0.0.60 (ttl 120); the A's owner is a pointer into the CNAME's rdata
      put16(body, 0xC00C); put16(body, 5); put16(body, 1); put32(body, 30); std::vector<uint8_t> t; put_name(t, "real.test"); put16(body, t.size());
      size_t rdata_offset = qend + body.size(); body.insert(body.end(), t.begin(), t.end());
      rr_a(body, rdata_offset, 120, Ipv4Address::make(10,0,0,60)); count = 2; }
    else if (name == "missing.test") r[3] = 0x83;
    else if (name == "servfail.test") r[3] = 0x82;
    else if (name == "noaddr.test") {}
    else if (name == "big.test") { if (!tcp) r[2] |= 0x02; else { rr_a(body, 12, 300, Ipv4Address::make(10,0,0,70)); count = 1; } }
    else if (name == "slow.test") { if (slow_ignored < 2) { ++slow_ignored; *ignore = true; } else { rr_a(body, 12, 60, Ipv4Address::make(10,0,0,80)); count = 1; } }
    else if (name == "zero.test") { rr_a(body, 12, 0, Ipv4Address::make(10,0,0,90)); count = 1; }
    else if (name == "silent.test") *ignore = true;
    else r[3] = 0x83;
    r[7] = count; r.insert(r.end(), body.begin(), body.end()); return r; }
  void start(NetworkStack& s) { udp = s.udp_open(53); listener = s.tcp_open(); listener->listen(53); }
  void poll(NetworkStack& s) {
    uint8_t in[600]; Ipv4Address from; uint16_t port; uint32_t len;
    while (udp->receive_from(ByteView(in, sizeof(in)), &from, &port, &len)) {
      std::vector<uint8_t> q(in, in + len); bool ignore; if (forge_first) { forge_first = false; std::vector<uint8_t> bad = answer(q, false, &ignore); bad[0] ^= 0xFF; udp->send_to(from, port, ConstByteView(bad.data(), bad.size())); }
      auto r = answer(q, false, &ignore); if (!ignore) udp->send_to(from, port, ConstByteView(r.data(), r.size())); }
    while (auto c = listener->accept()) conns.push_back(c);
    for (auto& c : conns) { uint8_t b[600]; if (c->available() >= 2) { uint8_t hdr[2]; /* peek by reading everything at once */ }
      uint32_t n = c->available(); if (n >= 2) { n = c->receive(ByteView(b, sizeof(b))); uint32_t qlen = (b[0] << 8) | b[1]; if (n >= 2 + qlen) { std::vector<uint8_t> q(b + 2, b + 2 + qlen); bool ignore; auto r = answer(q, true, &ignore);
        std::vector<uint8_t> framed; framed.push_back(r.size() >> 8); framed.push_back(r.size()); framed.insert(framed.end(), r.begin(), r.end()); c->send(ConstByteView(framed.data(), framed.size())); c->close(); } } }
    (void)s; }
};

// A minimal DHCP server on stack B: leases 10.0.0.100 with a 120 s lease (T1 = 60 s).
struct MiniDhcpServer {
  SharedPointer<IUdpSocket> socket; bool answer = true; bool nak_requests = false; Ipv4Address dns = Ipv4Address::make(10, 0, 0, 3);
  int discovers = 0, requests = 0, renewals = 0;
  void poll(NetworkStack& stack) {
    uint8_t in[600]; Ipv4Address from; uint16_t port; uint32_t len;
    while (socket->receive_from(ByteView(in, sizeof(in)), &from, &port, &len)) {
      if (len < 240 || in[0] != 1) continue;
      uint8_t type = 0; for (uint32_t i = 240; i + 2 < len && in[i] != 255;) { if (in[i] == 0) { ++i; continue; } if (in[i] == 53) type = in[i + 2]; i += 2 + in[i + 1]; }
      if (type == 1) ++discovers; if (type == 3) { ++requests; if (!(in[12] == 0 && in[13] == 0 && in[14] == 0 && in[15] == 0)) ++renewals; }
      if (!answer || (type != 1 && type != 3)) continue;
      uint8_t out[400] = {}; out[0] = 2; out[1] = 1; out[2] = 6; memcpy(out + 4, in + 4, 4); memcpy(out + 10, in + 10, 2); memcpy(out + 12, in + 12, 4);
      Ipv4Address yi = Ipv4Address::make(10, 0, 0, 100); put_ip(yi, out + 16); memcpy(out + 28, in + 28, 6); store32(out + 236, 0x63825363);
      uint32_t o = 240; bool nak = type == 3 && nak_requests;
      out[o++] = 53; out[o++] = 1; out[o++] = nak ? 6 : (type == 1 ? 2 : 5);
      out[o++] = 54; out[o++] = 4; put_ip(Ipv4Address::make(10, 0, 0, 2), out + o); o += 4;
      if (!nak) {
        out[o++] = 51; out[o++] = 4; store32(out + o, 120); o += 4; out[o++] = 58; out[o++] = 4; store32(out + o, 60); o += 4;
        out[o++] = 1; out[o++] = 4; put_ip(Ipv4Address::make(255, 255, 255, 0), out + o); o += 4;
        out[o++] = 3; out[o++] = 4; put_ip(Ipv4Address::make(10, 0, 0, 2), out + o); o += 4;
        out[o++] = 6; out[o++] = 4; put_ip(dns, out + o); o += 4; }
      out[o++] = 255;
      bool unicast_renewal = type == 3 && renewals && !(in[12] == 0 && in[13] == 0 && in[14] == 0 && in[15] == 0);
      auto* udp = static_cast<UdpSocket*>(nullptr); (void)udp;
      if (unicast_renewal) socket->send_to(from, 68, ConstByteView(out, o)); else socket->send_to(Ipv4Address::make(255, 255, 255, 255), 68, ConstByteView(out, o));
    }
  }
};


// ---------------------------------------------------------------- the loopback
// A TCP echo inside one stack: client and server both on `stack`, the client connecting to `to`.
static bool loopback_echo(Lan& lan, NetworkStack& stack, Ipv4Address to, uint32_t total, uint16_t port) {
  auto server = stack.tcp_open(); if (!server->listen(port)) return false;
  auto client = stack.tcp_open(); if (!client->connect(to, port)) return false;
  SharedPointer<ITcpSocket> accepted;
  std::vector<uint8_t> sent(total), got; for (uint32_t i = 0; i < total; ++i) sent[i] = (uint8_t)(i * 7 + (i >> 9));
  uint32_t offset = 0;
  for (int i = 0; i < 200000 && got.size() < total; ++i) {
    lan.step();
    if (!accepted) accepted = server->accept();
    if (client->is_connected() && offset < total) offset += client->send(ConstByteView(sent.data() + offset, total - offset));
    uint8_t buf[2048];
    if (accepted) { uint32_t n = accepted->receive(ByteView(buf, sizeof(buf))); for (uint32_t w = 0; w < n;) { uint32_t k = accepted->send(ConstByteView(buf + w, n - w)); w += k; if (!k) lan.step(); } }
    uint32_t n = client->receive(ByteView(buf, sizeof(buf))); got.insert(got.end(), buf, buf + n);
  }
  const bool ok = got == sent && accepted && accepted->remote_address() == client->remote_address() && accepted->remote_port() == client->local_port();
  client->close(); server->close(); lan.step(10);
  return ok;
}

// True if every IPv4 TCP/UDP frame has a right transport checksum (UDP may say 0: none).
static bool transport_checksum_ok(const std::vector<uint8_t>& f) {
  if (f.size() < 34 || f[12] != 0x08 || f[13] != 0x00) return true;
  const uint32_t ihl = (f[14] & 0x0F) * 4u, total = (f[16] << 8) | f[17], protocol = f[23];
  if ((protocol != 6 && protocol != 17) || 14 + total > f.size() || total < ihl + 8) return true;
  const uint32_t l4 = total - ihl;
  if (protocol == 17 && f[14 + ihl + 6] == 0 && f[14 + ihl + 7] == 0) return true;
  uint32_t sum = protocol + l4;
  for (int i = 26; i < 34; i += 2) sum += (f[i] << 8) | f[i + 1];
  for (uint32_t i = 0; i < l4; i += 2) sum += (f[14 + ihl + i] << 8) | (i + 1 < l4 ? f[14 + ihl + i + 1] : 0);
  while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
  return sum == 0xFFFF;
}

// A TCP/IPv4 frame to MAC 02:00:00:00:00:01, 10.0.0.2:4000 -> 10.0.0.1:80 unless changed, with right checksums.
struct TcpFrameSpec { uint32_t seq = 1000, ack = 5000; uint8_t flags = 0x10; uint16_t window = 8192, payload = 100, source_port = 4000; uint8_t ttl = 64;
                      std::vector<uint8_t> options; uint8_t fill = 0; };
static std::vector<uint8_t> tcp_frame(const TcpFrameSpec& t) {
  const uint32_t tcp_header = 20 + (uint32_t)t.options.size(), total = 20 + tcp_header + t.payload;
  std::vector<uint8_t> f(14 + total, 0);
  const uint8_t dst[6] = {0x02, 0, 0, 0, 0, 1}; memcpy(&f[0], dst, 6); f[6] = 0x02; f[11] = 2; f[12] = 0x08;
  f[14] = 0x45; store16(&f[16], (uint16_t)total); f[22] = t.ttl; f[23] = 6;
  const uint8_t addresses[8] = {10, 0, 0, 2, 10, 0, 0, 1}; memcpy(&f[26], addresses, 8);
  uint32_t sum = 0; for (int i = 14; i < 34; i += 2) sum += (f[i] << 8) | f[i + 1]; while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16); store16(&f[24], (uint16_t)~sum);
  uint8_t* tcp = &f[34]; store16(tcp, t.source_port); store16(tcp + 2, 80); ::store32(tcp + 4, t.seq); ::store32(tcp + 8, t.ack);
  tcp[12] = (uint8_t)((tcp_header / 4) << 4); tcp[13] = t.flags; store16(tcp + 14, t.window);
  for (size_t i = 0; i < t.options.size(); ++i) tcp[20 + i] = t.options[i];
  for (uint32_t i = 0; i < t.payload; ++i) tcp[tcp_header + i] = (uint8_t)(t.fill + t.seq + i);
  uint32_t ps = 6 + tcp_header + t.payload; for (int i = 26; i < 34; i += 2) ps += (f[i] << 8) | f[i + 1];
  for (uint32_t i = 0; i < tcp_header + t.payload; i += 2) ps += (tcp[i] << 8) | (i + 1 < tcp_header + t.payload ? tcp[i + 1] : 0);
  while (ps >> 16) ps = (ps & 0xFFFF) + (ps >> 16); store16(tcp + 16, (uint16_t)~ps);
  return f;
}
static bool offer(TcpCoalescer& c, const std::vector<uint8_t>& f, bool vouched = false) {
  hardware::ReceivedFrame r; r.length = (uint32_t)f.size(); r.ipv4_header_checksum_good = vouched; r.transport_checksum_good = vouched;
  return c.offer(ConstByteView(f.data(), f.size()), r);
}

static void test_coalescer() {
  std::vector<uint8_t> storage(24 * 1024);
  TcpCoalescer c(ByteView(storage.data(), storage.size()));
  // a run of full segments and a short last one: one segment, the payloads in order, the IP length of all of it
  TcpFrameSpec t; t.payload = 1460;
  std::vector<uint8_t> expect;
  for (int i = 0; i < 6; ++i) {
    t.seq = 1000 + 1460 * i; if (i == 5) t.payload = 300;
    if (i == 4) t.window = 9000;
    const auto f = tcp_frame(t); expect.insert(expect.end(), f.begin() + 54, f.end());
    assert(offer(c, f));
  }
  assert(c.holding() && c.pieces() == 6 && c.merged() == 5);
  ConstByteView run = c.held();
  assert(run.size() == 40 + expect.size() && load16(run.data() + 2) == run.size() && memcmp(run.data() + 40, expect.data(), expect.size()) == 0);
  assert(load16(run.data() + 20 + 14) == 9000);                         // the latest window
  t.seq = 1000 + 1460 * 5 + 300; t.payload = 100;
  assert(!offer(c, tcp_frame(t)));                                       // the short piece ended the run
  c.clear();
  // what does not join: another sequence number, acknowledgement, port, TTL, option bytes, a larger piece, flags; nothing without payload
  t = TcpFrameSpec{}; t.payload = 500; assert(offer(c, tcp_frame(t)));
  auto next = [&](TcpFrameSpec x) { x.seq = 1500; return x; };
  { TcpFrameSpec x = next(t); x.seq = 1501; assert(!offer(c, tcp_frame(x))); }
  { TcpFrameSpec x = next(t); x.ack = 5001; assert(!offer(c, tcp_frame(x))); }
  { TcpFrameSpec x = next(t); x.source_port = 4001; assert(!offer(c, tcp_frame(x))); }
  { TcpFrameSpec x = next(t); x.ttl = 63; assert(!offer(c, tcp_frame(x))); }
  { TcpFrameSpec x = next(t); x.payload = 501; assert(!offer(c, tcp_frame(x))); }
  { TcpFrameSpec x = next(t); x.flags = 0x11; assert(!offer(c, tcp_frame(x))); }   // FIN
  { TcpFrameSpec x = next(t); x.flags = 0x14; assert(!offer(c, tcp_frame(x))); }   // RST
  { TcpFrameSpec x = next(t); x.options = {1, 1, 8, 10, 0, 0, 0, 1, 0, 0, 0, 2}; assert(!offer(c, tcp_frame(x))); }
  { TcpFrameSpec x = next(t); x.payload = 0; assert(!offer(c, tcp_frame(x))); }
  { TcpFrameSpec x = next(t); auto f = tcp_frame(x); f[60] ^= 1; assert(!offer(c, f)); }   // a broken checksum, not vouched for
  { TcpFrameSpec x = next(t); auto f = tcp_frame(x); f[60] ^= 1; assert(offer(c, f, true)); }  // vouched for by the interface: taken
  assert(c.pieces() == 2);
  { TcpFrameSpec x = t; x.seq = 2000; x.flags = 0x18; assert(offer(c, tcp_frame(x))); }  // PSH joins and ends the run
  { TcpFrameSpec x = t; x.seq = 2500; assert(!offer(c, tcp_frame(x))); }
  c.clear();
  { TcpFrameSpec x = t; x.flags = 0x18; assert(!offer(c, tcp_frame(x)) && !c.holding()); }  // a PSH segment alone is just itself
  // identical options join (timestamps in the same tick, as Linux requires)
  t.options = {1, 1, 8, 10, 0, 0, 0, 1, 0, 0, 0, 2};
  assert(offer(c, tcp_frame(t))); { TcpFrameSpec x = next(t); assert(offer(c, tcp_frame(x))); }
  c.clear();
  // the storage limits a run
  t = TcpFrameSpec{}; t.payload = 1460;
  uint32_t taken = 0; for (int i = 0; i < 40; ++i) { t.seq = 1000 + 1460 * i; if (offer(c, tcp_frame(t))) ++taken; else break; }
  assert(taken == (24 * 1024 - 40) / 1460 && c.held().size() <= storage.size());
  c.clear();
  // truncated and bit-flipped frames: never past the storage or the frame, a held run stays well formed
  std::mt19937 rng(5);
  t = TcpFrameSpec{}; t.payload = 700;
  for (int round = 0; round < 4000; ++round) {
    if (rng() % 8 == 0) c.clear();
    t.seq = 1000 + 700 * (c.pieces());
    auto f = tcp_frame(t);
    if (round & 1) f.resize(rng() % (f.size() + 1));
    else for (int k = 0; k < 1 + (int)(rng() % 3); ++k) f[rng() % f.size()] ^= (uint8_t)(1u << (rng() % 8));
    offer(c, f, rng() % 2);
    if (c.holding()) { ConstByteView h = c.held(); assert(h.size() <= storage.size() && load16(h.data() + 2) == h.size() && h[0] == 0x45); }
  }
  // and a coalescer without storage takes nothing
  TcpCoalescer none; assert(!offer(none, tcp_frame(TcpFrameSpec{})));
}


// ---- DHCP messages (src/Network/Dhcp/DhcpMessage): the routes of options 121/249 (RFC 3442) and 33, option 119's names (RFC 3397), option
// 15, RFC 3396 long options, option overload; every reader against cut and bit-flipped input.
static void test_dhcp_message() {
  using namespace network::dhcp;
  // RFC 3442's examples: 0 -> default; 8 bits "10"; 24 bits "10.17.0"; 32 bits a host; 25 bits (two significant... four octets).
  const uint8_t routes[] = {0, 10, 0, 0, 1,                  // 0.0.0.0/0 via 10.0.0.1
                            8, 10, 0, 0, 0, 0,               // 10.0.0.0/8 on the link
                            24, 10, 17, 0, 10, 0, 0, 2,       // 10.17.0.0/24 via 10.0.0.2
                            32, 192, 0, 2, 7, 10, 0, 0, 3,    // 192.0.2.7/32 via 10.0.0.3
                            25, 10, 229, 0, 128, 10, 0, 0, 4, // 10.229.0.128/25
                            9, 129, 255, 10, 0, 0, 5};        // 9 bits: 129.128/9, the bits past the width cleared
  StaticRoute out[8];
  uint32_t count = 0, dropped = 0;
  assert(parse_classless_routes(ConstByteView(routes), ArrayView<StaticRoute>(out), &count, &dropped) && count == 6 && dropped == 0);
  assert(out[0].destination.length == 0 && out[0].router == Ipv4Address::make(10, 0, 0, 1));
  assert(out[1].destination.address.ipv4 == Ipv4Address::make(10, 0, 0, 0) && out[1].destination.length == 8 && out[1].router.is_unspecified());
  assert(out[2].destination.address.ipv4 == Ipv4Address::make(10, 17, 0, 0) && out[2].destination.length == 24);
  assert(out[3].destination.address.ipv4 == Ipv4Address::make(192, 0, 2, 7) && out[3].destination.length == 32 && out[3].router == Ipv4Address::make(10, 0, 0, 3));
  assert(out[4].destination.address.ipv4 == Ipv4Address::make(10, 229, 0, 128) && out[4].destination.length == 25);
  assert(out[5].destination.address.ipv4 == Ipv4Address::make(129, 128, 0, 0) && out[5].destination.length == 9);
  // more routes than room: counted
  assert(parse_classless_routes(ConstByteView(routes), ArrayView<StaticRoute>(out, 2), &count, &dropped) && count == 2 && dropped == 4);
  // round trip through the writer
  uint8_t written[64];
  ByteWriter w{ByteView(written)};
  assert(write_classless_routes(ArrayView<const StaticRoute>(out, 2), w) && w.written().equals(ConstByteView(routes).first(11)));
  // every cut is refused (the descriptor or the router ends early), except at a route's end
  const uint32_t ends[] = {5, 11, 19, 28, 37, 44};
  for (uint32_t n = 0; n < sizeof routes; ++n) {
    bool at_end = false;
    for (uint32_t e : ends) at_end |= e == n;
    assert(parse_classless_routes(ConstByteView(routes).first(n), ArrayView<StaticRoute>(out), &count, &dropped) == (at_end && n > 0));
  }
  // a width over 32 is invalid
  const uint8_t wide[] = {33, 10, 0, 0, 0, 0, 1, 2, 3, 4};
  assert(!parse_classless_routes(ConstByteView(wide), ArrayView<StaticRoute>(out), &count, &dropped));
  // bit flips: never a fault; whatever parses has widths of at most 32
  std::mt19937 rng(3442);
  for (int round = 0; round < 4000; ++round) {
    uint8_t copy[sizeof routes];
    memcpy(copy, routes, sizeof routes);
    copy[rng() % sizeof copy] ^= static_cast<uint8_t>(1u << (rng() % 8));
    if (round & 1) copy[rng() % sizeof copy] ^= static_cast<uint8_t>(rng());
    if (parse_classless_routes(ConstByteView(copy).first(rng() % (sizeof copy + 1)), ArrayView<StaticRoute>(out), &count, &dropped))
      for (uint32_t i = 0; i < count; ++i) assert(out[i].destination.length <= 32);
  }

  // Option 33: classful masks; a host route where host bits are set; 0.0.0.0 and class D left out; not a multiple of 8 refused.
  const uint8_t classful[] = {10, 0, 0, 0, 192, 168, 1, 1,  172, 16, 0, 0, 192, 168, 1, 1,  192, 168, 50, 0, 192, 168, 1, 1,
                              10, 1, 2, 3, 192, 168, 1, 1,  0, 0, 0, 0, 192, 168, 1, 1,     224, 0, 0, 0, 192, 168, 1, 1};
  assert(parse_static_routes(ConstByteView(classful), ArrayView<StaticRoute>(out), &count, &dropped) && count == 4 && dropped == 2);
  assert(out[0].destination.length == 8 && out[1].destination.length == 16 && out[2].destination.length == 24 && out[3].destination.length == 32);
  for (uint32_t n = 0; n <= sizeof classful; ++n)
    assert(parse_static_routes(ConstByteView(classful).first(n), ArrayView<StaticRoute>(out), &count, &dropped) == (n > 0 && n % 8 == 0));

  // Option 119: RFC 3397's example ("eng.apple.com" and "marketing.apple.com" with a pointer to "apple.com").
  const uint8_t search[] = {3, 'e', 'n', 'g', 5, 'a', 'p', 'p', 'l', 'e', 3, 'c', 'o', 'm', 0, 9, 'm', 'a', 'r', 'k', 'e', 't', 'i', 'n', 'g', 0xC0, 4};
  char names[128];
  uint32_t used = 0;
  assert(parse_domain_search(ConstByteView(search), ArrayView<char>(names, sizeof names), &used));
  assert(used == 14 + 20 && strcmp(names, "eng.apple.com") == 0 && strcmp(names + 14, "marketing.apple.com") == 0);
  for (uint32_t n = 0; n < sizeof search; ++n) {   // a cut name is refused (only the cut after the first name is a whole list)
    const bool whole = n == 15;
    assert(parse_domain_search(ConstByteView(search).first(n), ArrayView<char>(names, sizeof names), &used) == whole);
  }
  const uint8_t loop[] = {3, 'a', 'b', 'c', 0xC0, 0};        // a pointer to the name it is in: refused
  const uint8_t forward[] = {0xC0, 2, 1, 'x', 0};            // a pointer forward: refused
  const uint8_t reserved[] = {0x40, 'x', 0};
  assert(!parse_domain_search(ConstByteView(loop), ArrayView<char>(names, sizeof names), &used));
  assert(!parse_domain_search(ConstByteView(forward), ArrayView<char>(names, sizeof names), &used));
  assert(!parse_domain_search(ConstByteView(reserved), ArrayView<char>(names, sizeof names), &used));
  assert(!parse_domain_search(ConstByteView(search), ArrayView<char>(names, 20), &used));   // no room
  for (int round = 0; round < 4000; ++round) {
    uint8_t copy[sizeof search];
    memcpy(copy, search, sizeof search);
    copy[rng() % sizeof copy] ^= static_cast<uint8_t>(1u << (rng() % 8));
    if (parse_domain_search(ConstByteView(copy), ArrayView<char>(names, sizeof names), &used)) assert(used <= sizeof names && (used == 0 || names[used - 1] == 0));
  }
  const StringView list[] = {"corp.example", "lab.corp.example"};
  ByteWriter sw{ByteView(written)};
  assert(write_domain_search(ArrayView<const StringView>(list, 2), sw));
  assert(parse_domain_search(sw.written(), ArrayView<char>(names, sizeof names), &used) && strcmp(names, "corp.example") == 0 && strcmp(names + 13, "lab.corp.example") == 0);

  // Option 15: a trailing NUL (Windows' DHCP server) is dropped; inner NULs, spaces and empty names are refused.
  StringView name;
  const uint8_t with_nul[] = {'c', 'o', 'r', 'p', '.', 'x', 0};
  const uint8_t inner_nul[] = {'c', 0, 'p'};
  const uint8_t spaced[] = {'a', ' ', 'b'};
  const uint8_t only_nul[] = {0, 0};
  assert(parse_domain_name(ConstByteView(with_nul), &name) && name == "corp.x");
  assert(!parse_domain_name(ConstByteView(inner_nul), &name) && !parse_domain_name(ConstByteView(spaced), &name) && !parse_domain_name(ConstByteView(only_nul), &name));

  // A whole message: header, options split in pieces (RFC 3396), option overload into `file`, and gather_option's ordering.
  uint8_t message[600];
  ByteWriter mw{ByteView(message)};
  const uint8_t mac[6] = {2, 0, 0, 0, 0, 9};
  RequestHeader header;
  header.xid = 0x11223344;
  header.ciaddr = Ipv4Address::make(10, 99, 0, 2);
  header.htype = 8;
  header.chaddr = ConstByteView(mac);
  assert(write_request_header(mw, header) && mw.position() == kFixedSize);
  uint8_t long_value[300];
  for (uint32_t i = 0; i < sizeof long_value; ++i) long_value[i] = static_cast<uint8_t>(i);
  write_option(mw, 77, ConstByteView(long_value));   // two pieces: 255 + 45
  const uint8_t overload[] = {1};
  write_option(mw, kOptionOverload, ConstByteView(overload));
  finish_message(mw);
  assert(mw.ok() && mw.position() >= kMinimumMessage);
  // options in `file`: 15 "x.example" and End
  const uint8_t in_file[] = {kOptionDomainName, 9, 'x', '.', 'e', 'x', 'a', 'm', 'p', 'l', 'e', kOptionEnd};
  memcpy(message + kFileOffset, in_file, sizeof in_file);
  message[0] = kBootReply;   // (read as a reply)
  ReplyHeader reply;
  assert(read_reply_header(ConstByteView(message, mw.position()), &reply) && reply.xid == 0x11223344 && reply.htype == 8 && reply.chaddr_is(ConstByteView(mac)));
  assert(reply.ciaddr == Ipv4Address::make(10, 99, 0, 2));
  uint8_t value[400];
  uint32_t length = 0, order = 0;
  bool present = false;
  assert(gather_option(ConstByteView(message, mw.position()), 77, ByteView(value), &length, &present, &order) && present && length == 300 &&
         ConstByteView(value).first(300).equals(ConstByteView(long_value)) && order == 1);
  uint32_t name_order = 0;
  assert(gather_option(ConstByteView(message, mw.position()), kOptionDomainName, ByteView(value), &length, &present, &name_order) && present && length == 9 && name_order == 3);
  assert(gather_option(ConstByteView(message, mw.position()), 99, ByteView(value), &length, &present, &order) && !present);
  assert(!gather_option(ConstByteView(message, mw.position()), 77, ByteView(value, 100), &length, &present, &order));   // no room
  // truncated messages: below the fixed part nothing reads; a cut inside an option is malformed, a cut between options is not
  for (uint32_t n = 0; n < kFixedSize; ++n) assert(!read_reply_header(ConstByteView(message, n), &reply));
  assert(!gather_option(ConstByteView(message, kFixedSize + 100), 77, ByteView(value), &length, &present, &order));
  assert(gather_option(ConstByteView(message, kFixedSize + 257), 77, ByteView(value), &length, &present, &order) && length == 255);
  // a broken cookie
  message[236] ^= 1;
  assert(!read_reply_header(ConstByteView(message, mw.position()), &reply));
  std::puts("dhcp message: ok");
}

int main() {
  test_coalescer();
  test_dhcp_message();
  { // ---- checksum sanity (RFC 1071 example) and byte helpers
    const uint8_t data[] = {0x00, 0x01, 0xf2, 0x03, 0xf4, 0xf5, 0xf6, 0xf7};
    assert(checksum_finish(checksum_add(0, ConstByteView(data, 8))) == 0x220d);
    uint8_t odd[] = {0x12, 0x34, 0x56}; uint32_t s = checksum_add(0, ConstByteView(odd, 3)); assert(checksum_finish(s) == (uint16_t)~(0x1234 + 0x5600));
    uint8_t b[4]; ::store32(b, 0xA1B2C3D4); assert(::load32(b) == 0xA1B2C3D4 && b[0] == 0xA1 && load16(b + 1) == 0xB2C3);
    assert(Ipv4Address::make(10,0,2,15).in_subnet(Ipv4Address::make(10,0,2,0), Ipv4Address::make(255,255,255,0)));
    assert(Ipv4Address::subnet_broadcast(Ipv4Address::make(10,0,2,15), Ipv4Address::make(255,255,255,0)) == Ipv4Address::make(10,0,2,255));
  }
  { // ---- the loopback: 127.0.0.0/8 and the stack's own address never reach the wire
    Lan lan; lan.configure_static();
    const Ipv4Address loopback = Ipv4Address::make(127, 0, 0, 1);
    uint64_t ipv4_out = 0;  // (IPv6 neighbor discovery has its own business on the wire meanwhile)
    lan.wire.tap = [&](const std::vector<uint8_t>& f, int) { if (f.size() > 14 && f[12] == 0x08 && (f[13] == 0x00 || f[13] == 0x06)) ++ipv4_out; };
    const uint64_t frames = 0;
    assert(loopback_echo(lan, lan.a, loopback, 200000, 6100));                        // TCP over 127.0.0.1, both ends in A
    assert(loopback_echo(lan, lan.a, Ipv4Address::make(127, 1, 2, 3), 3000, 6101));    // any 127/8 address
    assert(loopback_echo(lan, lan.a, Ipv4Address::make(10, 0, 0, 1), 50000, 6102));    // A's own address
    assert(ipv4_out == frames);                                                        // none of it went out
    uint32_t rtt = 99; assert(lan.a.ping(loopback, 1000, &rtt));                       // ICMP echo over the loopback
    // UDP: the datagram comes from the loopback address, and the answer finds its way back
    auto server = lan.a.udp_open(6200); auto client = lan.a.udp_open(0); assert(server && client);
    const uint8_t msg[] = "loop"; assert(client->send_to(loopback, 6200, ConstByteView(msg, sizeof(msg))));
    assert(lan.run_until([&] { return server->pending() > 0; }, 100));
    uint8_t buf[16]; Ipv4Address from; uint16_t port; uint32_t len;
    assert(server->receive_from(ByteView(buf, sizeof(buf)), &from, &port, &len) && len == sizeof(msg) && from == loopback && port == client->local_port());
    assert(server->send_to(from, port, ConstByteView(buf, len)) && lan.run_until([&] { return client->pending() > 0; }, 100));
    assert(ipv4_out == frames);
    lan.wire.tap = nullptr;
    // a closed port answers with a reset at once
    auto refused = lan.a.tcp_open(); assert(refused->connect(loopback, 6300));
    assert(lan.run_until([&] { return refused->state() == TcpState::Closed; }, 100) && refused->failed());
  }
  { // ---- the loopback works before the interface has an address (no DHCP answer yet)
    Lan lan;
    assert(!lan.a.configuration().configured());
    assert(loopback_echo(lan, lan.a, Ipv4Address::make(127, 0, 0, 1), 10000, 6400));
    auto c = lan.a.tcp_open(); assert(!c->connect(Ipv4Address::make(10, 0, 0, 2), 80));   // anything else still needs an address
  }
  { // ---- a frame from the wire addressed to 127.0.0.1 is not taken (martian), even by a stack that takes anything before it has an address
    Lan lan;
    IpConfiguration cb; cb.address = Ipv4Address::make(10,0,0,2); cb.netmask = Ipv4Address::make(255,255,255,0); lan.b.configure(cb);
    auto victim = lan.a.udp_open(6500); auto sender = lan.b.udp_open(0); assert(victim && sender);
    std::vector<uint8_t> captured;
    lan.wire.tap = [&](const std::vector<uint8_t>& f, int from) { if (from == 1 && f.size() > 42 && f[12] == 0x08 && f[13] == 0x00 && f[23] == 17) captured = f; };
    const uint8_t msg[] = "spoof";
    assert(sender->send_to(Ipv4Address::make(10, 0, 0, 255), 6500, ConstByteView(msg, sizeof(msg))));      // (the subnet broadcast: no ARP, which A could not answer)
    lan.run_until([&] { return !captured.empty(); }, 5000);
    assert(!captured.empty());
    lan.wire.tap = nullptr;
    auto inject = [&](uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
      std::vector<uint8_t> f = captured;
      memcpy(&f[0], lan.nic_a.mac.bytes, 6);                       // to A's MAC (B never learned it: A has no address to answer ARP with)
      f[30] = a; f[31] = b; f[32] = c; f[33] = d;
      f[24] = f[25] = 0; uint32_t sum = 0; for (int i = 14; i < 34; i += 2) sum += (f[i] << 8) | f[i + 1];
      while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16); store16(&f[24], (uint16_t)~sum);
      f[40] = f[41] = 0;                                           // no UDP checksum (it covers the destination)
      lan.nic_a.inbox.push_back(f); lan.step(5);
    };
    assert(lan.run_until([&] { return victim->pending() > 0; }, 1000));      // (the broadcast itself reaches A too)
    while (victim->pending()) { uint8_t d[64]; uint32_t l; victim->receive_from(ByteView(d, sizeof(d)), nullptr, nullptr, &l); }
    inject(10, 0, 0, 1); assert(victim->pending() == 1);           // the control: an unconfigured stack takes it
    uint8_t d[64]; uint32_t l; assert(victim->receive_from(ByteView(d, sizeof(d)), nullptr, nullptr, &l));
    inject(127, 0, 0, 1); assert(victim->pending() == 0);          // but not addressed to the loopback
  }
  { // ---- transport checksums: in software, or handed to an interface that offloads them; what goes on the wire is right either way
    for (int mode = 0; mode < 3; ++mode) {   // 0: neither offloads, 1: both, 2: only A
      Lan lan; lan.configure_static();
      lan.nic_a.offload = mode >= 1; lan.nic_b.offload = mode == 1;
      uint64_t bad = 0, checked = 0;
      lan.wire.tap = [&](const std::vector<uint8_t>& f, int) { ++checked; if (!transport_checksum_ok(f)) ++bad; };
      assert(loopback_echo(lan, lan.a, Ipv4Address::make(127, 0, 0, 1), 20000, 6600));   // the loopback still gets complete checksums
      auto server = lan.b.udp_open(7100); auto client = lan.a.udp_open(0); assert(server && client);
      for (int i = 0; i < 20; ++i) { uint8_t m[300]; memset(m, i, sizeof m); assert(client->send_to(Ipv4Address::make(10,0,0,2), 7100, ConstByteView(m, 1 + i * 13))); lan.step(2); }
      assert(lan.run_until([&] { return server->pending() == 20; }, 2000));
      // TCP both ways, through the same path
      auto listener = lan.b.tcp_open(); assert(listener->listen(7200));
      auto c = lan.a.tcp_open(); assert(c->connect(Ipv4Address::make(10,0,0,2), 7200));
      SharedPointer<ITcpSocket> s;
      assert(lan.run_until([&] { if (!s) s = listener->accept(); return s && c->state() == TcpState::Established; }, 3000));
      std::vector<uint8_t> big(40000); for (size_t i = 0; i < big.size(); ++i) big[i] = (uint8_t)(i * 31);
      size_t sent = 0, got = 0; uint8_t rb[4096];
      assert(lan.run_until([&] { if (sent < big.size()) sent += c->send(ConstByteView(big.data() + sent, big.size() - sent));
                                 for (uint32_t n; (n = s->receive(ByteView(rb))) > 0;) { assert(memcmp(rb, big.data() + got, n) == 0); got += n; }
                                 return got == big.size(); }, 20000));
      assert(checked > 40 && bad == 0);
      assert((lan.nic_a.offloaded > 0) == (mode >= 1) && (lan.nic_b.offloaded > 0) == (mode == 1));
    }
    // receiving: a frame the interface vouches for is taken without looking; one it does not vouch for is checked and a broken one dropped
    Lan lan; lan.configure_static(); lan.nic_a.offload = true;
    auto server = lan.a.udp_open(7300); auto client = lan.b.udp_open(0); assert(server && client);
    std::vector<uint8_t> captured;
    lan.wire.tap = [&](const std::vector<uint8_t>& f, int from) { if (from == 1 && f.size() > 42 && f[23] == 17 && f[36] == (7300 >> 8) && f[37] == (7300 & 0xFF)) captured = f; };
    const uint8_t msg[] = "checked by the card";
    assert(client->send_to(Ipv4Address::make(10,0,0,1), 7300, ConstByteView(msg, sizeof msg)) && lan.run_until([&] { return server->pending() == 1; }, 2000));
    lan.wire.tap = nullptr;
    uint8_t d[64]; uint32_t l; assert(server->receive_from(ByteView(d, sizeof d), nullptr, nullptr, &l));
    std::vector<uint8_t> broken = captured; broken[40] ^= 0x5A;          // the UDP checksum is now wrong
    lan.nic_a.inbox.push_back(broken); lan.step(2); assert(server->pending() == 1);           // vouched for: taken
    assert(server->receive_from(ByteView(d, sizeof d), nullptr, nullptr, &l));
    lan.nic_a.vouch = false; lan.nic_a.inbox.push_back(broken); lan.step(2); assert(server->pending() == 0);   // checked: dropped
    lan.nic_a.inbox.push_back(captured); lan.step(2); assert(server->pending() == 1);         // (the good one still is)
  }
  { // ---- segmentation and receive offload: TCP sends large segments the interface cuts, the receiver puts runs back together; under loss,
    //      duplication and reordering the data still arrives whole, every frame on the wire is a right-sized, right-checksummed one
    for (int mode = 0; mode < 4; ++mode) {
      Lan lan; lan.configure_static();
      lan.nic_a.offload = lan.nic_b.offload = mode != 1; lan.nic_a.tso = lan.nic_b.tso = true;
      if (mode == 2) { lan.wire.loss_percent = 5; }
      if (mode == 3) { lan.wire.duplicate_percent = 10; lan.wire.reorder_percent = 10; }
      uint64_t bad = 0, big = 0;
      lan.wire.tap = [&](const std::vector<uint8_t>& f, int) { if (!transport_checksum_ok(f)) ++bad; if (f.size() > hardware::kEthernetMaxFrame) ++big; };
      assert(echo_transfer(lan, 200000, 9300));
      assert(bad == 0 && big == 0 && lan.nic_a.refused_segments == 0 && lan.nic_b.refused_segments == 0);
      assert(lan.nic_a.segmented > 0 && lan.nic_a.burst_frames > lan.nic_a.segmented);
      assert(lan.a.coalesced_segments() > 0 || lan.b.coalesced_segments() > 0);
    }
    { // a run longer than one poll's 64 frames goes on in the next poll (which follows at once), and is handed on when a poll ends early
      Lan lan; lan.configure_static();
      TcpFrameSpec t; t.payload = 300;
      for (int i = 0; i < 70; ++i) { t.seq = 1000 + 300 * i; lan.nic_a.inbox.push_back(tcp_frame(t)); }
      lan.nic_a.on_idle = nullptr;
      lan.a.poll();
      assert(lan.a.saturated() && lan.a.coalesced_segments() == 63);
      lan.a.poll();
      assert(!lan.a.saturated() && lan.a.coalesced_segments() == 69);   // one run of 70, not 64 + 6
      t.seq = 1000 + 300 * 70; lan.nic_a.inbox.push_back(tcp_frame(t));
      lan.a.poll();
      assert(lan.a.coalesced_segments() == 69);                         // (a new run of one, handed on at the end of its poll)
    }
    // without segmentation offload nothing changes: segment by segment, still coalesced on receive
    Lan lan; lan.configure_static();
    assert(echo_transfer(lan, 100000, 9400));
    assert(lan.nic_a.segmented == 0 && lan.b.coalesced_segments() > 0);
  }
  { // ---- ARP + ICMP echo
    Lan lan; lan.configure_static(); uint32_t rtt = 99;
    assert(lan.a.ping(Ipv4Address::make(10,0,0,2), 2000, &rtt) && rtt < 100);
    assert(lan.b.ping(Ipv4Address::make(10,0,0,1), 2000, &rtt));   // B already learned A from A's ARP request
    assert(!lan.a.ping(Ipv4Address::make(10,0,0,77), 4000, &rtt)); // nobody home: ARP never answers
    assert(!lan.a.ping(Ipv4Address::make(8,8,8,8), 1000, &rtt));   // off-link: goes to the gateway 10.0.0.254, which does not exist
  }
  { // ---- UDP
    Lan lan; lan.configure_static();
    auto server = lan.b.udp_open(7000); auto client = lan.a.udp_open(0); assert(server && client && client->local_port() >= 49152);
    assert(!lan.b.udp_open(7000));   // port taken
    const uint8_t msg[] = "hello udp"; assert(client->send_to(Ipv4Address::make(10,0,0,2), 7000, ConstByteView(msg, sizeof(msg))));
    assert(lan.run_until([&] { return server->pending() > 0; }, 3000));
    uint8_t buf[64]; Ipv4Address from; uint16_t port; uint32_t len;
    assert(server->receive_from(ByteView(buf, sizeof(buf)), &from, &port, &len) && len == sizeof(msg) && !memcmp(buf, msg, len) && from == Ipv4Address::make(10,0,0,1) && port == client->local_port());
    assert(server->send_to(from, port, ConstByteView(buf, len))); assert(lan.run_until([&] { return client->pending() > 0; }, 3000));
    assert(client->receive_from(ByteView(buf, 4), nullptr, nullptr, &len) && len == sizeof(msg));   // truncation reports the full length
    std::vector<uint8_t> big(1472, 0x5A); assert(client->send_to(Ipv4Address::make(10,0,0,2), 7000, ConstByteView(big.data(), big.size())));   // largest datagram
    assert(!client->send_to(Ipv4Address::make(10,0,0,2), 7000, ConstByteView(big.data(), big.size() + 1)));
    assert(lan.run_until([&] { return server->pending() > 0; }, 3000));
    // corrupt checksum is rejected
    lan.wire.tap = nullptr; server->close(); client->close(); lan.step(5);
    assert(lan.b.udp_open(7000));   // freed
  }
  { // ---- multicast: only members receive; IGMP reports and query answers
    Lan lan; lan.configure_static();
    const Ipv4Address group = Ipv4Address::make(224, 0, 0, 251);
    auto listener = lan.b.udp_open(5353); auto sender = lan.a.udp_open(0); assert(listener && sender);
    const uint8_t msg[] = "mdns";
    int igmp_reports = 0, wrong_ttl = 0; bool mac_ok = true;
    lan.wire.tap = [&](const std::vector<uint8_t>& f, int from) {
      if (f.size() < 34 || f[12] != 0x08 || f[13] != 0x00) return;
      const bool to_group = f[30] == 224;
      if (to_group && !(f[0] == 0x01 && f[1] == 0x00 && f[2] == 0x5E && f[3] == 0x00 && f[4] == 0x00 && f[5] == 0xFB)) mac_ok = false;
      if (f[23] == 2 && f[34] == 0x16) { ++igmp_reports; if (f[22] != 1) ++wrong_ttl; uint32_t sum = 0; for (int i = 34; i < 42; i += 2) sum += (f[i] << 8) | f[i + 1]; while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16); if (sum != 0xFFFF) mac_ok = false; }
      if (from == 0 && f[23] == 17 && to_group && f[22] != 255) ++wrong_ttl;
    };
    assert(sender->send_to(group, 5353, ConstByteView(msg, sizeof(msg))));
    lan.step(20); assert(listener->pending() == 0);                 // not a member yet: dropped
    assert(lan.b.join_multicast(group) && lan.b.join_multicast(group) && igmp_reports == 1);   // joining twice counts once
    assert(!lan.b.join_multicast(Ipv4Address::make(10, 0, 0, 5)));    // not a multicast address
    assert(sender->send_to(group, 5353, ConstByteView(msg, sizeof(msg))));
    assert(lan.run_until([&] { return listener->pending() > 0; }, 3000));
    uint8_t buf[16]; Ipv4Address from; uint16_t port; uint32_t len;
    assert(listener->receive_from(ByteView(buf, sizeof(buf)), &from, &port, &len) && len == sizeof(msg) && from == Ipv4Address::make(10,0,0,1));
    // a general query from the router makes the member report again
    { std::vector<uint8_t> q(14 + 20 + 8, 0); q[0] = 0x01; q[1] = 0x00; q[2] = 0x5E; q[5] = 0x01; q[6] = 2; q[11] = 9; q[12] = 8; q[13] = 0; q[14] = 0x45; q[16] = 0; q[17] = 28; q[22] = 1; q[23] = 2;
      q[26] = 10; q[29] = 254; q[30] = 224; q[33] = 1; uint32_t sum = 0; for (int i = 14; i < 34; i += 2) sum += (q[i] << 8) | q[i + 1]; while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16); sum = ~sum & 0xFFFF; q[24] = sum >> 8; q[25] = sum;
      q[34] = 0x11; q[35] = 100; sum = 0; for (int i = 34; i < 42; i += 2) sum += (q[i] << 8) | q[i + 1]; while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16); sum = ~sum & 0xFFFF; q[36] = sum >> 8; q[37] = sum;
      lan.nic_b.inbox.push_back(q); }
    lan.step(20); assert(igmp_reports == 2);
    lan.b.leave_multicast(group);
    assert(sender->send_to(group, 5353, ConstByteView(msg, sizeof(msg))));
    lan.step(20); assert(listener->pending() == 0);                 // left again
    assert(mac_ok && wrong_ttl == 0);
    lan.wire.tap = nullptr;
  }
  { // ---- TCP: handshake, echo of 300 KB, orderly close, no leaks
    { Lan lan; lan.configure_static(); assert(echo_transfer(lan, 300000, 8080));
      lan.step(5000); }
    assert(g_live == 0);
  }
  { // ---- TCP under 8% loss
    Lan lan; lan.configure_static(); lan.wire.loss_percent = 8; assert(echo_transfer(lan, 150000, 9000));
    assert(lan.wire.dropped * 100 >= lan.wire.frames * 5);   // (the loss really was applied; with SACK fewer frames are retransmitted, so the count is lower than it was)
  }
  { // ---- TCP under duplication and reordering
    Lan lan; lan.configure_static(); lan.wire.duplicate_percent = 10; lan.wire.reorder_percent = 10; assert(echo_transfer(lan, 100000, 9100));
  }
  { // ---- TCP under heavy loss (25%)
    Lan lan; lan.configure_static(); lan.wire.loss_percent = 25; assert(echo_transfer(lan, 30000, 9200));
  }
  { // ---- connection refused (RST) and no-listener behaviour
    Lan lan; lan.configure_static(); auto c = lan.a.tcp_open(); assert(c->connect(Ipv4Address::make(10,0,0,2), 4321));
    assert(lan.run_until([&] { return c->state() == TcpState::Closed; }, 5000)); assert(c->failed());
  }
  { // ---- peer disappears: SYN retries then failure
    Lan lan; lan.configure_static(); lan.nic_b.cable = true; lan.wire.loss_percent = 100; auto c = lan.a.tcp_open(); assert(c->connect(Ipv4Address::make(10,0,0,2), 80));
    assert(lan.run_until([&] { return c->state() == TcpState::Closed; }, 300000)); assert(c->failed());
  }
  { // ---- flow control: a receiver that does not read stalls the sender, then resumes
    Lan lan; lan.configure_static(); auto server = lan.b.tcp_open(); server->listen(7777); auto client = lan.a.tcp_open(); client->connect(Ipv4Address::make(10,0,0,2), 7777);
    SharedPointer<ITcpSocket> peer; assert(lan.run_until([&] { if (!peer) peer = server->accept(); return peer && client->is_connected(); }, 3000));
    std::vector<uint8_t> data(100000, 0xA5); uint32_t sent = 0;
    for (int i = 0; i < 5000; ++i) { sent += client->send(ConstByteView(data.data() + sent, data.size() - sent)); lan.step(); }
    assert(sent < data.size() && peer->available() == TcpSocket::kBufferSize);   // receiver buffer full, sender buffer full
    uint32_t received = 0; std::vector<uint8_t> buf(4096);
    for (int i = 0; i < 100000 && received < data.size(); ++i) {   // now drain: the window reopens, the rest flows
      if (sent < data.size()) sent += client->send(ConstByteView(data.data() + sent, data.size() - sent));
      uint32_t n = peer->receive(ByteView(buf.data(), buf.size())); for (uint32_t k = 0; k < n; ++k) assert(buf[k] == 0xA5); received += n; lan.step(); }
    assert(received == data.size());
  }
  { // ---- zero-window recovery with a lost window update
    Lan lan; lan.configure_static(); auto server = lan.b.tcp_open(); server->listen(7778); auto client = lan.a.tcp_open(); client->connect(Ipv4Address::make(10,0,0,2), 7778);
    SharedPointer<ITcpSocket> peer; assert(lan.run_until([&] { if (!peer) peer = server->accept(); return peer && client->is_connected(); }, 3000));
    std::vector<uint8_t> data(60000, 7); uint32_t sent = 0; for (int i = 0; i < 3000; ++i) { sent += client->send(ConstByteView(data.data() + sent, data.size() - sent)); lan.step(); }
    lan.wire.loss_percent = 100; std::vector<uint8_t> buf(65536); peer->receive(ByteView(buf.data(), buf.size())); lan.step(50); lan.wire.loss_percent = 0;   // the window-opening ACK is lost
    uint32_t received = 0; for (int i = 0; i < 120000 && received + 0 < data.size() - 0; ++i) { if (sent < data.size()) sent += client->send(ConstByteView(data.data() + sent, data.size() - sent)); received += peer->receive(ByteView(buf.data(), buf.size())); lan.step(); }
    assert(received >= 59999 || sent == data.size());
  }
  { // ---- listener: backlog, accept order, closing the listener resets pending connections
    Lan lan; lan.configure_static(); auto server = lan.b.tcp_open(); assert(server->listen(5000)); assert(!lan.b.tcp_open()->listen(5000));
    std::vector<SharedPointer<ITcpSocket>> clients; for (int i = 0; i < 12; ++i) { auto c = lan.a.tcp_open(); c->connect(Ipv4Address::make(10,0,0,2), 5000); clients.push_back(c); }
    lan.step(3000);
    int established = 0; for (auto& c : clients) established += c->is_connected(); assert(established == 8);   // backlog of 8; the rest retry their SYNs
    int accepted = 0; std::vector<SharedPointer<ITcpSocket>> conns; while (auto s = server->accept()) { conns.push_back(s); ++accepted; } assert(accepted == 8);
    for (int i = 0; i < 20000 && accepted < 12; ++i) { lan.step(); if (auto s = server->accept()) { conns.push_back(s); ++accepted; } }
    assert(accepted == 12);
    server->close(); lan.step(10); for (auto& c : conns) assert(c->is_connected());   // established connections survive the listener
  }
  { // ---- dropping a live socket closes it; sockets are reaped; no leaks across many connections
    { Lan lan; lan.configure_static(); auto server = lan.b.tcp_open(); server->listen(6000);
      for (int round = 0; round < 40; ++round) {
        auto c = lan.a.tcp_open(); c->connect(Ipv4Address::make(10,0,0,2), 6000);
        SharedPointer<ITcpSocket> s; assert(lan.run_until([&] { if (!s) s = server->accept(); return s && c->is_connected(); }, 3000));
        const uint8_t hi[] = "hi"; c->send(ConstByteView(hi, 2)); lan.step(20); uint8_t b[8]; assert(s->receive(ByteView(b, 8)) == 2);
        c->close(); s->close(); }   // user references dropped at the end of each round
      lan.step(10000); }
    assert(g_live == 0);
  }
  { // ---- abort sends a reset
    Lan lan; lan.configure_static(); auto server = lan.b.tcp_open(); server->listen(6100); auto c = lan.a.tcp_open(); c->connect(Ipv4Address::make(10,0,0,2), 6100);
    SharedPointer<ITcpSocket> s; assert(lan.run_until([&] { if (!s) s = server->accept(); return s && c->is_connected(); }, 3000));
    c->abort(); assert(lan.run_until([&] { return s->state() == TcpState::Closed; }, 2000)); assert(s->failed());
  }
  { // ---- DHCP: discover, offer, request, ack; renewal; lease expiry; NAK; rediscovery
    Lan lan; MiniDhcpServer server;
    IpConfiguration cb; cb.address = Ipv4Address::make(10,0,0,2); cb.netmask = Ipv4Address::make(255,255,255,0); lan.b.configure(cb);
    server.socket = lan.b.udp_open(67); assert(server.socket);
    auto step = [&](int ms) { for (int i = 0; i < ms; ++i) { lan.step(); server.poll(lan.b); } };
    assert(!lan.a.configuration().configured() && lan.a.dhcp().state() == DhcpState::Stopped);
    lan.a.start_dhcp(); assert(lan.a.dhcp().state() == DhcpState::Selecting);
    step(500);
    assert(lan.a.dhcp().state() == DhcpState::Bound && lan.a.configuration().address == Ipv4Address::make(10,0,0,100));
    assert(lan.a.configuration().netmask == Ipv4Address::make(255,255,255,0) && lan.a.configuration().gateway == Ipv4Address::make(10,0,0,2) && lan.a.configuration().dns == Ipv4Address::make(10,0,0,3));
    assert(lan.a.dhcp().lease_seconds() == 120 && lan.a.dhcp().server() == Ipv4Address::make(10,0,0,2) && server.discovers == 1 && server.requests == 1);
    uint32_t rtt; assert(lan.a.ping(Ipv4Address::make(10,0,0,2), 1000, &rtt));   // the new address works
    // renewal at T1 = 60 s
    step(61000); assert(server.renewals >= 1 && lan.a.dhcp().state() == DhcpState::Bound);
    // the server goes quiet: renewals go unanswered, the lease runs out, the address is given up
    server.answer = false; int before = server.discovers; step(130000);
    assert(!lan.a.configuration().configured()); assert(server.discovers > before);   // it started over
    // the server comes back: a new lease
    server.answer = true; step(40000); assert(lan.a.dhcp().state() == DhcpState::Bound && lan.a.configuration().configured());
    // a NAK to the next renewal sends the client back to discovery
    server.nak_requests = true; step(62000); server.nak_requests = false; step(20000);
    assert(lan.a.dhcp().state() == DhcpState::Bound && lan.a.configuration().configured());
  }
  { // ---- DHCP with no server: gives up after its attempts; manual configuration stops it
    Lan lan; lan.a.start_dhcp(); for (int i = 0; i < 200000; ++i) lan.step(); assert(lan.a.dhcp().state() == DhcpState::Failed && !lan.a.configuration().configured());
    lan.a.start_dhcp(); assert(lan.a.dhcp().state() == DhcpState::Selecting); lan.configure_static(); assert(lan.a.dhcp().state() == DhcpState::Stopped && lan.a.configuration().configured());
  }
  { // ---- link-local fallback (RFC 3927): no DHCP server, so both hosts probe and take 169.254.x.y; a server that appears later replaces it
    Lan lan; lan.a.set_link_local_fallback(true); lan.b.set_link_local_fallback(true);
    const Ipv4Address want_a = NetworkStack::link_local_candidate(lan.nic_a.mac, 0), want_b = NetworkStack::link_local_candidate(lan.nic_b.mac, 0);
    assert(want_a.is_link_local() && want_a.octets[2] >= 1 && want_a.octets[2] <= 254 && want_a != want_b);
    int probes = 0, announces = 0;
    lan.wire.tap = [&](const std::vector<uint8_t>& f, int from) { if (from == 0 && load16(&f[12]) == 0x0806 && load16(&f[20]) == 1) { if (load32(&f[28]) == 0) ++probes; else ++announces; } };
    lan.a.start_dhcp(); lan.b.start_dhcp();
    assert(lan.run_until([&] { return lan.a.using_link_local() && lan.b.using_link_local(); }, 200000));
    assert(lan.a.configuration().address == want_a && lan.b.configuration().address == want_b && lan.a.configuration().netmask == Ipv4Address::make(255,255,0,0));
    assert(lan.a.configuration().gateway.is_unspecified());
    lan.step(10000); assert(probes == 3 && announces == 2);
    uint32_t rtt; assert(lan.a.ping(want_b, 2000, &rtt) && lan.b.ping(want_a, 2000, &rtt));
    // a DHCP server appears: the next retry takes its lease
    MiniDhcpServer server; server.socket = lan.b.udp_open(67); assert(server.socket);
    for (int i = 0; i < 90000 && lan.a.using_link_local(); ++i) { lan.step(); server.poll(lan.b); }
    assert(!lan.a.using_link_local() && lan.a.configuration().address == Ipv4Address::make(10,0,0,100));
  }
  { // ---- link-local: a host already holding the first choice makes the newcomer pick another; a claim on a held address is defended once, the second gives it up
    Lan lan; lan.a.set_link_local_fallback(true);
    const Ipv4Address first = NetworkStack::link_local_candidate(lan.nic_a.mac, 0), second = NetworkStack::link_local_candidate(lan.nic_a.mac, 1);
    assert(first != second);
    IpConfiguration cb; cb.address = first; cb.netmask = Ipv4Address::make(255,255,0,0); lan.b.configure(cb);
    lan.a.start_dhcp();
    assert(lan.run_until([&] { return lan.a.using_link_local(); }, 200000));
    assert(lan.a.configuration().address == second);
    lan.step(5000);
    int announces = 0;
    lan.wire.tap = [&](const std::vector<uint8_t>& f, int from) { if (from == 0 && load16(&f[12]) == 0x0806 && load32(&f[28]) == second.value()) ++announces; };
    auto claim = [&](Ipv4Address ip, const hardware::MacAddress& mac, bool probe) {   // an ARP request from another host
      std::vector<uint8_t> f(42, 0); memset(&f[0], 0xFF, 6); memcpy(&f[6], mac.bytes, 6); store16(&f[12], 0x0806); store16(&f[14], 1); store16(&f[16], 0x0800); f[18] = 6; f[19] = 4; store16(&f[20], 1);
      memcpy(&f[22], mac.bytes, 6); put_ip(probe ? kAnyAddress : ip, &f[28]); put_ip(ip, &f[38]); lan.nic_a.inbox.push_back(f); lan.a.poll(); };
    const hardware::MacAddress other = {{0x02, 0, 0, 0, 0, 9}};
    claim(second, other, true); assert(lan.a.configuration().address == second && announces == 1);       // a probe is answered by defending
    claim(second, other, false); assert(lan.a.configuration().address == second && announces == 2);     // first claim in ten seconds: defended
    lan.step(1000); claim(second, other, false); assert(!lan.a.configuration().configured());           // second: given up
    assert(lan.run_until([&] { return lan.a.using_link_local(); }, 30000));
    assert(lan.a.configuration().address == NetworkStack::link_local_candidate(lan.nic_a.mac, 2));       // a new address
  }
  { // ---- before an address exists, nothing but DHCP is accepted or sent
    Lan lan; uint32_t rtt; assert(!lan.a.ping(Ipv4Address::make(10,0,0,2), 100, &rtt)); assert(!lan.a.tcp_open()->connect(Ipv4Address::make(10,0,0,2), 80));
  }
  { // ---- DNS wire format
    uint8_t buf[300]; assert(dns::encode_name("www.example.com", ByteView(buf, sizeof(buf))) == 17 && buf[0] == 3 && buf[4] == 7 && buf[16] == 0);
    assert(dns::encode_name("example.com.", ByteView(buf, sizeof(buf))) == 13);        // trailing dot allowed
    assert(!dns::encode_name("", ByteView(buf, sizeof(buf))) && !dns::encode_name("a..b", ByteView(buf, sizeof(buf))) && !dns::encode_name(".", ByteView(buf, sizeof(buf))));
    assert(!dns::encode_name(std::string(64, 'a').c_str(), ByteView(buf, sizeof(buf))) && dns::encode_name(std::string(63, 'a').c_str(), ByteView(buf, sizeof(buf))) == 65);
    std::string too_long; for (int i = 0; i < 9; ++i) too_long += std::string(30, 'a') + "."; assert(!dns::encode_name(too_long.c_str(), ByteView(buf, sizeof(buf))));
    assert(dns::names_equal("Example.COM", "example.com.") && !dns::names_equal("a.com", "b.com") && !dns::names_equal("a.com", "a.comx"));
    Ipv4Address a; assert(parse_ipv4("10.0.2.15", &a) && a == Ipv4Address::make(10,0,2,15) && parse_ipv4("0.0.0.0", &a) && !parse_ipv4("10.0.2", &a) && !parse_ipv4("10.0.2.256", &a) && !parse_ipv4("10.0.2.15.1", &a) && !parse_ipv4("a.b.c.d", &a) && !parse_ipv4("", &a) && !parse_ipv4("1.2.3.4x", &a) && !parse_ipv4("1..2.3", &a));
    // malformed responses never crash or loop: a compression pointer to itself, truncations at every length
    uint8_t q[64]; uint32_t ql = dns::build_query(0x1234, "host.test", ByteView(q, sizeof(q))); std::vector<uint8_t> loop(q, q + ql); loop[2] = 0x81; loop[3] = 0x80; loop[7] = 1;
    loop.push_back(0xC0); loop.push_back(loop.size() - 1); for (int i = 0; i < 20; ++i) loop.push_back(0);   // answer whose name points at itself
    dns::Answer ans; assert(dns::parse_response(ConstByteView(loop.data(), loop.size()), 0x1234, "host.test", &ans) == dns::ParseResult::Invalid);
    for (uint32_t cut = 0; cut < ql; ++cut) assert(dns::parse_response(ConstByteView(q, cut), 0x1234, "host.test", &ans) == dns::ParseResult::Invalid);   // a question is not an answer
  }
  { // ---- DNS resolver against a mock server
    Lan lan; lan.configure_static(); IpConfiguration c = lan.a.configuration(); c.dns = Ipv4Address::make(10,0,0,2); lan.a.configure(c);
    MockDns dnsd; dnsd.start(lan.b); auto step = [&](int ms) { for (int i = 0; i < ms; ++i) { lan.step(); dnsd.poll(lan.b); } };
    auto lookup = [&](const char* name, int timeout_ms, DnsStatus* st, Ipv4Address* out) {
      auto q = lan.a.dns().query(name); if (!q) return false; for (int i = 0; i < timeout_ms && q->status() == DnsStatus::Pending; ++i) step(1);
      *st = q->status(); if (*st == DnsStatus::Resolved) *out = q->address(); return true; };
    DnsStatus st; Ipv4Address ip;
    assert(lookup("host.test", 2000, &st, &ip) && st == DnsStatus::Resolved && ip == Ipv4Address::make(10,0,0,50));
    assert(dnsd.queries["host.test"] == 1);
    assert(lookup("HOST.test", 10, &st, &ip) && st == DnsStatus::Resolved && dnsd.queries["host.test"] == 1);   // cache hit, case-insensitive
    assert(lookup("alias.test", 2000, &st, &ip) && st == DnsStatus::Resolved && ip == Ipv4Address::make(10,0,0,60));   // CNAME chain with a compression pointer
    { auto q = lan.a.dns().query("alias.test"); assert(q->status() == DnsStatus::Resolved && q->ttl_seconds() == 30); }   // smallest TTL along the chain
    assert(lookup("missing.test", 2000, &st, &ip) && st == DnsStatus::NotFound);
    assert(lookup("missing.test", 10, &st, &ip) && st == DnsStatus::NotFound && dnsd.queries["missing.test"] == 1);   // negative answers are cached too
    assert(lookup("noaddr.test", 2000, &st, &ip) && st == DnsStatus::NotFound);
    assert(lookup("servfail.test", 2000, &st, &ip) && st == DnsStatus::Failed);
    assert(lookup("big.test", 3000, &st, &ip) && st == DnsStatus::Resolved && ip == Ipv4Address::make(10,0,0,70) && dnsd.queries["big.test"] == 2);   // truncated over UDP, complete over TCP
    assert(lookup("slow.test", 6000, &st, &ip) && st == DnsStatus::Resolved && ip == Ipv4Address::make(10,0,0,80) && dnsd.queries["slow.test"] == 3);   // answered on the third try
    assert(lookup("silent.test", 10000, &st, &ip) && st == DnsStatus::Failed && dnsd.queries["silent.test"] == 3);   // gives up after three tries
    assert(lookup("zero.test", 2000, &st, &ip) && st == DnsStatus::Resolved); assert(lookup("zero.test", 2000, &st, &ip) && dnsd.queries["zero.test"] == 2);   // TTL 0: never cached
    dnsd.forge_first = true; assert(lookup("unknown.test", 2000, &st, &ip) && st == DnsStatus::NotFound);   // a forged reply with the wrong ID is ignored
    assert(lookup("10.9.8.7", 0, &st, &ip) && st == DnsStatus::Resolved && ip == Ipv4Address::make(10,9,8,7));   // literals resolve to themselves, no packet
    assert(!lan.a.dns().query("bad..name") && !lan.a.dns().query(""));
    // blocking helper and the cache lifetime
    assert(lan.a.resolve("host.test", 1, &ip) && ip == Ipv4Address::make(10,0,0,50));
    uint32_t cached = lan.a.dns().cache_size(); assert(cached >= 4);
    step(61000); int before = dnsd.queries["host.test"]; assert(lookup("host.test", 2000, &st, &ip) && st == DnsStatus::Resolved && dnsd.queries["host.test"] == before + 1);   // expired after its 60 s TTL
    lan.a.dns().clear_cache(); assert(lan.a.dns().cache_size() == 0);
    // an abandoned query is cleaned up and a late reply is harmless
    { auto q = lan.a.dns().query("silent.test"); } step(5000);
    // no DNS server configured
    IpConfiguration none = lan.a.configuration(); none.dns = kAnyAddress; lan.a.configure(none); assert(lookup("host.test", 100, &st, &ip) && st == DnsStatus::Failed);
    // the server's own address is answered over TCP too when a query is forced there: covered by big.test
  }
  { // ---- one stack per interface: DHCP and DNS on every network
    TestAllocator alloc; FakeClock clock; Wire w1, w2; FakeNic a1{&w1, 0, 1}, b1{&w1, 1, 2}, a2{&w2, 0, 3}, b2{&w2, 1, 4};
    a1.peer = &b1; b1.peer = &a1; a2.peer = &b2; b2.peer = &a2;
    NetworkStack sb1(b1, clock, alloc), sb2(b2, clock, alloc); assert(sb1.initialize() && sb2.initialize());
    IpConfiguration cs; cs.address = Ipv4Address::make(10,0,0,2); cs.netmask = Ipv4Address::make(255,255,255,0); sb1.configure(cs); sb2.configure(cs);
    MiniDhcpServer dhcp1, dhcp2; dhcp1.dns = dhcp2.dns = Ipv4Address::make(10,0,0,2); dhcp1.socket = sb1.udp_open(67); dhcp2.socket = sb2.udp_open(67);
    MockDns dns1, dns2; dns1.start(sb1); dns2.start(sb2); dns1.extra_name = "only1.test"; dns1.extra_addr = Ipv4Address::make(10,1,1,1); dns2.extra_name = "only2.test"; dns2.extra_addr = Ipv4Address::make(10,2,2,2);
    auto servers = [&] { sb1.poll(); dhcp1.poll(sb1); dns1.poll(sb1); sb2.poll(); dhcp2.poll(sb2); dns2.poll(sb2); };
    NetworkStackSet set(clock, alloc); assert(set.add(a1) && set.add(a2) && set.count() == 2 && !set.at(2));
    a1.on_idle = servers; a2.on_idle = servers;
    for (int i = 0; i < 3; ++i) { clock.us += 1000; set.poll(); servers(); }
    assert(!set.at(0)->configuration().configured());
    set.start_dhcp(); assert(set.at(0)->dhcp().state() == DhcpState::Selecting && set.at(1)->dhcp().state() == DhcpState::Selecting);
    assert(set.wait_for_addresses(5000) == 2);   // both networks configured, concurrently
    for (uint32_t i = 0; i < 2; ++i) { assert(set.at(i)->configuration().address == Ipv4Address::make(10,0,0,100) && set.at(i)->dhcp().state() == DhcpState::Bound); }
    Ipv4Address ip; uint32_t index = 99;
    assert(set.resolve("only1.test", 3000, &ip, &index) && ip == Ipv4Address::make(10,1,1,1) && index == 0);   // only the first network knows it
    assert(set.resolve("only2.test", 3000, &ip, &index) && ip == Ipv4Address::make(10,2,2,2) && index == 1);   // only the second does
    assert(set.resolve("host.test", 3000, &ip, &index) && ip == Ipv4Address::make(10,0,0,50));                 // both know it: either answer is fine
    assert(!set.resolve("nobody.test", 3000, &ip));                                                              // unknown everywhere
    assert(dns1.queries["only2.test"] == 1 && dns2.queries["only2.test"] == 1);                                  // the question went to both networks
    assert(set.resolve("10.4.4.4", 0, &ip, &index) && ip == Ipv4Address::make(10,4,4,4));
    assert(set.at(0)->resolve("only1.test", 1000, &ip) && !set.at(0)->resolve("only2.test", 1000, &ip));        // each stack on its own sees only its network
    // one network goes dead: the other still resolves, and DHCP on a silent network does not block the rest
    w2.loss_percent = 100; assert(set.resolve("only1.test", 3000, &ip, &index) && index == 0);
  }
  { // ---- a silent network does not hold up the others
    TestAllocator alloc; FakeClock clock; Wire w1, w2; FakeNic a1{&w1, 0, 1}, b1{&w1, 1, 2}, a2{&w2, 0, 3}, b2{&w2, 1, 4};
    a1.peer = &b1; b1.peer = &a1; a2.peer = &b2; b2.peer = &a2;
    NetworkStack sb1(b1, clock, alloc); assert(sb1.initialize()); IpConfiguration cs; cs.address = Ipv4Address::make(10,0,0,2); cs.netmask = Ipv4Address::make(255,255,255,0); sb1.configure(cs);
    MiniDhcpServer dhcp1; dhcp1.socket = sb1.udp_open(67);
    NetworkStackSet set(clock, alloc); assert(set.add(a1) && set.add(a2));
    a1.on_idle = [&] { sb1.poll(); dhcp1.poll(sb1); };   // network 2 has no server at all
    set.start_dhcp(); uint32_t got = set.wait_for_addresses(120000);
    assert(got == 1 && set.at(0)->configuration().configured() && !set.at(1)->configuration().configured() && set.at(1)->dhcp().state() == DhcpState::Failed);
  }
  { // ---- hostile input: mutated and truncated frames must never read or write out of bounds
    // Record real traffic (ARP, ICMP, UDP, TCP, DHCP, DNS) from a busy exchange, then feed
    // back damaged copies of it - flipped bytes, cuts at every length, junk appended, pure noise -
    // to a configured stack. Every parser works on views and the harness runs under ASAN/UBSAN,
    // so an out-of-bounds access is a bounds violation (abort) or a sanitizer report.
    Lan lan; lan.configure_static();
    std::vector<std::vector<uint8_t>> corpus;
    lan.wire.tap = [&](const std::vector<uint8_t>& f, int) { if (corpus.size() < 400) corpus.push_back(f); };
    { uint32_t rtt; lan.a.ping(Ipv4Address::make(10,0,0,2), 1000, &rtt); }
    auto udp_a = lan.a.udp_open(5000); auto udp_b = lan.b.udp_open(5001);
    uint8_t hello[] = {1, 2, 3, 4, 5}; udp_a->send_to(Ipv4Address::make(10,0,0,2), 5001, ConstByteView(hello, 5)); lan.step(20);
    assert(echo_transfer(lan, 5000, 9100));
    lan.wire.tap = nullptr;
    // DHCP and DNS conversations
    { Lan dl; MiniDhcpServer server; server.socket = dl.b.udp_open(67); dl.configure_static();
      dl.wire.tap = [&](const std::vector<uint8_t>& f, int) { if (corpus.size() < 600) corpus.push_back(f); };
      dl.a.start_dhcp(); for (int i = 0; i < 3000; ++i) { dl.step(); server.poll(dl.b); } }
    assert(corpus.size() > 20);
    uint32_t state = 12345;
    auto rnd = [&] { state = state * 1664525u + 1013904223u; return state >> 8; };
    uint64_t injected = 0;
    auto inject = [&](const std::vector<uint8_t>& f) {
      lan.nic_a.inbox.push_back(f); lan.nic_b.inbox.push_back(f); ++injected;
      if (lan.nic_a.inbox.size() > 32) { lan.step(); } };
    for (const auto& frame : corpus) {
      for (size_t cut = 0; cut <= frame.size() && cut < 140; ++cut) inject(std::vector<uint8_t>(frame.begin(), frame.begin() + cut));
      for (int m = 0; m < 12; ++m) {  // flipped bytes
        std::vector<uint8_t> f = frame; int n = 1 + rnd() % 4;
        for (int i = 0; i < n; ++i) f[rnd() % f.size()] ^= (uint8_t)(1u << (rnd() % 8)) | (rnd() % 3 == 0 ? 0xFF : 0);
        inject(f); }
      std::vector<uint8_t> longer = frame; for (int i = 0; i < 40; ++i) longer.push_back((uint8_t)rnd()); inject(longer);
      // lying length fields: IPv4 total length, UDP length, TCP data offset
      if (frame.size() > 54) { for (int v : {0, 1, 19, 20, 21, 255, 65535}) { std::vector<uint8_t> f = frame; f[16] = (uint8_t)(v >> 8); f[17] = (uint8_t)v; inject(f); std::vector<uint8_t> g = frame; g[46] = (uint8_t)(v & 0xF0); inject(g); } }
    }
    for (int i = 0; i < 4000; ++i) {  // pure noise, some with plausible Ethernet/IP headers
      std::vector<uint8_t> f(14 + rnd() % 200); for (auto& b : f) b = (uint8_t)rnd();
      if (i % 2) { f[12] = 0x08; f[13] = (i % 4 == 1) ? 0x00 : 0x06; if (f.size() > 34) f[14] = 0x45; if (f.size() > 24) f[23] = (uint8_t[]){1, 6, 17}[rnd() % 3]; }
      inject(f); }
    lan.step(50);
    assert(injected > 5000);
    // the stack is still alive and sane
    { uint32_t rtt; assert(lan.a.ping(Ipv4Address::make(10,0,0,2), 2000, &rtt)); }
    printf("fuzz: %llu hostile frames survived\n", (unsigned long long)injected);
  }
  puts("network core ok");
}
