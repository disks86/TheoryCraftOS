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

// The parts of the VPN every protocol stands on: profile settings, address ranges, the inner-packet helpers (MSS clamping, ICMP "too
// big", IPv4 fragments), MS-CHAPv2 against RFC 2759 and RFC 3079, the tunnel interface carrying TCP and UDP between two network stacks,
// and NetworkStackSet's routing while a VPN is up (full and split tunnels, excluded ranges, the kill switch, DNS).
#include <algorithm>
#include <random>
#include <cstdio>
#include "Network/Checksum.hpp"
#include "Network/NetworkStackSet.hpp"
#include "Crypto/Rc4.hpp"
#include "Network/Vpn/DhcpInform.hpp"
#include "Network/Vpn/MsChapV2.hpp"
#include "Network/Vpn/VpnSettings.hpp"
#include "VpnDhcpServer.hpp"
#include "VpnHarness.hpp"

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

// ---------------------------------------------------------------- settings

static void test_settings() {
  TestAllocator a;
  VpnSettings s(a);
  CHECK(s.set("user", "alice"));
  CHECK(s.set("ca", "-----BEGIN CERTIFICATE-----\nMIIB\\x\r\n-----END CERTIFICATE-----\n"));
  CHECK(s.set_bool(keys::kFullTunnel, false));
  CHECK(s.set_uint(keys::kMtu, 1380));
  CHECK(!s.set("bad key", "x"));
  CHECK(!s.set("", "x"));
  CHECK(!s.set("k", StringView("a\0b", 3)));
  CHECK(str(s.get("user")) == "alice");
  CHECK(!s.get_bool(keys::kFullTunnel, true));
  CHECK(s.get_uint(keys::kMtu, 0) == 1380);
  CHECK(s.get_uint(keys::kMtu, 7, 1000) == 7);
  CHECK(s.get_bool("absent", true));
  String text(a);
  CHECK(s.serialize(&text));
  VpnSettings t(a);
  CHECK(t.parse(text.view()));
  CHECK(t.count() == s.count());
  for (uint32_t i = 0; i < s.count(); ++i) CHECK(str(t.get(s.key(i))) == str(s.value(i)));
  CHECK(s.set("user", ""));   // removes
  CHECK(!s.has("user"));
  // Lists
  uint64_t cursor = 0;
  StringView line;
  std::vector<std::string> lines;
  while (VpnSettings::next_line("  10.0.0.0/8\n\n 192.168.0.0/16  \r\n", &cursor, &line)) lines.push_back(str(line));
  CHECK(lines.size() == 2 && lines[0] == "10.0.0.0/8" && lines[1] == "192.168.0.0/16");
  // Broken text is refused, and leaves nothing half-read.
  CHECK(!t.parse("user=a\nnoequals\n"));
  CHECK(t.count() == 0);
  CHECK(!t.parse("a=1\na=2\n"));
  CHECK(!t.parse("a=bad\\q\n"));
  CHECK(!t.parse("a=ends\\"));
  // Truncations and bit flips of good text never crash and either parse or are refused whole.
  std::string good(text.c_str());
  for (size_t cut = 0; cut <= good.size(); ++cut) (void)t.parse(StringView(good.data(), cut));
  uint32_t seed = 7;
  for (int round = 0; round < 2000; ++round) {
    std::string flipped = good;
    seed = seed * 1103515245 + 12345;
    flipped[(seed >> 8) % flipped.size()] ^= static_cast<char>(1u << ((seed >> 4) % 8));
    if (t.parse(StringView(flipped.data(), flipped.size()))) {
      String again(a);
      CHECK(t.serialize(&again));
    } else {
      CHECK(t.count() == 0);
    }
  }
}

static void test_profiles() {
  TestAllocator a;
  VpnProfile p(a);
  const char* why = nullptr;
  CHECK(!valid_profile(p, &why) && why);
  CHECK(p.name.assign("Office"));
  CHECK(p.server.assign("vpn.example.com"));
  CHECK(valid_profile(p, &why));
  CHECK(str(p.host()) == "vpn.example.com");
  CHECK(p.effective_port() == 51820);
  p.protocol = VpnProtocol::OpenConnect;
  CHECK(p.server.assign("vpn.example.com/engineering"));
  CHECK(valid_profile(p, nullptr));
  CHECK(str(p.host()) == "vpn.example.com");
  p.protocol = VpnProtocol::Ikev2;
  CHECK(!valid_profile(p, nullptr));   // (a path only for AnyConnect)
  CHECK(p.server.assign("2001:db8::1"));
  CHECK(valid_profile(p, nullptr));
  CHECK(p.server.assign("[2001:db8::1]"));
  CHECK(valid_profile(p, nullptr) && str(p.host()) == "2001:db8::1");
  CHECK(p.server.assign("bad host!"));
  CHECK(!valid_profile(p, nullptr));
  CHECK(p.server.assign("10.1.2.3"));
  CHECK(p.settings.set(keys::kRoutes, "10.0.0.0/8\n172.16.0.0/12"));
  CHECK(valid_profile(p, nullptr));
  CHECK(p.settings.set(keys::kRoutes, "10.0.0.0/33"));
  CHECK(!valid_profile(p, nullptr));
  CHECK(p.settings.set(keys::kRoutes, ""));
  CHECK(p.settings.set(keys::kDns, "1.1.1.1\n2606:4700:4700::1111"));
  CHECK(valid_profile(p, nullptr));
  CHECK(p.settings.set(keys::kDns, "one.one"));
  CHECK(!valid_profile(p, nullptr));
  CHECK(p.settings.set(keys::kDns, ""));
  CHECK(p.settings.set(keys::kMtu, "100"));
  CHECK(!valid_profile(p, nullptr));
  CHECK(p.settings.set(keys::kMtu, "1280"));
  CHECK(valid_profile(p, nullptr));
  VpnProfile q(a);
  CHECK(q.assign(p) && str(q.name.view()) == "Office" && str(q.settings.get(keys::kMtu)) == "1280" && q.protocol == VpnProtocol::Ikev2);
  for (uint32_t i = 0; i < kVpnProtocolCount; ++i) {
    VpnProtocol back;
    CHECK(parse_protocol(protocol_key(static_cast<VpnProtocol>(i)), &back) && back == static_cast<VpnProtocol>(i));
    CHECK(protocol_name(static_cast<VpnProtocol>(i))[0] != 0);
  }
}

