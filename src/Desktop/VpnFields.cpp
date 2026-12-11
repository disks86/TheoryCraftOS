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
#include "Network/Vpn/Ipsec/IpsecSettings.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnSettings.hpp"
#include "Network/Vpn/GlobalProtect/GlobalProtect.hpp"
#include "Network/Vpn/L2tp/L2tp.hpp"
#include "Network/Vpn/Fortinet/Fortinet.hpp"
#include "Network/Vpn/OpenConnect/OpenConnect.hpp"
#include "Network/Vpn/Ppp/PppSettings.hpp"
#include "Network/Vpn/WireGuard/WireGuard.hpp"

namespace desktop {

namespace {

using network::vpn::VpnProtocol;
namespace keys = network::vpn::keys;
namespace secrets = network::vpn::secrets;

constexpr uint16_t bit(VpnProtocol protocol) { return vpn_protocol_bit(protocol); }
constexpr uint16_t kWireGuard = bit(VpnProtocol::WireGuard), kOpenVpn = bit(VpnProtocol::OpenVpn), kIkev2 = bit(VpnProtocol::Ikev2),
                  kL2tp = bit(VpnProtocol::L2tpIpsec), kSstp = bit(VpnProtocol::Sstp), kPptp = bit(VpnProtocol::Pptp), kOpenConnect = bit(VpnProtocol::OpenConnect),
                   kFortinet = bit(VpnProtocol::Fortinet), kGlobalProtect = bit(VpnProtocol::GlobalProtect);
// Who signs in with a user name and a password; who checks the server's certificate; who can show one of this computer's own.
constexpr uint16_t kPasswords = kOpenVpn | kIkev2 | kL2tp | kSstp | kPptp | kOpenConnect | kFortinet | kGlobalProtect;
constexpr uint16_t kServerCertificates = kOpenVpn | kIkev2 | kL2tp | kSstp | kOpenConnect | kGlobalProtect;
// (PPTP, SSTP and L2TP show this computer's certificate for EAP-TLS, and PPTP checks the EAP server's against the authority: Ppp/PppEapTls.)
constexpr uint16_t kClientCertificates = kOpenVpn | kIkev2 | kL2tp | kSstp | kPptp | kOpenConnect | kFortinet | kGlobalProtect;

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
    {keys::kCaCertificate, "Server's certificate authority:", VpnFieldKind::Pem, kServerCertificates | kFortinet | kPptp, "", "", 64 * 1024},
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
    {keys::kDhcpInform, "Ask the server for networks and the DNS suffix over DHCP (as Windows does)", VpnFieldKind::Check, kIkev2 | kL2tp | kSstp | kPptp, "1"},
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
    {oc::kCompression, "Compression:", VpnFieldKind::Choice, kOpenConnect, "stateless",
     "stateless=Fast (LZ4 or LZS)|all=Smallest (deflate too)|none=None"},
    {oc::kSingleSignOn, "Allow sign-in through a web page (single sign-on)", VpnFieldKind::Check, kOpenConnect, "1"},
    // (the host scan report says what this computer really has: its system, its name, and whether the files, registry entries and
    // programs the server asks about are there; no security products are claimed)
    {oc::kHostScan, "Answer the server's host scan with this computer's real state", VpnFieldKind::Check, kOpenConnect, "1"},
    {oc::kHostScanMac, "Include the network adapters' addresses in the host scan", VpnFieldKind::Check, kOpenConnect, "1"},
    {oc::kServerCert, "Accept the server certificates (pins):", VpnFieldKind::Lines, kOpenConnect, "", "", 4 * 1024},
};

namespace ft = network::vpn::fortinet_keys;
constexpr VpnField kFortinetFields[] = {
    {ft::kAuth, "Sign in with:", VpnFieldKind::Choice, kFortinet, "password", "password=User name and password|certificate=Your certificate alone|saml=Single sign-on in a web browser"},
    {ft::kRealm, "Realm:", VpnFieldKind::Text, kFortinet, "", "", 128},
    {ft::kDtls, "Use DTLS over UDP when the server offers it", VpnFieldKind::Check, kFortinet, "1"},
    {network::vpn::ppp::keys::kIpv6, "Use IPv6 over the connection", VpnFieldKind::Check, kFortinet, "1"},
    {ft::kUserAgent, "Client name the server sees:", VpnFieldKind::Text, kFortinet, "", "", 128},
    {ft::kServerCert, "Accept the server certificates (pins):", VpnFieldKind::Lines, kFortinet, "", "", 4 * 1024},
};

namespace gp = network::vpn::globalprotect_keys;
constexpr VpnField kGlobalProtectFields[] = {
    {gp::kConnectTo, "The server is:", VpnFieldKind::Choice, kGlobalProtect, "", "=Found out when connecting|portal=A portal (it lists the gateways)|gateway=A gateway"},
    {gp::kGateway, "Gateway (empty: the portal's choice):", VpnFieldKind::Text, kGlobalProtect, "", "", 255},
    {gp::kOs, "Report the computer as:", VpnFieldKind::Choice, kGlobalProtect, "Linux", "Linux=Linux|Windows=Windows|Mac=macOS"},
    {gp::kComputer, "Computer name the server sees:", VpnFieldKind::Text, kGlobalProtect, "tcos", "", 64},
    {gp::kAppVersion, "Client version the server sees:", VpnFieldKind::Text, kGlobalProtect, "6.3.0-33", "", 32},
    {gp::kUseEsp, "Send traffic over ESP (UDP) when the gateway allows it", VpnFieldKind::Check, kGlobalProtect, "1"},
    {gp::kHipReport, "Send the host information report (HIP) when asked", VpnFieldKind::Check, kGlobalProtect, "1"},
    {gp::kServerCert, "Accept the server certificates (pins):", VpnFieldKind::Lines, kGlobalProtect, "", "", 4 * 1024},
};

// PPTP, SSTP and L2TP sign in and encrypt through PPP. (PPTP always uses 128-bit MPPE: it has no choice of encryption.) At most
// VpnFieldPage::kMaxRows: lcp_echo_failure, peap_crypto_binding, eap_inner, peap_version and peap_v1_label are under Advanced.
namespace pk = network::vpn::ppp::keys;
namespace lk = network::vpn::l2tp::keys;
constexpr uint16_t kPpp = kPptp | kSstp | kL2tp;
constexpr VpnField kPppFields[] = {
    {pk::kAuth, "Sign-in methods (mschapv2, eap, peap, eap-tls, chap, pap):", VpnFieldKind::Text, kPpp, "", "", 64},
    {pk::kEapServerName, "EAP server's name in its certificate:", VpnFieldKind::Text, kPpp, "", "", 255},
    {pk::kMppe, "Encryption (MPPE):", VpnFieldKind::Choice, kSstp | kL2tp, "allow", "allow=Use it if the server offers it|require=Required|refuse=Never"},
    {pk::kMppeBits, "MPPE key lengths (40, 56, 128):", VpnFieldKind::Text, kSstp | kL2tp, "", "", 16},
    {pk::kIpv6, "Use IPv6 over the connection", VpnFieldKind::Check, kPpp, "1"},
    {pk::kHeaderCompression, "Compress PPP headers", VpnFieldKind::Check, kPpp, "1"},
    {pk::kMppc, "Compress traffic (MPPC, with MPPE)", VpnFieldKind::Check, kPpp, "0"},
    {pk::kMru, "Largest packet received (MRU):", VpnFieldKind::Number, kPpp, "1500", "", 4},
    {pk::kEchoInterval, "Check the link every (seconds, 0 for never):", VpnFieldKind::Number, kPpp, "30", "", 4},
    {lk::kHostName, "L2TP host name:", VpnFieldKind::Text, kL2tp, "", "", 64},
    {lk::kTunnelAuth, "Authenticate the L2TP tunnel (needs its secret)", VpnFieldKind::Check, kL2tp, "0"},
    {network::vpn::l2tp::secrets::kTunnelSecret, "L2TP tunnel secret:", VpnFieldKind::Secret, kL2tp, "", "", 256},
    {lk::kHide, "Hide L2TP attributes (needs the secret)", VpnFieldKind::Check, kL2tp, "0"},
    {keys::kAuth, "IPsec sign-in:", VpnFieldKind::Choice, kL2tp, "", "=Automatic|psk=Pre-shared key|certificate=Certificate"},
};

namespace ik = network::vpn::ipsec::keys;
// (at most VpnFieldPage::kMaxRows: the key renewal times, ike_rekey_time and esp_rekey_time, PEAP's peap_cryptobinding, peap_version and
// peap_v1_label, rsa_pss and force_encap are under Advanced)
constexpr VpnField kIkev2Fields[] = {
    {keys::kAuth, "Sign in with:", VpnFieldKind::Choice, kIkev2, "",
     "=Automatic|eap-mschapv2=User name and password (EAP-MSCHAPv2)|eap-peap=User name and password in TLS (PEAP)|eap-ttls=User name and password in TLS (EAP-TTLS)|"
     "eap-gtc=Password or token code (EAP-GTC)|eap-md5=User name and password (EAP-MD5, weak)|eap-tls=Certificate through EAP (EAP-TLS)|psk=Pre-shared key|"
     "certificate=Certificate"},
    {ik::kEapInner, "Method inside PEAP or EAP-TTLS:", VpnFieldKind::Choice, kIkev2, "", "=MS-CHAPv2|gtc=EAP-GTC (PEAP)|tls=Certificate (PEAP with EAP-TLS)|pap=PAP (EAP-TTLS)"},
    {ik::kLocalId, "Your identity:", VpnFieldKind::Text, kIkev2, "", "", 255},
    {ik::kEapIdentity, "EAP identity:", VpnFieldKind::Text, kIkev2, "", "", 255},
    {ik::kEapAnonymousIdentity, "Identity outside the tunnel (PEAP, EAP-TTLS):", VpnFieldKind::Text, kIkev2, "", "", 255},
    {ik::kEapServerName, "EAP server's certificate name:", VpnFieldKind::Text, kIkev2, "", "", 255},
    {ik::kIke, "IKE proposals:", VpnFieldKind::Text, kIkev2, "", "", 512},
    {ik::kEsp, "ESP proposals:", VpnFieldKind::Text, kIkev2, "", "", 512},
    {ik::kRequestIpv6, "Ask for an IPv6 address", VpnFieldKind::Check, kIkev2, "1"},
    {ik::kFragmentation, "Split large IKE messages", VpnFieldKind::Check, kIkev2, "1"},
    {ik::kMobike, "Keep the connection when the network changes (MOBIKE)", VpnFieldKind::Check, kIkev2, "1"},
    {ik::kRedirect, "Follow the server when it sends the connection to another server", VpnFieldKind::Check, kIkev2, "1"},
    {ik::kIpcomp, "Compress traffic (IPComp)", VpnFieldKind::Check, kIkev2, "0"},
    {ik::kDpdDelay, "Check the server every (seconds, 0 for never):", VpnFieldKind::Number, kIkev2, "30", "", 5},
};

namespace ov = network::vpn::openvpn::keys;
// (at most VpnFieldPage::kMaxRows: renegotiation, timers, TLS versions, the static challenge, pull filters, allow-compression, static key
// mode, dev tap, ifconfig, fragment and mssfix are under Advanced)
constexpr VpnField kOpenVpnFields[] = {
    {ov::kProto, "Transport:", VpnFieldKind::Choice, kOpenVpn, "udp", "udp=UDP|tcp=TCP"},
    {ov::kRemotes, "Other servers (host port protocol):", VpnFieldKind::Lines, kOpenVpn, "", "", 4 * 1024},
    {ov::kDataCiphers, "Data ciphers (best first):", VpnFieldKind::Text, kOpenVpn, "", "", 256},
    {ov::kAuth, "Packet authentication:", VpnFieldKind::Choice, kOpenVpn, "SHA1", "SHA1=SHA-1|SHA256=SHA-256|SHA384=SHA-384|SHA512=SHA-512|SHA224=SHA-224|MD5=MD5 (weak)|none=None"},
    {ov::kTlsWrap, "Control channel protection:", VpnFieldKind::Choice, kOpenVpn, "none", "none=None|tls-auth=tls-auth|tls-crypt=tls-crypt|tls-crypt-v2=tls-crypt-v2"},
    {secrets::kTlsAuthKey, "Control channel key:", VpnFieldKind::SecretFile, kOpenVpn},
    {ov::kKeyDirection, "Key direction:", VpnFieldKind::Choice, kOpenVpn, "", "=Both ways|0=0|1=1"},
    {ov::kRemoteCertTls, "Server's certificate:", VpnFieldKind::Choice, kOpenVpn, "", "=Any use|server=Must be issued for a server"},
    {ov::kVerifyX509Name, "Server's certificate name:", VpnFieldKind::Text, kOpenVpn, "", "", 255},
    {ov::kCompress, "Compression framing:", VpnFieldKind::Choice, kOpenVpn, "", "=None|stub=stub|stub-v2=stub-v2|lz4=LZ4|lz4-v2=LZ4 v2|lzo=LZO|lzo-adaptive=LZO adaptive (comp-lzo)|lzo-no=LZO framing only (comp-lzo no)|migrate=migrate"},
    {ov::kHttpProxy, "HTTP proxy (host port):", VpnFieldKind::Text, kOpenVpn, "", "", 255},
    {ov::kSocksProxy, "SOCKS proxy (host port):", VpnFieldKind::Text, kOpenVpn, "", "", 255},
    {ov::kHttpProxyUser, "Proxy user name:", VpnFieldKind::Text, kOpenVpn, "", "", 255},
    {secrets::kProxyPassword, "Proxy password:", VpnFieldKind::Secret, kOpenVpn, "", "", 1024},
};
static_assert(sizeof(kOpenVpnFields) / sizeof(kOpenVpnFields[0]) <= VpnFieldPage::kMaxRows, "the OpenVPN page has too many rows");

#define TCOS_FITS(table) static_assert(sizeof(table) / sizeof(table[0]) <= VpnFieldPage::kMaxRows, #table " has more rows than a page holds")
TCOS_FITS(kWireGuardFields);
TCOS_FITS(kOpenConnectFields);
TCOS_FITS(kFortinetFields);
TCOS_FITS(kGlobalProtectFields);
TCOS_FITS(kPppFields);
TCOS_FITS(kIkev2Fields);
#undef TCOS_FITS

}  // namespace

