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

// The wire formats of GlobalProtect, apart from the tunnel that drives them (see GlobalProtect.hpp): the form-encoded requests and the
// session's arguments, the XML answers of prelogin.esp, login.esp (the JNLP), the portal's and the gateway's getconfig.esp and the HIP
// check, the errors and challenges the servers answer with instead (XML or the JavaScript of the old pages), the SAML paste, the HIP
// report, the 16-byte framing of the HTTPS tunnel, and the ICMP probe that proves ESP works. Everything that reads takes untrusted input:
// it never reads outside it and refuses what does not parse.
#pragma once
#include "Network/Vpn/Ipsec/IpsecCrypto.hpp"
#include "Network/Vpn/VpnTypes.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace network::vpn::globalprotect {

// ---------------------------------------------------------------- form encoding

// Appends "&name=value" ("name=value" to an empty `out`) with both form-encoded as openconnect does: letters, digits and "-_.~" stay,
// a space is '+', everything else %XX.
[[nodiscard]] bool append_form(String* out, StringView name, StringView value);
// Appends `text` form-encoded.
[[nodiscard]] bool append_encoded(String* out, StringView text);
// Decodes %XX and '+' into `out` (appended). False for a broken %-escape or out of memory.
[[nodiscard]] bool append_decoded_form(String* out, StringView text);

// Named values in order: the session's arguments (the "cookie" of openconnect: authcookie, portal, user, domain, computer, ...).
class Options {
 public:
  explicit Options(allocators::IAllocator& allocator) : allocator_(allocator), items_(allocator) {}
  Options(const Options&) = delete;
  Options& operator=(const Options&) = delete;
  // Sets `name` (replacing its value if it is there, else appending it). An empty value removes it. False if memory ran out.
  [[nodiscard]] bool set(StringView name, StringView value);
  StringView get(StringView name) const;
  bool has(StringView name) const { return !get(name).empty(); }
  uint64_t count() const { return items_.count(); }
  allocators::IAllocator& allocator() const { return allocator_; }
  // Every option as "&name=value", form-encoded, in order. With `only` (a comma-separated list of names) just those; with `except` all
  // but those.
  [[nodiscard]] bool append_to(String* out, StringView only = StringView(), StringView except = StringView()) const;
  [[nodiscard]] bool assign(const Options& other);
  void wipe();   // overwrites every value (the authcookie is the session) and empties the list

 private:
  struct Item {
    explicit Item(allocators::IAllocator& a) : name(a), value(a) {}
    String name, value;
  };
  static bool listed(StringView list, StringView name);
  allocators::IAllocator& allocator_;
  List<UniquePointer<Item>> items_;
};

// ---------------------------------------------------------------- what the servers answer

// prelogin.esp: <prelogin-response>.
struct Prelogin {
  explicit Prelogin(allocators::IAllocator& a)
      : status(a), message(a), auth_message(a), username_label(a), password_label(a), region(a), saml_method(a), saml_request(a),
        cc_username(a) {}
  String status;            // "Success" or "Error"
  String message;           // <msg>: why it failed
  String auth_message;      // <authentication-message>: what to show above the sign-in
  String username_label, password_label;
  String region;            // this end's region as the server sees it (for the portal's priority rules)
  String saml_method;       // <saml-auth-method>: "REDIRECT" or "POST" when the server signs in by SAML; "" otherwise
  String saml_request;      // <saml-request>: base64 of the URL (REDIRECT) or of the HTML form (POST)
  String cc_username;       // <ccusername>: the user name taken from the client certificate
  bool success() const { return status.view().trimmed().equals_ignore_case("Success"); }
};
// False if `xml` is no prelogin-response (or memory ran out).
[[nodiscard]] bool parse_prelogin(StringView xml, Prelogin* out);

// What a sign-in or configuration answer is, before it is read as the document it should be.
enum class AnswerKind : uint8_t {
  Document,    // something else: the caller reads it (a JNLP, a policy, a response with status="success")
  Error,       // <response status="error"><error>...</error>, a prelogin-response with status Error, or respStatus "Error"
  Challenge,   // a second factor wanted: <challenge> or respStatus "Challenge", with the inputStr to send back
  // The password has expired and must be changed: the server's login page with "var isChangePasswdForm = 1;" (its change-password form,
  // whose fields are passwd, new-passwd and confirm-new-passwd), the reason in changePasswordMsg or respMsg, and an inputStr if it gave one.
  PasswordChange,
};
struct Answer {
  explicit Answer(allocators::IAllocator& a) : message(a), input(a) {}
  AnswerKind kind = AnswerKind::Document;
  String message;   // the error's text, or the challenge's prompt
  String input;     // a challenge's inputStr
};
// Classifies a body (XML, or HTML with the JavaScript "var respStatus = ..." lines; a page whose isChangePasswdForm is 1 wants the password
// changed whatever its respStatus says). False only if memory ran out.
[[nodiscard]] bool classify_answer(StringView body, Answer* out);
// The error says the server is not what was asked for ("GlobalProtect portal does not exist", "... gateway does not exist").
bool error_means_no_such_server(StringView error);
// The error says the session or credentials are refused for good (an invalid authentication cookie, a portal name not found, a client
// certificate required): signing in again with the same will not help.
bool error_means_refused(StringView error);

