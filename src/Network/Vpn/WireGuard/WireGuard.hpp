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

// WireGuard (https://www.wireguard.com/papers/wireguard.pdf): a VPN connection to one peer, the server, over UDP. The tunnel itself is
// make_wireguard_tunnel() (IVpnTunnel.hpp); this header has what the windows need around it: the profile settings WireGuard reads, the
// importer for wg-quick configuration files, and key pairs for a new connection.
//
// A profile for WireGuard:
//   server, port              the peer's endpoint (Endpoint = host:port; port 51820 if none)
//   settings:
//     public_key              the server's public key, base64 (44 characters). Required.
//     address                 this end's tunnel addresses with their prefix, one per line ("10.66.0.2/32", "fd66::2/128"). At least one.
//                             Every one is used: the first IPv4 and the first IPv6 one are the tunnel adapter's primary addresses,
//                             the others (up to 8 more of each version) its secondary ones, as wg-quick adds each with `ip address add`.
//     preshared_key           "1": the vault holds a preshared key (secrets::kPresharedKey); "0" or absent: none (all zero, as the protocol says).
//     persistent_keepalive    seconds between keepalives sent when nothing else was, 1 to 65535; "0", "off" or absent: none (the default).
//     listen_port             the local UDP port, 1 to 65535; "0" or absent: any free one (the default).
//     mtu                     (common key) the largest inner packet, 576 to 1440 over IPv4 (1420 over IPv6); absent: 1420.
//     dns, dns_domains        (common keys) DNS servers and search domains to use over the tunnel (wg-quick's DNS = ...).
//     full_tunnel, routes     (common keys) the peer's AllowedIPs: full_tunnel "1" for 0.0.0.0/0 and ::/0 together, else "0" and the
//                             ranges in `routes`. They are also WireGuard's cryptokey routing: a packet from the tunnel whose source is not
//                             among them is dropped, and so is a packet to send whose destination is not.
//   secrets:
//     secrets::kPrivateKey    this end's private key, base64 (wg genkey). Required.
//     secrets::kPresharedKey  the preshared key, base64 (wg genpsk), when `preshared_key` is "1".
#pragma once
#include "Crypto/Random.hpp"
#include "Network/Vpn/VpnSettings.hpp"
#include "Utility/String.hpp"

namespace network::vpn {

namespace wireguard_keys {
constexpr const char* kPublicKey = "public_key";
constexpr const char* kAddress = "address";
constexpr const char* kPresharedKey = "preshared_key";
constexpr const char* kPersistentKeepalive = "persistent_keepalive";
constexpr const char* kListenPort = "listen_port";
}  // namespace wireguard_keys

// WireGuard's default inner MTU: a 1500-byte path less the largest overhead (IPv6 40 + UDP 8 + WireGuard 32).
constexpr uint16_t kWireGuardDefaultMtu = 1420;

// A WireGuard key (32 bytes) as base64: exactly 44 characters ending in '=', canonical (the unused low bits of the last character zero),
// as wg(8) writes them. Surrounding blanks are ignored. False for anything else.
[[nodiscard]] bool wireguard_key_from_base64(StringView text, uint8_t (&key)[32]);
// The 44 characters of `key` appended to `out`. False if memory ran out.
[[nodiscard]] bool wireguard_key_to_base64(const uint8_t (&key)[32], String* out);

// A tunnel address as the Address line has it: "10.66.0.2/24", "fd66::2/64", or an address alone (/32, /128). The address keeps its host
// bits. False for anything else.
[[nodiscard]] bool wireguard_parse_address(StringView text, IpAddress* address, uint8_t* prefix_length);

// A new key pair for a "new WireGuard connection" window: a private key (32 random bytes clamped for X25519, as wg genkey makes them) and
// its public key, both base64. False if `random` failed or memory ran out (both strings are then empty).
[[nodiscard]] bool wireguard_generate_key_pair(crypto::IRandom& random, String* private_base64, String* public_base64);
// The public key of a base64 private key (to show the user what to give the server). False if the text is not a key.
[[nodiscard]] bool wireguard_public_key(StringView private_base64, String* public_base64);
// A new preshared key (wg genpsk), base64.
[[nodiscard]] bool wireguard_generate_preshared_key(crypto::IRandom& random, String* base64);

// Where the importer puts the secrets it finds (secrets::kPrivateKey, secrets::kPresharedKey) and its notes.
using WireGuardSecretSink = void (*)(void* context, StringView name, StringView value);

// Reads a wg-quick configuration file (wg-quick(8), wg(8) CONFIGURATION FILE FORMAT) into `profile` (protocol WireGuard, server, port and
// the settings above; the name is left to the caller) and hands the keys to `secret(context, name, value)`. Section and key names are
// matched without regard to case, '#' starts a comment, and lists may be split over several lines of the same key.
//   [Interface] PrivateKey, Address, DNS (addresses go to `dns`, anything else to `dns_domains`), MTU, ListenPort.
//               PreUp/PostUp/PreDown/PostDown (shell commands: never run here), Table, FwMark and SaveConfig are ignored, each with a line in
//               `notes` saying why.
//   [Peer]      PublicKey, PresharedKey, AllowedIPs, Endpoint (host:port, [IPv6]:port), PersistentKeepalive.
// Refused (false, `why` says it in words for the user): a file with more than one [Peer] (a VPN connection here reaches one server), no
// [Peer], a missing PrivateKey, PublicKey, Endpoint or Address, a key that is not a key, an address, range, port or number that does not
// parse, an unknown section, or a line that is not "key = value". Unknown keys are noted and skipped. `notes` (may be null) gets one line
// per thing left out; `secret` is only called once the whole file was read and accepted.
[[nodiscard]] bool import_wireguard_config(StringView text, VpnProfile* profile, WireGuardSecretSink secret, void* context, String* why, String* notes);

}  // namespace network::vpn
