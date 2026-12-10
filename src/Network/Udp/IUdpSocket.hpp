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

#pragma once
#include "Network/NetworkTypes.hpp"

namespace network {

// A UDP endpoint: unreliable, unordered datagrams to and from any host. Polled:
// receive_from() returns at once, and datagrams arrive only while the stack's
// poll() is being called.
class IUdpSocket {
 public:
  virtual uint16_t local_port() const = 0;

  // Sends one datagram of at most 1472 bytes (what fits an Ethernet frame without
  // fragmentation). False if it cannot be sent right now.
  virtual bool send_to(Ipv4Address address, uint16_t port, ConstByteView data) = 0;

  // Takes the oldest queued datagram: copies as much as fits `buffer` (the rest of
  // a longer datagram is discarded) and reports the sender and the datagram's
  // full length. False if none is waiting.
  virtual bool receive_from(ByteView buffer, Ipv4Address* from_address, uint16_t* from_port, uint32_t* length) = 0;
  // The same over either IP version (an IPv6 datagram carries at most 1452 bytes). An IPv6 sender comes out of receive_from() as 0.0.0.0.
  virtual bool send_to_ip(const IpAddress& address, uint16_t port, ConstByteView data) {
    return !address.v6 && send_to(address.ipv4, port, data);
  }
  virtual bool receive_from_ip(ByteView buffer, IpAddress* from_address, uint16_t* from_port, uint32_t* length) {
    Ipv4Address from = kAnyAddress;
    if (!receive_from(buffer, &from, from_port, length)) return false;
    if (from_address) *from_address = IpAddress(from);
    return true;
  }
  // receive_from_ip() that also says which of this host's addresses the datagram was sent to (*to_address; a broadcast or multicast
  // address for one sent to a group). Sockets that cannot tell leave it unspecified.
  virtual bool receive_from_to(ByteView buffer, IpAddress* from_address, uint16_t* from_port, IpAddress* to_address, uint32_t* length) {
    if (to_address) *to_address = IpAddress();
    return receive_from_ip(buffer, from_address, from_port, length);
  }
  // The address of this host the socket is bound to (INetworkStack::udp_open_at); unspecified: any of them.
  virtual IpAddress local_ip() const { return IpAddress(); }
  // Datagrams waiting to be received.
  virtual uint32_t pending() const = 0;

  // Stops receiving; the port is free for others. (Dropping the last reference
  // does the same.)
  virtual void close() = 0;

 protected:
  IUdpSocket() = default;
  ~IUdpSocket() = default;
};

}  // namespace network
