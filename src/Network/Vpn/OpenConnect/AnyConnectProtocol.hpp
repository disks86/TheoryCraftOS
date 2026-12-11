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

// The wire formats of the AnyConnect protocol, apart from the tunnel that drives them: HTTP/1.1 response heads and chunked bodies, the
// XML of the aggregate authentication (requests built, server answers read), the X-CSTP-* / X-DTLS-* headers of the CONNECT answer, the
// CSTP packet framing and its deflate compression, and the `servercert` pins. Everything that reads takes untrusted input: it never reads
// outside it, and refuses what does not parse.
#pragma once
#include "Crypto/Crypto.hpp"
#include "Media/Lz4.hpp"
#include "Media/Lzs.hpp"
#include "Media/Zlib.hpp"
#include "Network/Vpn/VpnTypes.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace network::vpn::anyconnect {

// ---------------------------------------------------------------- HTTP

struct HttpHeader {
  StringView name, value;   // views into the text given to parse_http_head()
};

struct HttpHead {
  static constexpr uint32_t kMaxHeaders = 128;
  uint32_t status = 0;
  StringView reason;
  HttpHeader headers[kMaxHeaders];
  uint32_t header_count = 0;
  bool has_length = false, chunked = false, close = false;
  uint64_t content_length = 0;
  // The first header of that name (any case); "" if there is none.
  StringView get(StringView name) const;
};

// Where the head of an HTTP message ends: the offset just past its blank line, or 0 if the text has none yet.
uint64_t find_head_end(StringView text);
// Parses a response head (status line and headers, through the blank line). False for anything that is not HTTP/1.x, a header line
// without ':', more than kMaxHeaders headers, or a Content-Length that is not a number.
[[nodiscard]] bool parse_http_head(StringView head, HttpHead* out);

// Decodes a chunked body (RFC 9112 7.1) from `in` into `out`. Returns 1 when the body is whole (*consumed: the bytes it took, the
// trailers included), 0 when more is needed, -1 when it is malformed or larger than `max_body`.
int decode_chunked(ConstByteView in, ByteBuffer* out, uint64_t max_body, uint64_t* consumed);

// The value of cookie `name` in a Set-Cookie header ("webvpn=ABC; path=/; secure" -> "ABC"); false if it is another cookie.
bool set_cookie_value(StringView header, StringView name, StringView* value);

// ---------------------------------------------------------------- the XML authentication

enum class FieldType : uint8_t { Text, Password, Hidden, Select, Submit, Sso, Other };

struct FormOption {
  explicit FormOption(allocators::IAllocator& a) : value(a), label(a), secondary_username(a) {}
  String value, label;
  bool selected = false;
  // ASA group options (what the Cisco client and openconnect's front ends do with them): `second_auth` the group signs in twice (the
  // fields marked second-auth="1" are for it, and only for it), `noaaa` the group needs no user name or password, `secondary_username`
  // the second sign-in's user name, fixed unless `secondary_username_editable`.
  bool second_auth = false, noaaa = false, secondary_username_editable = false;
  String secondary_username;
};

struct FormField {
  explicit FormField(allocators::IAllocator& a) : name(a), label(a), value(a), options(a) {}
  FieldType type = FieldType::Other;
  String name, label, value;   // value: a hidden field's, or the answer to send
  List<UniquePointer<FormOption>> options;    // a select's
  bool second_auth = false;    // second-auth="1": only for a group that signs in twice
  bool skipped = false;        // (the tunnel's: a field the chosen group does not have, left out of the reply)
};

