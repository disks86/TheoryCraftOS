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

// RDP's network auto-detection and its UDP side transports.
//
// AutoDetect (MS-RDPBCGR 2.2.14, 3.2.5.14): the server's Auto-Detect Requests, on the MCS message channel (SEC_AUTODETECT_REQ) or in a
// tunnel PDU's subheader (MS-RDPEMT 2.2.1.1.1), answered on the same path: RTT Measure Request (connect-time 0x1001 and continuous 0x0001)
// with an RTT Measure Response; Bandwidth Measure Start (0x1014 connect-time, 0x0014 continuous or on the reliable tunnel, 0x0114 on the
// lossy tunnel) starts counting the bytes that come on that path after the security or tunnel header, Bandwidth Measure Payload counts,
// and Bandwidth Measure Stop (0x002B connect-time, 0x0429 continuous / reliable tunnel, 0x0629 lossy tunnel, matched by sequence number)
// is answered with Bandwidth Measure Results (0x0003, 0x000B) giving the milliseconds and bytes; Network Characteristics Result (0x0840,
// 0x0880, 0x08C0) is kept (characteristics()).
//
// Multitransport (MS-RDPEMT, MS-RDPBCGR 2.2.15): the client offers TRANSPORTTYPE_UDPFECR | TRANSPORTTYPE_UDPFECL |
// SOFTSYNC_TCP_TO_UDP in TS_UD_CS_MULTITRANSPORT. The server's Initiate Multitransport Request (requestId, the protocol, a security
// cookie) makes a tunnel: a UDP socket to the server's address and the TCP connection's port, an MS-RDPEUDP connection (Rdp/RdpUdp.hpp:
// RDP-UDP-R for UDPFECR, RDP-UDP-L for UDPFECL), and over it TLS (over the reliable stream, TlsSocket) or DTLS 1.2 (over the lossy
// datagrams, Tls/DtlsClient.hpp). The server's certificate there must be the one the TCP connection's TLS presented, byte for byte (the one
// the user accepted or the roots vouched for). Then the Tunnel Create Request (RequestID, SecurityCookie) and the server's Tunnel Create
// Response; with HrResponse S_OK the tunnel is ready and the Initiate Multitransport Response says S_OK. Any failure before that (no UDP,
// no answer within kSetupTimeoutMs, a TLS failure, another certificate, a refusal) closes the tunnel and answers E_ABORT, once; the
// session stays on TCP. Only a server that set SOFTSYNC_TCP_TO_UDP is answered S_OK (MS-RDPBCGR 2.2.15.2); any other gets E_ABORT.
//
// The dynamic channels (Rdp/RdpDynamicChannels.hpp) move onto a ready tunnel when the server's Soft-Sync Request names it (IDvcTunnels);
// the tunnel's DVC PDUs that come before are kept until then. The tunnel's Data PDUs carry DVC PDUs both ways (RDP_TUNNEL_DATA).
// Not done: TRANSPORTTYPE_UDP_PREFERRED (static channels over UDP) is not offered; RDP 8.0 servers without Soft-Sync are refused;
// MS-RDPEUDP2 (version 3) is not offered.
#pragma once
#include "Network/INetworkStack.hpp"
#include "Network/RemoteDesktop/Rdp/RdpUdp.hpp"
#include "Network/Tls/DtlsClient.hpp"
#include "Network/Tls/TlsSocket.hpp"
#include "Utility/SharedPointer.hpp"

namespace network::remote::rdp {

// ---- auto-detection
enum class AutoDetectPath : uint8_t { MessageChannel = 0, ReliableTunnel = 1, LossyTunnel = 2 };

struct NetworkCharacteristics {
  uint32_t base_rtt_ms = 0, bandwidth_kbps = 0, average_rtt_ms = 0;
  bool have_base_rtt = false, have_bandwidth = false, have_average_rtt = false;
};

class AutoDetect {
 public:
  static constexpr uint8_t kTypeRequest = 0x00, kTypeResponse = 0x01;
  // One RDP_AUTODETECT_REQ; the RDP_AUTODETECT_RSP it calls for (if any) is appended to `response`. False if it is not valid.
  [[nodiscard]] bool handle(ConstByteView request, AutoDetectPath path, uint64_t now_ms, ByteBuffer* response);
  // Bytes that came on `path` (after the security or tunnel header): counted while a bandwidth measurement runs there.
  void count(AutoDetectPath path, uint64_t bytes) {
    Measure& m = measure_[static_cast<uint8_t>(path)];
    m.bytes += m.running ? bytes : 0;
  }
  const NetworkCharacteristics& characteristics() const { return characteristics_; }
  uint32_t requests_answered() const { return answered_; }

