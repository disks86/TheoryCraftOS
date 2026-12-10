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
// The routing rule of a host without a VPN (physical_route(), physical_default()), and IStackProvider's default route(). Kept apart from
// NetworkStackSet.cpp so that code which only routes through an IStackProvider links without the rest of the set.
#include "Network/NetworkStackSet.hpp"

namespace network {

// The interface reaches beyond itself for this family: an IPv4 address, or a global IPv6 one with a router.
bool stack_reaches(const INetworkStack& stack, bool v6) {
  if (!v6) return !stack.configuration().address.is_unspecified();
  const Ipv6Configuration c6 = stack.configuration6();
  return c6.global_ready && !c6.router.is_unspecified();
}

bool stack_has_subnet(const INetworkStack& stack, const IpAddress& destination) {
  if (destination.is_unspecified() || destination.is_multicast() || destination.is_loopback()) return false;
  if (destination.v6 ? destination.ipv6.is_link_local() : destination.ipv4.is_limited_broadcast()) return false;
  InterfaceAddress list[2 * INetworkStack::kMaxSecondaryAddresses + 2];
  const uint32_t n = stack.addresses(ArrayView<InterfaceAddress>(list));
  for (uint32_t i = 0; i < n && i < sizeof(list) / sizeof(list[0]); ++i)
    if (list[i].prefix_length != 0 && list[i].on_subnet(destination)) return true;   // (a /0 is no subnet: it would take everything)
  return false;
}

// `destination` is on the interface's own network: its IPv4 subnet, its on-link IPv6 prefix, or link-local - or a secondary address's subnet.
bool stack_on_network(const INetworkStack& stack, const IpAddress& destination) {
  if (destination.v6) {
    const Ipv6Configuration c6 = stack.configuration6();
    const Ipv6Address& d = destination.ipv6;
    if (d.is_link_local() || d.is_multicast()) return c6.link_local_ready;
    if (c6.global_ready && c6.prefix_length != 0 && d.in_prefix(c6.prefix, c6.prefix_length)) return true;
    return stack_has_subnet(stack, destination);
  }
  const IpConfiguration c = stack.configuration();
  if (!c.address.is_unspecified() &&
      (destination.ipv4.in_subnet(c.address, c.netmask) || destination.ipv4.is_limited_broadcast() || destination.ipv4.is_multicast() ||
       destination.ipv4 == Ipv4Address::subnet_broadcast(c.address, c.netmask)))
    return true;
  return stack_has_subnet(stack, destination);
}

INetworkStack* physical_default(const IStackProvider& stacks, bool (*skip)(const IStackProvider&, uint32_t)) {
  const uint32_t n = stacks.count();
  for (uint32_t i = 0; i < n; ++i) {
    if (skip && skip(stacks, i)) continue;
    INetworkStack* stack = stacks.at(i);
    if (stack && (stack_reaches(*stack, false) || stack_reaches(*stack, true))) return stack;
  }
  return nullptr;
}

INetworkStack* physical_route(const IStackProvider& stacks, const IpAddress& destination, IpFamilies families, bool (*skip)(const IStackProvider&, uint32_t)) {
  const uint32_t n = stacks.count();
  if (destination.is_unspecified()) {
    // A socket that listens or sends without having said where yet: any interface with an address of a family it takes (link-local IPv6 will do).
    for (uint32_t i = 0; i < n; ++i) {
      if (skip && skip(stacks, i)) continue;
      INetworkStack* stack = stacks.at(i);
      if (!stack) continue;
      if ((families_take(families, false) && !stack->configuration().address.is_unspecified()) ||
          (families_take(families, true) && stack->configuration6().link_local_ready))
        return stack;
    }
    return nullptr;
  }
  INetworkStack* first = nullptr;
  for (uint32_t i = 0; i < n; ++i) {
    if (skip && skip(stacks, i)) continue;
    INetworkStack* stack = stacks.at(i);
    if (!stack) continue;
    const bool near = stack_on_network(*stack, destination);
    if (near) return stack;
    if (!first && stack_reaches(*stack, destination.v6)) first = stack;
  }
  return first;
}

INetworkStack* provider_route(const IStackProvider& stacks, const IpAddress& destination, IpFamilies families) {
  if (destination.is_loopback()) {   // (any stack carries the loopback)
    INetworkStack* stack = physical_route(stacks, IpAddress(), IpFamilies::Both);
    return stack ? stack : (stacks.count() ? stacks.at(0) : nullptr);
  }
  return physical_route(stacks, destination, families);
}

}  // namespace network