// What the server answered to an aggregate-auth request (or, in the legacy sign-in, a bare <auth> document).
struct AuthMessage {
  explicit AuthMessage(allocators::IAllocator& a)
      : type(a), auth_id(a), title(a), message(a), error(a), banner(a), opaque(a), session_token(a), session_id(a), form_method(a), form_action(a),
        sso_login(a), sso_login_final(a), sso_token_cookie(a), sso_error_cookie(a), sso_browser_mode(a), host_scan_ticket(a), host_scan_token(a),
        host_scan_base_uri(a), host_scan_wait_uri(a), profile_uri(a), fields(a) {}
  String type;            // config-auth type="...": "auth-request", "complete", ... ("" for a bare <auth>)
  String auth_id;         // <auth id="..."> : "main", "challenge", "success", "failure", ...
  String title, message, error, banner;
  String opaque;          // the <opaque ...>...</opaque> element as the server sent it (sent back unchanged)
  String session_token, session_id;
  String form_method, form_action;   // <form method= action=>: where a legacy reply is posted ("" none given)
  // SAML single sign-on (aggregate auth "single-sign-on-v2"): the page to open, the address the sign-in ends on, the cookie that then
  // holds the token (and the one that holds an error), and "embedded" or "external".
  String sso_login, sso_login_final, sso_token_cookie, sso_error_cookie, sso_browser_mode;
  // <host-scan> (or the legacy <csd> elements: token and ticket from <csd>, the start and wait addresses from the platform's element):
  // the server wants Cisco's Secure Desktop host scan run before it signs anyone in (HostScan.hpp).
  String host_scan_ticket, host_scan_token, host_scan_base_uri, host_scan_wait_uri;
  String profile_uri;     // <config><vpn-profile-manifest>: the XML profile the server would have the client download
  List<UniquePointer<FormField>> fields;
  bool has_auth = false;
  bool legacy = false;          // a bare <auth> document: the reply is an HTML form post (application/x-www-form-urlencoded)
  bool client_cert_request = false;
  bool multiple_cert = false;   // the server wants the ASA "multiple certificate" signature exchange
  bool authentication_complete = false;   // <authentication-complete/>: the reply is posted with nothing to fill in
  bool host_scan = false;
  bool host_scan_legacy = false;   // (it came in the <csd> elements)
  bool success() const;         // type "complete" or <auth id="success">
};

// Reads a <config-auth> document, or a legacy bare <auth> one. False if it is neither (an HTML login page, garbage) or memory ran out.
// `platform` (X-AnyConnect-Platform: "linux-64", "win", "mac-intel", ...) picks the legacy <csd> element meant for this end.
[[nodiscard]] bool parse_auth_message(StringView xml, AuthMessage* out, StringView platform = "linux-64");

struct ClientIdentity {
  StringView version;     // "v9.12"
  StringView platform;    // "linux-64", "win", ...
  bool sso = true;        // <capabilities> offers single-sign-on-v2
};

// <config-auth type="init">: `group_access` is the URL the user connects to, `group_select` the group chosen ("" none), `cert_fail`
// tells the server this end has no certificate to give.
[[nodiscard]] bool build_init_request(const ClientIdentity& client, StringView group_access, StringView group_select, bool cert_fail,
                                      String* out);
// <config-auth type="auth-reply"> answering `form` with each field's value (a select called group_list goes in <group-select>, the
// single sign-on token in the sso field's element, <sso-token>). Skipped fields, buttons and fields of unknown types are left out. A
// `host_scan_token` (the sign-in's host-scan-token) goes last, in <host-scan-token>, as openconnect's xmlpost_append_form_opts writes it.
[[nodiscard]] bool build_auth_reply(const ClientIdentity& client, const AuthMessage& form, StringView group_select, String* out,
                                    StringView host_scan_token = StringView());
// The legacy reply: the same fields as application/x-www-form-urlencoded (name=value&..., group_list among them).
[[nodiscard]] bool build_form_post(const AuthMessage& form, StringView group_select, String* out);
// Percent-encodes `text` as a form value (RFC 3986 unreserved characters stay, space becomes '+').
[[nodiscard]] bool append_form_encoded(String* out, StringView text);
// <config-auth type="logout"> for the session.
[[nodiscard]] bool build_logout(StringView session_token, String* out);

// ---------------------------------------------------------------- the CONNECT answer

enum class RekeyMethod : uint8_t { None, NewTunnel, Ssl };

// The compression of the tunnel's packets: deflate (CSTP only, one stream per direction), LZS and LZ4 ("oc-lz4"; each packet on its own).
enum class Compression : uint8_t { None, Deflate, Lzs, Lz4 };
// Its name in X-*-Content-Encoding ("deflate", "lzs", "oc-lz4"; "identity" for None).
const char* compression_name(Compression compression);
// Which encodings this end offers, a mask.
constexpr uint8_t kOfferDeflate = 1, kOfferLzs = 2, kOfferLz4 = 4;
// The value of X-CSTP-Accept-Encoding / X-DTLS-Accept-Encoding for `offer`, in openconnect's order ("oc-lz4,lzs,deflate").
[[nodiscard]] bool append_accept_encoding(String* out, uint8_t offer);

