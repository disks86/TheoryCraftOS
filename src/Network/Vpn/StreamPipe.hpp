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

// A TCP connection that is only a pair of memory rings: what TLS (or any stream protocol written against ITcpSocket) sends is taken out
// with take() and carried however the VPN protocol carries it (OpenVPN's P_CONTROL messages, EAP-TLS frames inside IKEv2); what comes
// back, in order, is put in with put(). It is "connected" from the start, never fails, and is closed only by its user.
#pragma once
#include "Network/ByteRing.hpp"
#include "Network/INetworkStack.hpp"

namespace network::vpn {

class StreamPipe final : public ITcpSocket {
 public:
  static constexpr uint32_t kDefaultRingBytes = 64 * 1024;
  explicit StreamPipe(allocators::IAllocator& allocator) : to_user_(allocator), from_user_(allocator) {}
  // Room for `bytes` waiting in each direction. False if memory ran out.
  [[nodiscard]] bool initialize(uint32_t bytes = kDefaultRingBytes) { return to_user_.reserve(bytes) && from_user_.reserve(bytes); }
  // Bytes from the far end (in order). False if they do not all fit.
  [[nodiscard]] bool put(ConstByteView bytes) { return to_user_.write(bytes) == bytes.size(); }
  // What the user of the socket sent, up to out.size() bytes.
  uint32_t take(ByteView out) { return from_user_.read(out); }
  uint32_t waiting() const { return from_user_.size(); }

  TcpState state() const override { return closed_ ? TcpState::Closed : TcpState::Established; }
  bool connect(Ipv4Address, uint16_t) override { return false; }
  bool listen(uint16_t) override { return false; }
  SharedPointer<ITcpSocket> accept() override { return SharedPointer<ITcpSocket>(); }
  uint32_t send(ConstByteView data) override { return closed_ ? 0 : from_user_.write(data); }
  uint32_t receive(ByteView buffer) override { return to_user_.read(buffer); }
  uint32_t available() const override { return to_user_.size(); }
  uint32_t unsent_or_unacknowledged() const override { return from_user_.size(); }
  bool is_connected() const override { return !closed_; }
  bool peer_closed() const override { return false; }
  bool failed() const override { return false; }
  void close() override { closed_ = true; }
  void abort() override { closed_ = true; }
  uint16_t local_port() const override { return 0; }
  Ipv4Address remote_address() const override { return kAnyAddress; }
  uint16_t remote_port() const override { return 0; }

 private:
  ByteRing to_user_, from_user_;
  bool closed_ = false;
};

}  // namespace network::vpn