static void test_prefixes() {
  IpPrefix p;
  CHECK(parse_prefix("10.1.2.3/8", &p) && !p.address.v6 && p.length == 8 && p.address.ipv4 == Ipv4Address::make(10, 0, 0, 0));
  CHECK(p.contains(IpAddress(Ipv4Address::make(10, 200, 1, 1))) && !p.contains(IpAddress(Ipv4Address::make(11, 0, 0, 1))));
  CHECK(parse_prefix("0.0.0.0/0", &p) && p.contains(IpAddress(Ipv4Address::make(8, 8, 8, 8))));
  CHECK(parse_prefix("192.168.1.7", &p) && p.length == 32);
  CHECK(parse_prefix("2001:db8::77/32", &p) && p.address.v6 && p.length == 32);
  Ipv6Address inside;
  CHECK(parse_ipv6("2001:db8:ffff::1", &inside) && p.contains(IpAddress(inside)));
  CHECK(!p.contains(IpAddress(Ipv4Address::make(1, 2, 3, 4))));
  CHECK(!parse_prefix("10.0.0.0/", &p) && !parse_prefix("10.0.0.0/40", &p) && !parse_prefix("::/129", &p) && !parse_prefix("host/8", &p));
  char text[64];
  CHECK(parse_prefix("172.16.0.0/12", &p) && format_prefix(p, ArrayView<char>(text, sizeof text)) && std::string(text) == "172.16.0.0/12");
  CHECK(parse_prefix("fd00::/8", &p) && format_prefix(p, ArrayView<char>(text, sizeof text)) && std::string(text) == "fd00::/8");
  uint8_t length = 0;
  CHECK(netmask_length(Ipv4Address::make(255, 255, 255, 0), &length) && length == 24);
  CHECK(!netmask_length(Ipv4Address::make(255, 0, 255, 0), &length));
  CHECK(netmask_from_length(20) == Ipv4Address::make(255, 255, 240, 0));
}

// ---------------------------------------------------------------- inner packets

// An IPv4 TCP SYN from 10.99.0.2:40000 to 10.99.0.1:7 with an MSS option of `mss` (and window scale before it when `odd`, to move it).
static std::vector<uint8_t> tcp_syn(uint16_t mss, bool odd) {
  std::vector<uint8_t> p(20 + 20 + (odd ? 8 : 4), 0);
  p[0] = 0x45;
  p[2] = static_cast<uint8_t>(p.size() >> 8);
  p[3] = static_cast<uint8_t>(p.size());
  p[6] = 0x40;
  p[8] = 64;
  p[9] = kProtocolTcp;
  const uint8_t src[4] = {10, 99, 0, 2}, dst[4] = {10, 99, 0, 1};
  memcpy(&p[12], src, 4);
  memcpy(&p[16], dst, 4);
  uint16_t c = checksum_finish(checksum_add(0, ConstByteView(p.data(), 20)));
  p[10] = c >> 8;
  p[11] = c & 0xFF;
  uint8_t* t = &p[20];
  t[0] = 40000 >> 8, t[1] = 40000 & 0xFF, t[3] = 7;
  t[12] = static_cast<uint8_t>(((20 + (odd ? 8 : 4)) / 4) << 4);
  t[13] = 0x02;
  t[14] = 0xFF;
  uint8_t* o = t + 20;
  if (odd) {
    o[0] = 1;            // NOP
    o[1] = 2, o[2] = 4, o[3] = static_cast<uint8_t>(mss >> 8), o[4] = static_cast<uint8_t>(mss);
    o[5] = 1, o[6] = 1, o[7] = 0;
  } else {
    o[0] = 2, o[1] = 4, o[2] = static_cast<uint8_t>(mss >> 8), o[3] = static_cast<uint8_t>(mss);
  }
  const uint32_t length = static_cast<uint32_t>(p.size() - 20);
  uint32_t sum = pseudo_header_sum(Ipv4Address::make(10, 99, 0, 2), Ipv4Address::make(10, 99, 0, 1), kProtocolTcp, static_cast<uint16_t>(length));
  c = checksum_finish(checksum_add(sum, ConstByteView(t, length)));
  t[16] = c >> 8;
  t[17] = c & 0xFF;
  return p;
}

static bool tcp_checksum_good(const std::vector<uint8_t>& p) {
  const uint32_t length = static_cast<uint32_t>(p.size() - 20);
  const uint32_t sum = pseudo_header_sum(Ipv4Address::make(10, 99, 0, 2), Ipv4Address::make(10, 99, 0, 1), kProtocolTcp, static_cast<uint16_t>(length));
  return checksum_finish(checksum_add(sum, ConstByteView(p.data() + 20, length))) == 0;
}

