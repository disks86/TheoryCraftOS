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

// A secured datagram path to the server that a protocol layered on top of it uses as its transport: L2TP runs over IPsec (ESP in
// transport mode, negotiated with IKEv1) this way, carrying UDP port 1701 to the server's port 1701. Single-threaded, polled from the
// tunnel that owns it, like IVpnTunnel.
#pragma once
#include "Network/Vpn/VpnTypes.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/String.hpp"

namespace network::vpn {

class IDatagramChannel {
 public:
  enum class State : uint8_t { Connecting, Ready, Closed, Failed };

  // Starts negotiating. False (state() Failed) if it cannot even begin.
  [[nodiscard]] virtual bool start() = 0;
  // Advances the negotiation, rekeys, reads what arrived.
  virtual void poll() = 0;
  // Sends one datagram (the UDP payload) to the server's port. False if not Ready, too large, or the transport had no room.
  virtual bool send(ConstByteView datagram) = 0;
  // The next datagram the server sent to this end's port, whole, into `buffer` (its length in *length). False if none is waiting
  // (normal) or it did not fit (dropped).
  virtual bool receive(ByteView buffer, uint32_t* length) = 0;
  // Ends the security association in good order (tells the server).
  virtual void close() = 0;

  virtual State state() const = 0;
  virtual TunnelError error() const = 0;
  virtual StringView error_text() const = 0;
  // The largest datagram send() takes, after the channel's own overhead (ESP, UDP encapsulation) on a 1500-byte path.
  virtual uint32_t max_datagram() const = 0;
  // What was negotiated ("ESP AES-256-CBC/HMAC-SHA256, NAT-T"), "" before.
  virtual StringView description() const { return StringView(); }
  // How long poll() may wait before it is called again, at most.
  virtual uint32_t poll_interval_ms() const { return 20; }

 protected:
  // (Not virtual, as in every interface of this OS: a UniquePointer made with make_as destroys the object as what it really is. A virtual
  // destructor would make the compiler ask for a sized operator delete, which the kernel does not have.)
  IDatagramChannel() = default;
  ~IDatagramChannel() = default;
};

}  // namespace network::vpn
