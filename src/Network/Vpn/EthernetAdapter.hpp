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

// Ethernet over a tunnel (a VPN's layer 2 mode: OpenVPN's dev tap): the network stack above sees IP packets as with any tunnel, the far
// end sees an Ethernet host with a MAC address of its own. The adapter
//   - wraps outgoing IPv4 and IPv6 packets in Ethernet frames for the next hop (the destination when it is on the link, else the gateway;
//     broadcast and multicast addresses mapped to their MAC addresses), resolving next hops with ARP (RFC 826) and IPv6 neighbor discovery
//     (RFC 4861: neighbor solicitations to the solicited-node address), and holding a few packets while an answer is awaited;
//   - takes incoming frames addressed to its MAC address, to the broadcast address or to a multicast group, drops the rest (a bridged
//     network carries other hosts' traffic), answers ARP requests and neighbor solicitations for its addresses, learns the senders' MAC
//     addresses, and hands IP packets for this host up;
//   - runs a DHCP client (src/Network/Dhcp) over the tunnel when the address comes from a DHCP server on the bridged network: it is the
//     IIpLayer that client sends and receives through.
#pragma once
#include "Hardware/NetworkInterface/NetworkTypes.hpp"
#include "Kernel/Sync.hpp"
#include "Network/Dhcp/DhcpClient.hpp"
#include "Network/Ip/IIpLayer.hpp"
#include "Network/Udp/UdpSocket.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace network::vpn {

// What the adapter sends through and hands up to.
class IEthernetTunnel {
 public:
  // A whole Ethernet frame (header and payload, no FCS) into the tunnel. False if it could not be sent.
  virtual bool send_frame(ConstByteView frame) = 0;
  // An IPv4 or IPv6 packet for this host, up the stack.
  virtual void deliver_packet(ConstByteView ip_packet) = 0;
  virtual uint64_t ethernet_now_ms() const = 0;

 protected:
  IEthernetTunnel() = default;
  ~IEthernetTunnel() = default;
};

struct EthernetStatistics {
  uint64_t frames_in = 0, frames_out = 0;
  uint64_t not_for_us = 0;            // unicast frames for another MAC address, and IP packets for another host
  uint64_t malformed = 0;
  uint64_t arp_requests_answered = 0, neighbor_solicitations_answered = 0;
  uint64_t unresolved_dropped = 0;    // packets dropped because their next hop did not answer, or too many were waiting
};

class EthernetAdapter final : public IIpLayer {
 public:
  static constexpr uint32_t kMaxNeighbors = 32, kMaxWaiting = 16, kSolicitations = 3;
  static constexpr uint64_t kSolicitIntervalMs = 1000, kReachableMs = 5 * 60 * 1000;
  static constexpr uint32_t kMaxFrame = hardware::kEthernetHeaderSize + 1500 + 32;   // (tun-mtu 1500 and OpenVPN's tun-mtu-extra 32)

  EthernetAdapter(allocators::IAllocator& allocator, IEthernetTunnel& tunnel, const hardware::MacAddress& mac);
  ~EthernetAdapter();
  EthernetAdapter(const EthernetAdapter&) = delete;
  EthernetAdapter& operator=(const EthernetAdapter&) = delete;

  const hardware::MacAddress& mac() const { return mac_; }
  // The addresses (0.0.0.0 / :: for none). `gateway`: where off-link packets go (none: to the destination itself, which works with a
  // proxy-ARP router). The prefix lengths say what is on the link.
  void set_ipv4(Ipv4Address address, uint8_t prefix, Ipv4Address gateway);
  void set_ipv6(const Ipv6Address& address, uint8_t prefix, const Ipv6Address& gateway);
  Ipv4Address ipv4() const { return ipv4_; }
  // The IPv6 link-local address made from the MAC address (fe80::/64 with the modified EUI-64).
  Ipv6Address link_local() const { return link_local_; }

  // An IP packet from the stack: framed for its next hop and sent (or held while the next hop is resolved). False if it is dropped.
  [[nodiscard]] bool send_packet(ConstByteView ip_packet);
  // A frame from the tunnel.
  void receive_frame(ConstByteView frame);
  // Resolution retries, the DHCP client's timers. Call often (every poll of the tunnel).
  void poll();
  // Forgets every learned MAC address and waiting packet.
  void flush();

