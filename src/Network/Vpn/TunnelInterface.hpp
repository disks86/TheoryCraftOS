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

// The VPN's network interface: what the machine's network stack sees of a tunnel. A network stack (NetworkStack) runs on it as on any
// Ethernet card, with the address the VPN server gave; the interface turns the stack's frames into inner IP packets for the tunnel and the
// tunnel's packets into frames, like Windows' TAP adapter.
//
// It is the link's other end too: the tunnel has no Ethernet, so the interface answers the stack's ARP requests and IPv6 neighbor
// solicitations itself, with a made-up address for the "router" at the far end, and drops what only makes sense on a real link (DHCP,
// router solicitations, MLD, broadcasts and multicast). On the way it clamps the MSS of TCP connections to what fits the tunnel, answers a
// packet that is too large with the ICMP message a router would send (IPv4 without DF is cut into fragments instead), and puts IPv4
// fragments that come out of the tunnel back together (the stack drops fragments).
//
// Every address of the tunnel is the stack's own, the extra ones (TunnelAddresses::extra_addresses) as much as the primary ones: the
// interface never answers ARP or a neighbor solicitation for any of them (the stack does), and drops the subnet broadcast of each.
//
// Threads: the stack's threads call transmit() and receive(); the VPN thread calls deliver() and take_outbound(). Each direction has its
// own bounded queue under its own lock; a full queue drops the packet, as a congested link does.
#pragma once
#include "Hardware/NetworkInterface/INetworkInterface.hpp"
#include "Kernel/Sync.hpp"
#include "Network/Vpn/IVpnTunnel.hpp"
#include "Network/Vpn/IpPacket.hpp"
#include "Utility/ByteBuffer.hpp"

namespace network::vpn {

class TunnelInterface final : public hardware::INetworkInterface, public ITunnelSink {
 public:
  static constexpr uint32_t kQueueSlots = 256;
  static constexpr uint32_t kSlotBytes = hardware::kEthernetMaxFrame;
  // The interface's own address and the made-up one of the far end (locally administered: 02:...).
  static constexpr hardware::MacAddress kOwnMac{{0x02, 0x56, 0x50, 0x4E, 0x00, 0x01}};
  static constexpr hardware::MacAddress kPeerMac{{0x02, 0x56, 0x50, 0x4E, 0x00, 0xFE}};
  // The far end's IPv6 link-local address: the stack's default router for IPv6 over the tunnel.
  static constexpr Ipv6Address kPeerLinkLocal = Ipv6Address::make(0xFE80, 0, 0, 0, 0, 0, 0, 1);

  explicit TunnelInterface(allocators::IAllocator& allocator) : inbound_(allocator), outbound_(allocator) {}
  TunnelInterface(const TunnelInterface&) = delete;
  TunnelInterface& operator=(const TunnelInterface&) = delete;

  // --- IHardware
  const char* name() const override { return "VPN tunnel"; }
  bool initialize() override;   // reserves the queues; false if memory ran out
  void shutdown() override {}

  // --- What the VPN tells it (from any thread).
  // The tunnel is up (with these addresses) or down. Down empties both queues.
  void set_up(const TunnelAddresses& addresses);
  void set_down();
  // Called (from transmit(): a stack thread, with the stack's IP lock held) when an inner packet was queued for the tunnel. Must only signal.
  void set_outbound_wake(void (*wake)(void* context), void* context) {
    kernel::ScopedMutex guard(outbound_.lock);
    outbound_wake_ = wake;
    outbound_context_ = context;
  }

  // --- The VPN thread's side.
  // The oldest inner packet the stack sent: copied to `buffer`, its length in *length. False when none is waiting.
  bool take_outbound(ByteView buffer, uint32_t* length);
  uint32_t outbound_waiting() const;
  // ITunnelSink: an inner packet out of the tunnel, for the stack.
  void deliver(ConstByteView ip_packet) override;
  // (the tunnel's log goes to whoever set it)
  void log(StringView line) override;
  // The VPN thread's clock (milliseconds), for abandoning fragments that never complete. Call before deliver().
  void set_time(uint64_t now_ms) { reassembly_clock_ = now_ms; }
  void set_log(void (*log)(void* context, StringView line), void* context) {
    log_ = log;
    log_context_ = context;
  }

  // --- INetworkInterface
  hardware::MacAddress mac_address() const override { return kOwnMac; }
  bool link_up() const override { return __atomic_load_n(&up_, __ATOMIC_ACQUIRE); }
  uint32_t link_speed_mbps() const override { return 0; }
  bool transmit(ConstByteView frame) override;
  bool receive(ByteView buffer, uint32_t* length) override;
  bool accept_all_multicast(bool) override { return true; }
  bool enable_interrupts(hardware::NetworkWake wake, void* context) override;
  void disable_interrupts() override;
  bool interrupts_enabled() const override { return __atomic_load_n(&wake_, __ATOMIC_ACQUIRE) != nullptr; }
  hardware::NetworkStatistics statistics() const override;

  // What the interface did on its own (for the tests and the connection's details).
  struct Counters {
    uint64_t arp_replies = 0, neighbor_advertisements = 0, mss_clamped = 0, too_big_sent = 0, fragmented = 0, reassembled = 0, dropped_local = 0;
  };
  Counters counters() const;

 private:
  // A bounded queue of frames (inbound: whole Ethernet frames for the stack) or packets (outbound: inner IP packets for the tunnel).
  struct Ring {
    explicit Ring(allocators::IAllocator& allocator) : storage(allocator) {}
    mutable kernel::Mutex lock;
    ByteBuffer storage;   // kQueueSlots * kSlotBytes
    uint16_t lengths[kQueueSlots] = {};
    uint32_t head = 0, count = 0;
    uint64_t dropped = 0;
    bool push(ConstByteView first, ConstByteView second);   // (the two pieces joined: an Ethernet header and the packet)
    bool pop(ByteView buffer, uint32_t* length);
  };
  // A frame for the stack: our Ethernet header in front of `packet`. False if the queue was full.
  bool queue_frame(uint16_t ether_type, ConstByteView packet);
  void wake_stack();
  void answer_arp(ConstByteView arp);
  void answer_neighbor_solicitation(ConstByteView packet);
  void outbound_packet(ByteView packet);
  void inbound_packet(ByteView packet);

  Ring inbound_, outbound_;
  bool up_ = false;
  // What set_up() said (read by both sides: under config_lock_).
  mutable kernel::Mutex config_lock_;
  TunnelAddresses addresses_;
  hardware::NetworkWake wake_ = nullptr;
  void* wake_context_ = nullptr;
  void (*outbound_wake_)(void*) = nullptr;
  void* outbound_context_ = nullptr;
  void (*log_)(void*, StringView) = nullptr;
  void* log_context_ = nullptr;
  Ipv4Reassembly reassembly_;   // (the VPN thread's: deliver())
  uint64_t reassembly_clock_ = 0;
  mutable kernel::Mutex counter_lock_;
  Counters counters_;
  hardware::NetworkStatistics stats_;
};

}  // namespace network::vpn
