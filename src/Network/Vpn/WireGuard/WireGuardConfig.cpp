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

// WireGuard keys as text, new key pairs, and the wg-quick configuration importer.
#include "Crypto/Aead.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/Vpn/WireGuard/WireGuard.hpp"
#include "Network/Vpn/WireGuard/WireGuardNoise.hpp"

namespace network::vpn {

namespace {

constexpr char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr uint32_t kKeyTextBytes = 44;

// A base64 digit's value, or 64 for anything else.
uint32_t digit_value(char c) {
  const uint32_t u = static_cast<uint8_t>(c);
  if (u - 'A' < 26) return u - 'A';
  if (u - 'a' < 26) return u - 'a' + 26;
  if (u - '0' < 10) return u - '0' + 52;
  return c == '+' ? 62 : c == '/' ? 63 : 64;
}

void wipe_string(String* s) {
  for (uint64_t i = 0; i < s->size(); ++i) s->set(i, '\0');
  s->clear();
}

}  // namespace

bool wireguard_key_from_base64(StringView text, uint8_t (&key)[32]) {
  text = text.trimmed();
  if (text.size() != kKeyTextBytes || text[kKeyTextBytes - 1] != '=') [[unlikely]] return false;
  uint8_t out[32];
  uint32_t bits = 0, count = 0, at = 0;
  bool good = true;
  for (uint32_t i = 0; i < kKeyTextBytes - 1; ++i) {
    const uint32_t v = digit_value(text[i]);
    good &= v < 64;
    bits = (bits << 6) | (v & 63);
    count += 6;
    if (count >= 8) {
      count -= 8;
      out[at++] = static_cast<uint8_t>(bits >> count);
      bits &= (1u << count) - 1;
    }
  }
  good &= bits == 0;   // (the last digit's two spare bits: zero in a canonical key)
  if (good) ByteView(key).copy_from(ConstByteView(out));
  wireguard::wipe(ByteView(out));
  return good;
}

bool wireguard_key_to_base64(const uint8_t (&key)[32], String* out) {
  char text[kKeyTextBytes];
  uint32_t at = 0;
  for (uint32_t i = 0; i < 30; i += 3) {
    const uint32_t v = (uint32_t{key[i]} << 16) | (uint32_t{key[i + 1]} << 8) | key[i + 2];
    text[at++] = kBase64[(v >> 18) & 63];
    text[at++] = kBase64[(v >> 12) & 63];
    text[at++] = kBase64[(v >> 6) & 63];
    text[at++] = kBase64[v & 63];
  }
  const uint32_t v = (uint32_t{key[30]} << 16) | (uint32_t{key[31]} << 8);
  text[at++] = kBase64[(v >> 18) & 63];
  text[at++] = kBase64[(v >> 12) & 63];
  text[at++] = kBase64[(v >> 6) & 63];
  text[at++] = '=';
  const bool good = out->append(StringView(text, kKeyTextBytes));
  for (char& c : text) *static_cast<volatile char*>(&c) = 0;   // (a private key's text)
  return good;
}

bool wireguard_parse_address(StringView text, IpAddress* address, uint8_t* prefix_length) {
  StringView host = text.trimmed(), bits;
  const bool has_length = host.split_once('/', &host, &bits);
  host = host.trimmed();
  Ipv4Address v4;
  Ipv6Address v6;
  if (parse_ipv4(host, &v4)) *address = IpAddress(v4);
  else if (parse_ipv6(host, &v6)) *address = IpAddress(v6);
  else return false;
  const uint64_t limit = address->v6 ? 128 : 32;
  uint64_t value = limit;
  bits = bits.trimmed();
  if (has_length && (bits.empty() || bits.size() > 3 || !bits.parse_uint(&value) || value > limit)) return false;
  *prefix_length = static_cast<uint8_t>(value);
  return true;
}

bool wireguard_generate_key_pair(crypto::IRandom& random, String* private_base64, String* public_base64) {
  private_base64->clear();
  public_base64->clear();
  uint8_t key[32], pub[32];
  if (!random.fill(ByteView(key))) [[unlikely]] return false;
  // Clamped as RFC 7748 decodes a scalar, and as wg genkey writes it.
  key[0] &= 248;
  key[31] = static_cast<uint8_t>((key[31] & 127) | 64);
  crypto::x25519_public_key(key, pub);
  const bool good = wireguard_key_to_base64(key, private_base64) && wireguard_key_to_base64(pub, public_base64);
  wireguard::wipe(ByteView(key));
  if (!good) [[unlikely]] {
    wipe_string(private_base64);
    public_base64->clear();
  }
  return good;
}

bool wireguard_public_key(StringView private_base64, String* public_base64) {
  uint8_t key[32], pub[32];
  if (!wireguard_key_from_base64(private_base64, key)) [[unlikely]] return false;
  crypto::x25519_public_key(key, pub);
  wireguard::wipe(ByteView(key));
  public_base64->clear();
  return wireguard_key_to_base64(pub, public_base64);
}

bool wireguard_generate_preshared_key(crypto::IRandom& random, String* base64) {
  base64->clear();
  uint8_t key[32];
  if (!random.fill(ByteView(key))) [[unlikely]] return false;
  const bool good = wireguard_key_to_base64(key, base64);
  wireguard::wipe(ByteView(key));
  return good;
}

// ---------------------------------------------------------------------------------------------------------------- the importer

namespace {

struct Import {
  explicit Import(allocators::IAllocator& a)
      : private_key(a), public_key(a), preshared_key(a), addresses(a), dns(a), domains(a), routes(a), host(a), notes(a) {}
  ~Import() {
    wipe_string(&private_key);
    wipe_string(&preshared_key);
  }
  String private_key, public_key, preshared_key, addresses, dns, domains, routes, host, notes;
  bool have_private = false, have_public = false, have_endpoint = false, any_allowed = false, all_v4 = false, all_v6 = false;
  uint32_t peers = 0;
  uint16_t port = 0;
  uint64_t mtu = 0, listen_port = 0, keepalive = 0;
  bool have_mtu = false, have_listen_port = false, have_keepalive = false;
};

bool add_line(String* list, StringView item) { return (list->empty() || list->push_back('\n')) && list->append(item); }

bool note(Import* in, StringView a, StringView b = StringView()) { return add_line(&in->notes, a) && in->notes.append(b); }

// A number in 0..limit; false for anything else.
bool parse_number(StringView text, uint64_t limit, uint64_t* out) {
  text = text.trimmed();
  return !text.empty() && text.size() <= 10 && text.parse_uint(out) && *out <= limit;
}

// Calls `each(item)` for each comma-separated item of `value` (blank items skipped); false as soon as one call is.
template <class F>
bool each_item(StringView value, F&& each) {
  StringView rest = value;
  while (!rest.empty()) {
    StringView item = rest, after;
    if (rest.split_once(',', &item, &after)) rest = after;
    else rest = StringView();
    item = item.trimmed();
    if (!item.empty() && !each(item)) return false;
  }
  return true;
}

bool valid_domain(StringView name) {
  if (name.empty() || name.size() > 253) return false;
  for (char c : name) {
    const bool ok = static_cast<uint32_t>(c - 'a') < 26 || static_cast<uint32_t>(c - 'A') < 26 || static_cast<uint32_t>(c - '0') < 10 || c == '.' || c == '-' || c == '_';
    if (!ok) return false;
  }
  return true;
}

// Endpoint = host:port, [IPv6]:port.
bool parse_endpoint(StringView text, Import* in) {
  StringView host, port;
  if (text.starts_with('[')) {
    const uint64_t close = text.find(']');
    if (close == StringView::npos || close + 1 >= text.size() || text[close + 1] != ':') return false;
    host = text.substr(1, close - 1);
    port = text.substr(close + 2);
    Ipv6Address v6;
    if (!parse_ipv6(host, &v6)) return false;
  } else {
    const uint64_t colon = text.rfind(':');
    if (colon == StringView::npos) return false;
    host = text.first(colon);
    port = text.substr(colon + 1);
    if (host.contains(':')) return false;   // (an IPv6 address needs its brackets)
    Ipv4Address v4;
    if (!parse_ipv4(host, &v4) && !valid_domain(host)) return false;
  }
  uint64_t value = 0;
  if (host.empty() || !parse_number(port, 65535, &value) || value == 0) return false;
  in->port = static_cast<uint16_t>(value);
  in->have_endpoint = true;
  return in->host.assign(host);
}

enum class Section : uint8_t { None, Interface, Peer };

// One "key = value" line; false (with `why`) to refuse the file.
bool take(Import* in, Section section, StringView key, StringView value, const char** why) {
  const auto is = [&](const char* name) { return key.equals_ignore_case(StringView(name)); };
  if (section == Section::None) [[unlikely]] {
    *why = "The configuration has a setting before its [Interface] section.";
    return false;
  }
  if (section == Section::Interface) {
    if (is("PrivateKey")) {
      uint8_t key_bytes[32];
      const bool good = wireguard_key_from_base64(value, key_bytes);
      wireguard::wipe(ByteView(key_bytes));
      if (!good) [[unlikely]] {
        *why = "The PrivateKey is not a WireGuard key (44 characters of base64).";
        return false;
      }
      in->have_private = true;
      return in->private_key.assign(value.trimmed());
    }
    if (is("Address")) {
      return each_item(value, [&](StringView item) {
        IpAddress a;
        uint8_t length = 0;
        if (!wireguard_parse_address(item, &a, &length) || a.is_unspecified()) [[unlikely]] {
          *why = "An Address is not an address with its prefix, such as 10.66.0.2/32.";
          return false;
        }
        return add_line(&in->addresses, item);
      });
    }
    if (is("DNS")) {
      return each_item(value, [&](StringView item) {
        Ipv4Address v4;
        Ipv6Address v6;
        if (parse_ipv4(item, &v4) || parse_ipv6(item, &v6)) return add_line(&in->dns, item);
        if (!valid_domain(item)) [[unlikely]] {
          *why = "A DNS entry is neither an address nor a search domain.";
          return false;
        }
        return add_line(&in->domains, item);
      });
    }
    if (is("MTU")) {
      if (!parse_number(value, 9000, &in->mtu) || in->mtu < 576) [[unlikely]] {
        *why = "The MTU must be a number from 576 to 9000.";
        return false;
      }
      in->have_mtu = true;
      return true;
    }
    if (is("ListenPort")) {
      if (!parse_number(value, 65535, &in->listen_port)) [[unlikely]] {
        *why = "The ListenPort must be a number from 0 to 65535.";
        return false;
      }
      in->have_listen_port = true;
      return true;
    }
    if (is("PreUp") || is("PostUp") || is("PreDown") || is("PostDown"))
      return note(in, key, " ignored: wg-quick runs it as a shell command, and a VPN connection here never runs commands from its configuration.");
    if (is("Table")) return note(in, "Table ignored: the VPN connection sets up its own routes.");
    if (is("FwMark")) return note(in, "FwMark ignored: this system does not mark packets.");
    if (is("SaveConfig")) return note(in, "SaveConfig ignored: the configuration is kept in the connection and not written back.");
    return note(in, key, " (in [Interface]) is not a WireGuard setting this system knows; ignored.");
  }
  // [Peer]
  if (is("PublicKey")) {
    uint8_t key_bytes[32];
    if (!wireguard_key_from_base64(value, key_bytes)) [[unlikely]] {
      *why = "The peer's PublicKey is not a WireGuard key (44 characters of base64).";
      return false;
    }
    in->have_public = true;
    return in->public_key.assign(value.trimmed());
  }
  if (is("PresharedKey")) {
    uint8_t key_bytes[32];
    const bool good = wireguard_key_from_base64(value, key_bytes);
    wireguard::wipe(ByteView(key_bytes));
    if (!good) [[unlikely]] {
      *why = "The PresharedKey is not a WireGuard key (44 characters of base64).";
      return false;
    }
    return in->preshared_key.assign(value.trimmed());
  }
  if (is("AllowedIPs")) {
    return each_item(value, [&](StringView item) {
      IpPrefix p;
      if (!parse_prefix(item, &p)) [[unlikely]] {
        *why = "An AllowedIPs entry is not an address range such as 10.66.0.0/16.";
        return false;
      }
      in->any_allowed = true;
      if (p.length == 0) (p.address.v6 ? in->all_v6 : in->all_v4) = true;
      return add_line(&in->routes, item);
    });
  }
  if (is("Endpoint")) {
    if (!parse_endpoint(value.trimmed(), in)) [[unlikely]] {
      *why = "The Endpoint is not host:port (an IPv6 address in brackets: [2001:db8::1]:51820).";
      return false;
    }
    return true;
  }
  if (is("PersistentKeepalive")) {
    if (value.trimmed().equals_ignore_case("off")) {
      in->keepalive = 0;
    } else if (!parse_number(value, 65535, &in->keepalive)) [[unlikely]] {
      *why = "PersistentKeepalive must be a number of seconds from 0 to 65535, or off.";
      return false;
    }
    in->have_keepalive = true;
    return true;
  }
  return note(in, key, " (in [Peer]) is not a WireGuard setting this system knows; ignored.");
}

}  // namespace

bool import_wireguard_config(StringView text, VpnProfile* profile, WireGuardSecretSink secret, void* context, String* why, String* notes) {
  allocators::IAllocator& allocator = profile->server.allocator();
  Import in(allocator);
  const char* reason = nullptr;
  Section section = Section::None;
  bool saw_interface = false;
  uint64_t at = 0;
  while (at < text.size() && !reason) {
    uint64_t end = text.find('\n', at);
    if (end == StringView::npos) end = text.size();
    StringView line = text.substr(at, end - at);
    at = end + 1;
    const uint64_t hash = line.find('#');
    if (hash != StringView::npos) line = line.first(hash);
    line = line.trimmed();
    if (line.empty()) continue;
    if (line.starts_with('[')) {
      if (line.equals_ignore_case("[Interface]")) {
        if (saw_interface) reason = "The configuration has more than one [Interface] section.";
        section = Section::Interface;
        saw_interface = true;
      } else if (line.equals_ignore_case("[Peer]")) {
        section = Section::Peer;
        ++in.peers;
      } else {
        reason = "The configuration has a section other than [Interface] and [Peer].";
      }
      continue;
    }
    StringView key, value;
    if (!line.split_once('=', &key, &value) || key.trimmed().empty()) {
      reason = "A line of the configuration is not \"Key = Value\".";
      break;
    }
    if (!take(&in, section, key.trimmed(), value.trimmed(), &reason) && !reason) reason = "Out of memory.";
  }
  if (!reason) {
    if (in.peers > 1)
      reason = "This configuration has more than one [Peer]. A WireGuard VPN connection here is a client of one server, so only configurations "
               "with a single [Peer] can be imported.";
    else if (!saw_interface) reason = "The configuration has no [Interface] section.";
    else if (in.peers == 0) reason = "The configuration has no [Peer]: there is no server to connect to.";
    else if (!in.have_private) reason = "The [Interface] has no PrivateKey.";
    else if (in.addresses.empty()) reason = "The [Interface] has no Address: the tunnel would have no address of its own.";
    else if (!in.have_public) reason = "The [Peer] has no PublicKey.";
    else if (!in.have_endpoint) reason = "The [Peer] has no Endpoint: there is no server address to connect to.";
    else if (!in.any_allowed) reason = "The [Peer] has no AllowedIPs: nothing would go through the tunnel.";
  }
  if (reason) {
    if (why) (void)why->assign(StringView(reason));
    return false;
  }
  // Write the profile.
  VpnSettings& s = profile->settings;
  const bool full = in.all_v4 && in.all_v6;
  bool good = profile->server.assign(in.host.view());
  profile->protocol = VpnProtocol::WireGuard;
  profile->port = in.port;
  good = good && s.set(wireguard_keys::kPublicKey, in.public_key.view()) && s.set(wireguard_keys::kAddress, in.addresses.view()) &&
         s.set(wireguard_keys::kPresharedKey, in.preshared_key.empty() ? "" : "1") && s.set(keys::kDns, in.dns.view()) &&
         s.set(keys::kDnsDomains, in.domains.view()) && s.set_bool(keys::kFullTunnel, full) && s.set(keys::kRoutes, full ? StringView() : in.routes.view());
  if (good) {
    s.remove(keys::kMtu);
    s.remove(wireguard_keys::kListenPort);
    s.remove(wireguard_keys::kPersistentKeepalive);
    good = (!in.have_mtu || s.set_uint(keys::kMtu, in.mtu)) && (!in.have_listen_port || in.listen_port == 0 || s.set_uint(wireguard_keys::kListenPort, in.listen_port)) &&
           (!in.have_keepalive || in.keepalive == 0 || s.set_uint(wireguard_keys::kPersistentKeepalive, in.keepalive));
  }
  if (!good) [[unlikely]] {
    if (why) (void)why->assign("Out of memory, or a value is too long for a connection's settings.");
    return false;
  }
  if (in.all_v4 != in.all_v6) {
    (void)note(&in, in.all_v4 ? "AllowedIPs covers all of IPv4 but not IPv6: only IPv4 traffic goes through the tunnel."
                              : "AllowedIPs covers all of IPv6 but not IPv4: only IPv6 traffic goes through the tunnel.");
  }
  if (secret) {
    secret(context, secrets::kPrivateKey, in.private_key.view());
    if (!in.preshared_key.empty()) secret(context, secrets::kPresharedKey, in.preshared_key.view());
  }
  if (notes) (void)notes->assign(in.notes.view());
  if (why) why->clear();
  return true;
}

}  // namespace network::vpn
