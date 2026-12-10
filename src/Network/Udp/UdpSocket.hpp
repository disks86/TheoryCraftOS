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
#include "Allocators/IAllocator.hpp"
#include "Network/Ip/IIpLayer.hpp"
#include "Network/Udp/IUdpSocket.hpp"
#include "ObjectContainer/Queue.hpp"

namespace network {

// The default IUdpSocket. Received datagrams wait in a queue (up to kQueueLimit;
// later ones are dropped, as UDP allows).
//
// Thread-safe with one leaf lock: the queue's, held only while a datagram is copied
// in or out. Sending takes no lock (the port and families never change and closed_
// is atomic), so the receive threads never wait for an application's send - which
// builds and transmits the packet - and senders on several threads go at once.
//
// On an interface with several addresses (NetworkStack::add_address): a socket bound to
// one (`local`) takes only datagrams sent to it and sends from it. An unbound one sends
// from the address source selection picks, except that an answer goes out from the
// address the question came to: the application's receive notes, for the last few
// senders whose datagram came to another address than that, where it came to (the
// reply hints), and a send to such a sender leaves from there. The hints are only
// looked at (under their own leaf lock) once there are any.
class UdpSocket final : public IUdpSocket {
 public:
  static constexpr uint32_t kMaxDatagram = kMaxIpPayload - 8;  // 1472: IP payload minus the UDP header
  static constexpr uint32_t kQueueLimit = 32;

  static constexpr uint32_t kReplyHints = 4;

  UdpSocket(IIpLayer& ip, allocators::IAllocator& allocator, uint16_t port, IpFamilies families = IpFamilies::Both,
            const IpAddress& local = IpAddress())
      : ip_(ip), port_(port), families_(families), local_(local), queue_(allocator) {}

  uint16_t local_port() const override { return port_; }  // fixed at creation
  bool send_to(Ipv4Address address, uint16_t port, ConstByteView data) override;
  bool receive_from(ByteView buffer, Ipv4Address* from_address, uint16_t* from_port, uint32_t* length) override;
  bool send_to_ip(const IpAddress& address, uint16_t port, ConstByteView data) override;
  bool receive_from_ip(ByteView buffer, IpAddress* from_address, uint16_t* from_port, uint32_t* length) override;
  uint32_t pending() const override;
  void close() override;

  // Like send_to() but with an explicit source address, which may be 0.0.0.0, and
  // optionally as a link-layer broadcast. DHCP uses it before it has an address.
  bool send_from(Ipv4Address source, Ipv4Address address, uint16_t port, ConstByteView data, bool link_broadcast);

  // The address it is bound to (unspecified: any of the stack's), fixed at creation.
  const IpAddress& local_address() const { return local_; }
  // The address the next datagram to `address`:`port` leaves from (unspecified: the one source selection picks): the bound address, else
  // the reply hint for that sender.
  IpAddress source_for_peer(const IpAddress& address, uint16_t port) const;
  bool receive_from_to(ByteView buffer, IpAddress* from_address, uint16_t* from_port, IpAddress* to_address, uint32_t* length) override;
  IpAddress local_ip() const override { return local_; }

  // The UDP manager hands arriving datagrams in here (`to_address`: where it was sent).
  void deliver(const IpAddress& from_address, uint16_t from_port, const IpAddress& to_address, ConstByteView data);
  bool closed() const { return __atomic_load_n(&closed_, __ATOMIC_ACQUIRE); }
  IpFamilies families() const { return families_; }  // whose datagrams it takes

 private:
  struct Datagram {
    IpAddress from_address;
    IpAddress to_address;
    uint16_t from_port;
    uint16_t length;
    uint8_t data[kMaxDatagram];
  };

  struct ReplyHint {
    IpAddress remote, local;
    uint16_t port = 0;
  };
  struct ReplyHints {
    ReplyHint slots[kReplyHints];
    uint32_t count = 0, next = 0;
  };
  void note_arrival(const IpAddress& from, uint16_t port, const IpAddress& to);

  IIpLayer& ip_;
  uint16_t port_;
  IpFamilies families_;
  IpAddress local_;
  bool closed_ = false;
  bool hinted_ = false;   // (any reply hint yet: read atomically, so that sockets without one never take hints_lock_)
  ReplyHints hints_;
  mutable kernel::Mutex hints_lock_;   // (a leaf, as queue_lock_: guards hints_, held for a copy only)
  Queue<Datagram> queue_;
  // Guards the queue (a leaf: nothing is taken while it is held). Datagrams arrive from the stack's receive threads while the application
  // reads: this lock, not the stack's, is what they share.
  mutable kernel::Mutex queue_lock_;
};

}  // namespace network
