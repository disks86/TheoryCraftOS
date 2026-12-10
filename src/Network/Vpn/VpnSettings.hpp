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

// A VPN connection as the user configured it (a profile), and the settings it carries. Every protocol has settings of its own, so a
// profile keeps them as named text values (VpnSettings) rather than a column each: the protocols read the names they know (each
// protocol's header lists its own), the common ones are below. Lists (DNS servers, routes) are one item per line. Secrets (passwords,
// private keys, pre-shared keys) are never settings: they live in the vault (VpnProfiles) and reach a tunnel through ISecretSource.
#pragma once
#include "Network/Vpn/VpnTypes.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"

namespace network::vpn {

// The settings every protocol shares.
namespace keys {
constexpr const char* kUser = "user";                    // who to sign in as (protocols with passwords)
constexpr const char* kAuth = "auth";                    // how to sign in, when the protocol has several (see each protocol)
constexpr const char* kCaCertificate = "ca";             // PEM: the certificates the server's must chain to ("" : the system's roots)
constexpr const char* kClientCertificate = "cert";       // PEM: this computer's certificate (its key is the private_key secret)
constexpr const char* kRemoteId = "remote_id";           // the name the server's certificate must carry, if not the server's host name
constexpr const char* kDns = "dns";                      // DNS servers to use over the tunnel, one per line ("" : the ones the server gives)
constexpr const char* kDnsDomains = "dns_domains";       // names under these domains (one per line) are resolved through the tunnel
constexpr const char* kFullTunnel = "full_tunnel";       // "1" (default): all traffic goes through the VPN; "0": only `routes` and the server's routes
constexpr const char* kRoutes = "routes";                // address ranges (one per line, "10.0.0.0/8") carried by the VPN when not a full tunnel
constexpr const char* kExcludedRoutes = "excluded_routes";   // ranges that never go through the VPN
constexpr const char* kAllowLan = "allow_lan";           // "1" (default): the local network stays reachable while a full tunnel is up
constexpr const char* kKillSwitch = "kill_switch";       // "1": while the VPN is down after it was up, nothing goes out except to reconnect
constexpr const char* kReconnect = "reconnect";          // "1" (default): connect again when the connection drops
constexpr const char* kAutoConnect = "auto_connect";     // "1": connect when the computer starts
constexpr const char* kMtu = "mtu";                      // the largest inner packet (0 or absent: the protocol's own default)
constexpr const char* kIgnoreServerDns = "ignore_server_dns";     // "1": do not use the DNS servers the server gives
constexpr const char* kIgnoreServerRoutes = "ignore_server_routes";   // "1": do not add the routes the server pushes
// IKEv2, SSTP, PPTP and L2TP: "1" (default, as Windows does): once connected, ask the server for split routes (DHCP options 249, 121, 33),
// DNS servers and the DNS suffix with a DHCPINFORM through the tunnel (Windows RRAS answers it: DhcpInform.hpp); "0": do not ask.
constexpr const char* kDhcpInform = "dhcp_inform";
// The configuration file the connection was imported from (its full path): Import Again reads it, and the files it names, once more.
constexpr const char* kImportedFrom = "imported_from";
}  // namespace keys

// The secrets a profile may have in the vault. A protocol asks for them by these names.
namespace secrets {
constexpr const char* kPassword = "password";            // the user's password
constexpr const char* kPrivateKey = "private_key";       // WireGuard's key (base64), or this computer's private key (PEM)
constexpr const char* kPresharedKey = "psk";             // IPsec's pre-shared key, WireGuard's preshared key (base64)
constexpr const char* kKeyPassword = "key_password";     // what an encrypted PEM private key is opened with
constexpr const char* kTlsAuthKey = "tls_auth";          // OpenVPN's tls-auth / tls-crypt / tls-crypt-v2 key (the static key file's text)
constexpr const char* kProxyPassword = "proxy_password";
constexpr const char* kPkcs12 = "pkcs12";                 // a PKCS #12 bundle (base64): this computer's certificate, its key, CA certificates
}  // namespace secrets

class VpnSettings {
 public:
  static constexpr uint32_t kMaxSettings = 256, kMaxKeyBytes = 64, kMaxValueBytes = 64 * 1024;

