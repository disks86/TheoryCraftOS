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

// What an OpenVPN server pushes (PUSH_REPLY, OpenVPN 2.4 to 2.6), read into one structure: addresses (ifconfig with topology net30, p2p
// or subnet; ifconfig-ipv6), routes (route, route-ipv6, with net_gateway meaning "not through the VPN"), redirect-gateway and its flags,
// DNS (dhcp-option DNS / DNS6 / DOMAIN / DOMAIN-SEARCH / ADAPTER_DOMAIN_SUFFIX and the newer "dns server ... address" / "dns
// search-domains"), keepalives (ping, ping-restart, ping-exit), the data channel (cipher, auth, peer-id, key-derivation tls-ekm,
// protocol-flags), tun-mtu, auth-token, compression and explicit-exit-notify. Options a client has nothing to do with here (persist-tun,
// route-delay, setenv, echo, sndbuf, block-outside-dns on a system with no other DNS paths...) are taken and ignored; options that are
// malformed fail the push.
#pragma once
#include "Network/Vpn/OpenVpn/OpenVpnCrypto.hpp"
#include "Network/Vpn/VpnTypes.hpp"

namespace network::vpn::openvpn {

// How data packets are framed for compression (OpenVpnCompression.hpp decides it, and whether packets going out are compressed; incoming
// compressed packets are always decompressed).
enum class CompressFraming : uint8_t {
  None,     // no framing byte
  LzoV1,    // comp-lzo (yes / no / adaptive) and "compress lzo": a leading 0xFA (not compressed) or 0x66 (LZO)
  SwapV1,   // "compress" / "compress stub" / "compress lz4": the first byte goes to the end, 0xFB (not compressed) or 0x69 (LZ4) takes its place
  V2,       // "compress stub-v2" / "compress lz4-v2": only a packet starting with 0x50 gets a 0x50 0x00 prefix; 0x50 0x01 is LZ4
};
// The framing for a compress / comp-lzo value as the settings or a push name it ("", "stub", "stub-v2", "lz4", "lz4-v2", "lzo", "lzo-no",
// "migrate", "yes", "no", "adaptive"). False for anything else.
[[nodiscard]] bool parse_compress(StringView value, bool comp_lzo, CompressFraming* out);

enum class Topology : uint8_t { Net30, P2p, Subnet };

struct PushedOptions {
  static constexpr uint32_t kMaxRoutes = TunnelAddresses::kMaxRoutes, kMaxDns = TunnelAddresses::kMaxDns, kMaxText = 512;
  bool have_ifconfig = false;
  Ipv4Address ifconfig_local = kAnyAddress, ifconfig_second = kAnyAddress;   // the second: the peer (net30, p2p) or the netmask (subnet)
  Topology topology = Topology::Net30;
  bool have_ifconfig6 = false;
  Ipv6Address ifconfig6 = kIpv6Any, ifconfig6_remote = kIpv6Any;
  uint8_t ifconfig6_prefix = 128;
  bool have_route_gateway = false;
  Ipv4Address route_gateway = kAnyAddress;
  bool route_gateway_dhcp = false;   // route-gateway dhcp: (dev tap) the gateway is the one DHCP over the tunnel gives
  IpPrefix routes[kMaxRoutes];
  uint32_t route_count = 0;
  IpPrefix excluded[kMaxRoutes];
  uint32_t excluded_count = 0;
  bool redirect_ipv4 = false, redirect_ipv6 = false, block_local = false;
  IpAddress dns[kMaxDns];
  uint32_t dns_count = 0;
  char domain[TunnelAddresses::kMaxDomainBytes] = {};
  uint32_t ping = 0, ping_restart = 0;
  bool ping_exit = false;          // ping-exit: the time is ping_restart, but the tunnel ends instead of reconnecting
  int32_t peer_id = -1;            // -1: none pushed (P_DATA_V1)
  bool have_cipher = false;
  Cipher cipher = Cipher::Aes256Gcm;
  bool have_auth = false;
  Digest auth = Digest::Sha1;
  uint32_t tun_mtu = 0;
  char auth_token[kMaxText] = {};          // "" : none
  char auth_token_user[kMaxText] = {};     // (decoded from base64) "" : the user's own name
  bool tls_ekm = false, cc_exit = false;
  // The compression options pushed, in order (each applied to the profile's as OpenVPN's add_option() would; OpenVpnCompression.hpp):
  // kind 0 "compress", 1 "comp-lzo", 2 "comp-noadapt", and the argument.
  static constexpr uint32_t kMaxCompressOptions = 4;
  struct CompressOption {
    uint8_t kind = 0;
    char value[12] = {};
  };
  CompressOption compress_options[kMaxCompressOptions];
  uint32_t compress_count = 0;
  bool have_compress = false;
  CompressFraming compress = CompressFraming::None;   // the framing the last of them names by itself
  uint32_t explicit_exit_notify = 0;
  bool more_follows = false;               // push-continuation 2: another PUSH_REPLY comes
  uint32_t ignored = 0;                    // options taken but not used

  ~PushedOptions() {   // (the auth token is a credential)
    for (char& c : auth_token) c = 0;
  }
  [[nodiscard]] bool add_route(const IpPrefix& p);
  [[nodiscard]] bool add_excluded(const IpPrefix& p);
  [[nodiscard]] bool add_dns(const IpAddress& a);
};

// What pull-filter does with an option.
enum class FilterAction : uint8_t { Accept, Ignore, Reject };
// Applies the profile's pull-filter rules (one per line: "accept|ignore|reject <text>", the text optionally quoted) to `option`: the
// first rule whose text the option starts with decides; Accept when none does.
FilterAction pull_filter(StringView rules, StringView option);

// Reads one PUSH_REPLY message (the text after "PUSH_REPLY", that is ",opt,opt,..."; NUL already removed) into *out, applying `filter`
// (the pull-filter rules, "" for none). False, with the reason in *why (a static text), for a malformed option or one a reject rule
// matched.
[[nodiscard]] bool parse_push_reply(StringView options, StringView filter, PushedOptions* out, const char** why);

// One option by itself ("route 10.0.0.0 255.0.0.0"); what parse_push_reply does for each.
[[nodiscard]] bool apply_push_option(StringView option, PushedOptions* out, const char** why);

// Splits an option into its words (spaces and tabs between, '"' or '\'' quoting, '\\' escaping inside double quotes as OpenVPN does), at
// most `max` words into `words` (views into `scratch`, which receives the unquoted text). The word count; -1 if malformed or too many.
int split_words(StringView option, StringView* words, int max, ArrayView<char> scratch);

}  // namespace network::vpn::openvpn
