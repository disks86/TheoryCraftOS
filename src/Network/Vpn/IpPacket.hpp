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

// What a tunnel needs to know of the inner IP packets it carries, without being a network stack: their version, addresses and length;
// the TCP maximum segment size clamped to what fits the tunnel; the ICMP messages a router sends for a packet that is too large; and
// IPv4 fragments cut and put together again. Every function checks the packet it is given and refuses one that is malformed.
#pragma once
#include "Network/NetworkTypes.hpp"
#include "Utility/ArrayView.hpp"

namespace network::vpn {

// The parts of an inner packet's IP header the VPN looks at.
struct PacketInfo {
  bool v6 = false;
  IpAddress source, destination;
  uint8_t protocol = 0;          // IPv4 protocol, or the IPv6 next header after the fixed header (extension headers are not followed)
  uint32_t header_bytes = 0;     // IPv4: IHL * 4; IPv6: 40
  uint32_t total_bytes = 0;      // as the header says (the buffer may be longer: padding)
  bool dont_fragment = false;    // IPv4 DF
  bool fragment = false;         // IPv4: MF set or an offset (a piece of a larger datagram)
};

// Reads an IPv4 or IPv6 header. False for anything that is not a whole packet of either version (a length that runs past `packet`,
// an IPv4 header shorter than 20 bytes or with a bad checksum).
bool parse_packet(ConstByteView packet, PacketInfo* info);

// For a TCP segment with SYN in `packet` (IPv4 or IPv6, not a fragment): lowers its MSS option to `mss` if it is larger, and fixes the
// TCP checksum to match. True if it changed the packet.
bool clamp_mss(ByteView packet, uint16_t mss);

// The ICMP message a router answers a packet with that is too large for the next link (`mtu`): IPv4 "fragmentation needed" (type 3
// code 4) or ICMPv6 "packet too big" (type 2), from `router` to the packet's source, quoting as much of the packet as the rules allow.
// Written to `out`; returns its length (0 if it does not fit, or the packet must not be answered: an ICMP error itself, a fragment past
// the first, multicast).
uint32_t make_too_big(ConstByteView packet, const IpAddress& router, uint16_t mtu, ByteView out);

// Cuts an IPv4 packet without DF into fragments of at most `mtu` bytes each (RFC 791), calling `emit(fragment)` for each in order. False
// if the packet cannot be cut (DF set, an IPv6 packet, an MTU under 68) or `emit` refused one.
template <class Emit>
bool fragment_ipv4(ConstByteView packet, uint16_t mtu, Emit&& emit);

// Puts IPv4 fragments back together (RFC 791, with the RFC 815 hole list replaced by a bitmap of 8-byte blocks): up to kSlots datagrams
// at once, each at most kMaxDatagram bytes, abandoned after kTimeoutMs. Single-threaded.
class Ipv4Reassembly {
 public:
  static constexpr uint32_t kSlots = 8, kMaxDatagram = 1500, kTimeoutMs = 5000;
  // Takes a fragment. When it completes a datagram, the whole packet is in `out` and its length returned; else 0 (kept, or dropped as
  // bad, overlapping inconsistently, or too large).
  uint32_t add(ConstByteView fragment, uint64_t now_ms, ByteView out);
  uint32_t pending() const;

 private:
  struct Slot {
    bool used = false;
    uint32_t source = 0, destination = 0;
    uint16_t id = 0;
    uint8_t protocol = 0;
    uint64_t started_ms = 0;
    uint32_t total = 0;                 // payload bytes, once the last fragment arrived (0 before)
    uint32_t header_bytes = 0;          // of the first fragment, kept in `data`
    uint8_t header[60] = {};
    uint8_t data[kMaxDatagram] = {};    // the payload
    uint8_t have[(kMaxDatagram + 63) / 64] = {};   // one bit per 8-byte block
  };
  Slot slots_[kSlots];
};

// ---- implementation of the template

template <class Emit>
bool fragment_ipv4(ConstByteView packet, uint16_t mtu, Emit&& emit) {
  PacketInfo info;
  if (!parse_packet(packet, &info) || info.v6 || info.dont_fragment || mtu < 68) return false;
  const uint32_t header = info.header_bytes;
  const ConstByteView payload = packet.subview(header, info.total_bytes - header);
  const uint32_t step = ((mtu - header) / 8) * 8;   // bytes of payload per fragment, a multiple of 8
  if (step == 0) return false;
  const uint16_t original_offset = static_cast<uint16_t>(((packet[6] & 0x1F) << 8) | packet[7]);
  const bool original_more = (packet[6] & 0x20) != 0;
  uint8_t piece[1500];
  if (header + step > sizeof piece) return false;
  for (uint32_t at = 0; at < payload.size(); at += step) {
    const uint32_t n = payload.size() - at < step ? static_cast<uint32_t>(payload.size() - at) : step;
    const bool last = at + n == payload.size();
    ByteView out(piece, header + n);
    out.first(header).copy_from(packet.first(header));
    out.subview(header, n).copy_from(payload.subview(at, n));
    const uint32_t total = header + n;
    out[2] = static_cast<uint8_t>(total >> 8);
    out[3] = static_cast<uint8_t>(total);
    const uint32_t offset = original_offset + at / 8;
    const bool more = !last || original_more;
    out[6] = static_cast<uint8_t>((more ? 0x20 : 0) | ((offset >> 8) & 0x1F));
    out[7] = static_cast<uint8_t>(offset);
    out[10] = out[11] = 0;
    uint32_t sum = 0;
    for (uint32_t i = 0; i < header; i += 2) sum += (uint32_t{out[i]} << 8) | out[i + 1];
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    const uint16_t checksum = static_cast<uint16_t>(~sum);
    out[10] = static_cast<uint8_t>(checksum >> 8);
    out[11] = static_cast<uint8_t>(checksum);
    if (!emit(ConstByteView(out))) return false;
  }
  return true;
}

}  // namespace network::vpn
