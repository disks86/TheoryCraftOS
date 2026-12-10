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

#include "Network/Udp/UdpSocket.hpp"
#include "Network/Checksum.hpp"

namespace network {

uint32_t UdpSocket::pending() const {
  kernel::ScopedMutex guard(queue_lock_);
  return static_cast<uint32_t>(queue_.count());
}

void UdpSocket::close() {
  __atomic_store_n(&closed_, true, __ATOMIC_RELEASE);
}

// The UDP header in front of `data` (checksum zero: the IP layer fills it in), in `storage`. Empty if it does not fit.
static ConstByteView make_datagram(uint16_t from_port, uint16_t to_port, ConstByteView data, ByteView storage) {
  ByteWriter out{storage};
  out.be16(from_port);
  out.be16(to_port);
  out.be16(static_cast<uint16_t>(8 + data.size()));
  out.be16(0);
  out.bytes(data);
  if (!out.ok()) [[unlikely]] return ConstByteView();
  return out.written();
}

IpAddress UdpSocket::source_for_peer(const IpAddress& address, uint16_t port) const {
  if (!local_.is_unspecified()) return local_;
  if (!__atomic_load_n(&hinted_, __ATOMIC_ACQUIRE)) return IpAddress();
  kernel::ScopedMutex guard(hints_lock_);
  for (uint32_t i = 0; i < hints_.count; ++i)
    if (hints_.slots[i].port == port && hints_.slots[i].remote == address) return hints_.slots[i].local;
  return IpAddress();
}

// (the application's receive: an answer to `from`:`port` should leave from `to`, where its question came to)
void UdpSocket::note_arrival(const IpAddress& from, uint16_t port, const IpAddress& to) {
  if (!local_.is_unspecified() || to.is_unspecified() || to.is_multicast()) return;
  // Only an address other than the one an answer would leave from anyway is worth a hint (on an interface with one address: never).
  const bool usual = ip_.source_for_ip(from) == to;
  if (!usual && !ip_.is_local_address(to)) return;   // (a broadcast: the answer leaves from the usual address)
  kernel::ScopedMutex guard(hints_lock_);
  for (uint32_t i = 0; i < hints_.count; ++i) {
    ReplyHint& h = hints_.slots[i];
    if (h.port != port || h.remote != from) continue;
    if (!usual) {
      h.local = to;
      return;
    }
    hints_.slots[i] = hints_.slots[--hints_.count];   // (the usual address again: no hint needed)
    hints_.next = hints_.count < kReplyHints ? hints_.count : hints_.next;
    return;
  }
  if (usual) return;
  const uint32_t slot = hints_.count < kReplyHints ? hints_.count++ : hints_.next;   // (full: the oldest-placed goes)
  hints_.slots[slot] = ReplyHint{from, to, port};
  hints_.next = (slot + 1) % kReplyHints;
  __atomic_store_n(&hinted_, true, __ATOMIC_RELEASE);
}

bool UdpSocket::send_to(Ipv4Address address, uint16_t port, ConstByteView data) {
  const IpAddress chosen = source_for_peer(IpAddress(address), port);
  if (chosen.is_unspecified()) return send_from(ip_.source_for(address), address, port, data, false);
  if (closed() || data.size() > kMaxDatagram) return false;
  uint8_t storage[8 + kMaxDatagram];
  const ConstByteView datagram = make_datagram(port_, port, data, ByteView(storage));
  if (datagram.empty()) [[unlikely]] return false;
  return ip_.send_ip_from_to(chosen, IpAddress(address), kProtocolUdp, datagram);   // (false for an IPv6 address bound: no IPv4 from it)
}

bool UdpSocket::send_from(Ipv4Address source, Ipv4Address address, uint16_t port, ConstByteView data,
                          bool link_broadcast) {
  if (closed() || data.size() > kMaxDatagram) return false;
  uint8_t storage[8 + kMaxDatagram];
  const ConstByteView datagram = make_datagram(port_, port, data, ByteView(storage));
  if (datagram.empty()) [[unlikely]] return false;
  return ip_.send_ip_from(source, address, kProtocolUdp, datagram, link_broadcast);
}

bool UdpSocket::receive_from(ByteView buffer, Ipv4Address* from_address, uint16_t* from_port, uint32_t* length) {
  IpAddress from;
  if (!receive_from_ip(buffer, &from, from_port, length)) return false;
  if (from_address) *from_address = from.v6 ? kAnyAddress : from.ipv4;
  return true;
}

bool UdpSocket::receive_from_ip(ByteView buffer, IpAddress* from_address, uint16_t* from_port, uint32_t* length) {
  return receive_from_to(buffer, from_address, from_port, nullptr, length);
}

bool UdpSocket::receive_from_to(ByteView buffer, IpAddress* from_address, uint16_t* from_port, IpAddress* to_address, uint32_t* length) {
  Datagram d;
  {
    kernel::ScopedMutex guard(queue_lock_);
    if (!queue_.dequeue(&d)) return false;
  }
  buffer.copy_from(ConstByteView(d.data).first(d.length).at_most(buffer.size()));  // as much as fits
  note_arrival(d.from_address, d.from_port, d.to_address);
  if (from_address) *from_address = d.from_address;
  if (from_port) *from_port = d.from_port;
  if (to_address) *to_address = d.to_address;
  if (length) *length = d.length;
  return true;
}

// Over IPv6 the same datagram, sent with send_ip_to() (the IP layer fills in the checksum, which IPv6 requires) and 20 bytes shorter at most.
bool UdpSocket::send_to_ip(const IpAddress& address, uint16_t port, ConstByteView data) {
  if (!address.v6) return send_to(address.ipv4, port, data);
  if (closed() || data.size() > kMaxIpv6Payload - 8) return false;
  uint8_t storage[8 + kMaxDatagram];
  const ConstByteView datagram = make_datagram(port_, port, data, ByteView(storage));
  if (datagram.empty()) [[unlikely]] return false;
  const IpAddress chosen = source_for_peer(address, port);
  if (!chosen.is_unspecified()) return ip_.send_ip_from_to(chosen, address, kProtocolUdp, datagram);
  return ip_.send_ip_to(address, kProtocolUdp, datagram);
}

void UdpSocket::deliver(const IpAddress& from_address, uint16_t from_port, const IpAddress& to_address, ConstByteView data) {
  if (closed() || data.size() > kMaxDatagram) return;
  Datagram d;   // (filled before the lock: only the enqueue's copy happens under it)
  d.from_address = from_address;
  d.to_address = to_address;
  d.from_port = from_port;
  d.length = static_cast<uint16_t>(data.size());
  ByteView(d.data).first(data.size()).copy_from(data);
  kernel::ScopedMutex guard(queue_lock_);
  if (queue_.count() >= kQueueLimit) return;
  queue_.enqueue(d);
}

}  // namespace network
