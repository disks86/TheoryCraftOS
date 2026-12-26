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

bool stop_requested(ServerCancelCheck cancelled, void* context) { return cancelled && cancelled(context); }

// Opens the socket on `stack` and waits for the handshake.
Status open_socket(INetworkStack& stack, const IpAddress& address, uint16_t port, uint32_t timeout_ms, SharedPointer<ITcpSocket>* out,
                   ServerCancelCheck cancelled, void* cancel_context) {
  if (stop_requested(cancelled, cancel_context)) return Status::Network;
  SharedPointer<ITcpSocket> socket = stack.tcp_open();
  if (!socket || !socket->connect_ip(address, port)) [[unlikely]] return Status::Network;
  const uint64_t deadline = stack.now_ms() + timeout_ms;
  while (!socket->is_connected()) {
    if (stop_requested(cancelled, cancel_context) || socket->failed() || stack.now_ms() > deadline) {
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
bool resolve_ipv6_only(INetworkStack& stack, StringView host, uint32_t timeout_ms, Ipv6Address* address, ServerCancelCheck cancelled = nullptr,
                       void* cancel_context = nullptr) {
  if (stop_requested(cancelled, cancel_context)) return false;
  IpAddress found;
  if (!stack.resolve_ip(host, timeout_ms, &found, true) || !found.v6) return false;
  if (stop_requested(cancelled, cancel_context)) return false;
  *address = found.ipv6;
  return true;
}

// Waits up to `timeout_ms` for the SRV records of `name` from `stack`'s resolver.
uint32_t lookup_srv(INetworkStack& stack, StringView name, uint32_t timeout_ms, ArrayView<SrvRecord> out) {
  SharedPointer<IDnsQuery> query = stack.dns().query_srv(name);
  if (!query) [[unlikely]] return 0;
  const uint64_t deadline = stack.now_ms() + timeout_ms;
  while (query->status() == DnsStatus::Pending && stack.now_ms() < deadline) {
    stack.poll();
    kernel::sleep_us(200);
  }
  if (query->status() != DnsStatus::Resolved) return 0;
  return query->srv_records(out);
}

// The most a request may carry: one datagram that needs no fragments (the stack sends none) over IPv4, 20 bytes less over IPv6.
constexpr uint64_t kMaxRequestIpv4 = 1472, kMaxRequestIpv6 = 1452;
// The most a reply is read as: the largest UDP payload there is.
constexpr uint64_t kMaxReply = 65535;

// Sends `request` from `stack` to `destination`:`port` on a socket of its own and takes the first datagram back from there.
Status exchange(INetworkStack& stack, const IpAddress& destination, uint16_t port, ConstByteView request, uint32_t timeout_ms, ByteBuffer* reply) {
  if (request.empty() || request.size() > (destination.v6 ? kMaxRequestIpv6 : kMaxRequestIpv4)) [[unlikely]] return Status::InvalidArgument;
  SharedPointer<IUdpSocket> socket = stack.udp_open(0);
  if (!socket) [[unlikely]] return Status::Network;
  // The reply is read straight into the end of `reply` (room for the largest datagram, cut back to what arrived).
  const uint64_t start = reply->size();
  if (!reply->append_unwritten(kMaxReply)) [[unlikely]] return Status::OutOfMemory;
  const uint64_t deadline = stack.now_ms() + timeout_ms;
  bool sent = false;
  for (;;) {
    // (a send can be refused for a moment, a full transmit queue say: it is tried again until the deadline)
    if (!sent) sent = socket->send_to_ip(destination, port, request);
    if (sent) {
      IpAddress from;
      uint16_t from_port = 0;
      uint32_t length = 0;
      while (socket->receive_from_ip(reply->writable_view().subview(start, kMaxReply), &from, &from_port, &length)) {
        if (from != destination || from_port != port) continue;  // not from the server asked
        reply->truncate(start + (length < kMaxReply ? length : kMaxReply));
        socket->close();
        return Status::Ok;
      }
    }
    if (stack.now_ms() > deadline) break;
    stack.poll();
    kernel::sleep_us(100);
  }
  socket->close();
  reply->truncate(start);
  return Status::Network;
}

// Where `host` is for `stack`: an address as it stands, else the name's IPv4 address, else its IPv6 one (if the stack has IPv6).
bool host_address(INetworkStack& stack, StringView host, uint32_t timeout_ms, IpAddress* out, ServerCancelCheck cancelled = nullptr,
                  void* cancel_context = nullptr) {
  Ipv4Address address;
  Ipv6Address address6;
  if (stop_requested(cancelled, cancel_context)) return false;
  if (parse_ipv4(host, &address)) {
    *out = IpAddress(address);
  } else if (parse_ipv6_host(host, &address6)) {
    *out = IpAddress(address6);
  } else if (stack.resolve(host, timeout_ms, &address)) {
    *out = IpAddress(address);
  } else if (stack.configuration6().configured() && resolve_ipv6_only(stack, host, timeout_ms, &address6, cancelled, cancel_context)) {
    *out = IpAddress(address6);
  } else {
    return false;
  }
  return !stop_requested(cancelled, cancel_context);
}

}  // namespace

bool parse_ipv6_host(StringView host, Ipv6Address* address) {
  if (host.size() >= 2 && host[0] == '[' && host[host.size() - 1] == ']') host = host.substr(1, host.size() - 2);
  return parse_ipv6(host, address);
}

Status SingleStackNetwork::connect(StringView host, uint16_t port, uint32_t timeout_ms, SharedPointer<ITcpSocket>* socket, INetworkStack** stack) {
  return connect(host, port, timeout_ms, socket, stack, nullptr, nullptr);
}

Status SingleStackNetwork::connect(StringView host, uint16_t port, uint32_t timeout_ms, SharedPointer<ITcpSocket>* socket, INetworkStack** stack,
                                   ServerCancelCheck cancelled, void* cancel_context) {
  if (stop_requested(cancelled, cancel_context)) return Status::Network;
  Ipv4Address address;
  Ipv6Address address6;
  *stack = &stack_;
  if (parse_ipv4(host, &address)) return open_socket(stack_, IpAddress(address), port, timeout_ms, socket, cancelled, cancel_context);
  if (parse_ipv6_host(host, &address6)) {
    if (!reaches_ipv6(stack_, address6)) return Status::Network;
    return open_socket(stack_, IpAddress(address6), port, timeout_ms, socket, cancelled, cancel_context);
  }
  if (stack_.resolve(host, timeout_ms, &address)) return open_socket(stack_, IpAddress(address), port, timeout_ms, socket, cancelled, cancel_context);
  if (resolve_ipv6_only(stack_, host, timeout_ms, &address6, cancelled, cancel_context) && reaches_ipv6(stack_, address6))
    return open_socket(stack_, IpAddress(address6), port, timeout_ms, socket, cancelled, cancel_context);
  return Status::Network;
}

uint32_t SingleStackNetwork::lookup_service(StringView name, uint32_t timeout_ms, ArrayView<SrvRecord> out) {
  return lookup_srv(stack_, name, timeout_ms, out);
}

Status SingleStackNetwork::udp_exchange(StringView host, uint16_t port, ConstByteView request, uint32_t timeout_ms, ByteBuffer* reply) {
  IpAddress destination;
  if (!host_address(stack_, host, timeout_ms, &destination)) return Status::Network;
  if (destination.v6 && !reaches_ipv6(stack_, destination.ipv6)) return Status::Network;
  return exchange(stack_, destination, port, request, timeout_ms, reply);
}

namespace {

// Every address goes by the stack the machine's routing picks for it (NetworkStackSet::route: the interface whose network holds it, else the
// first one that reaches beyond itself; through the VPN when it carries the address), and a name is resolved the way the routing says (the
// VPN's DNS servers for its domains or a full tunnel). False if the host cannot be found or no interface reaches it.
bool route_host(NetworkStackSet& stacks, StringView host, uint32_t timeout_ms, IpAddress* destination, INetworkStack** via,
                ServerCancelCheck cancelled = nullptr, void* cancel_context = nullptr) {
  if (stop_requested(cancelled, cancel_context)) return false;
  Ipv4Address address;
  Ipv6Address address6;
  if (parse_ipv4(host, &address)) {
    *destination = IpAddress(address);
  } else if (parse_ipv6_host(host, &address6)) {
    *destination = IpAddress(address6);
  } else if (stacks.resolve(host, timeout_ms, &address)) {
    *destination = IpAddress(address);
  } else {
    // No IPv4 address: the name's IPv6 address, asked of the stack that answers for the name.
    INetworkStack* resolver = stacks.dns_stack(host);
    if (!resolver || !resolver->configuration6().configured() ||
        !resolve_ipv6_only(*resolver, host, timeout_ms, &address6, cancelled, cancel_context))
      return false;
    *destination = IpAddress(address6);
  }
  if (stop_requested(cancelled, cancel_context)) return false;
  *via = stacks.route(*destination);
  return *via && (!destination->v6 || reaches_ipv6(**via, destination->ipv6));
}

}  // namespace

Status StackSetNetwork::connect(StringView host, uint16_t port, uint32_t timeout_ms, SharedPointer<ITcpSocket>* socket, INetworkStack** stack) {
  return connect(host, port, timeout_ms, socket, stack, nullptr, nullptr);
}

Status StackSetNetwork::connect(StringView host, uint16_t port, uint32_t timeout_ms, SharedPointer<ITcpSocket>* socket, INetworkStack** stack,
                                ServerCancelCheck cancelled, void* cancel_context) {
  IpAddress destination;
  INetworkStack* via = nullptr;
  if (!route_host(stacks_, host, timeout_ms, &destination, &via, cancelled, cancel_context)) return Status::Network;
  *stack = via;
  return open_socket(*via, destination, port, timeout_ms, socket, cancelled, cancel_context);
}

// A service name is asked of the stack that answers for it (the VPN's DNS servers for its domains).
uint32_t StackSetNetwork::lookup_service(StringView name, uint32_t timeout_ms, ArrayView<SrvRecord> out) {
  INetworkStack* resolver = stacks_.dns_stack(name);
  if (!resolver) return 0;
  return lookup_srv(*resolver, name, timeout_ms, out);
}

Status StackSetNetwork::udp_exchange(StringView host, uint16_t port, ConstByteView request, uint32_t timeout_ms, ByteBuffer* reply) {
  IpAddress destination;
  INetworkStack* via = nullptr;
  if (!route_host(stacks_, host, timeout_ms, &destination, &via)) return Status::Network;
  return exchange(*via, destination, port, request, timeout_ms, reply);
}

}  // namespace network
