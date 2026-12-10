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

// The Fortinet FortiGate SSL VPN, as openconnect's --protocol=fortinet and openfortivpn speak it:
//
//   1. HTTPS to the server (port 443 unless the profile says otherwise; TLS with the profile's `ca`, else the system's roots, else the
//      user confirms the certificate's fingerprint, or a `servercert` pin). GET /remote/login (with the realm) checks that a FortiGate
//      answers.
//   2. Signing in, which ends with the session cookie SVPNCOOKIE:
//        - user and password: POST /remote/logincheck (username, credential, realm, ajax=1). A second factor comes back as "ret=...,
//          tokeninfo=..." with reqid, polid, grp, portal, peer and magic: the one-time code (FortiToken, e-mail, SMS) is asked through the
//          VPN prompter and posted with them; with FortiToken Mobile push an empty answer sends "ftmpush=1" and the push is approved on
//          the phone. An HTML form (HTTP 401) is the older form of the same question. A form (or a redirect of the sign-in page) that
//          sends the client to another server is followed as openconnect follows a redirect to another host: that server is looked up
//          over the physical network (IServerLocator), its certificate is checked as the first one's was (CA, pin, else the user
//          confirms its fingerprint), the first server's cookies are not sent to it, and the rest of the session goes to it.
//        - FortiOS 7.4 and later may answer the sign-in page with a script that sends the browser on (top.location="..."): followed.
//        - a client certificate alone (auth = certificate): the certificate is shown in the TLS handshake and the server sets the cookie.
//        - single sign-on (auth = saml): a browser window (ISecretSource::web_sign_in) opens https://server/remote/saml/start, and the
//          SVPNCOOKIE the FortiGate sets is taken when it reaches /sslvpn/portal.html. Without a browser the user signs in elsewhere and
//          gives either the SVPNCOOKIE value or the address the browser was sent to at the end (".../remote/saml/auth_id?id=..."), as
//          openfortivpn's --cookie-on-stdin does; with an id, GET /remote/saml/auth_id?id=... yields the cookie.
//   3. GET /remote/index and /remote/fortisslvpn (the tunnel is allotted), then /remote/fortisslvpn_xml: the addresses, DNS servers and
//      domains, split DNS (each <split-dns> rule's domains to its own servers: TunnelAddresses::dns_rules), split routes (included, or
//      excluded with negate="1"), IPv6, the DTLS offer and the timeouts.
//   4. The tunnel: PPP (Ppp/PppEngine: LCP, IPCP and IPV6CP; no sign-in and no header compression, which FortiGates refuse) in Fortinet's
//      framing, a 6-byte header (the whole length, 0x5050, the PPP frame's length) before each frame. (The "tun" tunnel method that
//      newer FortiOS lists beside "ppp" is not spoken: its wire format is documented nowhere public - see docs/Vpn.md.)
//        - over DTLS 1.2 on the same port, when the server offers it (sslvpn-tunnel dtls="1") and `dtls` is not 0: the handshake checks
//          the server's certificate as HTTPS did, then "GFtype clthello SVPNCOOKIE <cookie>" must be answered "GFtype svrhello
//          handshake ok";
//        - else, or when DTLS does not come up, over TLS: GET /remote/sslvpn-tunnel with the cookie turns an HTTPS connection into the
//          stream of frames.
//      When the tunnel's connection drops while up and the server allows it (auth-ses tun-connect-without-reauth), it is opened again with
//      the cookie (and DTLS that fails while up goes over to TLS the same way); otherwise the connection ends and the manager connects
//      again from the start.
//   5. Stopping: LCP Terminate-Request, then GET /remote/logout with the cookie on a new HTTPS connection.
#pragma once
#include "Network/Vpn/IVpnTunnel.hpp"

namespace network::vpn {

// The settings a Fortinet profile may carry besides the common ones (keys:: user, cert, ca, mtu, dns, ...; secrets:: password,
// private_key, key_password) and the PPP ones it takes (ppp::keys:: ppp_ipv6, ppp_mru, lcp_echo_interval, lcp_echo_failure).
namespace fortinet_keys {
// The authentication realm (the "realm=" of the FortiGate's sign-in address). "" (default): none.
constexpr const char* kRealm = "realm";
// How to sign in (the common `auth` key): "password" (default: the user and the password, then a one-time code if the server asks),
// "certificate" (the client certificate alone; the user name is sent too if one is set), "saml" (single sign-on in a web browser).
constexpr const char* kAuth = "auth";
// "0": never use DTLS, everything over TLS. Default "1": DTLS when the server offers it, TLS when it does not come up.
constexpr const char* kDtls = "dtls";
// Accept the server's certificate only if it matches this pin, whatever authority signed it (openconnect's --servercert, openfortivpn's
// --trusted-cert): "pin-sha256:<base64 SHA-256 of the SubjectPublicKeyInfo>", "sha256:<hex SHA-256 of the certificate>",
// "sha1:<hex SHA-1 of the certificate>" or bare hex (40 or 64 digits; colons allowed), one per line. "" (default): no pin.
constexpr const char* kServerCert = "servercert";
// The HTTP User-Agent the server sees. Default "Mozilla/5.0 SV1" (what openconnect and openfortivpn send).
constexpr const char* kUserAgent = "user_agent";
}  // namespace fortinet_keys

}  // namespace network::vpn
