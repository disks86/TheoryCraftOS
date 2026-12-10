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

// How IKE (v1 and v2) and ESP reach an IPsec server over the physical network: IKE over UDP to the server's port 500; once a NAT is
// found (or from the start, when told), IKE and ESP both over UDP to port 4500, IKE behind the 4-byte non-ESP marker (RFC 3948, RFC 7296
// 2.23) and NAT keepalives (one 0xFF byte); otherwise ESP as IP protocol 50 through a raw socket. Both UDP sockets take a port the stack
// picks, which NAT detection accounts for. Single-threaded, polled.
#pragma once
#include "Network/INetworkStack.hpp"
#include "Network/Ip/RawSocket.hpp"
#include "Utility/SharedPointer.hpp"

namespace network::vpn::ipsec {

class IpsecTransport {
 public:
  enum class Kind : uint8_t { None, Ike, Esp };

  // Opens the sockets for `server`: IKE to `ike_port` (500), NAT-T to `nat_port` (4500). With `encapsulated` IKE starts on the NAT-T
  // port. ESP goes through a raw socket when the stack has one; without one, raw_esp() is false and the caller must use encapsulation.
  [[nodiscard]] bool open(INetworkStack& stack, const IpAddress& server, uint16_t ike_port, uint16_t nat_port, bool encapsulated);
  void close();
  // Opens new sockets on `stack` for the same server, keeping the ports and the encapsulation as they are (MOBIKE: another network).
  [[nodiscard]] bool move_to(INetworkStack& stack);
  // From now on talks to `server` (another address of the same server, MOBIKE) through `stack`, keeping the ports and the encapsulation;
  // the sockets are opened again only when the stack or the address family changes.
  [[nodiscard]] bool retarget(INetworkStack& stack, const IpAddress& server);

  // ESP is UDP-encapsulated (and IKE is on the NAT-T port).
  bool encapsulated() const { return encapsulated_; }
  // IKE goes to the NAT-T port (behind the non-ESP marker): with encapsulation, or on its own (MOBIKE, RFC 4555 3.3).
  bool ike_on_nat_port() const { return ike_nat_port_; }
  bool raw_esp() const { return static_cast<bool>(raw_); }
  // From now on IKE and ESP go to the NAT-T port.
  void switch_to_nat_t() { encapsulated_ = ike_nat_port_ = true; }
  // From now on IKE goes to the NAT-T port; ESP stays as it is.
  void move_ike_to_nat_port() { ike_nat_port_ = true; }
  // ESP in UDP (a NAT appeared) or not (it went away, MOBIKE): IKE stays on the NAT-T port either way. Without a raw socket ESP is always
  // encapsulated.
  void set_esp_encapsulation(bool on) {
    encapsulated_ = on || !raw_;
    if (encapsulated_) ike_nat_port_ = true;
  }
  INetworkStack* stack() const { return stack_; }

  [[nodiscard]] bool send_ike(ConstByteView message);
  [[nodiscard]] bool send_esp(ConstByteView packet);
  void send_keepalive();

  // The next IKE message or ESP packet from the server into `buffer` (*data is the message or packet in it). None when nothing (more) is
  // waiting; keepalives and datagrams from elsewhere are skipped.
  Kind receive(ByteView buffer, ConstByteView* data);

  const IpAddress& server() const { return server_; }
  // The port the server is sent IKE on now, and this end's address and port as NAT detection hashes them.
  uint16_t server_ike_port() const { return ike_nat_port_ ? nat_port_ : ike_port_; }
  IpAddress local_address() const;
  uint16_t local_ike_port() const;
  // The largest IKE message one datagram carries (the marker taken off), and the largest ESP packet.
  uint32_t max_ike_message() const;
  uint32_t max_esp_packet() const;

 private:
  INetworkStack* stack_ = nullptr;
  IpAddress server_;
  uint16_t ike_port_ = 500, nat_port_ = 4500;
  bool encapsulated_ = false, ike_nat_port_ = false;
  SharedPointer<IUdpSocket> ike_, natt_;
  SharedPointer<IRawSocket> raw_;
};

}  // namespace network::vpn::ipsec
