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

#include "Network/PortMapping/NatPmp.hpp"

namespace network::natpmp {

bool write_address_request(ByteWriter& out) {
  out.u8(kVersion);
  out.u8(kOpcodeAddress);
  return out.ok();
}

bool write_map_request(ByteWriter& out, bool tcp, uint16_t internal_port, uint16_t external_port, uint32_t lifetime_seconds) {
  out.u8(kVersion);
  out.u8(tcp ? kOpcodeMapTcp : kOpcodeMapUdp);
  out.be16(0);
  out.be16(internal_port);
  out.be16(external_port);
  out.be32(lifetime_seconds);
  return out.ok();
}

bool parse_response(ConstByteView datagram, Response* out) {
  *out = Response();
  ByteReader in(datagram);
  const uint8_t version = in.u8();
  const uint8_t opcode = in.u8();
  out->result = in.be16();
  out->epoch_seconds = in.be32();
  if (!in.ok() || version != kVersion || (opcode & 0x80) == 0) [[unlikely]] return false;
  out->opcode = opcode & 0x7F;
  if (out->result != kSuccess) return true;   // (an error ends after the seconds; what a gateway sends beyond that means nothing)
  if (out->opcode == kOpcodeAddress) {
    out->external_address = Ipv4Address::read(in);
  } else if (out->opcode == kOpcodeMapUdp || out->opcode == kOpcodeMapTcp) {
    out->internal_port = in.be16();
    out->external_port = in.be16();
    out->lifetime_seconds = in.be32();
  } else {
    return false;
  }
  return in.ok();
}

bool epoch_went_back(uint32_t previous_seconds, uint64_t elapsed_seconds, uint32_t now_seconds) {
  const uint64_t expected = previous_seconds + elapsed_seconds - elapsed_seconds / 8;
  return static_cast<uint64_t>(now_seconds) + 2 < expected;
}

}  // namespace network::natpmp
