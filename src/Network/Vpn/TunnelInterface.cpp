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

#include "Network/Vpn/TunnelInterface.hpp"
#include "Network/Checksum.hpp"

namespace network::vpn {

namespace {

constexpr uint16_t kArpRequest = 1, kArpReply = 2;
constexpr uint8_t kIcmpv6RouterSolicitation = 133, kIcmpv6NeighborSolicitation = 135, kIcmpv6NeighborAdvertisement = 136;

uint16_t be16(ConstByteView p, uint64_t at) { return static_cast<uint16_t>((p[at] << 8) | p[at + 1]); }
void put16(ByteView p, uint64_t at, uint16_t v) {
  p[at] = static_cast<uint8_t>(v >> 8);
  p[at + 1] = static_cast<uint8_t>(v);
}

// The MSS that keeps a TCP segment's packet within `mtu`: the IP and TCP headers without options are 40 (IPv4) or 60 (IPv6) bytes.
uint16_t mss_for(uint16_t mtu, bool v6) {
  const uint32_t headers = v6 ? 60 : 40;
  return static_cast<uint16_t>(mtu > headers + 64 ? mtu - headers : 64);
}

}  // namespace

// --- the queues

bool TunnelInterface::Ring::push(ConstByteView first, ConstByteView second) {
  const uint64_t length = first.size() + second.size();
  kernel::ScopedMutex guard(lock);
  if (count == kQueueSlots || length > kSlotBytes || storage.size() == 0) [[unlikely]] {
    ++dropped;
    return false;
  }
  const uint32_t slot = (head + count) % kQueueSlots;
  ByteView place = storage.writable_view().subview(uint64_t{slot} * kSlotBytes, kSlotBytes);
  place.first(first.size()).copy_from(first);
  place.subview(first.size(), second.size()).copy_from(second);
  lengths[slot] = static_cast<uint16_t>(length);
  ++count;
  return true;
}

bool TunnelInterface::Ring::pop(ByteView buffer, uint32_t* length) {
  kernel::ScopedMutex guard(lock);
  if (count == 0) return false;
  const uint32_t n = lengths[head];
  const uint64_t copied = n < buffer.size() ? n : buffer.size();
  buffer.first(copied).copy_from(storage.view().subview(uint64_t{head} * kSlotBytes, copied));
  *length = n;
  head = (head + 1) % kQueueSlots;
  --count;
  return true;
}

bool TunnelInterface::initialize() {
  Ring* const rings[] = {&inbound_, &outbound_};
  for (Ring* ring : rings) {
    kernel::ScopedMutex guard(ring->lock);
    if (ring->storage.size() == 0 && !ring->storage.put_zeros(uint64_t{kQueueSlots} * kSlotBytes)) [[unlikely]] return false;
  }
  return true;
}

void TunnelInterface::set_up(const TunnelAddresses& addresses) {
  {
    kernel::ScopedMutex guard(config_lock_);
    addresses_ = addresses;
  }
  __atomic_store_n(&up_, true, __ATOMIC_RELEASE);
  wake_stack();
}

void TunnelInterface::set_down() {
  __atomic_store_n(&up_, false, __ATOMIC_RELEASE);
  Ring* const rings[] = {&inbound_, &outbound_};
  for (Ring* ring : rings) {
    kernel::ScopedMutex guard(ring->lock);
    ring->head = ring->count = 0;
  }
  wake_stack();
}

bool TunnelInterface::enable_interrupts(hardware::NetworkWake wake, void* context) {
  __atomic_store_n(&wake_context_, context, __ATOMIC_RELEASE);
  __atomic_store_n(&wake_, wake, __ATOMIC_RELEASE);
  return true;
}

void TunnelInterface::disable_interrupts() { __atomic_store_n(&wake_, static_cast<hardware::NetworkWake>(nullptr), __ATOMIC_RELEASE); }

void TunnelInterface::wake_stack() {
  const hardware::NetworkWake wake = __atomic_load_n(&wake_, __ATOMIC_ACQUIRE);
  if (wake) wake(__atomic_load_n(&wake_context_, __ATOMIC_ACQUIRE));
}

void TunnelInterface::log(StringView line) {
  if (log_) log_(log_context_, line);
}

TunnelInterface::Counters TunnelInterface::counters() const {
  kernel::ScopedMutex guard(counter_lock_);
  return counters_;
}

hardware::NetworkStatistics TunnelInterface::statistics() const {
  kernel::ScopedMutex guard(counter_lock_);
  hardware::NetworkStatistics s = stats_;
  s.send_failures += __atomic_load_n(&outbound_.dropped, __ATOMIC_RELAXED);
  s.frames_dropped += __atomic_load_n(&inbound_.dropped, __ATOMIC_RELAXED);
  return s;
}

uint32_t TunnelInterface::outbound_waiting() const {
  kernel::ScopedMutex guard(outbound_.lock);
  return outbound_.count;
}

bool TunnelInterface::take_outbound(ByteView buffer, uint32_t* length) { return outbound_.pop(buffer, length); }

bool TunnelInterface::receive(ByteView buffer, uint32_t* length) {
  if (!inbound_.pop(buffer, length)) return false;
  kernel::ScopedMutex guard(counter_lock_);
  ++stats_.frames_received;
  return true;
}

bool TunnelInterface::queue_frame(uint16_t ether_type, ConstByteView packet) {
  uint8_t header[hardware::kEthernetHeaderSize];
  for (uint32_t i = 0; i < 6; ++i) {
    header[i] = kOwnMac.bytes[i];
    header[6 + i] = kPeerMac.bytes[i];
  }
  header[12] = static_cast<uint8_t>(ether_type >> 8);
  header[13] = static_cast<uint8_t>(ether_type);
  if (!inbound_.push(ConstByteView(header, sizeof header), packet)) return false;
  wake_stack();
  return true;
}

// --- from the stack

bool TunnelInterface::transmit(ConstByteView frame) {
  if (frame.size() < hardware::kEthernetHeaderSize || frame.size() > hardware::kEthernetMaxFrame) return false;
  if (!link_up()) {
    kernel::ScopedMutex guard(counter_lock_);
    ++stats_.send_failures;
    return false;
  }
  {
    kernel::ScopedMutex guard(counter_lock_);
    ++stats_.frames_sent;
  }
  const uint16_t ether_type = be16(frame, 12);
  const ConstByteView payload = frame.dropped(hardware::kEthernetHeaderSize);
  if (ether_type == kEtherTypeArp) {
    answer_arp(payload);
    return true;
  }
  if (ether_type != kEtherTypeIpv4 && ether_type != kEtherTypeIpv6) return true;   // (nothing else crosses a tunnel: taken and dropped)
  uint8_t copy[hardware::kEthernetMaxFrame];
  ByteView packet = ByteView(copy, sizeof copy).first(payload.size());
  packet.copy_from(payload);
  outbound_packet(packet);
  return true;   // (a frame the tunnel cannot carry is dropped as a link would: the stack is not asked to send it again)
}

void TunnelInterface::answer_arp(ConstByteView arp) {
  // Ethernet/IPv4 ARP: htype 1, ptype 0x0800, hlen 6, plen 4.
  if (arp.size() < 28 || be16(arp, 0) != 1 || be16(arp, 2) != kEtherTypeIpv4 || arp[4] != 6 || arp[5] != 4 || be16(arp, 6) != kArpRequest) return;
  ByteReader target_reader(arp.subview(24, 4));
  const Ipv4Address target = Ipv4Address::read(target_reader);
  ByteReader sender_reader(arp.subview(14, 4));
  const Ipv4Address sender = Ipv4Address::read(sender_reader);
  bool own;
  {
    kernel::ScopedMutex guard(config_lock_);
    own = addresses_.has_address(IpAddress(target));   // (any of this end's addresses, the primary one or another)
  }
  // Not for one of our own addresses (the stack checking that nobody else has it, a gratuitous ARP) or a probe from 0.0.0.0.
  if (own || sender.is_unspecified() || target.is_unspecified()) return;
  uint8_t reply[28];
  ByteWriter w{ByteView(reply)};
  w.be16(1);
  w.be16(kEtherTypeIpv4);
  w.u8(6);
  w.u8(4);
  w.be16(kArpReply);
  kPeerMac.write(w);
  target.write(w);
  w.bytes(arp.subview(8, 6));   // the asker's hardware address
  sender.write(w);
  if (queue_frame(kEtherTypeArp, ConstByteView(reply))) {
    kernel::ScopedMutex guard(counter_lock_);
    ++counters_.arp_replies;
  }
}

void TunnelInterface::answer_neighbor_solicitation(ConstByteView packet) {
  // ICMPv6 type 135: 4 bytes header, 4 reserved, the target (16), options. Duplicate address detection (from ::) is not answered.
  PacketInfo info;
  if (!parse_packet(packet, &info) || !info.v6 || info.source.is_unspecified() || info.total_bytes < 40 + 24) return;
  ByteReader target_reader(packet.subview(48, 16));
  const Ipv6Address target = Ipv6Address::read(target_reader);
  bool own;
  {
    kernel::ScopedMutex guard(config_lock_);
    own = addresses_.has_address(IpAddress(target));   // (any of this end's addresses)
  }
  if (own) return;
  uint8_t reply[40 + 32];
  ByteView p(reply);
  p.fill(0);
  p[0] = 0x60;
  put16(p, 4, 32);
  p[6] = kProtocolIcmpv6;
  p[7] = 255;
  for (uint32_t i = 0; i < 16; ++i) {
    p[8 + i] = target.bytes[i];
    p[24 + i] = info.source.ipv6.bytes[i];
  }
  p[40] = kIcmpv6NeighborAdvertisement;
  p[44] = 0xE0;   // router, solicited, override
  for (uint32_t i = 0; i < 16; ++i) p[48 + i] = target.bytes[i];
  p[64] = 2;   // target link-layer address
  p[65] = 1;
  for (uint32_t i = 0; i < 6; ++i) p[66 + i] = kPeerMac.bytes[i];
  const uint32_t sum = pseudo_header_sum(target, info.source.ipv6, kProtocolIcmpv6, 32);
  put16(p, 42, checksum_finish(checksum_add(sum, ConstByteView(p).subview(40))));
  if (queue_frame(kEtherTypeIpv6, ConstByteView(p))) {
    kernel::ScopedMutex guard(counter_lock_);
    ++counters_.neighbor_advertisements;
  }
}

void TunnelInterface::outbound_packet(ByteView packet) {
  PacketInfo info;
  if (!parse_packet(ConstByteView(packet), &info)) return;
  packet = packet.first(info.total_bytes);   // (without the Ethernet padding)
  TunnelAddresses a;
  {
    kernel::ScopedMutex guard(config_lock_);
    a = addresses_;
  }
  const auto local_only = [&] {
    kernel::ScopedMutex guard(counter_lock_);
    ++counters_.dropped_local;
  };
  if (info.v6) {
    if (info.protocol == kProtocolIcmpv6 && info.total_bytes > 40) {
      const uint8_t type = packet[40];
      if (type == kIcmpv6NeighborSolicitation) {
        answer_neighbor_solicitation(ConstByteView(packet));
        return;
      }
      if (type == kIcmpv6RouterSolicitation || type == kIcmpv6NeighborAdvertisement || type == 143 /* MLDv2 report */) return local_only();
    }
    // Link-local and multicast traffic stays on the (made-up) link.
    if (info.destination.ipv6.is_link_local() || info.destination.ipv6.is_multicast() || info.source.ipv6.is_unspecified()) return local_only();
    if (a.ipv6.is_unspecified()) return local_only();   // the tunnel carries no IPv6
  } else {
    const Ipv4Address d = info.destination.ipv4;
    if (d.is_multicast() || d.is_limited_broadcast() || info.source.ipv4.is_unspecified()) return local_only();
    if (a.ipv4.is_unspecified()) return local_only();
    // (the broadcast address of a subnet of ours: the primary address's or another's; a /31 or /32 has none)
    const auto broadcast_of = [&](Ipv4Address own, uint8_t prefix) { return prefix < 31 && d == Ipv4Address::subnet_broadcast(own, netmask_from_length(prefix)); };
    bool broadcast = broadcast_of(a.ipv4, a.ipv4_prefix);
    for (uint32_t i = 0; i < a.extra_address_count && i < TunnelAddresses::kMaxExtraAddresses; ++i) {
      const InterfaceAddress& own = a.extra_addresses[i];
      broadcast |= !own.address.v6 && broadcast_of(own.address.ipv4, own.prefix_length);
    }
    if (broadcast) return local_only();
  }
  if (info.protocol == kProtocolTcp && clamp_mss(packet, mss_for(a.mss_limit(), info.v6))) {
    kernel::ScopedMutex guard(counter_lock_);
    ++counters_.mss_clamped;
  }
  const auto queue = [&](ConstByteView p) {
    if (!outbound_.push(p, ConstByteView())) return false;
    void (*wake)(void*);
    void* context;
    {
      kernel::ScopedMutex guard(outbound_.lock);
      wake = outbound_wake_;
      context = outbound_context_;
    }
    if (wake) wake(context);
    return true;
  };
  if (info.total_bytes <= a.mtu) {
    queue(ConstByteView(packet));
    return;
  }
  // Too large for the tunnel. IPv4 without DF is cut up; everything else is answered as a router would.
  if (!info.v6 && !info.dont_fragment) {
    if (fragment_ipv4(ConstByteView(packet), a.mtu, queue)) {
      kernel::ScopedMutex guard(counter_lock_);
      ++counters_.fragmented;
    }
    return;
  }
  const IpAddress router = info.v6 ? IpAddress(kPeerLinkLocal) : IpAddress(a.ipv4_peer.is_unspecified() ? a.ipv4 : a.ipv4_peer);
  uint8_t answer[1300];
  const uint32_t n = make_too_big(ConstByteView(packet), router, a.mtu, ByteView(answer));
  if (n && queue_frame(info.v6 ? kEtherTypeIpv6 : kEtherTypeIpv4, ConstByteView(answer, n))) {
    kernel::ScopedMutex guard(counter_lock_);
    ++counters_.too_big_sent;
  }
}

// --- from the tunnel

void TunnelInterface::deliver(ConstByteView ip_packet) {
  if (!link_up() || ip_packet.size() > 65535) return;
  // A copy to change (the MSS) and to reassemble into.
  uint8_t copy[hardware::kEthernetMaxFrame];
  PacketInfo info;
  if (!parse_packet(ip_packet, &info)) {
    kernel::ScopedMutex guard(counter_lock_);
    ++stats_.frames_dropped;
    return;
  }
  uint32_t length = info.total_bytes;
  if (!info.v6 && info.fragment) {
    length = reassembly_.add(ip_packet, reassembly_clock_, ByteView(copy, hardware::kEthernetMaxFrame - hardware::kEthernetHeaderSize));
    if (length == 0) return;   // (kept for later, or dropped)
    kernel::ScopedMutex guard(counter_lock_);
    ++counters_.reassembled;
  } else {
    if (length > hardware::kEthernetMaxFrame - hardware::kEthernetHeaderSize) {   // more than the stack takes in one frame
      kernel::ScopedMutex guard(counter_lock_);
      ++stats_.frames_dropped;
      return;
    }
    ByteView(copy, length).copy_from(ip_packet.first(length));
  }
  ByteView packet(copy, length);
  uint16_t mtu;
  {
    kernel::ScopedMutex guard(config_lock_);
    mtu = addresses_.mss_limit();
  }
  if (info.protocol == kProtocolTcp && clamp_mss(packet, mss_for(mtu, info.v6))) {
    kernel::ScopedMutex guard(counter_lock_);
    ++counters_.mss_clamped;
  }
  inbound_packet(packet);
}

void TunnelInterface::inbound_packet(ByteView packet) {
  const bool v6 = (packet[0] >> 4) == 6;
  queue_frame(v6 ? kEtherTypeIpv6 : kEtherTypeIpv4, ConstByteView(packet));
}

}  // namespace network::vpn
