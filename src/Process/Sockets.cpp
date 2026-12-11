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

#include "Process/Sockets.hpp"
#include "Utility/Move.hpp"

namespace process {

using network::IpAddress;
using network::Ipv4Address;
using network::Ipv6Address;
using network::IpFamilies;

namespace {
SocketManager* g_sockets = nullptr;
constexpr uint32_t kSuccess = 0, kInvalidHandle = 0xC0000008u, kInvalidParameter = 0xC000000Du, kConnectionRefused = 0xC0000236u,
                   kAddressAlreadyInUse = 0xC000020Au, kConnectionReset = 0xC0000050u, kNoSuchDevice = 0xC000000Eu, kInvalidConnection = 0xC0000140u,
                   kTooManyAddresses = 0xC0000209u, kInvalidAddress = 0xC0000141u,
                   kAddressNotAvailable = 0xC0000207u;   // STATUS_INVALID_ADDRESS_COMPONENT: WSAEADDRNOTAVAIL, EADDRNOTAVAIL

// ::ffff:a.b.c.d (RFC 4291 2.5.5.2)
bool is_v4_mapped(const Ipv6Address& a) {
  for (int i = 0; i < 10; ++i)
    if (a.bytes[i] != 0) return false;
  return a.bytes[10] == 0xFF && a.bytes[11] == 0xFF;
}
}  // namespace

SocketManager* system_sockets() { return g_sockets; }
void set_system_sockets(SocketManager* manager) { g_sockets = manager; }

bool SocketManager::to_network(const Socket& s, const IpAddress& program, IpAddress* out) {
  if (!s.ipv6) {
    if (program.v6) return false;
    *out = program;
    return true;
  }
  if (!program.v6) return false;  // (an IPv6 socket is given sockaddr_in6 only; ws2_32 checks the family first)
  if (is_v4_mapped(program.ipv6)) {
    if (s.v6_only) return false;
    *out = IpAddress(Ipv4Address::make(program.ipv6.bytes[12], program.ipv6.bytes[13], program.ipv6.bytes[14], program.ipv6.bytes[15]));
    return true;
  }
  *out = program;
  return true;
}

IpAddress SocketManager::to_program(const Socket& s, const IpAddress& address) {
  if (!s.ipv6 || address.v6) return address;
  const uint32_t v = address.ipv4.value();
  return IpAddress(Ipv6Address::make(0, 0, 0, 0, 0, 0xFFFF, uint16_t(v >> 16), uint16_t(v)));
}

IpFamilies SocketManager::families_of(const Socket& s) {
  if (!s.ipv6) return IpFamilies::V4;
  return s.v6_only ? IpFamilies::V6 : IpFamilies::Both;
}

SocketManager::Created SocketManager::create(SocketProto proto, bool ipv6) {
  Created result;
  for (uint32_t i = 0; i < kCapacity; ++i) {
    Socket& s = sockets_[i];
    if (s.used) continue;
    s = Socket();
    s.used = true;
    s.references = 1;
    s.proto = proto;
    s.ipv6 = ipv6;
    result.id = i + 1;
    return result;
  }
  result.status = 0xC000009Au;  // STATUS_INSUFFICIENT_RESOURCES
  return result;
}

SocketManager::Created SocketManager::create_raw(bool ipv6, uint8_t protocol, bool echo) {
  const Created result = create(SocketProto::Udp, ipv6);
  Socket* s = at(result.id);
  if (!s) return result;
  s->raw = true;
  s->raw_echo = echo;
  s->raw_protocol = protocol;
  // A raw socket hears packets from the moment it is made, so it is opened on an interface at once if there is one (an echo socket only has something
  // to hear once it has an identifier, which bind() or its first send gives it).
  if (!echo)
    if (network::INetworkStack* stack = stack_for(*s, IpAddress())) (void)open_udp(*s, *stack, 0);
  return result;
}

void SocketManager::apply_raw_options(uint32_t id) {
  Socket* s = at(id);
  if (!s || !s->raw_socket) return;
  s->raw_socket->set_header_included(s->options.header_included);
  s->raw_socket->set_hop_limit(s->options.hop_limit);
  s->raw_socket->set_blocked_types(ArrayView<const uint32_t>(s->options.blocked_types));
}

void SocketManager::add_ref(uint32_t id) {
  if (Socket* s = at(id)) ++s->references;
}

void SocketManager::release(uint32_t id) {
  Socket* s = at(id);
  if (!s || s->references == 0) return;
  if (--s->references == 0) {
    if (s->tcp) s->tcp->close();
    if (s->udp) s->udp->close();
    s->raw_socket = SharedPointer<network::IRawSocket>();
    if (s->pending_accept) s->pending_accept->close();  // accepted off the network but never given to the program: let it go too
    *s = Socket();
  }
}

network::INetworkStack* SocketManager::stack_for(Socket& s, const IpAddress& destination) {
  if (s.stack) return s.stack;
  // The machine's routing decides (IStackProvider::route): an interface on the destination's own link or subnet, else the first one that
  // reaches beyond itself; through the VPN for what it carries, and nowhere when its kill switch forbids it. A socket that has not said
  // where yet gets an interface with an address of a family it takes.
  s.stack = stacks_.route(destination, families_of(s));
  // The loopback (127.0.0.0/8, ::1) needs no address of an interface: with none configured yet any stack carries it, as does a listener waiting for it.
  if (!s.stack && (destination.is_loopback() || destination.is_unspecified()))
    for (uint32_t i = 0; i < stacks_.count() && !s.stack; ++i) s.stack = stacks_.at(i);
  return s.stack;
}

uint32_t SocketManager::open_udp(Socket& s, network::INetworkStack& stack, uint16_t port) {
  if (s.raw) {
    s.raw_socket = stack.raw_open(s.ipv6, s.raw_protocol, s.raw_echo ? network::RawKind::Echo : network::RawKind::Packets, port);
    if (!s.raw_socket) return kAddressAlreadyInUse;
    s.raw_socket->set_header_included(s.options.header_included);
    s.raw_socket->set_hop_limit(s.options.hop_limit);
    s.raw_socket->set_blocked_types(ArrayView<const uint32_t>(s.options.blocked_types));
    s.udp = s.raw_socket;
    return kSuccess;
  }
  s.udp = stack.udp_open_at(s.bound_local, port, families_of(s));
  return s.udp ? kSuccess : kAddressAlreadyInUse;
}

// The interface that has `local` as one of its addresses (a socket bound to it lives there), or null.
network::INetworkStack* SocketManager::stack_with(const IpAddress& local) const {
  for (uint32_t i = 0; i < stacks_.count(); ++i) {
    network::INetworkStack* stack = stacks_.at(i);
    if (stack && stack->has_address(local)) return stack;
  }
  return nullptr;
}

bool SocketManager::is_group_address(const IpAddress& address) const {
  if (address.is_multicast()) return true;
  if (address.v6) return false;
  if (address.ipv4.is_limited_broadcast()) return true;
  for (uint32_t i = 0; i < stacks_.count(); ++i) {
    network::INetworkStack* stack = stacks_.at(i);
    if (!stack) continue;
    network::InterfaceAddress list[2 + 2 * network::INetworkStack::kMaxSecondaryAddresses];      // (both primary addresses and every secondary one)
    const uint32_t n = stack->addresses(ArrayView<network::InterfaceAddress>(list));
    for (uint32_t k = 0; k < n && k < sizeof(list) / sizeof(list[0]); ++k) {
      const network::InterfaceAddress& a = list[k];
      if (a.address.v6 || a.prefix_length >= 31) continue;      // (a /31 or /32 has no broadcast address, RFC 3021)
      const uint32_t host = 0xFFFFFFFFu >> a.prefix_length;
      if (address.ipv4.value() == (a.address.ipv4.value() | host)) return true;
    }
  }
  return false;
}

// Linux's raw_bind and rawv6_bind (ping_bind for an echo socket): the address has to be one of this host's (the loopback ones too), or of IPv4 a
// group or broadcast one, or of IPv6 a group one; the socket then hears only packets sent to it and, but for a group or broadcast address, sends
// from it. IP_FREEBIND, IP_TRANSPARENT and net.ipv4.ip_nonlocal_bind are not kept by this stack (as for every other socket here): an address that
// is not local is refused. A raw socket may be bound again (raw_bind has no "bound already"); an echo socket may not.
uint32_t SocketManager::bind_raw(Socket& s, const IpAddress& local, uint16_t port) {
  if (s.bound && s.raw_echo) return kAddressAlreadyInUse;
  const bool group = !local.is_unspecified() && is_group_address(local);
  network::INetworkStack* stack = nullptr;
  if (local.is_unspecified() || local.is_loopback() || group) {
    stack = stack_for(s, local.is_loopback() ? local : IpAddress());
  } else {
    stack = stack_with(local);
    if (!stack) [[unlikely]] return kAddressNotAvailable;   // (no interface has it)
  }
  if (!stack) [[unlikely]] return kNoSuchDevice;
  if (s.stack != stack) {      // (opened on another interface when it was made: it lives where its address is from now on)
    if (s.udp) s.udp->close();
    s.udp.reset();
    s.raw_socket = SharedPointer<network::IRawSocket>();
    s.stack = stack;
  }
  if (!s.udp) {
    if (const uint32_t status = open_udp(s, *stack, port); status != kSuccess) [[unlikely]] return status;
    if (s.udp_connected) s.raw_socket->set_peer(s.peer_address);      // (connected before it was bound: the new one hears the same peer)
  }
  s.bound_local = local.is_unspecified() ? IpAddress() : local;
  s.raw_socket->set_local(s.bound_local, !group);
  s.bound_port = s.udp->local_port();
  s.bound = true;
  return kSuccess;
}

uint32_t SocketManager::bind(uint32_t id, const IpAddress& address, uint16_t port) {
  // An unspecified address takes any of the interface's; a specific one must be an address of some interface (any of its addresses: the primary
  // one or a secondary one), which the socket then lives on, hears only packets to, and sends from. A loopback address is every interface's.
  Socket* s = at(id);
  if (!s) return kInvalidHandle;
  if (s->raw && s->ipv6 && address.v6 && is_v4_mapped(address.ipv6)) [[unlikely]] return kAddressNotAvailable;   // (IPV6_ADDR_MAPPED: rawv6_bind)
  IpAddress local;
  if (!to_network(*s, address, &local)) return kInvalidAddress;
  if (s->raw) return bind_raw(*s, local, port);
  if (s->bound) return kAddressAlreadyInUse;
  network::INetworkStack* stack = nullptr;
  if (local.is_unspecified() || local.is_loopback()) {
    stack = stack_for(*s, local.is_loopback() ? local : IpAddress());
  } else {
    stack = stack_with(local);
    if (!stack) [[unlikely]] return kAddressNotAvailable;   // (no interface has it)
    if (s->stack && s->stack != stack) [[unlikely]] return kAddressNotAvailable;   // (a raw socket opened on another one already)
    s->stack = stack;
  }
  if (!stack) return kNoSuchDevice;
  s->bound_local = local.is_unspecified() ? IpAddress() : local;
  if (s->proto == SocketProto::Udp) {
    if (const uint32_t status = open_udp(*s, *stack, port); status != kSuccess) return status;
    s->bound_port = s->udp->local_port();
  } else {
    s->bound_port = port;  // a TCP bind is only realised by the later listen() (this network stack has no separate "reserve a port" step)
  }
  s->bound = true;
  return kSuccess;
}

uint32_t SocketManager::connect(uint32_t id, const IpAddress& address, uint16_t port, bool* would_block) {
  *would_block = false;
  Socket* s = at(id);
  if (!s) return kInvalidHandle;
  IpAddress destination;
  if (!to_network(*s, address, &destination)) return kInvalidAddress;
  if (s->proto == SocketProto::Udp) {
    network::INetworkStack* stack = stack_for(*s, destination);
    if (!stack) return kNoSuchDevice;
    if (!s->udp)
      if (const uint32_t status = open_udp(*s, *stack, 0); status != kSuccess) return status;
    s->udp_connected = true;
    s->peer_address = destination;
    s->peer_port = port;
    if (s->raw_socket) s->raw_socket->set_peer(destination);      // (a raw socket hears only its peer from now on: raw_v4_match's inet_daddr)
    return kSuccess;
  }
  if (s->tcp) {
    // A connect already under way (this is socket_wait's retry loop calling back in, not just a program calling connect() twice): report how it is doing
    // instead of starting a second one, which would abandon the first mid-handshake every time this is called again.
    if (s->tcp->failed()) return kConnectionRefused;
    if (!s->tcp->is_connected()) *would_block = true;
    return kSuccess;
  }
  network::INetworkStack* stack = stack_for(*s, destination);
  if (!stack) return kNoSuchDevice;
  if (!s->bound_local.is_unspecified() && s->bound_local.v6 != destination.v6) return kInvalidAddress;   // (bound to an address of the other version)
  s->tcp = stack->tcp_open();
  if (s->tcp && !s->tcp->bind_address(s->bound_local)) { s->tcp.reset(); return kAddressNotAvailable; }   // (the address went away since bind())
  if (!s->tcp || !s->tcp->connect_ip(destination, port)) { s->tcp.reset(); return kTooManyAddresses; }
  s->peer_address = destination;
  s->peer_port = port;
  *would_block = true;  // the handshake is not done yet; the caller polls is_connected()/failed() itself (there is no separate "wait for connect" service)
  return kSuccess;
}

bool SocketManager::arrival(uint32_t id, const IpAddress& sender, IpAddress* destination, uint32_t* interface_index) {
  Socket* s = at(id);
  if (!s) return false;
  IpAddress from = sender;      // as the network has it: an IPv4 host seen through an IPv6 socket is IPv4
  if (sender.v6 && is_v4_mapped(sender.ipv6))
    from = IpAddress(Ipv4Address::make(sender.ipv6.bytes[12], sender.ipv6.bytes[13], sender.ipv6.bytes[14], sender.ipv6.bytes[15]));
  if (from.is_loopback()) {
    *destination = to_program(*s, s->last_to.v6 == from.v6 && s->last_to.is_loopback() ? s->last_to : from);
    *interface_index = 1;
    return true;
  }
  uint32_t index = 0;
  for (uint32_t i = 0; i < stacks_.count(); ++i)
    if (stacks_.at(i) == s->stack) index = i;
  *interface_index = 2 + index;
  IpAddress local = from.v6 ? IpAddress(network::kIpv6Any) : IpAddress(network::kAnyAddress);
  if (!s->last_to.is_unspecified() && s->last_to.v6 == from.v6) {
    local = s->last_to;      // (where the last datagram taken was sent: one of the interface's addresses, or a broadcast or group address)
  } else if (s->stack) {
    if (from.v6) {
      const network::Ipv6Configuration c6 = s->stack->configuration6();
      local = IpAddress(from.ipv6.is_link_local() || !c6.global_ready ? c6.link_local : c6.global);
    } else {
      local = IpAddress(s->stack->configuration().address);
    }
  }
  *destination = to_program(*s, local);
  return true;
}

bool SocketManager::disconnect(uint32_t id) {
  Socket* s = at(id);
  if (!s || s->proto != SocketProto::Udp) return false;
  s->udp_connected = false;
  s->peer_address = IpAddress();
  s->peer_port = 0;
  if (s->raw && s->raw_socket) {
    s->raw_socket->set_peer(IpAddress());
    s->raw_socket->set_local(IpAddress(), false);
    s->bound_local = IpAddress();
  }
  return true;
}

void SocketManager::raw_take_route_source(uint32_t id) {
  Socket* s = at(id);
  if (!s || !s->raw || !s->raw_socket || !s->udp_connected || !s->stack || !s->bound_local.is_unspecified()) return;
  const IpAddress& peer = s->peer_address;
  IpAddress source = peer.is_loopback() ? peer : s->stack->source_address(peer);
  if (source.is_unspecified() || source.v6 != peer.v6) return;      // (no address yet: it stays unbound, as with no route)
  s->bound_local = source;
  s->raw_socket->set_local(source, true);
}

uint32_t SocketManager::listen(uint32_t id, uint32_t backlog) {
  (void)backlog;  // the stack keeps up to 8 pending connections regardless of what is asked for
  Socket* s = at(id);
  if (!s || s->proto != SocketProto::Tcp) return s ? kInvalidParameter : kInvalidHandle;
  if (!s->tcp) {
    network::INetworkStack* stack = stack_for(*s, IpAddress());
    if (!stack) return kNoSuchDevice;
    s->tcp = stack->tcp_open();
    if (!s->tcp) return kAddressAlreadyInUse;
    if (!s->tcp->bind_address(s->bound_local)) { s->tcp.reset(); return kAddressNotAvailable; }
  }
  if (!s->tcp->listen_families(s->bound_port, families_of(*s))) return kAddressAlreadyInUse;
  s->listening = true;
  return kSuccess;
}

uint32_t SocketManager::accept(uint32_t id, uint32_t* out_id, IpAddress* peer_address, uint16_t* peer_port, bool* would_block) {
  *would_block = false;
  Socket* s = at(id);
  if (!s || !s->listening) return s ? kInvalidParameter : kInvalidHandle;
  SharedPointer<network::ITcpSocket> accepted = s->pending_accept ? util::move(s->pending_accept) : s->tcp->accept();
  if (!accepted) {
    *would_block = true;  // the caller (an NT service) loops calling this again, unless the socket is non-blocking: see socket_wait in WindowsSockets.cpp
    return kSuccess;
  }
  for (uint32_t i = 0; i < kCapacity; ++i) {
    Socket& child = sockets_[i];
    if (child.used) continue;
    child = Socket();
    child.used = true;
    child.references = 1;
    child.proto = SocketProto::Tcp;
    child.ipv6 = s->ipv6;
    child.v6_only = s->v6_only;
    child.bound = true;
    child.stack = s->stack;
    child.tcp = util::move(accepted);
    child.peer_address = child.tcp->remote_ip();
    child.peer_port = child.tcp->remote_port();
    *out_id = i + 1;
    *peer_address = to_program(child, child.peer_address);
    *peer_port = child.peer_port;
    return kSuccess;
  }
  return 0xC000009Au;  // STATUS_INSUFFICIENT_RESOURCES: accepted on the network, but there is no descriptor slot free for it
}

uint32_t SocketManager::send(uint32_t id, ConstByteView data, const IpAddress* address, const uint16_t* port, uint32_t* sent, bool* would_block,
                             const IpAddress* source) {
  *sent = 0;
  *would_block = false;
  Socket* s = at(id);
  if (!s) return kInvalidHandle;
  if (s->proto == SocketProto::Udp) {
    IpAddress to = s->peer_address;
    uint16_t to_port = s->peer_port;
    if (address) {
      if (!to_network(*s, *address, &to)) return kInvalidAddress;
      to_port = *port;
    } else if (!s->udp_connected) {
      return kInvalidConnection;
    }
    network::INetworkStack* stack = stack_for(*s, to);
    if (!stack) return kNoSuchDevice;
    if (!s->udp)
      if (const uint32_t status = open_udp(*s, *stack, 0); status != kSuccess) return status;
    if (data.size() > (s->raw ? network::kMtu : to.v6 ? 1452u : 1472u)) return kInvalidParameter;  // what fits one Ethernet frame without fragmenting (WSAEMSGSIZE is not told apart)
    if (s->raw && s->raw_socket) {
      // The source: the pktinfo one, else the bound one (but for a group or broadcast address), else the route's. Linux's route lookup refuses a
      // source that is not (or no longer) local: ENETUNREACH over IPv4, and ip6_datagram_send_ctl EINVAL for a pktinfo one over IPv6.
      IpAddress from;
      if (source && !source->is_unspecified() && !to_network(*s, *source, &from)) [[unlikely]] return kInvalidParameter;
      const bool named = !from.is_unspecified();
      const IpAddress& checked = named ? from : s->bound_local;
      if (!checked.is_unspecified() && (named || !is_group_address(checked)) && !checked.is_loopback() && !stack->has_address(checked)) [[unlikely]]
        return checked.v6 ? (named ? kInvalidParameter : kAddressNotAvailable) : kNoSuchDevice;
      if (!s->raw_socket->send_from_to(from, to, data)) { *would_block = true; return kSuccess; }
      *sent = uint32_t(data.size());
      return kSuccess;
    }
    if (!s->udp->send_to_ip(to, to_port, data)) { *would_block = true; return kSuccess; }  // the stack's own send queue is momentarily full: try again shortly
    *sent = uint32_t(data.size());
    return kSuccess;
  }
  if (!s->tcp) return kInvalidConnection;
  if (s->tcp->failed()) return kConnectionReset;
  const uint32_t n = s->tcp->send(data);
  if (n == 0 && !data.empty()) { *would_block = true; return kSuccess; }  // the send buffer is full; the caller waits (unless non-blocking) and tries again
  *sent = n;
  return kSuccess;
}

uint32_t SocketManager::receive(uint32_t id, ByteView buffer, uint32_t* got, IpAddress* from_address, uint16_t* from_port, bool* would_block, bool* peer_closed,
                                uint32_t* datagram_length) {
  *got = 0;
  *would_block = false;
  if (peer_closed) *peer_closed = false;
  if (datagram_length) *datagram_length = 0;
  Socket* s = at(id);
  if (!s) return kInvalidHandle;
  if (s->proto == SocketProto::Udp) {
    if (s->held_datagram) {      // the datagram a peek() looked at comes first, and is taken now
      const uint32_t n = s->held_count() < buffer.size() ? s->held_count() : uint32_t(buffer.size());
      buffer.first(n).copy_from(s->held->view().first(n));
      *got = n;
      if (datagram_length) *datagram_length = s->held_count();
      if (from_address) *from_address = to_program(*s, s->held_from);
      if (from_port) *from_port = s->held_port;
      s->last_to = s->held_to;
      s->held_datagram = false;
      s->held->clear();
      return kSuccess;
    }
    if (!s->udp) { *would_block = true; return kSuccess; }  // nothing bound or connected yet: nothing can have arrived
    IpAddress sender;
    uint16_t sender_port = 0;
    uint32_t length = 0;
    if (!s->udp->receive_from_to(buffer, &sender, &sender_port, &s->last_to, &length)) { *would_block = true; return kSuccess; }
    *got = length < buffer.size() ? length : uint32_t(buffer.size());
    if (datagram_length) *datagram_length = length;
    if (from_address) *from_address = to_program(*s, sender);
    if (from_port) *from_port = sender_port;
    return kSuccess;
  }
  if (!s->tcp) return kInvalidConnection;
  if (s->held_count() != 0) {      // what a peek() looked at comes first (also from a connection that broke since: it had arrived)
    const uint32_t n = s->held_count() < buffer.size() ? s->held_count() : uint32_t(buffer.size());
    buffer.first(n).copy_from(s->held->view().subview(s->held_start, n));
    s->held_start += n;
    if (s->held_count() == 0) { s->held->clear(); s->held_start = 0; }
    *got = n;
    if (from_address) *from_address = to_program(*s, s->peer_address);
    if (from_port) *from_port = s->peer_port;
    return kSuccess;
  }
  if (s->tcp->failed()) return kConnectionReset;
  const uint32_t n = s->tcp->receive(buffer);
  if (n == 0) {
    if (s->tcp->peer_closed()) { if (peer_closed) *peer_closed = true; return kSuccess; }  // orderly close: recv() returns 0, like the real one
    *would_block = true;
    return kSuccess;
  }
  *got = n;
  if (from_address) *from_address = to_program(*s, s->peer_address);
  if (from_port) *from_port = s->peer_port;
  return kSuccess;
}

uint32_t SocketManager::peek(uint32_t id, ByteView buffer, uint32_t* got, IpAddress* from_address, uint16_t* from_port, bool* would_block, bool* peer_closed,
                             allocators::IAllocator& allocator, uint32_t* datagram_length) {
  *got = 0;
  *would_block = false;
  if (peer_closed) *peer_closed = false;
  if (datagram_length) *datagram_length = 0;
  Socket* s = at(id);
  if (!s) return kInvalidHandle;
  if (s->proto == SocketProto::Tcp && !s->tcp) return kInvalidConnection;
  if (!s->held) {
    s->held = UniquePointer<ByteBuffer>::make(allocator, allocator);
    if (!s->held) return 0xC000009Au;  // STATUS_INSUFFICIENT_RESOURCES
  }
  ByteBuffer& held = *s->held;
  if (s->proto == SocketProto::Udp) {
    if (!s->held_datagram) {
      if (!s->udp) { *would_block = true; return kSuccess; }
      constexpr uint32_t kLargest = 1472;      // (what one frame carries; the stack puts no datagram together from fragments)
      held.clear();
      if (!held.put_zeros(kLargest)) return 0xC000009Au;
      uint32_t length = 0;
      if (!s->udp->receive_from_to(held.writable_view(), &s->held_from, &s->held_port, &s->held_to, &length)) {
        held.clear();
        *would_block = true;
        return kSuccess;
      }
      held.truncate(length < kLargest ? length : kLargest);
      s->held_start = 0;
      s->held_datagram = true;
    }
    const uint32_t n = s->held_count() < buffer.size() ? s->held_count() : uint32_t(buffer.size());
    buffer.first(n).copy_from(held.view().first(n));
    *got = n;
    s->last_to = s->held_to;
    if (datagram_length) *datagram_length = s->held_count();
    if (from_address) *from_address = to_program(*s, s->held_from);
    if (from_port) *from_port = s->held_port;
    return kSuccess;
  }
  // A stream: more is taken from the stack until as much is held as was asked for (or as may be held), then handed out without being let go.
  const uint32_t wanted = buffer.size() < kMostHeld ? uint32_t(buffer.size()) : kMostHeld;
  if (s->held_count() < wanted && !s->tcp->failed()) {
    if (s->held_start != 0) {      // (what was received already makes room at the front)
      ByteView all = held.writable_view();
      const uint32_t kept = s->held_count();
      for (uint32_t i = 0; i < kept; ++i) all[i] = all[s->held_start + i];
      held.truncate(kept);
      s->held_start = 0;
    }
    const uint32_t before = uint32_t(held.size());
    if (!held.put_zeros(wanted - before)) return 0xC000009Au;
    const uint32_t more = s->tcp->receive(held.writable_view().subview(before, wanted - before));
    held.truncate(before + more);
  }
  if (s->held_count() == 0) {
    if (s->tcp->failed()) return kConnectionReset;
    if (s->tcp->peer_closed()) { if (peer_closed) *peer_closed = true; return kSuccess; }
    *would_block = true;
    return kSuccess;
  }
  const uint32_t n = s->held_count() < buffer.size() ? s->held_count() : uint32_t(buffer.size());
  buffer.first(n).copy_from(held.view().subview(s->held_start, n));
  *got = n;
  if (from_address) *from_address = to_program(*s, s->peer_address);
  if (from_port) *from_port = s->peer_port;
  return kSuccess;
}

uint32_t SocketManager::shutdown(uint32_t id, uint32_t how) {
  Socket* s = at(id);
  if (!s) return kInvalidHandle;
  if (s->proto != SocketProto::Tcp || !s->tcp) return kInvalidConnection;
  if (how == 1 || how == 2) s->tcp->close();  // SD_SEND / SD_BOTH: there is no separate "stop reading", so SD_RECEIVE alone does nothing extra
  return kSuccess;
}

bool SocketManager::set_non_blocking(uint32_t id, bool on) {
  Socket* s = at(id);
  if (!s) return false;
  s->non_blocking = on;
  return true;
}

bool SocketManager::is_non_blocking(uint32_t id) const {
  const Socket* s = at(id);
  return s && s->non_blocking;
}

uint32_t SocketManager::set_v6_only(uint32_t id, bool on) {
  Socket* s = at(id);
  if (!s) return kInvalidHandle;
  if (!s->ipv6) return kInvalidParameter;  // (WSAEINVAL, as for IPPROTO_IPV6 options on an AF_INET socket)
  if (s->bound || s->tcp || s->udp) return kInvalidParameter;  // too late: the versions it takes are fixed in the network stack already
  s->v6_only = on;
  return kSuccess;
}

bool SocketManager::v6_only(uint32_t id) const {
  const Socket* s = at(id);
  return s && s->ipv6 && s->v6_only;
}

bool SocketManager::is_ipv6(uint32_t id) const {
  const Socket* s = at(id);
  return s && s->ipv6;
}

bool SocketManager::local_name(uint32_t id, IpAddress* address, uint16_t* port) {
  const Socket* s = at(id);
  if (!s) return false;
  const bool has_peer = s->proto == SocketProto::Udp ? s->udp_connected : !!s->tcp && !s->listening;
  IpAddress local = s->ipv6 && (!has_peer || s->peer_address.v6) ? IpAddress(network::kIpv6Any) : IpAddress(network::kAnyAddress);
  const IpAddress connection_local = s->proto == SocketProto::Tcp && s->tcp ? s->tcp->local_ip() : IpAddress();
  if (!s->bound_local.is_unspecified()) {
    local = s->bound_local;      // (bound to one address: it is the socket's, connected or not)
  } else if (has_peer && !connection_local.is_unspecified()) {
    local = connection_local;    // (a connection: the address it was reached on or left from)
  } else if (s->stack && has_peer) {
    // The address this socket's packets leave from: the loopback for a loopback peer, else the one the interface's source selection picks for the peer.
    const IpAddress& peer = s->peer_address;
    const IpAddress picked = s->stack->source_address(peer);
    if (!picked.is_unspecified() && picked.v6 == peer.v6) {
      local = picked;
    } else if (peer.is_loopback()) {
      local = peer;
    } else if (peer.v6) {
      const network::Ipv6Configuration c6 = s->stack->configuration6();
      local = IpAddress(peer.ipv6.is_link_local() || !c6.global_ready ? c6.link_local : c6.global);
    } else {
      local = IpAddress(s->stack->configuration().address);
    }
  } else if (s->stack && !s->ipv6 && !(s->raw && !s->raw_echo)) {
    local = IpAddress(s->stack->configuration().address);
  }
  // (a raw socket's name is its bound address, inet_rcv_saddr: the any address while it has none, connected or not; connect() gave it one)
  if (s->raw && !s->raw_echo) local = s->bound_local.is_unspecified() ? (s->ipv6 ? IpAddress(network::kIpv6Any) : IpAddress(network::kAnyAddress)) : s->bound_local;
  *address = to_program(*s, local);
  const uint16_t host_port = s->proto == SocketProto::Udp ? (s->udp ? s->udp->local_port() : s->bound_port) : (s->tcp ? s->tcp->local_port() : s->bound_port);
  *port = host_port;
  return true;
}

bool SocketManager::interface_configuration(uint32_t index, network::IpConfiguration* out) const {
  if (index >= stacks_.count()) return false;
  network::INetworkStack* stack = stacks_.at(index);
  *out = stack ? stack->configuration() : network::IpConfiguration();
  return true;
}

bool SocketManager::interface_configuration6(uint32_t index, network::Ipv6Configuration* out) const {
  if (index >= stacks_.count()) return false;
  network::INetworkStack* stack = stacks_.at(index);
  *out = stack ? stack->configuration6() : network::Ipv6Configuration();
  return true;
}

SharedPointer<network::IFrameTap> SocketManager::open_frame_tap(uint32_t index) const {
  network::INetworkStack* stack = index < stacks_.count() ? stacks_.at(index) : nullptr;
  return stack ? stack->frame_open() : SharedPointer<network::IFrameTap>();
}

bool SocketManager::interface_promiscuous(uint32_t index) const {
  network::INetworkStack* stack = index < stacks_.count() ? stacks_.at(index) : nullptr;
  return stack && stack->promiscuous();
}

bool SocketManager::interface_all_multicast(uint32_t index) const {
  network::INetworkStack* stack = index < stacks_.count() ? stacks_.at(index) : nullptr;
  return stack && stack->all_multicast();
}

bool SocketManager::interface_mac(uint32_t index, hardware::MacAddress* out) const {
  if (index >= stacks_.count()) return false;
  network::INetworkStack* stack = stacks_.at(index);
  *out = stack ? stack->mac_address() : hardware::MacAddress{};
  return true;
}

bool SocketManager::has_ipv6_route() const {
  for (uint32_t i = 0; i < stacks_.count(); ++i) {
    const network::INetworkStack* stack = stacks_.at(i);
    if (!stack) continue;
    const network::Ipv6Configuration c6 = stack->configuration6();
    if (c6.global_ready && !c6.router.is_unspecified()) return true;
  }
  return false;
}

bool SocketManager::start_lookup(StringView name, bool ipv6, NameLookup* lookup) const {
  *lookup = NameLookup();
  for (uint32_t i = 0; i < stacks_.count() && lookup->count < NameLookup::kMaxQueries; ++i) {
    network::INetworkStack* stack = stacks_.at(i);
    if (!stack) continue;
    const network::IpConfiguration c = stack->configuration();
    const network::Ipv6Configuration c6 = stack->configuration6();
    const bool has_server = (c.configured() && !c.dns.is_unspecified()) || (c6.configured() && !c6.dns.is_unspecified());
    if (!has_server) continue;
    SharedPointer<network::IDnsQuery> query = ipv6 ? stack->dns().query_aaaa(name) : stack->dns().query(name);
    if (!query) return false;  // not a valid name (the same for every interface) or out of memory
    lookup->queries[lookup->count++] = util::move(query);
  }
  return lookup->count != 0;
}

SocketManager::LookupResult SocketManager::lookup_result(const NameLookup& lookup, IpAddress* address) const {
  bool pending = false;
  for (uint32_t i = 0; i < lookup.count; ++i) {
    const network::DnsStatus status = lookup.queries[i]->status();
    if (status == network::DnsStatus::Resolved) {
      *address = lookup.queries[i]->ip_address();
      return LookupResult::Found;
    }
    pending |= status == network::DnsStatus::Pending;
  }
  return pending ? LookupResult::Pending : LookupResult::NotFound;
}

bool SocketManager::start_reverse_lookup(const network::IpAddress& address, NameLookup* lookup) const {
  *lookup = NameLookup();
  char reverse[80];
  if (network::reverse_lookup_name(address, ArrayView<char>(reverse)) == 0) [[unlikely]] return false;
  for (uint32_t i = 0; i < stacks_.count() && lookup->count < NameLookup::kMaxQueries; ++i) {
    network::INetworkStack* stack = stacks_.at(i);
    if (!stack) continue;
    const network::IpConfiguration c = stack->configuration();
    const network::Ipv6Configuration c6 = stack->configuration6();
    const bool has_server = (c.configured() && !c.dns.is_unspecified()) || (c6.configured() && !c6.dns.is_unspecified()) ||
                            stack->dns().has_domain_server(StringView(reverse));
    if (!has_server) continue;
    SharedPointer<network::IDnsQuery> query = stack->dns().query_ptr(address);
    if (!query) [[unlikely]] return false;
    lookup->queries[lookup->count++] = util::move(query);
  }
  return lookup->count != 0;
}

SocketManager::LookupResult SocketManager::reverse_lookup_result(const NameLookup& lookup, ArrayView<char> name, uint32_t* length) const {
  bool pending = false, no_name = false, no_record = false;
  for (uint32_t i = 0; i < lookup.count; ++i) {
    const network::DnsStatus status = lookup.queries[i]->status();
    if (status == network::DnsStatus::Resolved) {
      const uint32_t n = lookup.queries[i]->host_name(name);
      if (n != 0) {
        *length = n;
        return LookupResult::Found;
      }
    }
    pending |= status == network::DnsStatus::Pending;
    if (status == network::DnsStatus::NotFound) {
      const bool nxdomain = lookup.queries[i]->no_such_name();
      no_name |= nxdomain;
      no_record |= !nxdomain;
    }
  }
  if (pending) return LookupResult::Pending;
  if (no_record) return LookupResult::NoRecord;      // (some network knows the name: it has no PTR record)
  return no_name ? LookupResult::NotFound : LookupResult::Failed;
}

bool SocketManager::peer_name(uint32_t id, IpAddress* address, uint16_t* port) {
  const Socket* s = at(id);
  if (!s) return false;
  if (s->proto == SocketProto::Udp ? !s->udp_connected : (!s->tcp || s->listening)) return false;
  *address = to_program(*s, s->peer_address);
  *port = s->peer_port;
  return true;
}

uint32_t SocketManager::readable(uint32_t id) const {
  const Socket* s = at(id);
  if (!s) return 0;
  if (s->proto == SocketProto::Udp) return (s->held_datagram ? 1 : 0) + (s->udp ? s->udp->pending() : 0);
  return s->held_count() + (s->tcp ? s->tcp->available() : 0);
}

void SocketManager::read_state(uint32_t id, uint32_t* available, bool* peer_closed, bool* failed) const {
  *available = readable(id);
  *peer_closed = *failed = false;
  const Socket* s = at(id);
  if (!s || s->proto != SocketProto::Tcp || !s->tcp || s->listening) return;
  *peer_closed = s->tcp->peer_closed();
  *failed = s->tcp->failed();
}

bool SocketManager::is_tcp(uint32_t id) const {
  const Socket* s = at(id);
  return s && s->proto == SocketProto::Tcp;
}

bool SocketManager::ready_to_read(uint32_t id) const {
  const Socket* s = at(id);
  if (!s) return false;
  if (s->held_count() != 0 || s->held_datagram) return true;      // (what a peek() holds can be received)
  if (s->proto == SocketProto::Udp) return s->udp && s->udp->pending() > 0;
  if (!s->tcp) return false;
  if (s->listening) {
    if (!s->pending_accept) s->pending_accept = s->tcp->accept();  // cached (see the Socket struct): never drops a connection that arrived
    return bool(s->pending_accept);
  }
  return s->tcp->available() > 0 || s->tcp->peer_closed() || s->tcp->failed();
}

bool SocketManager::ready_to_write(uint32_t id) const {
  const Socket* s = at(id);
  if (!s) return false;
  if (s->proto == SocketProto::Udp) return true;
  if (!s->tcp) return true;  // not connected yet: select() for a connecting socket resolves on failure or success either way
  return s->tcp->is_connected() || s->tcp->failed();
}

SocketManager::State SocketManager::state(uint32_t id) const {
  const Socket* s = at(id);
  if (!s) return State::None;
  if (s->proto == SocketProto::Udp) return s->udp_connected ? State::Connected : State::Unconnected;
  if (!s->tcp) return State::Unconnected;
  if (s->listening) return State::Listening;
  if (s->tcp->failed()) [[unlikely]] return State::Failed;
  // (A connection one side of which is closed, or that is closing, is still a connection: what the other side sent can be read, and the end of the stream
  // is read after it.)
  const network::TcpState now = s->tcp->state();
  return now == network::TcpState::SynSent || now == network::TcpState::SynReceived ? State::Connecting : State::Connected;
}

bool SocketManager::peer_closed(uint32_t id) const {
  const Socket* s = at(id);
  return s && s->proto == SocketProto::Tcp && s->tcp && !s->listening && s->tcp->peer_closed();
}

bool SocketManager::is_bound(uint32_t id) const {
  const Socket* s = at(id);
  return s && s->bound;
}

SocketManager::Options* SocketManager::options(uint32_t id) {
  Socket* s = at(id);
  return s ? &s->options : nullptr;
}

bool SocketManager::has_error(uint32_t id) const {
  const Socket* s = at(id);
  return s && s->proto == SocketProto::Tcp && s->tcp && s->tcp->failed();
}

}  // namespace process