// What the X-CSTP-* and X-DTLS-* headers of the CONNECT answer say. Times are seconds (0: not given).
struct CstpParameters {
  TunnelAddresses addresses;            // ipv4/prefix, ipv6/prefix, dns, routes (split-include), excluded, domain, mtu
  bool has_ipv4 = false, has_ipv6 = false;
  uint32_t ipv4_includes = 0, ipv6_includes = 0;
  uint32_t mtu = 0, base_mtu = 0;
  uint32_t keepalive = 0, dpd = 0, rekey_time = 0, idle_timeout = 0, session_timeout = 0, disconnected_timeout = 0, lease = 0;
  uint32_t session_timeout_remaining = 0;   // X-CSTP-Session-Timeout-Remaining (a reconnect: what is left of the session)
  bool has_session_remaining = false;       // (it was given: 0 then means none is left)
  RekeyMethod rekey_method = RekeyMethod::None;
  Compression compression = Compression::None;        // X-CSTP-Content-Encoding
  Compression dtls_compression = Compression::None;   // X-DTLS-Content-Encoding
  bool unknown_encoding = false;        // X-CSTP-Content-Encoding names an encoding not known here
  bool unknown_dtls_encoding = false;   // the same for X-DTLS-Content-Encoding (deflate included: it is not for DTLS)
  bool tunnel_all_dns = false;
  // X-CSTP-Client-Bypass-Protocol: true: traffic of a family the server gave no address for goes around the tunnel (false: it is
  // dropped, as the Cisco client does).
  bool client_bypass = false;
  // An X-CSTP-Split-Exclude of 0.0.0.0/32 (or ::/128): the ASA's "local LAN access" is allowed for this group.
  bool local_lan = false;
  bool post_auth_xml = false;           // X-CSTP-Post-Auth-XML came (the profile manifest; logged, not followed)
  // DTLS
  bool dtls = false;                    // the server gave a port and something to identify the session by
  uint8_t session_id[32] = {};
  bool has_session_id = false;
  uint8_t app_id[32] = {};
  uint32_t app_id_length = 0;
  uint16_t dtls_port = 0;
  uint32_t dtls_keepalive = 0, dtls_dpd = 0, dtls_mtu = 0, dtls_rekey_time = 0;
  RekeyMethod dtls_rekey_method = RekeyMethod::None;
  char dtls_cipher[48] = {};            // X-DTLS-CipherSuite or X-DTLS12-CipherSuite as the server named it
  bool dtls12 = false;                  // it came in X-DTLS12-CipherSuite
  uint32_t split_dns_count = 0;
  bool bad_header = false;              // a header of the protocol's whose value did not parse (logged, and the value ignored)
};

// Applies one header of the CONNECT answer. `log` gets a line for what is worth saying (banner, split DNS) — may be null.
void apply_connect_header(StringView name, StringView value, CstpParameters* p, void (*log)(void* context, StringView line), void* context);
// After all headers: routes for the family without split-includes when the other has some (AnyConnect tunnels that family wholly), the
// default route when neither has any, and with client_bypass the family without an address excluded from the tunnel.
void finish_connect_parameters(CstpParameters* p);

// ---------------------------------------------------------------- CSTP framing

constexpr uint32_t kCstpHeader = 8;
enum CstpType : uint8_t { kCstpData = 0, kCstpDpdRequest = 3, kCstpDpdResponse = 4, kCstpDisconnect = 5, kCstpKeepalive = 7,
                          kCstpCompressed = 8, kCstpTerminate = 9 };
// "STF" 1, length (big-endian, of the payload), type, 0.
void write_cstp_header(uint8_t type, uint16_t payload_length, uint8_t out[kCstpHeader]);
// The packet at the front of `stream`: 1 with *type, *payload set and *total the bytes it takes; 0 if it is not all there yet; -1 if
// the stream is not CSTP (bad magic).
int read_cstp_packet(ConstByteView stream, uint8_t* type, ConstByteView* payload, uint64_t* total);

