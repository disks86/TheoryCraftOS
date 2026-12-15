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

// A TLS handshake inside TDS packets, the way SQL Server does it (MS-TDS 2.2.6.5, 3.2.5.2): what TLS sends is collected and goes out as one message of
// type 0x12 when TLS turns to wait for the answer, and the packets that come back are taken apart. After the handshake (finish_handshake()) the bytes
// pass through as they are.
#pragma once
#include "Network/INetworkStack.hpp"
#include "Utility/ByteBuffer.hpp"

namespace database {

class TdsHandshakeSocket final : public network::ITcpSocket {
 public:
  static constexpr uint32_t kHeader = 8, kMaxPacket = 4096;
  static constexpr uint8_t kPrelogin = 0x12, kReply = 0x04;

  TdsHandshakeSocket(allocators::IAllocator& allocator, SharedPointer<network::ITcpSocket> inner) : inner_(static_cast<SharedPointer<network::ITcpSocket>&&>(inner)), out_(allocator), wire_(allocator) {}

  // Nothing may be left unsent when this is called: pump() until it returns true.
  void finish_handshake() { raw_ = true; }
  // Sends what is collected. True when all of it is with the socket below.
  bool pump();

  network::TcpState state() const override { return inner_->state(); }
  bool connect(network::Ipv4Address, uint16_t) override { return false; }
  bool listen(uint16_t) override { return false; }
  SharedPointer<network::ITcpSocket> accept() override { return SharedPointer<network::ITcpSocket>(); }
  uint32_t send(ConstByteView data) override;
  uint32_t receive(ByteView buffer) override;
  uint32_t available() const override;
  uint32_t unsent_or_unacknowledged() const override { return static_cast<uint32_t>(out_.size() + (wire_.size() - wire_sent_)) + inner_->unsent_or_unacknowledged(); }
  bool is_connected() const override { return inner_->is_connected(); }
  bool peer_closed() const override { return inner_->peer_closed(); }
  bool failed() const override { return bad_ || inner_->failed(); }
  void close() override {
    if (!raw_) (void)pump();   // (what TLS says when it gives up)
    inner_->close();
  }
  void abort() override { inner_->abort(); }
  uint16_t local_port() const override { return inner_->local_port(); }
  network::Ipv4Address remote_address() const override { return inner_->remote_address(); }
  uint16_t remote_port() const override { return inner_->remote_port(); }
  network::IpAddress remote_ip() const override { return inner_->remote_ip(); }

 private:
  SharedPointer<network::ITcpSocket> inner_;
  ByteBuffer out_;             // what TLS has sent since the last message went out
  ByteBuffer wire_;            // the packets on their way, of which the first wire_sent_ bytes are gone
  uint64_t wire_sent_ = 0;
  uint8_t header_[kHeader] = {};
  uint32_t header_have_ = 0;
  uint32_t body_left_ = 0;     // of the packet being read
  bool raw_ = false, bad_ = false;
};

}  // namespace database
