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

#include "Network/PortMapping/Pcp.hpp"

namespace network::pcp {

namespace {

// ::ffff:0:0/96, in front of an IPv4 address where the protocol has room for an IPv6 one (section 5).
constexpr uint8_t kMappedPrefix[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};

void write_mapped(ByteWriter& out, Ipv4Address address) {
  out.bytes(ConstByteView(kMappedPrefix));
  address.write(out);
}

void write_header(ByteWriter& out, uint8_t opcode, uint32_t lifetime_seconds, Ipv4Address client) {
  out.u8(kVersion);
  out.u8(opcode);   // (the top bit clear: a request)
  out.be16(0);
  out.be32(lifetime_seconds);
  write_mapped(out, client);
}

}  // namespace

bool write_map_request(ByteWriter& out, const MapRequest& request) {
  write_header(out, kOpcodeMap, request.lifetime_seconds, request.client);
  out.bytes(ConstByteView(request.nonce));
  out.u8(request.protocol);
  out.zeros(3);
  out.be16(request.internal_port);
  out.be16(request.external_port);
  write_mapped(out, request.external_address);
  return out.ok();
}

bool write_announce_request(ByteWriter& out, Ipv4Address client) {
  write_header(out, kOpcodeAnnounce, 0, client);
  return out.ok();
}

ReplyKind parse_response(ConstByteView datagram, Response* out) {
  *out = Response();
  ByteReader in(datagram);
  const uint8_t version = in.u8();
  const uint8_t opcode = in.u8();
  if (!in.ok() || (opcode & 0x80) == 0) [[unlikely]] return ReplyKind::Invalid;
  if (version == 0) {
    // NAT-PMP's answer: version, 128 + opcode, the result code in 16 bits (RFC 6886, 3.5).
    const uint16_t result = in.be16();
    return in.ok() && result == 1 ? ReplyKind::NatPmpOnly : ReplyKind::Invalid;
  }
  if (datagram.size() < kHeaderBytes || datagram.size() > kMaxMessageBytes || (datagram.size() & 3) != 0) [[unlikely]] return ReplyKind::Invalid;
  out->version = version;
  out->opcode = opcode & 0x7F;
  in.skip(1);
  out->result = in.u8();
  out->lifetime_seconds = in.be32();
  out->epoch_seconds = in.be32();
  in.skip(12);
  if (version != kVersion) return out->result == kUnsupportedVersion ? ReplyKind::OtherVersion : ReplyKind::Invalid;
  if (out->opcode == kOpcodeMap && in.remaining() >= kMapBytes) {
    in.read_into(ByteView(out->nonce));
    out->protocol = in.u8();
    in.skip(3);
    out->internal_port = in.be16();
    out->external_port = in.be16();
    const ConstByteView prefix = in.take(sizeof kMappedPrefix);
    out->external_address = Ipv4Address::read(in);
    out->external_is_ipv4 = in.ok() && prefix.equals(ConstByteView(kMappedPrefix));
    out->has_map = true;
  }
  if (!in.ok()) [[unlikely]] return ReplyKind::Invalid;
  // (A mapping that was made is told in full; an error may come with the header alone.)
  if (out->opcode == kOpcodeMap && out->result == kSuccess && !out->has_map) [[unlikely]] return ReplyKind::Invalid;
  return ReplyKind::Pcp;
}

bool answers(const Response& response, const MapRequest& request) {
  if (response.opcode != kOpcodeMap) return false;
  if (!response.has_map) return response.result != kSuccess;
  return ConstByteView(response.nonce).equals(ConstByteView(request.nonce)) && response.protocol == request.protocol && response.internal_port == request.internal_port;
}

uint32_t retransmit_ms(uint32_t initial_ms, uint32_t attempt, uint8_t random) {
  const uint32_t doubled = initial_ms << (attempt < 6 ? attempt : 6);
  // random 0..255 -> a tenth less .. a tenth more
  const int32_t tenth = static_cast<int32_t>(doubled / 10);
  return static_cast<uint32_t>(static_cast<int32_t>(doubled) + tenth * (static_cast<int32_t>(random) - 128) / 128);
}

bool epoch_lost(EpochState* state, uint32_t server_seconds, uint64_t client_seconds) {
  bool lost = false;
  if (state->known) {
    if (static_cast<uint64_t>(server_seconds) + 1 < state->server_seconds) {
      lost = true;   // the server's clock went back: it started again
    } else {
      // Both clocks must have moved about as far (within a sixteenth and two seconds).
      const uint64_t client_delta = client_seconds >= state->client_seconds ? client_seconds - state->client_seconds : 0;
      const uint64_t server_delta = server_seconds >= state->server_seconds ? server_seconds - state->server_seconds : 0;
      lost = client_delta + 2 < server_delta - server_delta / 16 || server_delta + 2 < client_delta - client_delta / 16;
    }
  }
  state->known = true;
  state->server_seconds = server_seconds;
  state->client_seconds = client_seconds;
  return lost;
}

}  // namespace network::pcp