  // DHCP over the tunnel: the client reports its lease to `listener` (whose on_lease() typically calls set_ipv4()). False if memory ran out.
  [[nodiscard]] bool start_dhcp(IDhcpListener& listener);
  void stop_dhcp();
  DhcpState dhcp_state() const { return dhcp_ ? dhcp_->state() : DhcpState::Stopped; }

  // The MAC address learned for an IP address (for tests and the status page). False if none is known.
  [[nodiscard]] bool neighbor(const IpAddress& address, hardware::MacAddress* out) const;
  const EthernetStatistics& statistics() const { return stats_; }

  // IIpLayer (for the DHCP client)
  Ipv4Address local_address() const override { return ipv4_; }
  uint32_t max_payload() const override { return 1500 - 20; }
  uint64_t now_ms() const override { return tunnel_.ethernet_now_ms(); }
  kernel::RecursiveMutex& mutex() override { return mutex_; }
  bool send_ip(Ipv4Address destination, uint8_t protocol, ConstByteView payload) override;
  bool send_ip_from(Ipv4Address source, Ipv4Address destination, uint8_t protocol, ConstByteView payload, bool link_broadcast) override;

 private:
  struct Neighbor {
    bool used = false, resolved = false;
    IpAddress address;
    hardware::MacAddress mac{};
    uint64_t confirmed_ms = 0, asked_ms = 0;
    uint32_t asked = 0;
  };
  struct Waiting {
    IpAddress next_hop;
    UniquePointer<ByteBuffer> frame;   // the whole frame, its destination MAC address filled in when the next hop answers
    bool used = false;
  };

  bool next_hop(const IpAddress& destination, IpAddress* hop, hardware::MacAddress* mac, bool* known) const;
  Neighbor* find(const IpAddress& address);
  const Neighbor* find(const IpAddress& address) const;
  Neighbor* entry(const IpAddress& address);
  Neighbor* learn(const IpAddress& address, const hardware::MacAddress& mac, bool create);
  bool send_ethernet(const hardware::MacAddress& destination, uint16_t ether_type, ConstByteView payload);
  bool send_or_hold(const IpAddress& destination, uint16_t ether_type, ConstByteView packet);
  void solicit(Neighbor& n);
  void release_waiting(const Neighbor& n);
  void handle_arp(ConstByteView payload);
  void handle_ipv4(ConstByteView packet, bool for_our_mac);
  void handle_ipv6(ConstByteView packet);
  bool handle_ndp(const Ipv6Address& source, const Ipv6Address& destination, uint8_t hop_limit, ConstByteView icmp);
  bool send_neighbor_advertisement(const Ipv6Address& target, const Ipv6Address& to, const hardware::MacAddress& to_mac, bool solicited);
  bool is_our_ipv6(const Ipv6Address& a) const;

  allocators::IAllocator& allocator_;
  IEthernetTunnel& tunnel_;
  hardware::MacAddress mac_;
  kernel::RecursiveMutex mutex_;
  Ipv4Address ipv4_ = kAnyAddress, gateway4_ = kAnyAddress;
  uint8_t prefix4_ = 32;
  Ipv6Address ipv6_ = kIpv6Any, gateway6_ = kIpv6Any, link_local_ = kIpv6Any;
  uint8_t prefix6_ = 128;
  uint16_t ip_id_ = 1;
  Neighbor neighbors_[kMaxNeighbors];
  Waiting waiting_[kMaxWaiting];
  ByteBuffer frame_;
  SharedPointer<UdpSocket> dhcp_socket_;
  UniquePointer<DhcpClient> dhcp_;
  EthernetStatistics stats_;
};

// The MAC address an IPv4 / IPv6 multicast group is sent to (01:00:5e + the low 23 bits; 33:33 + the low 32 bits).
hardware::MacAddress multicast_mac(const IpAddress& group);
// A locally administered unicast MAC address (02:...) made from `seed` (a profile's name, say), the same for the same seed.
hardware::MacAddress stable_mac(ConstByteView seed);
// "02:00:5e:10:00:01" (any case, ':' or '-' between). False for anything else, and for a multicast address.
[[nodiscard]] bool parse_mac(StringView text, hardware::MacAddress* out);

}  // namespace network::vpn