// The gateway's answer to login.esp: the arguments of <jnlp><application-desc><argument>...</argument>..., in openconnect's order, put
// into `session` as authcookie, persistent-cookie, portal, user, authentication-source, configuration, domain, connection-type,
// password-expiration-days, clientVer, preferred-ip, portal-userauthcookie, portal-prelogonuserauthcookie, preferred-ipv6 ("(null)",
// "-1" and empty ones are left out). Those that make the session (authcookie, portal, user, domain, preferred-ip, preferred-ipv6) go into
// `session`, the others into `info`. False (with *why) if it is no JNLP, or lacks the authcookie, the user, the connection type or the
// client version.
[[nodiscard]] bool parse_login(StringView xml, Options* session, Options* info, const char** why);

// The portal's configuration (<policy>).
struct PortalGateway {
  explicit PortalGateway(allocators::IAllocator& a) : name(a), description(a) {}
  String name;          // the host (entry name="...")
  String description;
  uint32_t priority = 0;
  bool has_priority = false;   // a priority for this region (or "Any"), or the entry's own <priority>
};
// <internal-host-detection>: the computer is inside the company's network when `host` names `address` there (ip-address/host, and
// ipv6-address/ipv6-host or an <internal-host-detection-v6> block for IPv6).
struct InternalHostCheck {
  explicit InternalHostCheck(allocators::IAllocator& a) : host(a) {}
  IpAddress address;
  String host;
};
struct PortalConfig {
  explicit PortalConfig(allocators::IAllocator& a)
      : gateways(a), internal_gateways(a), internal_checks(a), portal_name(a), userauthcookie(a), prelogon_cookie(a) {}
  List<UniquePointer<PortalGateway>> gateways;            // the external gateways, as listed
  List<UniquePointer<PortalGateway>> internal_gateways;   // <gateways><internal><list>: the gateways to use from inside
  List<UniquePointer<InternalHostCheck>> internal_checks; // at most one of each family; incomplete or invalid ones are left out
  String portal_name;
  String userauthcookie, prelogon_cookie;        // "" when the portal gave none (or "empty")
  uint32_t hip_interval = 0;                      // <hip-report-interval> seconds (0: not given)
};
// Reads a <policy>; `region` (from the prelogin) picks the priority rule ("Any" otherwise). False if it is no policy.
[[nodiscard]] bool parse_portal_config(StringView xml, StringView region, PortalConfig* out);

// The ESP parameters of the gateway's configuration (<ipsec>), one direction's keys each.
struct EspParameters {
  static constexpr uint32_t kMaxKey = 64;
  bool present = false;        // an <ipsec> with everything needed
  bool usable = false;         // ... and algorithms this end has (else `why` says which)
  const char* why = "";
  uint16_t port = 4501;
  ipsec::Encryption encryption = ipsec::Encryption::None;
  uint16_t key_bits = 0;
  ipsec::Integrity integrity = ipsec::Integrity::None;
  uint32_t c2s_spi = 0, s2c_spi = 0;
  uint8_t c2s_encryption[kMaxKey] = {}, s2c_encryption[kMaxKey] = {}, c2s_integrity[kMaxKey] = {}, s2c_integrity[kMaxKey] = {};
  uint32_t c2s_encryption_bytes = 0, s2c_encryption_bytes = 0, c2s_integrity_bytes = 0, s2c_integrity_bytes = 0;
  void wipe();
};

// The gateway's configuration (<response status="success"> of getconfig.esp).
struct GatewayConfig {
  TunnelAddresses addresses;   // ipv4 / prefix (netmask), ipv6 / prefix, dns, routes, excluded, domain (the first suffix), mtu
  bool has_ipv4 = false, has_ipv6 = false;
  uint32_t mtu = 0;            // <mtu> (0: not given)
  uint32_t lifetime = 0;       // <lifetime>: seconds the session lasts
  uint32_t timeout = 0;        // <timeout>: seconds the keys last (renewed a minute before)
  uint32_t idle = 0;           // <disconnect-on-idle>
  bool has_gw_v4 = false, has_gw_v6 = false;
  Ipv4Address gw_v4;           // <gw-address>: where the ESP probe goes
  Ipv6Address gw_v6;           // <gw-address-v6>
  bool tunnel_path_ok = true;  // <ssl-tunnel-url> is /ssl-tunnel-connect.sslvpn (or absent)
  uint32_t suffix_count = 0, wins_count = 0;
  bool bad_value = false;      // an address or a route that did not parse (left out)
  EspParameters esp;
};
// Reads getconfig's answer. False if it is no <response>, or it is an error (classify_answer() says which).
[[nodiscard]] bool parse_gateway_config(StringView xml, allocators::IAllocator& allocator, GatewayConfig* out);

