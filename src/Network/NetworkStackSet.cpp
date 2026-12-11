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

#include "Network/NetworkStackSet.hpp"
#include "Kernel/Thread.hpp"

namespace network {

namespace {
NetworkStackSet* g_system_stacks = nullptr;
}  // namespace

NetworkStackSet* system_network_stacks() { return g_system_stacks; }
void set_system_network_stacks(NetworkStackSet* stacks) { g_system_stacks = stacks; }

bool NetworkStackSet::add(hardware::INetworkInterface& nic, StackKind kind) {
  kernel::ScopedMutex guard(add_mutex_);
  const uint32_t index = count();
  if (index >= kMaxStacks) [[unlikely]] return false;
  UniquePointer<NetworkStack> stack = UniquePointer<NetworkStack>::make(allocator_, nic, clock_, allocator_);
  if (!stack || !stack->initialize()) [[unlikely]] return false;
  if (nic.wireless() || nic.link_comes_and_goes()) stack->set_dhcp_follows_link(true);       // the link of a Wi-Fi adapter is the connection: addresses come and go with it
  if (nic.direct_link()) stack->set_link_local_fallback(true);
  if (kind == StackKind::Tunnel) stack->set_manual_ipv6(true);   // (a tunnel's IPv6 address is the one the VPN server gives: VpnManager sets it)
  // A worker per receive queue, chained so that the interface's interrupt wakes them all.
  const uint32_t queues = stack->receive_queues();
  const uint64_t first_index = workers_.count();
  Worker* previous = nullptr;
  for (uint32_t q = 0; q < queues; ++q) {
    UniquePointer<Worker> worker = UniquePointer<Worker>::make(allocator_);
    if (!worker) [[unlikely]] {
      while (workers_.count() > first_index) workers_.remove_at(workers_.count() - 1);
      return false;
    }
    worker->set = this;
    worker->stack = stack.get();
    worker->queue = q;
    Worker* raw = worker.get();
    if (!workers_.push_back(util::move(worker))) [[unlikely]] {
      while (workers_.count() > first_index) workers_.remove_at(workers_.count() - 1);
      return false;
    }
    if (previous) previous->next = raw;
    previous = raw;
  }
  Worker* control = workers_[first_index].get();
  NetworkStack::ServiceHooks hooks;
  hooks.wake = &NetworkStackSet::on_activity;
  hooks.progress = &NetworkStackSet::on_progress;
  hooks.context = control;
  stack->set_service_hooks(hooks);
  NetworkStack* raw_stack = stack.get();
  if (!owned_.push_back(util::move(stack))) [[unlikely]] {
    while (workers_.count() > first_index) workers_.remove_at(workers_.count() - 1);
    return false;
  }
  // Published: from here on everyone may see it (the slot before the count, so that a reader that sees the count sees the stack).
  kinds_[index] = kind;
  __atomic_store_n(&slots_[index], raw_stack, __ATOMIC_RELEASE);
  __atomic_store_n(&count_, index + 1, __ATOMIC_RELEASE);
  nic.enable_interrupts(&NetworkStackSet::on_interrupt, control);  // (an interface that cannot stays polled)
  // Added while the service runs: its workers start now (all or none, as start_service()).
  if (service_) {
    for (uint64_t w = first_index; w < workers_.count(); ++w) {
      workers_[w]->thread = kernel::spawn(service_main, workers_[w].get(), "network");
      if (!workers_[w]->thread) [[unlikely]] break;   // (the queues left without a thread are polled by whoever waits on the stack)
    }
  }
  return true;
}

int32_t NetworkStackSet::index_of(const INetworkStack* stack) const {
  const uint32_t n = count();
  for (uint32_t i = 0; i < n; ++i)
    if (at(i) == stack) return static_cast<int32_t>(i);
  return -1;
}

void NetworkStackSet::on_activity(void* worker) { static_cast<Worker*>(worker)->activity.set(); }

void NetworkStackSet::on_interrupt(void* first_worker) {
  for (Worker* w = static_cast<Worker*>(first_worker); w; w = w->next) w->activity.set();
}

void NetworkStackSet::on_progress(void* worker) {
  NetworkStackSet* set = static_cast<Worker*>(worker)->set;
  __atomic_add_fetch(&set->progress_, 1, __ATOMIC_ACQ_REL);
  kernel::ScopedMutex guard(set->progress_mutex_);   // (taken so that a waiter between its check and its wait still gets the notification)
  set->progress_cv_.notify_all();
}

void NetworkStackSet::notify_progress() {
  __atomic_add_fetch(&progress_, 1, __ATOMIC_ACQ_REL);
  kernel::ScopedMutex guard(progress_mutex_);
  progress_cv_.notify_all();
}

bool NetworkStackSet::wait_for_progress(uint64_t seen, uint64_t timeout_us) {
  if (timeout_us == 0) return true;   // (0 is "forever" to the condition variable: never that here)
  kernel::ScopedMutex guard(progress_mutex_);
  if (progress() == seen) progress_cv_.wait(progress_mutex_, timeout_us);
  return true;
}

bool NetworkStackSet::add_owned(UniquePointer<hardware::INetworkInterface>&& nic, StackKind kind) {
  if (!nic) [[unlikely]] return false;
  hardware::INetworkInterface* raw = nic.get();
  {
    kernel::ScopedMutex guard(add_mutex_);
    if (!owned_interfaces_.push_back(util::move(nic))) [[unlikely]] return false;
  }
  if (add(*raw, kind)) return true;
  // (not added: it goes back to the caller)
  kernel::ScopedMutex guard(add_mutex_);
  for (uint64_t i = owned_interfaces_.count(); i-- > 0;)
    if (owned_interfaces_[i].get() == raw) {
      nic = util::move(owned_interfaces_[i]);
      static_cast<void>(owned_interfaces_.remove_at(i));
      break;
    }
  return false;
}

void NetworkStackSet::clear() {
  stop_service();
  kernel::ScopedMutex guard(add_mutex_);
  for (UniquePointer<NetworkStack>& stack : owned_) {
    stack->interface().disable_interrupts();
    stack->set_service_hooks(NetworkStack::ServiceHooks{});
  }
  __atomic_store_n(&count_, 0u, __ATOMIC_RELEASE);
  for (NetworkStack*& slot : slots_) __atomic_store_n(&slot, static_cast<NetworkStack*>(nullptr), __ATOMIC_RELEASE);
  owned_.clear();
  workers_.clear();
  owned_interfaces_.clear();   // (after the stacks that used them)
}

bool NetworkStackSet::interrupt_driven() const {
  const uint32_t n = count();
  if (n == 0) return false;
  for (uint32_t i = 0; i < n; ++i)
    if (!at(i)->interface().interrupts_enabled()) return false;
  return true;
}

bool NetworkStackSet::start_service() {
  kernel::ScopedMutex guard(add_mutex_);
  if (service_) return true;
  stop_ = false;
  for (UniquePointer<Worker>& worker : workers_) {
    worker->thread = kernel::spawn(service_main, worker.get(), "network");
    if (!worker->thread) {   // (all or none)
      __atomic_store_n(&stop_, true, __ATOMIC_RELEASE);
      for (UniquePointer<Worker>& started : workers_) {
        if (!started->thread) continue;
        started->activity.set();
        kernel::join(started->thread);
        started->thread = nullptr;
      }
      return false;
    }
  }
  service_ = true;
  return true;
}

void NetworkStackSet::stop_service() {
  kernel::ScopedMutex guard(add_mutex_);
  if (!service_) return;
  __atomic_store_n(&stop_, true, __ATOMIC_RELEASE);
  for (UniquePointer<Worker>& worker : workers_) {
    if (!worker->thread) continue;
    worker->activity.set();
    kernel::join(worker->thread);
    worker->thread = nullptr;
  }
  service_ = false;
}

void NetworkStackSet::service_main(void* self) {
  Worker* worker = static_cast<Worker*>(self);
  NetworkStack& stack = *worker->stack;
  const bool control = worker->queue == 0;
  while (!__atomic_load_n(&worker->set->stop_, __ATOMIC_ACQUIRE)) {
    bool saturated = stack.poll_receive(worker->queue);
    if (control) {
      stack.poll_control();
      saturated = saturated || stack.saturated();
    }
    if (saturated) continue;  // frames are still waiting: no interrupt will say so again
    // Everything was taken: the interface may interrupt again (an interrupt masks itself until then, so a burst costs one).
    stack.interface().rearm_interrupts();
    // An interface that interrupts wakes this thread when frames arrive; then it only has to wake up by itself for the stack's timers. One
    // that is polled keeps the short period, and so does the control worker of a stack whose frames wait for room in the interface (it may
    // not interrupt when it has sent some), or whose connections pace their data.
    const bool soon = !stack.interface().interrupts_enabled() || (control && stack.backlogged());
    worker->activity.wait(soon ? kPolledIdleUs : kInterruptIdleUs);
  }
}

void NetworkStackSet::poll() {
  const uint32_t n = count();
  for (uint32_t i = 0; i < n; ++i) at(i)->poll();
}

void NetworkStackSet::start_dhcp() {
  const uint32_t n = count();
  for (uint32_t i = 0; i < n; ++i)
    if (kind(i) == StackKind::Physical) at(i)->start_dhcp();
}

uint32_t NetworkStackSet::wait_for_addresses(uint32_t timeout_ms) {
  const uint64_t deadline = clock_.now_ms() + timeout_ms;
  for (;;) {
    poll();
    uint32_t have = 0, giving_up = 0, physical = 0;
    const uint32_t n = count();
    for (uint32_t i = 0; i < n; ++i) {
      if (kind(i) != StackKind::Physical) continue;   // (a tunnel has an address only while it is connected)
      ++physical;
      NetworkStack* stack = at(i);
      if (stack->configuration().configured()) ++have;
      else if (stack->dhcp().state() == DhcpState::Failed) ++giving_up;  // will not get one: stop waiting for it
    }
    if (have + giving_up == physical || clock_.now_ms() >= deadline) return have;
    kernel::sleep_us(200);
  }
}

bool NetworkStackSet::resolve(StringView name, uint32_t timeout_ms, Ipv4Address* address, uint32_t* interface_index, bool physical_only) {
  // Which interfaces may be asked: with a VPN up, the tunnel's servers alone for the names it covers, the others alone for the rest.
  int32_t only = -1;
  bool skip_tunnels = physical_only, blocked = false;
  if (!physical_only && __atomic_load_n(&routing_active_, __ATOMIC_ACQUIRE)) {
    kernel::ScopedMutex guard(routing_mutex_);
    if (routing_.stack >= 0 && (routing_.all_traffic || routing_.covers_name(name))) only = routing_.stack;
    else skip_tunnels = true;
    blocked = routing_.block_outside && only < 0;   // (the kill switch: no name goes to the local network's servers)
  }
  if (blocked) return false;
  // One query per usable interface, all in flight together.
  List<SharedPointer<IDnsQuery>> queries(allocator_);
  List<uint32_t> owners(allocator_);
  const uint32_t n = count();
  for (uint32_t i = 0; i < n; ++i) {
    if (only >= 0 && i != static_cast<uint32_t>(only)) continue;
    if (only < 0 && skip_tunnels && kind(i) == StackKind::Tunnel) continue;
    NetworkStack& stack = *at(i);
    // (a tunnel whose split-DNS rules name servers for this name may answer it without a server in its configuration)
    if (!stack.configuration().configured() || (stack.configuration().dns.is_unspecified() && !stack.dns().has_domain_server(name))) continue;
    SharedPointer<IDnsQuery> query = stack.dns().query(name);
    if (!query) return false;  // not a valid name (the same for every interface) or out of memory
    if (!queries.push_back(query) || !owners.push_back(i)) [[unlikely]] return false;
  }

  const uint64_t deadline = clock_.now_ms() + timeout_ms;
  for (;;) {
    bool pending = false;
    for (uint64_t q = 0; q < queries.count(); ++q) {
      const DnsStatus status = queries[q]->status();
      if (status == DnsStatus::Resolved) {
        if (address) *address = queries[q]->address();
        if (interface_index) *interface_index = owners[q];
        return true;
      }
      pending |= status == DnsStatus::Pending;
    }
    if (!pending || clock_.now_ms() >= deadline) return false;
    poll();
    kernel::sleep_us(200);
  }
}

NetworkStackSet::ReverseResult NetworkStackSet::resolve_address(const IpAddress& address, uint32_t timeout_ms, ArrayView<char> name, uint32_t* length,
                                                                bool physical_only) {
  char reverse_storage[80];
  const uint32_t reverse_length = reverse_lookup_name(address, ArrayView<char>(reverse_storage));
  if (reverse_length == 0) [[unlikely]] return ReverseResult::Failed;
  const StringView reverse(reverse_storage, reverse_length);
  // Which interfaces may be asked: as for resolve(), by the reverse name.
  int32_t only = -1;
  bool skip_tunnels = physical_only, blocked = false;
  if (!physical_only && __atomic_load_n(&routing_active_, __ATOMIC_ACQUIRE)) {
    kernel::ScopedMutex guard(routing_mutex_);
    if (routing_.stack >= 0 && (routing_.all_traffic || routing_.covers_name(reverse))) only = routing_.stack;
    else skip_tunnels = true;
    blocked = routing_.block_outside && only < 0;
  }
  if (blocked) return ReverseResult::Failed;
  List<SharedPointer<IDnsQuery>> queries(allocator_);
  const uint32_t n = count();
  for (uint32_t i = 0; i < n; ++i) {
    if (only >= 0 && i != static_cast<uint32_t>(only)) continue;
    if (only < 0 && skip_tunnels && kind(i) == StackKind::Tunnel) continue;
    NetworkStack& stack = *at(i);
    if (!stack.configuration().configured() || (stack.configuration().dns.is_unspecified() && !stack.dns().has_domain_server(reverse))) continue;
    SharedPointer<IDnsQuery> query = stack.dns().query_ptr(address);
    if (!query || !queries.push_back(query)) [[unlikely]] return ReverseResult::Failed;
  }
  const uint64_t deadline = clock_.now_ms() + timeout_ms;
  for (;;) {
    bool pending = false, missing = false;
    for (const SharedPointer<IDnsQuery>& query : queries) {
      const DnsStatus status = query->status();
      if (status == DnsStatus::Resolved) {
        const uint32_t got = query->host_name(name);
        if (got != 0) {
          *length = got;
          return ReverseResult::Found;
        }
      }
      pending |= status == DnsStatus::Pending;
      missing |= status == DnsStatus::NotFound;
    }
    if (!pending) return missing ? ReverseResult::NotFound : ReverseResult::Failed;
    if (clock_.now_ms() >= deadline) return ReverseResult::Failed;
    poll();
    kernel::sleep_us(200);
  }
}

// --- routing

namespace {

bool name_under(StringView name, StringView domain) {
  while (name.ends_with('.')) name = name.without_suffix(1);
  while (domain.starts_with('.')) domain = domain.without_prefix(1);
  while (domain.ends_with('.')) domain = domain.without_suffix(1);
  if (domain.empty() || name.size() < domain.size()) return false;
  if (!name.last(domain.size()).equals_ignore_case(domain)) return false;
  return name.size() == domain.size() || name[name.size() - domain.size() - 1] == '.';
}

}  // namespace

bool TunnelRouting::add_included(const IpPrefix& prefix) {
  if (included_count >= kMaxRoutes) return false;
  included[included_count++] = prefix;
  return true;
}

bool TunnelRouting::add_excluded(const IpPrefix& prefix) {
  if (excluded_count >= kMaxRoutes) return false;
  excluded[excluded_count++] = prefix;
  return true;
}

bool TunnelRouting::add_domain(StringView domain) {
  domain = domain.trimmed();
  if (domain_count >= kMaxDomains || domain.empty() || domain.size() >= kMaxDomainBytes) return false;
  for (uint64_t i = 0; i < domain.size(); ++i) domains[domain_count][i] = domain[i];
  domains[domain_count][domain.size()] = 0;
  ++domain_count;
  return true;
}

bool TunnelRouting::covers_name(StringView name) const {
  for (uint32_t i = 0; i < domain_count; ++i)
    if (name_under(name, StringView(domains[i]))) return true;
  return false;
}

bool NetworkStackSet::is_tunnel(const IStackProvider& stacks, uint32_t index) {
  return static_cast<const NetworkStackSet&>(stacks).kind(index) == StackKind::Tunnel;
}

void NetworkStackSet::set_tunnel_routing(const TunnelRouting& routing) {
  kernel::ScopedMutex guard(routing_mutex_);
  routing_ = routing;
  __atomic_store_n(&routing_active_, routing_.active(), __ATOMIC_RELEASE);
}

TunnelRouting NetworkStackSet::tunnel_routing() const {
  kernel::ScopedMutex guard(routing_mutex_);
  return routing_;
}

INetworkStack* NetworkStackSet::tunnel_stack(const TunnelRouting& routing) const {
  return routing.stack >= 0 ? at(static_cast<uint32_t>(routing.stack)) : nullptr;
}

bool NetworkStackSet::on_local_network(const IpAddress& destination) const {
  const uint32_t n = count();
  for (uint32_t i = 0; i < n; ++i)
    if (kind(i) == StackKind::Physical && stack_on_network(*at(i), destination)) return true;
  return false;
}

INetworkStack* NetworkStackSet::route_physical(const IpAddress& destination) const {
  if (destination.is_unspecified()) return physical_default(*this, &NetworkStackSet::is_tunnel);
  return physical_route(*this, destination, IpFamilies::Both, &NetworkStackSet::is_tunnel);
}

INetworkStack* NetworkStackSet::route(const IpAddress& destination, IpFamilies families) const {
  if (!__atomic_load_n(&routing_active_, __ATOMIC_ACQUIRE) || destination.is_loopback()) {
    if (destination.is_loopback()) return IStackProvider::route(destination, families);
    return physical_route(*this, destination, families, &NetworkStackSet::is_tunnel);
  }
  // What the rules say, decided under the lock; the stacks are asked about their networks after it.
  int32_t tunnel = -1;
  bool all = false, allow_lan = true, block = false, excluded = false, included = false;
  {
    kernel::ScopedMutex guard(routing_mutex_);
    tunnel = routing_.stack;
    all = routing_.all_traffic;
    allow_lan = routing_.allow_lan;
    block = routing_.block_outside;
    if (!destination.is_unspecified()) {
      for (uint32_t i = 0; i < routing_.excluded_count && !excluded; ++i) excluded = routing_.excluded[i].contains(destination);
      for (uint32_t i = 0; i < routing_.included_count && !included; ++i) included = routing_.included[i].contains(destination);
    }
  }
  INetworkStack* vpn = tunnel >= 0 ? at(static_cast<uint32_t>(tunnel)) : nullptr;
  const bool vpn_carries = vpn && (destination.is_unspecified() ? (families_take(families, false) && stack_reaches(*vpn, false)) || (families_take(families, true) && stack_reaches(*vpn, true))
                                                                : stack_reaches(*vpn, destination.v6));
  if (destination.is_unspecified()) {
    if (vpn_carries && all) return vpn;
    if (block) return vpn_carries ? vpn : nullptr;
    return physical_route(*this, destination, families, &NetworkStackSet::is_tunnel);
  }
  // The tunnel's own network (the subnet of one of its addresses, the server's other addresses among them) is the tunnel's, whatever else
  // the rules say (but for the excluded ranges): as Linux routes a tun device's connected subnets through it.
  if (!excluded && vpn_carries && stack_has_subnet(*vpn, destination)) return vpn;
  const bool local = !excluded && on_local_network(destination);
  if (excluded || (local && (allow_lan || !all))) {
    // Not the tunnel's: the physical network, unless the kill switch forbids it (the excluded ranges, the VPN server among them, never are; the LAN is with allow_lan).
    if (block && !excluded && !(local && allow_lan)) return nullptr;
    return physical_route(*this, destination, families, &NetworkStackSet::is_tunnel);
  }
  if (all || included) {
    if (vpn_carries) return vpn;
    // The tunnel should carry it but cannot (down, or no address of that family): with the kill switch nothing goes; else (all traffic of
    // a family the tunnel does not have) IPv6 is not leaked around a full tunnel either.
    if (block || all) return nullptr;
  }
  if (block) return nullptr;
  return physical_route(*this, destination, families, &NetworkStackSet::is_tunnel);
}

INetworkStack* NetworkStackSet::default_stack() const {
  if (!__atomic_load_n(&routing_active_, __ATOMIC_ACQUIRE)) return physical_default(*this, &NetworkStackSet::is_tunnel);
  int32_t tunnel;
  bool all, block;
  {
    kernel::ScopedMutex guard(routing_mutex_);
    tunnel = routing_.stack;
    all = routing_.all_traffic;
    block = routing_.block_outside;
  }
  INetworkStack* vpn = tunnel >= 0 ? at(static_cast<uint32_t>(tunnel)) : nullptr;
  const bool up = vpn && (stack_reaches(*vpn, false) || stack_reaches(*vpn, true));
  if (up && (all || block)) return vpn;
  if (block) return nullptr;
  return physical_default(*this, &NetworkStackSet::is_tunnel);
}

INetworkStack* NetworkStackSet::dns_stack(StringView name) const {
  if (__atomic_load_n(&routing_active_, __ATOMIC_ACQUIRE)) {
    int32_t tunnel;
    bool covered, block;
    {
      kernel::ScopedMutex guard(routing_mutex_);
      tunnel = routing_.stack;
      covered = routing_.all_traffic || routing_.covers_name(name);
      block = routing_.block_outside;
    }
    INetworkStack* vpn = tunnel >= 0 ? at(static_cast<uint32_t>(tunnel)) : nullptr;
    if (vpn && covered && (!vpn->configuration().dns.is_unspecified() || vpn->dns().has_domain_server(name))) return vpn;
    if (block) return vpn;   // (null while the tunnel is down: no name leaks)
  }
  return physical_default(*this, &NetworkStackSet::is_tunnel);
}

}  // namespace network
