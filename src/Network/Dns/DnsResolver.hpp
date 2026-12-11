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
#include "Allocators/IAllocator.hpp"
#include "Network/Dns/DnsMessage.hpp"
#include "Network/Dns/DnsServerRules.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Network/INetworkStack.hpp"
#include "ObjectContainer/List.hpp"

namespace network::dns {
enum class ParseResult : uint8_t;  // (Network/Dns/DnsMessage.hpp, private to the resolver)
}  // namespace network::dns

namespace network {

// The default IDnsResolver. Uses the stack's UDP and TCP sockets to reach the
// DNS server in the stack's current configuration, or, for a name under a domain that has servers of its own (split DNS, set by a VPN with
// set_domain_servers()), those servers: tried in turn, one per UDP attempt, and an answer from any of them is taken.
class DnsResolver final : public IDnsResolver {
 public:
  static constexpr uint32_t kMaxCacheEntries = 32;
  static constexpr uint32_t kUdpAttempts = 3;        // tried after 0 s, 1 s and 3 s
  static constexpr uint32_t kTcpTimeoutMs = 5000;
  static constexpr uint32_t kNegativeTtlSeconds = 30;
  static constexpr uint32_t kMaxTtlSeconds = 3600;
  static constexpr uint32_t kMaxSrvRecords = 8;      // an SRV query keeps this many records (the first in priority and weight order)

  DnsResolver(INetworkStack& stack, allocators::IAllocator& allocator)
      : stack_(stack), allocator_(allocator), queries_(allocator), cache_(allocator), domain_servers_(allocator) {}

  SharedPointer<IDnsQuery> query(StringView name) override;
  SharedPointer<IDnsQuery> query_aaaa(StringView name) override;
  SharedPointer<IDnsQuery> query_ptr(const IpAddress& address) override;
  SharedPointer<IDnsQuery> query_srv(StringView name) override;
  void clear_cache() override;
  uint32_t cache_size() const override;
  bool has_domain_server(StringView name) const override { return domain_servers_.covers(name); }

  // Puts per-domain servers in force (empty rules: none), replacing those before; cached answers are dropped. Any thread. False if memory
  // ran out (the rules before stay).
  [[nodiscard]] bool set_domain_servers(const DnsServerRules& rules) { return domain_servers_.publish(rules); }
  uint32_t domain_server_rules() const { return domain_servers_.count(); }

  // Sends, retries and receives for the queries in flight. Called by the stack's poll().
  void poll();

 private:
  struct Query;
  struct CacheEntry {
    uint64_t expires_ms;
    IpAddress address;  // A, AAAA
    uint16_t type;      // A, AAAA or PTR (SRV answers are not cached)
    bool found;         // false: a cached "no such name" or "no such record"
    bool no_such_name;  // (not found: NXDOMAIN rather than NODATA)
    char name[dns::kMaxTextName + 1];  // the name asked for (an ip6.arpa name is 72 characters)
    char host[dns::kMaxTextName + 1];  // PTR: the host name of the answer
  };

  void step(Query& query);
  void finish(Query& query, DnsStatus status);
  // Parses a reply to `query` and takes in what it says (the answer, the cache); the status is left for the caller to set.
  dns::ParseResult take_reply(Query& query, ConstByteView message);
  SharedPointer<IDnsQuery> start(StringView name, uint16_t type);
  void remember(const Query& query, bool found, const IpAddress& address, StringView host, uint32_t ttl_seconds);
  const CacheEntry* lookup(StringView name, uint16_t type);
  bool server(IpAddress* address) const;
  uint32_t random();
  SharedPointer<IUdpSocket> open_random_socket();

  INetworkStack& stack_;
  allocators::IAllocator& allocator_;
  List<SharedPointer<Query>> queries_;
  List<CacheEntry> cache_;
  DnsServerRuleSet domain_servers_;
  uint64_t cache_generation_ = 0;   // the rules' generation the cache was filled under (the stack's lock)
  uint32_t random_state_ = 0x2545F491;
  uint32_t counter_ = 0;
};

}  // namespace network
