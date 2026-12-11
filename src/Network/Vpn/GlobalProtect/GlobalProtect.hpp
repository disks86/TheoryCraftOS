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

// GlobalProtect (Palo Alto Networks' SSL VPN) as openconnect's --protocol=gp speaks it, to GlobalProtect portals and gateways:
//
//   1. The portal (HTTPS to the profile's server): POST /global-protect/prelogin.esp says how to sign in (a password, a SAML single
//      sign-on page, a client certificate); POST /global-protect/getconfig.esp with the user and the password (or the SAML result) answers
//      with the portal's configuration: the gateways (each with a priority for this end's region) and a portal-userauthcookie that signs
//      in to them without the password again. A server that says it is no portal is used as a gateway itself.
//   2. A gateway (the profile's `gateway`, the portal's best by priority, the only one, or the one the user picks): POST
//      /ssl-vpn/prelogin.esp, then /ssl-vpn/login.esp with the credentials, one challenge after another (a one-time code, answered with
//      the "inputStr" the gateway sent with it; an expired password is changed when the server shows its change-password form: the old
//      one in passwd, the new one in new-passwd and confirm-new-passwd), until it answers with the session: the authcookie and the other arguments of its JNLP
//      answer. POST /ssl-vpn/getconfig.esp with them gives the addresses, netmask, DNS servers and suffixes, the routes to include and
//      exclude, the MTU, the key lifetime and the ESP keys and SPIs of both directions.
//   3. The HIP check: POST /ssl-vpn/hipreportcheck.esp; when the gateway wants a host information report, POST /ssl-vpn/hipreport.esp
//      with one that describes this computer as it is (the system's name, the host name, its address in the VPN; no security products,
//      because there are none to claim). Checked again every hip-report-interval (default an hour).
//   4. The data: ESP (RFC 4303) in UDP to the gateway's port (4501) with the keys of getconfig (AES-128/256-CBC with HMAC-SHA1-96,
//      HMAC-SHA256-128 or HMAC-MD5-96, AES-128/256-GCM), proven to work by an ICMP echo (ICMPv6 to <gw-address-v6> when there is one and
//      the tunnel has IPv6) inside ESP to the gateway's <gw-address> carrying the magic
//      "monitor\0\0pan ha " payload, whose answer comes back the same way. When none comes within 5 seconds, or ESP falls silent later,
//      the packets go through the HTTPS tunnel instead: GET /ssl-tunnel-connect.sslvpn?user=...&authcookie=..., "START_TUNNEL", then
//      packets framed with a 16-byte header (magic 1a2b3c4d, EtherType, length) and keepalives every 10 seconds. (Opening the HTTPS tunnel
//      makes the gateway drop the ESP keys, so ESP is tried again only with new keys.)
//   5. New keys before the key lifetime ends (getconfig again), getconfig again after the connection dropped, and logout.esp when stopped.
//
// Internal gateways: before choosing a gateway, the address in the portal's <internal-host-detection> is looked up in reverse (PTR) over
// the physical networks; when its name is exactly the host given with it, this computer is inside and one of the portal's internal
// gateways is used (internal=yes, the physical client-ip). Inside with no internal gateway, or with one in non-tunnel mode, the tunnel's
// state is TunnelState::Inside: no tunnel; a non-tunnel gateway's session is kept by its HIP check every hip-report-interval, carrying
// the physical addresses, and ended with logout.esp.
//
// SAML: the desktop's sign-in browser window runs the identity provider's pages (ISecretSource::web_sign_in_response) and hands back the
// final response the provider posts to on the VPN server, whose headers or page carry saml-auth-status, saml-username and the
// prelogin-cookie or portal-userauthcookie. Without a desktop, as openconnect's external-browser flow does, the user is shown the address
// of the sign-in page (for SAML POST, the page itself as a data: URL) to open in a web browser, and pastes what the gateway shows at the
// end: the cookie (the value alone, "name=value" pairs, or the page's "<prelogin-cookie>...</prelogin-cookie>" text), with the
// saml-username when the profile has no user.
//
// As for AnyConnect there is no configuration file to import: a profile is the portal (or gateway) host, the user and the settings below.
#pragma once
#include "Network/Vpn/IVpnTunnel.hpp"

namespace network::vpn {

// The settings a GlobalProtect profile may carry besides the common ones (keys:: user, cert, ca, remote_id, mtu, ...; secrets:: password,
// private_key, key_password).
namespace globalprotect_keys {
// What the server is: "portal", "gateway", or "" (default): a portal, and if it says it is none, a gateway.
constexpr const char* kConnectTo = "connect_to";
// The gateway to use from the portal's list, by its name (host) or its description, any case. "" (default): the one the portal ranks
// first for this end's region, the only one, or (several the portal does not rank) the one the user picks.
constexpr const char* kGateway = "gateway";
// The client operating system reported to the server (clientos): "Linux" (default), "Windows" or "Mac". Gateways know only these; the
// os-version and the HIP report name this system as it is.
constexpr const char* kOs = "os";
// "0": no ESP; every packet goes through the HTTPS tunnel. Default "1".
constexpr const char* kUseEsp = "use_esp";
// The computer's name the server is told (computer=, the HIP report's host name). Default "tcos", the node name the system gives its
// programs.
constexpr const char* kComputer = "computer";
// The client version reported (app-version). Default "6.3.0-33", openconnect's. Some portals refuse versions older than theirs.
constexpr const char* kAppVersion = "app_version";
// "0": do not send a HIP report when the gateway asks for one (it may then limit what the connection reaches). Default "1".
constexpr const char* kHipReport = "hip_report";
// "0": do not look for the internal network. Default "1": when the portal names an internal host (<internal-host-detection>: an address
// and a host name), the address is looked up in reverse over the physical networks; if its PTR record names that host, this computer is
// inside the company network and one of the portal's internal gateways is used (internal=yes), else the external ones.
constexpr const char* kInternalHostDetection = "internal_host_detection";
// Accept the server's certificate only if it matches a pin (as OpenConnect's servercert): "pin-sha256:...", "sha256:...", "sha1:..." or
// bare hex, one per line. "" (default): no pin.
constexpr const char* kServerCert = "servercert";
}  // namespace globalprotect_keys

// What the system says about itself in os-version and the HIP report. The kernel has no release number, so the version is the system's
// name with its architecture.
constexpr const char* kGlobalProtectSystemName = "TheoryCraftOS";
#if defined(__x86_64__)
constexpr const char* kGlobalProtectSystemVersion = "TheoryCraftOS x86_64";
#elif defined(__aarch64__)
constexpr const char* kGlobalProtectSystemVersion = "TheoryCraftOS aarch64";
#elif defined(__riscv)
constexpr const char* kGlobalProtectSystemVersion = "TheoryCraftOS riscv64";
#else
constexpr const char* kGlobalProtectSystemVersion = "TheoryCraftOS";
#endif

}  // namespace network::vpn
