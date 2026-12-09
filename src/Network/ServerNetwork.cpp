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

#include "Network/ServerNetwork.hpp"
#include "Network/Dns/IDnsResolver.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/Move.hpp"

namespace network {

using filesystem::Status;

namespace {

// Opens the socket on `stack` and waits for the handshake.
Status open_socket(INetworkStack& stack, const IpAddress& address, uint16_t port, uint32_t timeout_ms, SharedPointer<ITcpSocket>* out) {
  SharedPointer<ITcpSocket> socket = stack.tcp_open();
  if (!socket || !socket->connect_ip(address, port)) [[unlikely]] return Status::Network;
  const uint64_t deadline = stack.now_ms() + timeout_ms;
  while (!socket->is_connected()) {
    if (socket->failed() || stack.now_ms() > deadline) {
      socket->abort();
      return Status::Network;
    }
    stack.poll();
    kernel::sleep_us(100);
  }
  *out = util::move(socket);
  return Status::Ok;
}

// An IPv6 address can be reached from this stack: its own machine always, anything else once the interface has an IPv6 address.
bool reaches_ipv6(INetworkStack& stack, const Ipv6Address& address) { return address.is_loopback() || stack.configuration6().configured(); }

// The IPv6 address a name has, for a name that has no IPv4 one.
bool resolve_ipv6_only(INetworkStack& stack, StringView host, uint32_t timeout_ms, Ipv6Address* address) {
  IpAddress found;
  if (!stack.resolve_ip(host, timeout_ms, &found, true) || !found.v6) return false;
  *address = found.ipv6;
  return true;
}

}  // namespace

bool parse_ipv6_host(StringView host, Ipv6Address* address) {
  if (host.size() >= 2 && host[0] == '[' && host[host.size() - 1] == ']') host = host.substr(1, host.size() - 2);
  return parse_ipv6(host, address);
}

Status SingleStackNetwork::connect(StringView host, uint16_t port, uint32_t timeout_ms, SharedPointer<ITcpSocket>* socket, INetworkStack** stack) {
  Ipv4Address address;
  Ipv6Address address6;
  *stack = &stack_;
  if (parse_ipv4(host, &address)) return open_socket(stack_, IpAddress(address), port, timeout_ms, socket);
  if (parse_ipv6_host(host, &address6)) {
    if (!reaches_ipv6(stack_, address6)) return Status::Network;
    return open_socket(stack_, IpAddress(address6), port, timeout_ms, socket);
  }
  if (stack_.resolve(host, timeout_ms, &address)) return open_socket(stack_, IpAddress(address), port, timeout_ms, socket);
  if (resolve_ipv6_only(stack_, host, timeout_ms, &address6) && reaches_ipv6(stack_, address6)) return open_socket(stack_, IpAddress(address6), port, timeout_ms, socket);
  return Status::Network;
}

Status StackSetNetwork::connect(StringView host, uint16_t port, uint32_t timeout_ms, SharedPointer<ITcpSocket>* socket, INetworkStack** stack) {
  Ipv4Address address;
  Ipv6Address address6;
  uint32_t index = 0;
  if (parse_ipv4(host, &address)) {
    // The interface whose network holds the address, else the first one that is configured.
    bool found = false;
    for (uint32_t i = 0; i < stacks_.count(); ++i) {
      const IpConfiguration c = stacks_.at(i)->configuration();
      if (c.address.is_unspecified()) continue;
      if (!found) {
        index = i;
        found = true;
      }
      if ((c.address.value() & c.netmask.value()) == (address.value() & c.netmask.value())) {
        index = i;
        break;
      }
    }
    if (!found) return Status::Network;
  } else if (parse_ipv6_host(host, &address6)) {
    // The interfaces that have IPv6, the one on whose link the address is first, until one gets there.
    Status result = Status::Network;
    for (int pass = 0; pass < 2 && result != Status::Ok; ++pass) {
      for (uint32_t i = 0; i < stacks_.count() && result != Status::Ok; ++i) {
        INetworkStack& candidate = *stacks_.at(i);
        if (!reaches_ipv6(candidate, address6)) continue;
        const Ipv6Configuration c = candidate.configuration6();
        const bool on_link = c.prefix_length != 0 && address6.in_prefix(c.prefix, c.prefix_length);
        if (on_link != (pass == 0)) continue;
        result = open_socket(candidate, IpAddress(address6), port, timeout_ms, socket);
        if (result == Status::Ok) *stack = &candidate;
      }
    }
    return result;
  } else if (!stacks_.resolve(host, timeout_ms, &address, &index)) {
    // No IPv4 address: the name's IPv6 address, on the first interface that knows one and has IPv6.
    for (uint32_t i = 0; i < stacks_.count(); ++i) {
      INetworkStack& candidate = *stacks_.at(i);
      if (!candidate.configuration6().configured() || !resolve_ipv6_only(candidate, host, timeout_ms, &address6)) continue;
      if (open_socket(candidate, IpAddress(address6), port, timeout_ms, socket) != Status::Ok) continue;
      *stack = &candidate;
      return Status::Ok;
    }
    return Status::Network;
  }
  *stack = stacks_.at(index);
  return open_socket(*stacks_.at(index), IpAddress(address), port, timeout_ms, socket);
}

}  // namespace network
