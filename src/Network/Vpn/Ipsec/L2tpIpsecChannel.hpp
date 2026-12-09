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

// The IPsec half of L2TP/IPsec (RFC 3193): IKEv1 (RFC 2409) Main Mode authenticated with a pre-shared key or RSA / ECDSA certificates,
// Quick Mode for an ESP security association in transport mode (RFC 4303) that protects UDP port 1701 at this end to UDP port 1701 at
// the server, NAT traversal (RFC 3947 and the drafts before it: port floating to 4500, UDP-encapsulated transport mode, RFC 3948, NAT-OA
// payloads, keepalives), dead peer detection (RFC 3706), rekeying of both phases, IKE fragmentation for long certificate chains, and
// DELETE in both directions. What L2TP sends and receives through it are bare UDP payloads: the channel adds and checks the UDP header.
#pragma once
#include "Network/Vpn/IDatagramChannel.hpp"
#include "Network/Vpn/IVpnTunnel.hpp"
#include "Utility/UniquePointer.hpp"

namespace network::vpn {

// Makes the channel for one connection. Nothing happens until start(); null only if env.allocator is null.
//
// What it reads from `env`:
//   allocator, transport (the physical network's stack: UDP sockets to the server's ports 500 and 4500, and a raw socket for IP protocol
//   50 when there is no NAT), server_address, server_name (for the certificate check and the trust-on-first-use key), random, trust,
//   wall_clock (certificate validity), sink (log lines only: the channel never calls sink->deliver), secrets (secrets::kPresharedKey,
//   or secrets::kPrivateKey and secrets::kKeyPassword with a certificate, and confirm_identity for trust on first use), and
//   profile->settings: auth ("psk", or "certificate", the default when `cert` is set), cert, ca, remote_id, and the IPsec keys of
//   IpsecSettings.hpp (local_id, ike, esp, force_encap, nat_t_port, nat_keepalive, dpd_delay, dpd_timeout, retransmit_timeout,
//   retransmit_tries, ike_rekey_time, esp_rekey_time, replay_window, fragmentation, fragment_size). env.port is not used: IKE always goes
//   to the server's port 500 (and nat_t_port), L2TP to its port 1701.
//
// Its life:
//   start()     false (state Failed) when the configuration or a secret is missing; otherwise Connecting, and Main Mode is under way.
//   poll()      call at least every poll_interval_ms(); drives retransmissions, rekeys, liveness checks and keepalives, and reads what
//               arrived. state() becomes Ready once the first Quick Mode is done, and stays Ready through rekeys.
//   send()      one L2TP message (the UDP payload) to the server's port 1701 from this end's port 1701. False when not Ready, or larger
//               than max_datagram(), or the network had no room (the datagram is dropped; L2TP's own retransmission recovers it).
//   receive()   the next L2TP message the server sent (UDP payload only, its UDP header checked and taken off); false when none waits.
//               Up to 64 are queued between polls; more are dropped.
//   close()     sends DELETE for the ESP SA and the IKE SA (best effort, not acknowledged in IKEv1) and becomes Closed at once.
//
// How it ends by itself:
//   Failed + Timeout         the server stopped answering IKE (retransmissions or dead peer detection ran out).
//   Failed + Unreachable     the server never answered the first Main Mode message.
//   Failed + Authentication  the server refused the pre-shared key or certificate, or the pre-shared keys differ.
//   Failed + ServerIdentity  the server's certificate, identity or signature is not the expected one (or the user refused it).
//   Failed + Unsupported     no proposal in common (phase 1 or 2), or ESP needs UDP encapsulation and the server does no NAT-T.
//   Failed + Configuration / Cancelled / Protocol / Internal: as their names say (error_text() has the detail).
//   Closed                   the server deleted the ESP SA without replacing it (it ended the connection).
//
// The channel is single-threaded: call every method from the thread that polls it.
UniquePointer<IDatagramChannel> make_l2tp_ipsec_channel(const TunnelEnvironment& env);

}  // namespace network::vpn