VpnFieldTable vpn_general_fields() { return {kGeneral, sizeof(kGeneral) / sizeof(kGeneral[0])}; }
VpnFieldTable vpn_sign_in_fields() { return {kSignIn, sizeof(kSignIn) / sizeof(kSignIn[0])}; }
VpnFieldTable vpn_network_fields() { return {kNetwork, sizeof(kNetwork) / sizeof(kNetwork[0])}; }

VpnFieldTable vpn_protocol_fields(VpnProtocol protocol) {
  switch (protocol) {
    case VpnProtocol::WireGuard: return {kWireGuardFields, sizeof(kWireGuardFields) / sizeof(kWireGuardFields[0])};
    case VpnProtocol::OpenConnect: return {kOpenConnectFields, sizeof(kOpenConnectFields) / sizeof(kOpenConnectFields[0])};
    case VpnProtocol::Fortinet: return {kFortinetFields, sizeof(kFortinetFields) / sizeof(kFortinetFields[0])};
    case VpnProtocol::GlobalProtect: return {kGlobalProtectFields, sizeof(kGlobalProtectFields) / sizeof(kGlobalProtectFields[0])};
    case VpnProtocol::Pptp:
    case VpnProtocol::Sstp:
    case VpnProtocol::L2tpIpsec: return {kPppFields, sizeof(kPppFields) / sizeof(kPppFields[0])};
    case VpnProtocol::Ikev2: return {kIkev2Fields, sizeof(kIkev2Fields) / sizeof(kIkev2Fields[0])};
    case VpnProtocol::OpenVpn: return {kOpenVpnFields, sizeof(kOpenVpnFields) / sizeof(kOpenVpnFields[0])};
    default: break;
  }
  return {nullptr, 0};
}

