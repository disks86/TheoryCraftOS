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

#include "Network/Vpn/EthernetAdapter.hpp"

#include "Crypto/Crypto.hpp"
#include "Network/Checksum.hpp"
#include "Utility/ByteStream.hpp"

namespace network::vpn {

using hardware::MacAddress;

namespace {
constexpr MacAddress kBroadcastMac = {{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}};
constexpr uint16_t kArpHardwareEthernet = 1, kArpRequest = 1, kArpReply = 2;
constexpr uint8_t kNeighborSolicitation = 135, kNeighborAdvertisement = 136;
constexpr uint8_t kOptionSourceLinkLayer = 1, kOptionTargetLinkLayer = 2;
constexpr uint16_t kDhcpClientPort = 68;

bool zero_mac(const MacAddress& m) {
  uint8_t any = 0;
  for (uint8_t b : m.bytes) any |= b;
  return any == 0;
}

uint32_t prefix_mask(uint8_t length) { return length == 0 ? 0 : length >= 32 ? 0xFFFFFFFFu : ~(0xFFFFFFFFu >> length); }

// ff02::1:ffXX:XXXX for `target`
Ipv6Address solicited_node(const Ipv6Address& target) {
  Ipv6Address a = Ipv6Address::make(0xFF02, 0, 0, 0, 0, 1, 0xFF00, 0);
  a.bytes[13] = target.bytes[13];
  a.bytes[14] = target.bytes[14];
  a.bytes[15] = target.bytes[15];
  return a;
}

int hex_digit(char c) {
  if (static_cast<uint8_t>(c - '0') < 10) return c - '0';
  const char lower = static_cast<char>(c | 0x20);
  if (static_cast<uint8_t>(lower - 'a') < 6) return lower - 'a' + 10;
  return -1;
}
}  // namespace

MacAddress multicast_mac(const IpAddress& group) {
  if (group.v6) return MacAddress{{0x33, 0x33, group.ipv6.bytes[12], group.ipv6.bytes[13], group.ipv6.bytes[14], group.ipv6.bytes[15]}};
  return MacAddress{{0x01, 0x00, 0x5E, static_cast<uint8_t>(group.ipv4.octets[1] & 0x7F), group.ipv4.octets[2], group.ipv4.octets[3]}};
}

MacAddress stable_mac(ConstByteView seed) {
  uint8_t digest[32];
  crypto::hash(crypto::HashKind::Sha256, seed, digest);
  MacAddress mac{{digest[0], digest[1], digest[2], digest[3], digest[4], digest[5]}};
  mac.bytes[0] = static_cast<uint8_t>((mac.bytes[0] & 0xFC) | 0x02);   // locally administered, unicast
  return mac;
}

bool parse_mac(StringView text, MacAddress* out) {
  const StringView t = text.trimmed();
  if (t.size() != 17) return false;
  MacAddress m{};
  for (uint32_t i = 0; i < 6; ++i) {
    const int hi = hex_digit(t[i * 3]), lo = hex_digit(t[i * 3 + 1]);
    if (hi < 0 || lo < 0) return false;
    if (i < 5 && t[i * 3 + 2] != ':' && t[i * 3 + 2] != '-') return false;
    m.bytes[i] = static_cast<uint8_t>(hi << 4 | lo);
  }
  if (m.bytes[0] & 1) return false;   // (a group address cannot be a host's)
  *out = m;
  return true;
}

EthernetAdapter::EthernetAdapter(allocators::IAllocator& allocator, IEthernetTunnel& tunnel, const MacAddress& mac)
    : allocator_(allocator), tunnel_(tunnel), mac_(mac), frame_(allocator) {
  // fe80::/64 with the modified EUI-64 (RFC 4291 appendix A): the MAC address with ff:fe in the middle and the U/L bit flipped
  link_local_ = Ipv6Address::make(0xFE80, 0, 0, 0, 0, 0, 0, 0);
  link_local_.bytes[8] = static_cast<uint8_t>(mac.bytes[0] ^ 0x02);
  link_local_.bytes[9] = mac.bytes[1];
  link_local_.bytes[10] = mac.bytes[2];
  link_local_.bytes[11] = 0xFF;
  link_local_.bytes[12] = 0xFE;
  link_local_.bytes[13] = mac.bytes[3];
  link_local_.bytes[14] = mac.bytes[4];
  link_local_.bytes[15] = mac.bytes[5];
}

EthernetAdapter::~EthernetAdapter() { stop_dhcp(); }

void EthernetAdapter::set_ipv4(Ipv4Address address, uint8_t prefix, Ipv4Address gateway) {
  ipv4_ = address;
  prefix4_ = prefix > 32 ? 32 : prefix;
  gateway4_ = gateway;
}

void EthernetAdapter::set_ipv6(const Ipv6Address& address, uint8_t prefix, const Ipv6Address& gateway) {
  ipv6_ = address;
  prefix6_ = prefix > 128 ? 128 : prefix;
  gateway6_ = gateway;
}

bool EthernetAdapter::is_our_ipv6(const Ipv6Address& a) const { return a == link_local_ || (!ipv6_.is_unspecified() && a == ipv6_); }

void EthernetAdapter::flush() {
  for (Neighbor& n : neighbors_) n = Neighbor();
  for (Waiting& w : waiting_) w.used = false;
}

// ------------------------------------------------------------------------------------------------ the neighbor cache

EthernetAdapter::Neighbor* EthernetAdapter::find(const IpAddress& address) {
  for (Neighbor& n : neighbors_)
    if (n.used && n.address == address) return &n;
  return nullptr;
}

const EthernetAdapter::Neighbor* EthernetAdapter::find(const IpAddress& address) const {
  for (const Neighbor& n : neighbors_)
    if (n.used && n.address == address) return &n;
  return nullptr;
}

bool EthernetAdapter::neighbor(const IpAddress& address, MacAddress* out) const {
  const Neighbor* n = find(address);
  if (!n || !n->resolved) return false;
  *out = n->mac;
  return true;
}

EthernetAdapter::Neighbor* EthernetAdapter::entry(const IpAddress& address) {
  if (Neighbor* n = find(address)) return n;
  // a free entry, else the one confirmed longest ago (an unanswered one first: it is probably gone)
  Neighbor* victim = nullptr;
  for (Neighbor& e : neighbors_) {
    if (!e.used) {
      victim = &e;
      break;
    }
    if (!victim || (victim->resolved && !e.resolved) || (victim->resolved == e.resolved && e.confirmed_ms < victim->confirmed_ms)) victim = &e;
  }
  if (victim->used) {
    for (Waiting& w : waiting_) {
      if (w.used && w.next_hop == victim->address) {
        w.used = false;
        ++stats_.unresolved_dropped;
      }
    }
  }
  *victim = Neighbor();
  victim->used = true;
  victim->address = address;
  return victim;
}

EthernetAdapter::Neighbor* EthernetAdapter::learn(const IpAddress& address, const MacAddress& mac, bool create) {
  if (address.is_unspecified() || address.is_multicast() || (mac.bytes[0] & 1) || zero_mac(mac)) return nullptr;
  Neighbor* n = create ? entry(address) : find(address);
  if (!n) return nullptr;
  n->mac = mac;
  n->resolved = true;
  n->confirmed_ms = now_ms();
  n->asked = 0;
  release_waiting(*n);
  return n;
}

bool EthernetAdapter::next_hop(const IpAddress& destination, IpAddress* hop, MacAddress* mac, bool* known) const {
  *known = false;
  *hop = destination;
  if (destination.v6) {
    const Ipv6Address& d = destination.ipv6;
    if (d.is_multicast()) {
      *mac = multicast_mac(destination);
      *known = true;
      return true;
    }
    const bool on_link = d.is_link_local() || (!ipv6_.is_unspecified() && d.in_prefix(ipv6_, prefix6_));
    if (!on_link && !gateway6_.is_unspecified()) *hop = IpAddress(gateway6_);
    return true;
  }
  const Ipv4Address d = destination.ipv4;
  const uint32_t mask = prefix_mask(prefix4_);
  const bool subnet_broadcast = !ipv4_.is_unspecified() && prefix4_ < 31 && (d.value() & mask) == (ipv4_.value() & mask) && (d.value() | mask) == 0xFFFFFFFFu;
  if (d.is_limited_broadcast() || subnet_broadcast) {
    *mac = kBroadcastMac;
    *known = true;
    return true;
  }
  if (d.is_multicast()) {
    *mac = multicast_mac(destination);
    *known = true;
    return true;
  }
  const bool on_link = !ipv4_.is_unspecified() && (d.value() & mask) == (ipv4_.value() & mask);
  if (!on_link && !gateway4_.is_unspecified()) *hop = IpAddress(gateway4_);
  return true;
}

void EthernetAdapter::solicit(Neighbor& n) {
  n.asked_ms = now_ms();
  ++n.asked;
  if (!n.address.v6) {
    // an ARP request from our address (0.0.0.0 while there is none: an ARP probe, RFC 5227)
    uint8_t arp[28];
    ByteWriter out{ByteView(arp)};
    out.be16(kArpHardwareEthernet);
    out.be16(kEtherTypeIpv4);
    out.u8(6);
    out.u8(4);
    out.be16(kArpRequest);
    mac_.write(out);
    ipv4_.write(out);
    out.zeros(6);
    n.address.ipv4.write(out);
    (void)send_ethernet(kBroadcastMac, kEtherTypeArp, out.written());
    return;
  }
  // a neighbor solicitation to the solicited-node address, with our link-layer address
  const Ipv6Address source = ipv6_.is_unspecified() || n.address.ipv6.is_link_local() ? link_local_ : ipv6_;
  const Ipv6Address group = solicited_node(n.address.ipv6);
  uint8_t packet[40 + 32];
  ByteWriter out{ByteView(packet)};
  out.be32(0x60000000u);
  out.be16(32);
  out.u8(kProtocolIcmpv6);
  out.u8(255);
  source.write(out);
  group.write(out);
  const uint64_t icmp_at = out.position();
  out.u8(kNeighborSolicitation);
  out.u8(0);
  out.be16(0);
  out.be32(0);
  n.address.ipv6.write(out);
  out.u8(kOptionSourceLinkLayer);
  out.u8(1);
  mac_.write(out);
  if (!out.ok()) [[unlikely]] return;
  const ConstByteView icmp = ConstByteView(out.written()).subview(icmp_at);
  const uint16_t sum = checksum_finish(checksum_add(pseudo_header_sum(source, group, kProtocolIcmpv6, static_cast<uint32_t>(icmp.size())), icmp));
  const uint8_t s[2] = {static_cast<uint8_t>(sum >> 8), static_cast<uint8_t>(sum)};
  out.patch_bytes(icmp_at + 2, ConstByteView(s));
  (void)send_ethernet(multicast_mac(IpAddress(group)), kEtherTypeIpv6, out.written());
}

void EthernetAdapter::release_waiting(const Neighbor& n) {
  for (Waiting& w : waiting_) {
    if (!w.used || w.next_hop != n.address) continue;
    w.used = false;
    ByteView frame = w.frame->writable_view();
    frame.first(6).copy_from(ConstByteView(n.mac.bytes));
    if (tunnel_.send_frame(frame)) ++stats_.frames_out;
  }
}

// ------------------------------------------------------------------------------------------------ sending

bool EthernetAdapter::send_ethernet(const MacAddress& destination, uint16_t ether_type, ConstByteView payload) {
  frame_.clear();
  const uint8_t type[2] = {static_cast<uint8_t>(ether_type >> 8), static_cast<uint8_t>(ether_type)};
  if (!frame_.append(ConstByteView(destination.bytes)) || !frame_.append(ConstByteView(mac_.bytes)) || !frame_.append(ConstByteView(type)) || !frame_.append(payload))
    [[unlikely]] return false;
  if (!tunnel_.send_frame(frame_.view())) return false;
  ++stats_.frames_out;
  return true;
}

bool EthernetAdapter::send_or_hold(const IpAddress& destination, uint16_t ether_type, ConstByteView packet) {
  IpAddress hop;
  MacAddress mac{};
  bool known = false;
  if (!next_hop(destination, &hop, &mac, &known)) [[unlikely]] return false;
  Neighbor* n = known ? nullptr : find(hop);
  const uint64_t t = now_ms();
  if (n && n->resolved && t - n->confirmed_ms < kReachableMs) {
    known = true;
    mac = n->mac;
  }
  if (known) return send_ethernet(mac, ether_type, packet);
  // the next hop is to be asked for: hold the packet (the oldest waiting one goes when there is no room)
  if (!n) {
    if (hop.is_unspecified()) [[unlikely]] return false;
    n = entry(hop);
  } else if (n->resolved) {
    n->resolved = false;   // (stale: asked again)
    n->asked = 0;
  }
  Waiting* slot = nullptr;
  for (Waiting& w : waiting_)
    if (!w.used) {
      slot = &w;
      break;
    }
  if (!slot) {
    ++stats_.unresolved_dropped;
    slot = &waiting_[0];
  }
  if (!slot->frame) {
    slot->frame = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
    if (!slot->frame) [[unlikely]] return false;
  }
  ByteBuffer& f = *slot->frame;
  f.clear();
  const uint8_t type[2] = {static_cast<uint8_t>(ether_type >> 8), static_cast<uint8_t>(ether_type)};
  if (!f.put_zeros(6) || !f.append(ConstByteView(mac_.bytes)) || !f.append(ConstByteView(type)) || !f.append(packet)) [[unlikely]] return false;
  slot->used = true;
  slot->next_hop = hop;
  if (n->asked == 0 || t - n->asked_ms >= kSolicitIntervalMs) solicit(*n);
  return true;   // (as IIpLayer says: a packet waiting for an answer counts as sent)
}

bool EthernetAdapter::send_packet(ConstByteView ip) {
  if (ip.empty()) [[unlikely]] return false;
  const uint8_t version = ip[0] >> 4;
  if (version == 4) {
    if (ip.size() < 20) [[unlikely]] return false;
    return send_or_hold(IpAddress(Ipv4Address::make(ip[16], ip[17], ip[18], ip[19])), kEtherTypeIpv4, ip);
  }
  if (version == 6) {
    if (ip.size() < 40) [[unlikely]] return false;
    Ipv6Address d;
    ByteView(d.bytes).copy_from(ip.subview(24, 16));
    return send_or_hold(IpAddress(d), kEtherTypeIpv6, ip);
  }
  return false;
}

bool EthernetAdapter::send_ip(Ipv4Address destination, uint8_t protocol, ConstByteView payload) {
  return send_ip_from(ipv4_, destination, protocol, payload, false);
}

bool EthernetAdapter::send_ip_from(Ipv4Address source, Ipv4Address destination, uint8_t protocol, ConstByteView payload, bool link_broadcast) {
  if (payload.size() > max_payload()) [[unlikely]] return false;
  uint8_t packet[1500];
  ByteWriter out{ByteView(packet)};
  out.u8(0x45);
  out.u8(0);
  out.be16(static_cast<uint16_t>(20 + payload.size()));
  out.be16(ip_id_++);
  out.be16(0);
  out.u8(64);
  out.u8(protocol);
  out.be16(0);
  source.write(out);
  destination.write(out);
  const uint64_t body_at = out.position();
  out.bytes(payload);
  if (!out.ok()) [[unlikely]] return false;
  ByteView written = out.written();
  const uint16_t header_sum = checksum_finish(checksum_add(0, ConstByteView(written).first(20)));
  written[10] = static_cast<uint8_t>(header_sum >> 8);
  written[11] = static_cast<uint8_t>(header_sum);
  if (protocol == kProtocolUdp && payload.size() >= 8) {   // the UDP checksum (the socket leaves it zero for the IP layer)
    ByteView udp = written.subview(body_at);
    udp[6] = udp[7] = 0;
    uint16_t sum = checksum_finish(checksum_add(pseudo_header_sum(source, destination, kProtocolUdp, static_cast<uint16_t>(udp.size())), udp));
    if (sum == 0) sum = 0xFFFF;
    udp[6] = static_cast<uint8_t>(sum >> 8);
    udp[7] = static_cast<uint8_t>(sum);
  }
  if (link_broadcast) return send_ethernet(kBroadcastMac, kEtherTypeIpv4, written);
  return send_or_hold(IpAddress(destination), kEtherTypeIpv4, written);
}

// ------------------------------------------------------------------------------------------------ receiving

void EthernetAdapter::receive_frame(ConstByteView frame) {
  if (frame.size() < hardware::kEthernetHeaderSize) [[unlikely]] {
    ++stats_.malformed;
    return;
  }
  ++stats_.frames_in;
  MacAddress destination{}, source{};
  ByteView(destination.bytes).copy_from(frame.first(6));
  ByteView(source.bytes).copy_from(frame.subview(6, 6));
  uint16_t type = static_cast<uint16_t>(frame[12] << 8 | frame[13]);
  ConstByteView payload = frame.subview(hardware::kEthernetHeaderSize);
  if (type == 0x8100 && payload.size() >= 4) {   // an 802.1Q tag (priority only, VLAN 0, as some bridges add): looked through
    if ((static_cast<uint16_t>(payload[0] << 8 | payload[1]) & 0x0FFF) != 0) {
      ++stats_.not_for_us;
      return;
    }
    type = static_cast<uint16_t>(payload[2] << 8 | payload[3]);
    payload = payload.subview(4);
  }
  const bool for_us = destination == mac_;
  const bool group = (destination.bytes[0] & 1) != 0;   // broadcast and multicast
  if (!for_us && !group) {
    ++stats_.not_for_us;   // (a bridged network's traffic for another host)
    return;
  }
  if (source == mac_) return;   // (our own broadcast, sent back by the bridge)
  if (type == kEtherTypeArp) return handle_arp(payload);
  if (type == kEtherTypeIpv4) return handle_ipv4(payload, for_us);
  if (type == kEtherTypeIpv6) return handle_ipv6(payload);
  ++stats_.not_for_us;   // (another protocol: nothing for an IP stack)
}

void EthernetAdapter::handle_arp(ConstByteView payload) {
  ByteReader in(payload);
  const uint16_t hardware_type = in.be16(), protocol_type = in.be16();
  const uint8_t hlen = in.u8(), plen = in.u8();
  const uint16_t op = in.be16();
  const MacAddress sender_mac = MacAddress::read(in);
  const Ipv4Address sender_ip = Ipv4Address::read(in);
  (void)MacAddress::read(in);
  const Ipv4Address target_ip = Ipv4Address::read(in);
  if (!in.ok() || hardware_type != kArpHardwareEthernet || protocol_type != kEtherTypeIpv4 || hlen != 6 || plen != 4) [[unlikely]] {
    ++stats_.malformed;
    return;
  }
  // RFC 826: update an entry the sender has; add one when the request is for us
  const bool to_us = !ipv4_.is_unspecified() && target_ip == ipv4_;
  if (!sender_ip.is_unspecified() && sender_ip != ipv4_) (void)learn(IpAddress(sender_ip), sender_mac, to_us);
  if (op != kArpRequest || !to_us) return;
  uint8_t reply[28];
  ByteWriter out{ByteView(reply)};
  out.be16(kArpHardwareEthernet);
  out.be16(kEtherTypeIpv4);
  out.u8(6);
  out.u8(4);
  out.be16(kArpReply);
  mac_.write(out);
  ipv4_.write(out);
  sender_mac.write(out);
  sender_ip.write(out);
  if (send_ethernet(sender_mac, kEtherTypeArp, out.written())) ++stats_.arp_requests_answered;
}

void EthernetAdapter::handle_ipv4(ConstByteView packet, bool for_our_mac) {
  if (packet.size() < 20 || (packet[0] >> 4) != 4) [[unlikely]] {
    ++stats_.malformed;
    return;
  }
  const uint32_t header = (packet[0] & 0x0F) * 4u, total = static_cast<uint32_t>(packet[2] << 8 | packet[3]);
  if (header < 20 || total < header || total > packet.size()) [[unlikely]] {
    ++stats_.malformed;
    return;
  }
  packet = packet.first(total);   // (without the Ethernet padding)
  const Ipv4Address destination = Ipv4Address::make(packet[16], packet[17], packet[18], packet[19]);
  // DHCP answers for our client (to its port, before it has an address and after)
  if (dhcp_ && packet[9] == kProtocolUdp && total >= header + 8 && (packet[6] & 0x3F) == 0 && packet[7] == 0) {
    const ConstByteView udp = packet.subview(header);
    if (static_cast<uint16_t>(udp[2] << 8 | udp[3]) == kDhcpClientPort) {
      const uint32_t length = static_cast<uint32_t>(udp[4] << 8 | udp[5]);
      if (length >= 8 && length <= udp.size()) {
        const Ipv4Address source = Ipv4Address::make(packet[12], packet[13], packet[14], packet[15]);
        dhcp_socket_->deliver(IpAddress(source), static_cast<uint16_t>(udp[0] << 8 | udp[1]), IpAddress(destination), udp.subview(8, length - 8));
      }
      return;
    }
  }
  const uint32_t mask = prefix_mask(prefix4_);
  const bool ours = !ipv4_.is_unspecified() && destination == ipv4_;
  const bool broadcast = destination.is_limited_broadcast() ||
                         (!ipv4_.is_unspecified() && prefix4_ < 31 && (destination.value() & mask) == (ipv4_.value() & mask) && (destination.value() | mask) == 0xFFFFFFFFu);
  if (!(ours && for_our_mac) && !broadcast && !destination.is_multicast()) {
    ++stats_.not_for_us;
    return;
  }
  if (ipv4_.is_unspecified()) return;   // (no address yet: nothing for the stack)
  tunnel_.deliver_packet(packet);
}

void EthernetAdapter::handle_ipv6(ConstByteView packet) {
  if (packet.size() < 40 || (packet[0] >> 4) != 6) [[unlikely]] {
    ++stats_.malformed;
    return;
  }
  const uint32_t length = static_cast<uint32_t>(packet[4] << 8 | packet[5]);
  if (length > packet.size() - 40) [[unlikely]] {
    ++stats_.malformed;
    return;
  }
  packet = packet.first(40 + length);
  Ipv6Address source, destination;
  ByteView(source.bytes).copy_from(packet.subview(8, 16));
  ByteView(destination.bytes).copy_from(packet.subview(24, 16));
  if (packet[6] == kProtocolIcmpv6 && length >= 4) {
    const uint8_t type = packet[40];
    if (type == kNeighborSolicitation || type == kNeighborAdvertisement) {
      if (!handle_ndp(source, destination, packet[7], packet.subview(40))) ++stats_.malformed;
      return;
    }
  }
  const bool ours = is_our_ipv6(destination);
  const bool group = destination.is_multicast();
  if (!ours && !group) {
    ++stats_.not_for_us;
    return;
  }
  tunnel_.deliver_packet(packet);
}

bool EthernetAdapter::handle_ndp(const Ipv6Address& source, const Ipv6Address& destination, uint8_t hop_limit, ConstByteView icmp) {
  // RFC 4861 7.1.1 / 7.1.2: hop limit 255, code 0, a valid checksum, at least 24 bytes, a target that is not multicast
  if (hop_limit != 255 || icmp.size() < 24 || icmp[1] != 0) return false;
  if (checksum_finish(checksum_add(pseudo_header_sum(source, destination, kProtocolIcmpv6, static_cast<uint32_t>(icmp.size())), icmp)) != 0) return false;
  Ipv6Address target;
  ByteView(target.bytes).copy_from(icmp.subview(8, 16));
  if (target.is_multicast()) return false;
  // the link-layer address option
  MacAddress option_mac{};
  bool have_mac = false;
  for (uint64_t at = 24; at < icmp.size();) {
    if (icmp.size() - at < 2) return false;
    const uint32_t option_length = icmp[at + 1] * 8u;
    if (option_length == 0 || option_length > icmp.size() - at) return false;
    const uint8_t want = icmp[0] == kNeighborSolicitation ? kOptionSourceLinkLayer : kOptionTargetLinkLayer;
    if (icmp[at] == want && option_length >= 8) {
      ByteView(option_mac.bytes).copy_from(icmp.subview(at + 2, 6));
      have_mac = true;
    }
    at += option_length;
  }
  if (icmp[0] == kNeighborSolicitation) {
    if (source.is_unspecified() && have_mac) return false;   // (duplicate address detection carries no source link-layer address)
    if (!is_our_ipv6(target)) return true;                    // (for another host)
    if (!source.is_unspecified() && have_mac) (void)learn(IpAddress(source), option_mac, true);
    // the answer: to the soliciting host, or to all nodes for duplicate address detection
    const bool dad = source.is_unspecified();
    const Ipv6Address to = dad ? Ipv6Address::make(0xFF02, 0, 0, 0, 0, 0, 0, 1) : source;
    MacAddress to_mac = multicast_mac(IpAddress(to));
    if (!dad) {
      const Neighbor* n = find(IpAddress(source));
      if (!n || !n->resolved) return true;   // (no way to reach it without asking: it asks again)
      to_mac = n->mac;
    }
    if (send_neighbor_advertisement(target, to, to_mac, !dad)) ++stats_.neighbor_solicitations_answered;
    return true;
  }
  // an advertisement: solicited ones to a unicast address
  const bool solicited = (icmp[4] & 0x40) != 0;
  if (solicited && destination.is_multicast()) return false;
  if (is_our_ipv6(target)) return true;   // (someone else claims our address: nothing more is done about it here)
  if (have_mac) (void)learn(IpAddress(target), option_mac, false);
  return true;
}

bool EthernetAdapter::send_neighbor_advertisement(const Ipv6Address& target, const Ipv6Address& to, const MacAddress& to_mac, bool solicited) {
  const Ipv6Address source = target;
  uint8_t packet[40 + 32];
  ByteWriter out{ByteView(packet)};
  out.be32(0x60000000u);
  out.be16(32);
  out.u8(kProtocolIcmpv6);
  out.u8(255);
  source.write(out);
  to.write(out);
  const uint64_t icmp_at = out.position();
  out.u8(kNeighborAdvertisement);
  out.u8(0);
  out.be16(0);
  out.u8(static_cast<uint8_t>((solicited ? 0x40 : 0) | 0x20));   // solicited, override
  out.zeros(3);
  target.write(out);
  out.u8(kOptionTargetLinkLayer);
  out.u8(1);
  mac_.write(out);
  if (!out.ok()) [[unlikely]] return false;
  const ConstByteView icmp = ConstByteView(out.written()).subview(icmp_at);
  const uint16_t sum = checksum_finish(checksum_add(pseudo_header_sum(source, to, kProtocolIcmpv6, static_cast<uint32_t>(icmp.size())), icmp));
  const uint8_t s[2] = {static_cast<uint8_t>(sum >> 8), static_cast<uint8_t>(sum)};
  out.patch_bytes(icmp_at + 2, ConstByteView(s));
  return send_ethernet(to_mac, kEtherTypeIpv6, out.written());
}

// ------------------------------------------------------------------------------------------------ timers, DHCP

void EthernetAdapter::poll() {
  const uint64_t t = now_ms();
  for (Neighbor& n : neighbors_) {
    if (!n.used || n.resolved || t - n.asked_ms < kSolicitIntervalMs) continue;
    if (n.asked >= kSolicitations) {
      // no answer: what waited for it is dropped, and the entry freed
      for (Waiting& w : waiting_) {
        if (w.used && w.next_hop == n.address) {
          w.used = false;
          ++stats_.unresolved_dropped;
        }
      }
      n = Neighbor();
      continue;
    }
    solicit(n);
  }
  if (dhcp_) dhcp_->poll();
}

bool EthernetAdapter::start_dhcp(IDhcpListener& listener) {
  stop_dhcp();
  dhcp_socket_ = SharedPointer<UdpSocket>::make(allocator_, *this, allocator_, kDhcpClientPort, IpFamilies::V4);
  if (!dhcp_socket_) [[unlikely]] return false;
  dhcp_ = UniquePointer<DhcpClient>::make(allocator_, *this, dhcp_socket_, mac_, listener);
  if (!dhcp_) [[unlikely]] {
    dhcp_socket_ = SharedPointer<UdpSocket>();
    return false;
  }
  dhcp_->start();
  return true;
}

void EthernetAdapter::stop_dhcp() {
  if (dhcp_) dhcp_->stop();
  dhcp_ = UniquePointer<DhcpClient>();
  if (dhcp_socket_) dhcp_socket_->close();
  dhcp_socket_ = SharedPointer<UdpSocket>();
}

}  // namespace network::vpn
