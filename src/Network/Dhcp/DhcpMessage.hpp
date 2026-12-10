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

// DHCPv4 messages (RFC 2131) and the options this system reads (RFC 2132 and later), shared by the network stack's DHCP client
// (DhcpClient) and the VPN's DHCPINFORM over a tunnel (Vpn/DhcpInform):
//   - the fixed BOOTP part and the magic cookie, written for a request and read from a reply;
//   - the options walked in order, with option overload (RFC 2131 4.1, option 52: the `file` and `sname` fields hold options too) and
//     with the parts of a long option that comes in several pieces put together again (RFC 3396);
//   - the classless static routes of option 121 (RFC 3442) and Microsoft's option 249, which has the same format ([MS-DHCPE] 2.2.8);
//     the classful static routes of option 33 (RFC 2132 5.8); the domain search list of option 119 (RFC 3397, with RFC 1035 name
//     compression); the domain name of option 15.
// Every reader checks what it is given and refuses a message or an option that runs past its end or does not follow its format.
#pragma once
#include "Network/NetworkTypes.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/StringView.hpp"

namespace network::dhcp {

constexpr uint16_t kServerPort = 67;
constexpr uint16_t kClientPort = 68;
constexpr uint8_t kBootRequest = 1, kBootReply = 2;
constexpr uint32_t kMagicCookie = 0x63825363;
constexpr uint32_t kFixedSize = 240;      // the BOOTP header (236 bytes) and the magic cookie
constexpr uint32_t kMinimumMessage = 300; // BOOTP relays and servers expect at least this much (RFC 1542 2.1)
constexpr uint32_t kSnameOffset = 44, kSnameSize = 64, kFileOffset = 108, kFileSize = 128;

// Option 53's values (RFC 2132 9.6).
enum MessageType : uint8_t {
  kDiscover = 1, kOffer = 2, kRequest = 3, kDecline = 4, kAck = 5, kNak = 6, kRelease = 7, kInform = 8,
};

// The option codes this system writes or reads.
enum Option : uint8_t {
  kOptionPad = 0, kOptionSubnetMask = 1, kOptionRouter = 3, kOptionDns = 6, kOptionHostName = 12, kOptionDomainName = 15,
  kOptionPerformRouterDiscovery = 31, kOptionStaticRoutes = 33, kOptionVendorSpecific = 43, kOptionNetbiosNameServer = 44,
  kOptionNetbiosNodeType = 46, kOptionNetbiosScope = 47, kOptionRequestedAddress = 50, kOptionLeaseTime = 51, kOptionOverload = 52,
  kOptionMessageType = 53, kOptionServerId = 54, kOptionParameterRequest = 55, kOptionMaxMessageSize = 57, kOptionRenewalTime = 58,
  kOptionVendorClass = 60, kOptionClientId = 61, kOptionDomainSearch = 119, kOptionClasslessRoutes = 121,
  kOptionMsClasslessRoutes = 249, kOptionEnd = 255,
};

// ---- writing a request

struct RequestHeader {
  uint32_t xid = 0;
  uint16_t seconds = 0;            // since the client began this exchange
  uint16_t flags = 0;              // 0x8000: answer by broadcast
  Ipv4Address ciaddr = kAnyAddress;// the client's address, when it has one (RENEWING, INFORM)
  uint8_t htype = 1;               // hardware type (1 Ethernet; Windows' RAS adapters use 8)
  ConstByteView chaddr;            // the hardware address, at most 16 bytes (its length is hlen)
};

// Writes the fixed part and the magic cookie (kFixedSize bytes). False if `out` has no room or chaddr is longer than 16 bytes.
[[nodiscard]] bool write_request_header(ByteWriter& out, const RequestHeader& header);
// One option (code, length, value). A value of more than 255 bytes is cut into several options of the same code (RFC 3396).
void write_option(ByteWriter& out, uint8_t code, ConstByteView value);
// The End option, then zeros up to kMinimumMessage bytes.
void finish_message(ByteWriter& out);

// ---- reading a reply

struct ReplyHeader {
  uint8_t op = 0, htype = 0, hlen = 0;
  uint32_t xid = 0;
  Ipv4Address ciaddr = kAnyAddress, yiaddr = kAnyAddress, siaddr = kAnyAddress, giaddr = kAnyAddress;
  uint8_t chaddr[16] = {};
  // The hardware address in chaddr is `hardware` (its first hlen bytes; hlen at most 16).
  bool chaddr_is(ConstByteView hardware) const;
};

// Reads the fixed part. False if the message is shorter than kFixedSize or the magic cookie is not there.
[[nodiscard]] bool read_reply_header(ConstByteView message, ReplyHeader* header);

// One option as it stands in the message: `order` counts the options from 0 in the order they are read (the options field, then `file`
// when overloaded, then `sname`), so that of two options the later one can be told.
struct OptionRef {
  uint8_t code = 0;
  ConstByteView value;
  uint32_t order = 0;
};

// Calls visit(const OptionRef&) for every option of a message read by read_reply_header() (pads and End left out), in order, following
// option 52 into `file` and `sname`. Returns false if an area's options are malformed (an option whose length runs past the area, or a
// message shorter than kFixedSize); the options before the fault have been visited. (An area may end without End: servers cut the
// message after its last option.) visit returns false to stop early (for_each_option then returns
// true).
template <class Visit>
bool for_each_option(ConstByteView message, Visit&& visit);

// The value of option `code`, every piece of it in order put together (RFC 3396), into `out` (its first *length bytes). *present tells
// whether the option is there at all, *last_order the order of its last piece. False if the message's options are malformed or the
// value does not fit `out`.
[[nodiscard]] bool gather_option(ConstByteView message, uint8_t code, ByteView out, uint32_t* length, bool* present, uint32_t* last_order);

// A route from option 121, 249 (classless: RFC 3442) or 33 (classful: RFC 2132 5.8). `router` 0.0.0.0 means the destination is on the
// link (RFC 3442: a route with no next hop). A destination of length 0 is a default route.
struct StaticRoute {
  IpPrefix destination;   // IPv4, host bits cleared
  Ipv4Address router = kAnyAddress;
};

// Decodes the value of option 121 or 249: destination descriptors (a width of 0 to 32 bits, then the ceil(width / 8) significant octets
// of the network) each followed by a 4-byte router. Up to out.size() routes go to `out` (*count of them); routes past that are counted in
// *dropped. False, with nothing to use, if the value is empty, a width is over 32, or a route is cut short ([MS-DHCPE] 3.1.5.2: the whole
// option is then invalid). Bits of a significant octet past the width are cleared.
[[nodiscard]] bool parse_classless_routes(ConstByteView value, ArrayView<StaticRoute> out, uint32_t* count, uint32_t* dropped);
// Writes routes in the format of option 121 and 249 (for servers and tests). False if `out` has no room.
[[nodiscard]] bool write_classless_routes(ArrayView<const StaticRoute> routes, ByteWriter& out);

// Decodes the value of option 33: (destination, router) pairs of 4 bytes each. The destination's mask is its address class's (A /8, B /16,
// C /24); a destination with bits set past that mask is a host route (/32). 0.0.0.0 (RFC 2132: not a legal destination) and class D and
// E destinations are left out (counted in *dropped, as are routes past out.size()). False if the length is not a non-zero multiple of 8.
[[nodiscard]] bool parse_static_routes(ConstByteView value, ArrayView<StaticRoute> out, uint32_t* count, uint32_t* dropped);

// Decodes option 119's value (RFC 3397): a list of domain names in DNS wire format, each possibly ending in a compression pointer to an
// earlier name of the same list (offsets count from the start of the whole value, RFC 3397 2). The names, in dotted form without the
// root's dot, go one after another into `out`, each ended by a zero byte (*used bytes). False if the value is malformed: a label running
// past the end, a pointer forward or to itself (loops), a name longer than 255 bytes, a reserved label type, or no room in `out`.
[[nodiscard]] bool parse_domain_search(ConstByteView value, ArrayView<char> out, uint32_t* used);
// Writes names ("corp.example") as option 119's value, without compression. False if a label is empty or over 63 bytes, or no room.
[[nodiscard]] bool write_domain_search(ArrayView<const StringView> names, ByteWriter& out);

// Option 15's value as a name: NUL bytes at its end left out (Windows' DHCP servers end the name with one). False if what is left is
// empty, longer than 255 bytes, or has a NUL, a space or a control character inside.
[[nodiscard]] bool parse_domain_name(ConstByteView value, StringView* name);

// ---- implementation of the template

namespace detail {
// Walks one area of options. Returns false if it is malformed; *stop when visit asked to stop; *overload is set from option 52 (read in
// the options field only).
template <class Visit>
bool walk_area(ConstByteView area, bool main_field, Visit& visit, uint32_t* order, bool* stop, uint8_t* overload) {
  ByteReader in(area);
  while (!in.at_end()) {
    const uint8_t code = in.u8();
    if (code == kOptionEnd) return true;
    if (code == kOptionPad) continue;
    const uint8_t size = in.u8();
    const ConstByteView value = in.take(size);
    if (!in.ok()) [[unlikely]] return false;   // an option that runs past its area
    if (main_field && code == kOptionOverload && size == 1) *overload = value[0];
    OptionRef ref;
    ref.code = code;
    ref.value = value;
    ref.order = (*order)++;
    if (!visit(static_cast<const OptionRef&>(ref))) {
      *stop = true;
      return true;
    }
  }
  // (The options field may simply end: a message cut at the end of its last option is common. `file` and `sname` are fixed fields,
  // which an overloaded message fills with options ended by End or padding to the end; reaching their end is fine too.)
  return true;
}
}  // namespace detail

template <class Visit>
bool for_each_option(ConstByteView message, Visit&& visit) {
  if (message.size() < kFixedSize) [[unlikely]] return false;
  uint32_t order = 0;
  bool stop = false;
  uint8_t overload = 0;
  if (!detail::walk_area(message.subview(kFixedSize), true, visit, &order, &stop, &overload)) [[unlikely]] return false;
  if (stop) return true;
  // RFC 2131 4.1: with option 52, `file` (1), `sname` (2) or both (3) hold options, read after the options field: `file` first.
  if (overload & 1) {
    if (!detail::walk_area(message.subview(kFileOffset, kFileSize), false, visit, &order, &stop, &overload)) [[unlikely]] return false;
    if (stop) return true;
  }
  if (overload & 2) {
    if (!detail::walk_area(message.subview(kSnameOffset, kSnameSize), false, visit, &order, &stop, &overload)) [[unlikely]] return false;
  }
  return true;
}

}  // namespace network::dhcp
