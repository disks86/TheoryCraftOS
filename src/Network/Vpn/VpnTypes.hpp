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

// The words the VPN code shares: which protocol a connection speaks, the address ranges it carries, what the server gave this end of the
// tunnel, and how a connection is doing. See docs/Vpn.md for the whole design.
#pragma once
#include <stdint.h>
#include "Network/NetworkTypes.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace network::vpn {

// The protocols a VPN connection can speak.
//   WireGuard    - Noise IK over UDP (port 51820), keys from the configuration.
//   OpenVpn      - OpenVPN 2.x: TLS control channel, AEAD/CBC data channel, over UDP (1194) or TCP.
//   Ikev2        - IKEv2 (RFC 7296) with ESP (RFC 4303), NAT traversal over UDP 500/4500: certificates, EAP-MSCHAPv2 or a pre-shared key.
//   L2tpIpsec    - L2TP (RFC 2661) inside IPsec transport mode keyed by IKEv1 with a pre-shared key or certificates, PPP inside.
//   Sstp         - Microsoft SSTP: PPP over HTTPS (TCP 443).
//   Pptp         - PPTP (RFC 2637): PPP over GRE, MS-CHAPv2 and MPPE. Broken cryptography: offered for old servers only, and says so.
//   OpenConnect  - Cisco AnyConnect / ocserv: CSTP over HTTPS, with DTLS for the data when the server offers it.
//   Fortinet     - FortiGate SSL VPN: PPP over HTTPS (TCP 443), or over DTLS 1.2 when the server offers it.
//   GlobalProtect - a GlobalProtect portal or gateway: HTTPS sign-in, ESP over UDP 4501 with the HTTPS tunnel as the fallback.
enum class VpnProtocol : uint8_t { WireGuard, OpenVpn, Ikev2, L2tpIpsec, Sstp, Pptp, OpenConnect, Fortinet, GlobalProtect };
constexpr uint32_t kVpnProtocolCount = 9;
// The name the windows show ("WireGuard", "IKEv2", ...); "" for a value out of range.
const char* protocol_name(VpnProtocol protocol);
// The port its servers usually listen on (the first one, for IKE: 500).
uint16_t protocol_default_port(VpnProtocol protocol);
// A protocol whose cryptography is known to be broken (PPTP): the windows warn about it.
inline bool protocol_is_weak(VpnProtocol protocol) { return protocol == VpnProtocol::Pptp; }
// Parses a protocol's short name as the settings store it ("wireguard", "openvpn", "ikev2", "l2tp", "sstp", "pptp", "openconnect", "fortinet", "globalprotect").
bool parse_protocol(StringView text, VpnProtocol* out);
const char* protocol_key(VpnProtocol protocol);

using network::IpPrefix;   // (NetworkTypes.hpp)
// "10.0.0.0/8", "2001:db8::/32", or an address alone (a host). False for anything else (a length past 32 or 128 among it).
bool parse_prefix(StringView text, IpPrefix* out);
// Writes the prefix as text into `out`; returns the length (0 if it does not fit).
uint32_t format_prefix(const IpPrefix& prefix, ArrayView<char> out);
// An IPv4 netmask (255.255.255.0) as a prefix length; false if the mask is not contiguous.
bool netmask_length(Ipv4Address mask, uint8_t* length);
Ipv4Address netmask_from_length(uint8_t length);

