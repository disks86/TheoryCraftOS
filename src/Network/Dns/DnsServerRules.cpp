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
#include "Network/Dns/DnsServerRules.hpp"
#include <new>
#include "Kernel/Interrupts.hpp"
#include "Network/Dns/DnsMessage.hpp"

namespace network {

namespace {

// `text` without a leading "*." or dots and without trailing dots.
StringView bare_domain(StringView text) {
  text = text.trimmed();
  if (text.starts_with("*.")) text = text.without_prefix(2);
  while (text.starts_with('.')) text = text.without_prefix(1);
  while (text.ends_with('.')) text = text.without_suffix(1);
  return text;
}

}  // namespace

bool dns_name_under(StringView name, StringView domain) {
  while (name.ends_with('.')) name = name.without_suffix(1);
  domain = bare_domain(domain);
  if (domain.empty() || name.size() < domain.size()) return false;
  if (!name.last(domain.size()).equals_ignore_case(domain)) return false;
  return name.size() == domain.size() || name[name.size() - domain.size() - 1] == '.';
}

bool DnsServerRules::add(StringView text, ArrayView<const IpAddress> servers) {
  const StringView domain = bare_domain(text);
  uint8_t encoded[dns::kMaxName + 1];
  if (domain.empty() || domain.size() >= kMaxDomainBytes || dns::encode_name(domain, ByteView(encoded)) == 0) [[unlikely]] return false;
  // (a name a rule can be given in: no blanks, control characters or list separators, which would only ever come from a damaged list)
  for (char c : domain)
    if (static_cast<uint8_t>(c) <= 0x20 || c == 0x7F || c == ',' || c == ';') [[unlikely]] return false;
  bool any = false;
  for (const IpAddress& s : servers) any |= !s.is_unspecified();
  if (!any) [[unlikely]] return false;
  Rule* rule = nullptr;
  for (uint32_t i = 0; i < count; ++i)
    if (rules[i].domain_view().equals_ignore_case(domain)) rule = &rules[i];
  if (!rule) {
    if (count >= kMaxRules) [[unlikely]] return false;
    rule = &rules[count++];
    *rule = Rule{};
    for (uint64_t i = 0; i < domain.size(); ++i) {
      const char c = domain[i];
      rule->domain[i] = static_cast<char>(c + (static_cast<uint8_t>(c - 'A') < 26) * ('a' - 'A'));   // (ASCII lower case)
    }
    rule->domain_length = static_cast<uint8_t>(domain.size());
  }
  for (const IpAddress& s : servers) {
    if (s.is_unspecified()) continue;
    bool there = false;
    for (uint32_t k = 0; k < rule->server_count; ++k) there |= rule->servers[k] == s;
    if (!there && rule->server_count < kMaxServers) rule->servers[rule->server_count++] = s;
  }
  return true;
}

const DnsServerRules::Rule* DnsServerRules::match(StringView name) const {
  const Rule* best = nullptr;
  for (uint32_t i = 0; i < count && i < kMaxRules; ++i) {
    const Rule& r = rules[i];
    if ((!best || r.domain_length > best->domain_length) && dns_name_under(name, r.domain_view())) best = &r;
  }
  return best;
}

// --- the published set

// Holds the writers' turn for a scope. Not a SpinLock: a writer allocates and copies while it holds it, with interrupts on.
class DnsServerRuleSet::Writer {
 public:
  explicit Writer(DnsServerRuleSet& owner) : owner_(owner) {
    while (__atomic_exchange_n(&owner_.writing_, 1, __ATOMIC_ACQUIRE)) {
      while (__atomic_load_n(&owner_.writing_, __ATOMIC_RELAXED)) kernel::cpu_relax();
    }
  }
  ~Writer() { __atomic_store_n(&owner_.writing_, 0, __ATOMIC_RELEASE); }
  Writer(const Writer&) = delete;
  Writer& operator=(const Writer&) = delete;

 private:
  DnsServerRuleSet& owner_;
};

void DnsServerRuleSet::FreePublished::operator()(Published* p) const {
  allocators::IAllocator* allocator = p->allocator;
  p->~Published();
  allocator->deallocate(p);
}

DnsServerRuleSet::~DnsServerRuleSet() {
  if (Published* last = current_) {
    kernel::rcu_assign_pointer(&current_, static_cast<Published*>(nullptr));
    last->retire(FreePublished{}, domain_);
  }
  domain_.barrier();   // (every retired copy is freed before the domain and the allocator its deleter uses go away)
}

void DnsServerRuleSet::swap_in(Published* next) {
  Published* old = current_;
  kernel::rcu_assign_pointer(&current_, next);
  __atomic_add_fetch(&generation_, 1, __ATOMIC_ACQ_REL);
  if (old) old->retire(FreePublished{}, domain_);
  (void)domain_.poll();   // (frees what no reader can still see; never waits)
}

bool DnsServerRuleSet::publish(const DnsServerRules& rules) {
  Writer writer(*this);
  if (rules.empty()) {
    swap_in(nullptr);
    return true;
  }
  // (placement new into allocator memory: RCU ends the copy's life after the grace period, not an owner - see FreePublished)
  void* memory = allocators::allocate_object<Published>(allocator_);
  if (!memory) [[unlikely]] return false;
  Published* next = new (memory) Published();
  next->rules = rules;
  next->allocator = &allocator_;
  swap_in(next);
  return true;
}

void DnsServerRuleSet::clear() {
  Writer writer(*this);
  if (current_) swap_in(nullptr);
}

uint32_t DnsServerRuleSet::servers_for(StringView name, IpAddress (&out)[DnsServerRules::kMaxServers]) const {
  kernel::RcuReader reader(domain_);
  const Published* p = kernel::rcu_dereference(&current_);
  if (!p) return 0;
  const DnsServerRules::Rule* rule = p->rules.match(name);
  if (!rule) return 0;
  const uint32_t n = rule->server_count < DnsServerRules::kMaxServers ? rule->server_count : DnsServerRules::kMaxServers;
  for (uint32_t i = 0; i < n; ++i) out[i] = rule->servers[i];
  return n;
}

bool DnsServerRuleSet::covers(StringView name) const {
  kernel::RcuReader reader(domain_);
  const Published* p = kernel::rcu_dereference(&current_);
  return p && p->rules.match(name) != nullptr;
}

uint32_t DnsServerRuleSet::count() const {
  kernel::RcuReader reader(domain_);
  const Published* p = kernel::rcu_dereference(&current_);
  return p ? p->rules.count : 0;
}

}  // namespace network
