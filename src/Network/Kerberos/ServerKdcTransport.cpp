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

#include "Network/Kerberos/ServerKdcTransport.hpp"
#include "Kernel/Thread.hpp"

namespace network::kerberos {

uint32_t ServerKdcTransport::lookup_service(StringView name, ArrayView<SrvRecord> out) {
  if (cancelled()) return 0;
  return network_.lookup_service(name, kDnsTimeoutMs, out);
}

bool ServerKdcTransport::exchange(StringView host, uint16_t port, bool tcp, ConstByteView request, ByteBuffer* reply) {
  if (cancelled()) return false;
  if (!tcp) return network_.udp_exchange(host, port, request, kUdpTimeoutMs, reply) == filesystem::Status::Ok;
  return tcp_exchange(host, port, request, nullptr, nullptr, reply);
}

bool ServerKdcTransport::exchange_built(StringView host, uint16_t port, bool tcp, BuildRequest build, void* context, ByteBuffer* reply) {
  if (cancelled()) return false;
  if (!tcp) return IKdcTransport::exchange_built(host, port, false, build, context, reply);   // (a datagram's source is not known before it is sent)
  return tcp_exchange(host, port, ConstByteView(), build, context, reply);
}

bool ServerKdcTransport::tcp_exchange(StringView host, uint16_t port, ConstByteView request, BuildRequest build, void* context, ByteBuffer* reply) {
  SharedPointer<ITcpSocket> socket;
  INetworkStack* stack = nullptr;
  if (network_.connect(host, port, kConnectTimeoutMs, &socket, &stack) != filesystem::Status::Ok || !socket || !stack) return false;
  ByteBuffer built(reply->allocator());
  if (build) {
    // The request names the address the connection left from.
    const IpAddress local = socket->local_ip();
    const ConstByteView address = local.is_unspecified() ? ConstByteView() : local.v6 ? ConstByteView(local.ipv6.bytes) : ConstByteView(local.ipv4.octets);
    if (!build(context, address, &built)) [[unlikely]] {
      socket->close();
      return false;
    }
    request = built.view();
  }
  const uint64_t deadline = stack->now_ms() + kTcpTimeoutMs;
  const uint64_t start = reply->size();
  uint64_t sent = 0;
  uint8_t chunk[2048];
  bool ok = false;
  while (!cancelled() && stack->now_ms() <= deadline && !socket->failed()) {
    if (sent < request.size()) sent += socket->send(request.subview(sent));
    const uint32_t got = socket->receive(ByteView(chunk));
    if (got) {
      if (!reply->append(ConstByteView(chunk).first(got))) [[unlikely]] break;
      const uint64_t need = tcp_message_size(reply->view().subview(start));
      if (need == ~uint64_t{0}) [[unlikely]] break;
      if (need && reply->size() - start >= need) {
        reply->truncate(start + need);
        ok = true;
        break;
      }
      continue;
    }
    if (socket->peer_closed()) break;
    stack->poll();
    kernel::sleep_us(100);
  }
  socket->close();
  if (!ok) reply->truncate(start);
  return ok;
}

}  // namespace network::kerberos