// What a connected tunnel gives this end: its addresses, DNS servers, the routes the server wants carried and the largest inner packet.
// Fixed arrays: a tunnel fills it on the VPN thread and the manager copies it whole.
struct TunnelAddresses {
  static constexpr uint32_t kMaxDns = 4, kMaxRoutes = 64, kMaxDomainBytes = 256;
  Ipv4Address ipv4 = kAnyAddress;   // unspecified: the tunnel carries no IPv4
  uint8_t ipv4_prefix = 32;
  Ipv4Address ipv4_peer = kAnyAddress;   // the far end's address, when the protocol has one (PPP, OpenVPN net30); else made up
  Ipv6Address ipv6 = kIpv6Any;      // unspecified: no IPv6
  uint8_t ipv6_prefix = 128;
  IpAddress dns[kMaxDns];
  uint32_t dns_count = 0;
  // Routes the server pushed (OpenVPN "route", IKEv2 traffic selectors, AnyConnect split-include). Empty with `default_route`: everything.
  IpPrefix routes[kMaxRoutes];
  uint32_t route_count = 0;
  // Ranges the server says must not go through the tunnel (AnyConnect split-exclude, OpenVPN "route ... net_gateway").
  IpPrefix excluded[kMaxRoutes];
  uint32_t excluded_count = 0;
  bool default_route = false;       // the server asks for all traffic (OpenVPN redirect-gateway, a 0.0.0.0/0 selector)
  char domain[kMaxDomainBytes] = {};   // the DNS search domain the server gave ("" if none); names under it are resolved inside the tunnel
  // More domains resolved inside the tunnel (split DNS: IKEv2's INTERNAL_DNS_DOMAIN, RFC 8598, may name several): one after another,
  // each ended by a zero byte. domain_count() and domain_at() see `domain` first, then these.
  char more_domains[kMaxDomainBytes] = {};
  uint32_t more_domain_bytes = 0;
  uint16_t mtu = 1400;              // the largest inner IP packet the tunnel takes
  // The packet size TCP's MSS is clamped for (OpenVPN's mssfix): 0 for the MTU itself; at most the MTU counts.
  uint16_t mss_mtu = 0;
  uint16_t mss_limit() const { return mss_mtu && mss_mtu < mtu ? mss_mtu : mtu; }

  // --- Several addresses per IP version (WireGuard's Address lines, IKEv2's repeated INTERNAL_IP4_ADDRESS / INTERNAL_IP6_ADDRESS, a
  // GlobalProtect getconfig with more than one ip-address). `ipv4` and `ipv6` (with their prefixes) stay the primary ones, so a protocol
  // that gives one of each needs nothing of this; the others are kept here with their prefix lengths and go on the tunnel's interface as
  // secondary addresses (NetworkStack::add_address), at most kMaxExtraPerVersion of each version.
  static constexpr uint32_t kMaxExtraPerVersion = 8, kMaxExtraAddresses = 2 * kMaxExtraPerVersion;
  InterfaceAddress extra_addresses[kMaxExtraAddresses];
  uint32_t extra_address_count = 0;
  // Adds an address of this end: the primary one of its version when that is still unspecified, else another one. True if it is there
  // afterwards (also when it was already); false for an unspecified, multicast or loopback address, a prefix longer than the version
  // allows, or no room left for its version.
  [[nodiscard]] bool add_address(const IpAddress& address, uint8_t prefix_length);
  // `address` is one of this end's (primary or not).
  bool has_address(const IpAddress& address) const;
  // Every address of this end, the primary IPv4 one first, then the other IPv4 ones, the primary IPv6 one and the other IPv6 ones.
  uint32_t address_count() const;
  InterfaceAddress address_at(uint32_t index) const;

  bool add_dns(const IpAddress& server);
  bool add_route(const IpPrefix& prefix);
  bool add_excluded(const IpPrefix& prefix);
  bool set_domain(StringView text);
  StringView domain_view() const;
  // Adds a domain: the first goes in `domain`, later ones in more_domains. False if it is not a name, is there already, or has no room.
  bool add_domain(StringView text);
  uint32_t domain_count() const;
  StringView domain_at(uint32_t index) const;

