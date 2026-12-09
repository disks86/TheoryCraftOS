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

// The Cisco AnyConnect SSL VPN as OpenConnect speaks it, to ocserv and Cisco ASA servers:
//
//   1. HTTPS to the server (TLS, the profile's `ca`, else the system's roots, else the user confirms the certificate's fingerprint, or a
//      `servercert` pin), and the XML "aggregate authentication": <config-auth type="init"> to the group URL, then one <auth> form after
//      another (group choice, user name, password, a second password, a one-time code, ...) until the server answers with a session
//      cookie (Set-Cookie webvpn=..., <session-token>).
//   2. CONNECT /CSCOSSLC/tunnel with the cookie: the server answers with the addresses, routes, DNS and timers in X-CSTP-* headers, and the
//      connection becomes CSTP: IP packets framed "STF\1" with keepalives, dead peer detection and optional deflate compression.
//   3. DTLS for the packets when the server offers it: the legacy Cisco DTLS (an abbreviated handshake resuming the session whose master
//      secret this end sent in X-DTLS-Master-Secret, DTLS 0.9 or 1.2) or ocserv's PSK-NEGOTIATE (DTLS 1.2 with a key exported from the
//      HTTPS session). CSTP carries the packets until DTLS is up and whenever it fails.
//   4. Rekeying by a new tunnel (CONNECT again with the cookie), reconnecting with the cookie after the connection drops, and DISCONNECT
//      plus a logout when stopped.
//
// There is no common configuration file format for AnyConnect profiles (the Cisco client's XML profiles only list servers), so there is
// no importer: a profile is the server ("vpn.example.com" or "vpn.example.com/group"), the user, and the settings below.
#pragma once
#include "Network/Tls/TlsSocket.hpp"
#include "Network/Vpn/IVpnTunnel.hpp"

namespace network::vpn {

// The settings an OpenConnect profile may carry besides the common ones (keys:: user, cert, ca, mtu, ...; secrets:: password,
// private_key, key_password).
namespace openconnect_keys {
// The authentication group to choose in the server's group list (ocserv "group_list", ASA tunnel group), by its value or its label,
// any case. "" (default): the group the server preselects, or the only one; with several and none preselected the user is asked.
constexpr const char* kGroup = "group";
// The URL path of the group ("/engineering"; openconnect's --usergroup). Overrides a path in the profile's server. "" (default): the
// path in the server ("vpn.example.com/engineering"), else "/".
constexpr const char* kUserGroup = "usergroup";
// The HTTP User-Agent (and <version>) the server sees. Default "Open AnyConnect VPN Agent v9.12". Some ASA policies want "AnyConnect
// Windows 4.10.07061" or the like.
constexpr const char* kUserAgent = "user_agent";
// The platform reported to the server (X-AnyConnect-Platform, <device-id>): "win", "linux" (sent as linux-64), "mac" (mac-intel),
// "android", "ios" (apple-ios). Default "linux".
constexpr const char* kOs = "os";
// "1": never use DTLS, everything over CSTP (TCP). Default "0".
constexpr const char* kDisableDtls = "disable_dtls";
// "0": do not offer deflate compression of CSTP packets. Default "1".
constexpr const char* kCompression = "compression";
// Accept the server's certificate only if it matches this pin, whatever authority signed it (openconnect's --servercert):
// "pin-sha256:<base64 SHA-256 of the SubjectPublicKeyInfo>", "sha256:<hex SHA-256 of the certificate>", "sha1:<hex SHA-1 of the
// certificate>" or bare hex (40 or 64 digits; colons allowed). Several pins may be given, one per line. "" (default): no pin.
constexpr const char* kServerCert = "servercert";
}  // namespace openconnect_keys

// What this protocol needs from the TLS layer that src/Network/Tls does not offer itself (yet): the merge connects them in
// OpenConnectTls.cpp (default_openconnect_tls_hooks()). Either may be null.
struct OpenConnectTlsHooks {
  // RFC 5705 keying material of an established connection: `out.size()` bytes for `label`, no context. ocserv's DTLS PSK-NEGOTIATE
  // derives its pre-shared key with label "EXPORTER-openconnect-psk". False if the connection cannot export. Null: PSK-NEGOTIATE is not
  // offered (the legacy DTLS still is).
  bool (*export_keying_material)(void* context, TlsSocket& socket, StringView label, ByteView out) = nullptr;
  // Sets `config` up to present a client certificate when the server asks for one: the PEM certificate chain (leaf first) and its PEM
  // private key, opened with `key_password` if it is encrypted. The texts stay valid as long as the tunnel (and every socket made from
  // the config) lives. False with `why` set if the key or certificate cannot be used. Null: profiles with a `cert` fail with
  // TunnelError::Unsupported.
  bool (*attach_client_certificate)(void* context, TlsConfig* config, StringView certificate_pem, StringView private_key_pem,
                                    StringView key_password, const char** why) = nullptr;
  void* context = nullptr;
};

// The hooks make_openconnect_tunnel(env) uses.
OpenConnectTlsHooks default_openconnect_tls_hooks();
// The tunnel with the given hooks (tests).
UniquePointer<IVpnTunnel> make_openconnect_tunnel(const TunnelEnvironment& env, const OpenConnectTlsHooks& hooks);

}  // namespace network::vpn