static void test_packets() {
  for (bool odd : {false, true}) {
    std::vector<uint8_t> syn = tcp_syn(1460, odd);
    PacketInfo info;
    CHECK(parse_packet(ConstByteView(syn.data(), syn.size()), &info) && info.protocol == kProtocolTcp && info.dont_fragment && !info.fragment);
    CHECK(clamp_mss(ByteView(syn.data(), syn.size()), 1360));
    const uint32_t at = odd ? 20 + 20 + 3 : 20 + 20 + 2;
    CHECK(((syn[at] << 8) | syn[at + 1]) == 1360);
    CHECK(tcp_checksum_good(syn));
    CHECK(!clamp_mss(ByteView(syn.data(), syn.size()), 1400));   // (already smaller: left alone)
  }
  // Too big: IPv4 with DF gets "fragmentation needed" with the MTU, quoting the header and 8 bytes.
  std::vector<uint8_t> syn = tcp_syn(1460, false);
  uint8_t answer[1500];
  uint32_t n = make_too_big(ConstByteView(syn.data(), syn.size()), IpAddress(Ipv4Address::make(10, 99, 0, 254)), 1400, ByteView(answer));
  CHECK(n == 20 + 8 + 28);
  PacketInfo info;
  CHECK(parse_packet(ConstByteView(answer, n), &info) && info.protocol == kProtocolIcmp && info.destination == IpAddress(Ipv4Address::make(10, 99, 0, 2)));
  CHECK(answer[20] == 3 && answer[21] == 4 && ((answer[26] << 8) | answer[27]) == 1400);
  CHECK(checksum_finish(checksum_add(0, ConstByteView(answer + 20, n - 20))) == 0);
  // Never an error about an error.
  CHECK(make_too_big(ConstByteView(answer, n), IpAddress(Ipv4Address::make(10, 99, 0, 254)), 1400, ByteView(answer)) == 0);

  // Fragments: a 1400-byte datagram without DF cut at 576, put back together in any order.
  std::vector<uint8_t> big(1400, 0);
  big[0] = 0x45;
  big[2] = 1400 >> 8;
  big[3] = 1400 & 0xFF;
  big[4] = 0x12, big[5] = 0x34;
  big[8] = 64;
  big[9] = kProtocolUdp;
  big[12] = 10, big[13] = 99, big[15] = 2;
  big[16] = 10, big[17] = 99, big[19] = 1;
  for (size_t i = 20; i < big.size(); ++i) big[i] = static_cast<uint8_t>(i * 13);
  uint16_t c = checksum_finish(checksum_add(0, ConstByteView(big.data(), 20)));
  big[10] = c >> 8, big[11] = c & 0xFF;
  std::vector<std::vector<uint8_t>> pieces;
  CHECK(fragment_ipv4(ConstByteView(big.data(), big.size()), 576, [&](ConstByteView f) {
    pieces.emplace_back(f.data(), f.data() + f.size());
    return true;
  }));
  CHECK(pieces.size() == 3);
  for (auto& f : pieces) CHECK(f.size() <= 576);
  for (int order = 0; order < 6; ++order) {
    int idx[3] = {0, 1, 2};
    for (int k = 0; k < order; ++k) std::next_permutation(idx, idx + 3);
    Ipv4Reassembly r;
    uint8_t out[1500];
    uint32_t whole = 0;
    for (int k = 0; k < 3; ++k) whole = r.add(ConstByteView(pieces[idx[k]].data(), pieces[idx[k]].size()), 0, ByteView(out));
    CHECK(whole == 1400);
    CHECK(whole == 1400 && memcmp(out + 20, big.data() + 20, 1380) == 0);
    CHECK(whole == 1400 && checksum_finish(checksum_add(0, ConstByteView(out, 20))) == 0 && out[6] == 0 && out[7] == 0);
    CHECK(r.pending() == 0);
  }
  // DF set: not cut.
  big[6] = 0x40;
  c = 0;
  big[10] = big[11] = 0;
  c = checksum_finish(checksum_add(0, ConstByteView(big.data(), 20)));
  big[10] = c >> 8, big[11] = c & 0xFF;
  CHECK(!fragment_ipv4(ConstByteView(big.data(), big.size()), 576, [](ConstByteView) { return true; }));
  // Damaged fragments: truncations and bit flips never crash nor produce a datagram larger than allowed.
  Ipv4Reassembly r;
  uint8_t out[1500];
  uint32_t seed = 99;
  for (int round = 0; round < 5000; ++round) {
    seed = seed * 1103515245 + 12345;
    std::vector<uint8_t> f = pieces[(seed >> 16) % 3];
    if (seed & 1) f.resize((seed >> 3) % f.size());
    else f[(seed >> 5) % f.size()] ^= static_cast<uint8_t>(1u << ((seed >> 9) % 8));
    const uint32_t got = r.add(ConstByteView(f.data(), f.size()), static_cast<uint64_t>(round), ByteView(out));
    CHECK(got <= Ipv4Reassembly::kMaxDatagram);
    PacketInfo pi;
    (void)parse_packet(ConstByteView(f.data(), f.size()), &pi);
    (void)clamp_mss(ByteView(f.data(), f.size()), 1200);
  }
}

// ---------------------------------------------------------------- MS-CHAPv2 (RFC 2759 section 9.2, RFC 3079 section 3.5.3)

static std::vector<uint8_t> hex(const char* h) {
  std::vector<uint8_t> v;
  for (; h[0] && h[1]; h += 2) {
    while (*h == ' ') ++h;
    if (!h[0] || !h[1]) break;
    v.push_back(static_cast<uint8_t>(std::stoi(std::string(h, 2), nullptr, 16)));
  }
  return v;
}

