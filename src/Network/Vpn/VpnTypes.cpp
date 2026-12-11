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

#include "Network/Vpn/VpnTypes.hpp"
#include "Network/Dns/IDnsResolver.hpp"

namespace network::vpn {

namespace {
constexpr const char* kNames[kVpnProtocolCount] = {"WireGuard", "OpenVPN", "IKEv2", "L2TP/IPsec", "SSTP", "PPTP", "Cisco AnyConnect", "Fortinet SSL VPN", "GlobalProtect"};
constexpr const char* kKeys[kVpnProtocolCount] = {"wireguard", "openvpn", "ikev2", "l2tp", "sstp", "pptp", "openconnect", "fortinet", "globalprotect"};
constexpr uint16_t kPorts[kVpnProtocolCount] = {51820, 1194, 500, 500, 443, 1723, 443, 443, 443};
}  // namespace

const char* protocol_name(VpnProtocol protocol) {
  const uint32_t index = static_cast<uint32_t>(protocol);
  return index < kVpnProtocolCount ? kNames[index] : "";
}

const char* protocol_key(VpnProtocol protocol) {
  const uint32_t index = static_cast<uint32_t>(protocol);
  return index < kVpnProtocolCount ? kKeys[index] : "";
}

uint16_t protocol_default_port(VpnProtocol protocol) {
  const uint32_t index = static_cast<uint32_t>(protocol);
  return index < kVpnProtocolCount ? kPorts[index] : 0;
}

bool parse_protocol(StringView text, VpnProtocol* out) {
  for (uint32_t i = 0; i < kVpnProtocolCount; ++i)
    if (text.equals_ignore_case(kKeys[i])) {
      *out = static_cast<VpnProtocol>(i);
      return true;
    }
  return false;
}

const char* tunnel_error_name(TunnelError error) {
  switch (error) {
    case TunnelError::None: return "no error";
    case TunnelError::Unreachable: return "the server could not be reached";
    case TunnelError::Timeout: return "the server stopped answering";
    case TunnelError::Authentication: return "the server did not accept the sign-in";
    case TunnelError::ServerIdentity: return "the server's identity could not be confirmed";
    case TunnelError::Protocol: return "the server broke the protocol";
    case TunnelError::Unsupported: return "the server wants something this computer does not offer";
    case TunnelError::Configuration: return "the connection's settings are incomplete or wrong";
    case TunnelError::Cancelled: return "cancelled";
    case TunnelError::Internal: return "out of memory or random numbers";
  }
  return "";
}

const char* vpn_state_name(VpnState state) {
  switch (state) {
    case VpnState::Disconnected: return "Not connected";
    case VpnState::Connecting: return "Connecting";
    case VpnState::Connected: return "Connected";
    case VpnState::Reconnecting: return "Reconnecting";
    case VpnState::Disconnecting: return "Disconnecting";
    case VpnState::Failed: return "Failed";
    case VpnState::Inside: return "Inside the corporate network";
  }
  return "";
}

// --- prefixes

Ipv4Address netmask_from_length(uint8_t length) {
  const uint32_t mask = length == 0 ? 0 : length >= 32 ? 0xFFFFFFFFu : ~(0xFFFFFFFFu >> length);
  return Ipv4Address::from_value(mask);
}

bool netmask_length(Ipv4Address mask, uint8_t* length) {
  const uint32_t m = mask.value();
  const uint32_t ones = static_cast<uint32_t>(__builtin_popcount(m));
  if (netmask_from_length(static_cast<uint8_t>(ones)).value() != m) return false;   // (not contiguous)
  *length = static_cast<uint8_t>(ones);
  return true;
}

bool parse_prefix(StringView text, IpPrefix* out) {
  text = text.trimmed();
  StringView address = text, length_text;
  const bool has_length = text.split_once('/', &address, &length_text);
  IpPrefix prefix;
  uint32_t limit = 32;
  if (parse_ipv4(address, &prefix.address.ipv4)) {
    prefix.address.v6 = false;
  } else if (parse_ipv6(address, &prefix.address.ipv6)) {
    prefix.address.v6 = true;
    limit = 128;
  } else {
    return false;
  }
  uint64_t length = limit;
  if (has_length && (length_text.empty() || length_text.size() > 3 || !length_text.parse_uint(&length) || length > limit)) return false;
  prefix.length = static_cast<uint8_t>(length);
  prefix.normalize();
  *out = prefix;
  return true;
}

uint32_t format_prefix(const IpPrefix& prefix, ArrayView<char> out) {
  char text[64];
  uint32_t n = 0;
  if (prefix.address.v6) {
    n = format_ipv6(prefix.address.ipv6, ArrayView<char>(text, sizeof text));
    if (n == 0) return 0;
  } else {
    for (uint32_t i = 0; i < 4; ++i) {
      uint32_t v = prefix.address.ipv4.octets[i];
      char digits[3];
      uint32_t d = 0;
      do {
        digits[d++] = static_cast<char>('0' + v % 10);
        v /= 10;
      } while (v);
      while (d) text[n++] = digits[--d];
      if (i < 3) text[n++] = '.';
    }
  }
  text[n++] = '/';
  uint32_t v = prefix.length;
  char digits[3];
  uint32_t d = 0;
  do {
    digits[d++] = static_cast<char>('0' + v % 10);
    v /= 10;
  } while (v);
  while (d) text[n++] = digits[--d];
  if (n + 1 > out.size()) return 0;
  for (uint32_t i = 0; i < n; ++i) out[i] = text[i];
  out[n] = 0;
  return n;
}

// --- what a tunnel gives

bool TunnelAddresses::add_dns(const IpAddress& server) {
  if (server.is_unspecified()) return false;
  for (uint32_t i = 0; i < dns_count; ++i)
    if (dns[i] == server) return true;
  if (dns_count >= kMaxDns) return false;
  dns[dns_count++] = server;
  return true;
}

bool TunnelAddresses::add_route(const IpPrefix& prefix) {
  for (uint32_t i = 0; i < route_count; ++i)
    if (routes[i] == prefix) return true;
  if (route_count >= kMaxRoutes) return false;
  routes[route_count++] = prefix;
  return true;
}

bool TunnelAddresses::add_excluded(const IpPrefix& prefix) {
  for (uint32_t i = 0; i < excluded_count; ++i)
    if (excluded[i] == prefix) return true;
  if (excluded_count >= kMaxRoutes) return false;
  excluded[excluded_count++] = prefix;
  return true;
}

bool TunnelAddresses::add_address(const IpAddress& address, uint8_t prefix_length) {
  if (address.is_unspecified() || address.is_multicast() || address.is_loopback() || prefix_length > (address.v6 ? 128 : 32)) [[unlikely]] return false;
  if (address.v6 ? ipv6.is_unspecified() : ipv4.is_unspecified()) {
    if (address.v6) {
      ipv6 = address.ipv6;
      ipv6_prefix = prefix_length;
    } else {
      ipv4 = address.ipv4;
      ipv4_prefix = prefix_length;
    }
    return true;
  }
  if (has_address(address)) return true;
  uint32_t same_version = 0;
  for (uint32_t i = 0; i < extra_address_count && i < kMaxExtraAddresses; ++i) same_version += extra_addresses[i].address.v6 == address.v6;
  if (same_version >= kMaxExtraPerVersion || extra_address_count >= kMaxExtraAddresses) [[unlikely]] return false;
  extra_addresses[extra_address_count++] = InterfaceAddress{address, prefix_length};
  return true;
}

bool TunnelAddresses::has_address(const IpAddress& address) const {
  if (address.is_unspecified()) return false;
  if (address.v6 ? address.ipv6 == ipv6 : address.ipv4 == ipv4) return true;
  for (uint32_t i = 0; i < extra_address_count && i < kMaxExtraAddresses; ++i)
    if (extra_addresses[i].address == address) return true;
  return false;
}

uint32_t TunnelAddresses::address_count() const {
  const uint32_t extras = extra_address_count < kMaxExtraAddresses ? extra_address_count : kMaxExtraAddresses;
  return uint32_t{!ipv4.is_unspecified()} + uint32_t{!ipv6.is_unspecified()} + extras;
}

InterfaceAddress TunnelAddresses::address_at(uint32_t index) const {
  const uint32_t extras = extra_address_count < kMaxExtraAddresses ? extra_address_count : kMaxExtraAddresses;
  // (in the order the comment gives: IPv4 primary, IPv4 others, IPv6 primary, IPv6 others)
  for (int version = 0; version < 2; ++version) {
    const bool v6 = version == 1;
    const bool has_primary = v6 ? !ipv6.is_unspecified() : !ipv4.is_unspecified();
    if (has_primary) {
      if (index == 0) return v6 ? InterfaceAddress{IpAddress(ipv6), ipv6_prefix} : InterfaceAddress{IpAddress(ipv4), ipv4_prefix};
      --index;
    }
    for (uint32_t i = 0; i < extras; ++i) {
      if (extra_addresses[i].address.v6 != v6) continue;
      if (index == 0) return extra_addresses[i];
      --index;
    }
  }
  return InterfaceAddress{};
}

bool TunnelAddresses::set_domain(StringView text) {
  text = text.trimmed();
  if (text.size() >= kMaxDomainBytes) return false;
  for (char c : text)
    if (static_cast<uint8_t>(c) <= 0x20 || c == 0x7F) return false;
  for (uint64_t i = 0; i < text.size(); ++i) domain[i] = text[i];
  domain[text.size()] = 0;
  return true;
}

StringView TunnelAddresses::domain_view() const { return StringView(domain); }

bool TunnelAddresses::add_domain(StringView text) {
  text = text.trimmed();
  if (text.empty() || text.size() >= kMaxDomainBytes) [[unlikely]] return false;
  for (char c : text)
    if (static_cast<uint8_t>(c) <= 0x20 || c == 0x7F) [[unlikely]] return false;
  for (uint32_t i = 0, n = domain_count(); i < n; ++i)
    if (domain_at(i).equals_ignore_case(text)) return false;
  if (domain[0] == 0) return set_domain(text);
  if (text.size() + 1 > kMaxDomainBytes - more_domain_bytes) return false;
  for (char c : text) more_domains[more_domain_bytes++] = c;
  more_domains[more_domain_bytes++] = 0;
  return true;
}

uint32_t TunnelAddresses::domain_count() const {
  uint32_t n = domain[0] != 0;
  for (uint32_t i = 0; i < more_domain_bytes && i < kMaxDomainBytes; ++i) n += more_domains[i] == 0;
  return n;
}

StringView TunnelAddresses::domain_at(uint32_t index) const {
  if (domain[0] != 0) {
    if (index == 0) return domain_view();
    --index;
  }
  uint32_t start = 0;
  for (uint32_t i = 0; i < more_domain_bytes && i < kMaxDomainBytes; ++i) {
    if (more_domains[i] != 0) continue;
    if (index-- == 0) return StringView(more_domains + start, i - start);
    start = i + 1;
  }
  return StringView();
}

// --- split DNS by domain

namespace {

// `text` without a leading "*." or dots and without trailing dots, if it is then a DNS name (RFC 1035 2.3.4: labels of 1 to 63 bytes,
// 253 in all; any byte but a dot, a blank or a control character, as resolvers take); else empty.
StringView rule_domain(StringView text) {
  if (text.starts_with("*.")) text = text.without_prefix(2);
  while (text.starts_with('.')) text = text.without_prefix(1);
  while (text.ends_with('.')) text = text.without_suffix(1);
  if (text.empty() || text.size() > 253) return StringView();
  uint32_t label = 0;
  for (char c : text) {
    if (static_cast<uint8_t>(c) <= 0x20 || c == 0x7F || c == ',' || c == ';') [[unlikely]] return StringView();
    label = c == '.' ? 0 : label + 1;
    if (label > 63) [[unlikely]] return StringView();
  }
  // (an empty label: two dots in a row)
  for (uint64_t i = 1; i < text.size(); ++i)
    if (text[i] == '.' && text[i - 1] == '.') [[unlikely]] return StringView();
  return text;
}

bool is_list_separator(char c) { return c == ',' || c == ';' || c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

}  // namespace

uint32_t TunnelAddresses::DnsRule::domain_count() const {
  uint32_t n = 0;
  for (uint32_t i = 0; i < domain_bytes && i < kMaxDomainBytes; ++i) n += domains[i] == 0;
  return n;
}

StringView TunnelAddresses::DnsRule::domain_at(uint32_t index) const {
  uint32_t start = 0;
  for (uint32_t i = 0; i < domain_bytes && i < kMaxDomainBytes; ++i) {
    if (domains[i] != 0) continue;
    if (index-- == 0) return StringView(domains + start, i - start);
    start = i + 1;
  }
  return StringView();
}

bool TunnelAddresses::DnsRule::operator==(const DnsRule& o) const {
  bool same = domain_bytes == o.domain_bytes && dns_count == o.dns_count &&
              StringView(domains, domain_bytes < kMaxDomainBytes ? domain_bytes : kMaxDomainBytes) ==
                  StringView(o.domains, o.domain_bytes < kMaxDomainBytes ? o.domain_bytes : kMaxDomainBytes);
  for (uint32_t i = 0; same && i < dns_count && i < kMaxDns; ++i) same = dns[i] == o.dns[i];
  return same;
}

bool TunnelAddresses::add_dns_rule(StringView list, ArrayView<const IpAddress> servers) {
  if (dns_rule_count >= kMaxDnsRules) [[unlikely]] return false;
  DnsRule rule;
  for (const IpAddress& server : servers) {
    if (server.is_unspecified() || rule.dns_count >= kMaxDns) continue;
    bool there = false;
    for (uint32_t k = 0; k < rule.dns_count; ++k) there |= rule.dns[k] == server;
    if (!there) rule.dns[rule.dns_count++] = server;
  }
  if (rule.dns_count == 0) [[unlikely]] return false;
  uint64_t at = 0;
  while (at < list.size()) {
    while (at < list.size() && is_list_separator(list[at])) ++at;
    const uint64_t start = at;
    while (at < list.size() && !is_list_separator(list[at])) ++at;
    const StringView name = rule_domain(list.substr(start, at - start));
    if (name.empty()) continue;
    bool there = false;
    for (uint32_t i = 0, n = rule.domain_count(); i < n; ++i) there |= rule.domain_at(i).equals_ignore_case(name);
    if (there || name.size() + 1 > kMaxDomainBytes - rule.domain_bytes) continue;
    for (char c : name) rule.domains[rule.domain_bytes++] = static_cast<char>(c + (static_cast<uint8_t>(c - 'A') < 26) * ('a' - 'A'));
    rule.domains[rule.domain_bytes++] = 0;
  }
  if (rule.domain_bytes == 0) [[unlikely]] return false;
  dns_rules[dns_rule_count++] = rule;
  return true;
}

}  // namespace network::vpn
