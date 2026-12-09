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
// The fields of the VPN connection properties (VpnProfileDialog): which settings each page shows, and for which types of connection.
#include "Desktop/VpnProfileDialog.hpp"
#include "Network/Vpn/OpenConnect/OpenConnect.hpp"
#include "Network/Vpn/WireGuard/WireGuard.hpp"

namespace desktop {

namespace {

using network::vpn::VpnProtocol;
namespace keys = network::vpn::keys;
namespace secrets = network::vpn::secrets;

constexpr uint8_t bit(VpnProtocol protocol) { return vpn_protocol_bit(protocol); }
constexpr uint8_t kWireGuard = bit(VpnProtocol::WireGuard), kOpenVpn = bit(VpnProtocol::OpenVpn), kIkev2 = bit(VpnProtocol::Ikev2),
                  kL2tp = bit(VpnProtocol::L2tpIpsec), kSstp = bit(VpnProtocol::Sstp), kPptp = bit(VpnProtocol::Pptp), kOpenConnect = bit(VpnProtocol::OpenConnect);
// Who signs in with a user name and a password; who checks the server's certificate; who can show one of this computer's own.
constexpr uint8_t kPasswords = kOpenVpn | kIkev2 | kL2tp | kSstp | kPptp | kOpenConnect;
constexpr uint8_t kServerCertificates = kOpenVpn | kIkev2 | kL2tp | kSstp | kOpenConnect;
constexpr uint8_t kClientCertificates = kOpenVpn | kIkev2 | kL2tp | kOpenConnect;

constexpr VpnField kGeneral[] = {
    {"$name", "Connection name:", VpnFieldKind::Text, kAllVpnProtocols, "", "", network::vpn::VpnProfile::kMaxNameBytes},
    {"$protocol", "Type:", VpnFieldKind::Choice, kAllVpnProtocols},
    {"$server", "Server:", VpnFieldKind::Text, kAllVpnProtocols, "", "", network::vpn::VpnProfile::kMaxServerBytes},
    {"$port", "Port:", VpnFieldKind::Number, kAllVpnProtocols, "", "", 5},
    {keys::kAutoConnect, "Connect when the computer starts", VpnFieldKind::Check, kAllVpnProtocols, "0"},
    {keys::kReconnect, "Connect again when the connection drops", VpnFieldKind::Check, kAllVpnProtocols, "1"},
};

constexpr VpnField kSignIn[] = {
    {keys::kUser, "User name:", VpnFieldKind::Text, kPasswords},
    {secrets::kPassword, "Password:", VpnFieldKind::Secret, kPasswords, "", "", 1024},
    {secrets::kPresharedKey, "Pre-shared key:", VpnFieldKind::Secret, kIkev2 | kL2tp, "", "", 1024},
    {keys::kCaCertificate, "Server's certificate authority:", VpnFieldKind::Pem, kServerCertificates, "", "", 64 * 1024},
    {keys::kRemoteId, "Server's name in its certificate:", VpnFieldKind::Text, kServerCertificates},
    {keys::kClientCertificate, "Your certificate:", VpnFieldKind::Pem, kClientCertificates, "", "", 64 * 1024},
    {secrets::kPrivateKey, "Your certificate's key:", VpnFieldKind::SecretFile, kClientCertificates},
    {secrets::kKeyPassword, "Key password:", VpnFieldKind::Secret, kClientCertificates, "", "", 1024},
};

constexpr VpnField kNetwork[] = {
    {keys::kFullTunnel, "Send through the VPN:", VpnFieldKind::Choice, kAllVpnProtocols, "", "=What the server asks for|1=All traffic|0=Only the networks below"},
    {keys::kRoutes, "Networks through the VPN:", VpnFieldKind::Lines, kAllVpnProtocols, "", "", 16 * 1024},
    {keys::kExcludedRoutes, "Networks never through it:", VpnFieldKind::Lines, kAllVpnProtocols, "", "", 16 * 1024},
    {keys::kAllowLan, "Allow access to the local network", VpnFieldKind::Check, kAllVpnProtocols, "1"},
    {keys::kKillSwitch, "Block all traffic while the VPN reconnects (kill switch)", VpnFieldKind::Check, kAllVpnProtocols, "0"},
    {keys::kIgnoreServerRoutes, "Ignore the networks the server sends", VpnFieldKind::Check, kAllVpnProtocols, "0"},
    {keys::kDns, "DNS servers:", VpnFieldKind::Lines, kAllVpnProtocols, "", "", 4 * 1024},
    {keys::kDnsDomains, "DNS domains:", VpnFieldKind::Lines, kAllVpnProtocols, "", "", 4 * 1024},
    {keys::kIgnoreServerDns, "Ignore the DNS servers the server sends", VpnFieldKind::Check, kAllVpnProtocols, "0"},
    {keys::kMtu, "Largest packet (MTU):", VpnFieldKind::Number, kAllVpnProtocols, "", "", 4},
};

namespace wg = network::vpn::wireguard_keys;
constexpr VpnField kWireGuardFields[] = {
    {secrets::kPrivateKey, "Your private key:", VpnFieldKind::KeyPair, kWireGuard},
    {wg::kAddress, "Your addresses in the VPN:", VpnFieldKind::Lines, kWireGuard, "", "", 1024},
    {wg::kPublicKey, "Server's public key:", VpnFieldKind::Text, kWireGuard, "", "", 64},
    {wg::kPresharedKey, "Use a preshared key", VpnFieldKind::Check, kWireGuard, "0"},
    {secrets::kPresharedKey, "Preshared key:", VpnFieldKind::Secret, kWireGuard, "", "", 64},
    {wg::kPersistentKeepalive, "Keepalive every (seconds, 0 for none):", VpnFieldKind::Number, kWireGuard, "0", "", 5},
    {wg::kListenPort, "Local port (0 for any):", VpnFieldKind::Number, kWireGuard, "0", "", 5},
};

namespace oc = network::vpn::openconnect_keys;
constexpr VpnField kOpenConnectFields[] = {
    {oc::kGroup, "Group:", VpnFieldKind::Text, kOpenConnect, "", "", 128},
    {oc::kUserGroup, "Group's address path:", VpnFieldKind::Text, kOpenConnect, "", "", 255},
    {oc::kOs, "Report the computer as:", VpnFieldKind::Choice, kOpenConnect, "linux", "linux=Linux|win=Windows|mac=macOS|android=Android|ios=iOS"},
    {oc::kUserAgent, "Client name the server sees:", VpnFieldKind::Text, kOpenConnect, "", "", 128},
    {oc::kDisableDtls, "Use only TLS (no DTLS over UDP)", VpnFieldKind::Check, kOpenConnect, "0"},
    {oc::kCompression, "Compress traffic", VpnFieldKind::Check, kOpenConnect, "1"},
    {oc::kServerCert, "Accept the server certificates (pins):", VpnFieldKind::Lines, kOpenConnect, "", "", 4 * 1024},
};

// PROTOCOL_TABLES

}  // namespace

VpnFieldTable vpn_general_fields() { return {kGeneral, sizeof(kGeneral) / sizeof(kGeneral[0])}; }
VpnFieldTable vpn_sign_in_fields() { return {kSignIn, sizeof(kSignIn) / sizeof(kSignIn[0])}; }
VpnFieldTable vpn_network_fields() { return {kNetwork, sizeof(kNetwork) / sizeof(kNetwork[0])}; }

VpnFieldTable vpn_protocol_fields(VpnProtocol protocol) {
  switch (protocol) {
    case VpnProtocol::WireGuard: return {kWireGuardFields, sizeof(kWireGuardFields) / sizeof(kWireGuardFields[0])};
    case VpnProtocol::OpenConnect: return {kOpenConnectFields, sizeof(kOpenConnectFields) / sizeof(kOpenConnectFields[0])};
// PROTOCOL_CASES
    default: break;
  }
  return {nullptr, 0};
}

StringView vpn_secret_title(StringView name) {
  static constexpr struct { const char* name; const char* title; } kTitles[] = {
      {secrets::kPassword, "Password"}, {secrets::kPrivateKey, "Private key"}, {secrets::kPresharedKey, "Pre-shared key"},
      {secrets::kKeyPassword, "Key password"}, {secrets::kTlsAuthKey, "TLS key"}, {secrets::kProxyPassword, "Proxy password"},
  };
  for (const auto& entry : kTitles)
    if (name.equals(entry.name)) return entry.title;
  return name;
}

}  // namespace desktop
