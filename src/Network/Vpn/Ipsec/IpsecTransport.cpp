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

#include "Network/Vpn/Ipsec/IpsecTransport.hpp"

namespace network::vpn::ipsec {

namespace {
constexpr uint8_t kProtocolEsp = 50;
constexpr uint32_t kUdpHeader = 8, kIpv4Header = 20, kIpv6Header = 40, kPathMtu = 1500;
// RFC 9329: the stream prefix (4), the most one length field can say (3), and how much may wait to be sent or to be taken.
constexpr uint8_t kStreamPrefix[6] = {'I', 'K', 'E', 'T', 'C', 'P'};
constexpr uint32_t kMaxFrame = 0xFFFF, kMaxQueued = 256 * 1024, kReadChunk = 4096;

// Drops the first `n` bytes of `b` (n <= size), moving the rest to the front. (Forward byte copy: the destination is below the source.)
void drop_front(ByteBuffer& b, uint64_t n) {
  if (n >= b.size()) {
    b.clear();
    return;
  }
  ByteView v = b.writable_view();
  const uint64_t keep = v.size() - n;
  for (uint64_t i = 0; i < keep; ++i) v[i] = v[n + i];
  b.truncate(keep);
}
}  // namespace

bool IpsecTransport::open_tcp(INetworkStack& stack, allocators::IAllocator& allocator, const IpAddress& server, uint16_t port) {
  close();
  stack_ = &stack;
  server_ = server;
  tcp_port_ = port;
  // (Everything goes in the stream: ESP is "encapsulated", IKE is behind the marker.)
  encapsulated_ = ike_nat_port_ = true;
  tcp_ = UniquePointer<TcpStream>::make(allocator, allocator);
  if (!tcp_) [[unlikely]] return false;
  if (!reconnect(stack)) [[unlikely]] {
    close();
    return false;
  }
  return true;
}

bool IpsecTransport::reconnect(INetworkStack& stack) {
  if (!tcp_) [[unlikely]] return false;
  TcpStream& t = *tcp_;
  if (t.socket) t.socket->abort();
  stack_ = &stack;
  t.in.clear();
  t.out.clear();
  t.in_at = t.out_at = 0;
  t.broken = false;
  t.socket = stack.tcp_open();
  if (!t.socket || !t.socket->connect_ip(server_, tcp_port_)) [[unlikely]] {
    t.socket = SharedPointer<ITcpSocket>();
    t.broken = true;
    return false;
  }
  ++t.connections;
  // (4: the originator sends the prefix first on every connection, a new one for an existing IKE SA included.)
  return t.out.append(ConstByteView(kStreamPrefix));
}

bool IpsecTransport::tcp_broken() const {
  if (!tcp_) return false;
  const TcpStream& t = *tcp_;
  return t.broken || !t.socket || t.socket->failed() || t.socket->peer_closed() || t.socket->state() == TcpState::Closed;
}

bool IpsecTransport::tcp_connected() const { return tcp_ && !tcp_broken() && tcp_->socket->is_connected(); }

uint32_t IpsecTransport::tcp_connections() const { return tcp_ ? tcp_->connections : 0; }

// Moves what is queued into the connection, as much as it takes.
void IpsecTransport::tcp_flush() {
  TcpStream& t = *tcp_;
  if (!t.socket || !t.socket->is_connected()) return;
  while (t.out_at < t.out.size()) {
    const uint32_t n = t.socket->send(t.out.view().subview(t.out_at));
    if (n == 0) break;
    t.out_at += n;
  }
  if (t.out_at == t.out.size()) {
    t.out.clear();
    t.out_at = 0;
  } else if (t.out_at >= kMaxQueued / 2) {
    drop_front(t.out, t.out_at);
    t.out_at = 0;
  }
}

bool IpsecTransport::tcp_send_frame(ConstByteView marker, ConstByteView message) {
  TcpStream& t = *tcp_;
  const uint64_t length = 2 + marker.size() + message.size();
  if (t.broken || length > kMaxFrame || t.out.size() - t.out_at > kMaxQueued - length) [[unlikely]] return false;
  const uint8_t head[2] = {static_cast<uint8_t>(length >> 8), static_cast<uint8_t>(length)};
  if (!t.out.append(ConstByteView(head)) || !t.out.append(marker) || !t.out.append(message)) [[unlikely]] return false;
  tcp_flush();
  return true;
}

// The next whole message of the stream. A message longer than `buffer` is skipped.
IpsecTransport::Kind IpsecTransport::tcp_receive(ByteView buffer, ConstByteView* data) {
  TcpStream& t = *tcp_;
  tcp_flush();
  if (t.broken || !t.socket) return Kind::None;
  uint8_t chunk[kReadChunk];
  for (uint32_t n; t.in.size() - t.in_at < kMaxFrame + 2 && (n = t.socket->receive(ByteView(chunk))) > 0;)
    if (!t.in.append(ConstByteView(chunk, n))) [[unlikely]] {
      t.broken = true;
      return Kind::None;
    }
  for (;;) {
    const ConstByteView rest = t.in.view().subview(t.in_at);
    if (rest.size() < 2) break;
    const uint32_t length = (uint32_t{rest[0]} << 8) | rest[1];
    if (length < 2) [[unlikely]] {
      // (3: lengths 0 and 1 are fatal: the stream cannot be followed any more.)
      t.broken = true;
      t.socket->abort();
      return Kind::None;
    }
    if (rest.size() < length) break;
    const ConstByteView message = rest.subview(2, length - 2);
    t.in_at += length;
    Kind kind = Kind::None;
    if (message.size() >= 4 && message[0] == 0 && message[1] == 0 && message[2] == 0 && message[3] == 0) {
      if (message.size() >= 4 + 28 && message.size() - 4 <= buffer.size()) {
        buffer.first(message.size() - 4).copy_from(message.subview(4));
        *data = ConstByteView(buffer.first(message.size() - 4));
        kind = Kind::Ike;
      }
    } else if (message.size() >= 8 && message.size() <= buffer.size()) {
      buffer.first(message.size()).copy_from(message);
      *data = ConstByteView(buffer.first(message.size()));
      kind = Kind::Esp;
    }
    // (Length 2, a NAT keepalive (6.6) and anything too short or too long are skipped.)
    if (kind != Kind::None) {
      if (t.in_at == t.in.size()) {
        t.in.clear();
        t.in_at = 0;
      }
      return kind;
    }
  }
  if (t.in_at == t.in.size()) {
    t.in.clear();
    t.in_at = 0;
  } else if (t.in_at > kMaxFrame) {
    drop_front(t.in, t.in_at);
    t.in_at = 0;
  }
  return Kind::None;
}

bool IpsecTransport::open(INetworkStack& stack, const IpAddress& server, uint16_t ike_port, uint16_t nat_port, bool encapsulated) {
  close();
  stack_ = &stack;
  server_ = server;
  ike_port_ = ike_port;
  nat_port_ = nat_port;
  encapsulated_ = ike_nat_port_ = encapsulated;
  const IpFamilies families = server.v6 ? IpFamilies::V6 : IpFamilies::V4;
  ike_ = stack.udp_open_families(0, families);
  natt_ = stack.udp_open_families(0, families);
  if (!ike_ || !natt_) [[unlikely]] {
    close();
    return false;
  }
  raw_ = stack.raw_open(server.v6, kProtocolEsp, RawKind::Packets, 0);
  return true;
}

bool IpsecTransport::move_to(INetworkStack& stack) {
  if (tcp_) return reconnect(stack);   // (RFC 9329 6.1: a new connection, from the new network)
  const bool encapsulated = encapsulated_, nat_port = ike_nat_port_;
  if (!open(stack, server_, ike_port_, nat_port_, nat_port)) return false;
  encapsulated_ = encapsulated || !raw_;
  ike_nat_port_ = nat_port || encapsulated_;
  return true;
}

bool IpsecTransport::retarget(INetworkStack& stack, const IpAddress& server) {
  if (tcp_) {
    if (&stack == stack_ && server == server_ && !tcp_broken()) return true;
    server_ = server;
    return reconnect(stack);
  }
  if (&stack == stack_ && server.v6 == server_.v6 && ike_ && natt_) {
    server_ = server;
    return true;
  }
  const IpAddress previous = server_;
  server_ = server;
  if (!move_to(stack)) [[unlikely]] {
    server_ = previous;
    return false;
  }
  return true;
}

void IpsecTransport::close() {
  if (tcp_ && tcp_->socket) tcp_->socket->close();
  tcp_ = UniquePointer<TcpStream>();
  if (ike_) ike_->close();
  if (natt_) natt_->close();
  if (raw_) raw_->close();
  ike_ = SharedPointer<IUdpSocket>();
  natt_ = SharedPointer<IUdpSocket>();
  raw_ = SharedPointer<IRawSocket>();
}

IpAddress IpsecTransport::local_address() const {
  if (!stack_) return IpAddress();
  if (server_.v6) return IpAddress(stack_->configuration6().global);
  return IpAddress(stack_->configuration().address);
}

uint16_t IpsecTransport::local_ike_port() const {
  if (tcp_) return tcp_->socket ? tcp_->socket->local_port() : 0;
  const SharedPointer<IUdpSocket>& s = ike_nat_port_ ? natt_ : ike_;
  return s ? s->local_port() : 0;
}

uint32_t IpsecTransport::max_ike_message() const {
  if (tcp_) return kMaxFrame - 2 - 4;
  const uint32_t ip = server_.v6 ? kIpv6Header : kIpv4Header;
  return kPathMtu - ip - kUdpHeader - (ike_nat_port_ ? 4 : 0);
}

uint32_t IpsecTransport::max_esp_packet() const {
  const uint32_t ip = server_.v6 ? kIpv6Header : kIpv4Header;
  return kPathMtu - ip - (encapsulated_ ? kUdpHeader : 0);
}

bool IpsecTransport::send_ike(ConstByteView message) {
  if (tcp_) {
    const uint8_t marker[4] = {};
    return tcp_send_frame(ConstByteView(marker), message);
  }
  if (!ike_ || !natt_) [[unlikely]] return false;
  if (!ike_nat_port_) return ike_->send_to_ip(server_, ike_port_, message);
  uint8_t datagram[kPathMtu];
  if (message.size() + 4 > sizeof datagram) [[unlikely]] return false;
  ByteView d(datagram, message.size() + 4);
  d.first(4).fill(0);   // the non-ESP marker
  d.subview(4).copy_from(message);
  return natt_->send_to_ip(server_, nat_port_, ConstByteView(d));
}

bool IpsecTransport::send_esp(ConstByteView packet) {
  if (packet.size() < 8) [[unlikely]] return false;
  if (tcp_) return tcp_send_frame(ConstByteView(), packet);
  if (encapsulated_) return natt_ && natt_->send_to_ip(server_, nat_port_, packet);
  return raw_ && raw_->send_to_ip(server_, 0, packet);
}

void IpsecTransport::send_keepalive() {
  const uint8_t keepalive = 0xFF;
  if (tcp_) return;   // (RFC 9329 6.6: none over TCP)
  if (natt_) (void)natt_->send_to_ip(server_, nat_port_, ConstByteView(&keepalive, 1));
}

IpsecTransport::Kind IpsecTransport::receive(ByteView buffer, ConstByteView* data) {
  IpAddress from;
  uint16_t port = 0;
  uint32_t length = 0;
  if (tcp_) return tcp_receive(buffer, data);
  // IKE on the plain socket.
  while (ike_ && ike_->receive_from_ip(buffer, &from, &port, &length)) {
    if (from != server_ || length > buffer.size() || length < 28) continue;
    *data = ConstByteView(buffer.first(length));
    return Kind::Ike;
  }
  // The NAT-T socket: a keepalive, IKE behind the marker, or ESP (its SPI is never 0).
  while (natt_ && natt_->receive_from_ip(buffer, &from, &port, &length)) {
    if (from != server_ || length > buffer.size()) continue;
    if (length == 1 && buffer[0] == 0xFF) continue;
    if (length < 8) continue;
    if (buffer[0] == 0 && buffer[1] == 0 && buffer[2] == 0 && buffer[3] == 0) {
      if (length < 4 + 28) continue;
      *data = ConstByteView(buffer.subview(4, length - 4));
      return Kind::Ike;
    }
    *data = ConstByteView(buffer.first(length));
    return Kind::Esp;
  }
  // Plain ESP: an IPv4 packet comes with its header, an IPv6 one without.
  while (raw_ && raw_->receive_from_ip(buffer, &from, &port, &length)) {
    if (length > buffer.size()) continue;
    if (server_.v6) {
      if (from != server_ || length < 8) continue;
      *data = ConstByteView(buffer.first(length));
      return Kind::Esp;
    }
    if (length < kIpv4Header + 8 || (buffer[0] >> 4) != 4) continue;
    const uint32_t header = (buffer[0] & 0x0Fu) * 4u;
    const Ipv4Address source = Ipv4Address::make(buffer[12], buffer[13], buffer[14], buffer[15]);
    if (header < kIpv4Header || header + 8 > length || IpAddress(source) != server_) continue;
    *data = ConstByteView(buffer.subview(header, length - header));
    return Kind::Esp;
  }
  return Kind::None;
}

}  // namespace network::vpn::ipsec
