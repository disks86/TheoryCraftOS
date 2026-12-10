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

// The client end of a PPP link (RFC 1661), whatever carries its frames (PPTP's GRE, SSTP's HTTPS stream, L2TP): fed with the frames that
// arrive, it sends frames back through IPppLink, and is polled with the transport's clock.
//
//   LCP           the RFC 1661 option negotiation automaton: MRU, ACCM (taken, meaningless on these synchronous links), the sign-in protocol
//                 the server asks for, Magic-Number with loop detection, protocol and address/control field compression; Configure-Nak and
//                 -Reject both ways, Code- and Protocol-Reject, echo keepalives with a dead-peer timeout, Terminate.
//   sign-in       PAP (RFC 1334), CHAP with MD5 (RFC 1994), MS-CHAPv2 (RFC 2759: the server's "S=" proof is checked; E=691 may be retried
//                 with a password asked again when the server allows it; E=648 and the other errors fail with their meaning), and EAP
//                 (RFC 3748) with MS-CHAPv2 (draft-kamath-pppext-eap-mschapv2) or MD5-Challenge inside, EAP-TLS (RFC 5216, TLS 1.3
//                 as RFC 9190 says) and PEAPv0 with EAP-MSCHAPv2 inside ([MS-PEAP], crypto binding included) through eap::TlsPeer
//                 (set_eap_tls), Nak-ing other EAP methods. EAP-TLS's and PEAP's MPPE keys and HLAK come from the MSK.
//   IPCP          (RFC 1332) this end's address and the server's, with the DNS servers of RFC 1877 (NBNS is not asked for).
//   IPV6CP        (RFC 5072) interface identifiers; then a router solicitation, and the global address, DNS servers (RDNSS) and search
//                 domain (DNSSL) of the server's router advertisement. Without an advertisement the link has only its link-local address,
//                 and addresses().ipv6 stays unspecified.
//   CCP and MPPE  (RFC 1962, 3078, 3079) 40-, 56- and 128-bit keys, stateless or stateful, key changes, CCP Reset-Request / -Ack for lost
//                 frames, under the profile's policy (required, allowed or refused).
//
// HDLC-like framing (RFC 1662's flags, byte stuffing and FCS) is not used: PPTP, SSTP and L2TP all carry whole frames. Frames go out with
// the address and control fields (FF 03) unless the server agreed to their compression, and the receiver takes them either way.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Crypto/Random.hpp"
#include "Network/Vpn/Eap/EapTlsPeer.hpp"
#include "Network/Vpn/IVpnTunnel.hpp"
#include "Network/Vpn/Ppp/PppSettings.hpp"
#include "Utility/UniquePointer.hpp"

namespace network::vpn::ppp {

// PPP protocol numbers.
constexpr uint16_t kProtocolIpv4 = 0x0021, kProtocolIpv6 = 0x0057, kProtocolCompressed = 0x00FD;
constexpr uint16_t kProtocolIpcp = 0x8021, kProtocolIpv6cp = 0x8057, kProtocolCcp = 0x80FD;
constexpr uint16_t kProtocolLcp = 0xC021, kProtocolPap = 0xC023, kProtocolChap = 0xC223, kProtocolEap = 0xC227;

// Where the engine's frames go: the transport.
class IPppLink {
 public:
  // Sends one PPP frame (the address and control fields if present, the protocol, the information). False if it was dropped.
  virtual bool send_frame(ConstByteView frame) = 0;

 protected:
  IPppLink() = default;
  ~IPppLink() = default;
};

class PppEngine {
 public:
  enum class Phase : uint8_t {
    Dead,           // not started
    Establish,      // LCP negotiating
    Authenticate,   // signing in
    Network,        // the network protocols (and CCP) negotiating
    Running,        // packets flow
    Terminate,      // closing in good order
    Closed,         // ended in good order
    Failed,         // ended by an error
  };

  PppEngine(allocators::IAllocator& allocator, const PppConfig& config, IPppLink& link, ITunnelSink& sink, ISecretSource& secrets, crypto::IRandom& random);
  ~PppEngine();
  PppEngine(const PppEngine&) = delete;
  PppEngine& operator=(const PppEngine&) = delete;

  // EAP-TLS and PEAP (ppp_auth "eap-tls", "peap"): what the TLS client inside EAP runs with (its `inner` is ignored: the engine is
  // PEAP's inner method itself). Called before start(); without it the server's EAP-TLS and PEAP requests are Nak-ed.
  void set_eap_tls(const eap::TlsPeerConfig& config);
  // Starts LCP as `user` (the transport is up). False if it cannot begin (no user name, no memory).
  [[nodiscard]] bool start(StringView user, uint64_t now_ms);
  // A frame that arrived from the server.
  void input(ConstByteView frame, uint64_t now_ms);
  // Timers: retransmissions, keepalives, time-outs.
  void poll(uint64_t now_ms);
  // Sends an IPv4 or IPv6 packet. False if it was dropped (not running, too large, that IP version not negotiated, the link refused it).
  [[nodiscard]] bool send_ip(ConstByteView packet, uint64_t now_ms);
  // Ends the link in good order (LCP Terminate-Request); phase() becomes Terminate, then Closed.
  void close(uint64_t now_ms);
  // The transport went away: ends at once with `error` (None: in good order).
  void lower_down(TunnelError error, StringView why);
  // Fails the link from above (the transport found something wrong): sends LCP Terminate-Request and fails with `error`.
  void fail(TunnelError error, StringView why);

  Phase phase() const;
  bool running() const { return phase() == Phase::Running; }
  bool finished() const { return phase() == Phase::Closed || phase() == Phase::Failed; }
  TunnelError error() const;
  StringView error_text() const;
  // What the server gave this end; meaningful while running (the IPv6 address may arrive later, with a router advertisement).
  const TunnelAddresses& addresses() const;
  // Sign-in finished (successfully).
  bool authenticated() const;
  // MS-SSTP 3.2.5.2.2's higher-layer authentication key: MS-CHAPv2's MasterSendKey | MasterReceiveKey (RFC 3079 3), the first 32 bytes
  // of EAP-TLS's and PEAP's MSK (the client's MasterSendKey), or zeros for a sign-in without keys.
  void higher_layer_key(uint8_t (&out)[32]) const;
  // "MS-CHAPv2, MPPE-128 stateless" and the like ("" before sign-in).
  StringView description() const;
  // The inner packets and bytes each way, the packets dropped (frames that did not decrypt, packets that could not be sent) and the
  // MPPE key changes, added into `out` (handshake_ms is set when the link came up).
  void statistics(TunnelStatistics* out) const;
  // When poll() is next needed at the latest (the engine's clock), 0 if no timer runs.
  uint64_t next_deadline() const;

  struct Impl;

 private:
  UniquePointer<Impl> impl_;
};

}  // namespace network::vpn::ppp
