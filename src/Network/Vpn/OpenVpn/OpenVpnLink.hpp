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

// How OpenVPN packets reach the server: UDP datagrams, or a TCP stream where each packet is preceded by its length (a big-endian u16), and
// either of them through a proxy: an HTTP proxy's CONNECT (TCP only, with Basic or Digest authentication) or a SOCKS 5 proxy (RFC 1928:
// CONNECT for TCP, UDP ASSOCIATE for UDP, with RFC 1929 user name and password authentication).
#pragma once
#include "Network/INetworkStack.hpp"
#include "Network/Vpn/VpnTypes.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace network::vpn::openvpn {

enum class ProxyKind : uint8_t { None, Http, Socks5 };

struct ProxySpec {
  ProxyKind kind = ProxyKind::None;
  IpAddress address;
  uint16_t port = 0;
  StringView user, password;   // (borrowed) empty user: no credentials to offer
};

class Link {
 public:
  enum class Status : uint8_t { Connecting, Ready, Failed };
  static constexpr uint32_t kMaxPacket = 4096;   // the largest OpenVPN packet taken (TCP frames and datagrams)

  Link(INetworkStack& stack, allocators::IAllocator& allocator);
  ~Link();
  Link(const Link&) = delete;
  Link& operator=(const Link&) = delete;

  // Starts reaching `server` `port` over UDP or TCP, through `proxy` if its kind is not None. `server_host` is the name a proxy is asked
  // to connect to ("" : the address). False if no socket could be opened.
  [[nodiscard]] bool open(const IpAddress& server, uint16_t port, bool tcp, const ProxySpec& proxy, StringView server_host, uint64_t now_ms);
  // Advances the TCP connection and the proxy's handshake.
  void poll(uint64_t now_ms);
  Status status() const { return status_; }
  // Why it failed, and how the tunnel should report it.
  const char* failure() const { return failure_; }
  TunnelError failure_error() const { return failure_error_; }
  // The proxy wants a user name and password that were not given (HTTP 407, or SOCKS method 2): open again with them.
  bool proxy_wants_credentials() const { return wants_credentials_; }
  // Something came from the server since open() (it answered at all).
  bool heard_from_server() const { return heard_; }

  bool tcp() const { return tcp_; }
  // The largest packet that fits one datagram on a 1500-byte path (TCP: the same, so that the inner MTU stays the one a UDP tunnel has).
  uint32_t path_payload() const;
  // Sends one OpenVPN packet. False if it could not go now (not ready, no room).
  bool send(ConstByteView packet);
  // The next packet from the server into *packet. False if none is waiting.
  bool receive(ByteBuffer* packet);
  // Closes in good order (TCP: a FIN after what is queued).
  void close();
  // Bytes accepted by send() still to go out (TCP).
  uint32_t unsent() const;

 private:
  enum class Phase : uint8_t { TcpConnecting, HttpConnect, SocksGreeting, SocksAuth, SocksRequest, Open };
  void fail(const char* why, TunnelError error);
  void advance(uint64_t now_ms);
  bool send_http_connect();
  bool handle_http_reply();
  bool send_socks_request();
  bool parse_socks_address(ConstByteView data, uint64_t at, IpAddress* address, uint16_t* port, uint64_t* end);

  INetworkStack& stack_;
  allocators::IAllocator& allocator_;
  SharedPointer<IUdpSocket> udp_;
  SharedPointer<ITcpSocket> tcp_socket_;
  IpAddress server_, relay_;
  uint16_t port_ = 0, relay_port_ = 0;
  bool tcp_ = false, heard_ = false, wants_credentials_ = false;
  ProxySpec proxy_;
  String host_;
  Status status_ = Status::Failed;
  Phase phase_ = Phase::Open;
  const char* failure_ = "";
  TunnelError failure_error_ = TunnelError::None;
  uint64_t started_ms_ = 0;
  ByteBuffer in_;                // TCP bytes received and not yet taken
  String http_challenge_;        // the HTTP proxy's Digest challenge, when it sent one
  bool http_sent_credentials_ = false;
};

}  // namespace network::vpn::openvpn
