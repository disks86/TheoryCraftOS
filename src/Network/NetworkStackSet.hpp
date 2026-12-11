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
#include "Utility/CacheLine.hpp"
#include "Network/NetworkStack.hpp"
#include "Kernel/Thread.hpp"
#include "ObjectContainer/List.hpp"

namespace network {

// What a Windows socket (src/Process/Sockets.hpp) needs of a set of network stacks: how many there are, and each one's interface - not NetworkStackSet itself, so that
// something with its own stacks (a host test's, say, joined by a fake wire instead of real interfaces) can stand in for it without building one.
class IStackProvider {
 public:
  virtual uint32_t count() const = 0;
  virtual INetworkStack* at(uint32_t index) const = 0;
  // A number that goes up whenever some stack did something its sockets may be waiting for (frames received, delivered over the loopback,
  // or sent from a transmit queue). Read it before trying an operation; if the operation would block, wait_for_progress() with it.
  virtual uint64_t progress() const { return 0; }
  // Waits until progress() is no longer `seen`, or `timeout_us` passes. False if this provider cannot wait that way (the caller sleeps
  // instead, as it would have without it).
  virtual bool wait_for_progress(uint64_t seen, uint64_t timeout_us) {
    (void)seen;
    (void)timeout_us;
    return false;
  }

  // --- Routing. These defaults choose among the interfaces as a host without a VPN does (physical_route()); NetworkStackSet adds the VPN's
  // rules (see TunnelRouting). Every caller that opens a connection or sends to an address asks route() for the stack to do it on.
  // The stack traffic to `destination` leaves by; null when none can carry it (or the VPN's kill switch forbids it). An unspecified
  // destination (a socket that has not said where yet) gets default_stack() if it has an address of a family in `families`.
  virtual INetworkStack* route(const IpAddress& destination, IpFamilies families = IpFamilies::Both) const;   // (inline, below)
  // The stack for traffic that names no destination yet, and whose DNS resolver to use for names: the first interface that reaches beyond
  // itself (an IPv4 address, or a global IPv6 one with a router); null if none does.
  virtual INetworkStack* default_stack() const;   // (inline, below)
  // The stack whose DNS servers should answer for `name` (null: none). By default, default_stack().
  virtual INetworkStack* dns_stack(StringView name) const {
    (void)name;
    return default_stack();
  }

 protected:
  IStackProvider() = default;
  ~IStackProvider() = default;
};

// The rule every host follows without a VPN: an interface on whose network (IPv4 subnet, IPv6 on-link prefix or link-local scope) the
// destination is wins; else the first interface with an address of the destination's family (whose gateway forwards it). `skip` (may be
// null) leaves out the stacks it says yes to (the VPN's own, when the tunnel's transport is chosen). Null if no interface fits.
INetworkStack* physical_route(const IStackProvider& stacks, const IpAddress& destination, IpFamilies families, bool (*skip)(const IStackProvider&, uint32_t) = nullptr);
INetworkStack* physical_default(const IStackProvider& stacks, bool (*skip)(const IStackProvider&, uint32_t) = nullptr);
// The interface reaches beyond itself for this family (an IPv4 address; a global IPv6 one with a router), and `destination` is on the
// interface's own network (its IPv4 subnet, its on-link IPv6 prefix, or link-local).
bool stack_reaches(const INetworkStack& stack, bool v6);
// (Its secondary addresses' subnets count too: see INetworkStack::add_address.)
bool stack_on_network(const INetworkStack& stack, const IpAddress& destination);
// `destination` is a unicast address on the subnet of one of the interface's addresses (primary or secondary, either version; never a
// link-local, multicast or broadcast one): for a VPN's interface, the tunnel's own network.
bool stack_has_subnet(const INetworkStack& stack, const IpAddress& destination);
// IStackProvider::route()'s rule: physical_route(), and the loopback by any stack.
INetworkStack* provider_route(const IStackProvider& stacks, const IpAddress& destination, IpFamilies families);

// (Inline, so that the interface has no key function: code that only calls through it - an HTTP client given a router - needs nothing of
// NetworkStackSet.cpp to link.)
inline INetworkStack* IStackProvider::route(const IpAddress& destination, IpFamilies families) const { return provider_route(*this, destination, families); }
inline INetworkStack* IStackProvider::default_stack() const { return physical_default(*this); }

// How a VPN steers traffic while it is up (NetworkStackSet::set_tunnel_routing). Fixed arrays: it is copied whole under a lock and read
// by every connection that opens.
struct TunnelRouting {
  static constexpr uint32_t kMaxRoutes = 128, kMaxDomains = 16, kMaxDomainBytes = 128;
  int32_t stack = -1;            // the VPN's stack (its index in the set); -1: no tunnel is up
  bool all_traffic = false;      // a full tunnel: everything but `excluded` (and the local network, with allow_lan) goes through it
  bool allow_lan = true;         // with all_traffic: destinations on a physical interface's own network stay there
  bool block_outside = false;    // the kill switch: nothing leaves by a physical interface but the excluded ranges (and the LAN, with
                                 // allow_lan). Kept while the tunnel is down (stack -1) so that nothing leaks before it is back.
  IpPrefix included[kMaxRoutes];   // without all_traffic: what goes through the tunnel
  uint32_t included_count = 0;
  IpPrefix excluded[kMaxRoutes];   // never through the tunnel (the VPN server itself is always here)
  uint32_t excluded_count = 0;
  // Names under these domains are resolved by the tunnel's DNS servers (with all_traffic, every name is).
  char domains[kMaxDomains][kMaxDomainBytes] = {};
  uint32_t domain_count = 0;
  bool active() const { return stack >= 0 || block_outside; }
  bool add_included(const IpPrefix& prefix);
  bool add_excluded(const IpPrefix& prefix);
  bool add_domain(StringView domain);
  // Whether `name` is one of the domains or under one ("corp.example" covers "a.corp.example").
  bool covers_name(StringView name) const;
};

// One network stack per network interface, run together. Each interface gets its
// own address (usually from its own DHCP server) and its own DNS resolver, since
// each is typically a different network with its own DNS server.
//
//   NetworkStackSet stacks(clock, allocator);
//   for each NIC: stacks.add(*nic);
//   stacks.start_dhcp();
//   stacks.wait_for_addresses(8000);       // all interfaces at once
//   stacks.resolve("example.com", 3000, &address);   // asks every network
//
// Every stack is thread-safe. poll() may be called from any thread, or
// start_service() starts a thread per receive queue of each stack (an interface
// with RSS has several), so that application threads only ever wait for their
// sockets (wait_for_progress() wakes them as soon as a poll did something). The
// threads run on their own: interfaces, and the queues of one interface, are
// serviced concurrently, on different cores, and a busy one does not delay another.
class NetworkStackSet final : public IStackProvider {
 public:
  static constexpr uint32_t kMaxStacks = 32;
  NetworkStackSet(hardware::IClock& clock, allocators::IAllocator& allocator)
      : clock_(clock), allocator_(allocator), owned_interfaces_(allocator), owned_(allocator), workers_(allocator) {}

