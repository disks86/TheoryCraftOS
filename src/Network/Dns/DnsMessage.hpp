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

// DNS wire format helpers (RFC 1035): host-name encoding with compression
// pointers, and building / parsing the one kind of message the resolver uses -
// a recursive A, AAAA, PTR or SRV question and its answer. Private to Network/Dns/.
#pragma once
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/NetworkTypes.hpp"
#include "Utility/StringView.hpp"

namespace network::dns {

constexpr uint16_t kTypeA = 1, kTypeCname = 5, kTypePtr = 12, kTypeAaaa = 28, kTypeSrv = 33, kClassIn = 1;
constexpr uint32_t kHeaderSize = 12;
constexpr uint32_t kMaxName = 255;       // longest encoded name, including the length bytes
constexpr uint32_t kMaxTextName = 253;   // longest name as dotted text

// Writes `name` (dotted text) as length-prefixed labels ending in a zero byte.
// Returns the bytes written, or 0 if the name is invalid or does not fit.
uint32_t encode_name(StringView name, ByteView out);

// A question: 12-byte header (recursion desired) and one A/IN question for
// `name`. Returns the message length, 0 on error.
uint32_t build_query(uint16_t id, StringView name, ByteView out, uint16_t type = kTypeA);

enum class ParseResult : uint8_t {
  Answer,       // a record of the type asked for was found: fields below are set
  NoSuchName,   // NXDOMAIN
  NoAddress,    // the name exists but has no record of the type asked for (NODATA)
  ServerError,  // the server reported an error (SERVFAIL, REFUSED, ...)
  Truncated,    // the TC bit is set: ask again over TCP
  Invalid,      // not an answer to our question (wrong ID/name, malformed, ...)
};

struct Answer {
  IpAddress address;  // IPv4 for an A question, IPv6 for AAAA
  uint32_t ttl;  // seconds, the smallest TTL along the CNAME chain
  // A PTR question's answer (RFC 1035 3.3.12): the host name the record points to, as dotted text without the trailing dot, NUL-terminated.
  char host[kMaxTextName + 2];
};

// Checks that `message` answers the question (id, `name`) and extracts the
// address (A, AAAA) or the host name (PTR). CNAME chains (for PTR also RFC 2317's classless delegation, which is one) and name
// compression are handled. A PTR record whose target is not a host name (a label holding a dot, a space, a control or non-ASCII byte, as
// glibc's res_hnok refuses them) is passed over, so that a later valid one, or NoAddress, is the answer.
ParseResult parse_response(ConstByteView message, uint16_t id, StringView name, Answer* answer, uint16_t type = kTypeA);

// Whether `name` (dotted text) is fit to hand a program as a host name: printable ASCII other than space in every label, no empty label.
bool is_host_name(StringView name);
// Checks that `message` answers the SRV question (id, `name`) and extracts its SRV records (RFC 2782) into `out`, in the order the message
// has them; records past out.size() are dropped. *count is how many were written, *ttl the smallest TTL along the CNAME chain and the
// records. CNAME chains (in any order in the answer section) and name compression (also inside the targets) are handled. Answer when at
// least one record was found; NoAddress when the name has none, or only records with the target "." ("service not available here").
ParseResult parse_srv_response(ConstByteView message, uint16_t id, StringView name, ArrayView<SrvRecord> out, uint32_t* count, uint32_t* ttl);

// Case-insensitive comparison of two host names given as text (a trailing dot is ignored).
bool names_equal(StringView a, StringView b);

}  // namespace network::dns