 private:
  struct Measure {
    bool running = false;
    uint16_t sequence = 0;
    uint64_t start_ms = 0, bytes = 0;
  };
  Measure measure_[3];
  NetworkCharacteristics characteristics_;
  uint32_t answered_ = 0;
};

// ---- tunnel PDUs (MS-RDPEMT 2.2.1)
struct TunnelPdu {
  static constexpr uint8_t kCreateRequest = 0, kCreateResponse = 1, kData = 2;
  static constexpr uint8_t kSubheaderAutoDetectRequest = 0, kSubheaderAutoDetectResponse = 1;
  uint8_t action = 0, flags = 0;
  ConstByteView subheaders;   // the RDP_TUNNEL_SUBHEADERs, whole
  ConstByteView payload;
};
// One tunnel PDU at the start of `data`; *used its length. False if `data` holds no whole, valid one (`*incomplete` when more may come).
[[nodiscard]] bool parse_tunnel_pdu(ConstByteView data, TunnelPdu* pdu, uint64_t* used, bool* incomplete);
// Appends a tunnel PDU with at most one subheader (`subheader_type`, `subheader`; none if empty).
[[nodiscard]] bool write_tunnel_pdu(ByteBuffer* out, uint8_t action, uint8_t subheader_type, ConstByteView subheader, ConstByteView payload);

// ---- what the dynamic channels see of the tunnels
class IDvcTunnels {
 public:
  // Is the tunnel of `tunnel_type` (1 UDPFECR, 3 UDPFECL) ready for DVC PDUs?
  virtual bool dvc_tunnel_ready(uint32_t tunnel_type) const = 0;
  // The largest DVC PDU the tunnel takes.
  virtual uint32_t dvc_tunnel_max_pdu(uint32_t tunnel_type) const = 0;
  // Sends a DVC PDU on the tunnel. False only if the session failed (a lost lossy datagram is not a failure).
  virtual bool dvc_tunnel_send(uint32_t tunnel_type, ConstByteView pdu) = 0;
  // The Soft-Sync Response that switched the tunnel went out: the tunnel's DVC PDUs may now be read.
  virtual void dvc_tunnel_switched(uint32_t tunnel_type) = 0;

 protected:
  ~IDvcTunnels() = default;
};

// ---- what a multitransport needs of the session
class IMultitransportHost {
 public:
  // Sends on the MCS message channel with a basic security header with `flags` (SEC_TRANSPORT_RSP, SEC_AUTODETECT_RSP).
  virtual bool mt_send_message_channel(uint16_t flags, ConstByteView payload) = 0;
  // The certificate the TCP connection's TLS presented (empty without TLS).
  virtual ConstByteView mt_tcp_certificate() const = 0;
  // A DVC PDU that came on a switched tunnel. False if the session failed.
  virtual bool mt_dvc_pdu(uint32_t tunnel_type, ConstByteView pdu) = 0;
  // A tunnel that was ready is gone (its channels go back to TCP).
  virtual void mt_tunnel_closed(uint32_t tunnel_type) = 0;

 protected:
  ~IMultitransportHost() = default;
};

struct MultitransportConfig {
  INetworkStack* stack = nullptr;
  IpAddress server;           // the TCP connection's peer
  uint16_t port = 3389;       // and port: the server's UDP listener is on the same
  const char* server_name = nullptr;   // for SNI (null for an address)
  crypto::IRandom* random = nullptr;
  uint16_t mtu = udp::kMaxMtu;
};

class Multitransport final : public IDvcTunnels {
 public:
  static constexpr uint32_t kTransportUdpFecR = 0x01, kTransportUdpFecL = 0x04, kSoftSyncTcpToUdp = 0x200;   // TS_UD_*_MULTITRANSPORT flags
  static constexpr uint32_t kOfferedFlags = kTransportUdpFecR | kTransportUdpFecL | kSoftSyncTcpToUdp;
  static constexpr uint16_t kProtocolUdpFecR = 0x01, kProtocolUdpFecL = 0x02;   // Initiate Multitransport Request requestedProtocol
  static constexpr uint32_t kTunnelUdpFecR = 1, kTunnelUdpFecL = 3;             // MS-RDPEDYC TunnelType
  static constexpr uint32_t kSOk = 0, kEAbort = 0x80004004u;
  static constexpr uint64_t kSetupTimeoutMs = 10000;
  static constexpr uint32_t kMaxPdu = 1600;   // a DVC PDU on the reliable tunnel

  Multitransport(allocators::IAllocator& allocator, IMultitransportHost& host, const MultitransportConfig& config);
  ~Multitransport();
  Multitransport(const Multitransport&) = delete;
  Multitransport& operator=(const Multitransport&) = delete;

  // The server's TS_UD_SC_MULTITRANSPORT flags.
  void set_server_flags(uint32_t flags) { server_flags_ = flags; }
  // An Initiate Multitransport Request (SEC_TRANSPORT_REQ). False only if the session failed (a request that cannot be met is refused).
  bool handle_request(ConstByteView body, uint64_t now_ms);
  // Moves the tunnels on: datagrams, handshakes, timers. False only if the session failed.
  bool poll(uint64_t now_ms);
  // How soon poll() wants to be called (0: no tunnel needs it).
  uint32_t poll_interval_ms() const;
  void close_all();

  AutoDetect& auto_detect() { return auto_detect_; }
  bool tunnel_ready(uint32_t tunnel_type) const { return dvc_tunnel_ready(tunnel_type); }
  uint32_t tunnels_refused() const { return refused_; }

  // IDvcTunnels
  bool dvc_tunnel_ready(uint32_t tunnel_type) const override;
  uint32_t dvc_tunnel_max_pdu(uint32_t tunnel_type) const override;
  bool dvc_tunnel_send(uint32_t tunnel_type, ConstByteView pdu) override;
  void dvc_tunnel_switched(uint32_t tunnel_type) override;

 private:
  struct Tunnel;
  bool respond(uint32_t request_id, uint32_t result);
  bool refuse(Tunnel& tunnel);
  bool poll_tunnel(Tunnel& tunnel, uint64_t now_ms);
  bool on_secure(Tunnel& tunnel);
  bool on_tunnel_pdu(Tunnel& tunnel, const TunnelPdu& pdu, uint64_t now_ms);
  bool send_tunnel_pdu(Tunnel& tunnel, ConstByteView bytes);
  Tunnel* find(uint32_t tunnel_type) const;

  allocators::IAllocator& allocator_;
  IMultitransportHost& host_;
  MultitransportConfig config_;
  uint32_t server_flags_ = 0;
  UniquePointer<Tunnel> tunnels_[2];   // [0] reliable, [1] lossy
  AutoDetect auto_detect_;
  uint32_t refused_ = 0;
};

}  // namespace network::remote::rdp
