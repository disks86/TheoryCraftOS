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

// The messages of the Port Control Protocol (RFC 6887) a client needs: the MAP request (a mapping made, renewed or removed), the ANNOUNCE
// request (does the server speak PCP, and since when is it up), their answers, the result codes, when to send a request again, and how the
// server's epoch tells that it has lost its mappings (section 8.5). Version 2 only. A NAT-PMP gateway answers a PCP request with its
// "unsupported version" (appendix A): parse_response() says so, and the caller goes on with NatPmp.hpp.
// Not here: the PEER opcode, options (THIRD_PARTY, PREFER_FAILURE, FILTER; those in an answer are passed over), IPv6 mappings.
#pragma once
#include "Network/NetworkTypes.hpp"
#include "Utility/ByteStream.hpp"

namespace network::pcp {

constexpr uint16_t kServerPort = 5351;
constexpr uint8_t kVersion = 2;
constexpr uint32_t kHeaderBytes = 24, kMapBytes = 36, kMaxMessageBytes = 1100;
constexpr uint8_t kProtocolTcp = 6;

constexpr uint8_t kOpcodeAnnounce = 0, kOpcodeMap = 1, kOpcodePeer = 2;

// The result codes of an answer (section 7.4).
constexpr uint8_t kSuccess = 0, kUnsupportedVersion = 1, kNotAuthorized = 2, kMalformedRequest = 3, kUnsupportedOpcode = 4, kUnsupportedOption = 5,
                  kMalformedOption = 6, kNetworkFailure = 7, kNoResources = 8, kUnsupportedProtocol = 9, kUserExceededQuota = 10,
                  kCannotProvideExternal = 11, kAddressMismatch = 12, kExcessiveRemotePeers = 13;

struct MapRequest {
  uint8_t nonce[12] = {};
  uint8_t protocol = kProtocolTcp;
  uint16_t internal_port = 0;
  uint16_t external_port = 0;                 // the port asked for (0: any; also when removing)
  Ipv4Address external_address = kAnyAddress; // the address asked for (unspecified: any)
  Ipv4Address client = kAnyAddress;           // this machine's address, as the server sees the request come from
  uint32_t lifetime_seconds = 0;              // 0: remove the mapping
};

// The requests, written to `out` (60 and 24 bytes). False if they did not fit.
[[nodiscard]] bool write_map_request(ByteWriter& out, const MapRequest& request);
[[nodiscard]] bool write_announce_request(ByteWriter& out, Ipv4Address client);

struct Response {
  uint8_t version = 0;
  uint8_t opcode = 0;               // without the response bit
  uint8_t result = 0;
  uint32_t lifetime_seconds = 0;    // of the mapping; of an error: how long the server expects it to last
  uint32_t epoch_seconds = 0;       // how long the server has been up
  // A MAP answer's own part (an error's may be missing):
  bool has_map = false;
  uint8_t nonce[12] = {};
  uint8_t protocol = 0;
  uint16_t internal_port = 0;
  uint16_t external_port = 0;
  bool external_is_ipv4 = false;    // the external address is an IPv4 one (::ffff:a.b.c.d on the wire)
  Ipv4Address external_address = kAnyAddress;
};

enum class ReplyKind : uint8_t {
  Invalid,        // not an answer a PCP or NAT-PMP server gives (too short, too long, not a multiple of four bytes, a request, ...)
  Pcp,            // a version 2 answer: *out
  NatPmpOnly,     // NAT-PMP's "unsupported version": the gateway speaks NAT-PMP, not PCP
  OtherVersion,   // a PCP server's "unsupported version" naming another version than 2 (out->version)
};

// Takes an answer apart. The datagram is untrusted: nothing outside it is read.
[[nodiscard]] ReplyKind parse_response(ConstByteView datagram, Response* out);

// The answer is the one to `request`: the same nonce, protocol and internal port (an error without the MAP part is taken as it is).
[[nodiscard]] bool answers(const Response& response, const MapRequest& request);

// How long to wait for the answer to transmission number `attempt` (0: the first) before sending again: a time that doubles from
// `initial_ms`, each with up to a tenth more or less as `random` (any byte) says (section 8.1.1, with times a LAN's router needs instead
// of the RFC's three seconds, which would hold up whoever waits for the mapping).
[[nodiscard]] uint32_t retransmit_ms(uint32_t initial_ms, uint32_t attempt, uint8_t random);

// What a client keeps of a server's epoch, to notice that the server started again and has lost the mappings (section 8.5).
struct EpochState {
  bool known = false;
  uint32_t server_seconds = 0;
  uint64_t client_seconds = 0;
};
// Takes the epoch of an answer received at `client_seconds` (any clock that counts seconds). True if the server lost its state since the
// answer before.
[[nodiscard]] bool epoch_lost(EpochState* state, uint32_t server_seconds, uint64_t client_seconds);

}  // namespace network::pcp
