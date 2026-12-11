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

// DHCPINFORM through a connected tunnel, as Windows' VPN client sends it (IKEv2, SSTP, PPTP, L2TP).
//
// Neither IPCP (PPP) nor IKEv2's configuration payload carries split-tunnel routes or the connection's DNS suffix the way Windows servers
// keep them. Windows Routing and Remote Access (RRAS) gives them through DHCP instead: once the connection is up, the Windows client sends a
// DHCPINFORM (RFC 2131 3.4) from its tunnel address to 255.255.255.255 through the tunnel; RRAS's DHCP Relay Agent, on its Internal
// interface, passes it to the organisation's DHCP server, and the DHCPACK comes back through the tunnel to the client's address. The client
// then adds the classless static routes of option 249 (Microsoft's code, [MS-DHCPE] 2.2.8) or option 121 (RFC 3442) to the connection,
// takes option 15 as the connection's DNS suffix, and the DNS servers of option 6 in place of those IPCP gave (Microsoft KB 232703,
// "DNS and WINS addresses that are received by using DHCPInform override" the remote access server's). strongSwan servers set up for
// Windows clients answer it with a DHCP server behind them (docs.strongswan.org, "Windows Clients": Windows "sends a DHCPINFORM request
// upon connecting and adds routes supplied in option 249 of the DHCP reply"). Windows sends it after every connection, split tunnel or
// not, and the routes cannot be turned off there; here the profile's `dhcp_inform` 0 turns the whole exchange off.
//
// What this client sends (the fields Windows sends, from a capture of a Windows RAS client's DHCPINFORM and [MS-DHCPE]):
//   op 1, htype 8 with hlen 6 and chaddr 00:53:45:00:00:00 (Windows' RAS adapters), flags 0, ciaddr the tunnel address; option 53 = 8,
//   option 61 (the client identifier: htype then chaddr, 08 00 53 45 00 00 00), option 12 (the computer's name), option 60 "MSFT 5.0" ([MS-DHCPE] 3.1.4.1: every Windows
//   DHCPINFORM carries it), and option 55 asking for 6, 44, 43, 1, 249, 15 (the order Windows' RAS client uses), then 121 (Windows Vista
//   and later ask for both 121 and 249, [MS-DHCPE] appendix note 30), 33 and 119, which this client also applies. secs counts the
//   seconds since the first transmission (RFC 2131).
// Retransmission (RFC 2131 4.1, which 4.4.3 applies to DHCPINFORM): after 4 s, then 8, 16, 32 and 64 s, each randomised by up to a second
// either way; after the fifth transmission's wait it gives up, and the tunnel keeps the routes and DNS settings it was given when it
// connected.
// What it takes from the DHCPACK ([MS-DHCPE] 3.1.5.2; RFC 3442 3):
//   - routes from option 121 or 249; when both are there, from the one that comes last in the message (Windows Vista and later, appendix
//     note 31). An invalid or incomplete 121 or 249 makes the whole message be discarded ([MS-DHCPE]: "MUST silently discard the complete
//     DHCPv4 message"), and the client goes on waiting. With either one present, option 33 and option 3 are ignored (RFC 3442: classless
//     routes replace the classful Static Routes option and the Router option); without them option 33's classful routes are used.
//     A route of length 0 asks for all traffic (a default route through the tunnel).
//   - option 6's DNS servers, option 15's domain (the connection's DNS suffix), option 119's search list (RFC 3397).
// A message that is not a DHCPACK, is for another transaction or hardware address, or is malformed (DhcpMessage.hpp's readers) is left out.
//
// Single-threaded: the VPN manager's thread starts, polls and feeds it (VpnManager.cpp).
#pragma once
#include "Crypto/Random.hpp"
#include "Network/Dhcp/DhcpMessage.hpp"
#include "Network/Vpn/VpnTypes.hpp"

