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

// The messages of NAT-PMP (RFC 6886), the protocol PCP grew out of and the one many home routers speak instead: the request for the
// gateway's external address, the request for a TCP or UDP mapping (made, renewed, or removed with lifetime 0), their answers and
// result codes. Requests go to UDP port 5351 of the default gateway, as PCP's do.
#pragma once
#include "Network/NetworkTypes.hpp"
#include "Utility/ByteStream.hpp"

namespace network::natpmp {

constexpr uint16_t kServerPort = 5351;
constexpr uint8_t kVersion = 0;
constexpr uint8_t kOpcodeAddress = 0, kOpcodeMapUdp = 1, kOpcodeMapTcp = 2;

// Result codes (section 3.5).
constexpr uint16_t kSuccess = 0, kUnsupportedVersion = 1, kNotAuthorized = 2, kNetworkFailure = 3, kOutOfResources = 4, kUnsupportedOpcode = 5;

// The requests, written to `out` (2 and 12 bytes). False if they did not fit.
[[nodiscard]] bool write_address_request(ByteWriter& out);
// `external_port`: the port asked for (0: any). lifetime 0 removes the mapping of `internal_port` (the external port is then 0 too).
[[nodiscard]] bool write_map_request(ByteWriter& out, bool tcp, uint16_t internal_port, uint16_t external_port, uint32_t lifetime_seconds);

struct Response {
  uint8_t opcode = 0;               // without the response bit: kOpcodeAddress, kOpcodeMapUdp or kOpcodeMapTcp
  uint16_t result = 0;
  uint32_t epoch_seconds = 0;       // seconds since the gateway's mapping table was started
  Ipv4Address external_address = kAnyAddress;   // an address answer that succeeded
  uint16_t internal_port = 0;       // a mapping answer that succeeded
  uint16_t external_port = 0;
  uint32_t lifetime_seconds = 0;
};

// Takes an answer apart: false for what is not a NAT-PMP answer (a request, another version, cut short). The datagram is untrusted.
[[nodiscard]] bool parse_response(ConstByteView datagram, Response* out);

// The gateway has started again since its answer before: its count of seconds is clearly behind where `elapsed_seconds` since that answer
// would put it (section 3.6: seven eighths of the time, less two seconds).
[[nodiscard]] bool epoch_went_back(uint32_t previous_seconds, uint64_t elapsed_seconds, uint32_t now_seconds);

}  // namespace network::natpmp
