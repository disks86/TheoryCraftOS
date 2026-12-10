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

// The settings of the PPP link that PPTP, SSTP and L2TP carry (a profile's VpnSettings, see VpnSettings.hpp), and the configuration the
// PPP engine is made with. Each protocol starts from its own defaults (PptpTunnel insists on MS-CHAPv2 and 128-bit MPPE) and the profile
// changes them with these keys:
//
//   user                 who to sign in as ("DOMAIN\user" is sent as it is; MS-CHAPv2 hashes the part after the backslash). Required.
//   ppp_auth             the sign-in methods allowed, a comma-separated list of "pap", "chap" (CHAP-MD5), "mschapv2", "eap" (EAP with
//                        MS-CHAPv2 or MD5-Challenge inside), "peap" (PEAP with EAP-MSCHAPv2 inside: the user name and password inside
//                        TLS, as Windows' "Protected EAP (PEAP)") and "eap-tls" (EAP-TLS: this computer's certificate, `cert` with the
//                        `private_key` secret; Windows' "Smart card or other certificate"). Defaults: PPTP "mschapv2"; SSTP and L2TP
//                        "mschapv2,eap" (add "chap" and "pap" only for servers that have nothing else: PAP sends the password itself,
//                        protected only by the outer layer). The EAP server's certificate (EAP-TLS and PEAP) is checked against `ca` if
//                        set, else the system's roots, else the user is asked; it must carry eap_server_name.
//   eap_server_name      the name the EAP server's certificate must carry (EAP-TLS, PEAP); default: the server's host name. "*": any
//                        name (then only the CA, or the user, vouches for it).
//   eap_inner            the method inside PEAP: "mschapv2" (default), "gtc" (EAP-GTC, RFC 3748 5.6: the password, then whatever the
//                        server asks; no keys of its own, so the ISK is zeros) or "tls" (EAP-TLS with `cert` and private_key: Windows'
//                        "Smart card or other certificate" inside PEAP; no password is asked).
//   peap_version         the highest PEAP version spoken: "0" (default: [MS-PEAP], what Windows and NPS speak) or "1"
//                        (draft-josefsson-pppext-eap-tls-eap-05), used when the server offers it.
//   peap_v1_label        PEAPv1's key label: "peap" (default: "client PEAP encryption") or "eap" ("client EAP encryption", hostapd's).
//   peap_crypto_binding  "require": PEAP fails unless the server does crypto binding ([MS-PEAP] 3.1.5.5; Windows' "Require
//                        Cryptobinding"); "allow" (default): used when the server does it.
//   mppe                 "require": the connection fails unless MPPE encryption is agreed; "allow": used if the server asks for it;
//                        "refuse": never. Defaults: PPTP "require" (and only "require" is accepted), SSTP and L2TP "allow".
//   mppe_bits            the key lengths MPPE may use, a comma-separated list of "40", "56" and "128". Default "128". PPTP accepts only "128".
//   mppe_stateful        "1": allow stateful MPPE (a key per 256 packets, slower to recover from loss); default "0" (stateless only).
//   mppc                 "1": offer MPPC compression (RFC 2118) along with MPPE, and accept it when the server offers it; default "0".
//                        Windows RRAS takes it (Windows' own "Enable software compression"); pppd and accel-ppp do not implement it and
//                        say no, which costs nothing. Off by default because most traffic today is already compressed or encrypted
//                        (MPPC then only spends time), and because compressing before encrypting lets packet sizes reveal content.
//                        With stateless MPPE the history starts again with every packet, as Windows does it.
//   ppp_mru              the largest frame this end takes (128 to 1500); default 1500 (the MTU the tunnel reports is also limited by
//                        the transport and by the common `mtu` key).
//   ppp_header_compression  "1" (default): offer protocol and address/control field compression (RFC 1661 PFC and ACFC).
//   ppp_ipv6             "1" (default): negotiate IPv6 (IPV6CP, RFC 5072) and take a global address from the server's router
//                        advertisement; "0": IPv4 only.
//   lcp_echo_interval    seconds between LCP echo requests while connected (0: none); default 30.
//   lcp_echo_failure     unanswered echo requests after which the server is taken to be gone; default 4.
#pragma once
#include <stdint.h>
#include "Network/Vpn/VpnSettings.hpp"

namespace network::vpn::ppp {

namespace keys {
constexpr const char* kAuth = "ppp_auth";
constexpr const char* kMppe = "mppe";
constexpr const char* kMppeBits = "mppe_bits";
constexpr const char* kMppeStateful = "mppe_stateful";
constexpr const char* kMppc = "mppc";
constexpr const char* kMru = "ppp_mru";
constexpr const char* kHeaderCompression = "ppp_header_compression";
constexpr const char* kIpv6 = "ppp_ipv6";
constexpr const char* kEchoInterval = "lcp_echo_interval";
constexpr const char* kEchoFailure = "lcp_echo_failure";
constexpr const char* kEapServerName = "eap_server_name";
constexpr const char* kPeapCryptoBinding = "peap_crypto_binding";
constexpr const char* kEapInner = "eap_inner";
constexpr const char* kPeapVersion = "peap_version";
constexpr const char* kPeapV1Label = "peap_v1_label";
}  // namespace keys

// Sign-in methods, as bits.
constexpr uint32_t kAuthPap = 1, kAuthChap = 2, kAuthMsChapV2 = 4, kAuthEap = 8, kAuthEapTls = 16, kAuthPeap = 32;
constexpr uint32_t kAuthEapAny = kAuthEap | kAuthEapTls | kAuthPeap;   // what lets LCP take EAP
enum class MppePolicy : uint8_t { Refuse, Allow, Require };

struct PppConfig {
  uint32_t auth = kAuthMsChapV2 | kAuthEap;
  MppePolicy mppe = MppePolicy::Allow;
  uint32_t mppe_bits = 0x40;            // kMppe128 (Mppe.hpp): the key lengths allowed
  bool mppe_stateful = false;
  bool mppc = false;                    // offer and accept MPPC compression with MPPE (RFC 2118, CCP option 18 bit C)
  bool peap_require_binding = false;    // PEAP: refuse a server without crypto binding
  uint8_t peap_inner = 26;              // PEAP: the inner EAP method (26 EAP-MSCHAPv2, 6 EAP-GTC, 13 EAP-TLS)
  uint8_t peap_max_version = 0;         // PEAP: the highest version spoken (0 or 1)
  bool peap_v1_eap_label = false;       // PEAPv1: keys with "client EAP encryption"
  uint16_t mru = 1500;
  bool header_compression = true;
  bool ipv6 = true;
  uint32_t echo_interval_ms = 30000;
  uint32_t echo_failures = 4;
  // RFC 1661's counters and timer.
  uint32_t restart_ms = 3000, max_configure = 10, max_terminate = 2, max_failure = 5;
  uint32_t auth_timeout_ms = 30000;     // from LCP up to the end of authentication
  uint32_t router_wait_ms = 1500;       // how long to wait for a router advertisement once IPV6CP is up, before reporting Up
  uint16_t link_mtu = 1500;             // the largest PPP frame the transport carries (protocol field onwards)
  uint16_t mtu_override = 0;            // the profile's `mtu` (0: none)
};

// The configuration from `settings`, starting from `defaults`. False (with `*why` set) for a value that is not one of those above, or a
// setting the protocol does not allow (`pptp`: MS-CHAPv2 and MPPE-128 are mandatory).
[[nodiscard]] bool config_from_settings(const VpnSettings& settings, const PppConfig& defaults, bool pptp, PppConfig* out, const char** why);

}  // namespace network::vpn::ppp