static void test_mschapv2() {
  using namespace network::vpn::mschapv2;
  const auto auth_c = hex("5B5D7C7D7B3F2F3E3C2C602132262628"), peer_c = hex("21402324255E262A28295F2B3A337C7E");
  uint8_t authenticator[16], peer[16];
  memcpy(authenticator, auth_c.data(), 16);
  memcpy(peer, peer_c.data(), 16);
  uint8_t challenge[8];
  challenge_hash(peer, authenticator, "User", challenge);
  CHECK(std::vector<uint8_t>(challenge, challenge + 8) == hex("D02E4386BCE91226"));
  uint8_t hash[16], hash_hash[16];
  CHECK(nt_password_hash("clientPass", hash));
  CHECK(std::vector<uint8_t>(hash, hash + 16) == hex("44EBBA8D5312B8D611474411F56989AE"));
  hash_nt_password_hash(hash, hash_hash);
  CHECK(std::vector<uint8_t>(hash_hash, hash_hash + 16) == hex("41C00C584BD2D91C4017A2A12FA59F3F"));
  uint8_t response[24];
  CHECK(generate_nt_response(authenticator, peer, "User", "clientPass", response));
  CHECK(std::vector<uint8_t>(response, response + 24) == hex("82309ECD8D708B5EA08FAA3981CD83544233114A3D85D6DF"));
  // A Windows domain in front of the name does not change the response.
  uint8_t with_domain[24];
  CHECK(generate_nt_response(authenticator, peer, "OFFICE\\User", "clientPass", with_domain) && memcmp(with_domain, response, 24) == 0);
  char text[kAuthenticatorResponseChars];
  CHECK(generate_authenticator_response("clientPass", response, peer, authenticator, "User", text));
  CHECK(std::string(text, sizeof text) == "S=407A5589115FD0D6209F510FE9C04566932CDA56");
  CHECK(check_authenticator_response("clientPass", response, peer, authenticator, "User", "S=407a5589115fd0d6209f510fe9c04566932cda56"));
  CHECK(!check_authenticator_response("clientPass", response, peer, authenticator, "User", "S=407A5589115FD0D6209F510FE9C04566932CDA57"));
  CHECK(!check_authenticator_response("wrongPass", response, peer, authenticator, "User", "S=407A5589115FD0D6209F510FE9C04566932CDA56"));
  CHECK(!check_authenticator_response("clientPass", response, peer, authenticator, "User", "S=407A"));
  // RFC 3079 3.5.3: the master key and the 128-bit send key, which the RFC works out for the server (magic 3).
  uint8_t master[16];
  master_key(hash_hash, response, master);
  CHECK(std::vector<uint8_t>(master, master + 16) == hex("FDECE3717A8C838CB388E527AE3CDD31"));
  uint8_t server_send[16], client_receive[16], client_send[16], server_receive[16];
  CHECK(asymmetric_start_key(master, ByteView(server_send, 16), true, true));
  CHECK(std::vector<uint8_t>(server_send, server_send + 16) == hex("8B7CDC149B993A1BA118CB153F56DCCB"));
  CHECK(asymmetric_start_key(master, ByteView(client_receive, 16), false, false) && memcmp(server_send, client_receive, 16) == 0);
  CHECK(asymmetric_start_key(master, ByteView(client_send, 16), true, false));
  CHECK(std::vector<uint8_t>(client_send, client_send + 16) == hex("D5F0E9521E3EA9589645E86051C82226"));
  CHECK(asymmetric_start_key(master, ByteView(server_receive, 16), false, true) && memcmp(client_send, server_receive, 16) == 0);
  // EAP-MSCHAPv2's MSK (as hostapd and Windows derive it): the peer's send key, its receive key, then 32 zero bytes.
  uint8_t msk[64];
  CHECK(eap_msk("clientPass", response, msk));
  CHECK(memcmp(msk, client_send, 16) == 0 && memcmp(msk + 16, client_receive, 16) == 0);
  for (int i = 32; i < 64; ++i) CHECK(msk[i] == 0);
  // Not UTF-8: refused.
  CHECK(!nt_password_hash(StringView("\xC3\x28", 2), hash));
  CHECK(nt_password_hash("p\xC3\xA4ss\xF0\x9F\x94\x91", hash));   // (two-byte and four-byte characters)

  // Failure messages (RFC 2759 6), and every truncation of one.
  const std::string failure = "E=648 R=1 C=5B5D7C7D7B3F2F3E3C2C602132262628 V=3 M=Password expired now";
  const Failure f = parse_failure(StringView(failure.c_str(), failure.size()));
  CHECK(f.error == 648 && f.retry && f.have_challenge && f.version == 3 && memcmp(f.challenge, authenticator, 16) == 0);
  CHECK(std::string(f.text.data(), f.text.size()) == "Password expired now");
  const Failure g = parse_failure("E=691 R=0 V=3");
  CHECK(g.error == 691 && !g.retry && !g.have_challenge && g.text.empty());
  CHECK(parse_failure("").error == 691 && !parse_failure("E=x R=1").have_challenge);
  CHECK(!parse_failure("E=691 R=1 C=5B5D7C7D7B3F2F3E3C2C60213226262G").have_challenge);   // (not hex)
  CHECK(!parse_failure("XE=648 R=1").retry || parse_failure("XE=648 R=1").error == 691);
  for (size_t cut = 0; cut <= failure.size(); ++cut) (void)parse_failure(StringView(failure.c_str(), cut));
  CHECK(std::string(message_field("S=ABC M=hi there", 'M').data(), 8) == "hi there");

  // Change-Password (RFC 2759 7, 8.9 - 8.13). The block: the new password right-aligned in 512 random bytes, its length (little-endian),
  // all under RC4 with the old password's hash.
  struct Counting final : crypto::IRandom {
    uint8_t next = 1;
    bool fill(ByteView out) override {
      for (uint8_t& b : out) b = next++;
      return true;
    }
  } counting;
  uint8_t old_hash[16];
  CHECK(nt_password_hash("clientPass", old_hash));
  uint8_t block[kPasswordBlockBytes];
  CHECK(encrypt_password_block("newPass1", old_hash, counting, block));
  uint8_t clear[kPasswordBlockBytes];
  crypto::Rc4 rc4;
  CHECK(rc4.set_key(ConstByteView(old_hash, 16)) && rc4.apply(ConstByteView(block), ByteView(clear)));
  CHECK(clear[512] == 16 && clear[513] == 0 && clear[514] == 0 && clear[515] == 0);
  CHECK(memcmp(clear + 512 - 16, "n\0e\0w\0P\0a\0s\0s\0" "1\0", 16) == 0);
  CHECK(clear[0] == 1 && clear[495] == 240);   // (the random fill before it)
  uint8_t back[512];
  uint32_t back_length = 0;
  CHECK(decrypt_password_block(block, old_hash, back, &back_length) && back_length == 16 && memcmp(back, clear + 496, 16) == 0);
  // A length that is odd or past the block: refused.
  for (uint32_t bad : {17u, 514u, 0x10000u}) {
    clear[512] = static_cast<uint8_t>(bad), clear[513] = static_cast<uint8_t>(bad >> 8), clear[514] = static_cast<uint8_t>(bad >> 16);
    uint8_t forged[kPasswordBlockBytes];
    crypto::Rc4 r2;
    CHECK(r2.set_key(ConstByteView(old_hash, 16)) && r2.apply(ConstByteView(clear), ByteView(forged)));
    CHECK(!decrypt_password_block(forged, old_hash, back, &back_length));
  }
  // The old hash under the new one: DES with the new hash's first and second 7 bytes as keys (worked out here with crypto::Des).
  uint8_t new_hash[16], encrypted[16];
  CHECK(nt_password_hash("newPass1", new_hash));
  hash_encrypted_with_hash(old_hash, new_hash, encrypted);
  for (int half = 0; half < 2; ++half) {
    const uint8_t* k7 = new_hash + 7 * half;
    uint8_t k[8] = {k7[0]};
    for (int i = 1; i < 7; ++i) k[i] = static_cast<uint8_t>((k7[i - 1] << (8 - i)) | (k7[i] >> i));
    k[7] = static_cast<uint8_t>(k7[6] << 1);
    crypto::Des des;
    des.set_key(k);
    uint8_t expect[8];
    des.encrypt_block(old_hash + 8 * half, expect);
    CHECK(memcmp(expect, encrypted + 8 * half, 8) == 0);
  }
  // The whole packet's fields.
  uint8_t fields[kChangePasswordBytes], peer_challenge[16], nt[24];
  CHECK(change_password("clientPass", "newPass1", "User", authenticator, counting, peer_challenge, nt, fields));
  CHECK(memcmp(fields + 516, encrypted, 16) == 0 && memcmp(fields + 532, peer_challenge, 16) == 0 && memcmp(fields + 556, nt, 24) == 0);
  for (int i = 548; i < 556; ++i) CHECK(fields[i] == 0);
  CHECK(fields[580] == 0 && fields[581] == 0);
  uint8_t expect_nt[24];
  CHECK(generate_nt_response(authenticator, peer_challenge, "User", "newPass1", expect_nt) && memcmp(expect_nt, nt, 24) == 0);
  uint8_t sent_block[kPasswordBlockBytes];
  memcpy(sent_block, fields, sizeof sent_block);
  CHECK(decrypt_password_block(sent_block, old_hash, back, &back_length) && back_length == 16);
  CHECK(!change_password("clientPass", StringView("\xC3\x28", 2), "User", authenticator, counting, peer_challenge, nt, fields));
}

