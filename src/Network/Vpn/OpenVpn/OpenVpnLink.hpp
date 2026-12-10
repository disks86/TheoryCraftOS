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
// either of them through a proxy: an HTTP proxy's CONNECT (TCP only, with Basic, Digest or NTLM authentication) or a SOCKS 5 proxy (RFC 1928:
// CONNECT for TCP, UDP ASSOCIATE for UDP, with RFC 1929 user name and password authentication).
//
// NTLM is done as OpenVPN 2.6 does it (ntlm.c): a NEGOTIATE message (flags NEGOTIATE_OEM | NEGOTIATE_NTLM), the proxy's CHALLENGE on the same
// connection (a 407 with "Proxy-Authenticate: NTLM <base64>", its body skipped), then the AUTHENTICATE message with the NT response only
// (no LM response), the domain and user name as OEM text, and no workstation: NTLMv2 (MS-NLMP 3.3.2, the blob with the time and an 8-byte
// client challenge and the proxy's target information) for "ntlm2" and for a proxy that asks for NTLM on its own, NTLMv1 (DESL of the NT
// hash) for "ntlm". A user name "DOMAIN\user" names the domain.
#pragma once
#include "Crypto/Random.hpp"
#include "Network/INetworkStack.hpp"
#include "Network/Vpn/VpnTypes.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace network::vpn::openvpn {

enum class ProxyKind : uint8_t { None, Http, Socks5 };

// How an HTTP proxy is signed in to (OpenVPN's http-proxy auth-method, and "auto" / "auto-nct").
enum class HttpProxyAuth : uint8_t {
  Auto,              // nothing until the proxy asks (407), then what it asks for: Digest, NTLM (v2) or Basic, in that order of preference
  AutoNoCleartext,   // the same, except that Basic is refused (auto-nct)
  None,              // never: a proxy that wants a sign-in ends this attempt (Unreachable: the next server is tried, as OpenVPN does)
  Basic,             // Basic in the first request
  Ntlm,              // NTLMv1 in the first request (OpenVPN's "ntlm")
  Ntlm2,             // NTLMv2 in the first request (OpenVPN's "ntlm2")
};

struct ProxySpec {
  ProxyKind kind = ProxyKind::None;
  IpAddress address;
  uint16_t port = 0;
  StringView user, password;   // (borrowed) empty user: no credentials to offer
  HttpProxyAuth http_auth = HttpProxyAuth::Auto;
  // For NTLMv2: the client challenge, and the time in the blob when the proxy's target information has none (seconds since 1970; null: 0).
  crypto::IRandom* random = nullptr;
  uint64_t (*wall_clock)(void* context) = nullptr;
  void* wall_clock_context = nullptr;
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
  // The stack the next open() uses (another physical network, when the tunnel moved to a server that it reaches). Close first.
  void set_stack(INetworkStack& stack) { stack_ = &stack; }
  // How long a TCP connection (and a proxy's handshake) may take before the link fails as unreachable (default 30 s).
  void set_connect_timeout(uint32_t ms) { connect_timeout_ms_ = ms ? ms : 30000; }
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
  enum class Phase : uint8_t { TcpConnecting, HttpConnect, HttpNtlmChallenge, SocksGreeting, SocksAuth, SocksRequest, Open };
  void fail(const char* why, TunnelError error);
  void advance(uint64_t now_ms);
  bool send_http_connect();
  bool handle_http_reply();
  bool handle_ntlm_challenge();
  bool send_ntlm_authenticate(ConstByteView challenge_message);
  bool send_socks_request();
  bool parse_socks_address(ConstByteView data, uint64_t at, IpAddress* address, uint16_t* port, uint64_t* end);

  INetworkStack* stack_;
  uint32_t connect_timeout_ms_ = 30000;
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
  String http_challenge_;        // the HTTP proxy's Digest challenge, "Basic" or "NTLM" when it asked for one of those (kept across open())
  bool http_sent_credentials_ = false;
  bool ntlm_v2_ = false;         // the NTLM sign-in under way is NTLMv2
};

}  // namespace network::vpn::openvpn
