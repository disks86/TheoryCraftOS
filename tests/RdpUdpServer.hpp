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

// The server end of MS-RDPEUDP for host tests, written from the specification (not from the client in Rdp/RdpUdp.hpp): answers a SYN with
// a SYN+ACK (MTUs, version, the SYNEX echo), takes Source Packets into an in-order stream (reliable) or datagram list (lossy) and acknowledges
// them with ACK vectors of its own making, and sends its own Source Packets - sent again after `retransmit_ticks` ticks while they are not
// acknowledged (reliable) - and on request FEC Packets computed with the GF(2^8) tables of 3.1.1.6. The test moves the datagrams between
// the two ends and may drop, duplicate or reorder them.
#pragma once
#include <stdint.h>
#include <deque>
#include <map>
#include <vector>

namespace rdpudptest {

using Bytes = std::vector<uint8_t>;

inline void be16(Bytes& b, uint32_t v) { b.push_back(uint8_t(v >> 8)), b.push_back(uint8_t(v)); }
inline void be32(Bytes& b, uint32_t v) { be16(b, v >> 16), be16(b, v); }
inline uint32_t rd16(const Bytes& b, size_t at) { return at + 2 <= b.size() ? uint32_t(b[at]) << 8 | b[at + 1] : 0; }
inline uint32_t rd32(const Bytes& b, size_t at) { return at + 4 <= b.size() ? rd16(b, at) << 16 | rd16(b, at + 2) : 0; }

// GF(2^8) as 3.1.1.6.1 builds it.
struct Gf {
  uint8_t exp[512], log[256];
  Gf() {
    exp[0] = 1;
    for (int i = 1; i < 255; ++i) {
      int t = exp[i - 1] << 1;
      exp[i] = uint8_t(t & 256 ? (t & ~256) ^ 0x1d : t);
    }
    for (int i = 255; i < 512; ++i) exp[i] = exp[i - 255];
    log[0] = 0;
    for (int i = 0; i < 255; ++i) log[exp[i]] = uint8_t(i);
  }
  uint8_t mul(int x, int y) const { return x && y ? exp[log[x] + log[y]] : 0; }
  uint8_t div(int x, int y) const { return x && y ? exp[log[x] - log[y] + 255] : 0; }
};

struct UdpServer {
  // configuration
  uint32_t isn = 0x51000000;
  uint16_t version = 2;          // the highest the server has
  uint16_t mtu = 1232;
  bool answer_synex = true;
  int retransmit_ticks = 40;
  // state
  bool syn_seen = false, established = false, lossy = false;
  uint32_t client_isn = 0;
  uint16_t agreed_version = 1;
  Bytes correlation;
  std::vector<Bytes> out;                    // datagrams to the client
  // receiving (the client's source packets)
  std::map<uint32_t, Bytes> received;        // by source sequence number
  uint32_t next_deliver = 0, highest = 0;
  Bytes stream;                              // reliable: in order
  std::vector<Bytes> datagrams;              // lossy: as they came
  int acks_sent = 0, cwr_seen = 0, aoa_seen = 0;
  uint32_t client_aoa = 0;
  // sending
  struct Sent { Bytes payload; bool acked = false; int sent_at = 0, attempts = 0; };
  std::map<uint32_t, Sent> sent;
  uint32_t next_sn = 0, next_coded = 0;
  int tick = 0, retransmissions = 0;
  bool send_cn = false;                      // set CN on the ACKs (a test of the client's congestion reaction)

  void syn(const Bytes& d) {
    // 3.1.5.1.3
    const uint16_t flags = uint16_t(rd16(d, 6));
    client_isn = rd32(d, 8);
    lossy = (flags & 0x0200) != 0;
    size_t at = 16;
    if (flags & 0x0800) correlation.assign(d.begin() + 16, d.begin() + 32), at += 32;
    uint16_t client_version = 1;
    bool synex = false;
    if (flags & 0x1000) {
      synex = true;
      if (rd16(d, at) & 1) client_version = uint16_t(rd16(d, at + 2));
    }
    agreed_version = synex && answer_synex ? std::min<uint16_t>(client_version, version) : 1;
    Bytes s;
    be32(s, client_isn);
    be16(s, 64);
    be16(s, 0x0005 | (synex && answer_synex ? 0x1000 : 0));
    be32(s, isn);
    const uint16_t up = std::min<uint16_t>(uint16_t(rd16(d, 12)), mtu), down = std::min<uint16_t>(uint16_t(rd16(d, 14)), mtu);
    be16(s, up);
    be16(s, down);
    if (synex && answer_synex) be16(s, 1), be16(s, agreed_version);
    s.resize(std::min(up, down), 0);
    out.push_back(s);
    syn_seen = true;
    next_deliver = client_isn + 1;
    highest = client_isn;
    next_sn = next_coded = isn + 1;
  }