// ---------------------------------------------------------------- the tunnel interface between two stacks

// A tunnel that is a wire: what the client sends comes out at the far end at once, and back.
struct WireTunnel final : IVpnTunnel {
  VpnBed* bed;
  TunnelAddresses given;
  TunnelState state_ = TunnelState::Idle;
  uint64_t sent = 0;
  explicit WireTunnel(VpnBed* b) : bed(b) {
    given.ipv4 = Ipv4Address::make(10, 99, 0, 2);
    given.ipv4_prefix = 24;
    given.ipv6 = Ipv6Address::make(0xFD99, 0, 0, 0, 0, 0, 0, 2);
    given.ipv6_prefix = 64;
    given.mtu = 1400;
  }
  bool start() override {
    state_ = TunnelState::Up;
    return true;
  }
  void poll() override {}
  bool send_packet(ConstByteView p) override {
    ++sent;
    bed->tunnel_b.deliver(p);
    return true;
  }
  void stop() override { state_ = TunnelState::Closed; }
  TunnelState state() const override { return state_; }
  TunnelError error() const override { return TunnelError::None; }
  StringView error_text() const override { return StringView(); }
  const TunnelAddresses& addresses() const override { return given; }
  TunnelStatistics statistics() const override { return TunnelStatistics{}; }
};

static void test_tunnel_interface() {
  VpnBed bed;
  WireTunnel wire(&bed);
  bed.client = &wire;
  bed.server_send = [&](ConstByteView p) {
    bed.tunnel_a.deliver(p);
    return true;
  };
  CHECK(wire.start());
  bed.bring_up(wire.addresses());
  CHECK(bed.echo(60000));                 // IPv4 TCP both ways
  CHECK(bed.echo(30000, true));           // IPv6
  const TunnelInterface::Counters ca = bed.tunnel_a.counters(), cb = bed.tunnel_b.counters();
  CHECK(ca.arp_replies >= 1 && cb.arp_replies >= 1);
  CHECK(ca.neighbor_advertisements >= 1);
  CHECK(ca.mss_clamped >= 2);             // the SYNs of both connections (and the SYN-ACKs coming back)
  CHECK(bed.udp_round_trip(1300));
  // A UDP datagram larger than the tunnel takes (the stack sets DF): answered with "fragmentation needed", not carried.
  const uint64_t before = bed.tunnel_a.counters().too_big_sent;
  CHECK(!bed.udp_round_trip(1450, 2000));
  CHECK(bed.tunnel_a.counters().too_big_sent == before + 1);
  // Down: nothing more is taken.
  bed.tunnel_a.set_down();
  CHECK(!bed.tunnel_a.transmit(ConstByteView(reinterpret_cast<const uint8_t*>("0123456789abcdef"), 16)));
}

// ---------------------------------------------------------------- routing

static void test_routing() {
  TestAllocator a;
  FakeClock clock;
  Wire wire;
  wire.clock = &clock;
  FakeNic eth{&wire, 0, 1}, other{&wire, 1, 2};
  eth.peer = &other;
  other.peer = &eth;
  TunnelInterface tunnel(a);
  CHECK(tunnel.initialize());
  NetworkStackSet set(clock, a);
  CHECK(set.add(eth));
  CHECK(set.add(tunnel, NetworkStackSet::StackKind::Tunnel));
  CHECK(set.count() == 2 && set.kind(1) == NetworkStackSet::StackKind::Tunnel && set.index_of(set.at(1)) == 1);
  IpConfiguration lan;
  lan.address = Ipv4Address::make(192, 168, 1, 10);
  lan.netmask = Ipv4Address::make(255, 255, 255, 0);
  lan.gateway = Ipv4Address::make(192, 168, 1, 1);
  lan.dns = Ipv4Address::make(192, 168, 1, 1);
  set.at(0)->configure(lan);
  NetworkStack* phys = set.at(0);
  NetworkStack* vpn = set.at(1);
  const IpAddress internet(Ipv4Address::make(93, 184, 216, 34)), printer(Ipv4Address::make(192, 168, 1, 50)), server(Ipv4Address::make(203, 0, 113, 5)),
      corp(Ipv4Address::make(10, 20, 30, 40));
  // No VPN: everything by the physical interface; the tunnel's stack (no address) is never chosen.
  CHECK(set.route(internet) == phys && set.route(printer) == phys && set.default_stack() == phys && set.dns_stack("example.com") == phys);
  // The tunnel comes up with 10.99.0.2.
  TunnelAddresses t;
  t.ipv4 = Ipv4Address::make(10, 99, 0, 2);
  t.ipv4_prefix = 24;
  t.add_dns(IpAddress(Ipv4Address::make(10, 99, 0, 1)));
  tunnel.set_up(t);
  VpnBed::configure(*vpn, t);
  // Full tunnel, LAN allowed, the server excluded.
  TunnelRouting full;
  full.stack = 1;
  full.all_traffic = true;
  full.allow_lan = true;
  IpPrefix server_host{server, 32};
  full.add_excluded(server_host);
  set.set_tunnel_routing(full);
  CHECK(set.route(internet) == vpn);
  CHECK(set.route(printer) == phys);
  CHECK(set.route(server) == phys);
  CHECK(set.route_physical(internet) == phys);
  CHECK(set.default_stack() == vpn && set.dns_stack("anything.example") == vpn);
  CHECK(set.route(IpAddress(Ipv4Address::make(127, 0, 0, 1))) != nullptr);
  // IPv6 the tunnel does not carry: not leaked around a full tunnel.
  Ipv6Address v6;
  CHECK(parse_ipv6("2606:4700::1111", &v6));
  CHECK(set.route(IpAddress(v6)) == nullptr);
  // LAN not allowed: the printer goes through the tunnel too.
  full.allow_lan = false;
  set.set_tunnel_routing(full);
  CHECK(set.route(printer) == vpn && set.route(server) == phys);
  // Split tunnel: only 10.0.0.0/8, names under corp.example by the tunnel's DNS.
  TunnelRouting split;
  split.stack = 1;
  IpPrefix ten;
  CHECK(parse_prefix("10.0.0.0/8", &ten));
  split.add_included(ten);
  split.add_excluded(server_host);
  CHECK(split.add_domain("corp.example"));
  set.set_tunnel_routing(split);
  CHECK(set.route(corp) == vpn && set.route(internet) == phys && set.route(printer) == phys);
  CHECK(set.default_stack() == phys);
  CHECK(set.dns_stack("intranet.corp.example") == vpn && set.dns_stack("corp.example.") == vpn && set.dns_stack("notcorp.example") == phys &&
        set.dns_stack("example.com") == phys);
  CHECK(split.covers_name("A.Corp.Example") && !split.covers_name("xcorp.example"));
  // The kill switch with the tunnel down: nothing goes out but the server (to reconnect) and, with allow_lan, the LAN.
  TunnelRouting blocked;
  blocked.stack = -1;
  blocked.block_outside = true;
  blocked.allow_lan = true;
  blocked.add_excluded(server_host);
  set.set_tunnel_routing(blocked);
  CHECK(set.route(internet) == nullptr && set.route(corp) == nullptr);
  CHECK(set.route(server) == phys && set.route(printer) == phys);
  CHECK(set.default_stack() == nullptr && set.dns_stack("example.com") == nullptr);
  Ipv4Address resolved;
  CHECK(!set.resolve("example.com", 10, &resolved));
  // Cleared: as before.
  set.set_tunnel_routing(TunnelRouting{});
  CHECK(set.route(internet) == phys && set.default_stack() == phys);
  set.clear();
}

