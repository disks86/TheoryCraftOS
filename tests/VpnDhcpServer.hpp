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

// What a Windows VPN server (RRAS with its DHCP Relay Agent and a DHCP server behind it) does with a client's DHCPINFORM, for the test
// servers (Ikev2TestServer.hpp, VpnPppPeer.hpp under the SSTP, PPTP and L2TP servers): an inner IPv4 packet from the client that is a
// DHCPINFORM to UDP port 67 is answered with a DHCPACK from `server` to the client's ciaddr, port 68, carrying the configured options, the
// way a Windows DHCP server builds it (option 15 ended by a NUL byte). Written independently of src/Network/Dhcp so the client's parser is
// checked against another encoder.
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace vpntest {

struct DhcpRouteSpec {
  uint8_t a, b, c, d, width;    // the network and its prefix length
  uint8_t ra = 0, rb = 0, rc = 0, rd = 0;   // the router (0.0.0.0: on the link)
};

struct DhcpInformServer {
  bool answer = true;                          // false: the informs are seen but never answered (no relay agent)
  uint8_t server[4] = {10, 99, 0, 1};
  std::vector<DhcpRouteSpec> routes;           // option 249 (and/or 121)
  bool send_249 = true, send_121 = false;      // which codes carry the routes (both: 121 first, then 249)
  std::vector<std::array<uint8_t, 4>> dns;     // option 6
  std::string domain;                          // option 15 (sent with a trailing NUL, as Windows' DHCP server does)
  std::vector<std::string> search;             // option 119
  std::vector<uint8_t> raw_249;                // if set: sent as option 249 as it is (a malformed one)
  int informs = 0, answered = 0;
  std::vector<std::vector<uint8_t>> messages;  // every DHCPINFORM's DHCP message
  uint8_t last_ciaddr[4] = {};
  int answer_after = 0;                        // leave this many informs unanswered first (lost answers: retransmission)

  static uint16_t sum16(const uint8_t* p, size_t n, uint32_t sum = 0) {
    for (size_t i = 0; i + 1 < n; i += 2) sum += (uint32_t(p[i]) << 8) | p[i + 1];
    if (n & 1) sum += uint32_t(p[n - 1]) << 8;
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return static_cast<uint16_t>(sum);
  }

  // An inner packet from the client. True if it was a DHCPINFORM (whether answered or not); the answer, a whole IPv4 packet, in *reply.
  bool handle(const uint8_t* p, size_t n, std::vector<uint8_t>* reply) {
    reply->clear();
    if (n < 28 || (p[0] >> 4) != 4 || p[9] != 17) return false;
    const size_t ihl = size_t(p[0] & 15) * 4;
    if (n < ihl + 8) return false;
    const uint8_t* udp = p + ihl;
    if (((udp[0] << 8) | udp[1]) != 68 || ((udp[2] << 8) | udp[3]) != 67) return false;
    const size_t udp_len = (udp[4] << 8) | udp[5];
    if (udp_len < 8 + 240 || ihl + udp_len > n) return false;
    const uint8_t* m = udp + 8;
    const size_t m_len = udp_len - 8;
    // options: find 53
    int type = 0;
    for (size_t i = 240; i < m_len;) {
      const uint8_t code = m[i];
      if (code == 255) break;
      if (code == 0) { ++i; continue; }
      if (i + 1 >= m_len || i + 2 + m[i + 1] > m_len) break;
      if (code == 53 && m[i + 1] == 1) type = m[i + 2];
      i += 2 + m[i + 1];
    }
    if (type != 8) return false;
    ++informs;
    messages.emplace_back(m, m + m_len);
    std::memcpy(last_ciaddr, m + 12, 4);
    if (!answer || informs <= answer_after) return true;
    ++answered;

    std::vector<uint8_t> d(240, 0);
    d[0] = 2;
    d[1] = m[1];
    d[2] = m[2];
    std::memcpy(&d[4], m + 4, 4);    // xid
    std::memcpy(&d[12], m + 12, 4);  // ciaddr
    std::memcpy(&d[28], m + 28, 16); // chaddr
    d[236] = 0x63, d[237] = 0x82, d[238] = 0x53, d[239] = 0x63;
    auto opt = [&](uint8_t code, const std::vector<uint8_t>& v) {
      size_t at = 0;
      do {   // (RFC 3396: a long value in several pieces)
        const size_t piece = std::min<size_t>(255, v.size() - at);
        d.push_back(code);
        d.push_back(static_cast<uint8_t>(piece));
        d.insert(d.end(), v.begin() + at, v.begin() + at + piece);
        at += piece;
      } while (at < v.size());
    };
    opt(53, {5});
    opt(54, {server[0], server[1], server[2], server[3]});
    if (!dns.empty()) {
      std::vector<uint8_t> v;
      for (auto& a : dns) v.insert(v.end(), a.begin(), a.end());
      opt(6, v);
    }
    if (!domain.empty()) {
      std::vector<uint8_t> v(domain.begin(), domain.end());
      v.push_back(0);
      opt(15, v);
    }
    if (!search.empty()) {
      std::vector<uint8_t> v;
      for (const std::string& name : search) {
        size_t start = 0;
        for (size_t i = 0; i <= name.size(); ++i) {
          if (i < name.size() && name[i] != '.') continue;
          v.push_back(static_cast<uint8_t>(i - start));
          v.insert(v.end(), name.begin() + start, name.begin() + i);
          start = i + 1;
        }
        v.push_back(0);
      }
      opt(119, v);
    }
    std::vector<uint8_t> r;
    for (const DhcpRouteSpec& s : routes) {
      r.push_back(s.width);
      const uint8_t net[4] = {s.a, s.b, s.c, s.d};
      for (int i = 0; i < (s.width + 7) / 8; ++i) r.push_back(net[i]);
      r.insert(r.end(), {s.ra, s.rb, s.rc, s.rd});
    }
    if (!routes.empty() && send_121) opt(121, r);
    if (!raw_249.empty()) opt(249, raw_249);
    else if (!routes.empty() && send_249) opt(249, r);
    d.push_back(255);
    while (d.size() < 300) d.push_back(0);

    // IPv4 and UDP to the client's address.
    const size_t total = 20 + 8 + d.size();
    std::vector<uint8_t> ip(28, 0);
    ip[0] = 0x45;
    ip[2] = static_cast<uint8_t>(total >> 8), ip[3] = static_cast<uint8_t>(total);
    ip[8] = 64, ip[9] = 17;
    std::memcpy(&ip[12], server, 4);
    std::memcpy(&ip[16], last_ciaddr, 4);
    const uint16_t hs = static_cast<uint16_t>(~sum16(ip.data(), 20));
    ip[10] = static_cast<uint8_t>(hs >> 8), ip[11] = static_cast<uint8_t>(hs);
    const size_t ulen = 8 + d.size();
    ip[20] = 0, ip[21] = 67, ip[22] = 0, ip[23] = 68;
    ip[24] = static_cast<uint8_t>(ulen >> 8), ip[25] = static_cast<uint8_t>(ulen);
    ip.insert(ip.end(), d.begin(), d.end());
    uint8_t pseudo[12] = {server[0], server[1], server[2], server[3], last_ciaddr[0], last_ciaddr[1], last_ciaddr[2], last_ciaddr[3], 0, 17,
                          static_cast<uint8_t>(ulen >> 8), static_cast<uint8_t>(ulen)};
    uint16_t us = static_cast<uint16_t>(~sum16(&ip[20], ulen, sum16(pseudo, 12)));
    if (us == 0) us = 0xFFFF;
    ip[26] = static_cast<uint8_t>(us >> 8), ip[27] = static_cast<uint8_t>(us);
    *reply = ip;
    return true;
  }
};

}  // namespace vpntest
