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

#include "Network/Vpn/OpenVpn/OpenVpnImport.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/Vpn/EthernetAdapter.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnCompression.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnCrypto.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnPush.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnSettings.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnStaticKey.hpp"

namespace network::vpn::openvpn {

namespace {

struct Importer {
  explicit Importer(allocators::IAllocator& a)
      : remotes(a), routes(a), excluded(a), dns(a), domains(a), pull_filter(a), ca(a), cert(a), key(a), wrap_key(a), user(a), password(a), proxy_user(a),
        proxy_password(a), proxy(a), data_ciphers(a), compress(a), verify_name(a), verify_type(a), static_challenge(a), cipher(a), auth(a), first_host(a),
        static_key(a), fragment(a), mssfix(a), lladdr(a), ifconfig(a), ifconfig6(a), topology(a), route_gateway(a), replay_window(a) {}
  ~Importer() {
    String* secret_texts[] = {&key, &wrap_key, &password, &proxy_password, &static_key};
    for (String* s : secret_texts)
      for (uint64_t i = 0; i < s->size(); ++i) s->set(i, 0);
  }
  String remotes, routes, excluded, dns, domains, pull_filter;
  String ca, cert, key, wrap_key, user, password, proxy_user, proxy_password, proxy;
  String data_ciphers, compress, verify_name, verify_type, static_challenge, cipher, auth;
  String first_host;   // (a copy: the words of a line live only while it is read)
  String static_key, fragment, mssfix, lladdr, ifconfig, ifconfig6, topology, route_gateway, replay_window;
  CompressOptions comp;            // compress, comp-lzo, comp-noadapt and allow-compression, applied in order as OpenVPN does
  bool secret = false, tap = false, no_replay = false;
  const char* secret_direction = nullptr;
  uint64_t first_port = 0, default_port = 0;
  const char* proto = nullptr;
  const char* first_proto = nullptr;
  const char* wrap = nullptr;
  const char* key_direction = nullptr;
  const char* socks_or_http = nullptr;
  const char* remote_cert_tls = nullptr;
  const char* tls_min = nullptr;
  const char* tls_max = nullptr;
  bool redirect = false, route_nopull = false, auth_user_pass = false, static_echo = false;
  uint64_t mtu = 0, reneg_sec = ~0ull, reneg_bytes = ~0ull, reneg_pkts = ~0ull, hand_window = ~0ull, tran_window = ~0ull, ping = ~0ull, ping_restart = ~0ull,
           exit_notify = ~0ull;
  uint32_t remote_count = 0;
};

bool line_of(StringView text, uint64_t* cursor, StringView* line) {
  if (*cursor >= text.size()) return false;
  uint64_t end = *cursor;
  while (end < text.size() && text[end] != '\n') ++end;
  *line = text.substr(*cursor, end - *cursor);
  if (!line->empty() && (*line)[line->size() - 1] == '\r') *line = line->substr(0, line->size() - 1);
  *cursor = end + 1;
  return true;
}

bool fail(String* why, StringView reason) {
  if (why) (void)why->assign(reason);
  return false;
}

bool add_line(String* list, StringView line) { return (list->empty() || list->push_back('\n')) && list->append(line); }

bool number(StringView text, uint64_t* out) { return !text.empty() && text.size() <= 10 && text.parse_uint(out); }

bool proto_of(StringView word, const char** out) {
  if (word == "udp" || word == "udp4" || word == "udp6") *out = "udp";
  else if (word == "tcp" || word == "tcp4" || word == "tcp6" || word == "tcp-client" || word == "tcp4-client" || word == "tcp6-client") *out = "tcp";
  else return false;
  return true;
}

}  // namespace

bool import_openvpn_config(StringView text, VpnProfile* profile, ImportSecretSink secret, void* context, String* why) {
  allocators::IAllocator& a = profile->name.allocator();
  Importer in(a);
  uint64_t cursor = 0;
  StringView line;
  while (line_of(text, &cursor, &line)) {
    line = line.trimmed();
    if (line.empty() || line[0] == '#' || line[0] == ';') continue;
    // an inline file: <tag> ... </tag>
    if (line[0] == '<') {
      if (line.size() < 3 || line[line.size() - 1] != '>') [[unlikely]] return fail(why, "a line starting with '<' is not an inline file's tag");
      const StringView tag = line.substr(1, line.size() - 2);
      const uint64_t body_start = cursor;
      uint64_t body_end = body_start;
      bool closed = false;
      while (line_of(text, &cursor, &line)) {
        const StringView t = line.trimmed();
        if (t.size() == tag.size() + 3 && t.starts_with("</") && t.substr(2, tag.size()) == tag && t[t.size() - 1] == '>') {
          closed = true;
          break;
        }
        body_end = cursor;
      }
      if (!closed) [[unlikely]] return fail(why, "an inline file is not closed (</...> missing)");
      const StringView body = text.substr(body_start, body_end > body_start ? body_end - body_start : 0);
      bool ok = true;
      if (tag == "ca") ok = in.ca.append(body);
      else if (tag == "cert" || tag == "extra-certs") ok = in.cert.append(body);
      else if (tag == "key") ok = in.key.assign(body);
      else if (tag == "tls-auth" || tag == "tls-crypt" || tag == "tls-crypt-v2") {
        ok = in.wrap_key.assign(body);
        in.wrap = tag == "tls-auth" ? "tls-auth" : tag == "tls-crypt" ? "tls-crypt" : "tls-crypt-v2";
      } else if (tag == "auth-user-pass" || tag == "http-proxy-user-pass") {
        uint64_t c = 0;
        StringView u, p;
        (void)line_of(body, &c, &u);
        (void)line_of(body, &c, &p);
        if (tag == "auth-user-pass") {
          in.auth_user_pass = true;
          ok = in.user.assign(u.trimmed()) && in.password.assign(p);
        } else {
          ok = in.proxy_user.assign(u.trimmed()) && in.proxy_password.assign(p);
        }
      } else if (tag == "pkcs12") {
        return fail(why, "PKCS #12 bundles are not supported: give the certificate and key as <cert> and <key>");
      } else if (tag == "secret") {
        ok = in.static_key.assign(body);   // static key mode: the shared key
        in.secret = true;
      } else if (tag == "dh" || tag == "connection" || tag == "crl-verify" || tag == "peer-fingerprint") {
        if (tag == "connection") [[unlikely]] return fail(why, "<connection> blocks are not supported: list the servers with remote");
        if (tag == "peer-fingerprint") [[unlikely]] return fail(why, "peer-fingerprint is not supported: give the server's CA as <ca>");
        // (dh is a server's; crl-verify is not checked here)
      }
      if (!ok) [[unlikely]] return fail(why, "out of memory");
      continue;
    }
    StringView w[16];
    char scratch[4096];
    const int n = split_words(line, w, 16, ArrayView<char>(scratch));
    if (n <= 0) [[unlikely]] return fail(why, "a line could not be read (unbalanced quotes, or too long)");
    StringView name = w[0];
    if (name.starts_with("--")) name = name.substr(2);
    const auto inline_or_refuse = [&](int index) {
      // a file argument: only "[inline]" is taken
      return n <= index || w[index] == "[inline]";
    };
    uint64_t v = 0;
    bool ok = true;
    if (name == "dev" || name == "dev-type") {
      if (n < 2) [[unlikely]] return fail(why, "dev needs a device");
      if (name == "dev-type" && w[1] != "tun" && w[1] != "tap") [[unlikely]] return fail(why, "dev-type must be tun or tap");
      if (name == "dev-type") in.tap = w[1] == "tap";
      else if (w[1].starts_with("tap")) in.tap = true;   // (dev tapN: an Ethernet bridge; dev tunN, or a name of its own with dev-type)
      else if (w[1].starts_with("tun")) in.tap = false;
    } else if (name == "remote") {
      if (n < 2) [[unlikely]] return fail(why, "remote needs a server");
      const char* p = nullptr;
      if (n >= 4 && !proto_of(w[3], &p)) [[unlikely]] return fail(why, "remote's protocol must be udp or tcp");
      if (n >= 3 && (!number(w[2], &v) || v == 0 || v > 65535)) [[unlikely]] return fail(why, "remote's port is not a port number");
      if (in.remote_count == 0) {
        ok = in.first_host.assign(w[1]);
        in.first_port = n >= 3 ? v : 0;
        in.first_proto = p;
      } else {
        String entry(a);
        ok = entry.append(w[1]) && (n < 3 || (entry.push_back(' ') && entry.append(w[2]))) && (n < 4 || (entry.push_back(' ') && entry.append(p))) &&
             add_line(&in.remotes, entry.view());
      }
      ++in.remote_count;
    } else if (name == "port" || name == "rport") {
      if (n < 2 || !number(w[1], &v) || v == 0 || v > 65535) [[unlikely]] return fail(why, "port is not a port number");
      in.default_port = v;
    } else if (name == "proto") {
      if (n < 2 || !proto_of(w[1], &in.proto)) [[unlikely]] return fail(why, "proto must be udp or tcp");
    } else if (name == "ca" || name == "cert" || name == "key" || name == "tls-auth" || name == "tls-crypt" || name == "tls-crypt-v2" || name == "extra-certs") {
      if (!inline_or_refuse(1)) {
        String reason(a);
        (void)(reason.append("the configuration refers to the file \"") && reason.append(w[1]) &&
               reason.append("\": files are not read; paste its contents inline, as <") && reason.append(name) && reason.append(">"));
        return fail(why, reason.view());
      }
      if (name == "tls-auth" && n >= 3) in.key_direction = w[2] == "0" ? "0" : w[2] == "1" ? "1" : nullptr;
      if (name == "tls-auth" || name == "tls-crypt" || name == "tls-crypt-v2") in.wrap = name == "tls-auth" ? "tls-auth" : name == "tls-crypt" ? "tls-crypt" : "tls-crypt-v2";
    } else if (name == "key-direction") {
      if (n < 2 || (w[1] != "0" && w[1] != "1")) [[unlikely]] return fail(why, "key-direction must be 0 or 1");
      in.key_direction = w[1] == "0" ? "0" : "1";
    } else if (name == "cipher" && n >= 2 && w[1].equals_ignore_case("none")) {
      ok = in.cipher.assign("none");   // (static key mode only: the tunnel refuses it with TLS)
    } else if (name == "cipher" || name == "data-ciphers-fallback") {
      Cipher c;
      if (n < 2 || !parse_cipher(w[1], &c)) [[unlikely]] return fail(why, "the cipher is not supported (AES-GCM, ChaCha20-Poly1305, AES-CBC and BF-CBC are)");
      ok = in.cipher.assign(cipher_name(c));
      // OpenVPN 2.4/2.5 also offer the configured cipher for negotiation
      if (ok && name == "cipher" && in.data_ciphers.empty()) ok = in.data_ciphers.assign("AES-256-GCM:AES-128-GCM:CHACHA20-POLY1305");
      if (ok && name == "cipher" && cipher_is_aead(c) && in.data_ciphers.view().find(StringView(cipher_name(c))) == StringView::npos)
        ok = in.data_ciphers.push_back(':') && in.data_ciphers.append(cipher_name(c));
    } else if (name == "data-ciphers" || name == "ncp-ciphers") {
      if (n < 2) [[unlikely]] return fail(why, "data-ciphers needs a list");
      in.data_ciphers.clear();
      StringView rest = w[1], item;
      while (rest.next_token(':', &item)) {
        Cipher c;
        const bool optional = item.starts_with("?");
        if (!parse_cipher(optional ? item.substr(1) : item, &c)) {
          if (optional) continue;
          return fail(why, "data-ciphers names a cipher that is not supported");
        }
        ok = ok && (in.data_ciphers.empty() || in.data_ciphers.push_back(':')) && in.data_ciphers.append(cipher_name(c));
      }
    } else if (name == "auth") {
      Digest d;
      if (n < 2 || !parse_digest(w[1], &d)) [[unlikely]] return fail(why, "the auth digest is not supported");
      ok = in.auth.assign(digest_name(d));
    } else if (name == "auth-user-pass") {
      in.auth_user_pass = true;   // (a file is not read: the user is asked for the password)
    } else if (name == "verify-x509-name") {
      if (n < 2) [[unlikely]] return fail(why, "verify-x509-name needs a name");
      ok = in.verify_name.assign(w[1]);
      if (n >= 3) {
        if (w[2] != "subject" && w[2] != "name" && w[2] != "name-prefix") [[unlikely]] return fail(why, "verify-x509-name's type must be subject, name or name-prefix");
        ok = ok && in.verify_type.assign(w[2]);
      }
    } else if (name == "remote-cert-tls" || name == "ns-cert-type") {
      if (n < 2 || w[1] != "server") [[unlikely]] return fail(why, "remote-cert-tls must be server in a client configuration");
      in.remote_cert_tls = "server";
    } else if (name == "tls-version-min") {
      if (n < 2) [[unlikely]] return fail(why, "tls-version-min needs a version");
      if (w[1] == "1.3") in.tls_min = "1.3";
      else if (w[1] == "1.0" || w[1] == "1.1" || w[1] == "1.2") in.tls_min = "1.2";
      else return fail(why, "tls-version-min must be 1.0 to 1.3");
    } else if (name == "tls-version-max") {
      if (n < 2) [[unlikely]] return fail(why, "tls-version-max needs a version");
      if (w[1] == "1.2") in.tls_max = "1.2";
      else if (w[1] == "1.3") in.tls_max = nullptr;
      else return fail(why, "tls-version-max below 1.2 is not supported");
    } else if (name == "reneg-sec" || name == "reneg-bytes" || name == "reneg-pkts" || name == "hand-window" || name == "tran-window" || name == "tun-mtu" ||
               name == "ping" || name == "ping-restart" || name == "ping-exit") {
      if (n < 2 || !number(w[1], &v)) [[unlikely]] return fail(why, "a timer or size is not a number");
      if (name == "reneg-sec") in.reneg_sec = v;
      else if (name == "reneg-bytes") in.reneg_bytes = v;
      else if (name == "reneg-pkts") in.reneg_pkts = v;
      else if (name == "hand-window") in.hand_window = v;
      else if (name == "tran-window") in.tran_window = v;
      else if (name == "tun-mtu") in.mtu = v;
      else if (name == "ping") in.ping = v;
      else in.ping_restart = v;
    } else if (name == "keepalive") {
      uint64_t restart = 0;
      if (n < 3 || !number(w[1], &v) || !number(w[2], &restart)) [[unlikely]] return fail(why, "keepalive needs two numbers");
      in.ping = v;
      in.ping_restart = restart;
    } else if (name == "explicit-exit-notify") {
      v = 1;
      if (n >= 2 && !number(w[1], &v)) [[unlikely]] return fail(why, "explicit-exit-notify's count is not a number");
      in.exit_notify = v;
    } else if (name == "route") {
      if (n < 2) [[unlikely]] return fail(why, "route needs a network");
      Ipv4Address network, mask = Ipv4Address::make(255, 255, 255, 255);
      if (!parse_ipv4(w[1], &network)) [[unlikely]] return fail(why, "a route's network must be an IPv4 address (names are not resolved at import)");
      uint8_t length = 32;
      if (n >= 3 && w[2] != "default" && !parse_ipv4(w[2], &mask)) [[unlikely]] return fail(why, "a route's netmask is malformed");
      if (!netmask_length(mask, &length)) [[unlikely]] return fail(why, "a route's netmask is not contiguous");
      IpPrefix p;
      p.address = IpAddress(network);
      p.length = length;
      p.normalize();
      char out[64];
      const uint32_t len = format_prefix(p, ArrayView<char>(out));
      ok = len != 0;
      ok = ok && add_line(n >= 4 && w[3] == "net_gateway" ? &in.excluded : &in.routes, StringView(out, len));   // (net_gateway: kept off the tunnel)
    } else if (name == "route-ipv6") {
      IpPrefix p;
      if (n < 2 || !parse_prefix(w[1], &p)) [[unlikely]] return fail(why, "a route-ipv6 is malformed");
      ok = add_line(&in.routes, w[1]);
    } else if (name == "route-nopull") {
      in.route_nopull = true;
    } else if (name == "pull-filter") {
      if (n < 3 || (w[1] != "accept" && w[1] != "ignore" && w[1] != "reject")) [[unlikely]] return fail(why, "pull-filter must be accept, ignore or reject and a text");
      String rule(a);
      ok = rule.append(w[1]) && rule.append(" \"") && rule.append(w[2]) && rule.push_back('"') && add_line(&in.pull_filter, rule.view());
    } else if (name == "redirect-gateway" || name == "redirect-private") {
      in.redirect = name == "redirect-gateway";
    } else if (name == "dhcp-option") {
      if (n < 3) [[unlikely]] return fail(why, "dhcp-option needs a kind and a value");
      if (w[1] == "DNS" || w[1] == "DNS6") ok = add_line(&in.dns, w[2]);
      else if (w[1] == "DOMAIN" || w[1] == "DOMAIN-SEARCH" || w[1] == "ADAPTER_DOMAIN_SUFFIX") ok = add_line(&in.domains, w[2]);
    } else if (name == "http-proxy" || name == "socks-proxy") {
      if (n < 2) [[unlikely]] return fail(why, "the proxy needs a host");
      if (name == "http-proxy" && n >= 5 && w[4] == "ntlm") [[unlikely]] return fail(why, "NTLM proxy authentication is not supported (Basic and Digest are)");
      if (n >= 4 && !(w[3] == "auto" || w[3] == "auto-nct" || w[3] == "[inline]" || w[3] == "stdin"))
        return fail(why, "the proxy's credentials file is not read: give them inline as <http-proxy-user-pass>");
      ok = in.proxy.assign(w[1]) && (n < 3 || (in.proxy.push_back(' ') && in.proxy.append(w[2])));
      in.socks_or_http = name == "http-proxy" ? "http" : "socks";
    } else if (name == "static-challenge") {
      if (n < 2) [[unlikely]] return fail(why, "static-challenge needs a text");
      ok = in.static_challenge.assign(w[1]);
      in.static_echo = n >= 3 && w[2] == "1";
    } else if (name == "compress" || name == "comp-lzo" || name == "comp-noadapt" || name == "allow-compression") {
      const char* reason = "";
      if (n > 2 || (name == "allow-compression" && n != 2)) [[unlikely]] return fail(why, "a compression option has too many or too few words");
      if (!apply_compress_option(name, n >= 2 ? w[1] : StringView(), &in.comp, &reason)) [[unlikely]] return fail(why, reason);
    } else if (name == "secret") {
      // static key mode: secret [inline] [direction]
      if (!inline_or_refuse(1)) {
        String reason(a);
        (void)(reason.append("the configuration refers to the file \"") && reason.append(w[1]) &&
               reason.append("\": files are not read; paste its contents inline, as <secret>"));
        return fail(why, reason.view());
      }
      if (n >= 3 && w[2] != "0" && w[2] != "1") [[unlikely]] return fail(why, "secret's key direction must be 0 or 1");
      if (n >= 3) in.secret_direction = w[2] == "0" ? "0" : "1";
      in.secret = true;
    } else if (name == "fragment") {
      if (n < 2 || n > 3 || !number(w[1], &v) || v < 68 || v > 65535 || (n == 3 && w[2] != "mtu")) [[unlikely]]
        return fail(why, "fragment must be \"max [mtu]\" with max at least 68");
      ok = in.fragment.assign(w[1]) && (n < 3 || in.fragment.append(" mtu"));
    } else if (name == "mssfix") {
      if (n > 3 || (n >= 2 && !number(w[1], &v)) || (n == 3 && w[2] != "mtu" && w[2] != "fixed")) [[unlikely]] return fail(why, "mssfix must be \"[max] [mtu|fixed]\"");
      in.mssfix.clear();   // (no size: OpenVPN's default)
      if (n >= 2) ok = in.mssfix.assign(w[1]) && (n < 3 || (in.mssfix.push_back(' ') && in.mssfix.append(w[2])));
    } else if (name == "lladdr") {
      hardware::MacAddress mac;
      if (n < 2 || !parse_mac(w[1], &mac)) [[unlikely]] return fail(why, "lladdr must be a unicast MAC address");
      ok = in.lladdr.assign(w[1]);
    } else if (name == "ifconfig") {
      Ipv4Address x, y;
      if (n != 3 || !parse_ipv4(w[1], &x) || !parse_ipv4(w[2], &y)) [[unlikely]] return fail(why, "ifconfig must be two IPv4 addresses");
      ok = in.ifconfig.assign(w[1]) && in.ifconfig.push_back(' ') && in.ifconfig.append(w[2]);
    } else if (name == "ifconfig-ipv6") {
      IpPrefix p;
      Ipv6Address remote;
      if (n < 2 || n > 3 || !parse_prefix(w[1], &p) || !p.address.v6 || (n == 3 && !parse_ipv6(w[2], &remote))) [[unlikely]]
        return fail(why, "ifconfig-ipv6 must be \"address/bits [remote]\"");
      ok = in.ifconfig6.assign(w[1]) && (n < 3 || (in.ifconfig6.push_back(' ') && in.ifconfig6.append(w[2])));
    } else if (name == "topology") {
      if (n != 2 || (w[1] != "net30" && w[1] != "p2p" && w[1] != "subnet")) [[unlikely]] return fail(why, "topology must be net30, p2p or subnet");
      ok = in.topology.assign(w[1]);
    } else if (name == "route-gateway") {
      Ipv4Address g;
      if (n != 2 || (w[1] != "dhcp" && !parse_ipv4(w[1], &g))) [[unlikely]] return fail(why, "route-gateway must be an IPv4 address or dhcp");
      ok = in.route_gateway.assign(w[1]);
    } else if (name == "replay-window") {
      uint64_t t = 0;
      if (n < 2 || n > 3 || !number(w[1], &v) || v > kMaxReplayWindow || (n == 3 && (!number(w[2], &t) || t > kMaxReplayTime))) [[unlikely]]
        return fail(why, "replay-window must be \"n [t]\" with n at most 65536 and t at most 600");
      ok = in.replay_window.assign(w[1]) && (n < 3 || (in.replay_window.push_back(' ') && in.replay_window.append(w[2])));
    } else if (name == "no-replay") {
      in.no_replay = true;
    } else if (name == "server" || name == "mode" || name == "tls-server" || name == "server-bridge" || name == "client-to-client") {
      if (!(name == "mode" && n >= 2 && w[1] == "p2p")) [[unlikely]] return fail(why, "this is a server configuration, not a client's");
    } else if (name == "pkcs12" || name == "cryptoapicert" || name == "pkcs11-providers" || name == "management-external-key") {
      return fail(why, "the private key must be given as <key> (PKCS #12, the Windows certificate store, PKCS #11 and external keys are not supported)");
    } else {
      // client, pull, tls-client, nobind, persist-key, persist-tun, resolv-retry, verb, mute, mute-replay-warnings, float, user, group,
      // script-security, up, down, setenv, auth-nocache, remote-random, server-poll-timeout, connect-retry, tls-cipher, tun-mtu-extra,
      // tls-ciphersuites, block-outside-dns, sndbuf, rcvbuf, ...: nothing for this client to keep
    }
    if (!ok) [[unlikely]] return fail(why, "out of memory");
  }

  if (in.remote_count == 0) [[unlikely]] return fail(why, "the configuration names no server (remote)");
  if (in.secret) {
    // static key mode
    if (in.static_key.empty()) [[unlikely]] return fail(why, "the configuration uses secret (static key mode) but has no inline key for it (<secret>)");
    if (in.wrap) [[unlikely]] return fail(why, "secret (static key mode) cannot be used with tls-auth / tls-crypt");
    Key2 check;
    if (!parse_static_key(in.static_key.view(), &check)) [[unlikely]] return fail(why, "the shared key (secret) is not an OpenVPN static key");
    if (in.cipher.view() != "none" && !in.cipher.empty()) {
      Cipher c;
      if (parse_cipher(in.cipher.view(), &c) && cipher_is_aead(c)) [[unlikely]] return fail(why, "static key mode cannot use an AEAD cipher: OpenVPN refuses it too");
    }
  } else if (in.cipher.view() == "none") [[unlikely]] {
    return fail(why, "cipher none is only spoken in static key mode (secret)");
  }
  if (!in.fragment.empty()) {
    const char* proto = in.first_proto ? in.first_proto : in.proto ? in.proto : "udp";
    if (StringView(proto) != "udp") [[unlikely]] return fail(why, "fragment can only be used with UDP (--fragment can only be used with --proto udp)");
  }
  {
    const char* reason = "";
    if (!compress_options_valid(in.comp, &reason)) [[unlikely]] return fail(why, reason);
  }
  if (in.cert.empty() != in.key.empty()) [[unlikely]] return fail(why, in.cert.empty() ? "the configuration has a private key but no certificate" : "the configuration has a certificate but no <key>");
  if (in.wrap && in.wrap_key.empty()) [[unlikely]] return fail(why, "the configuration uses tls-auth / tls-crypt but has no inline key for it");
  if (in.wrap) {
    Key2 check;
    ByteBuffer wkc(a);
    const bool v2 = StringView(in.wrap) == "tls-crypt-v2";
    if (!(v2 ? parse_tls_crypt_v2_client_key(in.wrap_key.view(), &check, &wkc) : parse_static_key(in.wrap_key.view(), &check)))
      return fail(why, v2 ? "the tls-crypt-v2 client key is malformed" : "the tls-auth / tls-crypt key is not an OpenVPN static key");
  }

  // the profile
  profile->protocol = VpnProtocol::OpenVpn;
  if (!profile->server.assign(in.first_host.view())) [[unlikely]] return fail(why, "out of memory");
  const uint64_t port = in.first_port ? in.first_port : in.default_port ? in.default_port : 1194;
  profile->port = static_cast<uint16_t>(port);
  VpnSettings& s = profile->settings;
  const char* proto = in.first_proto ? in.first_proto : in.proto ? in.proto : "udp";
  bool ok = s.set(keys::kProto, proto) && s.set(keys::kRemotes, in.remotes.view());
  // the other remotes take the configuration's port and proto when theirs are not given: spell them out
  if (ok && !in.remotes.empty() && (in.default_port || in.proto)) {
    String spelled(a);
    uint64_t c = 0;
    StringView r;
    while (ok && VpnSettings::next_line(in.remotes.view(), &c, &r)) {
      StringView words[3];
      char scratch[512];
      const int n = split_words(r, words, 3, ArrayView<char>(scratch));
      ok = n >= 1 && (spelled.empty() || spelled.push_back('\n')) && spelled.append(words[0]) && spelled.push_back(' ');
      ok = ok && (n >= 2 ? spelled.append(words[1]) : spelled.append_uint(in.default_port ? in.default_port : 1194)) && spelled.push_back(' ');
      ok = ok && spelled.append(n >= 3 ? words[2] : StringView(in.proto ? in.proto : "udp"));
    }
    ok = ok && s.set(keys::kRemotes, spelled.view());
  }
  ok = ok && s.set(network::vpn::keys::kCaCertificate, in.ca.view()) && s.set(network::vpn::keys::kClientCertificate, in.cert.view());
  ok = ok && s.set(keys::kTlsWrap, in.wrap ? in.wrap : "");
  // (secret's direction argument and key-direction set the same thing: the one on the secret line is used when it is given)
  const char* direction = in.secret && in.secret_direction ? in.secret_direction : in.key_direction;
  ok = ok && s.set(keys::kKeyDirection, direction ? direction : "");
  ok = ok && s.set(keys::kMode, in.secret ? "static" : "") && s.set(keys::kDev, in.tap ? "tap" : "") && s.set(keys::kLladdr, in.lladdr.view());
  ok = ok && s.set(keys::kFragment, in.fragment.view()) && s.set(keys::kMssfix, in.mssfix.view());
  ok = ok && s.set(keys::kIfconfig, in.ifconfig.view()) && s.set(keys::kIfconfigIpv6, in.ifconfig6.view()) && s.set(keys::kTopology, in.topology.view()) &&
       s.set(keys::kRouteGateway, in.route_gateway.view());
  ok = ok && s.set(keys::kReplayWindow, in.replay_window.view()) && (!in.no_replay || s.set_bool(keys::kNoReplay, true));
  ok = ok && s.set(keys::kAllowCompression, allow_compression_setting(in.comp));
  ok = ok && s.set(keys::kCipher, in.cipher.view()) && s.set(keys::kDataCiphers, in.data_ciphers.view()) && s.set(keys::kAuth, in.auth.view());
  ok = ok && s.set(keys::kRemoteCertTls, in.remote_cert_tls ? in.remote_cert_tls : "") && s.set(keys::kVerifyX509Name, in.verify_name.view()) &&
       s.set(keys::kVerifyX509Type, in.verify_type.view());
  ok = ok && s.set(keys::kTlsVersionMin, in.tls_min ? in.tls_min : "") && s.set(keys::kTlsVersionMax, in.tls_max ? in.tls_max : "");
  ok = ok && s.set_bool(keys::kAuthUserPass, in.auth_user_pass) && s.set(network::vpn::keys::kUser, in.user.view());
  ok = ok && s.set(keys::kStaticChallenge, in.static_challenge.view()) && (in.static_challenge.empty() || s.set_bool(keys::kStaticChallengeEcho, in.static_echo));
  ok = ok && s.set(keys::kPullFilter, in.pull_filter.view()) && s.set(keys::kCompress, compress_setting(in.comp));
  ok = ok && s.set(network::vpn::keys::kRoutes, in.routes.view()) && s.set(network::vpn::keys::kDns, in.dns.view()) &&
       s.set(network::vpn::keys::kDnsDomains, in.domains.view());
  ok = ok && s.set(network::vpn::keys::kExcludedRoutes, in.excluded.view()) && s.set_bool(network::vpn::keys::kFullTunnel, in.redirect);
  if (in.route_nopull) ok = ok && s.set_bool(network::vpn::keys::kIgnoreServerRoutes, true) && s.set_bool(network::vpn::keys::kIgnoreServerDns, true);
  if (in.mtu) ok = ok && (in.mtu >= 576 && in.mtu <= 9000 ? s.set_uint(network::vpn::keys::kMtu, in.mtu) : true);
  const struct {
    const char* key;
    uint64_t value;
  } numbers[] = {{keys::kRenegSeconds, in.reneg_sec}, {keys::kRenegBytes, in.reneg_bytes}, {keys::kRenegPackets, in.reneg_pkts},
                 {keys::kHandWindow, in.hand_window}, {keys::kTransitionWindow, in.tran_window}, {keys::kPing, in.ping},
                 {keys::kPingRestart, in.ping_restart}, {keys::kExplicitExitNotify, in.exit_notify}};
  for (const auto& number_setting : numbers)
    if (number_setting.value != ~0ull) ok = ok && s.set_uint(number_setting.key, number_setting.value);
  if (in.socks_or_http) {
    ok = ok && s.set(StringView(in.socks_or_http) == "http" ? keys::kHttpProxy : keys::kSocksProxy, in.proxy.view()) && s.set(keys::kHttpProxyUser, in.proxy_user.view());
  }
  if (!ok) [[unlikely]] return fail(why, "a setting could not be stored (too long, or out of memory)");
  // the secrets
  if (secret) {
    if (!in.key.empty()) secret(context, secrets::kPrivateKey, in.key.view());
    if (!in.wrap_key.empty()) secret(context, secrets::kTlsAuthKey, in.wrap_key.view());
    if (in.secret) secret(context, secrets::kTlsAuthKey, in.static_key.view());   // (static key mode keeps its key where the tls-auth key would be)
    if (!in.password.empty()) secret(context, secrets::kPassword, in.password.view());
    if (!in.proxy_password.empty()) secret(context, secrets::kProxyPassword, in.proxy_password.view());
  }
  return true;
}

}  // namespace network::vpn::openvpn