// TunnelAddresses' several addresses: the primary one of each version first, the others beside it, at most 8 more of each.
static void test_tunnel_addresses() {
  TunnelAddresses t;
  CHECK(t.address_count() == 0);
  CHECK(!t.add_address(IpAddress(), 24) && !t.add_address(IpAddress(Ipv4Address::make(224, 0, 0, 1)), 4) &&
        !t.add_address(IpAddress(Ipv4Address::make(127, 0, 0, 1)), 8) && !t.add_address(IpAddress(Ipv4Address::make(10, 0, 0, 1)), 33));
  CHECK(t.add_address(IpAddress(Ipv4Address::make(10, 1, 0, 2)), 24));
  CHECK(t.ipv4 == Ipv4Address::make(10, 1, 0, 2) && t.ipv4_prefix == 24 && t.extra_address_count == 0);
  Ipv6Address v6a, v6b;
  CHECK(parse_ipv6("fd01::2", &v6a) && parse_ipv6("fd01::3", &v6b));
  CHECK(t.add_address(IpAddress(v6a), 64) && t.ipv6 == v6a && t.ipv6_prefix == 64);
  CHECK(t.add_address(IpAddress(v6b), 64) && t.add_address(IpAddress(Ipv4Address::make(10, 1, 0, 3)), 24));
  CHECK(t.add_address(IpAddress(Ipv4Address::make(10, 1, 0, 3)), 24) && t.extra_address_count == 2);   // (once only)
  CHECK(t.address_count() == 4);
  CHECK(t.address_at(0) == (InterfaceAddress{IpAddress(Ipv4Address::make(10, 1, 0, 2)), 24}));
  CHECK(t.address_at(1) == (InterfaceAddress{IpAddress(Ipv4Address::make(10, 1, 0, 3)), 24}));
  CHECK(t.address_at(2) == (InterfaceAddress{IpAddress(v6a), 64}) && t.address_at(3) == (InterfaceAddress{IpAddress(v6b), 64}));
  CHECK(t.has_address(IpAddress(v6b)) && !t.has_address(IpAddress(Ipv4Address::make(10, 1, 0, 4))) && !t.has_address(IpAddress()));
  for (uint8_t i = 0; i < 7; ++i) CHECK(t.add_address(IpAddress(Ipv4Address::make(10, 2, 0, i + 1)), 24));
  CHECK(!t.add_address(IpAddress(Ipv4Address::make(10, 3, 0, 1)), 24));   // (8 more IPv4 ones already)
  CHECK(t.add_address(IpAddress(v6a), 64));                                // (one there: no room needed)
  TunnelAddresses copy = t;
  CHECK(copy.address_count() == t.address_count() && copy.address_at(9) == t.address_at(9));
}


// ---------------------------------------------------------------- DHCPINFORM through a tunnel (DhcpInform.hpp)

static uint16_t ones_sum(const uint8_t* p, size_t n, uint32_t sum = 0) { return DhcpInformServer::sum16(p, n, sum); }