// The deflate compression of CSTP as Cisco and openconnect do it (zlib with windowBits -12, Z_SYNC_FLUSH per packet): one raw deflate
// stream with a 4 KiB window per direction, every packet sync-flushed (ending 00 00 FF FF) and followed by the big-endian Adler-32 of all
// the packets' plaintext so far. Matches reach back into earlier packets both ways.
class CstpDeflate {
 public:
  static constexpr uint32_t kWindow = 4096;
  explicit CstpDeflate(allocators::IAllocator& allocator) : deflater_(allocator, 12), window_(allocator), scratch_(allocator) {}
  void reset();
  // The payload of a COMPRESSED packet for `packet` into `out` (cleared first): the deflate data, then the running checksum. Call commit()
  // if it is sent: the sender may send a packet that does not shrink uncompressed instead, and then neither the stream nor the checksum
  // may count it. False if the packet is too large or memory ran out.
  [[nodiscard]] bool compress(ConstByteView packet, ByteBuffer* out);
  // `out` (from compress() of `packet`) is being sent: the stream and the running checksum count the packet now.
  void commit(ConstByteView packet, ByteBuffer* out);
  // Decompresses a COMPRESSED packet's payload into `out` (cleared first). False if it is corrupt, fails the running Adler-32, or is
  // larger than `max_packet`; the stream cannot go on after that (the connection must be made again).
  [[nodiscard]] bool decompress(ConstByteView payload, ByteBuffer* out, uint32_t max_packet);

 private:
  media::StreamDeflater deflater_;
  ByteBuffer window_, scratch_;     // the last kWindow bytes this direction decompressed
  uint32_t send_adler_ = 1, receive_adler_ = 1;
};

// LZS and LZ4 as AnyConnect uses them, on CSTP and DTLS alike: each packet compressed on its own (LZS: one block ended by its end marker,
// the history reset for every packet; LZ4: one raw block, what LZ4_compress_default() makes), with no checksum. Packets shorter than
// kMinPacket are sent as they are (openconnect's rule). The codecs' tables are made the first time they are needed.
class PacketCompressor {
 public:
  static constexpr uint32_t kMinPacket = 40;
  explicit PacketCompressor(allocators::IAllocator& allocator) : allocator_(allocator) {}
  // `packet` compressed with `kind` (Lzs or Lz4) into `out`. False when it is not worth it - shorter than kMinPacket, it did not shrink - or
  // cannot be done (another kind, too large, no memory): the packet then goes as it is.
  [[nodiscard]] bool compress(Compression kind, ConstByteView packet, ByteBuffer* out);
  // A COMPRESSED packet's payload of `kind` into `out` (cleared first). False if it is corrupt, empty or larger than `max_packet`.
  [[nodiscard]] static bool decompress(Compression kind, ConstByteView payload, ByteBuffer* out, uint32_t max_packet);

 private:
  allocators::IAllocator& allocator_;
  UniquePointer<media::LzsCompressor> lzs_;   // (made on first use: they are large)
  UniquePointer<media::Lz4Compressor> lz4_;
};

// ---------------------------------------------------------------- server certificate pins

// True if `pins` (the servercert setting: one per line) has a pin that `certificate_der` matches. *valid is false if a line is not a pin.
bool server_cert_matches(StringView pins, ConstByteView certificate_der, bool* valid);
// The SubjectPublicKeyInfo inside a DER certificate (for pin-sha256); false if the certificate does not parse that far.
bool certificate_spki(ConstByteView certificate_der, ConstByteView* spki);

// ---------------------------------------------------------------- helpers

// Hex digits (either case) into `out`; returns the byte count, -1 if the text is not hex or too long.
int64_t hex_decode(StringView text, ByteView out);
[[nodiscard]] bool append_hex(String* out, ConstByteView bytes);
// Base64 (RFC 4648, standard alphabet, padded) of `bytes` (HTTP Basic credentials).
[[nodiscard]] bool append_base64(String* out, ConstByteView bytes);

}  // namespace network::vpn::anyconnect