  explicit VpnSettings(allocators::IAllocator& allocator) : allocator_(&allocator), entries_(allocator) {}
  VpnSettings(const VpnSettings&) = delete;
  VpnSettings& operator=(const VpnSettings&) = delete;

  // Becomes a copy of `other`. False if memory ran out (the settings are then empty).
  [[nodiscard]] bool assign(const VpnSettings& other);
  void clear() { entries_.clear(); }
  uint32_t count() const { return static_cast<uint32_t>(entries_.count()); }
  StringView key(uint32_t index) const { return index < entries_.count() ? entries_[index].key.view() : StringView(); }
  StringView value(uint32_t index) const { return index < entries_.count() ? entries_[index].value.view() : StringView(); }

  // The value of `key`, "" if it is not set.
  StringView get(StringView key) const;
  bool has(StringView key) const;
  // Sets a value; an empty value removes the setting. False for a key valid_key() refuses, a value that is too long or has a NUL, too
  // many settings, or out of memory (nothing changes then).
  [[nodiscard]] bool set(StringView key, StringView value);
  void remove(StringView key);
  // "1"/"true"/"yes"/"on" and "0"/"false"/"no"/"off" (any case); `fallback` for anything else or nothing.
  bool get_bool(StringView key, bool fallback) const;
  [[nodiscard]] bool set_bool(StringView key, bool value) { return set(key, value ? "1" : "0"); }
  // A decimal number up to `limit`; `fallback` if absent, not a number, or larger.
  uint64_t get_uint(StringView key, uint64_t fallback, uint64_t limit = ~0ull) const;
  [[nodiscard]] bool set_uint(StringView key, uint64_t value);

  // One line of a list value: `*line` is set to the next non-blank line (trimmed) after `*cursor`, which moves on. False at the end.
  static bool next_line(StringView list, uint64_t* cursor, StringView* line);

  // The settings as text, one "key=value" per line; a value's backslashes and line breaks are written as \\ and \n.
  [[nodiscard]] bool serialize(String* out) const;
  // Replaces the settings with those of serialize()'s text. False (and the settings are left empty) for a line without '=', a bad key,
  // a broken escape, a key twice, or too much.
  [[nodiscard]] bool parse(StringView text);

  // Letters, digits, '_', '-' and '.'; 1 to kMaxKeyBytes of them.
  static bool valid_key(StringView key);

 private:
  struct Entry {
    explicit Entry(allocators::IAllocator& allocator) : key(allocator), value(allocator) {}
    String key, value;
  };
  int64_t find(StringView key) const;
  allocators::IAllocator* allocator_;
  List<Entry> entries_;
};

// A VPN connection the user set up. Not copyable (assign() copies): keep them behind a UniquePointer in containers.
struct VpnProfile {
  explicit VpnProfile(allocators::IAllocator& allocator) : name(allocator), server(allocator), settings(allocator) {}
  VpnProfile(const VpnProfile&) = delete;
  VpnProfile& operator=(const VpnProfile&) = delete;
  static constexpr uint32_t kMaxNameBytes = 80, kMaxServerBytes = 255;
  uint32_t id = 0;                    // the store's number for it (0: not stored)
  VpnProtocol protocol = VpnProtocol::WireGuard;
  String name;                        // what the user calls it
  String server;                      // host name or address of the server (AnyConnect: may hold a path, "vpn.example.com/group")
  uint16_t port = 0;                  // 0: the protocol's usual port
  VpnSettings settings;
  uint16_t effective_port() const { return port ? port : protocol_default_port(protocol); }
  [[nodiscard]] bool assign(const VpnProfile& other);
  // The server's host part (without an AnyConnect path or a "[...]" around an IPv6 address).
  StringView host() const;
};

// What a profile may be: a name without control characters, a server name that is a host name or an address (with an optional path for
// AnyConnect), and settings whose list values parse (DNS servers, routes, MTU 576 to 9000). `why` (if not null) gets the reason.
bool valid_profile(const VpnProfile& profile, const char** why);

}  // namespace network::vpn