  // What kind of interface a stack runs on: a real one, or a VPN tunnel's (TunnelInterface), which only carries what the routing sends it.
  enum class StackKind : uint8_t { Physical, Tunnel };
  // Builds a stack for `nic` (which must outlive the set). May be called while the service runs (a VPN adds its tunnel's stack when it first
  // connects): the new stack gets its threads at once. Stacks are never taken away before clear(), so a stack pointer stays good. False if
  // memory ran out or kMaxStacks are there.
  bool add(hardware::INetworkInterface& nic, StackKind kind = StackKind::Physical);
  // The same for an interface the set then keeps (until clear() or its end), so that its maker may go first: a VPN's tunnel interface
  // stays, Down, under its stack after the VPN service is gone. On success `nic` is taken; on failure it is left as it was.
  bool add_owned(UniquePointer<hardware::INetworkInterface>&& nic, StackKind kind);

  uint32_t count() const override { return __atomic_load_n(&count_, __ATOMIC_ACQUIRE); }
  // The stack of interface `index` (in the order added), or null.
  NetworkStack* at(uint32_t index) const override { return index < count() ? __atomic_load_n(&slots_[index], __ATOMIC_ACQUIRE) : nullptr; }
  StackKind kind(uint32_t index) const { return index < count() ? kinds_[index] : StackKind::Physical; }
  // The index of `stack` in the set, -1 if it is not one of them.
  int32_t index_of(const INetworkStack* stack) const;

  ~NetworkStackSet() { clear(); }
  NetworkStackSet(const NetworkStackSet&) = delete;
  NetworkStackSet& operator=(const NetworkStackSet&) = delete;

  // Runs a thread per receive queue of each stack that keeps it polled (the first also runs the stack's control poll): woken by its interface's interrupts
  // where it has them (and every 5 ms for timers), else about every 500 microseconds;
  // at once by the stack itself when it has work (a packet over the loopback, frames
  // waiting for room in the interface); immediately again while frames keep coming.
  bool start_service();
  void stop_service();
  bool service_running() const { return service_; }
  void clear();  // drops every stack (before the NICs go away); their interfaces stop interrupting
  // True when every interface wakes the service thread by interrupt.
  bool interrupt_driven() const;
  void poll();
  // Starts DHCP on every physical interface.
  void start_dhcp();
  // Polls every stack until all have an address or `timeout_ms` passes; returns
  // how many interfaces have one. A silent network does not hold up the others.
  uint32_t wait_for_addresses(uint32_t timeout_ms);

