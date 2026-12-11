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

// The Kerberos client's way to KDCs over the machine's network (IServerNetwork): SRV lookups through its DNS, a datagram for UDP, and a
// TCP connection per request (RFC 4120 7.2.2: the KDC closes it after answering). Blocks the calling thread; `cancelled` (may be null) is
// polled so that a session being closed does not wait out the timeouts. kpasswd requests over TCP name the connection's local address.
#pragma once
#include "Network/Kerberos/KerberosClient.hpp"
#include "Network/ServerNetwork.hpp"

namespace network::kerberos {

class ServerKdcTransport final : public IKdcTransport {
 public:
  static constexpr uint32_t kDnsTimeoutMs = 3000, kUdpTimeoutMs = 3000, kConnectTimeoutMs = 5000, kTcpTimeoutMs = 10000;
  ServerKdcTransport(IServerNetwork& network, bool (*cancelled)(void* context) = nullptr, void* context = nullptr)
      : network_(network), cancelled_(cancelled), context_(context) {}

  uint32_t lookup_service(StringView name, ArrayView<SrvRecord> out) override;
  bool exchange(StringView host, uint16_t port, bool tcp, ConstByteView request, ByteBuffer* reply) override;
  // Over TCP the request is built once the connection is there, from the address it left from (ITcpSocket::local_ip()).
  bool exchange_built(StringView host, uint16_t port, bool tcp, BuildRequest build, void* context, ByteBuffer* reply) override;

 private:
  // One request over a new connection (`build`, when given, makes it from the connection's local address) and the framed answer.
  bool tcp_exchange(StringView host, uint16_t port, ConstByteView request, BuildRequest build, void* context, ByteBuffer* reply);
  bool cancelled() const { return cancelled_ && cancelled_(context_); }
  IServerNetwork& network_;
  bool (*cancelled_)(void*);
  void* context_;
};

}  // namespace network::kerberos