namespace network::vpn {

// What a DHCPACK to the DHCPINFORM gave.
struct DhcpInformResult {
  static constexpr uint32_t kMaxRoutes = TunnelAddresses::kMaxRoutes, kMaxDns = TunnelAddresses::kMaxDns;
  static constexpr uint32_t kMaxDomainBytes = TunnelAddresses::kMaxDomainBytes;
  enum class RouteSource : uint8_t { None, Classless121, Classless249, Classful33 };
  Ipv4Address server = kAnyAddress;   // option 54 if the server sent it, else the address the answer came from
  RouteSource route_source = RouteSource::None;
  dhcp::StaticRoute routes[kMaxRoutes];
  uint32_t route_count = 0;
  uint32_t routes_dropped = 0;        // past kMaxRoutes, or (option 33) not a network
  Ipv4Address dns[kMaxDns];
  uint32_t dns_count = 0;
  char domain[kMaxDomainBytes] = {};  // option 15 ("" if none)
  char search[kMaxDomainBytes] = {};  // option 119: the names one after another, each ended by a zero byte
  uint32_t search_bytes = 0;
  StringView domain_view() const { return StringView(domain); }
};

class DhcpInformClient {
 public:
  enum class State : uint8_t {
    Idle,       // not started (or stopped)
    Waiting,    // sent, waiting for the DHCPACK
    Answered,   // a DHCPACK came: result() holds it
    NoAnswer,   // gave up after the last retransmission
  };
  static constexpr uint32_t kTransmissions = 5;
  static constexpr uint32_t kFirstDelayMs = 4000, kJitterMs = 1000;
  static constexpr uint32_t kMaxPacket = 576;   // the DHCPINFORM's IP packet (it is about 330 bytes)
  static constexpr uint32_t kMaxHostName = 63;
  // Windows' RAS adapter: hardware type 8 and this address (from Windows' own DHCPINFORM).
  static constexpr uint8_t kHardwareType = 8;
  static constexpr uint8_t kHardwareAddress[6] = {0x00, 0x53, 0x45, 0x00, 0x00, 0x00};
  static constexpr char kVendorClass[] = "MSFT 5.0";

  // Starts asking, from `address` (the tunnel's IPv4 address), at `now_ms`; the first DHCPINFORM is due at once. `random` gives the
  // transaction ID and the retransmission jitter; `host_name` goes in option 12 (left out if empty; cut to kMaxHostName bytes).
  void start(Ipv4Address address, StringView host_name, crypto::IRandom& random, uint64_t now_ms);
  void stop();
  State state() const { return state_; }
  Ipv4Address address() const { return address_; }
  uint32_t transaction() const { return xid_; }
  uint32_t transmissions() const { return sent_; }
  // When poll() next has something to do (0 when nothing is pending).
  uint64_t next_due_ms() const { return state_ == State::Waiting ? due_ms_ : 0; }

  // If a DHCPINFORM is due at `now_ms`, writes it (a whole IPv4 packet) into `out` and returns its length; else 0. After the last
  // transmission's wait has passed without an answer, the state becomes NoAnswer (and 0 is returned).
  [[nodiscard]] uint32_t poll(uint64_t now_ms, ByteView out);

  // An inner IP packet that came out of the tunnel. True if it is a DHCP reply to this client (UDP from port 67 to port 68, to its address
  // or to the broadcast address, with its transaction ID): it is not for the network stack, whether it was taken as the answer or left out
  // (see rejected()). False for every other packet.
  [[nodiscard]] bool take(ConstByteView ip_packet);
  // Why the last reply to this transaction was left out ("" if none was).
  StringView rejected() const { return StringView(rejected_); }
  const DhcpInformResult& result() const { return result_; }

  // Builds the DHCPINFORM's DHCP message (without IP and UDP headers) for transaction `xid` from `address`, `seconds` after the first
  // transmission, naming the computer `host_name` ("" for none). Returns its length (0 if `out` has no room).
  static uint32_t build_inform(uint32_t xid, Ipv4Address address, uint16_t seconds, StringView host_name, ByteView out);
  // Reads a DHCPACK (the DHCP message alone) to transaction `xid` into *result. False, with `*why` saying why, if it is not one or is to
  // be discarded.
  [[nodiscard]] static bool read_ack(ConstByteView message, uint32_t xid, DhcpInformResult* result, const char** why);

 private:
  uint64_t delay_after(uint32_t transmission) const;

  State state_ = State::Idle;
  Ipv4Address address_ = kAnyAddress;
  uint32_t xid_ = 0;
  uint32_t sent_ = 0;
  uint64_t started_ms_ = 0, due_ms_ = 0;
  uint16_t ip_id_ = 0;
  uint8_t jitter_[kTransmissions] = {};
  char host_name_[kMaxHostName] = {};
  uint32_t host_name_bytes_ = 0;
  const char* rejected_ = "";
  DhcpInformResult result_;
};

}  // namespace network::vpn
