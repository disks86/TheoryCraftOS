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

#include "Network/Vpn/IpPacket.hpp"
#include "Network/Checksum.hpp"

namespace network::vpn {

namespace {

uint16_t be16(ConstByteView p, uint64_t at) { return static_cast<uint16_t>((p[at] << 8) | p[at + 1]); }
void put16(ByteView p, uint64_t at, uint16_t v) {
  p[at] = static_cast<uint8_t>(v >> 8);
  p[at + 1] = static_cast<uint8_t>(v);
}

}  // namespace

bool parse_packet(ConstByteView packet, PacketInfo* info) {
  if (packet.size() < 1) return false;
  const uint8_t version = packet[0] >> 4;
  PacketInfo out;
  if (version == 4) {
    if (packet.size() < kIpv4HeaderSize) return false;
    const uint32_t header = (packet[0] & 0x0F) * 4u;
    const uint32_t total = be16(packet, 2);
    if (header < kIpv4HeaderSize || total < header || total > packet.size()) return false;
    if (checksum_finish(checksum_add(0, packet.first(header))) != 0) return false;
    out.v6 = false;
    out.header_bytes = header;
    out.total_bytes = total;
    out.protocol = packet[9];
    const uint16_t flags = be16(packet, 6);
    out.dont_fragment = (flags & 0x4000) != 0;
    out.fragment = (flags & 0x2000) != 0 || (flags & 0x1FFF) != 0;
    ByteReader source(packet.subview(12, 4)), destination(packet.subview(16, 4));
    out.source = IpAddress(Ipv4Address::read(source));
    out.destination = IpAddress(Ipv4Address::read(destination));
  } else if (version == 6) {
    if (packet.size() < kIpv6HeaderSize) return false;
    const uint32_t total = kIpv6HeaderSize + be16(packet, 4);
    if (total > packet.size()) return false;
    out.v6 = true;
    out.header_bytes = kIpv6HeaderSize;
    out.total_bytes = total;
    out.protocol = packet[6];
    ByteReader source(packet.subview(8, 16)), destination(packet.subview(24, 16));
    out.source = IpAddress(Ipv6Address::read(source));
    out.destination = IpAddress(Ipv6Address::read(destination));
  } else {
    return false;
  }
  *info = out;
  return true;
}

bool clamp_mss(ByteView packet, uint16_t mss) {
  PacketInfo info;
  if (!parse_packet(ConstByteView(packet), &info) || info.protocol != kProtocolTcp || info.fragment) return false;
  const uint32_t tcp = info.header_bytes;
  if (info.total_bytes < tcp + 20) return false;
  const uint8_t flags = packet[tcp + 13];
  if (!(flags & 0x02)) return false;   // SYN only
  const uint32_t data_offset = (packet[tcp + 12] >> 4) * 4u;
  if (data_offset < 20 || tcp + data_offset > info.total_bytes) return false;
  for (uint32_t at = tcp + 20; at < tcp + data_offset;) {
    const uint8_t kind = packet[at];
    if (kind == 0) break;                  // end of options
    if (kind == 1) {                       // no-op
      ++at;
      continue;
    }
    if (at + 1 >= tcp + data_offset) break;
    const uint8_t length = packet[at + 1];
    if (length < 2 || at + length > tcp + data_offset) break;
    if (kind == 2 && length == 4) {
      const uint16_t old_mss = be16(ConstByteView(packet), at + 2);
      if (old_mss <= mss) return false;
      put16(packet, at + 2, mss);
      // (a SYN is small: the checksum is computed again over the whole segment rather than adjusted for the one word)
      const uint32_t segment = info.total_bytes - tcp;
      put16(packet, tcp + 16, 0);
      const uint32_t sum = pseudo_header_sum(info.source, info.destination, kProtocolTcp, segment);
      put16(packet, tcp + 16, checksum_finish(checksum_add(sum, ConstByteView(packet).subview(tcp, segment))));
      return true;
    }
    at += length;
  }
  return false;
}

uint32_t make_too_big(ConstByteView packet, const IpAddress& router, uint16_t mtu, ByteView out) {
  PacketInfo info;
  if (!parse_packet(packet, &info) || info.v6 != router.v6) return 0;
  if (info.destination.is_multicast() || info.source.is_unspecified() || info.source.is_multicast()) return 0;
  if (!info.v6) {
    if ((be16(packet, 6) & 0x1FFF) != 0) return 0;                                   // only the first fragment is answered
    if (info.protocol == kProtocolIcmp && info.total_bytes > info.header_bytes) {
      const uint8_t type = packet[info.header_bytes];
      if (type != 0 && type != 8 && type != 13 && type != 14) return 0;              // never an error about an error
    }
    const uint32_t quoted = info.header_bytes + 8 <= info.total_bytes ? info.header_bytes + 8 : info.total_bytes;
    const uint32_t length = 20 + 8 + quoted;
    if (out.size() < length) return 0;
    ByteView p = out.first(length);
    p.fill(0);
    p[0] = 0x45;
    put16(p, 2, static_cast<uint16_t>(length));
    p[8] = 64;
    p[9] = kProtocolIcmp;
    for (uint32_t i = 0; i < 4; ++i) {
      p[12 + i] = router.ipv4.octets[i];
      p[16 + i] = info.source.ipv4.octets[i];
    }
    put16(p, 10, checksum_finish(checksum_add(0, ConstByteView(p).first(20))));
    p[20] = 3;   // destination unreachable
    p[21] = 4;   // fragmentation needed and DF set
    put16(p, 26, mtu);
    p.subview(28, quoted).copy_from(packet.first(quoted));
    put16(p, 22, checksum_finish(checksum_add(0, ConstByteView(p).subview(20))));
    return length;
  }
  if (info.protocol == kProtocolIcmpv6 && info.total_bytes > info.header_bytes && packet[info.header_bytes] < 128) return 0;   // an error message
  // As much of the packet as keeps the message within the minimum MTU (RFC 4443 2.4c): 1280 - 40 - 8.
  const uint32_t quoted = info.total_bytes < 1232 ? info.total_bytes : 1232;
  const uint32_t length = 40 + 8 + quoted;
  if (out.size() < length) return 0;
  ByteView p = out.first(length);
  p.fill(0);
  p[0] = 0x60;
  put16(p, 4, static_cast<uint16_t>(8 + quoted));
  p[6] = kProtocolIcmpv6;
  p[7] = 255;
  for (uint32_t i = 0; i < 16; ++i) {
    p[8 + i] = router.ipv6.bytes[i];
    p[24 + i] = info.source.ipv6.bytes[i];
  }
  p[40] = 2;   // packet too big
  p[44] = 0;
  p[45] = 0;
  put16(p, 46, mtu);
  p.subview(48, quoted).copy_from(packet.first(quoted));
  const uint32_t sum = pseudo_header_sum(router.ipv6, info.source.ipv6, kProtocolIcmpv6, 8 + quoted);
  put16(p, 42, checksum_finish(checksum_add(sum, ConstByteView(p).subview(40))));
  return length;
}

// --- reassembly

uint32_t Ipv4Reassembly::pending() const {
  uint32_t n = 0;
  for (const Slot& s : slots_) n += s.used;
  return n;
}

uint32_t Ipv4Reassembly::add(ConstByteView fragment, uint64_t now_ms, ByteView out) {
  for (Slot& s : slots_)
    if (s.used && now_ms - s.started_ms > kTimeoutMs) s.used = false;   // abandoned
  PacketInfo info;
  if (!parse_packet(fragment, &info) || info.v6 || !info.fragment) return 0;
  const uint16_t flags = be16(fragment, 6);
  const uint32_t offset = (flags & 0x1FFFu) * 8u;
  const bool more = (flags & 0x2000) != 0;
  const uint32_t header = info.header_bytes;
  const uint32_t length = info.total_bytes - header;
  if (more && (length == 0 || (length & 7) != 0)) return 0;   // every fragment but the last carries a multiple of 8 bytes
  const uint32_t limit = kMaxDatagram - 20;                  // (the payload of a datagram with the smallest header)
  if (offset > limit || length > limit - offset) return 0;    // the whole would be too large to hand on
  const uint32_t source = info.source.ipv4.value(), destination = info.destination.ipv4.value();
  const uint16_t id = be16(fragment, 4);
  Slot* slot = nullptr;
  for (Slot& s : slots_)
    if (s.used && s.source == source && s.destination == destination && s.id == id && s.protocol == info.protocol) slot = &s;
  if (!slot) {
    Slot* oldest = &slots_[0];
    for (Slot& s : slots_) {
      if (!s.used) {
        oldest = &s;
        break;
      }
      if (s.started_ms < oldest->started_ms) oldest = &s;
    }
    slot = oldest;
    *slot = Slot{};
    slot->used = true;
    slot->source = source;
    slot->destination = destination;
    slot->id = id;
    slot->protocol = info.protocol;
    slot->started_ms = now_ms;
  }
  if (!more) {
    if (slot->total != 0 && slot->total != offset + length) {   // two different ends: give up on it
      slot->used = false;
      return 0;
    }
    slot->total = offset + length;
  } else if (slot->total != 0 && offset + length > slot->total) {
    slot->used = false;
    return 0;
  }
  if (offset == 0) {
    slot->header_bytes = header;
    ByteView(slot->header, sizeof slot->header).first(header).copy_from(fragment.first(header));
  }
  ByteView(slot->data, sizeof slot->data).subview(offset, length).copy_from(fragment.subview(header, length));
  for (uint32_t block = offset / 8; block < (offset + length + 7) / 8; ++block) slot->have[block / 8] |= static_cast<uint8_t>(1u << (block % 8));
  if (slot->total == 0 || slot->header_bytes == 0) return 0;
  for (uint32_t block = 0; block < (slot->total + 7) / 8; ++block)
    if (!(slot->have[block / 8] & (1u << (block % 8)))) return 0;
  // Whole: the first fragment's header with the length and flags of an unfragmented packet.
  const uint32_t whole = slot->header_bytes + slot->total;
  if (whole > out.size() || whole > kMaxDatagram) {
    slot->used = false;
    return 0;
  }
  ByteView p = out.first(whole);
  p.first(slot->header_bytes).copy_from(ConstByteView(slot->header, sizeof slot->header).first(slot->header_bytes));
  p.subview(slot->header_bytes, slot->total).copy_from(ConstByteView(slot->data, sizeof slot->data).first(slot->total));
  put16(p, 2, static_cast<uint16_t>(whole));
  put16(p, 6, 0);
  put16(p, 10, 0);
  put16(p, 10, checksum_finish(checksum_add(0, ConstByteView(p).first(slot->header_bytes))));
  slot->used = false;
  return whole;
}

}  // namespace network::vpn
