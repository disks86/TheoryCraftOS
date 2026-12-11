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

#pragma once
#include "Network/NetworkTypes.hpp"
#include "Utility/StringView.hpp"
#include "Utility/SharedPointer.hpp"

namespace network {

enum class DnsStatus : uint8_t {
  Pending,   // waiting for the server
  Resolved,  // address() holds the answer
  NotFound,  // the name does not exist, or has no record of the type asked for (no IPv4 address; for a reverse lookup no PTR record)
  Failed,    // no answer (no server configured, timeout) or the server reported an error
};

const char* dns_status_name(DnsStatus status);

// One SRV record (RFC 2782): a server that offers a service, and in which order clients try it. Lower priorities are tried first; among
// servers of one priority, the weight shares out the load (higher: chosen more often).
struct SrvRecord {
  uint16_t priority;
  uint16_t weight;
  uint16_t port;
  char target[254];  // the server's host name as dotted text, no trailing dot, zero-terminated

  StringView target_view() const { return StringView(target); }
};

// One lookup in progress or finished.
class IDnsQuery {
 public:
  virtual DnsStatus status() const = 0;
  // The first IPv4 address of the name; valid when status() is Resolved (0.0.0.0 for an AAAA query).
  virtual Ipv4Address address() const = 0;
  // The address of either version (an AAAA query's IPv6 address).
  virtual IpAddress ip_address() const { return IpAddress(address()); }
  // How many seconds the answer may be cached (as the server stated it).
  virtual uint32_t ttl_seconds() const = 0;
  // When status() is NotFound: true if the name does not exist (NXDOMAIN), false if it exists without a record of the type asked for (NODATA).
  virtual bool no_such_name() const { return false; }
  // A reverse lookup's answer (query_ptr()): the host name the address's PTR record names, dotted, without the trailing dot, copied into
  // `out` with a terminating zero. Returns its length; 0 if the query is not a resolved reverse lookup, or `out` is too small (256 bytes
  // always suffice).
  virtual uint32_t host_name(ArrayView<char> out) const {
    (void)out;
    return 0;
  }
  // An SRV query's records (valid when status() is Resolved): copies as many as fit `out`, sorted by priority (ascending) and, within a
  // priority, by weight (descending). Returns how many were copied; 0 for other queries.
  virtual uint32_t srv_records(ArrayView<SrvRecord> out) const {
    (void)out;
    return 0;
  }

 protected:
  IDnsQuery() = default;
  ~IDnsQuery() = default;
};

// A DNS client (RFC 1035): turns host names into IPv4 addresses by asking the
// DNS server the network configuration names (usually learned through DHCP).
//
//   - Queries go out over UDP and are retried; a server that answers "truncated"
//     is asked again over TCP.
//   - CNAME chains in the answer are followed.
//   - Answers are checked against the question and the random query ID before
//     they are believed, and arrive on a random source port. (The randomness
//     comes from the clock and a counter: enough to stop accidents and blind
//     guesses by a casual attacker, not a cryptographic defence.)
//   - Results, including "no such name", are cached for as long as their TTL.
//   - Dotted-quad text ("10.0.2.2") is accepted and resolves to itself.
//
// Reverse lookups (query_ptr()) ask for the PTR record of the address's name under in-addr.arpa (RFC 1035 3.5) or ip6.arpa (RFC 3596 2.5),
// following CNAMEs (RFC 2317's classless in-addr.arpa delegation), cached and sent to split-DNS servers by that name as forward lookups are.
//
// Driven by the network stack's poll(). AAAA records are asked for by query_aaaa(); the server is the IPv4 one the configuration names,
// else the IPv6 one a router advertisement named (RDNSS).
class IDnsResolver {
 public:
  // Starts looking up `name`, or returns a finished query at once if the answer
  // is cached or `name` is an address. Null if memory ran out or the name is
  // not a valid host name (longer than 253 characters, a label over 63, empty
  // labels, ...).
  virtual SharedPointer<IDnsQuery> query(StringView name) = 0;
  // The same for the name's IPv6 address (AAAA records; IPv6 text resolves to itself). Null where there is no IPv6.
  virtual SharedPointer<IDnsQuery> query_aaaa(StringView name) {
    (void)name;
    return SharedPointer<IDnsQuery>();
  }

  // A reverse lookup: the PTR record of `address` (an IPv4-mapped IPv6 address, ::ffff:a.b.c.d, is looked up as the IPv4 address, as
  // glibc and Windows do). The answer is the query's host_name(). Null if memory ran out, or where there are no reverse lookups.
  virtual SharedPointer<IDnsQuery> query_ptr(const IpAddress& address) {
    (void)address;
    return SharedPointer<IDnsQuery>();
  }

  // The name's SRV records (RFC 2782; `name` is a service name such as "_kerberos._tcp.corp.example.com"). Resolved when the
  // name has at least one usable record (srv_records()); NotFound when it has none, or says the service is not offered there (the single
  // record with target "."). Answers are not cached. Null where there is no DNS.
  virtual SharedPointer<IDnsQuery> query_srv(StringView name) {
    (void)name;
    return SharedPointer<IDnsQuery>();
  }

  // Whether `name` is under a domain that has DNS servers of its own here (split DNS: a VPN's per-domain rules), so that this resolver
  // can answer it even when the configuration names no server.
  virtual bool has_domain_server(StringView name) const {
    (void)name;
    return false;
  }

  // Throws away every cached result.
  virtual void clear_cache() = 0;
  // Cached results currently held (including negative ones).
  virtual uint32_t cache_size() const = 0;

 protected:
  IDnsResolver() = default;
  ~IDnsResolver() = default;
};

// Parses "a.b.c.d" into an address. False for anything else.
bool parse_ipv4(StringView text, Ipv4Address* address);
// Parses IPv6 text (RFC 4291 2.2: eight groups of up to four hex digits, one "::" for a run of zero groups, an IPv4 address in the last
// 32 bits). No zone index, no brackets. False for anything else.
bool parse_ipv6(StringView text, Ipv6Address* address);
// Writes the RFC 5952 form (lowercase, the longest run of two or more zero groups as "::") with a terminating zero; needs 40 bytes.
// Returns the length, 0 if `out` is too small.
uint32_t format_ipv6(const Ipv6Address& address, ArrayView<char> out);
// The name a reverse lookup asks for (with a terminating zero, no trailing dot): "d.c.b.a.in-addr.arpa" for IPv4 a.b.c.d (RFC 1035 3.5),
// and for IPv6 its 32 nibbles in reverse order under "ip6.arpa" (RFC 3596 2.5), lowercase. An IPv4-mapped IPv6 address gives its IPv4
// address's name. Needs 74 bytes; returns the length, 0 if `out` is too small.
uint32_t reverse_lookup_name(const IpAddress& address, ArrayView<char> out);
// The address an IPv4-mapped IPv6 address (::ffff:a.b.c.d) stands for; any other address as it is.
IpAddress unmapped_address(const IpAddress& address);

}  // namespace network
