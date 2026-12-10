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

// The wire formats of the FortiGate SSL VPN, apart from the tunnel that drives them (see Fortinet.hpp): form-encoded requests, the
// /remote/logincheck answers ("ret=1,redir=..." and the two-factor "ret=...,tokeninfo=..."), the HTML two-factor form, the
// /remote/fortisslvpn_xml configuration, the 6-byte PPP framing, the DTLS clthello / svrhello exchange, and what a user pastes after a
// single sign-on. Everything that reads takes untrusted input: it never reads outside it, and refuses what does not parse.
#pragma once
#include "Network/Vpn/VpnTypes.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace network::vpn::fortinet {

// ---------------------------------------------------------------- requests

// Appends `value` URL-encoded for an application/x-www-form-urlencoded body: letters, digits and - _ . ~ as they are, every other byte as
// %XX (upper-case hex), as openfortivpn's url_encode() does. False if memory ran out.
[[nodiscard]] bool append_form_value(String* out, StringView value);
// Appends "name=value" (value encoded), with a '&' first unless `out` is empty.
[[nodiscard]] bool append_form_field(String* out, StringView name, StringView value);

// ---------------------------------------------------------------- the logincheck answer

// The body of a /remote/logincheck answer: comma-separated name=value pairs ("ret=1,redir=/remote/fortisslvpn_xml", or the second factor's
// "ret=2,reqid=...,polid=...,grp=...,portal=...,magic=...,tokeninfo=...,chal_msg=..."; chal_msg, the text to show, runs to the end and may
// hold commas). Views into the body.
struct LoginReply {
  bool has_ret = false;
  uint32_t ret = 0;              // 1: signed in; 0: refused; 2 and others: more to do (the second factor)
  bool has_tokeninfo = false;    // a second factor is asked for
  StringView redir, reqid, polid, grp, portal, peer, magic, tokeninfo, chal_msg;
  bool ftm_push() const { return tokeninfo.starts_with("ftm_push"); }
};
// False if the body is not one ("ret=" missing, a pair without '=', a ret that is not a number).
[[nodiscard]] bool parse_login_reply(StringView body, LoginReply* out);

// ---------------------------------------------------------------- the HTML two-factor form (HTTP 401)

struct HtmlInput {
  StringView type, name, value;   // raw attribute values (entities not resolved; see presentation::xml::append_decoded)
};
struct HtmlForm {
  static constexpr uint32_t kMaxInputs = 32;
  StringView action;              // where it is posted ("" : the page's own address)
  StringView method;
  String prompt;                  // the text between the form's start and its first input, tags removed and spaces joined ("" if none)
  HtmlInput inputs[kMaxInputs];
  uint32_t input_count = 0;
  explicit HtmlForm(allocators::IAllocator& a) : prompt(a) {}
};
// The first <form> of `html` and its <input> elements (any case, quoted or bare attribute values). False if there is no form, it has more
// than kMaxInputs inputs, or memory ran out.
[[nodiscard]] bool parse_html_form(StringView html, HtmlForm* out);

// ---------------------------------------------------------------- the tunnel's configuration

struct TunnelConfig {
  TunnelAddresses addresses;     // assigned ipv4 / ipv6 (with its prefix), DNS servers, routes or excluded routes, the DNS domain
  bool has_ipv4 = false, has_ipv6 = false;
  bool dtls = false;             // <sslvpn-tunnel dtls="1">: DTLS is offered on the same port
  uint32_t idle_timeout = 0, auth_timeout = 0;             // seconds (0: not given)
  uint32_t heartbeat_interval = 0, heartbeat_fail_count = 0, heartbeat_idle_timeout = 0, client_hello_timeout = 0;   // dtls-config
  bool reconnect_without_reauth = false;                   // auth-ses tun-connect-without-reauth="1"
  bool check_source_ip = false;
  uint32_t user_session_timeout = 0;                       // auth-ses tun-user-ses-timeout (seconds)
  uint32_t split_dns_rules = 0;                            // <split-dns> elements read (each is a rule in addresses.dns_rules)
  uint32_t split_dns_dropped = 0;                          // of those, rules not kept (no domain, no server, or no room)
  uint32_t routes_dropped = 0;                             // routes beyond TunnelAddresses::kMaxRoutes, or that did not parse
  bool ppp_method = false, tun_method = false;             // <tunnel-method value="ppp"/"tun">
  char fos_version[48] = {};                               // "FortiOS 7.2.5 build 1517" ("" if not given)
};
// Reads a /remote/fortisslvpn_xml document. When no split route is given, the default route is set (the server tunnels everything).
// False if it is not an <sslvpn-tunnel> document or an address in it does not parse.
[[nodiscard]] bool parse_tunnel_config(StringView xml, TunnelConfig* out);

// ---------------------------------------------------------------- framing

constexpr uint32_t kFrameHeader = 6;
constexpr uint16_t kFrameMagic = 0x5050;
// The header of a frame carrying `ppp_length` bytes of PPP: total length (header included), 0x5050, the PPP length; all big-endian.
void write_frame_header(uint16_t ppp_length, uint8_t out[kFrameHeader]);
// The frame at the front of `stream`: 1 with *ppp set and *total the bytes it takes; 0 if it is not all there yet; -1 if the header is not
// Fortinet's (wrong magic, lengths that disagree).
int read_frame(ConstByteView stream, ConstByteView* ppp, uint64_t* total);

// ---------------------------------------------------------------- DTLS

// The first application record over DTLS: a 2-byte length (of all of it), "GFtype\0clthello\0SVPNCOOKIE\0", the cookie, "\0".
[[nodiscard]] bool build_client_hello(StringView cookie, ByteBuffer* out);
// The server's answer: 1 for "GFtype\0svrhello\0handshake\0ok", 0 for a svrhello with another status (in *status), -1 for anything else.
int parse_server_hello(ConstByteView record, StringView* status);

// ---------------------------------------------------------------- single sign-on

// What a user gave after signing in in a browser: "SVPNCOOKIE=<value>" or the value alone (*cookie), or the address the browser ended at,
// ".../remote/saml/auth_id?id=<id>" or "id=<id>" (*auth_id). False for nothing usable (empty, spaces or control characters inside).
[[nodiscard]] bool parse_sso_answer(StringView answer, StringView* cookie, StringView* auth_id);

// ---------------------------------------------------------------- addresses the server sends the client to

// An absolute https address ("https://host[:port][/path...]", "https://[v6]:port/path"): the host (without brackets), the port (443 when
// none is given) and the path with its query ("/" when none is given). False for anything else: another scheme (plain http is never
// followed, as openconnect does not), user information ("user@host"), an empty host, a port that is not 1 to 65535, control
// characters or blanks.
[[nodiscard]] bool parse_https_url(StringView url, StringView* host, uint16_t* port, StringView* path);

// FortiOS 7.4 and later answer GET /remote/login (or the address the client was sent to) with a page whose script sends the browser on:
// top.location="/remote/login?..." (openconnect's fortinet.c follows it the same way). The address in the quotes, or false if the page
// has none (or it is empty or has control characters in it).
[[nodiscard]] bool script_redirect(StringView html, StringView* target);

// The value of the SVPNCOOKIE cookie in a Set-Cookie header ("SVPNCOOKIE=abc; path=/; secure" -> "abc"); false if the header sets another
// cookie. An empty value (the server clearing it) is returned as such.
bool svpn_cookie(StringView set_cookie, StringView* value);

}  // namespace network::vpn::fortinet
