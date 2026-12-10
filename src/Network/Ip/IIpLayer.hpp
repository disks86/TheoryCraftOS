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

#pragma once
#include "Kernel/Sync.hpp"
#include "Network/NetworkTypes.hpp"
#include "Hardware/NetworkInterface/NetworkTypes.hpp"

namespace network {

// What the transport protocols (UDP, TCP, DHCP) need from the IP layer below
// them: a way to send an IP packet, the local address, and a clock.
class IIpLayer {
 public:
  // The address packets are sent from (0.0.0.0 until the stack is configured).
  virtual Ipv4Address local_address() const = 0;
  // The address a packet to `destination` is sent from: the loopback address it
  // is sent to (so that the answer comes back from where it was sent), else the
  // local address (a stack with several addresses picks among them: see
  // NetworkStack). Transport checksums are computed over this address.
  virtual Ipv4Address source_for(Ipv4Address destination) const { return destination.is_loopback() ? destination : local_address(); }
  virtual uint32_t max_payload() const = 0;  // largest IP payload that fits one frame
  virtual uint64_t now_ms() const = 0;       // monotonic milliseconds
  // The stack's lock. The stack, its sockets and its resolver are used by many
  // threads; every public entry point takes this (it is recursive).
  virtual kernel::RecursiveMutex& mutex() = 0;

  // Wraps `payload` (UDP/TCP/ICMP bytes) in an IP header and sends it to
  // `destination`, via the gateway when it is off-link; a packet to 127.0.0.0/8 or
  // to the local address is delivered to this stack itself. False if the packet
  // cannot be sent now (not configured, too large, link-layer trouble); a packet
  // that is waiting for an ARP answer counts as sent. A TCP or UDP payload is passed with its checksum field zero: the
  // IP layer fills it in, in software or through the network interface's checksum offload.
  virtual bool send_ip(Ipv4Address destination, uint8_t protocol, ConstByteView payload) = 0;
  // The same with an explicit source address (0.0.0.0 is allowed), optionally as
  // a link-layer broadcast. DHCP needs this before it has an address.
  virtual bool send_ip_from(Ipv4Address source, Ipv4Address destination, uint8_t protocol, ConstByteView payload,
                            bool link_broadcast) = 0;

  // IPv6 (and either version through one call). The defaults: no IPv6.
  virtual IpAddress source_for_ip(const IpAddress& destination) const {
    return destination.v6 ? IpAddress(kIpv6Any) : IpAddress(source_for(destination.ipv4));
  }
  virtual uint32_t max_payload_for(const IpAddress& destination) const { return destination.v6 ? kMaxIpv6Payload : max_payload(); }
  // send_ip() for either version: an IPv6 packet to a loopback, own or link-local address, a neighbor or via the default router. TCP and UDP
  // come with their checksum field zero, as for send_ip().
  // `ecn` is the ECN field to send it with (kEcnEct0 for ECN-capable TCP data; a congested queue on the way may turn that into kEcnCe).
  virtual bool send_ip_to(const IpAddress& destination, uint8_t protocol, ConstByteView payload, uint8_t ecn = kEcnNotEct) {
    (void)ecn;
    return !destination.v6 && send_ip(destination.ipv4, protocol, payload);
  }

  // send_ip_to() from the source address `source`, one of this host's (a socket bound to a secondary address, a connection that was reached on
  // one); unspecified: the one source_for_ip() picks. The transport checksum is filled in over `source`. False if it cannot be sent from there.
  virtual bool send_ip_from_to(const IpAddress& source, const IpAddress& destination, uint8_t protocol, ConstByteView payload, uint8_t ecn = kEcnNotEct) {
    if (source.is_unspecified() || source == source_for_ip(destination)) return send_ip_to(destination, protocol, payload, ecn);
    if (source.v6 || destination.v6) [[unlikely]] return false;
    return send_ip_from(source.ipv4, destination.ipv4, protocol, payload, false);
  }
  // `address` is one of this host's own (packets to it are delivered here; a socket may be bound to it).
  virtual bool is_local_address(const IpAddress& address) const { return !address.is_unspecified() && source_for_ip(address) == address; }

  // For raw sockets: send_ip_from_to() with a say in how far the packet may go (`hop_limit`: the time to live or hop limit; 0: the usual one).
  // `source` unspecified: the one source_for_ip() picks; else the packet carries it whether or not it is one of this host's (a raw socket's
  // caller checks a bound or pktinfo address; with IP_HDRINCL the program may write any, as Linux lets CAP_NET_RAW do). An ICMPv6 message gets
  // its checksum here (it covers the addresses); anything else is sent as it is handed in, TCP and UDP as for send_ip().
  virtual bool send_raw(const IpAddress& source, const IpAddress& destination, uint8_t protocol, ConstByteView payload, uint8_t hop_limit) {
    (void)hop_limit;
    if (source.is_unspecified()) return send_ip_to(destination, protocol, payload);
    if (source.v6 != destination.v6 || source.v6) [[unlikely]] return false;
    return send_ip_from(source.ipv4, destination.ipv4, protocol, payload, false);
  }

  // TCP segmentation offload. The largest TCP segment (header and data) that may go to `destination` in one send_tcp_segmented(): more
  // than one packet's worth when the interface cuts segments into frames itself and the way there is known; 0 otherwise (send packet by
  // packet, with send_ip_to()).
  virtual uint32_t max_segmented_payload(const IpAddress& destination) const {
    (void)destination;
    return 0;
  }
  // Sends a TCP segment (checksum field zero, as for send_ip()) that the interface cuts into frames of at most `mss` bytes of data, from
  // `source` (unspecified: the one source_for_ip() picks). False if it cannot now (the segment is then as good as lost: TCP retransmits).
  virtual bool send_tcp_segmented(const IpAddress& destination, ConstByteView segment, uint16_t mss, uint8_t ecn = kEcnNotEct,
                                  const IpAddress& source = IpAddress()) {
    (void)destination;
    (void)segment;
    (void)mss;
    (void)ecn;
    (void)source;
    return false;
  }

  // Frames of the TCP connection (remote address and ports) still waiting in the stack's transmit queue because the interface had no room
  // (see EgressQueue): a sender holds back while some are, so that it fills the queue with no more than its share. 0 when there is none.
  virtual uint32_t queued_for(const IpAddress& remote, uint16_t local_port, uint16_t remote_port) const {
    (void)remote;
    (void)local_port;
    (void)remote_port;
    return 0;
  }

 protected:
  IIpLayer() = default;
  ~IIpLayer() = default;
};

// Holds a stack's lock for a scope.
class StackLock {
 public:
  explicit StackLock(IIpLayer& ip) : guard_(ip.mutex()) {}

 private:
  kernel::ScopedRecursiveMutex guard_;
};

}  // namespace network