StringView vpn_secret_title(StringView name) {
  static constexpr struct { const char* name; const char* title; } kTitles[] = {
      {secrets::kPassword, "Password"}, {secrets::kPrivateKey, "Private key"}, {secrets::kPresharedKey, "Pre-shared key"},
      {secrets::kKeyPassword, "Key password"}, {secrets::kTlsAuthKey, "TLS key"}, {secrets::kProxyPassword, "Proxy password"},
      {network::vpn::l2tp::secrets::kTunnelSecret, "L2TP tunnel secret"},
  };
  for (const auto& entry : kTitles)
    if (name.equals(entry.name)) return entry.title;
  return name;
}

bool vpn_secret_title_text(StringView name, String* out) {
  out->clear();
  const StringView title = vpn_secret_title(name);
  if (title.data() != name.data()) return out->append(title);   // (a name it knows)
  // "<name>_<n>": the secret of server n
  uint64_t cut = name.size();
  while (cut > 0 && uint32_t(name[cut - 1] - '0') < 10) --cut;
  if (cut < 2 || cut == name.size() || name[cut - 1] != '_') return out->append(name);
  const StringView base = name.substr(0, cut - 1);
  const StringView base_title = vpn_secret_title(base);
  if (base_title.data() == base.data() || !(base == secrets::kTlsAuthKey || base == secrets::kProxyPassword)) return out->append(name);
  return out->append(base_title) && out->append(" for server ") && out->append(name.substr(cut));
}

}  // namespace desktop
