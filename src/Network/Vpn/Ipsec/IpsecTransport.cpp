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
}  // namespace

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
  const bool encapsulated = encapsulated_, nat_port = ike_nat_port_;
  if (!open(stack, server_, ike_port_, nat_port_, nat_port)) return false;
  encapsulated_ = encapsulated || !raw_;
  ike_nat_port_ = nat_port || encapsulated_;
  return true;
}

bool IpsecTransport::retarget(INetworkStack& stack, const IpAddress& server) {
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
  const SharedPointer<IUdpSocket>& s = ike_nat_port_ ? natt_ : ike_;
  return s ? s->local_port() : 0;
}

uint32_t IpsecTransport::max_ike_message() const {
  const uint32_t ip = server_.v6 ? kIpv6Header : kIpv4Header;
  return kPathMtu - ip - kUdpHeader - (ike_nat_port_ ? 4 : 0);
}

uint32_t IpsecTransport::max_esp_packet() const {
  const uint32_t ip = server_.v6 ? kIpv6Header : kIpv4Header;
  return kPathMtu - ip - (encapsulated_ ? kUdpHeader : 0);
}

bool IpsecTransport::send_ike(ConstByteView message) {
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
  if (encapsulated_) return natt_ && natt_->send_to_ip(server_, nat_port_, packet);
  return raw_ && raw_->send_to_ip(server_, 0, packet);
}

void IpsecTransport::send_keepalive() {
  const uint8_t keepalive = 0xFF;
  if (natt_) (void)natt_->send_to_ip(server_, nat_port_, ConstByteView(&keepalive, 1));
}

IpsecTransport::Kind IpsecTransport::receive(ByteView buffer, ConstByteView* data) {
  IpAddress from;
  uint16_t port = 0;
  uint32_t length = 0;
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
