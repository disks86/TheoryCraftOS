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

// Split DNS: names under a domain are asked of servers of their own (a VPN's per-domain rules: Fortinet's <split-dns>, IKEv2's
// INTERNAL_DNS_DOMAIN with its servers (RFC 8598), AnyConnect's split-DNS, GlobalProtect's DNS suffixes). The longest domain that a name
// is, or is under, decides: with rules for "example.com" and "lab.example.com", "a.lab.example.com" goes to the second one's servers.
//
// DnsServerRules is the plain table (fixed arrays: copied whole). DnsServerRuleSet publishes one to readers on any core through RCU
// (Kernel/Rcu.hpp): the resolver looks a name up on every query, from the stack's threads and from applications that resolve, while the
// rules change only when a VPN connects or disconnects.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Kernel/Rcu.hpp"
#include "Network/NetworkTypes.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace network {

struct DnsServerRules {
  static constexpr uint32_t kMaxRules = 32, kMaxServers = 4, kMaxDomainBytes = 254;   // (253 characters of dotted text, and its NUL)

  struct Rule {
    char domain[kMaxDomainBytes] = {};   // lower case, with no leading or trailing dot
    uint8_t domain_length = 0;
    uint8_t server_count = 0;
    IpAddress servers[kMaxServers];
    StringView domain_view() const { return StringView(domain, domain_length); }
  };

  Rule rules[kMaxRules];
  uint32_t count = 0;

  // Sends names under `domain` (and `domain` itself) to `servers`. A domain may be written with a leading "*." or "." and a trailing
  // dot, which mean the same. A domain that is here already gets the servers it lacks (up to kMaxServers, the rest left out). False if
  // `domain` is not a valid DNS name, no server is given (unspecified addresses do not count), or kMaxRules are there.
  [[nodiscard]] bool add(StringView domain, ArrayView<const IpAddress> servers);
  // The rule of the longest domain that `name` is or is under (case is ignored, a trailing dot too); null if none.
  const Rule* match(StringView name) const;
  bool empty() const { return count == 0; }
};

// `name` is `domain` or a name under it ("a.corp.example" is under "corp.example"; "xcorp.example" is not). Case and a trailing dot on
// either are ignored; `domain` may start with a dot. False for an empty domain.
bool dns_name_under(StringView name, StringView domain);

class DnsServerRuleSet {
 public:
  explicit DnsServerRuleSet(allocators::IAllocator& allocator) : allocator_(allocator) {}
  ~DnsServerRuleSet();
  DnsServerRuleSet(const DnsServerRuleSet&) = delete;
  DnsServerRuleSet& operator=(const DnsServerRuleSet&) = delete;

  // --- readers: any thread or interrupt handler, without blocking.
  // Copies the servers of the rule that decides for `name` into `out`; returns how many (0: no rule covers the name).
  uint32_t servers_for(StringView name, IpAddress (&out)[DnsServerRules::kMaxServers]) const;
  bool covers(StringView name) const;
  // Rules in force.
  uint32_t count() const;
  // Counts the changes (a cache keyed by name must be dropped when it moves).
  uint64_t generation() const { return __atomic_load_n(&generation_, __ATOMIC_ACQUIRE); }

  // --- writers: threads only (they allocate). Writers wait for each other; readers never wait.
  // Puts `rules` in force (empty rules: none). False if memory ran out; the rules in force are then left as they were.
  [[nodiscard]] bool publish(const DnsServerRules& rules);
  void clear();

 private:
  struct Published;
  struct FreePublished {
    void operator()(Published* p) const;
  };
  struct Published : kernel::RcuObjectBase<Published, FreePublished> {
    DnsServerRules rules;
    allocators::IAllocator* allocator = nullptr;
  };
  class Writer;
  // Makes `next` (null: none) the rules in force and retires the ones it replaces. The caller holds the writers' turn.
  void swap_in(Published* next);

  allocators::IAllocator& allocator_;
  mutable kernel::RcuDomain domain_;
  Published* current_ = nullptr;   // (read with rcu_dereference; written by the writer that holds writing_)
  uint32_t writing_ = 0;
  uint64_t generation_ = 0;
};

}  // namespace network
