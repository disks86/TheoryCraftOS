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

// The RDP UDP transport (Rdp/RdpUdp.hpp) against the server end of tests/RdpUdpServer.hpp (written from MS-RDPEUDP):
//   * the FEC arithmetic against the specification's own example (4.2.2.1: the coefficients, the FEC payload, the recovered packet);
//   * the specification's example datagrams (4.1, 4.2) parsed;
//   * the handshake: the SYN's layout (SYNEX, correlation ID, padding to the MTU), the version agreed, a lost SYN+ACK ACK, no answer at all;
//   * reliable transfer both ways with datagrams dropped, duplicated and reordered on the way: every byte in order, retransmissions,
//     congestion reaction (CWR after CN), the retransmit limit closing the connection;
//   * FEC recovery of a lost packet without a retransmission; the lossy mode's gaps;
//   * parse_datagram on every datagram cut short and with bits flipped.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <atomic>
#include <memory>
#include <string>
#include <vector>
#include "RdpUdpServer.hpp"
#include "Network/RemoteDesktop/Rdp/RdpUdp.hpp"

using namespace network::remote::rdp;
using namespace rdpudptest;

namespace {

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override {
    if (!size) return nullptr;
    ++live;
    return malloc(size);
  }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (!size) return nullptr;
    ++live;
    return aligned_alloc(alignment < 16 ? 16 : alignment, (size + alignment - 1) / alignment * alignment);
  }
  void deallocate(void* p) override {
    if (p) {
      --live;
      free(p);
    }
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

Bytes hex(const char* text) {
  Bytes out;
  for (const char* p = text; *p;) {
    while (*p == ' ') ++p;
    if (!p[0] || !p[1]) break;
    out.push_back(uint8_t(strtoul(std::string(p, 2).c_str(), nullptr, 16)));
    p += 2;
  }
  return out;
}

// The specification's FEC example (4.2.2.1).
void test_fec_example() {
  const Bytes s[5] = {
      {155, 110, 240, 230, 64, 115, 74, 226, 112, 181},
      {72, 219, 238, 65, 213, 222, 36, 36, 219, 1, 93, 208, 17, 236, 52, 194, 21, 152, 76, 98},
      {186, 87, 66, 43, 163, 21, 224, 11, 17, 221, 148, 13, 249, 159, 32},
      {53, 90, 48, 146, 171, 205, 146, 119, 29, 94, 118, 76, 94, 154, 255},
      {53, 83, 233, 201, 242, 15, 30, 42, 14, 61, 77, 183, 89, 190, 220, 10, 153, 148, 221, 195},
  };
  const uint8_t expected_coefficients[5] = {1, 142, 244, 71, 167};
  const Bytes expected_fec = {0, 203, 146, 55, 209, 198, 69, 147, 95, 141, 120, 66, 86, 91, 174, 141, 153, 99, 169, 49, 31, 14};
  CHECK(udp::fec::next_index(0, 1, 5) == 0);
  for (uint32_t i = 0; i < 5; ++i) CHECK(udp::fec::coefficient(0, i + 1) == expected_coefficients[i]);
  uint8_t fec[22] = {};
  for (uint32_t i = 0; i < 5; ++i) CHECK(udp::fec::accumulate(ByteView(fec), udp::fec::coefficient(0, i + 1), ConstByteView(s[i].data(), s[i].size())));
  CHECK(Bytes(fec, fec + 22) == expected_fec);
  // S3 lost: F minus the others' share, divided by its coefficient; the first two bytes are its length (15).
  uint8_t recovered[22];
  for (int i = 0; i < 22; ++i) recovered[i] = fec[i];
  for (uint32_t i : {0u, 1u, 3u, 4u}) CHECK(udp::fec::accumulate(ByteView(recovered), udp::fec::coefficient(0, i + 1), ConstByteView(s[i].data(), s[i].size())));
  for (uint8_t& b : recovered) b = udp::fec::div(b, udp::fec::coefficient(0, 3));
  Bytes expected = {0, 15};
  expected.insert(expected.end(), s[2].begin(), s[2].end());
  expected.resize(22, 0);
  CHECK(Bytes(recovered, recovered + 22) == expected);
  // The index moves past a range it falls in (wrapping ranges too).
  CHECK(udp::fec::next_index(3, 1, 5) == 6);
  CHECK(udp::fec::next_index(0xFE, 0xFD, 0x102) == 3);
  CHECK(udp::fec::next_index(0x10, 0xFD, 0x102) == 0x10);
  CHECK(udp::fec::mul(0, 7) == 0 && udp::fec::div(7, 0) == 0 && udp::fec::div(udp::fec::mul(9, 77), 77) == 9);
  uint8_t small[3] = {};
  CHECK(!udp::fec::accumulate(ByteView(small), 1, ConstByteView(s[0].data(), s[0].size())));
}

void test_spec_datagrams() {
  // 4.1.1 SYN (padded), 4.1.2 SYN+ACK, 4.2.1 source packet, 4.2.3 ACK with ack of acks.
  Bytes syn = hex("ff ff ff ff 04 00 0A 01 00 00 00 42 04 D0 04 D0 D2 35 AC 43 89 41 42 DA B1 0E DD 68 87 F7 F9 FB");
  syn.resize(1232, 0);
  udp::Datagram d;
  CHECK(udp::parse_datagram(ConstByteView(syn.data(), syn.size()), &d));
  CHECK(d.source_ack == 0xFFFFFFFFu && d.window == 1024 && d.flags == 0x0A01 && d.initial_sn == 0x42 && d.up_mtu == 1232 && d.down_mtu == 1232);
  CHECK(d.correlation_id.size() == 16 && d.correlation_id[0] == 0xD2 && !d.has_synex);
  Bytes synack = hex("00 00 00 42 04 00 00 05 00 00 00 42 04 D0 04 D0");
  synack.resize(1232, 0);
  CHECK(udp::parse_datagram(ConstByteView(synack.data(), synack.size()), &d) && d.flags == 5 && d.source_ack == 0x42 && d.initial_sn == 0x42);
  const Bytes source = hex("d6 cf 0a b8 04 00 00 0c 00 01 04 00 ec 47 1a e4 ec 47 1a e4 17 03 03 00 40 bb");
  CHECK(udp::parse_datagram(ConstByteView(source.data(), source.size()), &d));
  CHECK(d.ack_vector.size() == 1 && d.ack_vector[0] == 0x04 && d.coded_sn == 0xec471ae4u && d.source_start == 0xec471ae4u && d.payload.size() == 6);
  const Bytes ack = hex("d6 cf 0a b8 04 00 01 0c 00 01 04 00 d6 cf 0a b8 ec 47 1a e4 ec 47 1a e4 17 03 03 00");
  CHECK(udp::parse_datagram(ConstByteView(ack.data(), ack.size()), &d) && d.ack_of_acks == 0xd6cf0ab8u && d.payload.size() == 4);
  const Bytes fec = hex("d6 cf 0a cb 04 00 00 1c 00 01 04 00 ec 47 1a fd ec 47 1a fd 10 01 00 00 40 25 04 f1");
  CHECK(udp::parse_datagram(ConstByteView(fec.data(), fec.size()), &d) && d.range == 0x10 && d.fec_index == 1 && d.payload.size() == 4);
  // Cut short and bits flipped: never out of bounds (ASan), and the short ones refused.
  for (const Bytes* b : std::vector<const Bytes*>{&syn, &synack, &source, &ack, &fec}) {
    for (size_t n = 0; n < std::min<size_t>(b->size(), 64); ++n) {
      const Bytes cut(b->begin(), b->begin() + long(n));
      (void)udp::parse_datagram(ConstByteView(cut.data(), cut.size()), &d);
      if (n < 8) CHECK(!udp::parse_datagram(ConstByteView(cut.data(), cut.size()), &d));
    }
    for (size_t bit = 0; bit < std::min<size_t>(b->size(), 64) * 8; ++bit) {
      Bytes flipped = *b;
      flipped[bit / 8] ^= uint8_t(1 << (bit % 8));
      (void)udp::parse_datagram(ConstByteView(flipped.data(), flipped.size()), &d);
    }
  }
}

// The wire between the client and the server, with damage.
struct Wire final : udp::IDatagramOut {
  std::vector<Bytes> to_server;
  bool send_datagram(ConstByteView d) override {
    to_server.emplace_back(d.data(), d.data() + d.size());
    return true;
  }
};

struct Link {
  TestAllocator a;
  Wire wire;
  UdpServer server;
  udp::ConnectionConfig config;
  std::unique_ptr<udp::Connection> client;
  uint64_t now = 1000;
  uint32_t rng = 12345;
  int drop_to_server = 0, drop_to_client = 0;   // percent
  bool reorder = false, duplicate = false;
  int dropped = 0;

  uint32_t random() { return rng = rng * 1103515245 + 12345, (rng >> 16) & 0x7FFF; }
  void make(bool lossy) {
    config.lossy = lossy;
    config.initial_sn = 0x10203040;
    for (int i = 0; i < 16; ++i) config.correlation_id[i] = uint8_t(0x0D + i);
    client = std::make_unique<udp::Connection>(a, wire, config);
  }
  // Moves what is on the wire, with the damage asked for; the clock moves `ms`.
  void step(uint64_t ms = 5) {
    now += ms;
    std::vector<Bytes> up;
    up.swap(wire.to_server);
    if (reorder && up.size() > 1) std::reverse(up.begin(), up.end());
    for (Bytes& d : up) {
      if (drop_to_server && int(random() % 100) < drop_to_server) {
        ++dropped;
        continue;
      }
      server.from_client(d);
      if (duplicate && random() % 10 == 0) server.from_client(d);
    }
    server.step();
    std::vector<Bytes> down;
    down.swap(server.out);
    if (reorder && down.size() > 1) std::swap(down.front(), down.back());
    for (Bytes& d : down) {
      if (drop_to_client && int(random() % 100) < drop_to_client) {
        ++dropped;
        continue;
      }
      client->receive(ConstByteView(d.data(), d.size()), now);
      if (duplicate && random() % 10 == 0) client->receive(ConstByteView(d.data(), d.size()), now);
    }
    client->poll(now);
  }
};

void test_handshake() {
  Link l;
  l.make(false);
  CHECK(l.client->start(l.now));
  CHECK(l.wire.to_server.size() == 1);
  const Bytes syn = l.wire.to_server[0];
  // 3.1.5.1.1: snSourceAck -1, SYN | CORRELATION_ID | SYNEX, the initial sequence number, MTUs, the ID, version 2, padded to 1232.
  CHECK(syn.size() == 1232 && rd32(syn, 0) == 0xFFFFFFFFu && rd16(syn, 6) == 0x1801 && rd32(syn, 8) == 0x10203040u && rd16(syn, 12) == 1232);
  CHECK(syn[16] != 0x00 && syn[16] != 0xF4 && std::find(syn.begin() + 16, syn.begin() + 32, 0x0D) == syn.begin() + 32);
  CHECK(rd16(syn, 48) == 1 && rd16(syn, 50) == 2);
  l.step();
  l.step();
  CHECK(l.client->established() && l.client->version() == 2 && l.server.established);
  // A lossy SYN, a server without SYNEX (version 1), and a smaller MTU from the server.
  Link m;
  m.make(true);
  m.server.answer_synex = false;
  m.server.mtu = 1200;
  CHECK(m.client->start(m.now));
  CHECK((rd16(m.wire.to_server[0], 6) & 0x0200) != 0);
  m.step();
  CHECK(m.client->established() && m.client->version() == 1 && m.client->mtu() == 1200 && m.server.lossy);
  // The SYN+ACK's ACK lost: the server's next SYN+ACK is answered again.
  Link n;
  n.make(false);
  CHECK(n.client->start(n.now));
  n.step();
  n.server.established = false;
  n.wire.to_server.clear();
  Bytes again;
  be32(again, n.config.initial_sn), be16(again, 64), be16(again, 0x0005), be32(again, n.server.isn), be16(again, 1232), be16(again, 1232);
  again.resize(1232, 0);
  n.client->receive(ConstByteView(again.data(), again.size()), n.now);
  CHECK(n.wire.to_server.size() == 1 && (rd16(n.wire.to_server[0], 6) & 0x0005) == 0x0004);
  // No answer: the SYN is sent kSynAttempts times, then the connection is closed.
  Link q;
  q.make(false);
  CHECK(q.client->start(q.now));
  int syns = 0;
  for (int i = 0; i < 20 && !q.client->closed(); ++i) {
    syns += int(q.wire.to_server.size());
    q.wire.to_server.clear();
    q.now += 1000;
    q.client->poll(q.now);
  }
  CHECK(q.client->closed() && syns == int(udp::Connection::kSynAttempts));
  // A SYN+ACK with a version above the one offered, or an MTU out of range: refused.
  Link v;
  v.make(false);
  v.server.version = 0x0101;
  CHECK(v.client->start(v.now));
  v.server.from_client(v.wire.to_server[0]);
  Bytes bad = v.server.out[0];
  bad[bad.size() - 1] = 0;
  bad[18] = 0x01, bad[19] = 0x01;   // uUdpVer 0x0101
  CHECK(!v.client->receive(ConstByteView(bad.data(), bad.size()), v.now) && v.client->closed());
}

Bytes pattern(size_t n, uint32_t seed) {
  Bytes b(n);
  for (size_t i = 0; i < n; ++i) b[i] = uint8_t((i * 131 + seed * 7 + (i >> 8)) & 0xFF);
  return b;
}

void test_reliable(int drop, bool reorder, bool duplicate) {
  Link l;
  l.make(false);
  l.drop_to_server = drop, l.drop_to_client = drop, l.reorder = reorder, l.duplicate = duplicate;
  CHECK(l.client->start(l.now));
  for (int i = 0; i < 200 && !l.client->established(); ++i) l.step(100);
  CHECK(l.client->established());
  // Client to server: 200 KB.
  const Bytes up = pattern(200000, 1);
  CHECK(l.client->write(ConstByteView(up.data(), up.size()), l.now));
  // Server to client: 60 packets.
  Bytes down_sent;
  for (uint32_t i = 0; i < 60; ++i) {
    const Bytes p = pattern(700 + i, i + 5);
    down_sent.insert(down_sent.end(), p.begin(), p.end());
    l.server.send(p);
  }
  Bytes down;
  for (int i = 0; i < 20000 && (l.server.stream.size() < up.size() || down.size() < down_sent.size()); ++i) {
    l.step(10);
    uint8_t buffer[4096];
    while (uint64_t n = l.client->read(ByteView(buffer))) down.insert(down.end(), buffer, buffer + n);
    if (l.client->closed()) break;
  }
  CHECK(!l.client->closed());
  if (l.client->closed() || l.server.stream != up)
    printf("  closed %d sent %llu retransmitted %llu up %zu/%zu down %zu/%zu\n", l.client->closed(), (unsigned long long)l.client->stats().sent,
           (unsigned long long)l.client->stats().retransmitted, l.server.stream.size(), up.size(), down.size(), down_sent.size());
  CHECK(l.server.stream == up);
  CHECK(down == down_sent);
  if (drop) CHECK(l.client->stats().retransmitted > 0 && l.server.retransmissions > 0);
  if (drop) CHECK(l.server.cwr_seen > 0);   // (losses were reacted to: the next packet carried CWR)
  CHECK(l.server.aoa_seen > 0);
  for (int i = 0; i < 400 && !l.server.all_acked(); ++i) l.step(10);
  CHECK(l.server.all_acked());
  CHECK(l.client->unacknowledged() == 0);
}

void test_fec_recovery() {
  Link l;
  l.make(false);
  CHECK(l.client->start(l.now));
  l.step();
  // Four packets, the third lost on the way, then an FEC Packet over them: recovered, no retransmission needed.
  l.server.retransmit_ticks = 1000000;
  std::vector<Bytes> packets;
  for (int i = 0; i < 4; ++i) packets.push_back(pattern(300 + i * 50, uint32_t(i)));
  for (const Bytes& p : packets) l.server.send(p);
  l.server.out.erase(l.server.out.begin() + 2);
  const uint32_t first = l.server.isn + 1;
  l.server.out.push_back(l.server.fec_packet(first, first + 3, 9));
  l.step();
  Bytes got;
  uint8_t buffer[4096];
  while (uint64_t n = l.client->read(ByteView(buffer))) got.insert(got.end(), buffer, buffer + n);
  Bytes expected;
  for (const Bytes& p : packets) expected.insert(expected.end(), p.begin(), p.end());
  CHECK(got == expected);
  CHECK(l.client->stats().fec_recovered == 1);
  for (int i = 0; i < 10; ++i) l.step(50);   // (the delayed ACK)
  CHECK(l.server.all_acked());
  // Two missing: the FEC Packet cannot help, and a damaged one recovers nothing.
  for (int i = 0; i < 3; ++i) l.server.send(pattern(100, 50 + i));
  l.server.out.erase(l.server.out.begin(), l.server.out.begin() + 2);
  l.server.out.push_back(l.server.fec_packet(first + 4, first + 6, 0));
  l.step();
  CHECK(l.client->stats().fec_recovered == 1);
  // The client's own FEC Packets: sent every kFecBlock packets.
  const Bytes many = pattern(udp::Connection::kFecBlock * 1000, 3);
  CHECK(l.client->write(ConstByteView(many.data(), many.size()), l.now));
  for (int i = 0; i < 100; ++i) l.step(10);
  CHECK(l.client->stats().fec_sent >= 1);
}

void test_lossy() {
  Link l;
  l.make(true);
  CHECK(l.client->start(l.now));
  l.step();
  CHECK(l.client->established() && l.client->lossy());
  // Five datagrams, the second lost: the others come in order once the out-of-order timer gives it up.
  for (int i = 0; i < 5; ++i) l.server.send(pattern(200, uint32_t(i)));
  l.server.out.erase(l.server.out.begin() + 1);
  l.step();
  ByteBuffer got(l.a);
  bool gap = false;
  CHECK(l.client->take_datagram(&got, &gap) && !gap && got.size() == 200);
  CHECK(!l.client->take_datagram(&got, &gap));
  for (int i = 0; i < 100; ++i) l.step(10);
  int taken = 0;
  bool any_gap = false;
  for (;;) {
    ByteBuffer d(l.a);
    bool g = false;
    if (!l.client->take_datagram(&d, &g)) break;
    any_gap |= g;
    CHECK(Bytes(d.view().data(), d.view().data() + d.size()) == pattern(200, uint32_t(taken + 2)));
    ++taken;
  }
  CHECK(taken == 3 && any_gap && l.client->stats().given_up == 1);
  // The client's datagrams: up to payload_limit() bytes; longer ones refused.
  const Bytes big(l.client->payload_limit() + 1, 7), fits(l.client->payload_limit(), 8);
  CHECK(!l.client->send_datagram(ConstByteView(big.data(), big.size()), l.now));
  CHECK(l.client->send_datagram(ConstByteView(fits.data(), fits.size()), l.now));
  l.step();
  CHECK(l.server.datagrams.size() == 1 && l.server.datagrams[0] == fits);
  // Lossy: nothing is sent again, even when the server never acknowledges.
  l.drop_to_server = 100;
  for (int i = 0; i < 3; ++i) (void)l.client->send_datagram(ConstByteView(fits.data(), fits.size()), l.now);
  for (int i = 0; i < 300; ++i) l.step(10);
  CHECK(l.client->stats().retransmitted == 0 && !l.client->closed());
}

void test_retransmit_limit_and_silence() {
  // The server stops answering: the packet is sent again at growing intervals, then the connection closes (3.1.5.4.1).
  Link l;
  l.make(false);
  CHECK(l.client->start(l.now));
  l.step();
  l.drop_to_server = 100;
  const Bytes data = pattern(100, 9);
  CHECK(l.client->write(ConstByteView(data.data(), data.size()), l.now));
  int steps = 0;
  while (!l.client->closed() && steps < 2000) l.step(50), ++steps;
  CHECK(l.client->closed() && l.client->stats().retransmitted == udp::Connection::kRetransmitLimit);
  // A silent peer: closed after 65 seconds (keepalives went out meanwhile).
  Link m;
  m.make(true);
  CHECK(m.client->start(m.now));
  m.step();
  m.wire.to_server.clear();
  uint64_t start = m.now;
  int keepalives = 0;
  while (!m.client->closed() && m.now - start < 70000) {
    m.now += 500;
    m.client->poll(m.now);
    keepalives += int(m.wire.to_server.size());
    m.wire.to_server.clear();
  }
  CHECK(m.client->closed() && m.now - start > 65000 && keepalives >= 20);
}

void test_congestion_notification() {
  // The server reports congestion (CN): the client's next packet carries CWR, and the window shrank.
  Link l;
  l.make(false);
  CHECK(l.client->start(l.now));
  l.step();
  const Bytes data = pattern(20000, 4);
  CHECK(l.client->write(ConstByteView(data.data(), data.size()), l.now));
  for (int i = 0; i < 10; ++i) l.step();
  l.server.send_cn = true;
  const Bytes more = pattern(200000, 5);
  CHECK(l.client->write(ConstByteView(more.data(), more.size()), l.now));
  for (int i = 0; i < 20; ++i) l.step();
  CHECK(l.server.cwr_seen >= 1 && l.client->stats().congestion_events >= 1);
  l.server.send_cn = false;
  for (int i = 0; i < 2000 && l.server.stream.size() < data.size() + more.size(); ++i) l.step(10);
  Bytes all = data;
  all.insert(all.end(), more.begin(), more.end());
  CHECK(l.server.stream == all);
}

}  // namespace

int main() {
  printf("fec arithmetic\n");
  test_fec_example();
  printf("datagrams\n");
  test_spec_datagrams();
  printf("handshake\n");
  test_handshake();
  printf("reliable\n");
  test_reliable(0, false, false);
  printf("reliable with loss, reordering and duplicates\n");
  test_reliable(10, true, true);
  test_reliable(25, false, false);
  printf("fec recovery\n");
  test_fec_recovery();
  printf("lossy\n");
  test_lossy();
  printf("retransmit limit and silence\n");
  test_retransmit_limit_and_silence();
  printf("congestion notification\n");
  test_congestion_notification();
  if (g_failed) {
    printf("RdpUdpTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("RdpUdpTest: all passed\n");
  return 0;
}
