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

// L2TP version 2 (RFC 2661), the LAC side of a voluntary tunnel: one control connection (SCCRQ, SCCRP, SCCCN, HELLO, StopCCN, with
// reliable delivery: Ns/Nr, acknowledgements, retransmission, the peer's receive window), one session (ICRQ, ICRP, ICCN, CDN) and PPP
// (Ppp/PppEngine) in its data messages. It runs over any IDatagramChannel: for L2TP/IPsec the IPsec channel (ESP transport mode carrying
// UDP 1701), in the tests a plain UDP one.
//
// Optional tunnel authentication (RFC 2661 5.1.1): when the server sends a Challenge, it is answered with MD5(message type | secret |
// challenge) using the `l2tp_secret` secret; with l2tp_tunnel_auth = 1 this end challenges the server too and refuses it unless it
// answers. Hidden AVPs (4.3) are read when the server sends them (they need the same secret) and sent with l2tp_hide = 1.
//
// Settings (besides the PPP ones in Ppp/PppSettings.hpp, whose defaults here are ppp_auth "mschapv2,eap" and mppe "allow"):
//   l2tp_hostname      the Host Name AVP sent to the server              default "theorycraftos"
//   l2tp_tunnel_auth   "1": challenge the server, require its answer     default "0"
//   l2tp_hide          "1": hide the Assigned Session ID and Call Serial Number AVPs (needs l2tp_secret)   default "0"
//   l2tp_hello         seconds without control traffic before a HELLO (10 to 3600)   default 60
//   l2tp_retries       retransmissions of a control message before the tunnel is given up (1 to 10)   default 5
// Secret: l2tp_secret, the tunnel secret (asked for only when the server challenges or hides, or l2tp_tunnel_auth / l2tp_hide are on).
#pragma once
#include "Network/Vpn/IDatagramChannel.hpp"
#include "Network/Vpn/IVpnTunnel.hpp"

namespace network::vpn {

namespace l2tp::keys {
constexpr const char* kHostName = "l2tp_hostname";
constexpr const char* kTunnelAuth = "l2tp_tunnel_auth";
constexpr const char* kHide = "l2tp_hide";
constexpr const char* kHello = "l2tp_hello";
constexpr const char* kRetries = "l2tp_retries";
}  // namespace l2tp::keys

namespace l2tp::secrets {
constexpr const char* kTunnelSecret = "l2tp_secret";
}  // namespace l2tp::secrets

// Makes the channel L2TP runs over (L2TP/IPsec: the IPsec channel). Null if memory ran out.
using L2tpChannelFactory = UniquePointer<IDatagramChannel> (*)(const TunnelEnvironment&);

// An L2TP tunnel over `channel` (which it starts, polls and closes). A null channel gives a tunnel that fails in start() with
// TunnelError::Internal. Null if memory ran out.
UniquePointer<IVpnTunnel> make_l2tp_tunnel_over(const TunnelEnvironment& env, UniquePointer<IDatagramChannel> channel);

}  // namespace network::vpn
