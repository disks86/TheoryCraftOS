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

// What a program that listens for connections asks of a port mapper: a port of the NAT router this machine is behind that leads to a port of
// this machine (PortMapper.hpp is the one there is; this header is all a user of one needs).
#pragma once
#include "Network/INetworkStack.hpp"
#include "Network/NetworkTypes.hpp"

namespace network {

enum class PortMapStatus : uint8_t {
  Ok,
  InvalidArgument,   // port 0, lifetime 0, no place for the answer, a mapping that is none
  NoGateway,         // the interface has no IPv4 address, or no gateway: there is no router to ask
  NoProtocol,        // the gateway speaks none of the port mapping protocols (or does not answer)
  Refused,           // the gateway does not allow this machine to map ports (PCP NOT_AUTHORIZED, NAT-PMP 2, UPnP 606)
  NoResources,       // the gateway's table is full, or this machine has used up its share
  Conflict,          // the gateway cannot give a port (every one tried is taken, or its rules about port numbers cannot be met)
  GatewayFailure,    // the gateway answered with a failure of its own (no address on its outer side yet, a request it could not handle)
  Network,           // the gateway stopped answering in the middle of it
  OutOfMemory,
};

enum class PortMapProtocol : uint8_t { None, Pcp, NatPmp, Upnp };

const char* port_map_status_name(PortMapStatus status);
const char* port_map_protocol_name(PortMapProtocol protocol);

// A mapping the gateway holds: connections to external_address:external_port arrive at internal_port of this machine.
struct PortMapping {
  PortMapProtocol protocol = PortMapProtocol::None;   // which protocol made it (None: not a mapping)
  Ipv4Address external_address = kAnyAddress;         // the gateway's address on its outer side
  uint16_t external_port = 0;
  uint16_t internal_port = 0;
  uint32_t lifetime_seconds = 0;                      // how long the gateway keeps it; 0: until it is removed (a UPnP gateway with permanent leases only)
  // For the mapper:
  INetworkStack* stack = nullptr;                     // the interface the gateway is on
  Ipv4Address gateway = kAnyAddress;
  Ipv4Address internal_address = kAnyAddress;
  uint8_t nonce[12] = {};                             // PCP: what proves that a later request for the mapping is from who made it
  uint32_t generation = 0;                            // which start of the gateway it was made after (PortMapper::lost())

  bool valid() const { return protocol != PortMapProtocol::None; }
};

class IPortMapper {
 public:
  // Asks the default gateway of `stack`'s interface for a TCP port on its outer side that leads to `internal_port` of this machine, for
  // `lifetime_seconds` (not 0). `wanted_external_port` is the port asked for (0: the same number as the internal one); the gateway may
  // give another, and may give a shorter (or longer) lifetime: *out says what it gave. Nothing is renewed: renew() before the lifetime
  // is over, unmap() when the port is no longer needed.
  [[nodiscard]] virtual PortMapStatus map_tcp(INetworkStack& stack, uint16_t internal_port, uint16_t wanted_external_port, uint32_t lifetime_seconds, PortMapping* out) = 0;
  // Asks for `lifetime_seconds` more for a mapping map_tcp() gave. *mapping is brought up to date (the address and the port are the same
  // unless the gateway started again in between). After a failure the mapping is as it was, and runs out when its time is over.
  [[nodiscard]] virtual PortMapStatus renew(PortMapping* mapping, uint32_t lifetime_seconds) = 0;
  // Removes a mapping. Ok also when the gateway no longer had it.
  virtual PortMapStatus unmap(const PortMapping& mapping) = 0;
  // The address the gateway has on its outer side: what the rest of the internet sees this machine as.
  [[nodiscard]] virtual PortMapStatus external_address(INetworkStack& stack, Ipv4Address* address) = 0;

 protected:
  IPortMapper() = default;
  ~IPortMapper() = default;
};

}  // namespace network