  // Looks `name` up on every interface that has an address and a DNS server, all at the same time, and returns the first answer found.
  // *interface_index tells which interface's network gave it. False if none resolved it in time. While a VPN is up, the routing decides
  // which interfaces are asked (see TunnelRouting: a full tunnel's DNS servers answer every name, a split tunnel's those under its domains),
  // so that names do not leak to the local network's servers; `physical_only` asks only the real interfaces (the VPN finding its server).
  bool resolve(StringView name, uint32_t timeout_ms, Ipv4Address* address, uint32_t* interface_index = nullptr, bool physical_only = false);
  // The same for a reverse lookup: the host name the PTR record of `address` names (IDnsResolver::query_ptr), into `name` with a terminating
  // zero, its length in *length. The interfaces are chosen as for resolve(), by the reverse name (in-addr.arpa, ip6.arpa). NotFound when a
  // server said there is no such name or record, Failed when none answered in time (or none can be asked).
  enum class ReverseResult : uint8_t { Found, NotFound, Failed };
  [[nodiscard]] ReverseResult resolve_address(const IpAddress& address, uint32_t timeout_ms, ArrayView<char> name, uint32_t* length,
                                              bool physical_only = false);

  uint64_t progress() const override { return __atomic_load_n(&progress_, __ATOMIC_ACQUIRE); }
  bool wait_for_progress(uint64_t seen, uint64_t timeout_us) override;
  // Counts progress and wakes wait_for_progress() from outside the stacks (the VPN: an inner packet is waiting for the tunnel).
  void notify_progress();

  // --- Routing (see IStackProvider).
  INetworkStack* route(const IpAddress& destination, IpFamilies families = IpFamilies::Both) const override;
  INetworkStack* default_stack() const override;
  INetworkStack* dns_stack(StringView name) const override;
  // The physical interface that reaches `destination` (or, for an unspecified one, the default), whatever the VPN says: how a tunnel reaches its server.
  INetworkStack* route_physical(const IpAddress& destination) const;
  // The VPN's rules: set when a tunnel comes up, cleared (TunnelRouting{}) when it goes down. A kill switch keeps block_outside with stack -1.
  void set_tunnel_routing(const TunnelRouting& routing);
  TunnelRouting tunnel_routing() const;

 private:
  // One receive queue's service thread (queue 0's also runs the stack's control poll), and what wakes it. An interface's interrupt wakes all of
  // its workers (`next`: the interface's next one); the stack's own wake hook (loopback, queued frames) the control one.
  struct Worker {
    NetworkStackSet* set = nullptr;
    NetworkStack* stack = nullptr;
    uint32_t queue = 0;
    Worker* next = nullptr;
    kernel::Event activity{true};
    kernel::Thread* thread = nullptr;
  };
  static void on_interrupt(void* first_worker);
  hardware::IClock& clock_;
  allocators::IAllocator& allocator_;
  static void service_main(void* worker);
  static void on_activity(void* worker);  // from the interface's interrupt handler, and the stack's wake hook
  static void on_progress(void* worker);
  static constexpr uint64_t kPolledIdleUs = 500, kInterruptIdleUs = 5000;
  static bool is_tunnel(const IStackProvider& stacks, uint32_t index);
  INetworkStack* tunnel_stack(const TunnelRouting& routing) const;
  // Whether `destination` is on the network of a physical interface (its subnet, its on-link prefix, link-local).
  bool on_local_network(const IpAddress& destination) const;

  // The stacks: published in slots_ (read without a lock by everyone) and owned by owned_; both only grow, under add_mutex_.
  NetworkStack* slots_[kMaxStacks] = {};
  StackKind kinds_[kMaxStacks] = {};
  uint32_t count_ = 0;
  kernel::Mutex add_mutex_;   // add(), start_service(), stop_service(), clear(): changes to the lists below
  List<UniquePointer<hardware::INetworkInterface>> owned_interfaces_;   // (add_owned(); before owned_: they go after the stacks on them)
  List<UniquePointer<NetworkStack>> owned_;
  List<UniquePointer<Worker>> workers_;   // (one per receive queue of each stack)
  bool service_ = false;
  volatile bool stop_ = false;           // (read by every worker on every pass)
  mutable kernel::Mutex routing_mutex_;
  TunnelRouting routing_;
  bool routing_active_ = false;          // (routing_.active(), read without the lock on the paths that have no VPN)
  // Bumped by every worker on every poll that did something: on a line apart from stop_ and the lists above, which they only read.
  alignas(kCacheLineSeparation) uint64_t progress_ = 0;
  kernel::Mutex progress_mutex_;          // (with progress_cv_: wait_for_progress)
  kernel::ConditionVariable progress_cv_;
};

// The machine's one set of network stacks, for user-mode programs to reach (Windows sockets: see src/Process/Sockets.hpp). Set once, from main(), after the
// interfaces are added and start_service() is called; null before then or on a machine with no usable network interface.
NetworkStackSet* system_network_stacks();
void set_system_network_stacks(NetworkStackSet* stacks);

}  // namespace network