  // The ACK vector of what the server holds, from after the client's ack of acks to the highest seen (2.2.2.7).
  void ack_part(Bytes& b, uint16_t extra) {
    be32(b, highest);
    be16(b, 64);
    be16(b, 0x0004 | extra | (send_cn ? 0x0020 : 0));
    Bytes runs;
    uint32_t from = client_aoa && int32_t(client_aoa - client_isn) > 0 ? client_aoa + 1 : client_isn + 1;
    for (uint32_t sn = from; int32_t(sn - highest) <= 0; ++sn) {
      const uint8_t state = received.count(sn) ? 0 : 3;
      if (!runs.empty() && (runs.back() >> 6) == state && (runs.back() & 63) < 63) ++runs.back();
      else runs.push_back(uint8_t(state << 6 | 1));
    }
    be16(b, uint32_t(runs.size()));
    b.insert(b.end(), runs.begin(), runs.end());
    while ((2 + runs.size()) % 4) runs.push_back(0), b.push_back(0);
  }

  void take(uint32_t sn, const Bytes& payload) {
    if (int32_t(sn - next_deliver) < 0 || received.count(sn)) return;
    received[sn] = payload;
    if (int32_t(sn - highest) > 0) highest = sn;
    while (received.count(next_deliver)) {
      const Bytes& p = received[next_deliver];
      if (lossy) datagrams.push_back(p);
      else stream.insert(stream.end(), p.begin(), p.end());
      ++next_deliver;
    }
  }

  void from_client(const Bytes& d) {
    if (d.size() < 8) return;
    const uint16_t flags = uint16_t(rd16(d, 6));
    if (flags & 0x0001) return syn(d);
    if (!syn_seen) return;
    established = true;
    size_t at = 8;
    if (flags & 0x0040) ++cwr_seen;
    if (flags & 0x0004) {
      const uint32_t ack = rd32(d, 0);
      const uint32_t n = rd16(d, at);
      uint32_t total = 0;
      for (uint32_t i = 0; i < n; ++i) total += d[at + 2 + i] & 63;
      uint32_t sn = ack - total + 1;
      for (auto& [s, p] : sent)
        if (int32_t(s - sn) < 0) p.acked = true;
      for (uint32_t i = 0; i < n; ++i) {
        const uint8_t e = d[at + 2 + i];
        for (int k = 0; k < (e & 63); ++k, ++sn)
          if ((e >> 6) == 0 && sent.count(sn)) sent[sn].acked = true;
      }
      at += 2 + n;
      while (at % 4) ++at;
    }
    if (flags & 0x0100) client_aoa = rd32(d, at), at += 4, ++aoa_seen;
    if (flags & 0x0008) {
      if (flags & 0x0010) return;   // (the client sends FEC Packets: the server does not use them)
      const uint32_t source = rd32(d, at + 4);
      take(source, Bytes(d.begin() + long(at + 8), d.end()));
      Bytes ack;
      ack_part(ack, 0);
      out.push_back(ack);
      ++acks_sent;
    }
  }

  Bytes source_packet(uint32_t sn, const Bytes& payload) {
    Bytes b;
    ack_part(b, 0x0008);
    be32(b, next_coded++);
    be32(b, sn);
    b.insert(b.end(), payload.begin(), payload.end());
    return b;
  }

  // Sends a payload (one packet: at most what the client's down MTU leaves).
  void send(const Bytes& payload) {
    const uint32_t sn = next_sn++;
    sent[sn] = Sent{payload, false, tick, 1};
    out.push_back(source_packet(sn, payload));
  }
  // An FEC Packet over [first, last] (3.1.5.1.5), with fec index `index`; returns it (not queued).
  Bytes fec_packet(uint32_t first, uint32_t last, uint8_t index) {
    static const Gf gf;
    size_t k = 0;
    for (uint32_t sn = first; int32_t(sn - last) <= 0; ++sn) k = std::max(k, sent[sn].payload.size() + 2);
    Bytes f(k, 0);
    for (uint32_t sn = first; int32_t(sn - last) <= 0; ++sn) {
      Bytes p;
      be16(p, uint32_t(sent[sn].payload.size()));
      p.insert(p.end(), sent[sn].payload.begin(), sent[sn].payload.end());
      p.resize(k, 0);
      const uint8_t c = gf.div(1, index ^ (sn & 0xff));
      for (size_t i = 0; i < k; ++i) f[i] ^= gf.mul(c, p[i]);
    }
    Bytes b;
    ack_part(b, 0x0018);
    be32(b, next_coded++);
    be32(b, first);
    b.push_back(uint8_t(last - first));
    b.push_back(index);
    b.push_back(0), b.push_back(0);
    b.insert(b.end(), f.begin(), f.end());
    return b;
  }

  // One tick of the server's clock: what was not acknowledged in time is sent again (reliable mode).
  void step() {
    ++tick;
    if (lossy) return;
    for (auto& [sn, p] : sent)
      if (!p.acked && tick - p.sent_at >= retransmit_ticks) {
        p.sent_at = tick;
        ++p.attempts;
        ++retransmissions;
        out.push_back(source_packet(sn, p.payload));
      }
  }
  bool all_acked() const {
    for (auto& [sn, p] : sent)
      if (!p.acked) return false;
    return true;
  }
};

}  // namespace rdpudptest