// hipreportcheck.esp: 1 when <hip-report-needed> is yes, 0 when no, -1 when the answer is neither.
int parse_hip_check(StringView xml, allocators::IAllocator& allocator);
// The md5 openconnect sends with the HIP check and puts in the report: MD5 of the session's arguments form-encoded, without authcookie,
// preferred-ip and preferred-ipv6, as 32 lowercase hex digits.
[[nodiscard]] bool hip_token(const Options& session, char out[33]);

// What the HIP report says about this computer.
struct HipHost {
  StringView md5, user, domain, host_name, host_id, os, os_vendor, client_version;
  IpAddress ipv4, ipv6;    // the tunnel's addresses (unspecified: none)
  uint64_t unix_time = 0;  // the report's generate-time (0: no wall clock; written as 01/01/1970 00:00:00)
};
// The <hip-report>: host-info, and the security product categories present and empty (this system has none of them).
[[nodiscard]] bool build_hip_report(const HipHost& host, String* out);

// ---------------------------------------------------------------- SAML

// The URL for the user to open for a SAML sign-in: REDIRECT's base64 request decoded (it must be an https: URL), or POST's form as
// "data:text/html;base64,<request>". False if the request does not decode or is not that.
[[nodiscard]] bool saml_url(StringView method, StringView request, String* out);
// The outcome of a SAML sign-in as the gateway's final response gives it: in its headers (saml-auth-status, saml-username, saml-message,
// prelogin-cookie, portal-userauthcookie) or in its page (the same names as elements, usually in an HTML comment); a header wins over the
// page for the same item. `cookie_name` is the cookie wanted ("prelogin-cookie" from a gateway, "portal-userauthcookie" from a portal);
// the other one is taken if that one is missing. False if memory ran out.
struct SamlResult {
  explicit SamlResult(allocators::IAllocator& a) : status(a), message(a), user(a), cookie_name(a), cookie(a) {}
  String status;         // "1" when it succeeded, "-1" (or anything else) when it did not; "" when neither place has it
  String message;        // saml-message: why it did not
  String user;           // saml-username
  String cookie_name;    // which cookie `cookie` is ("" if none was given)
  String cookie;
  bool succeeded() const { return status.view().trimmed().equals("1"); }
  void wipe();
};
[[nodiscard]] bool read_saml_result(StringView page, StringView headers, StringView cookie_name, SamlResult* out);

// What the user pasted after the SAML sign-in: the value alone (taken as `default_name`), "name=value" pairs separated by '&', ';' or
// line breaks, or the gateway's "<saml-username>..</saml-username><prelogin-cookie>..</prelogin-cookie>" text. Sets *cookie_name to
// "prelogin-cookie" or "portal-userauthcookie", *cookie to its value and *user to the saml-username if given. False if no cookie is in it.
[[nodiscard]] bool parse_saml_paste(StringView text, StringView default_name, String* cookie_name, String* cookie, String* user);

// ---------------------------------------------------------------- the HTTPS tunnel

constexpr uint32_t kGpstHeader = 16;
constexpr uint32_t kGpstMagic = 0x1A2B3C4D;
constexpr uint16_t kEtherIpv4 = 0x0800, kEtherIpv6 = 0x86DD;
// A data packet's header: magic, EtherType, the payload's length (big-endian), then 01 00 00 00 and four zeros.
void write_gpst_header(uint16_t ethertype, uint16_t payload_length, uint8_t out[kGpstHeader]);
// The keepalive (and its answer): the magic and twelve zeros.
void write_gpst_keepalive(uint8_t out[kGpstHeader]);
// The packet at the front of `stream`: 1 with *ethertype (0 for a keepalive), *payload and *total set; 0 if it is not all there yet;
// -1 if the stream is not GPST (bad magic, a keepalive with a payload).
int read_gpst_packet(ConstByteView stream, uint16_t* ethertype, ConstByteView* payload, uint64_t* total);

// ---------------------------------------------------------------- the ESP probe

// The 16 bytes the gateway's ICMP echo must carry.
extern const uint8_t kProbeMagic[16];
// An ICMP echo request (IPv4 or IPv6, by the addresses' family) from `source` (this end's tunnel address) to `gateway` (<gw-address>)
// with the magic payload, id 0x4747 and `sequence`. False if `out` is too small or the families differ.
[[nodiscard]] bool build_esp_probe(const IpAddress& source, const IpAddress& gateway, uint16_t sequence, ByteView out, uint32_t* length);
// The gateway's answer to a probe: an echo reply from `gateway` that carries the magic payload.
bool is_probe_reply(ConstByteView packet, const IpAddress& gateway);

// ---------------------------------------------------------------- helpers

// The text of the first element called `name` anywhere in `xml`, decoded ("" if there is none). False if memory ran out.
[[nodiscard]] bool element_text(StringView xml, StringView name, String* out);

}  // namespace network::vpn::globalprotect