static void test_dhcp_inform() {
  using State = DhcpInformClient::State;
  const Ipv4Address me = Ipv4Address::make(10, 99, 0, 2);
  TestRandom random{77};
  DhcpInformClient client;
  uint8_t packet[DhcpInformClient::kMaxPacket];
  CHECK(client.state() == State::Idle && client.poll(0, ByteView(packet)) == 0);
  client.start(me, "tcos", random, 1000);
  uint32_t n = client.poll(1000, ByteView(packet));
  CHECK(n > 300 && client.state() == State::Waiting && client.transmissions() == 1);
  // The IPv4 and UDP headers: from the tunnel address to the broadcast address, port 68 to 67, both checksums right.
  CHECK(packet[0] == 0x45 && uint32_t((packet[2] << 8) | packet[3]) == n && packet[8] == 128 && packet[9] == 17);
  CHECK(ones_sum(packet, 20) == 0xFFFF);
  CHECK(packet[12] == 10 && packet[13] == 99 && packet[14] == 0 && packet[15] == 2 && packet[16] == 255 && packet[19] == 255);
  CHECK(((packet[20] << 8) | packet[21]) == 68 && ((packet[22] << 8) | packet[23]) == 67 && uint32_t((packet[24] << 8) | packet[25]) == n - 20);
  {
    const uint8_t pseudo[12] = {10, 99, 0, 2, 255, 255, 255, 255, 0, 17, static_cast<uint8_t>((n - 20) >> 8), static_cast<uint8_t>(n - 20)};
    CHECK(ones_sum(packet + 20, n - 20, ones_sum(pseudo, 12)) == 0xFFFF);
  }
  // The DHCP message, as Windows' RAS client sends it.
  const uint8_t* m = packet + 28;
  CHECK(m[0] == 1 && m[1] == 8 && m[2] == 6 && m[3] == 0 && m[10] == 0 && m[11] == 0);   // op, htype 8, hlen 6, hops; flags 0
  CHECK(m[12] == 10 && m[13] == 99 && m[14] == 0 && m[15] == 2);                          // ciaddr
  CHECK(m[28] == 0x00 && m[29] == 0x53 && m[30] == 0x45 && m[31] == 0 && m[32] == 0 && m[33] == 0);
  CHECK(m[236] == 0x63 && m[237] == 0x82 && m[238] == 0x53 && m[239] == 0x63);
  std::vector<std::vector<uint8_t>> options(256);
  std::vector<uint8_t> codes;
  for (size_t i = 240; i < n - 28 && m[i] != 255;) {
    if (m[i] == 0) { ++i; continue; }
    codes.push_back(m[i]);
    options[m[i]].assign(m + i + 2, m + i + 2 + m[i + 1]);
    i += 2 + m[i + 1];
  }
  CHECK((codes == std::vector<uint8_t>{53, 61, 12, 60, 55}));
  CHECK(std::string(options[12].begin(), options[12].end()) == "tcos");
  CHECK((options[53] == std::vector<uint8_t>{8}));
  CHECK((options[61] == std::vector<uint8_t>{8, 0x00, 0x53, 0x45, 0, 0, 0}));
  CHECK(std::string(options[60].begin(), options[60].end()) == "MSFT 5.0");
  CHECK((options[55] == std::vector<uint8_t>{6, 44, 43, 1, 249, 15, 121, 33, 119}));

  // Retransmissions: about 4, 8, 16, 32 and 64 seconds apart (a second either way), then it gives up.
  uint64_t now = 1000, last = 1000;
  const uint64_t base[] = {4000, 8000, 16000, 32000, 64000};
  for (int k = 0; k < 4; ++k) {
    const uint64_t due = client.next_due_ms();
    CHECK(due >= last + base[k] - 1000 && due <= last + base[k] + 1000);
    CHECK(client.poll(due - 1, ByteView(packet)) == 0);
    now = due;
    CHECK(client.poll(now, ByteView(packet)) > 300 && client.transmissions() == uint32_t(k + 2));
    CHECK(uint64_t((packet[28 + 8] << 8) | packet[28 + 9]) == (now - 1000) / 1000);   // secs since the first
    last = now;
  }
  const uint64_t final_due = client.next_due_ms();
  CHECK(final_due >= last + 63000 && final_due <= last + 65000);
  CHECK(client.poll(final_due, ByteView(packet)) == 0 && client.state() == State::NoAnswer);

  // An answer from the RRAS-like server: option 249's routes, option 6, 15 (with Windows' NUL) and 119.
  DhcpInformServer server;
  server.routes = {{10, 20, 0, 0, 16}, {172, 16, 0, 0, 12, 10, 99, 0, 1}, {192, 0, 2, 9, 32}};
  server.dns = {{10, 20, 0, 53}, {10, 20, 0, 54}};
  server.domain = "corp.example";
  server.search = {"corp.example", "lab.corp.example"};
  client.start(me, "tcos", random, 0);
  n = client.poll(0, ByteView(packet));
  std::vector<uint8_t> reply;
  CHECK(server.handle(packet, n, &reply) && server.informs == 1 && !reply.empty());
  std::vector<uint8_t> good = reply;
  // other packets are not this client's: another transaction, another port, another address
  std::vector<uint8_t> other = reply;
  other[28 + 4] ^= 1;
  CHECK(!client.take(ConstByteView(other.data(), other.size())));
  other = reply;
  other[23] = 69;
  CHECK(!client.take(ConstByteView(other.data(), other.size())));
  other = reply;
  other[19] = 7;   // to 10.99.0.7 (the IP checksum is now wrong too)
  CHECK(!client.take(ConstByteView(other.data(), other.size())));
  // a broken UDP checksum: this transaction's, so taken away from the stack, but left out
  other = reply;
  other[28 + 300] ^= 0xFF;
  CHECK(client.take(ConstByteView(other.data(), other.size())) && client.state() == State::Waiting && !client.rejected().empty());
  CHECK(client.take(ConstByteView(reply.data(), reply.size())) && client.state() == State::Answered && client.rejected().empty());
  const DhcpInformResult& r = client.result();
  CHECK(r.route_source == DhcpInformResult::RouteSource::Classless249 && r.route_count == 3 && r.routes_dropped == 0);
  CHECK(r.routes[0].destination.address.ipv4 == Ipv4Address::make(10, 20, 0, 0) && r.routes[0].destination.length == 16);
  CHECK(r.routes[1].destination.length == 12 && r.routes[1].router == Ipv4Address::make(10, 99, 0, 1));
  CHECK(r.routes[2].destination.address.ipv4 == Ipv4Address::make(192, 0, 2, 9) && r.routes[2].destination.length == 32);
  CHECK(r.dns_count == 2 && r.dns[0] == Ipv4Address::make(10, 20, 0, 53) && r.dns[1] == Ipv4Address::make(10, 20, 0, 54));
  CHECK(str(r.domain_view()) == "corp.example" && r.server == Ipv4Address::make(10, 99, 0, 1));
  CHECK(r.search_bytes == 13 + 17 && std::string(r.search) == "corp.example" && std::string(r.search + 13) == "lab.corp.example");
  CHECK(client.take(ConstByteView(reply.data(), reply.size())) && client.state() == State::Answered);   // a copy: taken, the first stands

  // Both 121 and 249: the one that comes last counts (Windows Vista and later); the test server sends 121 first.
  server.send_121 = true;
  server.routes = {{10, 30, 0, 0, 16}};
  client.start(me, "tcos", random, 0);
  n = client.poll(0, ByteView(packet));
  CHECK(server.handle(packet, n, &reply) && client.take(ConstByteView(reply.data(), reply.size())) && client.state() == State::Answered);
  CHECK(client.result().route_source == DhcpInformResult::RouteSource::Classless249 && client.result().route_count == 1);
  // 121 alone
  server.send_249 = false;
  client.start(me, "tcos", random, 0);
  n = client.poll(0, ByteView(packet));
  CHECK(server.handle(packet, n, &reply) && client.take(ConstByteView(reply.data(), reply.size())));
  CHECK(client.result().route_source == DhcpInformResult::RouteSource::Classless121 && client.result().routes[0].destination.length == 16);
  server.send_249 = true;
  server.send_121 = false;

  // An invalid option 249 discards the whole message ([MS-DHCPE] 3.1.5.2): the client goes on waiting.
  server.raw_249 = {24, 10, 40};   // cut short
  client.start(me, "tcos", random, 0);
  n = client.poll(0, ByteView(packet));
  CHECK(server.handle(packet, n, &reply) && client.take(ConstByteView(reply.data(), reply.size())));
  CHECK(client.state() == State::Waiting && str(client.rejected()).find("249") != std::string::npos);
  server.raw_249.clear();

  // read_ack on its own: 249 then 121 takes 121; option 33 counts only without classless routes; a DHCPNAK is no answer.
  {
    uint8_t msg[600];
    const auto make = [&](std::initializer_list<std::vector<uint8_t>> opts, uint8_t type) {
      ByteWriter w{ByteView(msg)};
      dhcp::RequestHeader h;
      h.xid = 42;
      h.htype = 8;
      h.chaddr = ConstByteView(DhcpInformClient::kHardwareAddress);
      (void)dhcp::write_request_header(w, h);
      msg[0] = dhcp::kBootReply;
      const uint8_t t[] = {type};
      dhcp::write_option(w, dhcp::kOptionMessageType, ConstByteView(t));
      for (const auto& o : opts) dhcp::write_option(w, o[0], ConstByteView(o.data() + 1, o.size() - 1));
      dhcp::finish_message(w);
      return ConstByteView(msg, w.position());
    };
    DhcpInformResult res;
    const char* why = "";
    CHECK(DhcpInformClient::read_ack(make({{249, 8, 10, 0, 0, 0, 0}, {121, 16, 10, 9, 0, 0, 0, 0}}, dhcp::kAck), 42, &res, &why));
    CHECK(res.route_source == DhcpInformResult::RouteSource::Classless121 && res.route_count == 1 && res.routes[0].destination.length == 16);
    CHECK(DhcpInformClient::read_ack(make({{33, 10, 0, 0, 0, 10, 99, 0, 1}, {249, 8, 11, 0, 0, 0, 0}}, dhcp::kAck), 42, &res, &why));
    CHECK(res.route_source == DhcpInformResult::RouteSource::Classless249 && res.route_count == 1);
    CHECK(DhcpInformClient::read_ack(make({{33, 10, 0, 0, 0, 10, 99, 0, 1}, {3, 10, 99, 0, 1}}, dhcp::kAck), 42, &res, &why));
    CHECK(res.route_source == DhcpInformResult::RouteSource::Classful33 && res.route_count == 1 && res.routes[0].destination.length == 8);
    CHECK(!DhcpInformClient::read_ack(make({}, dhcp::kNak), 42, &res, &why) && std::string(why).find("DHCPACK") != std::string::npos);
    CHECK(!DhcpInformClient::read_ack(make({}, dhcp::kAck), 43, &res, &why));
    // a malformed option 6 or 119 is left out, the rest used
    CHECK(DhcpInformClient::read_ack(make({{6, 10, 0, 0}, {119, 3, 'a', 'b'}, {15, 'x', '.', 'y'}}, dhcp::kAck), 42, &res, &why));
    CHECK(res.dns_count == 0 && res.search_bytes == 0 && str(res.domain_view()) == "x.y");
  }

  // Cut and bit-flipped answers through take(): never a fault, and anything taken as the answer is sound.
  std::mt19937 rng(2131);
  for (int round = 0; round < 3000; ++round) {
    std::vector<uint8_t> copy = good;
    const int flips = 1 + int(rng() % 3);
    for (int f = 0; f < flips; ++f) copy[28 + rng() % (copy.size() - 28)] ^= static_cast<uint8_t>(1u << (rng() % 8));
    if (round % 3 == 0) copy.resize(rng() % (copy.size() + 1));
    // (the IP header kept whole and its checksum right, so the flips reach DHCP; the UDP checksum is cleared so they are read)
    if (copy.size() >= 28) {
      const uint16_t total = static_cast<uint16_t>(copy.size());
      copy[2] = static_cast<uint8_t>(total >> 8), copy[3] = static_cast<uint8_t>(total);
      copy[10] = copy[11] = 0;
      const uint16_t hs = static_cast<uint16_t>(~ones_sum(copy.data(), 20));
      copy[10] = static_cast<uint8_t>(hs >> 8), copy[11] = static_cast<uint8_t>(hs);
      copy[26] = copy[27] = 0;
      const uint16_t ulen = static_cast<uint16_t>(copy.size() - 20);
      copy[24] = static_cast<uint8_t>(ulen >> 8), copy[25] = static_cast<uint8_t>(ulen);
    }
    client.start(me, "tcos", random, 0);
    (void)client.poll(0, ByteView(packet));
    // (the transaction ID differs per start: put this one's in)
    if (copy.size() >= 28 + 8) {
      const uint32_t xid = client.transaction();
      copy[28 + 4] = static_cast<uint8_t>(xid >> 24), copy[28 + 5] = static_cast<uint8_t>(xid >> 16), copy[28 + 6] = static_cast<uint8_t>(xid >> 8),
      copy[28 + 7] = static_cast<uint8_t>(xid);
    }
    (void)client.take(ConstByteView(copy.data(), copy.size()));
    if (client.state() == State::Answered) {
      const DhcpInformResult& got = client.result();
      CHECK(got.route_count <= DhcpInformResult::kMaxRoutes && got.dns_count <= DhcpInformResult::kMaxDns);
      for (uint32_t i = 0; i < got.route_count; ++i) CHECK(got.routes[i].destination.length <= 32);
      CHECK(got.search_bytes == 0 || got.search[got.search_bytes - 1] == 0);
    }
  }
}

int main() {
  test_tunnel_addresses();
  test_dhcp_inform();
  test_settings();
  test_profiles();
  test_prefixes();
  test_packets();
  test_mschapv2();
  test_tunnel_interface();
  test_routing();
  if (g_failures) {
    std::fprintf(stderr, "VpnCoreTest: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("VpnCoreTest: all passed\n");
  return 0;
}
