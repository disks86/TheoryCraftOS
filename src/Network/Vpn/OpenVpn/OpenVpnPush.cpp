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

#include "Network/Vpn/OpenVpn/OpenVpnPush.hpp"
#include "Crypto/X509.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/Vpn/VpnSettings.hpp"

namespace network::vpn::openvpn {

bool parse_compress(StringView value, bool comp_lzo, CompressFraming* out) {
  const StringView v = value.trimmed();
  if (comp_lzo) {   // comp-lzo [yes|no|adaptive]: the LZO framing whatever the value (with "no", nothing is compressed)
    if (v.empty() || v.equals_ignore_case("yes") || v.equals_ignore_case("no") || v.equals_ignore_case("adaptive")) {
      *out = CompressFraming::LzoV1;
      return true;
    }
    return false;
  }
  if (v.empty() || v.equals_ignore_case("stub") || v.equals_ignore_case("lz4")) *out = CompressFraming::SwapV1;
  else if (v.equals_ignore_case("stub-v2") || v.equals_ignore_case("lz4-v2")) *out = CompressFraming::V2;
  else if (v.equals_ignore_case("lzo") || v.equals_ignore_case("lzo-no") || v.equals_ignore_case("yes") || v.equals_ignore_case("adaptive")) *out = CompressFraming::LzoV1;
  else if (v.equals_ignore_case("migrate") || v.equals_ignore_case("none") || v.equals_ignore_case("no")) *out = CompressFraming::None;
  else return false;
  return true;
}

bool PushedOptions::add_route(const IpPrefix& p) {
  for (uint32_t i = 0; i < route_count; ++i)
    if (routes[i].address == p.address && routes[i].length == p.length) return true;
  if (route_count == kMaxRoutes) [[unlikely]] return false;
  routes[route_count++] = p;
  return true;
}

bool PushedOptions::add_excluded(const IpPrefix& p) {
  for (uint32_t i = 0; i < excluded_count; ++i)
    if (excluded[i].address == p.address && excluded[i].length == p.length) return true;
  if (excluded_count == kMaxRoutes) [[unlikely]] return false;
  excluded[excluded_count++] = p;
  return true;
}

bool PushedOptions::add_dns(const IpAddress& a) {
  for (uint32_t i = 0; i < dns_count; ++i)
    if (dns[i] == a) return true;
  if (dns_count == kMaxDns) return true;   // (more than fit: the first ones are used, as a system resolver would)
  dns[dns_count++] = a;
  return true;
}

int split_words(StringView option, StringView* words, int max, ArrayView<char> scratch) {
  int count = 0;
  uint64_t out = 0, i = 0;
  const uint64_t n = option.size();
  while (i < n) {
    while (i < n && (option[i] == ' ' || option[i] == '\t')) ++i;
    if (i == n) break;
    if (count == max) [[unlikely]] return -1;
    const uint64_t start = out;
    char quote = 0;
    while (i < n) {
      const char c = option[i];
      if (quote) {
        if (c == quote) {
          quote = 0;
          ++i;
          continue;
        }
        if (quote == '"' && c == '\\' && i + 1 < n) {
          if (out == scratch.size()) [[unlikely]] return -1;
          scratch[out++] = option[i + 1];
          i += 2;
          continue;
        }
      } else {
        if (c == ' ' || c == '\t') break;
        if (c == '"' || c == '\'') {
          quote = c;
          ++i;
          continue;
        }
      }
      if (out == scratch.size()) [[unlikely]] return -1;
      scratch[out++] = c;
      ++i;
    }
    if (quote) [[unlikely]] return -1;   // an unterminated quote
    words[count++] = StringView(scratch.data() + start, out - start);
  }
  return count;
}

FilterAction pull_filter(StringView rules, StringView option) {
  uint64_t cursor = 0;
  StringView line;
  while (VpnSettings::next_line(rules, &cursor, &line)) {
    StringView words[3];
    char scratch[512];
    const int n = split_words(line, words, 3, ArrayView<char>(scratch));
    if (n < 2) continue;
    if (!option.starts_with(words[1])) continue;
    if (words[0].equals_ignore_case("ignore")) return FilterAction::Ignore;
    if (words[0].equals_ignore_case("reject")) return FilterAction::Reject;
    if (words[0].equals_ignore_case("accept")) return FilterAction::Accept;
  }
  return FilterAction::Accept;
}

namespace {

bool number(StringView text, uint64_t limit, uint64_t* out) {
  if (text.empty() || text.size() > 10 || !text.parse_uint(out) || *out > limit) [[unlikely]] return false;
  return true;
}

// "1.2.3.4", "1.2.3.4:53", "2001:db8::1", "[2001:db8::1]:53"
bool parse_address_port(StringView text, IpAddress* out) {
  if (text.starts_with('[')) {
    const uint64_t close = text.find(']');
    if (close == StringView::npos) [[unlikely]] return false;
    Ipv6Address a;
    if (!parse_ipv6(text.substr(1, close - 1), &a)) [[unlikely]] return false;
    *out = IpAddress(a);
    return true;
  }
  Ipv4Address v4;
  Ipv6Address v6;
  if (parse_ipv4(text, &v4)) {
    *out = IpAddress(v4);
    return true;
  }
  if (parse_ipv6(text, &v6)) {
    *out = IpAddress(v6);
    return true;
  }
  StringView host, port;
  if (text.split_once(':', &host, &port) && parse_ipv4(host, &v4)) {
    *out = IpAddress(v4);
    return true;
  }
  return false;
}

bool copy_text(StringView text, char* out, uint32_t size) {
  if (text.size() >= size) [[unlikely]] return false;
  for (uint64_t i = 0; i < text.size(); ++i) out[i] = text[i];
  out[text.size()] = 0;
  return true;
}

}  // namespace

bool apply_push_option(StringView option, PushedOptions* o, const char** why) {
  StringView w[16];
  char scratch[PushedOptions::kMaxText * 2];
  const int n = split_words(option.trimmed(), w, 16, ArrayView<char>(scratch));
  if (n < 0) [[unlikely]] {
    *why = "a pushed option is malformed";
    return false;
  }
  if (n == 0) return true;
  const StringView name = w[0];
  const auto bad = [&](const char* reason) {
    *why = reason;
    return false;
  };
  uint64_t v = 0;
  if (name == "ifconfig") {
    if (n < 3 || !parse_ipv4(w[1], &o->ifconfig_local) || !parse_ipv4(w[2], &o->ifconfig_second)) [[unlikely]] return bad("bad ifconfig in the push");
    o->have_ifconfig = true;
    return true;
  }
  if (name == "ifconfig-ipv6") {
    IpPrefix p;
    if (n < 2 || !parse_prefix(w[1], &p) || !p.address.v6) [[unlikely]] return bad("bad ifconfig-ipv6 in the push");
    // (parse_prefix clears the host bits: take the address itself again)
    StringView address, length;
    if (!w[1].split_once('/', &address, &length) || !parse_ipv6(address, &o->ifconfig6)) [[unlikely]] return bad("bad ifconfig-ipv6 in the push");
    o->ifconfig6_prefix = p.length;
    if (n >= 3 && !parse_ipv6(w[2], &o->ifconfig6_remote)) [[unlikely]] return bad("bad ifconfig-ipv6 remote in the push");
    o->have_ifconfig6 = true;
    return true;
  }
  if (name == "topology") {
    if (n < 2) [[unlikely]] return bad("bad topology in the push");
    if (w[1] == "net30") o->topology = Topology::Net30;
    else if (w[1] == "p2p") o->topology = Topology::P2p;
    else if (w[1] == "subnet") o->topology = Topology::Subnet;
    else return bad("unknown topology in the push");
    return true;
  }
  if (name == "route-gateway") {
    if (n < 2) [[unlikely]] return bad("bad route-gateway in the push");
    if (w[1] == "dhcp") {   // (dev tap: the gateway DHCP over the tunnel gives)
      o->route_gateway_dhcp = true;
      return true;
    }
    if (!parse_ipv4(w[1], &o->route_gateway)) [[unlikely]] return bad("bad route-gateway in the push");
    o->have_route_gateway = true;
    return true;
  }
  if (name == "route") {
    if (n < 2) [[unlikely]] return bad("bad route in the push");
    Ipv4Address network, mask = Ipv4Address::make(255, 255, 255, 255);
    if (!parse_ipv4(w[1], &network)) {
      ++o->ignored;   // a host name or a special name (vpn_gateway, remote_host): nothing a pushed route can be resolved with here
      return true;
    }
    if (n >= 3 && w[2] != "default" && !parse_ipv4(w[2], &mask)) [[unlikely]] return bad("bad route netmask in the push");
    uint8_t length = 0;
    if (!netmask_length(mask, &length)) [[unlikely]] return bad("a pushed route's netmask is not contiguous");
    IpPrefix p;
    p.address = IpAddress(network);
    p.length = length;
    p.normalize();
    const bool outside = n >= 4 && w[3] == "net_gateway";
    if (!(outside ? o->add_excluded(p) : o->add_route(p))) [[unlikely]] return bad("too many pushed routes");
    return true;
  }
  if (name == "route-ipv6") {
    IpPrefix p;
    if (n < 2 || !parse_prefix(w[1], &p) || !p.address.v6) [[unlikely]] return bad("bad route-ipv6 in the push");
    const bool outside = n >= 3 && w[2] == "net_gateway";
    if (!(outside ? o->add_excluded(p) : o->add_route(p))) [[unlikely]] return bad("too many pushed routes");
    return true;
  }
  if (name == "redirect-gateway") {
    bool v4 = true, v6 = false;
    for (int i = 1; i < n; ++i) {
      if (w[i] == "!ipv4") v4 = false;
      else if (w[i] == "ipv6") v6 = true;
      else if (w[i] == "block-local") o->block_local = true;
      // def1, local, autolocal, bypass-dhcp, bypass-dns: how the default route is installed, which the manager decides here
    }
    o->redirect_ipv4 = o->redirect_ipv4 || v4;
    o->redirect_ipv6 = o->redirect_ipv6 || v6;
    return true;
  }
  if (name == "dhcp-option") {
    if (n < 2) [[unlikely]] return bad("bad dhcp-option in the push");
    const StringView kind = w[1];
    if (kind.equals_ignore_case("DNS") || kind.equals_ignore_case("DNS6")) {
      IpAddress a;
      if (n < 3 || !parse_address_port(w[2], &a)) [[unlikely]] return bad("bad dhcp-option DNS in the push");
      return o->add_dns(a);
    }
    if (kind.equals_ignore_case("DOMAIN") || kind.equals_ignore_case("ADAPTER_DOMAIN_SUFFIX") || kind.equals_ignore_case("DOMAIN-SEARCH")) {
      if (n < 3) [[unlikely]] return bad("bad dhcp-option DOMAIN in the push");
      // DOMAIN wins over a search domain; the first of each
      if (o->domain[0] == 0 || kind.equals_ignore_case("DOMAIN")) {
        if (kind.equals_ignore_case("DOMAIN-SEARCH") && o->domain[0] != 0) return true;
        if (!copy_text(w[2], o->domain, sizeof o->domain)) [[unlikely]] return bad("a pushed domain is too long");
      }
      return true;
    }
    ++o->ignored;   // WINS, NBDD, NTP, NBT, NBS, DISABLE-NBT, PROXY_*: Windows' NetBIOS and proxy settings
    return true;
  }
  if (name == "dns") {   // OpenVPN 2.6: dns server <n> address <a> [<a> ...] | dns search-domains <d> ...
    if (n >= 3 && w[1] == "search-domains") {
      if (o->domain[0] == 0 && !copy_text(w[2], o->domain, sizeof o->domain)) [[unlikely]] return bad("a pushed domain is too long");
      return true;
    }
    if (n >= 5 && w[1] == "server" && w[3] == "address") {
      for (int i = 4; i < n; ++i) {
        IpAddress a;
        if (!parse_address_port(w[i], &a)) [[unlikely]] return bad("bad dns server address in the push");
        if (!o->add_dns(a)) [[unlikely]] return false;
      }
      return true;
    }
    ++o->ignored;   // resolve-domains, dnssec, transport, sni: the system resolver's own choices
    return true;
  }
  if (name == "ping") {
    if (n < 2 || !number(w[1], 86400, &v)) [[unlikely]] return bad("bad ping in the push");
    o->ping = static_cast<uint32_t>(v);
    return true;
  }
  if (name == "ping-restart" || name == "ping-exit") {
    if (n < 2 || !number(w[1], 86400, &v)) [[unlikely]] return bad("bad ping-restart in the push");
    o->ping_restart = static_cast<uint32_t>(v);
    o->ping_exit = name == "ping-exit";
    return true;
  }
  if (name == "peer-id") {
    if (n < 2 || !number(w[1], 0xFFFFFE, &v)) [[unlikely]] return bad("bad peer-id in the push");
    o->peer_id = static_cast<int32_t>(v);
    return true;
  }
  if (name == "cipher") {
    if (n < 2 || !parse_cipher(w[1], &o->cipher)) [[unlikely]] return bad("the server pushed a cipher that is not supported");
    o->have_cipher = true;
    return true;
  }
  if (name == "auth") {
    if (n < 2 || !parse_digest(w[1], &o->auth)) [[unlikely]] return bad("the server pushed an auth digest that is not supported");
    o->have_auth = true;
    return true;
  }
  if (name == "tun-mtu") {
    if (n < 2 || !number(w[1], 65535, &v) || v < 576) [[unlikely]] return bad("bad tun-mtu in the push");
    o->tun_mtu = static_cast<uint32_t>(v);
    return true;
  }
  if (name == "auth-token") {
    if (n < 2 || !copy_text(w[1], o->auth_token, sizeof o->auth_token)) [[unlikely]] return bad("bad auth-token in the push");
    return true;
  }
  if (name == "auth-token-user") {
    uint8_t decoded[PushedOptions::kMaxText];
    const int64_t length = n >= 2 ? crypto::base64_decode(w[1].data(), w[1].size(), decoded, sizeof decoded - 1) : -1;
    if (length <= 0) [[unlikely]] return bad("bad auth-token-user in the push");
    return copy_text(StringView(ConstByteView(decoded, static_cast<uint64_t>(length))), o->auth_token_user, sizeof o->auth_token_user) ||
           bad("bad auth-token-user in the push");
  }
  if (name == "key-derivation") {
    if (n >= 2 && w[1] == "tls-ekm") o->tls_ekm = true;
    else return bad("the server pushed a key derivation that is not supported");
    return true;
  }
  if (name == "protocol-flags") {
    for (int i = 1; i < n; ++i) {
      if (w[i] == "tls-ekm") o->tls_ekm = true;
      else if (w[i] == "cc-exit") o->cc_exit = true;
      else return bad("the server pushed a protocol flag that was not offered");   // (dyn-tls-crypt is not offered)
    }
    return true;
  }
  if (name == "compress" || name == "comp-lzo" || name == "comp-noadapt") {
    const StringView value = n >= 2 ? w[1] : StringView();
    if (n > 2 || value.size() >= sizeof(PushedOptions::CompressOption::value)) [[unlikely]] return bad("the server pushed a compression that is not supported");
    if (name != "comp-noadapt" && !parse_compress(value, name == "comp-lzo", &o->compress)) [[unlikely]] return bad("the server pushed a compression that is not supported");
    if (o->compress_count >= PushedOptions::kMaxCompressOptions) [[unlikely]] return bad("the server pushed too many compression options");
    PushedOptions::CompressOption& c = o->compress_options[o->compress_count++];
    c.kind = name == "compress" ? 0 : name == "comp-lzo" ? 1 : 2;
    for (uint64_t i = 0; i < value.size(); ++i) c.value[i] = value[i];
    o->have_compress = true;
    return true;
  }
  if (name == "explicit-exit-notify") {
    v = 1;
    if (n >= 2 && !number(w[1], 100, &v)) [[unlikely]] return bad("bad explicit-exit-notify in the push");
    o->explicit_exit_notify = static_cast<uint32_t>(v);
    return true;
  }
  if (name == "push-continuation") {
    o->more_follows = n >= 2 && w[1] == "2";
    return true;
  }
  // Options taken without effect here: the Windows and TAP ones, timers and buffer sizes the tunnel does not have, scripts' environment.
  ++o->ignored;
  return true;
}

bool parse_push_reply(StringView options, StringView filter, PushedOptions* out, const char** why) {
  out->more_follows = false;
  StringView rest = options;
  StringView item;
  while (rest.next_token(',', &item)) {
    const StringView option = item.trimmed();
    if (option.empty()) continue;
    switch (pull_filter(filter, option)) {
      case FilterAction::Ignore: continue;
      case FilterAction::Reject: *why = "a pushed option was rejected by pull-filter"; return false;
      case FilterAction::Accept: break;
    }
    if (!apply_push_option(option, out, why)) [[unlikely]] return false;
  }
  return true;
}

}  // namespace network::vpn::openvpn