  // --- Split DNS by domain (Fortinet <split-dns>, AnyConnect's split-DNS, IKEv2's INTERNAL_DNS_DOMAIN with its servers, GlobalProtect):
  // names under a rule's domains are asked of that rule's servers, the longest matching domain deciding (Network/Dns/DnsServerRules.hpp),
  // and are resolved inside the tunnel as names under `domain` are. A name no rule covers goes to `dns` as before.
  static constexpr uint32_t kMaxDnsRules = 8;
  struct DnsRule {
    char domains[kMaxDomainBytes] = {};   // one after another, each ended by a zero byte, lower case
    uint32_t domain_bytes = 0;
    IpAddress dns[kMaxDns];
    uint32_t dns_count = 0;
    uint32_t domain_count() const;
    StringView domain_at(uint32_t index) const;
    bool operator==(const DnsRule& o) const;
  };
  DnsRule dns_rules[kMaxDnsRules];
  uint32_t dns_rule_count = 0;
  // Adds a rule: the names in `domains` (separated by commas, semicolons or blanks; a leading "*." or "." and a trailing dot are dropped)
  // go to `servers`. Names that are not valid DNS names, or do not fit, are left out, as are unspecified servers and those past kMaxDns.
  // False if no name or no server is left, or kMaxDnsRules are there.
  bool add_dns_rule(StringView domains, ArrayView<const IpAddress> servers);
};

// What a tunnel says about itself.
enum class TunnelState : uint8_t {
  Idle,          // start() not called
  Connecting,    // reaching the server, the handshake, signing in
  Up,            // packets flow; addresses() is filled in
  Closing,       // stop() was called and the goodbye is on its way
  Closed,        // ended in good order (stop(), or the server said goodbye)
  Failed,        // ended by an error: error() says which
  // Signed in without a tunnel: this computer is inside the corporate network and reaches it directly (GlobalProtect's internal host
  // detection found it inside, and the internal gateway gives no tunnel, or there is none). No packets, no addresses; the session (if any)
  // is kept for the gateway's user identification and HIP reports. stop() ends it (Closing, Closed) as it ends a tunnel.
  Inside,
};
inline bool tunnel_finished(TunnelState s) { return s == TunnelState::Closed || s == TunnelState::Failed; }

// Why a tunnel failed, for the windows (the text in error() says it in words).
enum class TunnelError : uint8_t {
  None,
  Unreachable,       // the server's name did not resolve, or nothing answered
  Timeout,           // the server stopped answering
  Authentication,    // the server refused who we are (password, certificate, key)
  ServerIdentity,    // the server's certificate or key is not the expected one
  Protocol,          // the server said something that is not the protocol, or in the wrong order
  Unsupported,       // no cipher, version or option in common
  Configuration,     // the profile lacks something the protocol needs, or has something it cannot use
  Cancelled,         // the user did not answer a question (password, certificate, one-time code)
  Internal,          // out of memory, no random numbers
};
const char* tunnel_error_name(TunnelError error);

// How a sign-in in a web browser ended (single sign-on: ISecretSource::web_sign_in, IVpnPrompter::web_sign_in).
enum class WebSignInResult : uint8_t {
  Done,        // the browser reached the final address and the token cookie was there
  Cancelled,   // the user closed the browser or cancelled
  Refused,     // the sign-in ended with the error cookie set (the value says why)
  NoBrowser,   // nothing here can show the page: the tunnel asks for the token in words instead
};
// The largest final page web_sign_in_page() gives back.
constexpr uint64_t kMaxSignInPage = 256 * 1024;

struct TunnelStatistics {
  uint64_t packets_sent = 0, packets_received = 0;
  uint64_t bytes_sent = 0, bytes_received = 0;   // inner IP bytes
  uint64_t packets_dropped = 0;                  // inner packets that could not be sent or failed authentication
  uint64_t rekeys = 0;                           // new data keys made while up
  uint64_t handshake_ms = 0;                     // (the tunnel's clock) when the current keys were agreed; 0: not yet
};

// How the whole VPN connection is doing, for the windows and the taskbar. Inside: the connection found this computer inside the corporate
// network and keeps a session without a tunnel (TunnelState::Inside): nothing goes through a VPN, so nothing is locked.
enum class VpnState : uint8_t { Disconnected, Connecting, Connected, Reconnecting, Disconnecting, Failed, Inside };
const char* vpn_state_name(VpnState state);

}  // namespace network::vpn
