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
  explicit FormOption(allocators::IAllocator& a) : value(a), label(a) {}
  String value, label;
  bool selected = false;
};

struct FormField {
  explicit FormField(allocators::IAllocator& a) : name(a), label(a), value(a), options(a) {}
  FieldType type = FieldType::Other;
  String name, label, value;   // value: a hidden field's, or the answer to send
  List<UniquePointer<FormOption>> options;    // a select's
};

// What the server answered to an aggregate-auth request.
struct AuthMessage {
  explicit AuthMessage(allocators::IAllocator& a)
      : type(a), auth_id(a), title(a), message(a), error(a), banner(a), opaque(a), session_token(a), session_id(a), fields(a) {}
  String type;            // config-auth type="...": "auth-request", "complete", ...
  String auth_id;         // <auth id="..."> : "main", "challenge", "success", "failure", ...
  String title, message, error, banner;
  String opaque;          // the <opaque ...>...</opaque> element as the server sent it (sent back unchanged)
  String session_token, session_id;
  List<UniquePointer<FormField>> fields;
  bool has_auth = false;
  bool client_cert_request = false;
  bool multiple_cert = false;   // the server wants the ASA "multiple certificate" signature exchange
  bool success() const;         // type "complete" or <auth id="success">
};

// Reads a <config-auth> document. False if it is not one (an HTML login page, garbage) or memory ran out.
[[nodiscard]] bool parse_auth_message(StringView xml, AuthMessage* out);

struct ClientIdentity {
  StringView version;     // "v9.12"
  StringView platform;    // "linux-64", "win", ...
};

// <config-auth type="init">: `group_access` is the URL the user connects to, `group_select` the group chosen ("" none), `cert_fail`
// tells the server this end has no certificate to give.
[[nodiscard]] bool build_init_request(const ClientIdentity& client, StringView group_access, StringView group_select, bool cert_fail,
                                      String* out);
// <config-auth type="auth-reply"> answering `form` with each field's value (a select called group_list goes in <group-select>).
[[nodiscard]] bool build_auth_reply(const ClientIdentity& client, const AuthMessage& form, StringView group_select, String* out);
// <config-auth type="logout"> for the session.
[[nodiscard]] bool build_logout(StringView session_token, String* out);

// ---------------------------------------------------------------- the CONNECT answer

enum class RekeyMethod : uint8_t { None, NewTunnel, Ssl };

// What the X-CSTP-* and X-DTLS-* headers of the CONNECT answer say. Times are seconds (0: not given).
struct CstpParameters {
  TunnelAddresses addresses;            // ipv4/prefix, ipv6/prefix, dns, routes (split-include), excluded, domain, mtu
  bool has_ipv4 = false, has_ipv6 = false;
  uint32_t ipv4_includes = 0, ipv6_includes = 0;
  uint32_t mtu = 0, base_mtu = 0;
  uint32_t keepalive = 0, dpd = 0, rekey_time = 0, idle_timeout = 0, session_timeout = 0, disconnected_timeout = 0, lease = 0;
  RekeyMethod rekey_method = RekeyMethod::None;
  bool deflate = false;                 // X-CSTP-Content-Encoding: deflate
  bool unknown_encoding = false;        // an encoding this end did not offer
  bool tunnel_all_dns = false;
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
// After all headers: routes for the family without split-includes when the other has some (AnyConnect tunnels that family wholly), and
// the default route when neither has any.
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

// The deflate compression of CSTP as Cisco and openconnect do it: raw deflate with a 4 KiB window shared by all the packets of one
// direction, each packet sync-flushed (ending 00 00 FF FF) and followed by the big-endian Adler-32 of all the packets' plaintext so far.
class CstpDeflate {
 public:
  static constexpr uint32_t kWindow = 4096;
  explicit CstpDeflate(allocators::IAllocator& allocator) : allocator_(allocator), window_(allocator), scratch_(allocator) {}
  void reset();
  // The payload of a COMPRESSED packet for `packet` into `out` (cleared first): the deflate data, then the running checksum. Packets are
  // compressed on their own (no match reaches into earlier ones, which the format allows). Call commit() if it is sent: the sender may
  // send a packet that does not shrink uncompressed instead, and the checksum must then not count it. False if memory ran out.
  [[nodiscard]] bool compress(ConstByteView packet, ByteBuffer* out);
  // `out` (from compress() of `packet`) is being sent: the running checksum counts the packet now.
  void commit(ConstByteView packet, ByteBuffer* out);
  // Decompresses a COMPRESSED packet's payload into `out` (cleared first). False if it is corrupt, fails the running Adler-32, or is
  // larger than `max_packet`; the stream cannot go on after that (the connection must be made again).
  [[nodiscard]] bool decompress(ConstByteView payload, ByteBuffer* out, uint32_t max_packet);

 private:
  allocators::IAllocator& allocator_;
  ByteBuffer window_, scratch_;     // the last kWindow bytes this direction decompressed
  uint32_t send_adler_ = 1, receive_adler_ = 1;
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

}  // namespace network::vpn::anyconnect
